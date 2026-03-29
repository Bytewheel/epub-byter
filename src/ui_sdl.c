#include "ui_sdl.h"

#include "image_layout.h"
#include "library_actions.h"
#include "pagination.h"
#include "reader_position.h"
#include "reader_runtime.h"

#if defined(_WIN32)
#include <SDL.h>
#include <SDL_ttf.h>
#include <limits.h>
#define CASECMP _stricmp
#define PATH_SEP '\\'
#define PATH_SEP_STR "\\"
#else
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <strings.h>
#define CASECMP strcasecmp
#define PATH_SEP '/'
#define PATH_SEP_STR "/"
#endif

#if defined(__has_include)
#if __has_include(<SDL2/SDL_image.h>)
#include <SDL2/SDL_image.h>
#elif __has_include(<SDL_image.h>)
#include <SDL_image.h>
#endif
#else
#include <SDL2/SDL_image.h>
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef SDL_HINT_RENDER_VSYNC
#define SDL_HINT_RENDER_VSYNC "SDL_RENDER_VSYNC"
#endif

#define PICKER_MAX_ENTRIES 2048

typedef enum {
    GUI_LIBRARY = 0,
    GUI_READER = 1,
    GUI_PROMPT = 2,
    GUI_FILE_PICKER = 3,
    GUI_LINK_PICKER = 4,
    GUI_IMAGE_PICKER = 5,
    GUI_IMAGE_VIEW = 6
} GuiScreen;

typedef enum {
    GUI_PROMPT_NONE = 0,
    GUI_PROMPT_ADD_BOOK = 1,
    GUI_PROMPT_BOOKMARK = 2,
    GUI_PROMPT_JUMP = 3
} GuiPromptAction;

typedef enum {
    THEME_MODE_SYSTEM = 0,
    THEME_MODE_LIGHT = 1,
    THEME_MODE_DARK = 2
} ThemeMode;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} Rect;

typedef struct {
    char name[PATH_MAX_LEN];
    char path[PATH_MAX_LEN];
    int is_dir;
} PickerEntry;

typedef struct {
    SDL_Color bg_top;
    SDL_Color bg_bottom;
    SDL_Color blob_a;
    SDL_Color blob_b;
    SDL_Color panel;
    SDL_Color panel_border;
    SDL_Color card;
    SDL_Color card_active;
    SDL_Color card_border;
    SDL_Color ink;
    SDL_Color soft;
    SDL_Color accent;
    SDL_Color status_bg;
    SDL_Color status_fg;
    SDL_Color overlay;
    SDL_Color prompt_panel;
    SDL_Color prompt_border;
} ThemePalette;

typedef struct {
    Library *lib;
    GuiScreen screen;
    GuiScreen prompt_return_screen;
    GuiPromptAction prompt_action;

    int selected;
    int list_scroll;

    int has_runtime;
    ReaderRuntime runtime;

    char *chapter_text;
    size_t chapter_text_len;
    size_t chapter_cache_idx;
    int chapter_cache_valid;

    char status[256];
    Uint32 status_until;

    char prompt_label[64];
    char prompt_buffer[PATH_MAX_LEN];
    size_t prompt_len;

    char picker_dir[PATH_MAX_LEN];
    PickerEntry picker_entries[PICKER_MAX_ENTRIES];
    size_t picker_count;
    int picker_selected;
    int picker_scroll;

    EpubLink link_entries[EPUB_MAX_LINKS];
    size_t link_count;
    int link_selected;
    int link_scroll;
    char link_source_chapter[PATH_MAX_LEN];

    EpubImage image_entries[EPUB_MAX_IMAGES];
    size_t image_count;
    int image_selected;
    int image_scroll;
    SDL_Texture *image_texture;
    int image_texture_w;
    int image_texture_h;
    int image_texture_opaque_white_bg;
    char image_label[EPUB_IMAGE_LABEL_MAX];

    ThemeMode theme_mode;
    ThemeMode theme_resolved;
    ThemePalette theme;

    SDL_Window *window;
    SDL_Renderer *renderer;
    TTF_Font *font_title;
    TTF_Font *font_main;
    TTF_Font *font_small;

    int win_w;
    int win_h;
} GuiState;

static void copy_safe(char *dst, size_t dst_size, const char *src) {
    if (dst == NULL || dst_size == 0) {
        return;
    }

    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static void trim_spaces(char *s) {
    size_t start;
    size_t end;
    size_t len;

    if (s == NULL) {
        return;
    }

    len = strlen(s);
    start = 0;
    while (start < len && isspace((unsigned char)s[start])) {
        start++;
    }

    end = len;
    while (end > start && isspace((unsigned char)s[end - 1])) {
        end--;
    }

    if (start > 0) {
        memmove(s, s + start, end - start);
    }
    s[end - start] = '\0';
}

static void unquote_if_wrapped(char *s) {
    size_t len;

    if (s == NULL) {
        return;
    }

    len = strlen(s);
    if (len >= 2 && ((s[0] == '"' && s[len - 1] == '"') || (s[0] == '\'' && s[len - 1] == '\''))) {
        memmove(s, s + 1, len - 2);
        s[len - 2] = '\0';
    }
}

static int has_epub_ext(const char *name) {
    const char *dot;

    if (name == NULL) {
        return 0;
    }

    dot = strrchr(name, '.');
    if (dot == NULL) {
        return 0;
    }

    return CASECMP(dot, ".epub") == 0;
}

static void join_path(const char *dir, const char *name, char *out, size_t out_size) {
    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (dir == NULL || name == NULL) {
        return;
    }

#if defined(_WIN32)
    if (dir[0] == '\0') {
        snprintf(out, out_size, "%s", name);
        return;
    }
    if (dir[strlen(dir) - 1] == '\\' || dir[strlen(dir) - 1] == '/') {
        snprintf(out, out_size, "%s%s", dir, name);
    } else {
        snprintf(out, out_size, "%s\\%s", dir, name);
    }
#else
    if (strcmp(dir, "/") == 0) {
        snprintf(out, out_size, "/%s", name);
    } else {
        snprintf(out, out_size, "%s/%s", dir, name);
    }
#endif
}

static int is_root_dir(const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return 0;
    }

#if defined(_WIN32)
    if (strlen(dir) == 3 && isalpha((unsigned char)dir[0]) && dir[1] == ':' &&
        (dir[2] == '\\' || dir[2] == '/')) {
        return 1;
    }
    return 0;
#else
    return strcmp(dir, "/") == 0;
#endif
}

static void parent_dir_of(const char *dir, char *out, size_t out_size) {
    size_t len;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (dir == NULL || dir[0] == '\0') {
#if defined(_WIN32)
        copy_safe(out, out_size, "C:\\");
#else
        copy_safe(out, out_size, "/");
#endif
        return;
    }

    if (is_root_dir(dir)) {
        copy_safe(out, out_size, dir);
        return;
    }

    copy_safe(out, out_size, dir);
    len = strlen(out);

    while (len > 1 && (out[len - 1] == '/' || out[len - 1] == '\\')) {
        out[--len] = '\0';
    }

    while (len > 1 && out[len - 1] != '/' && out[len - 1] != '\\') {
        out[--len] = '\0';
    }

    while (len > 1 && (out[len - 1] == '/' || out[len - 1] == '\\')) {
        out[--len] = '\0';
    }

#if defined(_WIN32)
    if (len == 2 && out[1] == ':') {
        if (len + 1 < out_size) {
            out[len] = '\\';
            out[len + 1] = '\0';
        }
    }
#endif

    if (out[0] == '\0') {
#if defined(_WIN32)
        copy_safe(out, out_size, "C:\\");
#else
        copy_safe(out, out_size, "/");
#endif
    }
}

static int contains_dark_word(const char *s) {
    const char needle[] = "dark";
    size_t i;
    size_t len;

    if (s == NULL) {
        return 0;
    }

    len = strlen(s);
    if (len < sizeof(needle) - 1) {
        return 0;
    }

    for (i = 0; i + (sizeof(needle) - 1) <= len; ++i) {
        if (tolower((unsigned char)s[i]) == needle[0] &&
            tolower((unsigned char)s[i + 1]) == needle[1] &&
            tolower((unsigned char)s[i + 2]) == needle[2] &&
            tolower((unsigned char)s[i + 3]) == needle[3]) {
            return 1;
        }
    }

    return 0;
}

static ThemeMode parse_theme_mode(const char *mode) {
    if (mode == NULL || mode[0] == '\0') {
        return THEME_MODE_SYSTEM;
    }

    if (CASECMP(mode, "light") == 0) {
        return THEME_MODE_LIGHT;
    }

    if (CASECMP(mode, "dark") == 0) {
        return THEME_MODE_DARK;
    }

    return THEME_MODE_SYSTEM;
}

#if !defined(_WIN32)
static int command_output_contains_dark(const char *cmd) {
    FILE *p;
    char buf[256];

    p = popen(cmd, "r");
    if (p == NULL) {
        return 0;
    }

    if (fgets(buf, sizeof(buf), p) == NULL) {
        pclose(p);
        return 0;
    }

    pclose(p);
    return contains_dark_word(buf);
}
#endif

static ThemeMode detect_system_theme(void) {
    const char *env_theme;
    const char *gtk_theme;
    const char *colorfgbg;

    env_theme = getenv("BYTEWHEEL_THEME");
    if (env_theme != NULL) {
        ThemeMode m = parse_theme_mode(env_theme);
        if (m != THEME_MODE_SYSTEM) {
            return m;
        }
    }

    gtk_theme = getenv("GTK_THEME");
    if (gtk_theme != NULL && contains_dark_word(gtk_theme)) {
        return THEME_MODE_DARK;
    }

    colorfgbg = getenv("COLORFGBG");
    if (colorfgbg != NULL) {
        const char *last = strrchr(colorfgbg, ';');
        if (last != NULL) {
            int bg = atoi(last + 1);
            if (bg >= 0 && bg <= 7) {
                return THEME_MODE_DARK;
            }
            if (bg >= 8 && bg <= 15) {
                return THEME_MODE_LIGHT;
            }
        }
    }

#if defined(__APPLE__)
    if (command_output_contains_dark("defaults read -g AppleInterfaceStyle 2>/dev/null")) {
        return THEME_MODE_DARK;
    }
#elif !defined(_WIN32)
    if (command_output_contains_dark("gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null")) {
        return THEME_MODE_DARK;
    }
#endif

    return THEME_MODE_LIGHT;
}

