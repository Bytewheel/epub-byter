#include "ui_ncurses.h"

#include "library_actions.h"
#include "image_layout.h"
#include "pagination.h"
#include "reader_position.h"
#include "reader_runtime.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(BYTEWHEEL_ENABLE_SIXEL)
#if defined(_WIN32)
#include <SDL.h>
#include <SDL_image.h>
#else
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#endif
#include <sixel.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define PICKER_MAX_ENTRIES 2048
#define LINK_MAX_ENTRIES 512

typedef struct {
    char name[PATH_MAX_LEN];
    char path[PATH_MAX_LEN];
    int is_dir;
} PickerEntry;

typedef enum {
    SCREEN_LIBRARY = 0,
    SCREEN_READER = 1,
    SCREEN_PROMPT = 2,
    SCREEN_FILE_PICKER = 3,
    SCREEN_LINK_PICKER = 4,
    SCREEN_IMAGE_PICKER = 5
} ScreenMode;

typedef struct {
    Library *lib;
    ScreenMode mode;
    ScreenMode prompt_return_mode;
    int selected;
    int status_timeout;
    char status[256];
    ReaderRuntime runtime;
    int has_runtime;
    char prompt_label[64];
    char prompt_buffer[PATH_MAX_LEN];
    size_t prompt_len;
    int prompt_action;

    char picker_dir[PATH_MAX_LEN];
    PickerEntry picker_entries[PICKER_MAX_ENTRIES];
    size_t picker_count;
    int picker_selected;
    int picker_scroll;

    EpubLink link_entries[LINK_MAX_ENTRIES];
    size_t link_count;
    int link_selected;
    int link_scroll;
    char link_source_chapter[PATH_MAX_LEN];

    EpubImage image_entries[EPUB_MAX_IMAGES];
    size_t image_count;
    int image_selected;
    int image_scroll;
#if defined(BYTEWHEEL_ENABLE_SIXEL)
    int sixel_enabled;
#endif
} NcursesState;

typedef struct {
    const EpubImage *img;
    int row;
    int width_px;
    int height_px;
    int base_rows;
    char context_before[128];
    char context_after[128];
} PendingInlineImage;

#if defined(BYTEWHEEL_ENABLE_SIXEL)
typedef struct {
    int row;
    int col;
    int rows;
    int cols;
} InlineImageArea;
#endif

enum {
    PROMPT_ADD_BOOK = 1,
    PROMPT_BOOKMARK_NAME = 2,
    PROMPT_JUMP_BOOKMARK = 3
};

#if defined(BYTEWHEEL_ENABLE_SIXEL)
static int init_sixel_image_backend(void) {
    static int state = -1;
    int flags;

    if (state >= 0) {
        return state == 1 ? 0 : -1;
    }

    flags = IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG | IMG_INIT_TIF | IMG_INIT_WEBP);
    if (flags == 0) {
        state = 0;
        return -1;
    }

    state = 1;
    return 0;
}

static int terminal_is_kitty(void) {
    const char *term;

    if (getenv("KITTY_WINDOW_ID") != NULL || getenv("KITTY_PID") != NULL) {
        return 1;
    }

    term = getenv("TERM");
    if (term != NULL && strstr(term, "kitty") != NULL) {
        return 1;
    }

    return 0;
}

static size_t base64_encode_bytes(const unsigned char *src,
                                  size_t src_len,
                                  char *dst,
                                  size_t dst_size) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t in_pos = 0;
    size_t out_pos = 0;

    if (src == NULL || dst == NULL || dst_size == 0) {
        return 0;
    }

    while (in_pos + 3 <= src_len) {
        unsigned int triple = ((unsigned int)src[in_pos] << 16) |
                              ((unsigned int)src[in_pos + 1] << 8) |
                              (unsigned int)src[in_pos + 2];

        if (out_pos + 5 > dst_size) {
            break;
        }

        dst[out_pos++] = table[(triple >> 18) & 0x3F];
        dst[out_pos++] = table[(triple >> 12) & 0x3F];
        dst[out_pos++] = table[(triple >> 6) & 0x3F];
        dst[out_pos++] = table[triple & 0x3F];
        in_pos += 3;
    }

    if (in_pos < src_len) {
        unsigned int a = (unsigned int)src[in_pos++];
        unsigned int b = in_pos < src_len ? (unsigned int)src[in_pos] : 0;

        if (out_pos + 5 <= dst_size) {
            dst[out_pos++] = table[(a >> 2) & 0x3F];
            dst[out_pos++] = table[((a & 0x03) << 4) | ((b >> 4) & 0x0F)];
            if (in_pos < src_len) {
                dst[out_pos++] = table[(b & 0x0F) << 2];
                dst[out_pos++] = '=';
            } else {
                dst[out_pos++] = '=';
                dst[out_pos++] = '=';
            }
        }
    }

    dst[out_pos] = '\0';
    return out_pos;
}

static int kitty_draw_rgb24(const unsigned char *pixels,
                            int image_width,
                            int image_height,
                            int width_px,
                            int height_px) {
    size_t total_bytes;
    size_t sent = 0;
    int first = 1;

    if (pixels == NULL || image_width <= 0 || image_height <= 0) {
        return -1;
    }

    total_bytes = (size_t)image_width * (size_t)image_height * 3;
    if (total_bytes == 0) {
        return -1;
    }

    (void)width_px;
    (void)height_px;

    while (sent < total_bytes) {
        size_t chunk = total_bytes - sent;
        char encoded[4097];
        size_t encoded_len;
        int more;

        if (chunk > 3072) {
            chunk = 3072;
        }

        encoded_len = base64_encode_bytes(pixels + sent,
                                          chunk,
                                          encoded,
                                          sizeof(encoded));
        if (encoded_len == 0) {
            return -1;
        }

        more = (sent + chunk < total_bytes) ? 1 : 0;
        if (first) {
            printf("\x1b_Ga=T,f=24,s=%d,v=%d,m=%d;%s\x1b\\",
                   image_width,
                   image_height,
                   more,
                   encoded);
            first = 0;
        } else {
            printf("\x1b_Gm=%d;%s\x1b\\", more, encoded);
        }

        sent += chunk;
    }

    fflush(stdout);
    return 0;
}

static int decode_image_bytes_rgb24(const unsigned char *data,
                                    size_t data_size,
                                    int max_width_px,
                                    int max_height_px,
                                    unsigned char **pixels_out,
                                    int *width_out,
                                    int *height_out) {
    SDL_RWops *rw;
    SDL_Surface *decoded;
    SDL_Surface *rgb;
    SDL_Surface *final_surface;
    SDL_Surface *scaled = NULL;
    unsigned char *pixels;
    size_t row_bytes;
    size_t total_bytes;
    int y;

    if (data == NULL || data_size == 0 || pixels_out == NULL || width_out == NULL || height_out == NULL) {
        return -1;
    }

    *pixels_out = NULL;
    *width_out = 0;
    *height_out = 0;

    if (init_sixel_image_backend() != 0) {
        return -1;
    }

    rw = SDL_RWFromConstMem(data, (int)data_size);
    if (rw == NULL) {
        return -1;
    }

    decoded = IMG_Load_RW(rw, 1);
    if (decoded == NULL) {
        return -1;
    }

    rgb = SDL_ConvertSurfaceFormat(decoded, SDL_PIXELFORMAT_RGB24, 0);
    SDL_FreeSurface(decoded);
    if (rgb == NULL || rgb->w <= 0 || rgb->h <= 0) {
        if (rgb != NULL) {
            SDL_FreeSurface(rgb);
        }
        return -1;
    }

    final_surface = rgb;
    if (max_width_px > 0 || max_height_px > 0) {
        float scale_x = 1000.0f;
        float scale_y = 1000.0f;
        float scale;
        int target_w;
        int target_h;

        if (max_width_px > 0) {
            scale_x = (float)max_width_px / (float)rgb->w;
        }
        if (max_height_px > 0) {
            scale_y = (float)max_height_px / (float)rgb->h;
        }

        scale = scale_x < scale_y ? scale_x : scale_y;
        if (scale > 1.85f) {
            scale = 1.85f;
        }
        if (scale < 0.10f) {
            scale = 0.10f;
        }

        if (scale < 0.99f || scale > 1.01f) {
            target_w = (int)((float)rgb->w * scale);
            target_h = (int)((float)rgb->h * scale);
            if (target_w < 1) {
                target_w = 1;
            }
            if (target_h < 1) {
                target_h = 1;
            }

            scaled = SDL_CreateRGBSurfaceWithFormat(0,
                                                    target_w,
                                                    target_h,
                                                    24,
                                                    SDL_PIXELFORMAT_RGB24);
            if (scaled == NULL || SDL_BlitScaled(rgb, NULL, scaled, NULL) != 0) {
                if (scaled != NULL) {
                    SDL_FreeSurface(scaled);
                }
                SDL_FreeSurface(rgb);
                return -1;
            }

            SDL_FreeSurface(rgb);
            final_surface = scaled;
        }
    }

    row_bytes = (size_t)final_surface->w * 3;
    total_bytes = row_bytes * (size_t)final_surface->h;
    pixels = (unsigned char *)malloc(total_bytes);
    if (pixels == NULL) {
        SDL_FreeSurface(final_surface);
        return -1;
    }

    for (y = 0; y < final_surface->h; ++y) {
        memcpy(pixels + (size_t)y * row_bytes,
               (unsigned char *)final_surface->pixels + (size_t)y * (size_t)final_surface->pitch,
               row_bytes);
    }

    *pixels_out = pixels;
    *width_out = final_surface->w;
    *height_out = final_surface->h;
    SDL_FreeSurface(final_surface);
    return 0;
}