static void apply_theme_palette(GuiState *st) {
    ThemeMode resolved;

    if (st == NULL) {
        return;
    }

    resolved = st->theme_mode;
    if (resolved == THEME_MODE_SYSTEM) {
        resolved = detect_system_theme();
    }

    st->theme_resolved = resolved;

    if (resolved == THEME_MODE_DARK) {
        st->theme.bg_top = (SDL_Color){22, 26, 31, 255};
        st->theme.bg_bottom = (SDL_Color){12, 16, 20, 255};
        st->theme.blob_a = (SDL_Color){41, 75, 88, 50};
        st->theme.blob_b = (SDL_Color){74, 62, 45, 44};
        st->theme.panel = (SDL_Color){25, 31, 37, 224};
        st->theme.panel_border = (SDL_Color){67, 81, 92, 255};
        st->theme.card = (SDL_Color){30, 37, 44, 228};
        st->theme.card_active = (SDL_Color){56, 78, 89, 230};
        st->theme.card_border = (SDL_Color){79, 103, 117, 255};
        st->theme.ink = (SDL_Color){230, 236, 241, 255};
        st->theme.soft = (SDL_Color){170, 182, 192, 255};
        st->theme.accent = (SDL_Color){109, 192, 209, 255};
        st->theme.status_bg = (SDL_Color){16, 21, 26, 240};
        st->theme.status_fg = (SDL_Color){218, 226, 232, 255};
        st->theme.overlay = (SDL_Color){4, 7, 11, 156};
        st->theme.prompt_panel = (SDL_Color){23, 29, 35, 250};
        st->theme.prompt_border = (SDL_Color){88, 108, 122, 255};
    } else {
        st->theme.bg_top = (SDL_Color){242, 236, 224, 255};
        st->theme.bg_bottom = (SDL_Color){223, 211, 193, 255};
        st->theme.blob_a = (SDL_Color){121, 153, 172, 44};
        st->theme.blob_b = (SDL_Color){164, 133, 101, 34};
        st->theme.panel = (SDL_Color){250, 246, 238, 228};
        st->theme.panel_border = (SDL_Color){157, 139, 116, 255};
        st->theme.card = (SDL_Color){255, 252, 246, 236};
        st->theme.card_active = (SDL_Color){214, 191, 159, 220};
        st->theme.card_border = (SDL_Color){160, 139, 113, 255};
        st->theme.ink = (SDL_Color){33, 28, 23, 255};
        st->theme.soft = (SDL_Color){84, 73, 59, 255};
        st->theme.accent = (SDL_Color){29, 111, 133, 255};
        st->theme.status_bg = (SDL_Color){34, 32, 28, 236};
        st->theme.status_fg = (SDL_Color){245, 241, 234, 255};
        st->theme.overlay = (SDL_Color){18, 16, 12, 120};
        st->theme.prompt_panel = (SDL_Color){252, 248, 240, 252};
        st->theme.prompt_border = (SDL_Color){141, 121, 95, 255};
    }
}

static int min_int(int a, int b) {
    return a < b ? a : b;
}

static void rect_fill(SDL_Renderer *r, Rect rc, SDL_Color c) {
    SDL_Rect sr;

    if (rc.w <= 0 || rc.h <= 0) {
        return;
    }

    sr.x = rc.x;
    sr.y = rc.y;
    sr.w = rc.w;
    sr.h = rc.h;
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(r, &sr);
}

static void rounded_fill(SDL_Renderer *r, Rect rc, int radius, SDL_Color c) {
    int x;
    int y;
    int rr;
    Rect center;
    Rect left;
    Rect right;

    if (rc.w <= 0 || rc.h <= 0) {
        return;
    }

    rr = radius;
    if (rr < 0) {
        rr = 0;
    }
    rr = min_int(rr, min_int(rc.w / 2, rc.h / 2));

    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);

    if (rr == 0) {
        rect_fill(r, rc, c);
        return;
    }

    center.x = rc.x + rr;
    center.y = rc.y;
    center.w = rc.w - rr * 2;
    center.h = rc.h;
    rect_fill(r, center, c);

    left.x = rc.x;
    left.y = rc.y + rr;
    left.w = rr;
    left.h = rc.h - rr * 2;
    rect_fill(r, left, c);

    right.x = rc.x + rc.w - rr;
    right.y = rc.y + rr;
    right.w = rr;
    right.h = rc.h - rr * 2;
    rect_fill(r, right, c);

    for (y = 0; y < rr; ++y) {
        for (x = 0; x < rr; ++x) {
            int ox = rr - 1 - x;
            int oy = rr - 1 - y;
            if (ox * ox + oy * oy <= rr * rr) {
                SDL_RenderDrawPoint(r, rc.x + x, rc.y + y);
                SDL_RenderDrawPoint(r, rc.x + rc.w - 1 - x, rc.y + y);
                SDL_RenderDrawPoint(r, rc.x + x, rc.y + rc.h - 1 - y);
                SDL_RenderDrawPoint(r, rc.x + rc.w - 1 - x, rc.y + rc.h - 1 - y);
            }
        }
    }
}

static void rounded_box(SDL_Renderer *r,
                        Rect rc,
                        int radius,
                        SDL_Color fill,
                        SDL_Color border,
                        int border_size) {
    if (border_size <= 0) {
        rounded_fill(r, rc, radius, fill);
        return;
    }

    rounded_fill(r, rc, radius, border);

    rc.x += border_size;
    rc.y += border_size;
    rc.w -= border_size * 2;
    rc.h -= border_size * 2;
    rounded_fill(r, rc, radius - border_size, fill);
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

static int measure_text_width(TTF_Font *font, const char *text) {
    int w = 0;
    int h = 0;

    if (font == NULL || text == NULL || text[0] == '\0') {
        return 0;
    }

    if (TTF_SizeUTF8(font, text, &w, &h) != 0) {
        return 0;
    }

    return w;
}

static int int_clamp(int v, int lo, int hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static int surface_has_dark_opaque_text_like_pixels(SDL_Surface *surface) {
    Uint8 *pixels;
    int x;
    int y;
    int step_x;
    int step_y;
    int checked = 0;
    int dark_hits = 0;

    if (surface == NULL || surface->w <= 0 || surface->h <= 0 || surface->format == NULL) {
        return 0;
    }

    if (SDL_LockSurface(surface) != 0) {
        return 0;
    }

    pixels = (Uint8 *)surface->pixels;
    step_x = surface->w > 400 ? surface->w / 200 : 2;
    step_y = surface->h > 400 ? surface->h / 200 : 2;
    if (step_x < 1) {
        step_x = 1;
    }
    if (step_y < 1) {
        step_y = 1;
    }

    for (y = 0; y < surface->h; y += step_y) {
        for (x = 0; x < surface->w; x += step_x) {
            Uint8 r;
            Uint8 g;
            Uint8 b;
            Uint8 a;
            Uint32 p = 0;
            Uint8 *ptr;

            ptr = pixels + y * surface->pitch + x * surface->format->BytesPerPixel;
            memcpy(&p, ptr, (size_t)surface->format->BytesPerPixel);
            SDL_GetRGBA(p, surface->format, &r, &g, &b, &a);

            if (a < 200) {
                continue;
            }

            checked++;
            if (r < 70 && g < 70 && b < 70) {
                dark_hits++;
            }
        }
    }

    SDL_UnlockSurface(surface);

    if (checked < 200) {
        return dark_hits > 20;
    }

    return (dark_hits * 100) / checked >= 3;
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

static int split_line_around_marker(const char *line_text,
                                    char *before_out,
                                    size_t before_size,
                                    size_t *index_out,
                                    char *after_out,
                                    size_t after_size) {
    const char *marker_start;
    const char *marker_end;

    if (before_out != NULL && before_size > 0) {
        before_out[0] = '\0';
    }
    if (after_out != NULL && after_size > 0) {
        after_out[0] = '\0';
    }
    if (index_out != NULL) {
        *index_out = 0;
    }

    if (line_text == NULL || before_out == NULL || after_out == NULL || index_out == NULL) {
        return -1;
    }

    marker_start = strstr(line_text, "[IMG:");
    if (marker_start == NULL) {
        return -1;
    }

    marker_end = strchr(marker_start, ']');
    if (marker_end == NULL || marker_end <= marker_start + 5) {
        return -1;
    }

    {
        char num_buf[32];
        size_t num_len = (size_t)(marker_end - (marker_start + 5));
        unsigned long n;
        char *parse_end = NULL;

        if (num_len == 0 || num_len >= sizeof(num_buf)) {
            return -1;
        }

        memcpy(num_buf, marker_start + 5, num_len);
        num_buf[num_len] = '\0';
        n = strtoul(num_buf, &parse_end, 10);
        if (parse_end == num_buf || *parse_end != '\0' || n == 0) {
            return -1;
        }
        *index_out = (size_t)(n - 1);
    }

    {
        size_t before_len = (size_t)(marker_start - line_text);
        size_t after_len = strlen(marker_end + 1);

        if (before_len >= before_size) {
            before_len = before_size - 1;
        }
        if (after_len >= after_size) {
            after_len = after_size - 1;
        }

        memcpy(before_out, line_text, before_len);
        before_out[before_len] = '\0';
        memcpy(after_out, marker_end + 1, after_len);
        after_out[after_len] = '\0';

        trim_spaces(before_out);
        trim_spaces(after_out);
    }

    return 0;
}

static int starts_with_literal(const char *text, const char *prefix) {
    size_t i;

    if (text == NULL || prefix == NULL) {
        return 0;
    }

    for (i = 0; prefix[i] != '\0'; ++i) {
        if (text[i] == '\0' || text[i] != prefix[i]) {
            return 0;
        }
    }

    return 1;
}

static int heading_level_from_line(const char *line_text) {
    int level = 0;

    if (line_text == NULL) {
        return 0;
    }

    while (line_text[level] == '#' && level < 6) {
        level++;
    }

    if (level > 0 && line_text[level] == ' ') {
        return level;
    }

    return 0;
}

static int is_horizontal_rule_line(const char *line_text) {
    size_t i;
    int dash_count = 0;

    if (line_text == NULL) {
        return 0;
    }

    for (i = 0; line_text[i] != '\0'; ++i) {
        if (line_text[i] == '-') {
            dash_count++;
        } else if (!isspace((unsigned char)line_text[i])) {
            return 0;
        }
    }

    return dash_count >= 3;
}

static int draw_reader_visual_text(GuiState *st,
                                   int x,
                                   int y,
                                   int max_w,
                                   int base_line_h,
                                   const char *line_text,
                                   int *extra_spacing_out) {
    SDL_Color color;
    int heading_level;
    const char *text = line_text;
    int text_x = x;
    int pad = 0;
    TTF_Font *font = NULL;
    int render_line_h;
    int needed_extra = 0;

    if (st == NULL || line_text == NULL || base_line_h <= 0) {
        return 0;
    }

    if (extra_spacing_out != NULL) {
        *extra_spacing_out = 0;
    }

    if (is_horizontal_rule_line(line_text)) {
        SDL_SetRenderDrawColor(st->renderer, st->theme.panel_border.r, st->theme.panel_border.g, st->theme.panel_border.b, 200);
        SDL_RenderDrawLine(st->renderer, x, y + 9, x + max_w - 2, y + 9);
        return 1;
    }

    color = st->theme.ink;
    font = st->font_main;
    heading_level = heading_level_from_line(line_text);
    if (heading_level > 0) {
        text = line_text + heading_level;
        while (*text == ' ') {
            text++;
        }

        if (heading_level <= 2) {
            font = st->font_main;
            color = st->theme.accent;
            pad = heading_level == 1 ? 1 : 0;
        } else {
            font = st->font_main;
            color = st->theme.ink;
            pad = 0;
        }

        text_x += (heading_level > 1 ? (heading_level - 1) * 6 : 0);
    } else if (starts_with_literal(line_text, "> ")) {
        text = line_text + 2;
        text_x += 16;
        color = st->theme.soft;
        font = st->font_main;
        SDL_SetRenderDrawColor(st->renderer,
                               st->theme.panel_border.r,
                               st->theme.panel_border.g,
                               st->theme.panel_border.b,
                               200);
        SDL_RenderDrawLine(st->renderer, x + 8, y + 2, x + 8, y + base_line_h - 2);
    } else if (starts_with_literal(line_text, "Caption: ")) {
        text_x += 8;
        color = st->theme.soft;
        if (st->font_small != NULL) {
            font = st->font_small;
        }
        pad = 0;
    } else if (starts_with_literal(line_text, "* ")) {
        text = line_text + 2;
        text_x += 12;
    }

    if (font == NULL) {
        font = st->font_main;
    }

    draw_text(st->renderer, font, color, text_x, y, text);

    render_line_h = TTF_FontLineSkip(font);
    if (render_line_h <= 0) {
        render_line_h = base_line_h;
    }
    if (render_line_h > base_line_h) {
        needed_extra = (render_line_h - base_line_h + base_line_h - 1) / base_line_h;
    }

    if (!(heading_level > 0 || starts_with_literal(line_text, "> ") ||
          starts_with_literal(line_text, "Caption: ") || starts_with_literal(line_text, "* "))) {
        needed_extra = 0;
    }

    if (extra_spacing_out != NULL) {
        *extra_spacing_out = needed_extra + pad;
    }
    return 1;
}

static void set_status(GuiState *st, const char *msg) {
    if (st == NULL || msg == NULL) {
        return;
    }

    copy_safe(st->status, sizeof(st->status), msg);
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

static void draw_gradient_bg(GuiState *st) {
    int y;

    for (y = 0; y < st->win_h; ++y) {
        Uint8 r = (Uint8)(st->theme.bg_top.r +
                          (st->theme.bg_bottom.r - st->theme.bg_top.r) * y /
                              (st->win_h == 0 ? 1 : st->win_h));
        Uint8 g = (Uint8)(st->theme.bg_top.g +
                          (st->theme.bg_bottom.g - st->theme.bg_top.g) * y /
                              (st->win_h == 0 ? 1 : st->win_h));
        Uint8 b = (Uint8)(st->theme.bg_top.b +
                          (st->theme.bg_bottom.b - st->theme.bg_top.b) * y /
                              (st->win_h == 0 ? 1 : st->win_h));
        SDL_SetRenderDrawColor(st->renderer, r, g, b, 255);
        SDL_RenderDrawLine(st->renderer, 0, y, st->win_w, y);
    }

    SDL_SetRenderDrawBlendMode(st->renderer, SDL_BLENDMODE_BLEND);
    rounded_fill(st->renderer,
                 (Rect){st->win_w - 330, -150, 470, 470},
                 180,
                 st->theme.blob_a);
    rounded_fill(st->renderer,
                 (Rect){-140, st->win_h - 280, 520, 360},
                 170,
                 st->theme.blob_b);
}

static void render_status_bar(GuiState *st) {
    Rect bar = {12, st->win_h - 36, st->win_w - 24, 24};

    rounded_box(st->renderer, bar, 12, st->theme.status_bg, st->theme.panel_border, 1);
    if (st->status[0] != '\0') {
        draw_text(st->renderer, st->font_small, st->theme.status_fg, bar.x + 10, bar.y + 3, st->status);
    }
}

static void reader_clear_cache(GuiState *st) {
    if (st->chapter_text != NULL) {
        epub_free_text(st->chapter_text);
        st->chapter_text = NULL;
    }

    st->chapter_text_len = 0;
    st->chapter_cache_idx = 0;
    st->chapter_cache_valid = 0;
}

static int open_image_view(GuiState *st, int idx);

static int ensure_image_entries(GuiState *st) {
    size_t count = 0;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    if (reader_runtime_collect_images(&st->runtime,
                                      st->image_entries,
                                      EPUB_MAX_IMAGES,
                                      &count) != 0) {
        st->image_count = 0;
        return -1;
    }

    st->image_count = count;
    return 0;
}

static int estimate_inline_image_rows(const unsigned char *bytes,
                                      size_t bytes_size,
                                      int max_width,
                                      int max_height,
                                      int line_h,
                                      int *rows_out,
                                      int *box_h_out,
                                      int *scaled_w_out,
                                      int *scaled_h_out,
                                      const char *before_text,
                                      const char *after_text,
                                      const EpubImage *img) {
    SDL_RWops *rw;
    SDL_Surface *surface;
    ImageLayoutPlan plan;
    ImageLayoutKind kind;

    if (rows_out == NULL || box_h_out == NULL || scaled_w_out == NULL || scaled_h_out == NULL ||
        line_h <= 0 || max_width <= 0 || max_height <= 0) {
        return -1;
    }

    *rows_out = 8;
    *box_h_out = line_h * 8;
    *scaled_w_out = (max_width * 3) / 4;
    *scaled_h_out = line_h * 6;

    if (bytes == NULL || bytes_size == 0) {
        return -1;
    }

    rw = SDL_RWFromConstMem(bytes, (int)bytes_size);
    if (rw == NULL) {
        return -1;
    }

    surface = IMG_Load_RW(rw, 1);
    if (surface == NULL || surface->w <= 0 || surface->h <= 0) {
        if (surface != NULL) {
            SDL_FreeSurface(surface);
        }
        return -1;
    }

    kind = image_layout_detect_kind(before_text,
                                    after_text,
                                    img != NULL ? (img->label[0] != '\0' ? img->label : img->path) : NULL);

    if (image_layout_plan(surface->w,
                          surface->h,
                          max_width,
                          max_height,
                          line_h,
                          4,
                          kind,
                          &plan) != 0) {
        SDL_FreeSurface(surface);
        return -1;
    }

    *rows_out = plan.cell_rows;
    *box_h_out = plan.cell_rows * line_h;
    *scaled_w_out = plan.width_px;
    *scaled_h_out = plan.height_px;
    SDL_FreeSurface(surface);
    return 0;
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
                                         NULL,
                                         READER_PAGE_CHARS) != 0) {
        return -1;
    }

    st->chapter_cache_idx = st->runtime.pos.chapter;
    st->chapter_cache_valid = 1;

    if (st->runtime.pos.char_offset > st->chapter_text_len) {
        st->runtime.pos.char_offset = st->chapter_text_len;
        reader_runtime_save_position(st->lib, &st->runtime);
    }

    (void)ensure_image_entries(st);

    return 0;
}

static int add_book_from_path(GuiState *st, const char *path_raw) {
    char path[PATH_MAX_LEN];
    BookRecord *book = NULL;
    size_t chapter_count = 0;
    int already_exists = 0;

    if (st == NULL || path_raw == NULL) {
        return -1;
    }

    copy_safe(path, sizeof(path), path_raw);
    trim_spaces(path);
    unquote_if_wrapped(path);

    if (path[0] == '\0') {
        set_status(st, "Path cannot be empty");
        return -1;
    }

    if (library_add_epub_path(st->lib, path, &book, &chapter_count, &already_exists) != 0) {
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

static int picker_entry_cmp(const void *a, const void *b) {
    const PickerEntry *ea = (const PickerEntry *)a;
    const PickerEntry *eb = (const PickerEntry *)b;
    int ncmp;

    if (ea->is_dir != eb->is_dir) {
        return eb->is_dir - ea->is_dir;
    }

    ncmp = CASECMP(ea->name, eb->name);
    if (ncmp != 0) {
        return ncmp;
    }

    return strcmp(ea->name, eb->name);
}

static int load_picker_entries(GuiState *st, const char *dir) {
    size_t count = 0;

    if (st == NULL || dir == NULL || dir[0] == '\0') {
        return -1;
    }

    copy_safe(st->picker_dir, sizeof(st->picker_dir), dir);
    st->picker_count = 0;
    st->picker_selected = 0;
    st->picker_scroll = 0;

    if (!is_root_dir(dir) && count < PICKER_MAX_ENTRIES) {
        char parent[PATH_MAX_LEN];
        parent_dir_of(dir, parent, sizeof(parent));
        copy_safe(st->picker_entries[count].name, sizeof(st->picker_entries[count].name), "..");
        copy_safe(st->picker_entries[count].path, sizeof(st->picker_entries[count].path), parent);
        st->picker_entries[count].is_dir = 1;
        count++;
    }

#if defined(_WIN32)
    {
        WIN32_FIND_DATAA fd;
        HANDLE h;
        char query[PATH_MAX_LEN];

        if (dir[strlen(dir) - 1] == '\\' || dir[strlen(dir) - 1] == '/') {
            snprintf(query, sizeof(query), "%s*", dir);
        } else {
            snprintf(query, sizeof(query), "%s\\*", dir);
        }

        h = FindFirstFileA(query, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            return -1;
        }

        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
                continue;
            }

            if (count >= PICKER_MAX_ENTRIES) {
                break;
            }

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                join_path(dir, fd.cFileName, st->picker_entries[count].path, sizeof(st->picker_entries[count].path));
                copy_safe(st->picker_entries[count].name,
                          sizeof(st->picker_entries[count].name),
                          fd.cFileName);
                st->picker_entries[count].is_dir = 1;
                count++;
            } else if (has_epub_ext(fd.cFileName)) {
                join_path(dir, fd.cFileName, st->picker_entries[count].path, sizeof(st->picker_entries[count].path));
                copy_safe(st->picker_entries[count].name,
                          sizeof(st->picker_entries[count].name),
                          fd.cFileName);
                st->picker_entries[count].is_dir = 0;
                count++;
            }
        } while (FindNextFileA(h, &fd));

        FindClose(h);
    }
#else
    {
        DIR *dp;
        struct dirent *de;

        dp = opendir(dir);
        if (dp == NULL) {
            return -1;
        }

        while ((de = readdir(dp)) != NULL) {
            struct stat stbuf;
            char full_path[PATH_MAX_LEN];

            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }

            if (count >= PICKER_MAX_ENTRIES) {
                break;
            }

            join_path(dir, de->d_name, full_path, sizeof(full_path));
            if (stat(full_path, &stbuf) != 0) {
                continue;
            }

            if (S_ISDIR(stbuf.st_mode)) {
                copy_safe(st->picker_entries[count].name,
                          sizeof(st->picker_entries[count].name),
                          de->d_name);
                copy_safe(st->picker_entries[count].path,
                          sizeof(st->picker_entries[count].path),
                          full_path);
                st->picker_entries[count].is_dir = 1;
                count++;
            } else if (S_ISREG(stbuf.st_mode) && has_epub_ext(de->d_name)) {
                copy_safe(st->picker_entries[count].name,
                          sizeof(st->picker_entries[count].name),
                          de->d_name);
                copy_safe(st->picker_entries[count].path,
                          sizeof(st->picker_entries[count].path),
                          full_path);
                st->picker_entries[count].is_dir = 0;
                count++;
            }
        }

        closedir(dp);
    }
#endif

    if (count > 1) {
        if (strcmp(st->picker_entries[0].name, "..") == 0) {
            qsort(st->picker_entries + 1,
                  count - 1,
                  sizeof(st->picker_entries[0]),
                  picker_entry_cmp);
        } else {
            qsort(st->picker_entries, count, sizeof(st->picker_entries[0]), picker_entry_cmp);
        }
    }

    st->picker_count = count;
    return 0;
}