static int sixel_draw_image_bytes(const unsigned char *data,
                                  size_t data_size,
                                  int width_px,
                                  int height_px) {
    sixel_encoder_t *encoder = NULL;
    SIXELSTATUS st;
    unsigned char *pixels = NULL;
    int image_width;
    int image_height;

    if (data == NULL || data_size == 0) {
        return -1;
    }

    if (decode_image_bytes_rgb24(data,
                                 data_size,
                                 width_px,
                                 height_px,
                                 &pixels,
                                 &image_width,
                                 &image_height) != 0 ||
        pixels == NULL || image_width <= 0 || image_height <= 0) {
        free(pixels);
        return -1;
    }

    if (terminal_is_kitty()) {
        int rc = kitty_draw_rgb24(pixels, image_width, image_height, width_px, height_px);
        free(pixels);
        return rc;
    }

    st = sixel_encoder_new(&encoder, NULL);
    if (SIXEL_FAILED(st) || encoder == NULL) {
        free(pixels);
        return -1;
    }

    (void)width_px;
    (void)height_px;

    st = sixel_encoder_setopt(encoder, SIXEL_OPTFLAG_OUTPUT, "-");
    if (SIXEL_FAILED(st)) {
        free(pixels);
        sixel_encoder_unref(encoder);
        return -1;
    }

    if (getenv("TMUX") != NULL || getenv("STY") != NULL) {
        (void)sixel_encoder_setopt(encoder, SIXEL_OPTFLAG_PENETRATE, NULL);
    }

    st = sixel_encoder_encode_bytes(encoder,
                                    pixels,
                                    image_width,
                                    image_height,
                                    SIXEL_PIXELFORMAT_RGB888,
                                    NULL,
                                    0);
    free(pixels);
    sixel_encoder_unref(encoder);
    if (SIXEL_FAILED(st)) {
        return -1;
    }

    fflush(stdout);
    return 0;
}

static int probe_image_size(const unsigned char *data,
                            size_t data_size,
                            int *width_out,
                            int *height_out) {
    SDL_RWops *rw;
    SDL_Surface *decoded;

    if (width_out == NULL || height_out == NULL || data == NULL || data_size == 0) {
        return -1;
    }

    *width_out = 0;
    *height_out = 0;

    if (init_sixel_image_backend() != 0) {
        return -1;
    }

    rw = SDL_RWFromConstMem(data, (int)data_size);
    if (rw == NULL) {
        return -1;
    }

    decoded = IMG_Load_RW(rw, 1);
    if (decoded == NULL || decoded->w <= 0 || decoded->h <= 0) {
        if (decoded != NULL) {
            SDL_FreeSurface(decoded);
        }
        return -1;
    }

    *width_out = decoded->w;
    *height_out = decoded->h;
    SDL_FreeSurface(decoded);
    return 0;
}

static int estimate_ncurses_image_cell_rows(const unsigned char *data,
                                            size_t data_size,
                                            int cols,
                                            int rows,
                                            int base_rows,
                                            ImageLayoutKind kind) {
    int image_w = 0;
    int image_h = 0;
    int min_rows;
    int max_rows;
    int target_rows;

    if (rows <= 6) {
        return base_rows;
    }

    min_rows = 4;
    max_rows = rows - 6;
    if (max_rows < min_rows) {
        max_rows = min_rows;
    }

    target_rows = base_rows;
    if (target_rows < min_rows) {
        target_rows = min_rows;
    }
    if (target_rows > max_rows) {
        target_rows = max_rows;
    }

    if (probe_image_size(data, data_size, &image_w, &image_h) == 0 && image_w > 0 && image_h > 0) {
        int width_px = (cols > 20 ? cols - 2 : cols) * 8;
        int height_px = (rows - 6) * 16;
        ImageLayoutPlan plan;

        if (height_px < 48) {
            height_px = 48;
        }

        if (image_layout_plan(image_w,
                              image_h,
                              width_px,
                              height_px,
                              16,
                              base_rows,
                              kind,
                              &plan) == 0) {
            target_rows = plan.cell_rows;
        }

        if (target_rows < min_rows) {
            target_rows = min_rows;
        }
        if (target_rows > max_rows) {
            target_rows = max_rows;
        }
    }

    return target_rows;
}

static int sixel_draw_temp_image_auto(const ReaderRuntime *runtime,
                                      const EpubImage *img,
                                      int cols,
                                      int rows,
                                      int base_rows,
                                      ImageLayoutKind kind,
                                      int *used_rows_out) {
    unsigned char *data = NULL;
    size_t data_size = 0;
    int width_px;
    int cell_rows;
    int height_px;
    int rc;

    if (runtime == NULL || runtime->book == NULL || img == NULL) {
        return -1;
    }

    if (reader_runtime_read_image_bytes(runtime, img->path, &data, &data_size) != 0 || data == NULL ||
        data_size == 0) {
        epub_free_bytes(data);
        return -1;
    }

    width_px = (cols > 20 ? cols - 2 : cols) * 8;
    cell_rows = estimate_ncurses_image_cell_rows(data, data_size, cols, rows, base_rows, kind);
    height_px = cell_rows * 16;

    rc = sixel_draw_image_bytes(data, data_size, width_px, height_px);
    if (used_rows_out != NULL) {
        *used_rows_out = cell_rows;
    }
    epub_free_bytes(data);
    return rc;
}

static int sixel_draw_at_cursor_auto(const ReaderRuntime *runtime,
                                     const EpubImage *img,
                                     int row,
                                     int col,
                                     int cols,
                                     int rows,
                                     int base_rows,
                                     ImageLayoutKind kind,
                                     int *used_rows_out) {
    int rc;

    if (runtime == NULL || img == NULL || row < 0 || col < 0) {
        return -1;
    }

    printf("\x1b" "7\x1b[%d;%dH", row + 1, col + 1);
    fflush(stdout);
    rc = sixel_draw_temp_image_auto(runtime, img, cols, rows, base_rows, kind, used_rows_out);
    printf("\x1b" "8");
    fflush(stdout);
    return rc;
}

static void clear_terminal_inline_area(const InlineImageArea *area) {
    int r;

    if (area == NULL || area->rows <= 0 || area->cols <= 0 || area->row < 0 || area->col < 0) {
        return;
    }

    printf("\x1b" "7");
    for (r = 0; r < area->rows; ++r) {
        printf("\x1b[%d;%dH\x1b[2K", area->row + r + 1, area->col + 1);
    }
    printf("\x1b" "8");
    fflush(stdout);
}