static void open_file_picker(GuiState *st) {
    const char *home;
    char cwd[PATH_MAX_LEN];

    if (st == NULL) {
        return;
    }

    if (st->picker_dir[0] != '\0' && load_picker_entries(st, st->picker_dir) == 0) {
        st->screen = GUI_FILE_PICKER;
        return;
    }

#if defined(_WIN32)
    home = getenv("USERPROFILE");
#else
    home = getenv("HOME");
#endif
    if (home != NULL && home[0] != '\0' && load_picker_entries(st, home) == 0) {
        st->screen = GUI_FILE_PICKER;
        return;
    }

    if (getcwd(cwd, sizeof(cwd)) != NULL && load_picker_entries(st, cwd) == 0) {
        st->screen = GUI_FILE_PICKER;
        return;
    }

#if defined(_WIN32)
    if (load_picker_entries(st, "C:\\") == 0) {
        st->screen = GUI_FILE_PICKER;
        return;
    }
#else
    if (load_picker_entries(st, "/") == 0) {
        st->screen = GUI_FILE_PICKER;
        return;
    }
#endif

    set_status(st, "Could not open file picker directory");
}

static void open_prompt(GuiState *st, GuiPromptAction action, const char *label) {
    st->prompt_action = action;
    st->prompt_return_screen = st->screen;
    st->screen = GUI_PROMPT;
    copy_safe(st->prompt_label, sizeof(st->prompt_label), label);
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
        return add_book_from_path(st, st->prompt_buffer);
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

static int handle_theme_hotkeys(GuiState *st, SDL_Keycode key) {
    ThemeMode prev_mode;
    ThemeMode prev_resolved;

    if (st == NULL) {
        return 0;
    }

    prev_mode = st->theme_mode;
    prev_resolved = st->theme_resolved;

    if (key == SDLK_1) {
        st->theme_mode = THEME_MODE_LIGHT;
    } else if (key == SDLK_2) {
        st->theme_mode = THEME_MODE_DARK;
    } else if (key == SDLK_3) {
        st->theme_mode = THEME_MODE_SYSTEM;
    } else {
        return 0;
    }

    apply_theme_palette(st);

    if (st->theme_mode == THEME_MODE_SYSTEM) {
        set_status(st, st->theme_resolved == THEME_MODE_DARK ? "Theme: system (dark)" : "Theme: system (light)");
    } else if (st->theme_mode == THEME_MODE_DARK) {
        set_status(st, "Theme: dark");
    } else {
        set_status(st, "Theme: light");
    }

    if (prev_mode != st->theme_mode || prev_resolved != st->theme_resolved) {
        return 1;
    }
    return 1;
}

static void render_library(GuiState *st) {
    int i;
    int top_y;
    int row_h;
    int visible_rows;
    int start;
    Rect panel;

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, st->theme.ink, 24, 18, "ByteWheel Library");
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              26,
              58,
              "Arrows select | Enter open | A file picker | T TOC | I index | / path | 1 light 2 dark 3 system | Q quit");

    panel.x = 18;
    panel.y = 92;
    panel.w = st->win_w - 36;
    panel.h = st->win_h - 140;
    rounded_box(st->renderer, panel, 18, st->theme.panel, st->theme.panel_border, 1);

    if (st->lib->count == 0) {
        draw_text(st->renderer,
                  st->font_main,
                  st->theme.ink,
                  40,
                  132,
                  "Library is empty. Press A to open the file picker.");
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
    row_h = 60;
    visible_rows = (st->win_h - 190) / row_h;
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
        Rect row = {34, y, st->win_w - 430, row_h - 10};
        BookRecord *book = &st->lib->books[idx];
        char title[96];
        char meta[128];

        copy_limited(title, sizeof(title), book->title, 60);
        snprintf(meta, sizeof(meta), "%s  |  bookmarks: %zu", book->author, book->bookmark_count);

        if (idx == st->selected) {
            rounded_box(st->renderer, row, 14, st->theme.card_active, st->theme.card_border, 1);
        } else {
            rounded_box(st->renderer, row, 14, st->theme.card, st->theme.panel_border, 1);
        }

        draw_text(st->renderer, st->font_main, st->theme.ink, row.x + 12, row.y + 9, title);
        draw_text(st->renderer, st->font_small, st->theme.soft, row.x + 12, row.y + 33, meta);
    }

    {
        BookRecord *selected = &st->lib->books[st->selected];
        char info[256];
        Rect info_box = {st->win_w - 374, 110, 338, 176};

        rounded_box(st->renderer, info_box, 16, st->theme.card, st->theme.card_border, 1);

        draw_text(st->renderer, st->font_main, st->theme.ink, info_box.x + 14, info_box.y + 12, "Selected Book");
        copy_limited(info, sizeof(info), selected->title, 44);
        draw_text(st->renderer, st->font_small, st->theme.ink, info_box.x + 14, info_box.y + 46, info);
        copy_limited(info, sizeof(info), selected->author, 44);
        draw_text(st->renderer, st->font_small, st->theme.soft, info_box.x + 14, info_box.y + 68, info);
        copy_limited(info, sizeof(info), selected->id, 44);
        draw_text(st->renderer, st->font_small, st->theme.soft, info_box.x + 14, info_box.y + 90, info);
        copy_limited(info, sizeof(info), selected->last_cfi, 44);
        draw_text(st->renderer, st->font_small, st->theme.soft, info_box.x + 14, info_box.y + 112, info);
    }

    render_status_bar(st);
}

static void render_reader(GuiState *st) {
    char line[256];
    size_t page_idx;
    size_t page_count;
    size_t page_start;
    size_t max_lines;
    size_t max_cols;
    PageLayout layout;
    Rect page;
    int line_h;
    int max_draw_lines;
    int i;
    int y;
    int content_x;
    int content_w;
    int content_h;

    draw_gradient_bg(st);

    if (!st->has_runtime) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 30, 30, "No active book.");
        render_status_bar(st);
        return;
    }

    if (reader_ensure_cache(st) != 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 30, 30, "Failed to load chapter.");
        render_status_bar(st);
        return;
    }

    line_h = TTF_FontLineSkip(st->font_main);
    if (line_h <= 0) {
        line_h = 22;
    }

    max_draw_lines = (st->win_h - 214) / line_h;
    if (max_draw_lines < 1) {
        max_draw_lines = 1;
    }

    max_lines = (size_t)max_draw_lines;
    max_cols = (size_t)((st->win_w - 68) / 10);
    if (max_cols < 12) {
        max_cols = 12;
    }

    if (pagination_page_start_for_offset(st->chapter_text,
                                         st->chapter_text_len,
                                         st->runtime.pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &page_start) != 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 30, 30, "Failed to paginate chapter.");
        render_status_bar(st);
        return;
    }

    if (st->runtime.pos.char_offset != page_start) {
        st->runtime.pos.char_offset = page_start;
        (void)reader_runtime_save_position(st->lib, &st->runtime);
    }

    page_count = pagination_page_count(st->chapter_text, st->chapter_text_len, max_lines, max_cols);
    page_idx = pagination_page_index(st->chapter_text,
                                     st->chapter_text_len,
                                     st->runtime.pos.char_offset,
                                     max_lines,
                                     max_cols);

    if (pagination_layout(st->chapter_text,
                          st->chapter_text_len,
                          st->runtime.pos.char_offset,
                          max_lines,
                          max_cols,
                          &layout) != 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 30, 30, "Failed to paginate chapter.");
        render_status_bar(st);
        return;
    }

    draw_text(st->renderer, st->font_title, st->theme.ink, 22, 18, st->runtime.book->title);
    snprintf(line,
             sizeof(line),
             "Chapter %zu/%zu | Page %zu/%zu",
             st->runtime.pos.chapter + 1,
             st->runtime.epub.chapter_count,
             page_idx + 1,
             page_count);
    draw_text(st->renderer, st->font_main, st->theme.soft, 24, 58, line);
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              24,
              84,
              "Left/Right page | Up/Down chapter | L links | V images | T TOC | I index | B/J/M marks | Esc library");

    page.x = 18;
    page.y = 112;
    page.w = st->win_w - 36;
    page.h = st->win_h - 160;
    rounded_box(st->renderer, page, 18, st->theme.panel, st->theme.panel_border, 1);

    content_x = 34;
    content_w = page.w - 72;
    content_h = page.h - 32;
    y = page.y + 16;
    for (i = 0; i < (int)layout.line_count && y + line_h <= page.y + page.h - 12; ++i) {
        const char *line_text = layout.lines[(size_t)i];
        size_t image_index = 0;
        char before_text[PATH_MAX_LEN];
        char after_text[PATH_MAX_LEN];
        int has_marker;
        int line_spacing_extra = 0;

        has_marker = split_line_around_marker(line_text,
                                              before_text,
                                              sizeof(before_text),
                                              &image_index,
                                              after_text,
                                              sizeof(after_text));

        if (has_marker == 0) {
            int line_x = content_x;
            int line_y = y;
            int before_w = 0;
            int drew_before_inline = 0;
            int before_spacing_extra = 0;
            int after_spacing_extra = 0;

            if (before_text[0] != '\0') {
                before_w = measure_text_width(st->font_main, before_text);
                if (before_w > 0 && before_w < content_w - 120) {
                    (void)draw_reader_visual_text(st,
                                                  line_x,
                                                  line_y,
                                                  content_w,
                                                  line_h,
                                                  before_text,
                                                  &before_spacing_extra);
                    line_x += before_w + 10;
                    drew_before_inline = 1;
                } else {
                    (void)draw_reader_visual_text(st,
                                                  line_x,
                                                  line_y,
                                                  content_w,
                                                  line_h,
                                                  before_text,
                                                  &before_spacing_extra);
                    line_y += line_h;
                    if (before_spacing_extra > 0 && heading_level_from_line(before_text) > 0) {
                        line_y += before_spacing_extra * line_h;
                    }
                    y = line_y;
                    line_x = content_x;
                }
            }

            if (image_index < st->image_count) {
                const EpubImage *img = &st->image_entries[image_index];
                unsigned char *bytes = NULL;
                size_t bytes_size = 0;
                SDL_RWops *rw = NULL;
                SDL_Surface *surface = NULL;
                SDL_Texture *texture = NULL;
                int estimated_rows = 8;
                int image_box_h = line_h * 8;
                int scaled_w = (content_w * 3) / 4;
                int scaled_h;
                Rect img_box;
                int max_image_box_h;
                int inline_max_w;
                int remaining_w;
                ImageLayoutKind kind;
                int padding_px;
                ImageLayoutKind kind_probe;
                int label_min_w;

                if (reader_runtime_read_image_bytes(&st->runtime, img->path, &bytes, &bytes_size) != 0 ||
                    bytes == NULL || bytes_size == 0) {
                    epub_free_bytes(bytes);
                    draw_text(st->renderer,
                              st->font_small,
                              st->theme.soft,
                              content_x,
                              y,
                              "Image bytes unavailable");
                    y += line_h;
                    continue;
                }

                max_image_box_h = (content_h * 2) / 3;
                if (max_image_box_h < line_h * 3) {
                    max_image_box_h = line_h * 3;
                }

                remaining_w = content_x + content_w - line_x;
                if (remaining_w < 120) {
                    line_y += line_h;
                    y = line_y;
                    line_x = content_x;
                    remaining_w = content_w;
                }

                inline_max_w = remaining_w;
                kind_probe = image_layout_detect_kind(before_text,
                                                      after_text,
                                                      img->label[0] != '\0' ? img->label : img->path);
                if (kind_probe == IMAGE_LAYOUT_KIND_FIGURE) {
                    if (inline_max_w > (content_w * 17) / 20) {
                        inline_max_w = (content_w * 17) / 20;
                    }
                } else {
                    if (inline_max_w > (content_w * 7) / 10) {
                        inline_max_w = (content_w * 7) / 10;
                    }
                }
                if (inline_max_w < 180) {
                    inline_max_w = 180;
                }

                label_min_w = measure_text_width(st->font_small, img->label[0] != '\0' ? img->label : img->path);
                if (kind_probe == IMAGE_LAYOUT_KIND_TIP && label_min_w > 0) {
                    int desired = label_min_w + 28;
                    if (desired > inline_max_w && desired < remaining_w) {
                        inline_max_w = desired;
                    }
                }

                if (estimate_inline_image_rows(bytes,
                                               bytes_size,
                                               inline_max_w,
                                               max_image_box_h,
                                               line_h,
                                               &estimated_rows,
                                               &image_box_h,
                                               &scaled_w,
                                               &scaled_h,
                                               before_text,
                                               after_text,
                                               img) != 0) {
                    estimated_rows = 6;
                    image_box_h = line_h * 6;
                }

                (void)scaled_h;

                kind = image_layout_detect_kind(before_text,
                                                after_text,
                                                img->label[0] != '\0' ? img->label : img->path);
                padding_px = kind == IMAGE_LAYOUT_KIND_FIGURE ? 1 : 6;
                if (kind == IMAGE_LAYOUT_KIND_FIGURE && scaled_w > 0) {
                    int cap_w = (content_w * 4) / 5;
                    float ratio = scaled_h > 0 ? (float)scaled_h / (float)scaled_w : 0.0f;
                    if (cap_w > remaining_w) {
                        cap_w = remaining_w;
                    }
                    if (scaled_w > cap_w) {
                        scaled_w = cap_w;
                        if (ratio > 0.0f) {
                            scaled_h = (int)((float)scaled_w * ratio + 0.5f);
                        }
                    }
                }

                img_box.x = line_x;
                img_box.y = line_y;
                img_box.w = scaled_w + padding_px;
                if (img_box.w > remaining_w) {
                    img_box.w = remaining_w;
                }
                if (kind == IMAGE_LAYOUT_KIND_TIP) {
                    int label_w = measure_text_width(st->font_small,
                                                     img->label[0] != '\0' ? img->label : img->path);
                    if (label_w > 0 && img_box.w < label_w + 28) {
                        img_box.w = label_w + 28;
                        if (img_box.w > remaining_w) {
                            img_box.w = remaining_w;
                        }
                    }
                }
                if (img_box.w < 120) {
                    img_box.w = 120;
                }
                img_box.h = image_box_h;
                if (kind == IMAGE_LAYOUT_KIND_FIGURE && scaled_h > 0) {
                    int desired_h = scaled_h + 2;
                    if (desired_h > img_box.h) {
                        img_box.h = desired_h;
                    }
                }

                if (line_y + image_box_h > page.y + page.h - 12) {
                    epub_free_bytes(bytes);
                    break;
                }

                {
                    SDL_Color image_bg;
                    image_bg = st->theme.card;
                    if (st->theme_resolved == THEME_MODE_DARK) {
                        image_bg = (SDL_Color){250, 250, 247, 255};
                    }
                    rounded_box(st->renderer,
                                img_box,
                                kind == IMAGE_LAYOUT_KIND_FIGURE ? 2 : 6,
                                image_bg,
                                st->theme.panel_border,
                                1);
                }

                rw = SDL_RWFromConstMem(bytes, (int)bytes_size);
                if (rw != NULL) {
                    surface = IMG_Load_RW(rw, 1);
                    if (surface != NULL) {
                        texture = SDL_CreateTextureFromSurface(st->renderer, surface);
                        SDL_FreeSurface(surface);
                    }
                }

                if (texture != NULL) {
                    int tw = 0;
                    int th = 0;
                    SDL_Rect dst;
                    float image_scale;

                    SDL_QueryTexture(texture, NULL, NULL, &tw, &th);
                    if (tw > 0 && th > 0) {
                        int inner_pad = kind == IMAGE_LAYOUT_KIND_FIGURE ? 1 : 4;

                        image_scale = (float)(img_box.w - inner_pad) / (float)tw;
                        if (((float)(img_box.h - inner_pad) / (float)th) < image_scale) {
                            image_scale = (float)(img_box.h - inner_pad) / (float)th;
                        }
                        if (image_scale > 1.55f) {
                            image_scale = 1.55f;
                        }
                        if (image_scale <= 0.0f) {
                            image_scale = 0.1f;
                        }

                        dst.w = (int)((float)tw * image_scale);
                        dst.h = (int)((float)th * image_scale);
                        if (dst.w < 1) {
                            dst.w = 1;
                        }
                        if (dst.h < 1) {
                            dst.h = 1;
                        }
                        dst.x = img_box.x + (img_box.w - dst.w) / 2;
                        dst.y = img_box.y + (img_box.h - dst.h) / 2;
                        SDL_RenderCopy(st->renderer, texture, NULL, &dst);
                    }
                    SDL_DestroyTexture(texture);
                } else {
                    draw_text(st->renderer,
                              st->font_small,
                              st->theme.soft,
                              img_box.x + 10,
                              img_box.y + 10,
                              "Image decode failed");
                }

                epub_free_bytes(bytes);
                if (after_text[0] != '\0') {
                    int after_w = measure_text_width(st->font_main, after_text);
                    int after_x = img_box.x + img_box.w + 12;
                    if (after_w > 0 && after_x + after_w <= content_x + content_w && line_y + line_h <= page.y + page.h - 12) {
                        (void)draw_reader_visual_text(st,
                                                      after_x,
                                                      line_y,
                                                      (content_x + content_w) - after_x,
                                                      line_h,
                                                      after_text,
                                                      &after_spacing_extra);
                        y = line_y + (img_box.h > line_h ? img_box.h : line_h) + 8;
                    } else {
                        y = line_y + img_box.h + 6;
                        if (y + line_h <= page.y + page.h - 12) {
                            (void)draw_reader_visual_text(st,
                                                          content_x,
                                                          y,
                                                          content_w,
                                                          line_h,
                                                          after_text,
                                                          &after_spacing_extra);
                            y += line_h;
                            if (after_spacing_extra > 0 && heading_level_from_line(after_text) > 0) {
                                y += after_spacing_extra * line_h;
                            }
                        }
                    }
                } else {
                    y = line_y + img_box.h + 8;
                }

                continue;
            }

            if (after_text[0] != '\0') {
                if (drew_before_inline) {
                    (void)draw_reader_visual_text(st,
                                                  line_x,
                                                  line_y,
                                                  (content_x + content_w) - line_x,
                                                  line_h,
                                                  after_text,
                                                  &after_spacing_extra);
                    y = line_y + line_h;
                    if (after_spacing_extra > 0 && heading_level_from_line(after_text) > 0) {
                        y += after_spacing_extra * line_h;
                    }
                } else {
                    (void)draw_reader_visual_text(st,
                                                  content_x,
                                                  y,
                                                  content_w,
                                                  line_h,
                                                  after_text,
                                                  &after_spacing_extra);
                    y += line_h;
                    if (after_spacing_extra > 0 && heading_level_from_line(after_text) > 0) {
                        y += after_spacing_extra * line_h;
                    }
                }
                continue;
            }

            continue;
        }

        (void)draw_reader_visual_text(st,
                                      content_x,
                                      y,
                                      content_w,
                                      line_h,
                                      line_text,
                                      &line_spacing_extra);
        y += line_h;
        if (line_spacing_extra > 0 && heading_level_from_line(line_text) > 0) {
            y += line_spacing_extra * line_h;
        }
    }

    pagination_free(&layout);

    render_status_bar(st);
}