static void clear_previous_inline_images(InlineImageArea *areas,
                                         size_t *area_count_io,
                                         int rows,
                                         int cols) {
    size_t i;

    if (areas == NULL || area_count_io == NULL) {
        return;
    }

    if (terminal_is_kitty()) {
        printf("\x1b_Ga=d,d=A\x1b\\");
        fflush(stdout);
    }

    for (i = 0; i < *area_count_io; ++i) {
        if (areas[i].row >= rows - 1 || areas[i].col >= cols) {
            continue;
        }
        clear_terminal_inline_area(&areas[i]);
    }

    *area_count_io = 0;
}
#endif

static int split_line_around_marker(const char *line_text,
                                    char *before_out,
                                    size_t before_size,
                                    size_t *index_out,
                                    char *after_out,
                                    size_t after_size) {
    const char *marker_start;
    const char *marker_end;
    const char *num_start;
    char *parse_end = NULL;
    unsigned long n;
    size_t before_len;
    size_t after_len;

    if (before_out != NULL && before_size > 0) {
        before_out[0] = '\0';
    }
    if (after_out != NULL && after_size > 0) {
        after_out[0] = '\0';
    }
    if (index_out != NULL) {
        *index_out = 0;
    }

    if (line_text == NULL || before_out == NULL || after_out == NULL || index_out == NULL ||
        before_size == 0 || after_size == 0) {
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

    num_start = marker_start + 5;
    n = strtoul(num_start, &parse_end, 10);
    if (parse_end != marker_end || n == 0) {
        return -1;
    }
    *index_out = (size_t)(n - 1);

    before_len = (size_t)(marker_start - line_text);
    after_len = strlen(marker_end + 1);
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

    {
        char *s = before_out;
        char *e = before_out + strlen(before_out);
        while (*s != '\0' && isspace((unsigned char)*s)) {
            s++;
        }
        while (e > s && isspace((unsigned char)*(e - 1))) {
            e--;
        }
        if (s != before_out) {
            memmove(before_out, s, (size_t)(e - s));
        }
        before_out[e - s] = '\0';
    }

    {
        char *s = after_out;
        char *e = after_out + strlen(after_out);
        while (*s != '\0' && isspace((unsigned char)*s)) {
            s++;
        }
        while (e > s && isspace((unsigned char)*(e - 1))) {
            e--;
        }
        if (s != after_out) {
            memmove(after_out, s, (size_t)(e - s));
        }
        after_out[e - s] = '\0';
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
    int dashes = 0;
    size_t i;

    if (line_text == NULL) {
        return 0;
    }

    for (i = 0; line_text[i] != '\0'; ++i) {
        if (line_text[i] == '-') {
            dashes++;
        } else if (!isspace((unsigned char)line_text[i])) {
            return 0;
        }
    }

    return dashes >= 3;
}

static void draw_reader_text_line(int y, int cols, const char *line_text) {
    int attrs = 0;
    int x = 0;
    int heading_level;
    const char *text = line_text;

    if (line_text == NULL || cols <= 1) {
        return;
    }

    move(y, 0);
    clrtoeol();

    if (is_horizontal_rule_line(line_text)) {
        mvhline(y, 0, '-', cols - 1);
        return;
    }

    heading_level = heading_level_from_line(line_text);
    if (heading_level > 0) {
        attrs |= A_BOLD;
        text = line_text + heading_level;
        while (*text == ' ') {
            text++;
        }
        x = heading_level > 1 ? heading_level : 1;
    } else if (starts_with_literal(line_text, "> ")) {
        attrs |= A_DIM;
        text = line_text + 2;
        x = 2;
    } else if (starts_with_literal(line_text, "Caption: ")) {
        attrs |= A_DIM;
        x = 1;
    } else if (starts_with_literal(line_text, "* ")) {
        x = 2;
    }

    if (attrs != 0) {
        attron(attrs);
    }

    if (x < cols - 1) {
        mvaddnstr(y, x, text, cols - x - 1);
    }

    if (attrs != 0) {
        attroff(attrs);
    }
}

static int extra_spacing_for_line(const char *line_text) {
    (void)line_text;
    return 0;
}

static void set_status(NcursesState *st, const char *msg) {
    if (st == NULL || msg == NULL) {
        return;
    }

    strncpy(st->status, msg, sizeof(st->status) - 1);
    st->status[sizeof(st->status) - 1] = '\0';
    st->status_timeout = 40;
}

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

    if (s == NULL || s[0] == '\0') {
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

static void format_path_tail(const char *path, int max_chars, char *out, size_t out_size) {
    size_t len;
    size_t tail_chars;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (path == NULL || path[0] == '\0' || max_chars <= 0) {
        return;
    }

    len = strlen(path);
    if ((int)len <= max_chars) {
        copy_safe(out, out_size, path);
        return;
    }

    if (max_chars <= 3) {
        snprintf(out, out_size, "%.*s", max_chars, path + len - (size_t)max_chars);
        return;
    }

    tail_chars = (size_t)(max_chars - 3);
    if (tail_chars + 4 > out_size) {
        if (out_size > 4) {
            tail_chars = out_size - 4;
        } else {
            copy_safe(out, out_size, "...");
            return;
        }
    }

    snprintf(out, out_size, "...%s", path + len - tail_chars);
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

    return strcasecmp(dot, ".epub") == 0;
}

static void join_path(const char *dir, const char *name, char *out, size_t out_size) {
    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (dir == NULL || name == NULL) {
        return;
    }

    if (strcmp(dir, "/") == 0) {
        snprintf(out, out_size, "/%s", name);
    } else {
        snprintf(out, out_size, "%s/%s", dir, name);
    }
}

static void parent_dir_of(const char *dir, char *out, size_t out_size) {
    size_t len;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (dir == NULL || dir[0] == '\0') {
        copy_safe(out, out_size, "/");
        return;
    }

    copy_safe(out, out_size, dir);
    len = strlen(out);

    while (len > 1 && out[len - 1] == '/') {
        out[--len] = '\0';
    }

    while (len > 1 && out[len - 1] != '/') {
        out[--len] = '\0';
    }

    if (len > 1) {
        out[len - 1] = '\0';
    }

    if (out[0] == '\0') {
        copy_safe(out, out_size, "/");
    }
}

static int picker_entry_cmp(const void *a, const void *b) {
    const PickerEntry *ea = (const PickerEntry *)a;
    const PickerEntry *eb = (const PickerEntry *)b;
    int ncmp;

    if (ea->is_dir != eb->is_dir) {
        return eb->is_dir - ea->is_dir;
    }

    ncmp = strcasecmp(ea->name, eb->name);
    if (ncmp != 0) {
        return ncmp;
    }

    return strcmp(ea->name, eb->name);
}

static int load_picker_entries(NcursesState *st, const char *dir) {
    DIR *dp;
    struct dirent *de;
    size_t count = 0;
    char parent[PATH_MAX_LEN];

    if (st == NULL || dir == NULL || dir[0] == '\0') {
        return -1;
    }

    dp = opendir(dir);
    if (dp == NULL) {
        return -1;
    }

    copy_safe(st->picker_dir, sizeof(st->picker_dir), dir);
    st->picker_count = 0;
    st->picker_selected = 0;
    st->picker_scroll = 0;

    if (strcmp(dir, "/") != 0 && count < PICKER_MAX_ENTRIES) {
        parent_dir_of(dir, parent, sizeof(parent));
        copy_safe(st->picker_entries[count].name, sizeof(st->picker_entries[count].name), "..");
        copy_safe(st->picker_entries[count].path, sizeof(st->picker_entries[count].path), parent);
        st->picker_entries[count].is_dir = 1;
        count++;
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

    if (count > 1) {
        if (strcmp(st->picker_entries[0].name, "..") == 0) {
            qsort(st->picker_entries + 1,
                  count - 1,
                  sizeof(st->picker_entries[0]),
                  picker_entry_cmp);
        } else {
            qsort(st->picker_entries,
                  count,
                  sizeof(st->picker_entries[0]),
                  picker_entry_cmp);
        }
    }

    st->picker_count = count;
    return 0;
}

static void open_file_picker(NcursesState *st) {
    const char *home;
    char cwd[PATH_MAX_LEN];

    if (st == NULL) {
        return;
    }

    if (st->picker_dir[0] != '\0' && load_picker_entries(st, st->picker_dir) == 0) {
        st->mode = SCREEN_FILE_PICKER;
        return;
    }

    home = getenv("HOME");
    if (home != NULL && home[0] != '\0' && load_picker_entries(st, home) == 0) {
        st->mode = SCREEN_FILE_PICKER;
        return;
    }

    if (getcwd(cwd, sizeof(cwd)) != NULL && load_picker_entries(st, cwd) == 0) {
        st->mode = SCREEN_FILE_PICKER;
        return;
    }

    if (load_picker_entries(st, "/") == 0) {
        st->mode = SCREEN_FILE_PICKER;
        return;
    }

    set_status(st, "Could not open file picker directory");
}

static void draw_status(NcursesState *st, int rows, int cols) {
    if (st == NULL || rows < 1 || cols < 1) {
        return;
    }

    move(rows - 1, 0);
    clrtoeol();
    if (st->status[0] != '\0') {
        mvprintw(rows - 1, 0, "%.*s", cols - 1, st->status);
    }

    if (st->status_timeout > 0) {
        st->status_timeout--;
        if (st->status_timeout == 0) {
            st->status[0] = '\0';
        }
    }
}

static void render_library(NcursesState *st) {
    int rows;
    int cols;
    int i;
    int list_rows;

    getmaxyx(stdscr, rows, cols);
    erase();

    mvprintw(0, 0, "ByteWheel ncurses | Library (%zu books)", st->lib->count);
    mvprintw(1,
             0,
             "Arrows: select  Enter: open  a: file picker  t: TOC  i: index  /: manual path  m: marks  q: quit");

    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    if (st->lib->count == 0) {
        mvprintw(3, 0, "Library is empty. Press 'a' to add an EPUB.");
    } else {
        int start = 0;
        if (st->selected >= list_rows) {
            start = st->selected - list_rows + 1;
        }

        for (i = 0; i < list_rows && (size_t)(start + i) < st->lib->count; ++i) {
            int idx = start + i;
            BookRecord *book = &st->lib->books[idx];
            if (idx == st->selected) {
                attron(A_REVERSE);
            }

            mvprintw(3 + i,
                     0,
                     "%3d) %-30.30s  by %-20.20s  [marks:%zu]",
                     idx + 1,
                     book->title,
                     book->author,
                     book->bookmark_count);

            if (idx == st->selected) {
                attroff(A_REVERSE);
            }
        }
    }

    draw_status(st, rows, cols);
    refresh();
}

static void reader_view_dims(int rows,
                             int cols,
                             size_t *max_lines_out,
                             size_t *max_cols_out) {
    size_t lines;
    size_t width;

    lines = rows > 4 ? (size_t)(rows - 4) : 1;
    width = cols > 1 ? (size_t)(cols - 1) : 1;

    if (lines < 1) {
        lines = 1;
    }
    if (width < 8) {
        width = 8;
    }

    *max_lines_out = lines;
    *max_cols_out = width;
}

static int inline_image_cell_rows(int rows) {
    if (rows < 10) {
        return 4;
    }

    if (rows < 20) {
        return 6;
    }

    return 8;
}

static int ncurses_copy_trimmed(char *dst, size_t dst_size, const char *src) {
    const char *start;
    const char *end;
    size_t n;

    if (dst == NULL || dst_size == 0) {
        return -1;
    }

    dst[0] = '\0';
    if (src == NULL) {
        return 0;
    }

    start = src;
    while (*start != '\0' && isspace((unsigned char)*start)) {
        start++;
    }

    end = start + strlen(start);
    while (end > start && isspace((unsigned char)*(end - 1))) {
        end--;
    }

    n = (size_t)(end - start);
    if (n >= dst_size) {
        n = dst_size - 1;
    }

    memcpy(dst, start, n);
    dst[n] = '\0';
    return 0;
}

static int render_reader_page(NcursesState *st) {
    int rows;
    int cols;
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;
    size_t page_idx;
    size_t page_start;
    size_t max_lines;
    size_t max_cols;
    PageLayout layout;
    size_t i;
    int y;
    PendingInlineImage pending_images[64];
    size_t pending_count = 0;
#if defined(BYTEWHEEL_ENABLE_SIXEL)
    static InlineImageArea prev_inline_areas[128];
    static size_t prev_inline_area_count = 0;
    InlineImageArea next_inline_areas[128];
    size_t next_inline_area_count = 0;
#endif

    getmaxyx(stdscr, rows, cols);
    erase();
    clear();

    if (!st->has_runtime) {
        mvprintw(0, 0, "No active book");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }

    if (reader_runtime_load_current_text(&st->runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        mvprintw(0, 0, "Failed to load chapter text");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }
    (void)page_count;

    reader_view_dims(rows, cols, &max_lines, &max_cols);

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         st->runtime.pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &page_start) != 0) {
        epub_free_text(text);
        mvprintw(0, 0, "Failed to paginate chapter text");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }

    if (st->runtime.pos.char_offset != page_start) {
        st->runtime.pos.char_offset = page_start;
        (void)reader_runtime_save_position(st->lib, &st->runtime);
    }

    page_count = pagination_page_count(text, text_len, max_lines, max_cols);
    page_idx = pagination_page_index(text,
                                     text_len,
                                     st->runtime.pos.char_offset,
                                     max_lines,
                                     max_cols);

    if (pagination_layout(text,
                          text_len,
                          st->runtime.pos.char_offset,
                          max_lines,
                          max_cols,
                          &layout) != 0) {
        epub_free_text(text);
        mvprintw(0, 0, "Failed to paginate chapter text");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }

#if defined(BYTEWHEEL_ENABLE_SIXEL)
    mvprintw(0,
             0,
             "%s | Chapter %zu/%zu | Page %zu/%zu | SIXEL:%s",
             st->runtime.book->title,
             st->runtime.pos.chapter + 1,
             st->runtime.epub.chapter_count,
             page_idx + 1,
             page_count,
             st->sixel_enabled ? "on" : "off");
#else
    mvprintw(0,
             0,
             "%s | Chapter %zu/%zu | Page %zu/%zu | SIXEL:off",
             st->runtime.book->title,
             st->runtime.pos.chapter + 1,
             st->runtime.epub.chapter_count,
             page_idx + 1,
             page_count);
#endif
    clrtoeol();
    mvprintw(1,
             0,
             "Left/Right: page  Up/Down: chapter  l: links  v: images  t: TOC  i: index");
    clrtoeol();
    mvprintw(2,
             0,
             "b: bookmark  j: jump mark  m: list marks  Esc: back  q: quit");
    clrtoeol();

    y = 4;
    for (i = 0; i < layout.line_count && y < rows - 1; ++i) {
        const char *line_text = layout.lines[i];
        size_t image_index = 0;
        char before_text[PATH_MAX_LEN];
        char after_text[PATH_MAX_LEN];
#if defined(BYTEWHEEL_ENABLE_SIXEL)
        if (split_line_around_marker(line_text,
                                     before_text,
                                     sizeof(before_text),
                                     &image_index,
                                     after_text,
                                     sizeof(after_text)) == 0) {
            if (before_text[0] != '\0' && y < rows - 1) {
                draw_reader_text_line(y, cols, before_text);
                y += 1 + extra_spacing_for_line(before_text);
            }

            if (image_index < st->image_count) {
                const EpubImage *img = &st->image_entries[image_index];
                int image_cell_rows = inline_image_cell_rows(rows);
                int width_px = (cols > 20 ? cols - 2 : cols) * 8;
                int height_px = image_cell_rows * 16;

                if (after_text[0] != '\0' && y < rows - 1) {
                    draw_reader_text_line(y, cols, after_text);
                    y += 1;
                }

                if (st->sixel_enabled && pending_count < (sizeof(pending_images) / sizeof(pending_images[0]))) {
                    char trimmed_before[128];
                    char trimmed_after[128];

                    (void)ncurses_copy_trimmed(trimmed_before, sizeof(trimmed_before), before_text);
                    (void)ncurses_copy_trimmed(trimmed_after, sizeof(trimmed_after), after_text);

                    pending_images[pending_count].img = img;
                    pending_images[pending_count].row = y;
                    pending_images[pending_count].width_px = width_px;
                    pending_images[pending_count].height_px = height_px;
                    pending_images[pending_count].base_rows = image_cell_rows;
                    strncpy(pending_images[pending_count].context_before,
                            trimmed_before,
                            sizeof(pending_images[pending_count].context_before) - 1);
                    pending_images[pending_count]
                        .context_before[sizeof(pending_images[pending_count].context_before) - 1] = '\0';
                    strncpy(pending_images[pending_count].context_after,
                            trimmed_after,
                            sizeof(pending_images[pending_count].context_after) - 1);
                    pending_images[pending_count].context_after[sizeof(pending_images[pending_count].context_after) - 1] =
                        '\0';
                    pending_count++;
                }

                y += image_cell_rows + 1;
                if (y >= rows - 1) {
                    break;
                }
            } else {
                if (after_text[0] != '\0') {
                    draw_reader_text_line(y, cols, after_text);
                    y += 1 + extra_spacing_for_line(after_text);
                } else {
                    y++;
                }
            }
            continue;
        }
#endif
        draw_reader_text_line(y, cols, line_text);
        y += 1 + extra_spacing_for_line(line_text);
    }

    pagination_free(&layout);
    epub_free_text(text);

    draw_status(st, rows, cols);
    refresh();

#if defined(BYTEWHEEL_ENABLE_SIXEL)
    if (st->sixel_enabled) {
        clear_previous_inline_images(prev_inline_areas, &prev_inline_area_count, rows, cols);
    }

    if (st->sixel_enabled) {
        for (i = 0; i < pending_count; ++i) {
            int used_rows = pending_images[i].height_px > 0 ? (pending_images[i].height_px + 15) / 16 : 6;
            if (pending_images[i].row >= rows - 1) {
                continue;
            }

            (void)sixel_draw_at_cursor_auto(&st->runtime,
                                            pending_images[i].img,
                                            pending_images[i].row,
                                            0,
                                            cols,
                                            rows,
                                            pending_images[i].base_rows,
                                            image_layout_detect_kind(pending_images[i].context_before,
                                                                     pending_images[i].context_after,
                                                                     pending_images[i].img->label),
                                            &used_rows);

            if (next_inline_area_count < (sizeof(next_inline_areas) / sizeof(next_inline_areas[0]))) {
                if (used_rows < 1) {
                    used_rows = 1;
                }
                next_inline_areas[next_inline_area_count].row = pending_images[i].row;
                next_inline_areas[next_inline_area_count].col = 0;
                next_inline_areas[next_inline_area_count].rows = used_rows;
                next_inline_areas[next_inline_area_count].cols = cols;
                next_inline_area_count++;
            }
        }

        memcpy(prev_inline_areas,
               next_inline_areas,
               next_inline_area_count * sizeof(InlineImageArea));
        prev_inline_area_count = next_inline_area_count;
    } else {
        prev_inline_area_count = 0;
    }
#endif

    return 0;
}

static void open_prompt(NcursesState *st, int prompt_action, const char *label) {
    st->prompt_return_mode = st->mode;
    st->mode = SCREEN_PROMPT;
    st->prompt_action = prompt_action;
    strncpy(st->prompt_label, label, sizeof(st->prompt_label) - 1);
    st->prompt_label[sizeof(st->prompt_label) - 1] = '\0';
    st->prompt_buffer[0] = '\0';
    st->prompt_len = 0;
}

static void render_prompt(NcursesState *st) {
    int rows;
    int cols;

    getmaxyx(stdscr, rows, cols);
    erase();
    mvprintw(0, 0, "%s", st->prompt_label);
    mvprintw(1, 0, "Enter to confirm, Esc to cancel");
    mvprintw(3, 0, "> %s", st->prompt_buffer);
    draw_status(st, rows, cols);
    move(3, 2 + (int)st->prompt_len);
    refresh();
}

static void render_file_picker(NcursesState *st) {
    int rows;
    int cols;
    int list_rows;
    int i;
    int start;
    int name_cols;
    char dir_display[PATH_MAX_LEN];

    getmaxyx(stdscr, rows, cols);
    erase();

    mvprintw(0, 0, "ByteWheel ncurses | File Picker");
    format_path_tail(st->picker_dir, cols - 6, dir_display, sizeof(dir_display));
    mvprintw(1, 0, "Dir: %s", dir_display);
    mvprintw(2, 0, "Up/Down select  Enter open/select  Backspace up  r refresh");
    mvprintw(3, 0, "/ manual path  Esc cancel");

    list_rows = rows - 6;
    if (list_rows < 1) {
        list_rows = 1;
    }

    name_cols = cols - 16;
    if (name_cols < 8) {
        name_cols = 8;
    }

    if (st->picker_count == 0) {
        mvprintw(5, 0, "No EPUB files here. Use Backspace, r, or /.");
    } else {
        if (st->picker_selected < st->picker_scroll) {
            st->picker_scroll = st->picker_selected;
        }
        if (st->picker_selected >= st->picker_scroll + list_rows) {
            st->picker_scroll = st->picker_selected - list_rows + 1;
        }
        if (st->picker_scroll < 0) {
            st->picker_scroll = 0;
        }

        start = st->picker_scroll;
        for (i = 0; i < list_rows && (size_t)(start + i) < st->picker_count; ++i) {
            int idx = start + i;
            const PickerEntry *e = &st->picker_entries[idx];

            if (idx == st->picker_selected) {
                attron(A_REVERSE);
            }

            mvprintw(5 + i,
                     0,
                     "%3d) %-*.*s %s",
                     idx + 1,
                     name_cols,
                     name_cols,
                     e->name,
                     e->is_dir ? "<dir>" : "<epub>");

            if (idx == st->picker_selected) {
                attroff(A_REVERSE);
            }
        }
    }

    draw_status(st, rows, cols);
    refresh();
}

static int open_link_picker(NcursesState *st) {
    size_t count = 0;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    copy_safe(st->link_source_chapter,
              sizeof(st->link_source_chapter),
              st->runtime.epub.chapter_paths[st->runtime.pos.chapter]);

    if (reader_runtime_collect_links(&st->runtime,
                                     st->link_entries,
                                     LINK_MAX_ENTRIES,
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
    st->mode = SCREEN_LINK_PICKER;
    return 0;
}

static void render_link_picker(NcursesState *st) {
    int rows;
    int cols;
    int list_rows;
    int i;
    int start;
    int name_cols;

    getmaxyx(stdscr, rows, cols);
    erase();

    mvprintw(0, 0, "ByteWheel ncurses | Hyperlink Picker");
    mvprintw(1, 0, "Up/Down select  Enter open  Esc close  t TOC  i Index  v images");

    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    name_cols = cols - 8;
    if (name_cols < 8) {
        name_cols = 8;
    }

    if (st->link_count == 0) {
        mvprintw(3, 0, "No hyperlinks in this chapter.");
    } else {
        if (st->link_selected < st->link_scroll) {
            st->link_scroll = st->link_selected;
        }
        if (st->link_selected >= st->link_scroll + list_rows) {
            st->link_scroll = st->link_selected - list_rows + 1;
        }
        if (st->link_scroll < 0) {
            st->link_scroll = 0;
        }

        start = st->link_scroll;
        for (i = 0; i < list_rows && (size_t)(start + i) < st->link_count; ++i) {
            int idx = start + i;
            const EpubLink *e = &st->link_entries[idx];
            const char *label = e->label[0] != '\0' ? e->label : e->href;

            if (idx == st->link_selected) {
                attron(A_REVERSE);
            }

            mvprintw(3 + i, 0, "%3d) %-*.*s", idx + 1, name_cols, name_cols, label);

            if (idx == st->link_selected) {
                attroff(A_REVERSE);
            }
        }
    }

    draw_status(st, rows, cols);
    refresh();
}

static int open_image_picker(NcursesState *st) {
    size_t count = 0;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    if (reader_runtime_collect_images(&st->runtime,
                                      st->image_entries,
                                      EPUB_MAX_IMAGES,
                                      &count) != 0) {
        set_status(st, "Failed to collect images");
        return -1;
    }

    if (count == 0) {
        set_status(st, "No images in this chapter");
        return 0;
    }

    st->image_count = count;
    st->image_selected = 0;
    st->image_scroll = 0;
    st->mode = SCREEN_IMAGE_PICKER;
    return 1;
}

static void render_image_picker(NcursesState *st) {
    int rows;
    int cols;
    int list_rows;
    int i;
    int start;
    int name_cols;

    getmaxyx(stdscr, rows, cols);
    erase();

    mvprintw(0, 0, "ByteWheel ncurses | Image Picker");
#if defined(BYTEWHEEL_ENABLE_SIXEL)
    mvprintw(1, 0, "Up/Down select  Enter view image  Esc close");
#else
    mvprintw(1, 0, "Up/Down select  Enter unavailable (build with SIXEL)  Esc close");
#endif

    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    name_cols = cols - 8;
    if (name_cols < 8) {
        name_cols = 8;
    }

    if (st->image_count == 0) {
        mvprintw(3, 0, "No images in this chapter.");
    } else {
        if (st->image_selected < st->image_scroll) {
            st->image_scroll = st->image_selected;
        }
        if (st->image_selected >= st->image_scroll + list_rows) {
            st->image_scroll = st->image_selected - list_rows + 1;
        }
        if (st->image_scroll < 0) {
            st->image_scroll = 0;
        }

        start = st->image_scroll;
        for (i = 0; i < list_rows && (size_t)(start + i) < st->image_count; ++i) {
            int idx = start + i;
            const EpubImage *e = &st->image_entries[idx];
            const char *label = e->label[0] != '\0' ? e->label : e->path;

            if (idx == st->image_selected) {
                attron(A_REVERSE);
            }

            mvprintw(3 + i, 0, "%3d) %-*.*s", idx + 1, name_cols, name_cols, label);

            if (idx == st->image_selected) {
                attroff(A_REVERSE);
            }
        }
    }

    draw_status(st, rows, cols);
    refresh();
}

static int ncurses_reader_image_picker_row_at(const NcursesState *st, int click_row) {
    int rows;
    int cols;
    int list_rows;
    int local;
    int idx;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    getmaxyx(stdscr, rows, cols);
    (void)cols;
    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    if (click_row < 3 || click_row >= 3 + list_rows) {
        return -1;
    }

    local = click_row - 3;
    idx = st->image_scroll + local;
    if (idx < 0 || (size_t)idx >= st->image_count) {
        return -1;
    }

    return idx;
}

static int ncurses_reader_link_picker_row_at(const NcursesState *st, int click_row) {
    int rows;
    int cols;
    int list_rows;
    int local;
    int idx;

    if (st == NULL || !st->has_runtime) {
        return -1;
    }

    getmaxyx(stdscr, rows, cols);
    (void)cols;
    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    if (click_row < 3 || click_row >= 3 + list_rows) {
        return -1;
    }

    local = click_row - 3;
    idx = st->link_scroll + local;
    if (idx < 0 || (size_t)idx >= st->link_count) {
        return -1;
    }

    return idx;
}

static int ncurses_library_row_at(const NcursesState *st, int click_row) {
    int rows;
    int cols;
    int list_rows;
    int local;
    int start;
    int idx;

    if (st == NULL || st->lib == NULL) {
        return -1;
    }

    getmaxyx(stdscr, rows, cols);
    (void)cols;
    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    if (st->selected >= list_rows) {
        start = st->selected - list_rows + 1;
    } else {
        start = 0;
    }

    if (click_row < 3 || click_row >= 3 + list_rows) {
        return -1;
    }

    local = click_row - 3;
    idx = start + local;
    if (idx < 0 || (size_t)idx >= st->lib->count) {
        return -1;
    }

    return idx;
}

static void refresh_chapter_images(NcursesState *st) {
    size_t count = 0;

    if (st == NULL || !st->has_runtime) {
        return;
    }

    st->image_count = 0;
    if (reader_runtime_collect_images(&st->runtime,
                                      st->image_entries,
                                      EPUB_MAX_IMAGES,
                                      &count) == 0) {
        st->image_count = count;
    }
}

static void open_toc_or_index(NcursesState *st, const char *kind) {
    if (reader_runtime_open_special(st->lib, &st->runtime, kind) != 0) {
        if (strcmp(kind, "toc") == 0) {
            set_status(st, "No table of contents found");
        } else {
            set_status(st, "No index chapter found");
        }
        return;
    }

    st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
    st->mode = SCREEN_READER;
    refresh_chapter_images(st);
    if (strcmp(kind, "toc") == 0) {
        set_status(st, "Opened table of contents");
    } else {
        set_status(st, "Opened index");
    }
}

static void prompt_complete(NcursesState *st) {
    if (st->prompt_action == PROMPT_ADD_BOOK) {
        BookRecord *book = NULL;
        size_t chapter_count = 0;
        int already_exists = 0;
        char path_buf[PATH_MAX_LEN];

        copy_safe(path_buf, sizeof(path_buf), st->prompt_buffer);
        trim_spaces(path_buf);

        if (path_buf[0] == '\0') {
            set_status(st, "Path cannot be empty");
            st->mode = st->prompt_return_mode;
            return;
        }

        if (library_add_epub_path(st->lib,
                                  path_buf,
                                  &book,
                                  &chapter_count,
                                  &already_exists) != 0) {
            set_status(st, "Failed to add EPUB");
            st->mode = st->prompt_return_mode;
            return;
        } else if (already_exists) {
            set_status(st, "Book already exists in library");
        } else {
            set_status(st, "Book added to library");
            if (book != NULL) {
                st->selected = (int)(book - st->lib->books);
            }
            (void)chapter_count;
        }
        st->mode = SCREEN_LIBRARY;
        return;
    }

    if (st->prompt_action == PROMPT_BOOKMARK_NAME) {
        if (!st->has_runtime) {
            st->mode = SCREEN_LIBRARY;
            return;
        }

        if (reader_runtime_add_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Failed to create bookmark");
        } else {
            set_status(st, "Bookmark saved");
            st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        }
        st->mode = SCREEN_READER;
        return;
    }

    if (st->prompt_action == PROMPT_JUMP_BOOKMARK) {
        if (!st->has_runtime) {
            st->mode = SCREEN_LIBRARY;
            return;
        }

        if (reader_runtime_jump_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Bookmark not found");
        } else {
            set_status(st, "Jumped to bookmark");
        }
        st->mode = SCREEN_READER;
        return;
    }

    st->mode = SCREEN_LIBRARY;
}

static void handle_library_input(NcursesState *st, int ch, int *running) {
    if (ch == 'q' || ch == 'Q') {
        *running = 0;
        return;
    }

    if (ch == KEY_UP) {
        if (st->selected > 0) {
            st->selected--;
        }
        return;
    }

    if (ch == KEY_DOWN) {
        if ((size_t)(st->selected + 1) < st->lib->count) {
            st->selected++;
        }
        return;
    }

    if (ch == 'a' || ch == 'A') {
        open_file_picker(st);
        return;
    }

    if (ch == 't' || ch == 'T') {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            st->has_runtime = 0;
            return;
        }

        st->has_runtime = 1;
        open_toc_or_index(st, "toc");
        return;
    }

    if (ch == 'i' || ch == 'I') {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            st->has_runtime = 0;
            return;
        }

        st->has_runtime = 1;
        open_toc_or_index(st, "index");
        return;
    }

    if (ch == '/') {
        open_prompt(st, PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (ch == 'm' || ch == 'M') {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        {
            BookRecord *book = &st->lib->books[st->selected];
            if (book->bookmark_count == 0) {
                set_status(st, "Selected book has no bookmarks");
            } else {
                char msg[256];
                snprintf(msg,
                         sizeof(msg),
                         "Bookmarks: %s -> %s",
                         book->bookmarks[0].name,
                         book->bookmarks[0].cfi);
                set_status(st, msg);
            }
        }
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            st->has_runtime = 0;
            return;
        }

        st->has_runtime = 1;
        st->mode = SCREEN_READER;
        refresh_chapter_images(st);
        set_status(st, "Opened book");
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT ev;
        int idx;
        if (getmouse(&ev) != OK) {
            return;
        }
        if ((ev.bstate & BUTTON1_CLICKED) == 0 && (ev.bstate & BUTTON1_DOUBLE_CLICKED) == 0) {
            return;
        }

        idx = ncurses_library_row_at(st, ev.y);
        if (idx < 0) {
            return;
        }

        st->selected = idx;
        if ((ev.bstate & BUTTON1_DOUBLE_CLICKED) != 0) {
            if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
                set_status(st, "Failed to open selected book");
                st->has_runtime = 0;
                return;
            }
            st->has_runtime = 1;
            st->mode = SCREEN_READER;
            refresh_chapter_images(st);
            set_status(st, "Opened book");
        }
        return;
    }
}

static void handle_global_quit(NcursesState *st, int ch, int *running) {
    if (st == NULL || running == NULL) {
        return;
    }

    if (st->mode == SCREEN_PROMPT) {
        return;
    }

    if (ch == 'q' || ch == 'Q') {
        if (st->has_runtime) {
            (void)reader_runtime_save_position(st->lib, &st->runtime);
        }
        *running = 0;
    }
}

static void handle_reader_input(NcursesState *st, int ch) {
    int rows;
    int cols;

    if (!st->has_runtime) {
        st->mode = SCREEN_LIBRARY;
        return;
    }

    getmaxyx(stdscr, rows, cols);
    (void)rows;

    if (ch == KEY_DOWN) {
        size_t chapter = st->runtime.pos.chapter + 1;
        if (chapter < st->runtime.epub.chapter_count) {
        if (reader_runtime_goto_chapter(st->lib, &st->runtime, chapter) != 0) {
            set_status(st, "Failed to jump chapter");
        } else {
            st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
            refresh_chapter_images(st);
            st->image_scroll = 0;
        }
        }
        return;
    }

    if (ch == KEY_UP) {
        if (st->runtime.pos.chapter > 0) {
            if (reader_runtime_goto_chapter(st->lib,
                                            &st->runtime,
                                            st->runtime.pos.chapter - 1) != 0) {
                set_status(st, "Failed to jump chapter");
            } else {
                st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
                refresh_chapter_images(st);
                st->image_scroll = 0;
            }
        }
        return;
    }

    {
        int rows;
        int cols;
        size_t max_lines;
        size_t max_cols;

        getmaxyx(stdscr, rows, cols);
        reader_view_dims(rows, cols, &max_lines, &max_cols);

        if (ch == 'q' || ch == 'Q') {
            return;
        }

        if (ch == 10 || ch == KEY_ENTER) {
            if (open_image_picker(st) <= 0) {
                set_status(st, "No images in this chapter");
            }
            return;
        }

        if (ch == 27) {
            st->mode = SCREEN_LIBRARY;
            reader_runtime_save_position(st->lib, &st->runtime);
            return;
        }

        if (ch == KEY_RIGHT) {
            size_t chapter_before = st->runtime.pos.chapter;
            int rc = reader_runtime_next_layout(st->lib, &st->runtime, max_lines, max_cols);
            if (rc == 1) {
                set_status(st, "End of book");
            } else if (rc != 0) {
                set_status(st, "Failed to move next");
            }
            if (chapter_before != st->runtime.pos.chapter) {
                refresh_chapter_images(st);
            }
            return;
        }

        if (ch == KEY_LEFT) {
            size_t chapter_before = st->runtime.pos.chapter;
            int rc = reader_runtime_prev_layout(st->lib, &st->runtime, max_lines, max_cols);
            if (rc == 1) {
                set_status(st, "At beginning");
            } else if (rc != 0) {
                set_status(st, "Failed to move prev");
            }
            if (chapter_before != st->runtime.pos.chapter) {
                refresh_chapter_images(st);
            }
            return;
        }
    }

    if (ch == 'b' || ch == 'B') {
        open_prompt(st, PROMPT_BOOKMARK_NAME, "Bookmark name:");
        return;
    }

    if (ch == 'j' || ch == 'J') {
        open_prompt(st, PROMPT_JUMP_BOOKMARK, "Jump to bookmark:");
        return;
    }

    if (ch == 'm' || ch == 'M') {
        if (st->runtime.book->bookmark_count == 0) {
            set_status(st, "No bookmarks in this book");
        } else {
            char msg[256];
            snprintf(msg,
                     sizeof(msg),
                     "Marks: %s (%s)",
                     st->runtime.book->bookmarks[0].name,
                     st->runtime.book->bookmarks[0].cfi);
            set_status(st, msg);
        }
        return;
    }

    if (ch == 'l' || ch == 'L') {
        open_link_picker(st);
        return;
    }

    if (ch == 'v' || ch == 'V') {
        open_image_picker(st);
        return;
    }

    if (ch == 't' || ch == 'T') {
        open_toc_or_index(st, "toc");
        return;
    }

    if (ch == 'i' || ch == 'I') {
        open_toc_or_index(st, "index");
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT ev;
        if (getmouse(&ev) == OK && (ev.bstate & BUTTON1_CLICKED) != 0) {
            if (ev.y == 0 || ev.y == 1 || ev.y == 2) {
                if (ev.x >= 0 && ev.x < cols / 2) {
                    int fake_left = KEY_LEFT;
                    handle_reader_input(st, fake_left);
                } else {
                    int fake_right = KEY_RIGHT;
                    handle_reader_input(st, fake_right);
                }
            } else if (ev.y >= 4 && ev.y < rows - 1) {
                int fake_v = 'v';
                handle_reader_input(st, fake_v);
            }
        }
        return;
    }

}

static void handle_prompt_input(NcursesState *st, int ch) {
    if (ch == 27) {
        st->mode = st->prompt_return_mode;
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->prompt_len == 0) {
            set_status(st, "Input cannot be empty");
            return;
        }
        prompt_complete(st);
        return;
    }

    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (st->prompt_len > 0) {
            st->prompt_len--;
            st->prompt_buffer[st->prompt_len] = '\0';
        }
        return;
    }

    if (isprint(ch) && st->prompt_len + 1 < sizeof(st->prompt_buffer)) {
        st->prompt_buffer[st->prompt_len++] = (char)ch;
        st->prompt_buffer[st->prompt_len] = '\0';
    }
}

static void picker_select_entry(NcursesState *st, int idx) {
    const PickerEntry *e;

    if (st == NULL || idx < 0 || (size_t)idx >= st->picker_count) {
        return;
    }

    e = &st->picker_entries[idx];
    if (e->is_dir) {
        if (load_picker_entries(st, e->path) != 0) {
            set_status(st, "Failed to open directory");
        }
        return;
    }

    {
        BookRecord *book = NULL;
        size_t chapter_count = 0;
        int already_exists = 0;

        if (library_add_epub_path(st->lib,
                                  e->path,
                                  &book,
                                  &chapter_count,
                                  &already_exists) != 0) {
            set_status(st, "Failed to add EPUB");
            return;
        }

        if (already_exists) {
            set_status(st, "Book already exists in library");
        } else {
            set_status(st, "Book added to library");
        }

        if (book != NULL) {
            st->selected = (int)(book - st->lib->books);
        }

        st->mode = SCREEN_LIBRARY;
        (void)chapter_count;
    }
}

static void handle_file_picker_input(NcursesState *st, int ch) {
    if (ch == 27) {
        st->mode = SCREEN_LIBRARY;
        return;
    }

    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        char parent[PATH_MAX_LEN];

        parent_dir_of(st->picker_dir, parent, sizeof(parent));
        if (load_picker_entries(st, parent) != 0) {
            set_status(st, "Failed to open parent directory");
        }
        return;
    }

    if (ch == KEY_UP) {
        if (st->picker_selected > 0) {
            st->picker_selected--;
        }
        return;
    }

    if (ch == KEY_DOWN) {
        if ((size_t)(st->picker_selected + 1) < st->picker_count) {
            st->picker_selected++;
        }
        return;
    }

    if (ch == '/') {
        open_prompt(st, PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (ch == 'r' || ch == 'R') {
        if (load_picker_entries(st, st->picker_dir) != 0) {
            set_status(st, "Failed to refresh directory");
        }
        return;
    }

    if (ch == 'a' || ch == 'A' || ch == 10 || ch == KEY_ENTER) {
        if (st->picker_count == 0) {
            set_status(st, "Nothing to select here");
            return;
        }
        picker_select_entry(st, st->picker_selected);
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT ev;
        int rows;
        int cols;
        int list_rows;
        int idx;

        if (getmouse(&ev) != OK) {
            return;
        }
        if ((ev.bstate & BUTTON1_CLICKED) == 0 && (ev.bstate & BUTTON1_DOUBLE_CLICKED) == 0) {
            return;
        }

        getmaxyx(stdscr, rows, cols);
        (void)cols;
        list_rows = rows - 6;
        if (list_rows < 1) {
            list_rows = 1;
        }

        if (ev.y < 5 || ev.y >= 5 + list_rows) {
            return;
        }

        idx = st->picker_scroll + (ev.y - 5);
        if (idx < 0 || (size_t)idx >= st->picker_count) {
            return;
        }

        st->picker_selected = idx;
        if ((ev.bstate & BUTTON1_DOUBLE_CLICKED) != 0) {
            picker_select_entry(st, st->picker_selected);
        }
        return;
    }
}

static void handle_link_picker_input(NcursesState *st, int ch) {
    if (ch == 27) {
        st->mode = SCREEN_READER;
        return;
    }

    if (ch == KEY_UP) {
        if (st->link_selected > 0) {
            st->link_selected--;
        }
        return;
    }

    if (ch == KEY_DOWN) {
        if ((size_t)(st->link_selected + 1) < st->link_count) {
            st->link_selected++;
        }
        return;
    }

    if (ch == 't' || ch == 'T') {
        open_toc_or_index(st, "toc");
        return;
    }

    if (ch == 'i' || ch == 'I') {
        open_toc_or_index(st, "index");
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->link_count == 0 || st->link_selected < 0 ||
            (size_t)st->link_selected >= st->link_count) {
            set_status(st, "No link selected");
            return;
        }

        if (reader_runtime_open_link(st->lib,
                                     &st->runtime,
                                     st->link_source_chapter,
                                     st->link_entries[st->link_selected].href) != 0) {
            set_status(st, "Failed to open link");
            return;
        }

        st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        st->mode = SCREEN_READER;
        refresh_chapter_images(st);
        set_status(st, "Opened link target");
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT ev;
        int idx;
        if (getmouse(&ev) != OK) {
            return;
        }
        if ((ev.bstate & BUTTON1_CLICKED) == 0 && (ev.bstate & BUTTON1_DOUBLE_CLICKED) == 0) {
            return;
        }

        idx = ncurses_reader_link_picker_row_at(st, ev.y);
        if (idx < 0) {
            return;
        }

        st->link_selected = idx;
        if ((ev.bstate & BUTTON1_DOUBLE_CLICKED) != 0) {
            if (reader_runtime_open_link(st->lib,
                                         &st->runtime,
                                         st->link_source_chapter,
                                         st->link_entries[st->link_selected].href) != 0) {
                set_status(st, "Failed to open link");
                return;
            }

            st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
            st->mode = SCREEN_READER;
            refresh_chapter_images(st);
            set_status(st, "Opened link target");
        }
        return;
    }
}

static void handle_image_picker_input(NcursesState *st, int ch) {
    if (ch == 27) {
        st->mode = SCREEN_READER;
        return;
    }

    if (ch == KEY_UP) {
        if (st->image_selected > 0) {
            st->image_selected--;
        }
        return;
    }

    if (ch == KEY_DOWN) {
        if ((size_t)(st->image_selected + 1) < st->image_count) {
            st->image_selected++;
        }
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->image_count == 0 || st->image_selected < 0 ||
            (size_t)st->image_selected >= st->image_count) {
            set_status(st, "No image selected");
            return;
        }

#if defined(BYTEWHEEL_ENABLE_SIXEL)
        {
            const EpubImage *img = &st->image_entries[st->image_selected];
            int rows;
            int cols;
            ImageLayoutKind kind;

            if (!st->sixel_enabled) {
                set_status(st, "Sixel disabled via BYTEWHEEL_TUI_SIXEL=0");
                return;
            }

            getmaxyx(stdscr, rows, cols);

            def_prog_mode();
            endwin();
            printf("\x1b[2J\x1b[H");
            printf("Image: %s\n", img->label[0] != '\0' ? img->label : img->path);
            printf("Press Enter to return...\n");
            printf("\x1b[3;1H");
            fflush(stdout);

            kind = image_layout_detect_kind(NULL,
                                            NULL,
                                            img->label[0] != '\0' ? img->label : img->path);

            if (sixel_draw_temp_image_auto(&st->runtime,
                                           img,
                                           cols,
                                           rows,
                                           rows > 12 ? rows - 8 : rows,
                                           kind,
                                           NULL) != 0) {
                printf("\n[Sixel render failed]\n");
            }

            (void)getchar();

            reset_prog_mode();
            refresh();
            clear();
            set_status(st, "Rendered image");
        }
#else
        set_status(st, "Rebuild with -DBYTEWHEEL_ENABLE_SIXEL=ON");
#endif
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT ev;
        int idx;
        if (getmouse(&ev) != OK) {
            return;
        }
        if ((ev.bstate & BUTTON1_CLICKED) == 0 && (ev.bstate & BUTTON1_DOUBLE_CLICKED) == 0) {
            return;
        }

        idx = ncurses_reader_image_picker_row_at(st, ev.y);
        if (idx < 0) {
            return;
        }

        st->image_selected = idx;
        if ((ev.bstate & BUTTON1_DOUBLE_CLICKED) != 0) {
            int fake_enter = 10;
            handle_image_picker_input(st, fake_enter);
        }
        return;
    }
}