static void render_file_picker(GuiState *st) {
    int i;
    int row_h;
    int visible;
    int start;
    Rect panel;
    char dir_line[PATH_MAX_LEN + 16];

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, st->theme.ink, 24, 18, "Add EPUB - File Picker");
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              26,
              58,
              "Up/Down select | Enter open/select | Backspace parent | r refresh | / manual path | Esc cancel");

    panel.x = 18;
    panel.y = 92;
    panel.w = st->win_w - 36;
    panel.h = st->win_h - 140;
    rounded_box(st->renderer, panel, 18, st->theme.panel, st->theme.panel_border, 1);

    snprintf(dir_line, sizeof(dir_line), "Directory: %s", st->picker_dir);
    draw_text(st->renderer, st->font_small, st->theme.accent, 34, 106, dir_line);

    if (st->picker_count == 0) {
        draw_text(st->renderer,
                  st->font_main,
                  st->theme.ink,
                  36,
                  140,
                  "No EPUB files in this folder. Navigate into another directory.");
        render_status_bar(st);
        return;
    }

    row_h = 44;
    visible = (st->win_h - 206) / row_h;
    if (visible < 1) {
        visible = 1;
    }

    if (st->picker_selected < st->picker_scroll) {
        st->picker_scroll = st->picker_selected;
    }
    if (st->picker_selected >= st->picker_scroll + visible) {
        st->picker_scroll = st->picker_selected - visible + 1;
    }
    if (st->picker_scroll < 0) {
        st->picker_scroll = 0;
    }

    start = st->picker_scroll;
    for (i = 0; i < visible && (size_t)(start + i) < st->picker_count; ++i) {
        int idx = start + i;
        int y = 132 + i * row_h;
        Rect row = {32, y, st->win_w - 64, row_h - 6};
        const PickerEntry *e = &st->picker_entries[idx];
        char name[PATH_MAX_LEN + 16];

        if (idx == st->picker_selected) {
            rounded_box(st->renderer, row, 12, st->theme.card_active, st->theme.card_border, 1);
        } else {
            rounded_box(st->renderer, row, 12, st->theme.card, st->theme.panel_border, 1);
        }

        snprintf(name, sizeof(name), "%s %s", e->is_dir ? "[DIR]" : "[EPUB]", e->name);
        draw_text(st->renderer, st->font_main, st->theme.ink, row.x + 12, row.y + 10, name);
    }

    render_status_bar(st);
}

static int open_link_picker(GuiState *st) {
    size_t count = 0;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    copy_safe(st->link_source_chapter,
              sizeof(st->link_source_chapter),
              st->runtime.epub.chapter_paths[st->runtime.pos.chapter]);

    if (reader_runtime_collect_links(&st->runtime,
                                     st->link_entries,
                                     EPUB_MAX_LINKS,
                                     &count) != 0) {
        set_status(st, "Failed to collect links");
        return -1;
    }

    if (count == 0) {
        set_status(st, "No hyperlinks in this chapter");
        return 0;
    }

    st->link_count = count;
    st->link_selected = 0;
    st->link_scroll = 0;
    st->screen = GUI_LINK_PICKER;
    return 0;
}

static void clear_image_texture(GuiState *st) {
    if (st == NULL) {
        return;
    }

    if (st->image_texture != NULL) {
        SDL_DestroyTexture(st->image_texture);
        st->image_texture = NULL;
    }

    st->image_texture_w = 0;
    st->image_texture_h = 0;
    st->image_texture_opaque_white_bg = 0;
    st->image_label[0] = '\0';
}

static int open_image_picker(GuiState *st) {
    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    if (ensure_image_entries(st) != 0) {
        set_status(st, "Failed to collect images in chapter");
        return -1;
    }

    if (st->image_count == 0) {
        set_status(st, "No images in this chapter");
        return 0;
    }

    st->image_selected = 0;
    st->image_scroll = 0;
    st->screen = GUI_IMAGE_PICKER;
    return 0;
}

static int open_image_view(GuiState *st, int idx) {
    const EpubImage *img;
    unsigned char *bytes = NULL;
    size_t size = 0;
    SDL_RWops *rw;
    SDL_Surface *surface;

    if (st == NULL || idx < 0 || (size_t)idx >= st->image_count) {
        return -1;
    }

    if (st->renderer == NULL) {
        return -1;
    }

    img = &st->image_entries[(size_t)idx];
    if (reader_runtime_read_image_bytes(&st->runtime, img->path, &bytes, &size) != 0 || bytes == NULL ||
        size == 0) {
        epub_free_bytes(bytes);
        set_status(st, "Failed to load image bytes");
        return -1;
    }

    rw = SDL_RWFromMem(bytes, (int)size);
    if (rw == NULL) {
        epub_free_bytes(bytes);
        set_status(st, "Failed to decode image");
        return -1;
    }

    surface = IMG_Load_RW(rw, 0);
    if (surface == NULL) {
        SDL_RWclose(rw);
        epub_free_bytes(bytes);
        set_status(st, "Unsupported image format");
        return -1;
    }

    clear_image_texture(st);
    st->image_texture = SDL_CreateTextureFromSurface(st->renderer, surface);
    st->image_texture_w = surface->w;
    st->image_texture_h = surface->h;
    st->image_texture_opaque_white_bg = surface_has_dark_opaque_text_like_pixels(surface);
    copy_safe(st->image_label,
              sizeof(st->image_label),
              img->label[0] != '\0' ? img->label : img->path);
    SDL_FreeSurface(surface);
    SDL_RWclose(rw);
    epub_free_bytes(bytes);

    if (st->image_texture == NULL) {
        set_status(st, "Failed to create image texture");
        return -1;
    }

    st->screen = GUI_IMAGE_VIEW;
    return 0;
}

static void render_link_picker(GuiState *st) {
    int i;
    int row_h;
    int visible;
    int start;
    Rect panel;

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, st->theme.ink, 24, 18, "Hyperlink Picker");
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              26,
              58,
              "Up/Down select | Enter open link | Esc close | T TOC | I Index | V images");

    panel.x = 18;
    panel.y = 92;
    panel.w = st->win_w - 36;
    panel.h = st->win_h - 140;
    rounded_box(st->renderer, panel, 18, st->theme.panel, st->theme.panel_border, 1);

    if (st->link_count == 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 36, 140, "No hyperlinks in this chapter.");
        render_status_bar(st);
        return;
    }

    row_h = 44;
    visible = (st->win_h - 206) / row_h;
    if (visible < 1) {
        visible = 1;
    }

    if (st->link_selected < st->link_scroll) {
        st->link_scroll = st->link_selected;
    }
    if (st->link_selected >= st->link_scroll + visible) {
        st->link_scroll = st->link_selected - visible + 1;
    }
    if (st->link_scroll < 0) {
        st->link_scroll = 0;
    }

    start = st->link_scroll;
    for (i = 0; i < visible && (size_t)(start + i) < st->link_count; ++i) {
        int idx = start + i;
        int y = 132 + i * row_h;
        Rect row = {32, y, st->win_w - 64, row_h - 6};
        const EpubLink *e = &st->link_entries[idx];
        const char *label = e->label[0] != '\0' ? e->label : e->href;

        if (idx == st->link_selected) {
            rounded_box(st->renderer, row, 12, st->theme.card_active, st->theme.card_border, 1);
        } else {
            rounded_box(st->renderer, row, 12, st->theme.card, st->theme.panel_border, 1);
        }

        draw_text(st->renderer, st->font_main, st->theme.ink, row.x + 12, row.y + 10, label);
    }

    render_status_bar(st);
}

static void render_image_picker(GuiState *st) {
    int i;
    int row_h;
    int visible;
    int start;
    Rect panel;

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, st->theme.ink, 24, 18, "Image Picker");
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              26,
              58,
              "Up/Down select | Enter view image | Esc close");

    panel.x = 18;
    panel.y = 92;
    panel.w = st->win_w - 36;
    panel.h = st->win_h - 140;
    rounded_box(st->renderer, panel, 18, st->theme.panel, st->theme.panel_border, 1);

    if (st->image_count == 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 36, 140, "No images in this chapter.");
        render_status_bar(st);
        return;
    }

    row_h = 44;
    visible = (st->win_h - 206) / row_h;
    if (visible < 1) {
        visible = 1;
    }

    if (st->image_selected < st->image_scroll) {
        st->image_scroll = st->image_selected;
    }
    if (st->image_selected >= st->image_scroll + visible) {
        st->image_scroll = st->image_selected - visible + 1;
    }
    if (st->image_scroll < 0) {
        st->image_scroll = 0;
    }

    start = st->image_scroll;
    for (i = 0; i < visible && (size_t)(start + i) < st->image_count; ++i) {
        int idx = start + i;
        int y = 132 + i * row_h;
        Rect row = {32, y, st->win_w - 64, row_h - 6};
        const EpubImage *e = &st->image_entries[idx];
        const char *label = e->label[0] != '\0' ? e->label : e->path;

        if (idx == st->image_selected) {
            rounded_box(st->renderer, row, 12, st->theme.card_active, st->theme.card_border, 1);
        } else {
            rounded_box(st->renderer, row, 12, st->theme.card, st->theme.panel_border, 1);
        }

        draw_text(st->renderer, st->font_main, st->theme.ink, row.x + 12, row.y + 10, label);
    }

    render_status_bar(st);
}

static void render_image_view(GuiState *st) {
    Rect panel;
    float scale;
    int draw_w;
    int draw_h;
    SDL_Rect dst;

    draw_gradient_bg(st);

    draw_text(st->renderer, st->font_title, st->theme.ink, 24, 18, "Image View");
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              26,
              58,
              "Esc: back to reader | Left/Right: prev/next image");

    panel.x = 18;
    panel.y = 92;
    panel.w = st->win_w - 36;
    panel.h = st->win_h - 140;
    rounded_box(st->renderer, panel, 18, st->theme.panel, st->theme.panel_border, 1);

    if (st->image_texture == NULL || st->image_texture_w <= 0 || st->image_texture_h <= 0) {
        draw_text(st->renderer, st->font_main, st->theme.ink, 36, 140, "No image loaded.");
        render_status_bar(st);
        return;
    }

    draw_text(st->renderer,
              st->font_small,
              st->theme.accent,
              34,
              108,
              st->image_label[0] != '\0' ? st->image_label : "(image)");

    {
        int inner_x = panel.x + 14;
        int inner_y = panel.y + 34;
        int inner_w = panel.w - 28;
        int inner_h = panel.h - 44;
        SDL_Color image_bg = st->theme.card;
        Rect frame;

        if (st->theme_resolved == THEME_MODE_DARK && st->image_texture_opaque_white_bg) {
            image_bg = (SDL_Color){252, 252, 248, 255};
        }

        frame.x = inner_x;
        frame.y = inner_y;
        frame.w = inner_w;
        frame.h = inner_h;
        rounded_box(st->renderer, frame, 10, image_bg, st->theme.panel_border, 1);

        scale = (float)(inner_w - 6) / (float)st->image_texture_w;
        if (((float)(inner_h - 6) / (float)st->image_texture_h) < scale) {
            scale = (float)(inner_h - 6) / (float)st->image_texture_h;
        }

        if (scale > 1.65f) {
            scale = 1.65f;
        }
        if (scale <= 0.0f) {
            scale = 0.1f;
        }

        draw_w = int_clamp((int)((float)st->image_texture_w * scale), 1, inner_w - 2);
        draw_h = int_clamp((int)((float)st->image_texture_h * scale), 1, inner_h - 2);
        dst.x = inner_x + (inner_w - draw_w) / 2;
        dst.y = inner_y + (inner_h - draw_h) / 2;
        dst.w = draw_w;
        dst.h = draw_h;
    }

    SDL_RenderCopy(st->renderer, st->image_texture, NULL, &dst);
    render_status_bar(st);
}

static void open_toc_or_index(GuiState *st, const char *kind) {
    if (reader_runtime_open_special(st->lib, &st->runtime, kind) != 0) {
        if (strcmp(kind, "toc") == 0) {
            set_status(st, "No table of contents chapter found");
        } else {
            set_status(st, "No index chapter found");
        }
        return;
    }

    st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
    reader_clear_cache(st);
    st->image_count = 0;
    st->screen = GUI_READER;
    if (strcmp(kind, "toc") == 0) {
        set_status(st, "Opened table of contents");
    } else {
        set_status(st, "Opened index");
    }
}

static void render_prompt_overlay(GuiState *st) {
    Rect panel = {st->win_w / 2 - 280, st->win_h / 2 - 98, 560, 196};
    char line[PATH_MAX_LEN + 8];

    if (st->prompt_return_screen == GUI_READER) {
        render_reader(st);
    } else if (st->prompt_return_screen == GUI_FILE_PICKER) {
        render_file_picker(st);
    } else {
        render_library(st);
    }

    SDL_SetRenderDrawBlendMode(st->renderer, SDL_BLENDMODE_BLEND);
    rect_fill(st->renderer, (Rect){0, 0, st->win_w, st->win_h}, st->theme.overlay);

    rounded_box(st->renderer,
                panel,
                18,
                st->theme.prompt_panel,
                st->theme.prompt_border,
                1);

    draw_text(st->renderer, st->font_main, st->theme.ink, panel.x + 16, panel.y + 18, st->prompt_label);
    draw_text(st->renderer,
              st->font_small,
              st->theme.soft,
              panel.x + 16,
              panel.y + 46,
              "Enter confirm | Esc cancel | Backspace delete");

    snprintf(line, sizeof(line), "> %s", st->prompt_buffer);
    draw_text(st->renderer, st->font_main, st->theme.ink, panel.x + 16, panel.y + 92, line);

    render_status_bar(st);
}

static void handle_drop_file(GuiState *st, const char *path) {
    if (path == NULL || st == NULL) {
        return;
    }

    add_book_from_path(st, path);
}

static void open_selected_book(GuiState *st) {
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
    st->image_count = 0;
    st->screen = GUI_READER;
    set_status(st, "Opened book");
}

static void close_current_book(GuiState *st) {
    if (st == NULL || !st->has_runtime) {
        return;
    }

    reader_runtime_save_position(st->lib, &st->runtime);
    clear_image_texture(st);
    reader_clear_cache(st);
    st->has_runtime = 0;
    st->image_count = 0;
    st->screen = GUI_LIBRARY;
    set_status(st, "Closed book");
}

static void handle_library_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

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
        open_file_picker(st);
        return;
    }

    if (key == SDLK_t) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            return;
        }

        st->has_runtime = 1;
        open_toc_or_index(st, "toc");
        return;
    }

    if (key == SDLK_i) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            return;
        }

        st->has_runtime = 1;
        open_toc_or_index(st, "index");
        return;
    }

    if (key == SDLK_SLASH) {
        open_prompt(st, GUI_PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (key == SDLK_m) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
        } else {
            char msg[256];
            BookRecord *book = &st->lib->books[st->selected];
            snprintf(msg, sizeof(msg), "Book has %zu bookmarks", book->bookmark_count);
            set_status(st, msg);
        }
        return;
    }

    if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_o) {
        open_selected_book(st);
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
        pos += (size_t)snprintf(msg + pos,
                                sizeof(msg) - pos,
                                "%s%s",
                                (i == 0) ? "" : ", ",
                                st->runtime.book->bookmarks[i].name);
    }

    set_status(st, msg);
}

static void handle_reader_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

    if (!st->has_runtime) {
        st->screen = GUI_LIBRARY;
        return;
    }

    if (key == SDLK_q && running != NULL) {
        close_current_book(st);
        return;
    }

    if (key == SDLK_ESCAPE) {
        reader_runtime_save_position(st->lib, &st->runtime);
        clear_image_texture(st);
        st->screen = GUI_LIBRARY;
        return;
    }

    if (key == SDLK_UP) {
        if (st->runtime.pos.chapter > 0) {
            if (reader_runtime_goto_chapter(st->lib,
                                            &st->runtime,
                                            st->runtime.pos.chapter - 1) != 0) {
                set_status(st, "Failed to open previous chapter");
            } else {
                st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
                reader_clear_cache(st);
                st->screen = GUI_READER;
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
                st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
                reader_clear_cache(st);
                st->screen = GUI_READER;
            }
        }
        return;
    }

    {
        size_t max_lines;
        size_t max_cols;

        {
            int line_h = TTF_FontLineSkip(st->font_main);
            int lines = 1;
            if (line_h <= 0) {
                line_h = 22;
            }
            lines = (st->win_h - 214) / line_h;
            if (lines < 1) {
                lines = 1;
            }

            max_lines = (size_t)lines;
            max_cols = (size_t)((st->win_w - 68) / 10);
            if (max_cols < 12) {
                max_cols = 12;
            }
        }

        if (key == SDLK_RIGHT || key == SDLK_SPACE || key == SDLK_PAGEDOWN) {
            size_t chapter_before = st->runtime.pos.chapter;
            int rc = reader_runtime_next_layout(st->lib, &st->runtime, max_lines, max_cols);
            if (rc == 1) {
                set_status(st, "End of book");
            } else if (rc != 0) {
                set_status(st, "Failed to go next");
            }

            if (chapter_before != st->runtime.pos.chapter) {
                reader_clear_cache(st);
                st->image_count = 0;
                st->screen = GUI_READER;
            }
            return;
        }

        if (key == SDLK_LEFT || key == SDLK_PAGEUP) {
            size_t chapter_before = st->runtime.pos.chapter;
            int rc = reader_runtime_prev_layout(st->lib, &st->runtime, max_lines, max_cols);
            if (rc == 1) {
                set_status(st, "At start of book");
            } else if (rc != 0) {
                set_status(st, "Failed to go previous");
            }

            if (chapter_before != st->runtime.pos.chapter) {
                reader_clear_cache(st);
                st->image_count = 0;
                st->screen = GUI_READER;
            }
            return;
        }
    }

    if (key == SDLK_b) {
        open_prompt(st, GUI_PROMPT_BOOKMARK, "Bookmark name:");
        return;
    }

    if (key == SDLK_l) {
        open_link_picker(st);
        return;
    }

    if (key == SDLK_v) {
        clear_image_texture(st);
        open_image_picker(st);
        return;
    }

    if (key == SDLK_t) {
        open_toc_or_index(st, "toc");
        return;
    }

    if (key == SDLK_i) {
        open_toc_or_index(st, "index");
        return;
    }

    if (key == SDLK_j) {
        open_prompt(st, GUI_PROMPT_JUMP, "Jump to bookmark:");
        return;
    }

    if (key == SDLK_m) {
        st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        show_reader_bookmark_names(st);
    }
}

static void picker_select_current(GuiState *st) {
    const PickerEntry *e;

    if (st->picker_count == 0 || st->picker_selected < 0 ||
        (size_t)st->picker_selected >= st->picker_count) {
        set_status(st, "Nothing selected");
        return;
    }

    e = &st->picker_entries[st->picker_selected];
    if (e->is_dir) {
        if (load_picker_entries(st, e->path) != 0) {
            set_status(st, "Could not open directory");
        }
        return;
    }

    if (add_book_from_path(st, e->path) == 0) {
        st->screen = GUI_LIBRARY;
    }
}

static void handle_file_picker_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

    if ((void)running, key == SDLK_q) {
        close_current_book(st);
        return;
    }

    if (key == SDLK_ESCAPE) {
        st->screen = GUI_LIBRARY;
        return;
    }

    if (key == SDLK_BACKSPACE) {
        char parent[PATH_MAX_LEN];
        parent_dir_of(st->picker_dir, parent, sizeof(parent));
        if (load_picker_entries(st, parent) != 0) {
            set_status(st, "Could not open parent directory");
        }
        return;
    }

    if (key == SDLK_UP) {
        if (st->picker_selected > 0) {
            st->picker_selected--;
        }
        return;
    }

    if (key == SDLK_DOWN) {
        if ((size_t)(st->picker_selected + 1) < st->picker_count) {
            st->picker_selected++;
        }
        return;
    }

    if (key == SDLK_PAGEUP) {
        st->picker_selected -= 12;
        if (st->picker_selected < 0) {
            st->picker_selected = 0;
        }
        return;
    }

    if (key == SDLK_PAGEDOWN) {
        st->picker_selected += 12;
        if ((size_t)st->picker_selected >= st->picker_count) {
            st->picker_selected = (int)st->picker_count - 1;
        }
        if (st->picker_selected < 0) {
            st->picker_selected = 0;
        }
        return;
    }

    if (key == SDLK_SLASH) {
        open_prompt(st, GUI_PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (key == SDLK_r) {
        if (load_picker_entries(st, st->picker_dir) != 0) {
            set_status(st, "Could not refresh directory");
        }
        return;
    }

    if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_a) {
        picker_select_current(st);
    }
}

static void handle_link_picker_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

    if ((void)running, key == SDLK_q) {
        close_current_book(st);
        return;
    }

    if (key == SDLK_ESCAPE) {
        st->screen = GUI_READER;
        return;
    }

    if (key == SDLK_UP) {
        if (st->link_selected > 0) {
            st->link_selected--;
        }
        return;
    }

    if (key == SDLK_DOWN) {
        if ((size_t)(st->link_selected + 1) < st->link_count) {
            st->link_selected++;
        }
        return;
    }

    if (key == SDLK_t) {
        open_toc_or_index(st, "toc");
        return;
    }

    if (key == SDLK_i) {
        open_toc_or_index(st, "index");
        return;
    }

    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        if (st->link_count == 0 || st->link_selected < 0 ||
            (size_t)st->link_selected >= st->link_count) {
            set_status(st, "No link selected");
            return;
        }

        if (reader_runtime_open_link(st->lib,
                                     &st->runtime,
                                     st->link_source_chapter,
                                     st->link_entries[st->link_selected].href) != 0) {
            set_status(st, "Failed to open link target");
            return;
        }

        st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        reader_clear_cache(st);
        st->image_count = 0;
        st->screen = GUI_READER;
        set_status(st, "Opened link target");
    }
}