static void init_sixel_settings(NcursesState *st) {
#if defined(BYTEWHEEL_ENABLE_SIXEL)
    const char *env;
    if (st == NULL) {
        return;
    }
    st->sixel_enabled = 1;
    env = getenv("BYTEWHEEL_TUI_SIXEL");
    if (env != NULL &&
        (strcmp(env, "0") == 0 || strcasecmp(env, "off") == 0 || strcasecmp(env, "false") == 0)) {
        st->sixel_enabled = 0;
    }
#else
    (void)st;
#endif
}

int ui_ncurses_run(Library *lib) {
    NcursesState st;
    int running = 1;
    const char *home;
    char cwd[PATH_MAX_LEN];

    if (lib == NULL) {
        return -1;
    }

    memset(&st, 0, sizeof(st));
    st.lib = lib;
    st.mode = SCREEN_LIBRARY;
    init_sixel_settings(&st);

    home = getenv("HOME");
    if (home != NULL && home[0] != '\0') {
        copy_safe(st.picker_dir, sizeof(st.picker_dir), home);
    } else if (getcwd(cwd, sizeof(cwd)) != NULL) {
        copy_safe(st.picker_dir, sizeof(st.picker_dir), cwd);
    } else {
        copy_safe(st.picker_dir, sizeof(st.picker_dir), "/");
    }

    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    mousemask(BUTTON1_CLICKED | BUTTON1_DOUBLE_CLICKED, NULL);
    mouseinterval(150);
    timeout(-1);

    while (running) {
        int ch;

        if (st.mode == SCREEN_LIBRARY) {
            render_library(&st);
        } else if (st.mode == SCREEN_READER) {
            render_reader_page(&st);
        } else if (st.mode == SCREEN_FILE_PICKER) {
            render_file_picker(&st);
        } else if (st.mode == SCREEN_LINK_PICKER) {
            render_link_picker(&st);
        } else if (st.mode == SCREEN_IMAGE_PICKER) {
            render_image_picker(&st);
        } else {
            render_prompt(&st);
        }

        ch = getch();
        if (ch == ERR) {
            continue;
        }

        handle_global_quit(&st, ch, &running);
        if (!running) {
            continue;
        }

        if (st.mode == SCREEN_LIBRARY) {
            handle_library_input(&st, ch, &running);
        } else if (st.mode == SCREEN_READER) {
            handle_reader_input(&st, ch);
        } else if (st.mode == SCREEN_FILE_PICKER) {
            handle_file_picker_input(&st, ch);
        } else if (st.mode == SCREEN_LINK_PICKER) {
            handle_link_picker_input(&st, ch);
        } else if (st.mode == SCREEN_IMAGE_PICKER) {
            handle_image_picker_input(&st, ch);
        } else {
            handle_prompt_input(&st, ch);
        }
    }

    endwin();
    library_save(lib);
    return 0;
}