static void handle_image_picker_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

    if ((void)running, key == SDLK_q) {
        close_current_book(st);
        return;
    }

    if (key == SDLK_ESCAPE) {
        clear_image_texture(st);
        set_status(st, "Closed image view");
        st->screen = GUI_READER;
        return;
    }

    if (key == SDLK_UP) {
        if (st->image_selected > 0) {
            st->image_selected--;
        }
        return;
    }

    if (key == SDLK_DOWN) {
        if ((size_t)(st->image_selected + 1) < st->image_count) {
            st->image_selected++;
        }
        return;
    }

    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        if (st->image_count == 0 || st->image_selected < 0 ||
            (size_t)st->image_selected >= st->image_count) {
            set_status(st, "No image selected");
            return;
        }

        if (open_image_view(st, st->image_selected) != 0) {
            return;
        }

        set_status(st, "Opened image");
    }
}

static void handle_image_view_key(GuiState *st, SDL_Keycode key, int *running) {
    if (handle_theme_hotkeys(st, key)) {
        return;
    }

    if ((void)running, key == SDLK_q) {
        clear_image_texture(st);
        set_status(st, "Closed image view");
        st->screen = GUI_READER;
        return;
    }

    if (key == SDLK_ESCAPE) {
        clear_image_texture(st);
        set_status(st, "Closed image view");
        st->screen = GUI_READER;
        return;
    }

    if (key == SDLK_UP || key == SDLK_LEFT) {
        int next = st->image_selected - 1;
        if (next >= 0) {
            st->image_selected = next;
            (void)open_image_view(st, st->image_selected);
        }
        return;
    }

    if (key == SDLK_DOWN || key == SDLK_RIGHT) {
        int next = st->image_selected + 1;
        if ((size_t)next < st->image_count) {
            st->image_selected = next;
            (void)open_image_view(st, st->image_selected);
        }
        return;
    }
}

static int link_picker_row_at(const GuiState *st, int x, int y) {
    int row_h = 44;
    int top = 132;
    int left = 32;
    int width;
    int max_rows;
    int local_row;
    int idx;

    if (st == NULL) {
        return -1;
    }

    width = st->win_w - 64;
    if (x < left || x >= left + width || y < top) {
        return -1;
    }

    max_rows = (st->win_h - 206) / row_h;
    if (max_rows < 1) {
        max_rows = 1;
    }

    local_row = (y - top) / row_h;
    if (local_row < 0 || local_row >= max_rows) {
        return -1;
    }

    idx = st->link_scroll + local_row;
    if (idx < 0 || (size_t)idx >= st->link_count) {
        return -1;
    }

    return idx;
}

static void handle_link_picker_mouse(GuiState *st, const SDL_Event *e) {
    int idx;

    if (st == NULL || e == NULL || e->type != SDL_MOUSEBUTTONDOWN ||
        e->button.button != SDL_BUTTON_LEFT) {
        return;
    }

    idx = link_picker_row_at(st, e->button.x, e->button.y);
    if (idx < 0) {
        return;
    }

    st->link_selected = idx;

    if (reader_runtime_open_link(st->lib,
                                 &st->runtime,
                                 st->link_source_chapter,
                                 st->link_entries[(size_t)idx].href) != 0) {
        set_status(st, "Failed to open link target");
        return;
    }

    st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
    reader_clear_cache(st);
    st->image_count = 0;
    st->screen = GUI_READER;
    set_status(st, "Opened link target");
}

static int library_row_at(const GuiState *st, int x, int y) {
    int row_h = 60;
    int top = 112;
    int left = 34;
    int width = st->win_w - 430;
    int visible_rows;
    int local;
    int idx;

    if (st == NULL) {
        return -1;
    }

    if (x < left || x >= left + width || y < top) {
        return -1;
    }

    visible_rows = (st->win_h - 190) / row_h;
    if (visible_rows < 1) {
        visible_rows = 1;
    }

    local = (y - top) / row_h;
    if (local < 0 || local >= visible_rows) {
        return -1;
    }

    idx = st->list_scroll + local;
    if (idx < 0 || (size_t)idx >= st->lib->count) {
        return -1;
    }

    return idx;
}

static int picker_row_at(const GuiState *st, int x, int y) {
    int row_h = 44;
    int top = 132;
    int left = 32;
    int width = st->win_w - 64;
    int visible;
    int local;
    int idx;

    if (st == NULL) {
        return -1;
    }
    if (x < left || x >= left + width || y < top) {
        return -1;
    }

    visible = (st->win_h - 206) / row_h;
    if (visible < 1) {
        visible = 1;
    }

    local = (y - top) / row_h;
    if (local < 0 || local >= visible) {
        return -1;
    }

    idx = st->picker_scroll + local;
    if (idx < 0 || (size_t)idx >= st->picker_count) {
        return -1;
    }

    return idx;
}

static int image_picker_row_at(const GuiState *st, int x, int y) {
    int row_h = 44;
    int top = 132;
    int left = 32;
    int width = st->win_w - 64;
    int visible;
    int local;
    int idx;

    if (st == NULL) {
        return -1;
    }
    if (x < left || x >= left + width || y < top) {
        return -1;
    }

    visible = (st->win_h - 206) / row_h;
    if (visible < 1) {
        visible = 1;
    }

    local = (y - top) / row_h;
    if (local < 0 || local >= visible) {
        return -1;
    }

    idx = st->image_scroll + local;
    if (idx < 0 || (size_t)idx >= st->image_count) {
        return -1;
    }

    return idx;
}

static void handle_library_mouse(GuiState *st, const SDL_Event *e) {
    int idx;

    if (st == NULL || e == NULL || e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) {
        return;
    }

    idx = library_row_at(st, e->button.x, e->button.y);
    if (idx < 0) {
        return;
    }

    st->selected = idx;
    if (e->button.clicks >= 2) {
        open_selected_book(st);
    }
}

static void handle_file_picker_mouse(GuiState *st, const SDL_Event *e) {
    int idx;

    if (st == NULL || e == NULL || e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) {
        return;
    }

    idx = picker_row_at(st, e->button.x, e->button.y);
    if (idx < 0) {
        return;
    }

    st->picker_selected = idx;
    if (e->button.clicks >= 2) {
        picker_select_current(st);
    }
}

static void handle_image_picker_mouse(GuiState *st, const SDL_Event *e) {
    int idx;

    if (st == NULL || e == NULL || e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) {
        return;
    }

    idx = image_picker_row_at(st, e->button.x, e->button.y);
    if (idx < 0) {
        return;
    }

    st->image_selected = idx;
    if (e->button.clicks >= 2) {
        (void)open_image_view(st, st->image_selected);
    }
}

static void handle_reader_mouse(GuiState *st, const SDL_Event *e, int *running) {
    if (st == NULL || e == NULL || e->type != SDL_MOUSEBUTTONDOWN || e->button.button != SDL_BUTTON_LEFT) {
        return;
    }

    if (e->button.y < 92) {
        if (e->button.x < st->win_w / 2) {
            handle_reader_key(st, SDLK_LEFT, running);
        } else {
            handle_reader_key(st, SDLK_RIGHT, running);
        }
        return;
    }

    if (e->button.clicks >= 2) {
        handle_reader_key(st, SDLK_v, running);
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

int ui_sdl_run(Library *lib, const char *font_override, const char *theme_override) {
    GuiState st;
    int running = 1;
    SDL_Event e;
    const char *home;
    char cwd[PATH_MAX_LEN];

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
    st.theme_mode = parse_theme_mode(theme_override);

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL init failed: %s\n", SDL_GetError());
        return -1;
    }

    if (TTF_Init() != 0) {
        fprintf(stderr, "SDL_ttf init failed: %s\n", TTF_GetError());
        SDL_Quit();
        return -1;
    }

    if ((IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG | IMG_INIT_TIF | IMG_INIT_WEBP) &
         (IMG_INIT_JPG | IMG_INIT_PNG)) == 0) {
        fprintf(stderr, "SDL_image init warning: %s\n", IMG_GetError());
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

    apply_theme_palette(&st);

#if defined(_WIN32)
    home = getenv("USERPROFILE");
#else
    home = getenv("HOME");
#endif
    if (home != NULL && home[0] != '\0') {
        copy_safe(st.picker_dir, sizeof(st.picker_dir), home);
    } else if (getcwd(cwd, sizeof(cwd)) != NULL) {
        copy_safe(st.picker_dir, sizeof(st.picker_dir), cwd);
    } else {
#if defined(_WIN32)
        copy_safe(st.picker_dir, sizeof(st.picker_dir), "C:\\");
#else
        copy_safe(st.picker_dir, sizeof(st.picker_dir), "/");
#endif
    }

    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    set_status(&st, "Ready. Press A to open file picker or drag/drop an EPUB.");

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
                    handle_reader_key(&st, e.key.keysym.sym, &running);
                } else if (st.screen == GUI_FILE_PICKER) {
                    handle_file_picker_key(&st, e.key.keysym.sym, &running);
                } else if (st.screen == GUI_LINK_PICKER) {
                    handle_link_picker_key(&st, e.key.keysym.sym, &running);
                } else if (st.screen == GUI_IMAGE_PICKER) {
                    handle_image_picker_key(&st, e.key.keysym.sym, &running);
                } else if (st.screen == GUI_IMAGE_VIEW) {
                    handle_image_view_key(&st, e.key.keysym.sym, &running);
                }
            } else if (e.type == SDL_MOUSEBUTTONDOWN) {
                if (st.screen == GUI_LIBRARY) {
                    handle_library_mouse(&st, &e);
                } else if (st.screen == GUI_FILE_PICKER) {
                    handle_file_picker_mouse(&st, &e);
                } else if (st.screen == GUI_LINK_PICKER) {
                    handle_link_picker_mouse(&st, &e);
                } else if (st.screen == GUI_IMAGE_PICKER) {
                    handle_image_picker_mouse(&st, &e);
                } else if (st.screen == GUI_READER) {
                    handle_reader_mouse(&st, &e, &running);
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
        } else if (st.screen == GUI_FILE_PICKER) {
            render_file_picker(&st);
        } else if (st.screen == GUI_LINK_PICKER) {
            render_link_picker(&st);
        } else if (st.screen == GUI_IMAGE_PICKER) {
            render_image_picker(&st);
        } else if (st.screen == GUI_IMAGE_VIEW) {
            render_image_view(&st);
        } else {
            render_prompt_overlay(&st);
        }

        SDL_RenderPresent(st.renderer);
    }

    reader_clear_cache(&st);
    clear_image_texture(&st);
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
    IMG_Quit();
    SDL_Quit();
    return 0;
}
