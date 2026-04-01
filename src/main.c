#include "library.h"
#include "library_actions.h"
#include "command_keybinds.h"
#include "image_layout.h"
#include "pagination.h"
#include "reader_position.h"
#include "reader_runtime.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#endif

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

#define INPUT_MAX 8192
#define CLI_DEFAULT_PAGE_COLS 78
#define CLI_DEFAULT_PAGE_LINES 22
#define CLI_LINK_PICKER_LIMIT 128

typedef enum {
    LINK_SCOPE_PAGE = 0,
    LINK_SCOPE_CHAPTER = 1
} CliLinkScope;

typedef struct {
    EpubImage entries[EPUB_MAX_IMAGES];
    size_t count;
} CliImageCache;

typedef struct {
    EpubLink entries[EPUB_MAX_LINKS];
    size_t count;
} CliLinkCache;

typedef struct {
    int row_start;
    int row_end;
    int col_start;
    int col_end;
    size_t link_idx;
} CliPageLinkHit;

typedef struct {
    int row_start;
    int row_end;
    size_t image_idx;
} CliPageImageHit;

typedef struct {
    EpubLink links[CLI_LINK_PICKER_LIMIT];
    size_t link_count;
    char source_chapter[PATH_MAX_LEN];
    CliPageLinkHit hits[CLI_LINK_PICKER_LIMIT];
    size_t hit_count;
} CliPageLinkMap;

typedef struct {
    CliPageImageHit hits[EPUB_MAX_IMAGES];
    size_t hit_count;
} CliPageImageMap;

static CliPageLinkMap g_cli_page_link_map;
static CliPageImageMap g_cli_page_image_map;

static int find_image_marker_in_line(const char *line,
                                     const char **marker_start_out,
                                     const char **marker_end_out,
                                     size_t *index_out);
static void print_reader_visual_line(const char *line_text);
static int starts_with_prefix_ci(const char *text, const char *prefix);
static const char *display_image_label(const EpubImage *img,
                                       char *buf,
                                       size_t buf_size);
static int cli_show_image_fullscreen(const ReaderRuntime *runtime,
                                     const EpubImage *img,
                                     size_t term_rows,
                                     size_t term_cols);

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
        if (scale > 2.20f) {
            scale = 2.20f;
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

    (void)sixel_encoder_setopt(encoder, SIXEL_OPTFLAG_OUTPUT, "-");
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
    sixel_encoder_unref(encoder);
    free(pixels);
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

static int estimate_cli_image_layout(const unsigned char *data,
                                     size_t data_size,
                                     size_t term_rows,
                                     size_t term_cols,
                                     const char *line_text,
                                     const EpubImage *img,
                                     int *width_out,
                                     int *height_out) {
    int image_w = 0;
    int image_h = 0;
    int avail_width;
    int avail_height;
    ImageLayoutKind kind;
    ImageLayoutPlan plan;
    const char *after = NULL;

    if (width_out == NULL || height_out == NULL) {
        return -1;
    }

    *width_out = (int)((term_cols > 12 ? term_cols - 1 : term_cols) * 8);
    *height_out = (int)((term_rows > 8 ? term_rows - 4 : term_rows) * 16);

    if (*width_out <= 0 || *height_out <= 0) {
        return -1;
    }

    if (line_text != NULL) {
        const char *end = strchr(line_text, ']');
        if (end != NULL) {
            after = end + 1;
            while (*after != '\0' && isspace((unsigned char)*after)) {
                after++;
            }
        }
    }

    kind = image_layout_detect_kind(NULL,
                                    after,
                                    img != NULL ? (img->label[0] != '\0' ? img->label : img->path) : NULL);

    if (probe_image_size(data, data_size, &image_w, &image_h) != 0 || image_w <= 0 || image_h <= 0) {
        return -1;
    }

    avail_width = (int)((term_cols > 12 ? term_cols - 1 : term_cols) * 8);
    avail_height = (int)((term_rows > 10 ? term_rows - 5 : term_rows - 2) * 16);
    if (avail_height < 48) {
        avail_height = 48;
    }

    if (image_layout_plan(image_w,
                          image_h,
                          avail_width,
                          avail_height,
                          16,
                          (int)(term_rows > 18 ? term_rows / 3 : 4),
                          kind,
                          &plan) != 0) {
        return -1;
    }

    *width_out = plan.width_px;
    *height_out = plan.height_px;
    return 0;
}
#endif

static void copy_safe(char *dst, size_t dst_size, const char *src) {
    if (dst_size == 0) {
        return;
    }

    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static char *trim_left(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    return s;
}

static void trim_right(char *s) {
    size_t len;

    if (s == NULL) {
        return;
    }

    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[len - 1] = '\0';
        len--;
    }
}

static char *normalize_arg(char *s) {
    size_t len;

    s = trim_left(s);
    trim_right(s);

    len = strlen(s);
    if (len >= 2) {
        if ((s[0] == '"' && s[len - 1] == '"') || (s[0] == '\'' && s[len - 1] == '\'')) {
            s[len - 1] = '\0';
            s++;
        }
    }

    return s;
}

static char *next_arg_token(char **cursor) {
    char *p;
    char *start;

    if (cursor == NULL || *cursor == NULL) {
        return NULL;
    }

    p = *cursor;
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }

    if (*p == '\0') {
        *cursor = p;
        return NULL;
    }

    if (*p == '"' || *p == '\'') {
        char quote = *p;
        p++;
        start = p;
        while (*p != '\0' && *p != quote) {
            p++;
        }
        if (*p == quote) {
            *p = '\0';
            p++;
        }
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }
        *cursor = p;
        return start;
    }

    start = p;
    while (*p != '\0' && !isspace((unsigned char)*p)) {
        p++;
    }
    if (*p != '\0') {
        *p = '\0';
        p++;
    }
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }
    *cursor = p;
    return start;
}

static int parse_convert_tokens(char *args,
                                char *mode_out,
                                size_t mode_out_size,
                                char *in_out,
                                size_t in_out_size,
                                char *out_out,
                                size_t out_out_size) {
    char *cursor;
    char *mode;
    char *in_path;
    char *out_path;
    char *extra;

    if (args == NULL || mode_out == NULL || mode_out_size == 0 || in_out == NULL || in_out_size == 0 ||
        out_out == NULL || out_out_size == 0) {
        return -1;
    }

    mode_out[0] = '\0';
    in_out[0] = '\0';
    out_out[0] = '\0';

    cursor = args;
    mode = next_arg_token(&cursor);
    in_path = next_arg_token(&cursor);
    out_path = next_arg_token(&cursor);
    extra = next_arg_token(&cursor);

    if (mode == NULL || in_path == NULL || out_path == NULL || extra != NULL) {
        return -1;
    }

    copy_safe(mode_out, mode_out_size, mode);
    copy_safe(in_out, in_out_size, in_path);
    copy_safe(out_out, out_out_size, out_path);
    return 0;
}

static int is_integer_string(const char *s) {
    size_t i;

    if (s == NULL || s[0] == '\0') {
        return 0;
    }

    for (i = 0; s[i] != '\0'; ++i) {
        if (!isdigit((unsigned char)s[i])) {
            return 0;
        }
    }

    return 1;
}

static int read_single_key(void) {
#if defined(_WIN32)
    return getchar();
#else
    struct termios oldt;
    struct termios newt;
    int ch;

    if (!isatty(STDIN_FILENO)) {
        return getchar();
    }

    if (tcgetattr(STDIN_FILENO, &oldt) != 0) {
        return getchar();
    }

    newt = oldt;
    newt.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    newt.c_cc[VMIN] = 1;
    newt.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &newt) != 0) {
        return getchar();
    }

    ch = getchar();
    (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
    return ch;
#endif
}

static int cli_stdout_supports_ansi(void) {
#if defined(_WIN32)
    return 0;
#else
    return isatty(STDOUT_FILENO);
#endif
}

static void cli_enable_mouse_reporting(void) {
#if defined(_WIN32)
    return;
#else
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return;
    }
    printf("\x1b[?1000h\x1b[?1006h");
    fflush(stdout);
#endif
}

static void cli_disable_mouse_reporting(void) {
#if defined(_WIN32)
    return;
#else
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return;
    }
    printf("\x1b[?1000l\x1b[?1006l");
    fflush(stdout);
#endif
}

static size_t cli_print_centered_wrapped_text(const char *text,
                                              size_t term_cols,
                                              size_t max_lines,
                                              int emit) {
    char local[EPUB_IMAGE_LABEL_MAX * 2 + 32];
    const char *p;
    size_t lines = 0;

    if (text == NULL || text[0] == '\0' || term_cols == 0 || max_lines == 0) {
        return 0;
    }

    copy_safe(local, sizeof(local), text);
    trim_right(local);
    {
        char *trimmed = trim_left(local);
        if (trimmed != local) {
            memmove(local, trimmed, strlen(trimmed) + 1);
        }
    }
    if (local[0] == '\0') {
        return 0;
    }

    p = local;
    while (*p != '\0' && lines < max_lines) {
        const char *line_start = p;
        const char *last_space = NULL;
        size_t take = 0;
        size_t i;
        char line[EPUB_IMAGE_LABEL_MAX * 2 + 32];

        while (*p != '\0') {
            size_t cand_take = (size_t)(p - line_start + 1);
            if (cand_take >= sizeof(line)) {
                break;
            }
            if (*p == ' ') {
                last_space = p;
            }
            if (cand_take > term_cols) {
                break;
            }
            take = cand_take;
            p++;
        }

        if (take == 0) {
            take = term_cols < sizeof(line) - 1 ? term_cols : sizeof(line) - 1;
            if (take == 0) {
                break;
            }
        } else if (*p != '\0' && last_space != NULL && last_space >= line_start) {
            take = (size_t)(last_space - line_start);
            p = last_space + 1;
            while (*p == ' ') {
                p++;
            }
        }

        if (take >= sizeof(line)) {
            take = sizeof(line) - 1;
        }
        for (i = 0; i < take; ++i) {
            line[i] = line_start[i];
        }
        line[take] = '\0';
        trim_right(line);

        if (line[0] == '\0') {
            continue;
        }

        if (lines + 1 == max_lines && *p != '\0') {
            size_t len = strlen(line);
            while (len + 3 > term_cols && len > 0) {
                line[len - 1] = '\0';
                len--;
            }
            if (len + 3 < sizeof(line)) {
                strcat(line, "...");
            }
        }

        if (emit) {
            size_t len = strlen(line);
            size_t pad = term_cols > len ? (term_cols - len) / 2 : 0;
            printf("%*s%s\n", (int)pad, "", line);
        }
        lines++;
        while (*p == ' ') {
            p++;
        }
    }

    return lines;
}

static int cli_wait_for_image_view_input(void) {
    int ch;

    fflush(stdout);
    while (1) {
        ch = read_single_key();
        if (ch == EOF) {
            return 'q';
        }
        if (ch == 'q' || ch == 'Q' || ch == '\n' || ch == '\r' || ch == ' ') {
            return ch;
        }
    }
}

static const char *runtime_source_chapter(const ReaderRuntime *runtime) {
    if (runtime == NULL) {
        return NULL;
    }
    if (runtime->doc_type == READER_DOC_PDF) {
        return "";
    }
    if (runtime->pos.chapter >= runtime->epub.chapter_count) {
        return NULL;
    }
    return runtime->epub.chapter_paths[runtime->pos.chapter];
}

static size_t runtime_total_units(const ReaderRuntime *runtime) {
    if (runtime == NULL) {
        return 0;
    }
    return reader_runtime_doc_page_count(runtime);
}

static const char *runtime_unit_label(const ReaderRuntime *runtime) {
    if (runtime != NULL && runtime->doc_type == READER_DOC_PDF) {
        return "Page";
    }
    return "Chapter";
}

static const char *runtime_unit_label_lower(const ReaderRuntime *runtime) {
    if (runtime != NULL && runtime->doc_type == READER_DOC_PDF) {
        return "page";
    }
    return "chapter";
}

static const char *display_label_for_link(const EpubLink *link,
                                          const char *context,
                                          char *buf,
                                          size_t buf_size) {
    const char *label;
    char work[EPUB_LINK_LABEL_MAX];

    if (buf == NULL || buf_size == 0 || link == NULL) {
        return link != NULL ? link->href : "";
    }

    label = link->label[0] != '\0' ? link->label : link->href;
    copy_safe(work, sizeof(work), label);
    trim_right(work);
    {
        char *trimmed = trim_left(work);
        if (trimmed != work) {
            memmove(work, trimmed, strlen(trimmed) + 1);
        }
    }

    if ((work[0] == '\0' || strlen(work) < 3 || (is_integer_string(work) && strlen(work) < 5)) &&
        context != NULL && context[0] != '\0') {
        snprintf(buf, buf_size, "%s - %s", label, context);
        return buf;
    }

    return label;
}

static int cli_reader_jump_special(Library *lib, ReaderRuntime *runtime, const char *kind) {
    if (runtime != NULL && runtime->doc_type == READER_DOC_PDF) {
        printf("Special navigation is not available for native PDF mode yet.\n");
        return -1;
    }

    if (reader_runtime_open_special(lib, runtime, kind) != 0) {
        if (strcmp(kind, "toc") == 0) {
            printf("No table of contents chapter found.\n");
        } else {
            printf("No index chapter found.\n");
        }
        return -1;
    }
    return 0;
}

static int read_next_line_token(const char *text,
                                size_t text_len,
                                size_t *cursor,
                                const char **line_start,
                                const char **line_end) {
    size_t i;

    if (text == NULL || cursor == NULL || line_start == NULL || line_end == NULL) {
        return -1;
    }
    if (*cursor >= text_len) {
        return 1;
    }

    i = *cursor;
    *line_start = text + i;
    while (i < text_len && text[i] != '\n' && text[i] != '\r') {
        i++;
    }
    *line_end = text + i;

    while (i < text_len && (text[i] == '\n' || text[i] == '\r')) {
        i++;
    }
    *cursor = i;
    return 0;
}

static int match_link_for_line(const EpubLink *links,
                               size_t link_count,
                               const char *line_start,
                               const char *line_end,
                               int *used,
                               size_t *link_idx_out,
                               int *score_out) {
    size_t i;
    char line_buf[EPUB_LINK_LABEL_MAX];
    size_t n;
    int best_score = 0;
    size_t best_idx = 0;

    if (links == NULL || line_start == NULL || line_end == NULL || used == NULL || link_idx_out == NULL ||
        score_out == NULL || line_end <= line_start) {
        return -1;
    }

    n = (size_t)(line_end - line_start);
    if (n >= sizeof(line_buf)) {
        n = sizeof(line_buf) - 1;
    }
    memcpy(line_buf, line_start, n);
    line_buf[n] = '\0';
    trim_right(line_buf);

    {
        char *trimmed = trim_left(line_buf);
        if (trimmed != line_buf) {
            memmove(line_buf, trimmed, strlen(trimmed) + 1);
        }
    }

    if (line_buf[0] == '\0') {
        return -1;
    }

    for (i = 0; i < link_count; ++i) {
        char label[EPUB_LINK_LABEL_MAX];
        int score = 0;

        if (used[i]) {
            continue;
        }

        copy_safe(label, sizeof(label), links[i].label);
        trim_right(label);
        {
            char *trimmed = trim_left(label);
            if (trimmed != label) {
                memmove(label, trimmed, strlen(trimmed) + 1);
            }
        }

        if (label[0] == '\0') {
            copy_safe(label, sizeof(label), links[i].href);
        }

        if (strstr(line_buf, label) != NULL || strstr(label, line_buf) != NULL) {
            score = 100;
        } else {
            size_t tok_i = 0;
            int token_hits = 0;
            while (line_buf[tok_i] != '\0') {
                while (line_buf[tok_i] != '\0' && isspace((unsigned char)line_buf[tok_i])) {
                    tok_i++;
                }
                if (line_buf[tok_i] == '\0') {
                    break;
                }
                {
                    size_t start = tok_i;
                    char token[48];
                    size_t tk_len;
                    while (line_buf[tok_i] != '\0' && !isspace((unsigned char)line_buf[tok_i])) {
                        tok_i++;
                    }
                    tk_len = tok_i - start;
                    if (tk_len > 2) {
                        if (tk_len >= sizeof(token)) {
                            tk_len = sizeof(token) - 1;
                        }
                        memcpy(token, line_buf + start, tk_len);
                        token[tk_len] = '\0';
                        if (strstr(label, token) != NULL) {
                            token_hits++;
                        }
                    }
                }
            }
            score = token_hits * 10;
            if (strlen(line_buf) < 5 && is_integer_string(line_buf)) {
                score = 0;
            }
        }

        if (score > best_score) {
            best_score = score;
            best_idx = i;
        }
    }

    if (best_score <= 0) {
        return -1;
    }

    *link_idx_out = best_idx;
    *score_out = best_score;
    return 0;
}

static int line_matches_link(const char *line_text,
                             const EpubLink *links,
                             size_t link_count,
                             int *used,
                             size_t *link_idx_out) {
    int score = 0;

    if (line_text == NULL || links == NULL || used == NULL || link_idx_out == NULL) {
        return 0;
    }

    if (match_link_for_line(links,
                            link_count,
                            line_text,
                            line_text + strlen(line_text),
                            used,
                            link_idx_out,
                            &score) == 0 &&
        score >= 16) {
        return 1;
    }
    return 0;
}

static void estimate_link_column_span(const char *line_text,
                                      const EpubLink *link,
                                      int *col_start_out,
                                      int *col_end_out) {
    const char *label;
    const char *p;
    size_t len;

    if (col_start_out != NULL) {
        *col_start_out = 1;
    }
    if (col_end_out != NULL) {
        *col_end_out = 200;
    }
    if (line_text == NULL || link == NULL) {
        return;
    }

    label = link->label[0] != '\0' ? link->label : link->href;
    if (label == NULL || label[0] == '\0') {
        return;
    }

    p = strstr(line_text, label);
    if (p == NULL) {
        return;
    }

    len = strlen(label);
    if (len == 0) {
        return;
    }

    if (col_start_out != NULL) {
        *col_start_out = (int)(p - line_text) + 1;
    }
    if (col_end_out != NULL) {
        *col_end_out = (int)(p - line_text + len + 1);
    }
}

static void reset_cli_page_link_map(void) {
    memset(&g_cli_page_link_map, 0, sizeof(g_cli_page_link_map));
}

static void reset_cli_page_image_map(void) {
    memset(&g_cli_page_image_map, 0, sizeof(g_cli_page_image_map));
}

static void record_cli_page_link_hit(int row_start,
                                     int row_end,
                                     int col_start,
                                     int col_end,
                                     size_t link_idx) {
    if (g_cli_page_link_map.hit_count >= CLI_LINK_PICKER_LIMIT) {
        return;
    }

    g_cli_page_link_map.hits[g_cli_page_link_map.hit_count].row_start = row_start;
    g_cli_page_link_map.hits[g_cli_page_link_map.hit_count].row_end = row_end;
    g_cli_page_link_map.hits[g_cli_page_link_map.hit_count].col_start = col_start;
    g_cli_page_link_map.hits[g_cli_page_link_map.hit_count].col_end = col_end;
    g_cli_page_link_map.hits[g_cli_page_link_map.hit_count].link_idx = link_idx;
    g_cli_page_link_map.hit_count++;
}

static void record_cli_page_image_hit(int row_start, int row_end, size_t image_idx) {
    if (g_cli_page_image_map.hit_count >= EPUB_MAX_IMAGES) {
        return;
    }

    g_cli_page_image_map.hits[g_cli_page_image_map.hit_count].row_start = row_start;
    g_cli_page_image_map.hits[g_cli_page_image_map.hit_count].row_end = row_end;
    g_cli_page_image_map.hits[g_cli_page_image_map.hit_count].image_idx = image_idx;
    g_cli_page_image_map.hit_count++;
}

static int open_cli_link_by_index(Library *lib,
                                  ReaderRuntime *runtime,
                                  const char *source_chapter,
                                  const EpubLink *links,
                                  size_t link_count,
                                  size_t idx,
                                  int *navigated_out) {
    const char *href;
    int external = 0;

    if (runtime == NULL || links == NULL || idx >= link_count) {
        return -1;
    }

    if (navigated_out != NULL) {
        *navigated_out = 0;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        printf("Internal links are not available in native PDF mode yet.\n");
        return -1;
    }

    href = links[idx].href;
    if (href != NULL &&
        (strstr(href, "://") != NULL || starts_with_prefix_ci(href, "mailto:") || starts_with_prefix_ci(href, "tel:"))) {
        external = 1;
    }

    if (!external && (source_chapter == NULL || source_chapter[0] == '\0')) {
        printf("Missing source chapter for internal link.\n");
        return -1;
    }

    if (reader_runtime_open_link(lib,
                                 runtime,
                                 source_chapter,
                                 href) != 0) {
        printf("Failed to open link target.\n");
        return -1;
    }

    if (external) {
        printf("Opened external link in browser.\n");
    } else if (navigated_out != NULL) {
        *navigated_out = 1;
    }

    return 0;
}

static int open_cli_link_from_mouse_sequence(const char *line,
                                             Library *lib,
                                             ReaderRuntime *runtime,
                                             const CliImageCache *image_cache,
                                             size_t term_rows,
                                             size_t term_cols,
                                             int *navigated_out) {
    int b = -1;
    int x = -1;
    int y = -1;
    char action = '\0';
    const char *p = line;
    size_t i;
    size_t best_i = (size_t)-1;
    int navigated = 0;

    if (navigated_out != NULL) {
        *navigated_out = 0;
    }

    if (line == NULL || lib == NULL || runtime == NULL) {
        return 0;
    }

    if (sscanf(p, "\x1b[<%d;%d;%d%c", &b, &x, &y, &action) != 4) {
        return 0;
    }

    if (action != 'M') {
        return 1;
    }

    if ((b & 3) != 0) {
        return 1;
    }

    if (x < 1 || y < 1) {
        return 1;
    }

    if (g_cli_page_link_map.hit_count > 0 && g_cli_page_link_map.link_count > 0) {
        size_t row_match = (size_t)-1;
        for (i = 0; i < g_cli_page_link_map.hit_count; ++i) {
            if (y >= g_cli_page_link_map.hits[i].row_start && y <= g_cli_page_link_map.hits[i].row_end) {
                if (row_match == (size_t)-1) {
                    row_match = i;
                }
                if (x >= g_cli_page_link_map.hits[i].col_start && x <= g_cli_page_link_map.hits[i].col_end) {
                    best_i = i;
                    break;
                }
            }
        }
        if (best_i == (size_t)-1) {
            best_i = row_match;
        }
    }

    if (best_i != (size_t)-1 && g_cli_page_link_map.link_count > 0) {
        (void)open_cli_link_by_index(lib,
                                     runtime,
                                     g_cli_page_link_map.source_chapter,
                                     g_cli_page_link_map.links,
                                     g_cli_page_link_map.link_count,
                                     g_cli_page_link_map.hits[best_i].link_idx,
                                     &navigated);
    } else {
        for (i = 0; i < g_cli_page_image_map.hit_count; ++i) {
            if (y >= g_cli_page_image_map.hits[i].row_start && y <= g_cli_page_image_map.hits[i].row_end) {
                size_t img_idx = g_cli_page_image_map.hits[i].image_idx;
                if (image_cache != NULL && img_idx < image_cache->count) {
                    (void)cli_show_image_fullscreen(runtime,
                                                    &image_cache->entries[img_idx],
                                                    term_rows,
                                                    term_cols);
                    navigated = 1;
                }
                break;
            }
        }
    }
    if (navigated_out != NULL) {
        *navigated_out = navigated;
    }
    return 1;
}

static void print_reader_visual_line_with_link(const char *line_text, int is_link_line) {
    if (is_link_line) {
        printf("\x1b[38;5;39m\x1b[4m");
    }
    print_reader_visual_line(line_text);
    if (is_link_line) {
        printf("\x1b[0m");
    }
}

static int collect_link_indices_on_current_page(const ReaderRuntime *runtime,
                                                const EpubLink *links,
                                                size_t link_count,
                                                size_t max_lines,
                                                size_t max_cols,
                                                size_t *indices_out,
                                                size_t indices_cap,
                                                size_t *count_out) {
    char *text = NULL;
    size_t text_len = 0;
    size_t start;
    PageLayout layout;
    size_t i;
    int used[EPUB_MAX_LINKS];

    if (runtime == NULL || links == NULL || indices_out == NULL || count_out == NULL) {
        return -1;
    }

    *count_out = 0;
    memset(used, 0, sizeof(used));

    if (reader_runtime_load_current_text(runtime, &text, &text_len, NULL, READER_PAGE_CHARS) != 0) {
        return -1;
    }

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &start) != 0) {
        epub_free_text(text);
        return -1;
    }

    if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
        epub_free_text(text);
        return -1;
    }

    for (i = 0; i < layout.line_count && *count_out < indices_cap; ++i) {
        const char *line = layout.lines[i];
        size_t idx = 0;
        int score = 0;
        if (line == NULL || line[0] == '\0') {
            continue;
        }
        if (match_link_for_line(links,
                                link_count,
                                line,
                                line + strlen(line),
                                used,
                                &idx,
                                &score) == 0 &&
            score >= 16 && idx < link_count) {
            indices_out[*count_out] = idx;
            (*count_out)++;
            used[idx] = 1;
        }
    }

    pagination_free(&layout);
    epub_free_text(text);
    return 0;
}

static void print_link_picker_entry(size_t idx, const EpubLink *link, const char *context) {
    char label[EPUB_LINK_LABEL_MAX];
    copy_safe(label, sizeof(label), link != NULL ? link->label : "");
    trim_right(label);
    {
        char *trimmed = trim_left(label);
        if (trimmed != label) {
            memmove(label, trimmed, strlen(trimmed) + 1);
        }
    }
    if (label[0] == '\0' && link != NULL) {
        copy_safe(label, sizeof(label), link->href);
    }
    if (context != NULL && context[0] != '\0') {
        printf("  %3zu) %s  [%s]\n", idx + 1, label, context);
    } else {
        printf("  %3zu) %s\n", idx + 1, label);
    }
}

static int cli_reader_open_link_picker(Library *lib,
                                       ReaderRuntime *runtime,
                                       CliLinkScope *scope_state,
                                       size_t max_lines,
                                       size_t max_cols) {
    EpubLink links[CLI_LINK_PICKER_LIMIT];
    size_t link_count = 0;
    size_t page_indices[CLI_LINK_PICKER_LIMIT];
    char page_contexts[CLI_LINK_PICKER_LIMIT][EPUB_LINK_LABEL_MAX];
    size_t page_count = 0;
    char input[INPUT_MAX];
    size_t i;
    const char *source_chapter;
    CliLinkScope scope;

    if (lib == NULL || runtime == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        printf("Link picker is not available for native PDF mode yet.\n");
        return 0;
    }

    source_chapter = runtime_source_chapter(runtime);
    scope = scope_state != NULL ? *scope_state : LINK_SCOPE_PAGE;

    if (reader_runtime_collect_links(lib,
                                     runtime,
                                     links,
                                     sizeof(links) / sizeof(links[0]),
                                     &link_count) != 0) {
        printf("Failed to collect links from current %s.\n", runtime_unit_label_lower(runtime));
        return -1;
    }

    if (link_count == 0) {
        printf("No hyperlinks found in this %s.\n",
               runtime->doc_type == READER_DOC_PDF ? "PDF page" : "chapter");
        return 0;
    }

    if (collect_link_indices_on_current_page(runtime,
                                             links,
                                             link_count,
                                             max_lines,
                                             max_cols,
                                             page_indices,
                                             sizeof(page_indices) / sizeof(page_indices[0]),
                                             &page_count) != 0) {
        page_count = 0;
    }

    if (page_count > 0) {
        char *text = NULL;
        size_t text_len = 0;
        size_t start = 0;
        PageLayout layout;
        size_t ctx_i = 0;
        int used[CLI_LINK_PICKER_LIMIT];

        memset(used, 0, sizeof(used));
        for (ctx_i = 0; ctx_i < page_count; ++ctx_i) {
            page_contexts[ctx_i][0] = '\0';
        }

        if (reader_runtime_load_current_text(runtime, &text, &text_len, NULL, READER_PAGE_CHARS) == 0 &&
            pagination_page_start_for_offset(text,
                                             text_len,
                                             runtime->pos.char_offset,
                                             max_lines,
                                             max_cols,
                                             &start) == 0 &&
            pagination_layout(text, text_len, start, max_lines, max_cols, &layout) == 0) {
            for (ctx_i = 0; ctx_i < layout.line_count; ++ctx_i) {
                size_t link_idx = 0;
                int score = 0;
                size_t out_i;
                if (layout.lines[ctx_i] == NULL || layout.lines[ctx_i][0] == '\0') {
                    continue;
                }
                if (match_link_for_line(links,
                                        link_count,
                                        layout.lines[ctx_i],
                                        layout.lines[ctx_i] + strlen(layout.lines[ctx_i]),
                                        used,
                                        &link_idx,
                                        &score) == 0 &&
                    score >= 16) {
                    for (out_i = 0; out_i < page_count; ++out_i) {
                        if (page_indices[out_i] == link_idx && page_contexts[out_i][0] == '\0') {
                            copy_safe(page_contexts[out_i],
                                      sizeof(page_contexts[out_i]),
                                      layout.lines[ctx_i]);
                            break;
                        }
                    }
                    used[link_idx] = 1;
                }
            }
            pagination_free(&layout);
        }
        epub_free_text(text);
    }

    while (1) {
        printf("\nLink Picker (%s)\n", scope == LINK_SCOPE_PAGE ? "page" : "chapter");
        if (scope == LINK_SCOPE_PAGE) {
            if (page_count == 0) {
                printf("No page-scoped links detected. Press 'c' for chapter links.\n");
            } else {
                for (i = 0; i < page_count; ++i) {
                    size_t idx = page_indices[i];
                    char display[EPUB_LINK_LABEL_MAX * 2];
                    const char *label = display_label_for_link(&links[idx],
                                                               page_contexts[i],
                                                               display,
                                                               sizeof(display));
                    printf("  %3zu) %s\n", i + 1, label);
                }
            }
        } else {
            for (i = 0; i < link_count; ++i) {
                char display[EPUB_LINK_LABEL_MAX * 2];
                const char *label = display_label_for_link(&links[i], NULL, display, sizeof(display));
                printf("  %3zu) %s\n", i + 1, label);
            }
        }

        printf("Pick number, 'c' toggle page/chapter, Enter cancel: ");
        if (fgets(input, sizeof(input), stdin) == NULL) {
            printf("\n");
            return 0;
        }

        trim_right(input);
        if (input[0] == '\0' || strcmp(input, "q") == 0) {
            return 0;
        }

        if (strcmp(input, "c") == 0 || strcmp(input, "C") == 0) {
            scope = scope == LINK_SCOPE_PAGE ? LINK_SCOPE_CHAPTER : LINK_SCOPE_PAGE;
            if (scope_state != NULL) {
                *scope_state = scope;
            }
            continue;
        }

        if (!is_integer_string(input)) {
            printf("Invalid link selection.\n");
            continue;
        }

        {
            unsigned long n = strtoul(input, NULL, 10);
            size_t chosen_idx;

            if (scope == LINK_SCOPE_PAGE) {
                if (n < 1 || n > page_count) {
                    printf("Link out of range (1-%zu).\n", page_count);
                    continue;
                }
                chosen_idx = page_indices[n - 1];
            } else {
                if (n < 1 || n > link_count) {
                    printf("Link out of range (1-%zu).\n", link_count);
                    continue;
                }
                chosen_idx = n - 1;
            }

            if (open_cli_link_by_index(lib,
                                       runtime,
                                       source_chapter,
                                       links,
                                       link_count,
                                       chosen_idx,
                                       NULL) != 0) {
                return -1;
            }
        }

        return 0;
    }
}

static int cli_refresh_images(ReaderRuntime *runtime, CliImageCache *cache) {
    if (runtime == NULL || cache == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        cache->count = 0;
        return 0;
    }

    cache->count = 0;
    if (reader_runtime_collect_images(runtime,
                                      cache->entries,
                                      sizeof(cache->entries) / sizeof(cache->entries[0]),
                                      &cache->count) != 0) {
        return -1;
    }

    return 0;
}

static int cli_show_images(const CliImageCache *cache) {
    size_t i;

    if (cache == NULL) {
        return -1;
    }

    if (cache->count == 0) {
        printf("No images in this chapter/page.\n");
        return 0;
    }

    printf("\nImages in current chapter/page (%zu):\n", cache->count);
    for (i = 0; i < cache->count; ++i) {
        const EpubImage *img = &cache->entries[i];
        char label_buf[EPUB_IMAGE_LABEL_MAX * 2 + 8];
        const char *label = display_image_label(img, label_buf, sizeof(label_buf));
        printf("  %3zu) %s\n", i + 1, label);
    }

    return 0;
}

static int cli_show_image_fullscreen(const ReaderRuntime *runtime,
                                     const EpubImage *img,
                                     size_t term_rows,
                                     size_t term_cols) {
#if !defined(BYTEWHEEL_ENABLE_SIXEL)
    (void)runtime;
    (void)img;
    (void)term_rows;
    (void)term_cols;
    printf("Image viewing requires SIXEL build support.\n");
    return -1;
#else
    unsigned char *data = NULL;
    size_t data_size = 0;
    int render_w;
    int render_h;
    int base_w;
    int base_h;
    size_t caption_lines = 0;
    char caption_buf[EPUB_IMAGE_LABEL_MAX * 2 + 32];
    int title_rows = 2;
    int show_alt_only = 0;
    int closed = 0;

    if (runtime == NULL || img == NULL) {
        return -1;
    }

    if (reader_runtime_read_image_bytes(runtime, img->path, &data, &data_size) != 0 || data == NULL || data_size == 0) {
        epub_free_bytes(data);
        printf("Failed to load selected image bytes.\n");
        return -1;
    }

    caption_buf[0] = '\0';
    if (img->alt[0] != '\0') {
        copy_safe(caption_buf, sizeof(caption_buf), img->alt);
    } else if (img->label[0] != '\0') {
        copy_safe(caption_buf, sizeof(caption_buf), img->label);
    } else {
        copy_safe(caption_buf, sizeof(caption_buf), img->path);
    }
    caption_lines = cli_print_centered_wrapped_text(caption_buf, term_cols, 3, 0);
    if (caption_lines > 0) {
        title_rows += (int)caption_lines;
    }

    base_w = (int)(term_cols * 8 * 2.55f);
    base_h = (int)((term_rows > (size_t)(title_rows + 1) ? term_rows - (size_t)(title_rows + 1) : term_rows) * 16 * 2.45f);
    render_w = base_w;
    render_h = base_h;

    (void)estimate_cli_image_layout(data,
                                    data_size,
                                    term_rows,
                                    term_cols,
                                    "[IMG:1] figure",
                                    img,
                                    &render_w,
                                    &render_h);

    if (render_w < base_w) {
        render_w = base_w;
    }
    if (render_h < base_h) {
        render_h = base_h;
    }

    while (!closed) {
        printf("\x1b[2J\x1b[H");
        if (cli_stdout_supports_ansi()) {
            printf("\x1b[?25l");
            printf("\x1b[%zu;1H", (size_t)1);
        }

        if (show_alt_only && img->alt[0] != '\0') {
            (void)cli_print_centered_wrapped_text("Alt text", term_cols, 1, 1);
            printf("\n");
            (void)cli_print_centered_wrapped_text(img->alt, term_cols, term_rows > 6 ? term_rows - 6 : 1, 1);
            printf("\n");
            printf("Press space to return to image, q/Enter to close.\n");
        } else {
            if (img->alt[0] != '\0') {
                (void)cli_print_centered_wrapped_text(img->alt, term_cols, 3, 1);
            } else {
                (void)cli_print_centered_wrapped_text(img->label[0] != '\0' ? img->label : img->path,
                                                      term_cols,
                                                      2,
                                                      1);
            }
            printf("\n");

            if (cli_stdout_supports_ansi()) {
                size_t free_lines = term_rows > (size_t)(title_rows + 1) ? term_rows - (size_t)(title_rows + 1) : 0;
                size_t approx_img_rows = render_h > 0 ? (size_t)((render_h + 15) / 16) : 0;
                size_t top_pad = 0;
                if (free_lines > approx_img_rows) {
                    top_pad = (free_lines - approx_img_rows) / 2;
                }
                if (top_pad > 0) {
                    printf("\x1b[%zuB", top_pad + 5);
                }
                printf("\x1b[%zuG", term_cols / 3 > 1 ? term_cols / 3 : 1);
            }

            if (sixel_draw_image_bytes(data, data_size, render_w, render_h) != 0) {
                printf("[Image render failed]\n");
            }

            printf("\nPress space for alt text, q/Enter to close.\n");
        }

        {
            int ch = cli_wait_for_image_view_input();
            if (ch == EOF || ch == 'q' || ch == 'Q' || ch == '\n' || ch == '\r') {
                closed = 1;
            } else if (ch == ' ') {
                show_alt_only = show_alt_only ? 0 : 1;
            }
        }
    }

    epub_free_bytes(data);
    if (cli_stdout_supports_ansi()) {
        printf("\x1b[0m\x1b[?25h\n");
    }
    printf("\x1b[2J\x1b[H");
    return 0;
#endif
}

static const char *display_image_label(const EpubImage *img,
                                       char *buf,
                                       size_t buf_size) {
    const char *label;

    if (img == NULL || buf == NULL || buf_size == 0) {
        return "";
    }

    label = img->label[0] != '\0' ? img->label : img->path;
    if (label == NULL || label[0] == '\0') {
        label = img->path;
    }
    if ((label == NULL || label[0] == '\0') && img->alt[0] != '\0') {
        label = img->alt;
    }

    copy_safe(buf, buf_size, label != NULL ? label : "");
    trim_right(buf);
    {
        char *trimmed = trim_left(buf);
        if (trimmed != buf) {
            memmove(buf, trimmed, strlen(trimmed) + 1);
        }
    }

    if (img->alt[0] != '\0') {
        size_t current_len;
        if (buf[0] == '\0') {
            copy_safe(buf, buf_size, img->alt);
        } else if (strstr(buf, img->alt) == NULL) {
            current_len = strlen(buf);
            if (current_len + 3 < buf_size) {
                snprintf(buf + current_len, buf_size - current_len, " | %s", img->alt);
            }
        }
    }

    return buf;
}

static int find_image_marker_on_current_page(const ReaderRuntime *runtime,
                                             size_t max_lines,
                                             size_t max_cols,
                                             size_t *marker_indices,
                                             size_t marker_cap,
                                             size_t *marker_count_out) {
    char *text = NULL;
    size_t text_len = 0;
    size_t start;
    PageLayout layout;
    size_t i;

    if (runtime == NULL || marker_indices == NULL || marker_count_out == NULL || marker_cap == 0) {
        return -1;
    }

    *marker_count_out = 0;

    if (reader_runtime_load_current_text(runtime, &text, &text_len, NULL, READER_PAGE_CHARS) != 0) {
        return -1;
    }

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &start) != 0) {
        epub_free_text(text);
        return -1;
    }

    if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
        epub_free_text(text);
        return -1;
    }

    for (i = 0; i < layout.line_count && *marker_count_out < marker_cap; ++i) {
        const char *line_text = layout.lines[i];
        const char *marker_start;
        const char *marker_end;
        size_t image_index;

        if (line_text == NULL) {
            continue;
        }

        if (find_image_marker_in_line(line_text, &marker_start, &marker_end, &image_index) == 0) {
            marker_indices[*marker_count_out] = image_index;
            (*marker_count_out)++;
        }
    }

    pagination_free(&layout);
    epub_free_text(text);
    return 0;
}

static int cli_render_inline_images(const ReaderRuntime *runtime,
                                    const char *marker,
                                    const CliImageCache *cache,
                                    size_t term_rows,
                                    size_t term_cols,
                                    int *rows_used_out,
                                    size_t *image_index_out) {
#if !defined(BYTEWHEEL_ENABLE_SIXEL)
    (void)runtime;
    (void)marker;
    (void)cache;
    (void)term_rows;
    (void)term_cols;
    if (rows_used_out != NULL) {
        *rows_used_out = 1;
    }
    if (image_index_out != NULL) {
        *image_index_out = (size_t)-1;
    }
    return 0;
#else
    const char *p = marker;
    char tail_buf[EPUB_IMAGE_LABEL_MAX + 16];

    if (rows_used_out != NULL) {
        *rows_used_out = 1;
    }
    if (image_index_out != NULL) {
        *image_index_out = (size_t)-1;
    }

    if (runtime == NULL || marker == NULL || cache == NULL || cache->count == 0) {
        return 0;
    }

    if (strncmp(p, "[IMG:", 5) == 0) {
        const char *marker_end = strchr(p, ']');
        unsigned long n = 0;
        if (marker_end == NULL) {
            return 0;
        }

        n = strtoul(p + 5, NULL, 10);
        if (n >= 1 && n <= cache->count) {
            const EpubImage *img = &cache->entries[n - 1];
            unsigned char *data = NULL;
            size_t data_size = 0;
            const char *tail = marker_end + 1;
            int render_w;
            int render_h;
            int rows_used = 1;
            int printed_tail = 0;

            if (image_index_out != NULL) {
                *image_index_out = (size_t)(n - 1);
            }

            if (reader_runtime_read_image_bytes(runtime, img->path, &data, &data_size) == 0 &&
                data != NULL &&
                data_size > 0) {
                while (*tail != '\0' && isspace((unsigned char)*tail)) {
                    tail++;
                }

                if (*tail != '\0') {
                    copy_safe(tail_buf, sizeof(tail_buf), tail);
                    trim_right(tail_buf);
                    if (tail_buf[0] != '\0') {
                        printf("%s\n", tail_buf);
                        printed_tail = 1;
                    }
                }

                {
                    char context_line[PATH_MAX_LEN * 2];

                    render_w = (int)((term_cols > 12 ? term_cols - 1 : term_cols) * 8);
                    render_h = (int)((term_rows > 8 ? term_rows - 4 : term_rows) * 16);

                    context_line[0] = '\0';
                    if (tail != NULL && *tail != '\0') {
                        snprintf(context_line, sizeof(context_line), "[IMG:%lu] %s", n, tail);
                    } else {
                        snprintf(context_line, sizeof(context_line), "[IMG:%lu]", n);
                    }

                    (void)estimate_cli_image_layout(data,
                                                    data_size,
                                                    term_rows,
                                                    term_cols,
                                                    context_line,
                                                    img,
                                                    &render_w,
                                                    &render_h);

                    if (render_h > 0) {
                        rows_used = (render_h + 15) / 16;
                        if (rows_used < 1) {
                            rows_used = 1;
                        }
                    }
                    if (printed_tail) {
                        rows_used += 1;
                    }
                    if (rows_used_out != NULL) {
                        *rows_used_out = rows_used;
                    }

                    if (sixel_draw_image_bytes(data, data_size, render_w, render_h) != 0) {
                    printf("[Sixel render failed]\n");
                    }
                }
            }

            epub_free_bytes(data);
        }
    }

    return 0;
#endif
}

static int find_image_marker_in_line(const char *line,
                                     const char **marker_start_out,
                                     const char **marker_end_out,
                                     size_t *index_out) {
    const char *m;
    const char *p;
    char *endp = NULL;
    unsigned long n;

    if (line == NULL || marker_start_out == NULL || marker_end_out == NULL || index_out == NULL) {
        return -1;
    }

    m = strstr(line, "[IMG:");
    if (m == NULL) {
        return -1;
    }

    p = strchr(m, ']');
    if (p == NULL || p <= m + 5) {
        return -1;
    }

    n = strtoul(m + 5, &endp, 10);
    if (endp != p || n == 0) {
        return -1;
    }

    *marker_start_out = m;
    *marker_end_out = p;
    *index_out = (size_t)(n - 1);
    return 0;
}

static void copy_range_trim(char *dst,
                            size_t dst_size,
                            const char *start,
                            const char *end) {
    size_t n;

    if (dst == NULL || dst_size == 0) {
        return;
    }

    dst[0] = '\0';
    if (start == NULL || end == NULL || end <= start) {
        return;
    }

    while (start < end && isspace((unsigned char)*start)) {
        start++;
    }
    while (end > start && isspace((unsigned char)*(end - 1))) {
        end--;
    }
    if (end <= start) {
        return;
    }

    n = (size_t)(end - start);
    if (n >= dst_size) {
        n = dst_size - 1;
    }
    memcpy(dst, start, n);
    dst[n] = '\0';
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

static void print_reader_visual_line(const char *line_text) {
    const char *text = line_text;
    int heading_level;

    if (line_text == NULL) {
        if (cli_stdout_supports_ansi()) {
            printf("\x1b[0m\n");
        } else {
            printf("\n");
        }
        return;
    }

    if (is_horizontal_rule_line(line_text)) {
        if (cli_stdout_supports_ansi()) {
            printf("\x1b[0m----------------------------------------\n");
        } else {
            printf("----------------------------------------\n");
        }
        return;
    }

    heading_level = heading_level_from_line(line_text);
    if (heading_level > 0) {
        text = line_text + heading_level;
        while (*text == ' ') {
            text++;
        }
        if (cli_stdout_supports_ansi()) {
            printf("%s\x1b[0m\n", text);
        } else {
            printf("%s\n", text);
        }
        if (heading_level <= 2) {
            printf("\n");
        }
        return;
    }

    if (starts_with_literal(line_text, "> ")) {
        if (cli_stdout_supports_ansi()) {
            printf("  %s\x1b[0m\n", line_text + 2);
        } else {
            printf("  %s\n", line_text + 2);
        }
        return;
    }

    if (starts_with_literal(line_text, "* ")) {
        if (cli_stdout_supports_ansi()) {
            printf("  %s\x1b[0m\n", line_text + 2);
        } else {
            printf("  %s\n", line_text + 2);
        }
        return;
    }

    if (cli_stdout_supports_ansi()) {
        printf("%s\x1b[0m\n", line_text);
    } else {
        printf("%s\n", line_text);
    }
}

static int reader_visual_rows_for_line(const char *line_text) {
    int heading_level;

    if (line_text == NULL) {
        return 1;
    }

    heading_level = heading_level_from_line(line_text);
    if (heading_level > 0 && heading_level <= 2) {
        return 2;
    }

    return 1;
}

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} CliScrollback;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} CliHistory;

typedef int (*CliCompletionFn)(const char *line,
                               size_t cursor,
                               char *out,
                               size_t out_size,
                               void *userdata);

static void cli_history_init(CliHistory *h) {
    if (h == NULL) {
        return;
    }

    h->items = NULL;
    h->count = 0;
    h->cap = 0;
}

static void cli_history_clear(CliHistory *h) {
    size_t i;

    if (h == NULL) {
        return;
    }

    if (h->items != NULL) {
        for (i = 0; i < h->count; ++i) {
            free(h->items[i]);
        }
    }
    free(h->items);
    h->items = NULL;
    h->count = 0;
    h->cap = 0;
}

static int cli_history_push(CliHistory *h, const char *line) {
    char **new_items;
    char *copy;

    if (h == NULL || line == NULL || line[0] == '\0') {
        return -1;
    }

    if (h->count > 0 && strcmp(h->items[h->count - 1], line) == 0) {
        return 0;
    }

    if (h->count == h->cap) {
        size_t new_cap = h->cap == 0 ? 32 : h->cap * 2;
        new_items = (char **)realloc(h->items, sizeof(char *) * new_cap);
        if (new_items == NULL) {
            return -1;
        }
        h->items = new_items;
        h->cap = new_cap;
    }

    copy = (char *)malloc(strlen(line) + 1);
    if (copy == NULL) {
        return -1;
    }
    memcpy(copy, line, strlen(line) + 1);

    h->items[h->count++] = copy;
    return 0;
}

static void cli_prompt_redraw(const char *prompt, const char *line) {
    printf("\r\x1b[2K%s%s", prompt != NULL ? prompt : "", line != NULL ? line : "");
    fflush(stdout);
}

static int starts_with_prefix_ci(const char *text, const char *prefix) {
    size_t i;

    if (text == NULL || prefix == NULL) {
        return 0;
    }

    for (i = 0; prefix[i] != '\0'; ++i) {
        if (text[i] == '\0') {
            return 0;
        }
        if (tolower((unsigned char)text[i]) != tolower((unsigned char)prefix[i])) {
            return 0;
        }
    }

    return 1;
}

static int complete_from_words(const char *prefix,
                               const char *const *words,
                               size_t word_count,
                               char *out,
                               size_t out_size) {
    char lcp[INPUT_MAX];
    size_t matches = 0;
    size_t i;

    if (prefix == NULL || words == NULL || out == NULL || out_size == 0) {
        return 0;
    }

    lcp[0] = '\0';
    for (i = 0; i < word_count; ++i) {
        if (starts_with_prefix_ci(words[i], prefix)) {
            if (matches == 0) {
                copy_safe(lcp, sizeof(lcp), words[i]);
            } else {
                size_t j = 0;
                while (lcp[j] != '\0' && words[i][j] != '\0' &&
                       tolower((unsigned char)lcp[j]) == tolower((unsigned char)words[i][j])) {
                    j++;
                }
                lcp[j] = '\0';
            }
            matches++;
        }
    }

    if (matches == 0 || lcp[0] == '\0') {
        return 0;
    }

    copy_safe(out, out_size, lcp);
    return 1;
}

static int complete_path_token(const char *token, char *out, size_t out_size) {
#if defined(_WIN32)
    (void)token;
    (void)out;
    (void)out_size;
    return 0;
#else
    char dirbuf[PATH_MAX_LEN];
    char prefix[PATH_MAX_LEN];
    const char *last_slash;
    DIR *dp;
    struct dirent *de;
    char first_match[PATH_MAX_LEN];
    char lcp[PATH_MAX_LEN];
    size_t match_count = 0;

    if (token == NULL || out == NULL || out_size == 0) {
        return 0;
    }

    out[0] = '\0';
    last_slash = strrchr(token, '/');
    if (last_slash != NULL) {
        size_t dir_len = (size_t)(last_slash - token) + 1;
        if (dir_len >= sizeof(dirbuf)) {
            return 0;
        }
        memcpy(dirbuf, token, dir_len);
        dirbuf[dir_len] = '\0';
        copy_safe(prefix, sizeof(prefix), last_slash + 1);
    } else {
        copy_safe(dirbuf, sizeof(dirbuf), "./");
        copy_safe(prefix, sizeof(prefix), token);
    }

    dp = opendir(dirbuf);
    if (dp == NULL) {
        return 0;
    }

    first_match[0] = '\0';
    lcp[0] = '\0';
    while ((de = readdir(dp)) != NULL) {
        char full_path[PATH_MAX_LEN];
        struct stat st;
        char candidate[PATH_MAX_LEN];

        if (de->d_name[0] == '.' && prefix[0] != '.') {
            continue;
        }
        if (!starts_with_literal(de->d_name, prefix)) {
            continue;
        }

        if (snprintf(full_path, sizeof(full_path), "%s%s", dirbuf, de->d_name) < 0) {
            continue;
        }
        if (stat(full_path, &st) != 0) {
            continue;
        }

        copy_safe(candidate, sizeof(candidate), de->d_name);
        if (S_ISDIR(st.st_mode) && strlen(candidate) + 1 < sizeof(candidate)) {
            strcat(candidate, "/");
        }

        if (match_count == 0) {
            copy_safe(first_match, sizeof(first_match), candidate);
            copy_safe(lcp, sizeof(lcp), candidate);
        } else {
            size_t j = 0;
            while (lcp[j] != '\0' && candidate[j] != '\0' && lcp[j] == candidate[j]) {
                j++;
            }
            lcp[j] = '\0';
        }
        match_count++;
    }

    closedir(dp);
    if (match_count == 0) {
        return 0;
    }

    if (last_slash != NULL) {
        if (match_count == 1) {
            snprintf(out, out_size, "%s%s", dirbuf, first_match);
        } else {
            snprintf(out, out_size, "%s%s", dirbuf, lcp);
        }
    } else {
        if (match_count == 1) {
            copy_safe(out, out_size, first_match);
        } else {
            copy_safe(out, out_size, lcp);
        }
    }

    return out[0] != '\0';
#endif
}

static int cli_complete_library_input(const char *line,
                                      size_t cursor,
                                      char *out,
                                      size_t out_size,
                                      void *userdata) {
    Library *lib = (Library *)userdata;
    char local[INPUT_MAX];
    char expanded_arg[PATH_MAX_LEN];
    char *trimmed;
    char *space;
    (void)cursor;

    if (line == NULL || out == NULL || out_size == 0) {
        return 0;
    }

    copy_safe(local, sizeof(local), line);
    trimmed = trim_left(local);
    if (trimmed[0] == '\0') {
        return 0;
    }

    space = trimmed;
    while (*space != '\0' && !isspace((unsigned char)*space)) {
        space++;
    }

    if (*space == '\0') {
        char completed[INPUT_MAX];
        if (complete_from_words(trimmed,
                                BW_LIBRARY_COMMAND_WORDS,
                                BW_LIBRARY_COMMAND_WORD_COUNT,
                                completed,
                                sizeof(completed))) {
            copy_safe(out, out_size, completed);
            return strcmp(out, line) != 0;
        }
        return 0;
    }

    *space = '\0';
    space++;
    space = trim_left(space);
    if (library_expand_user_path(space, expanded_arg, sizeof(expanded_arg)) == 0) {
        space = expanded_arg;
    }
    if ((strcmp(trimmed, "add") == 0 || strcmp(trimmed, "a") == 0 ||
         strcmp(trimmed, "open") == 0 || strcmp(trimmed, "o") == 0) &&
        space[0] != '\0') {
        char completed_path[PATH_MAX_LEN];
        if (complete_path_token(space, completed_path, sizeof(completed_path))) {
            snprintf(out, out_size, "%s %s", trimmed, completed_path);
            return strcmp(out, line) != 0;
        }
    }

    if ((strcmp(trimmed, "remove") == 0 || strcmp(trimmed, "rm") == 0 || strcmp(trimmed, "del") == 0 ||
         strcmp(trimmed, "marks") == 0 || strcmp(trimmed, "m") == 0 ||
         strcmp(trimmed, "open") == 0 || strcmp(trimmed, "o") == 0) &&
        space[0] != '\0' && lib != NULL) {
        size_t i;
        size_t max_match = 0;
        char match[41];

        match[0] = '\0';
        for (i = 0; i < lib->count; ++i) {
            const char *id = lib->books[i].id;
            size_t n = strlen(space);
            if (strncmp(id, space, n) == 0 && strlen(id) > max_match) {
                max_match = strlen(id);
                copy_safe(match, sizeof(match), id);
            }
        }
        if (match[0] != '\0') {
            snprintf(out, out_size, "%s %s", trimmed, match);
            return strcmp(out, line) != 0;
        }
    }

    return 0;
}

static int library_selector_to_full_id(const Library *lib,
                                       const char *selector,
                                       char *out,
                                       size_t out_size) {
    size_t i;
    size_t n;

    if (lib == NULL || selector == NULL || out == NULL || out_size == 0) {
        return 0;
    }

    if (selector[0] == '\0') {
        return 0;
    }

    if (is_integer_string(selector)) {
        return 0;
    }

    n = strlen(selector);
    for (i = 0; i < lib->count; ++i) {
        if (strncmp(lib->books[i].id, selector, n) == 0) {
            copy_safe(out, out_size, lib->books[i].id);
            return 1;
        }
    }

    return 0;
}

static int library_is_mode_token(const char *text) {
    return text != NULL && (strcmp(text, "epub2pdf") == 0 || strcmp(text, "pdf2epub") == 0);
}

static int cli_complete_reader_input(const char *line,
                                     size_t cursor,
                                     char *out,
                                     size_t out_size,
                                     void *userdata) {
    char local[INPUT_MAX];
    char *trimmed;
    char *space;
    (void)cursor;
    (void)userdata;

    if (line == NULL || out == NULL || out_size == 0) {
        return 0;
    }

    copy_safe(local, sizeof(local), line);
    trimmed = trim_left(local);
    if (trimmed[0] == '\0') {
        return 0;
    }

    space = trimmed;
    while (*space != '\0' && !isspace((unsigned char)*space)) {
        space++;
    }
    if (*space != '\0') {
        return 0;
    }

    if (complete_from_words(trimmed,
                            BW_READER_COMMAND_WORDS,
                            BW_READER_COMMAND_WORD_COUNT,
                            out,
                            out_size)) {
        return strcmp(out, line) != 0;
    }

    if (complete_from_words(trimmed,
                            BW_GUI_COMMAND_WORDS,
                            BW_GUI_COMMAND_WORD_COUNT,
                            out,
                            out_size)) {
        return strcmp(out, line) != 0;
    }
    return 0;
}

static int cli_readline_with_history(const char *prompt,
                                     char *out,
                                     size_t out_size,
                                     CliHistory *history,
                                     CliCompletionFn completion,
                                     void *completion_userdata) {
    size_t len = 0;
    size_t cursor = 0;
    size_t hist_pos = 0;
    int browsing_history = 0;
    char scratch[INPUT_MAX];

    if (out == NULL || out_size == 0) {
        return -1;
    }

    out[0] = '\0';
    if (prompt == NULL) {
        prompt = "";
    }

#if defined(_WIN32)
    printf("%s", prompt);
    if (fgets(out, (int)out_size, stdin) == NULL) {
        printf("\n");
        return -1;
    }
    trim_right(out);
    return 0;
#else
    if (!isatty(STDIN_FILENO)) {
        printf("%s", prompt);
        if (fgets(out, (int)out_size, stdin) == NULL) {
            printf("\n");
            return -1;
        }
        trim_right(out);
        return 0;
    }

    {
        struct termios oldt;
        struct termios newt;

        if (tcgetattr(STDIN_FILENO, &oldt) != 0) {
            printf("%s", prompt);
            if (fgets(out, (int)out_size, stdin) == NULL) {
                printf("\n");
                return -1;
            }
            trim_right(out);
            return 0;
        }

        newt = oldt;
        newt.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        newt.c_cc[VMIN] = 1;
        newt.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &newt) != 0) {
            printf("%s", prompt);
            if (fgets(out, (int)out_size, stdin) == NULL) {
                printf("\n");
                return -1;
            }
            trim_right(out);
            return 0;
        }

        scratch[0] = '\0';
        hist_pos = history != NULL ? history->count : 0;
        cli_prompt_redraw(prompt, out);

        while (1) {
            int ch = getchar();

            if (ch == EOF) {
                (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
                printf("\n");
                return -1;
            }

            if (ch == '\r' || ch == '\n') {
                (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
                printf("\n");
                return 0;
            }

            if (ch == 127 || ch == 8) {
                if (cursor > 0 && len > 0) {
                    if (cursor == len) {
                        cursor--;
                        len--;
                        out[len] = '\0';
                        printf("\b \b");
                        fflush(stdout);
                    } else {
                        memmove(out + cursor - 1,
                                out + cursor,
                                len - cursor + 1);
                        cursor--;
                        len--;
                        cli_prompt_redraw(prompt, out);
                        if (cursor < len) {
                            printf("\r%s%s", prompt, out);
                            if (len - cursor > 0) {
                                printf("\x1b[%zuD", len - cursor);
                            }
                            fflush(stdout);
                        }
                    }
                }
                browsing_history = 0;
                hist_pos = history != NULL ? history->count : 0;
                continue;
            }

            if (ch == '\t') {
                if (completion != NULL) {
                    char completed[INPUT_MAX];
                    if (completion(out,
                                   cursor,
                                   completed,
                                   sizeof(completed),
                                   completion_userdata)) {
                        copy_safe(out, out_size, completed);
                        len = strlen(out);
                        cursor = len;
                        browsing_history = 0;
                        hist_pos = history != NULL ? history->count : 0;
                        cli_prompt_redraw(prompt, out);
                    }
                }
                continue;
            }

            if (ch == 0x1b) {
                int c2 = getchar();
                if (c2 == '[') {
                    int c3 = getchar();

                    if (c3 == 'A' || c3 == 'B') {
                        if (history != NULL && history->count > 0) {
                            if (!browsing_history) {
                                copy_safe(scratch, sizeof(scratch), out);
                                browsing_history = 1;
                                hist_pos = history->count;
                            }

                            if (c3 == 'A') {
                                if (hist_pos > 0) {
                                    hist_pos--;
                                    copy_safe(out, out_size, history->items[hist_pos]);
                                }
                            } else {
                                if (hist_pos < history->count) {
                                    hist_pos++;
                                }
                                if (hist_pos == history->count) {
                                    copy_safe(out, out_size, scratch);
                                    browsing_history = 0;
                                } else {
                                    copy_safe(out, out_size, history->items[hist_pos]);
                                }
                            }

                            len = strlen(out);
                            cursor = len;
                            cli_prompt_redraw(prompt, out);
                        }
                        continue;
                    }

                    if (c3 == 'C') {
                        if (cursor < len) {
                            cursor++;
                            printf("\x1b[C");
                            fflush(stdout);
                        }
                        continue;
                    }

                    if (c3 == 'D') {
                        if (cursor > 0) {
                            cursor--;
                            printf("\x1b[D");
                            fflush(stdout);
                        }
                        continue;
                    }

                    if (c3 == 'M') {
                        (void)getchar();
                        (void)getchar();
                        (void)getchar();
                        copy_safe(out, out_size, "z");
                        (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
                        return 0;
                    }

                    if (c3 == '<') {
                        char mouse_seq[96];
                        size_t pos = 0;
                        int c4;

                        if (sizeof(mouse_seq) < 4) {
                            continue;
                        }

                        mouse_seq[pos++] = '\x1b';
                        mouse_seq[pos++] = '[';
                        mouse_seq[pos++] = '<';

                        while (1) {
                            c4 = getchar();
                            if (c4 == EOF) {
                                break;
                            }
                            if (pos + 2 >= sizeof(mouse_seq)) {
                                break;
                            }
                            mouse_seq[pos++] = (char)c4;
                            if (c4 == 'M' || c4 == 'm') {
                                break;
                            }
                        }

                        mouse_seq[pos] = '\0';
                        copy_safe(out, out_size, mouse_seq);
                        (void)tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
                        return 0;
                    }
                }
                continue;
            }

            if (isprint((unsigned char)ch)) {
                if (len + 1 < out_size) {
                    if (cursor < len) {
                        memmove(out + cursor + 1,
                                out + cursor,
                                len - cursor + 1);
                        out[cursor] = (char)ch;
                        len++;
                        cursor++;
                        cli_prompt_redraw(prompt, out);
                        if (cursor < len) {
                            printf("\r%s%s", prompt, out);
                            if (len - cursor > 0) {
                                printf("\x1b[%zuD", len - cursor);
                            }
                            fflush(stdout);
                        }
                    } else {
                        out[len++] = (char)ch;
                        out[len] = '\0';
                        cursor = len;
                        putchar(ch);
                        fflush(stdout);
                    }
                }
                browsing_history = 0;
                hist_pos = history != NULL ? history->count : 0;
            }
        }
    }
#endif
}

static void cli_scrollback_init(CliScrollback *sb) {
    if (sb == NULL) {
        return;
    }

    sb->lines = NULL;
    sb->count = 0;
    sb->cap = 0;
}

static void cli_scrollback_clear(CliScrollback *sb) {
    size_t i;

    if (sb == NULL) {
        return;
    }

    if (sb->lines != NULL) {
        for (i = 0; i < sb->count; ++i) {
            free(sb->lines[i]);
        }
    }
    free(sb->lines);
    sb->lines = NULL;
    sb->count = 0;
    sb->cap = 0;
}

static int cli_scrollback_push_line(CliScrollback *sb, const char *line) {
    char **new_lines;
    char *copy;

    if (sb == NULL || line == NULL) {
        return -1;
    }

    if (sb->count == sb->cap) {
        size_t new_cap = sb->cap == 0 ? 32 : sb->cap * 2;
        new_lines = (char **)realloc(sb->lines, sizeof(char *) * new_cap);
        if (new_lines == NULL) {
            return -1;
        }
        sb->lines = new_lines;
        sb->cap = new_cap;
    }

    copy = (char *)malloc(strlen(line) + 1);
    if (copy == NULL) {
        return -1;
    }
    memcpy(copy, line, strlen(line) + 1);

    sb->lines[sb->count++] = copy;
    return 0;
}

static int cli_scrollback_set_header(CliScrollback *sb,
                                     const ReaderRuntime *runtime,
                                     size_t page_idx,
                                     size_t page_count) {
    char buf[256];

    if (sb == NULL || runtime == NULL || runtime->book == NULL) {
        return -1;
    }

    cli_scrollback_clear(sb);

    if (cli_scrollback_push_line(sb, "") != 0) {
        return -1;
    }

    snprintf(buf, sizeof(buf), "=== %s ===", runtime->book->title);
    if (cli_scrollback_push_line(sb, buf) != 0) {
        return -1;
    }

    snprintf(buf,
             sizeof(buf),
             "%s %zu/%zu | Page %zu/%zu",
             runtime->doc_type == READER_DOC_PDF ? "Page" : "Chapter",
             runtime->pos.chapter + 1,
             runtime_total_units(runtime),
             page_idx + 1,
             page_count);
    if (cli_scrollback_push_line(sb, buf) != 0) {
        return -1;
    }

    if (cli_scrollback_push_line(sb, "----------------------------------------") != 0) {
        return -1;
    }

    return 0;
}

static int cli_scrollback_set_footer(CliScrollback *sb) {
    if (sb == NULL) {
        return -1;
    }

    if (cli_scrollback_push_line(sb, "----------------------------------------") != 0) {
        return -1;
    }

    return 0;
}

static void cli_show_scrollback_window(const CliScrollback *sb, size_t start, size_t page_lines) {
    size_t i;

    if (sb == NULL || sb->lines == NULL) {
        return;
    }

    if (start >= sb->count) {
        start = sb->count > 0 ? sb->count - 1 : 0;
    }

    for (i = 0; i < page_lines && start + i < sb->count; ++i) {
        const char *line = sb->lines[start + i];
        printf("%s\n", line != NULL ? line : "");
    }
}

static int cli_scrollback_mode(const CliScrollback *sb, size_t visible_lines) {
    char input[64];
    size_t start = 0;
    size_t page_lines;

    if (sb == NULL || sb->count == 0) {
        printf("No scrollback captured yet. Use show first.\n");
        return 0;
    }

    page_lines = visible_lines > 2 ? visible_lines - 2 : 10;
    if (page_lines < 1) {
        page_lines = 1;
    }

    while (1) {
        size_t end = start + page_lines;
        if (end > sb->count) {
            end = sb->count;
        }

        printf("\n-- Scrollback %zu-%zu of %zu --\n", start + 1, end, sb->count);
        cli_show_scrollback_window(sb, start, page_lines);
        printf("scrollback> (n next, p prev, t top, b bottom, q quit) ");

        if (fgets(input, sizeof(input), stdin) == NULL) {
            printf("\n");
            break;
        }

        trim_right(input);
        if (input[0] == '\0' || strcmp(input, "q") == 0 || strcmp(input, "quit") == 0) {
            break;
        }
        if (strcmp(input, "n") == 0 || strcmp(input, "next") == 0) {
            if (start + page_lines < sb->count) {
                start += page_lines;
            }
            continue;
        }
        if (strcmp(input, "p") == 0 || strcmp(input, "prev") == 0) {
            if (start >= page_lines) {
                start -= page_lines;
            } else {
                start = 0;
            }
            continue;
        }
        if (strcmp(input, "t") == 0 || strcmp(input, "top") == 0) {
            start = 0;
            continue;
        }
        if (strcmp(input, "b") == 0 || strcmp(input, "bottom") == 0) {
            if (sb->count > page_lines) {
                start = sb->count - page_lines;
            } else {
                start = 0;
            }
            continue;
        }

        printf("Unknown scrollback command: %s\n", input);
    }

    return 0;
}

static int cli_image_picker_and_view(const ReaderRuntime *runtime,
                                     const CliImageCache *cache,
                                     size_t term_rows,
                                     size_t term_cols,
                                     size_t max_lines,
                                     size_t max_cols) {
    char input[64];
    size_t page_markers[EPUB_MAX_IMAGES];
    size_t marker_count = 0;
    size_t i;
    const EpubImage *page_images[EPUB_MAX_IMAGES];
    size_t page_image_count = 0;

    if (runtime == NULL || cache == NULL) {
        return -1;
    }

    if (cache->count == 0) {
        printf("No images in this %s.\n",
               runtime->doc_type == READER_DOC_PDF ? "PDF page" : "chapter/page");
        return 0;
    }

    if (find_image_marker_on_current_page(runtime,
                                          max_lines,
                                          max_cols,
                                          page_markers,
                                          sizeof(page_markers) / sizeof(page_markers[0]),
                                          &marker_count) != 0) {
        printf("Failed to detect images on current page.\n");
        return 0;
    }

    for (i = 0; i < marker_count && page_image_count < cache->count; ++i) {
        size_t idx = page_markers[i];
        size_t j;
        int duplicate = 0;

        if (idx >= cache->count) {
            continue;
        }

        for (j = 0; j < page_image_count; ++j) {
            if (page_images[j] == &cache->entries[idx]) {
                duplicate = 1;
                break;
            }
        }

        if (!duplicate) {
            page_images[page_image_count++] = &cache->entries[idx];
        }
    }

    if (page_image_count == 0) {
        printf("No images on current page.\n");
        return 0;
    }

    printf("\nImages on current page (%zu):\n", page_image_count);
    for (i = 0; i < page_image_count; ++i) {
        const EpubImage *img = page_images[i];
        char label_buf[EPUB_IMAGE_LABEL_MAX * 2 + 8];
        const char *label = display_image_label(img, label_buf, sizeof(label_buf));
        printf("  %3zu) %s\n", i + 1, label);
    }

    while (1) {
        printf("Enter image number to view fullscreen (Enter/q to return): ");
        if (fgets(input, sizeof(input), stdin) == NULL) {
            printf("\n");
            return 0;
        }

        trim_right(input);
        if (input[0] == '\0' || strcmp(input, "q") == 0 || strcmp(input, "Q") == 0) {
            return 0;
        }

        if (!is_integer_string(input)) {
            printf("Invalid image number.\n");
            continue;
        }

        {
            unsigned long n = strtoul(input, NULL, 10);
            if (n < 1 || n > page_image_count) {
                printf("Image number out of range (1-%zu).\n", page_image_count);
                continue;
            }

            (void)cli_show_image_fullscreen(runtime, page_images[n - 1], term_rows, term_cols);
            printf("Returned to current page.\n");
            return 0;
        }
    }
}

static int detect_image_kind_from_label(const EpubImage *img) {
    const char *label;
    if (img == NULL) {
        return 0;
    }

    label = img->label[0] != '\0' ? img->label : img->path;
    if (label == NULL) {
        return 0;
    }

    if (strstr(label, "figure") != NULL || strstr(label, "Figure") != NULL) {
        return 2;
    }
    if (strstr(label, "tip") != NULL || strstr(label, "Tip") != NULL || strstr(label, "note") != NULL ||
        strstr(label, "Note") != NULL) {
        return 1;
    }

    return 0;
}

static int cmd_is(const char *cmd,
                  const char *a,
                  const char *b,
                  const char *c,
                  const char *d) {
    if (cmd == NULL || a == NULL) {
        return 0;
    }

    if (strcmp(cmd, a) == 0) {
        return 1;
    }
    if (b != NULL && strcmp(cmd, b) == 0) {
        return 1;
    }
    if (c != NULL && strcmp(cmd, c) == 0) {
        return 1;
    }
    if (d != NULL && strcmp(cmd, d) == 0) {
        return 1;
    }

    return 0;
}

static size_t parse_env_size(const char *name,
                             size_t fallback,
                             size_t min_value,
                             size_t max_value) {
    const char *v;
    char *end = NULL;
    unsigned long n;

    v = getenv(name);
    if (v == NULL || v[0] == '\0') {
        return fallback;
    }

    n = strtoul(v, &end, 10);
    if (end == v || *end != '\0') {
        return fallback;
    }

    if (n < min_value) {
        return min_value;
    }
    if (n > max_value) {
        return max_value;
    }

    return (size_t)n;
}

static int query_terminal_size(size_t *rows_out, size_t *cols_out) {
    if (rows_out == NULL || cols_out == NULL) {
        return -1;
    }

#if defined(_WIN32)
    {
        HANDLE h;
        CONSOLE_SCREEN_BUFFER_INFO info;
        int width;
        int height;

        h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == INVALID_HANDLE_VALUE) {
            return -1;
        }

        if (!GetConsoleScreenBufferInfo(h, &info)) {
            return -1;
        }

        width = (int)info.srWindow.Right - (int)info.srWindow.Left + 1;
        height = (int)info.srWindow.Bottom - (int)info.srWindow.Top + 1;
        if (width <= 0 || height <= 0) {
            return -1;
        }

        *cols_out = (size_t)width;
        *rows_out = (size_t)height;
        return 0;
    }
#else
    {
        struct winsize ws;

        if (isatty(STDOUT_FILENO) &&
            ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
            ws.ws_row > 0 &&
            ws.ws_col > 0) {
            *rows_out = (size_t)ws.ws_row;
            *cols_out = (size_t)ws.ws_col;
            return 0;
        }

        if (isatty(STDIN_FILENO) &&
            ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 &&
            ws.ws_row > 0 &&
            ws.ws_col > 0) {
            *rows_out = (size_t)ws.ws_row;
            *cols_out = (size_t)ws.ws_col;
            return 0;
        }
    }
#endif

    return -1;
}

static void cli_page_dims(size_t *lines_out, size_t *cols_out) {
    size_t term_lines;
    size_t term_cols;
    size_t lines;
    size_t cols;

    term_lines = parse_env_size("LINES", 30, 10, 300);
    term_cols = parse_env_size("COLUMNS", 100, 30, 400);

    (void)query_terminal_size(&term_lines, &term_cols);

    lines = term_lines > 8 ? term_lines - 8 : CLI_DEFAULT_PAGE_LINES;
    cols = term_cols > 4 ? term_cols - 2 : CLI_DEFAULT_PAGE_COLS;

    if (lines < 8) {
        lines = 8;
    }
    if (cols < 20) {
        cols = 20;
    }

    *lines_out = lines;
    *cols_out = cols;
}

static int print_page(Library *lib, ReaderRuntime *runtime, const char *text, size_t text_len) {
    size_t max_lines;
    size_t max_cols;
    size_t start;
    size_t page_idx;
    size_t page_count;
    PageLayout layout;
    size_t i;
    size_t matched_link_idx = 0;
    int printed_row = 4;
    CliImageCache image_cache;
    EpubLink links[CLI_LINK_PICKER_LIMIT];
    size_t link_count = 0;
    int used_links[CLI_LINK_PICKER_LIMIT];

    if (runtime == NULL || text == NULL) {
        return -1;
    }

    image_cache.count = 0;
    (void)cli_refresh_images(runtime, &image_cache);
    reset_cli_page_link_map();
    reset_cli_page_image_map();
    memset(used_links, 0, sizeof(used_links));
    if (reader_runtime_collect_links(lib,
                                     runtime,
                                     links,
                                     sizeof(links) / sizeof(links[0]),
                                     &link_count) == 0) {
        memcpy(g_cli_page_link_map.links, links, sizeof(EpubLink) * link_count);
        g_cli_page_link_map.link_count = link_count;
        copy_safe(g_cli_page_link_map.source_chapter,
                  sizeof(g_cli_page_link_map.source_chapter),
                  runtime_source_chapter(runtime));
    }

    cli_page_dims(&max_lines, &max_cols);

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &start) != 0) {
        return -1;
    }

    if (runtime->pos.char_offset != start) {
        runtime->pos.char_offset = start;
        (void)reader_runtime_save_position(lib, runtime);
    }

    page_count = pagination_page_count(text, text_len, max_lines, max_cols);
    page_idx = pagination_page_index(text, text_len, start, max_lines, max_cols);

    if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
        return -1;
    }

    printf("\n=== %s ===\n", runtime->book->title);
    printf("%s %zu/%zu | Page %zu/%zu\n",
           runtime->doc_type == READER_DOC_PDF ? "Page" : "Chapter",
           runtime->pos.chapter + 1,
           runtime_total_units(runtime),
           page_idx + 1,
           page_count);
    printf("----------------------------------------\n");

    for (i = 0; i < layout.line_count; ++i) {
        const char *line_text = layout.lines[i];
#if defined(BYTEWHEEL_ENABLE_SIXEL)
        if (line_text != NULL && strncmp(line_text, "[IMG:", 5) == 0) {
            int image_rows = 1;
            size_t image_idx = (size_t)-1;
            (void)cli_render_inline_images(runtime,
                                           line_text,
                                           &image_cache,
                                           max_lines + 8,
                                           max_cols + 2,
                                           &image_rows,
                                           &image_idx);
            if (image_idx != (size_t)-1) {
                record_cli_page_image_hit(printed_row,
                                          printed_row + (image_rows > 1 ? image_rows - 1 : 0),
                                          image_idx);
            }
            if (image_rows < 1) {
                image_rows = 1;
            }
            printed_row += image_rows;
            continue;
        }
#endif
        if (line_matches_link(line_text,
                              links,
                              link_count,
                              used_links,
                              &matched_link_idx)) {
            int rows_used = reader_visual_rows_for_line(line_text);
            int col_start = 1;
            int col_end = (int)max_cols;
            if (matched_link_idx < link_count) {
                estimate_link_column_span(line_text,
                                          &links[matched_link_idx],
                                          &col_start,
                                          &col_end);
            }
            print_reader_visual_line_with_link(line_text, 1);
            used_links[matched_link_idx] = 1;
            record_cli_page_link_hit(printed_row,
                                     printed_row + rows_used - 1,
                                     col_start,
                                     col_end,
                                     matched_link_idx);
        } else {
            print_reader_visual_line(line_text);
        }
        printed_row += reader_visual_rows_for_line(line_text);
    }

    printf("----------------------------------------\n");
    pagination_free(&layout);
    return 0;
}

static int show_current_page_with_scrollback(Library *lib,
                                             ReaderRuntime *runtime,
                                             CliScrollback *scrollback,
                                             const CliImageCache *image_cache) {
    char *text = NULL;
    size_t text_len = 0;
    size_t max_lines;
    size_t max_cols;
    size_t start;
    size_t page_idx;
    size_t page_count;
    PageLayout layout;
    size_t i;
    int rc = -1;

    if (runtime == NULL) {
        return -1;
    }

    if (runtime_total_units(runtime) == 0) {
        printf("This book has no readable %ss.\n",
               runtime->doc_type == READER_DOC_PDF ? "page" : "chapter");
        return -1;
    }

    if (reader_runtime_load_current_text(runtime,
                                         &text,
                                         &text_len,
                                         NULL,
                                         READER_PAGE_CHARS) != 0) {
        printf("Failed to read %s %zu.\n",
               runtime->doc_type == READER_DOC_PDF ? "page" : "chapter",
               runtime->pos.chapter + 1);
        return -1;
    }

    if (print_page(lib, runtime, text, text_len) != 0) {
        epub_free_text(text);
        printf("Failed to paginate %s %zu.\n",
               runtime->doc_type == READER_DOC_PDF ? "page" : "chapter",
               runtime->pos.chapter + 1);
        return -1;
    }

    if (scrollback == NULL) {
        epub_free_text(text);
        return 0;
    }

    cli_page_dims(&max_lines, &max_cols);
    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &start) != 0) {
        goto cleanup;
    }

    page_count = pagination_page_count(text, text_len, max_lines, max_cols);
    page_idx = pagination_page_index(text, text_len, start, max_lines, max_cols);

    if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
        goto cleanup;
    }

    if (cli_scrollback_set_header(scrollback, runtime, page_idx, page_count) != 0) {
        pagination_free(&layout);
        goto cleanup;
    }

    for (i = 0; i < layout.line_count; ++i) {
        const char *line_text = layout.lines[i];
        const char *marker_start;
        const char *marker_end;
        size_t image_index = 0;
        char left[PATH_MAX_LEN];
        char right[PATH_MAX_LEN];
        char merged[PATH_MAX_LEN * 2];

        if (line_text == NULL) {
            continue;
        }

        if (find_image_marker_in_line(line_text, &marker_start, &marker_end, &image_index) == 0) {
            copy_range_trim(left, sizeof(left), line_text, marker_start);
            copy_range_trim(right, sizeof(right), marker_end + 1, line_text + strlen(line_text));

            merged[0] = '\0';
            if (left[0] != '\0') {
                copy_safe(merged, sizeof(merged), left);
            }
            if (right[0] != '\0') {
                if (merged[0] != '\0') {
                    strncat(merged, " ", sizeof(merged) - strlen(merged) - 1);
                }
                strncat(merged, right, sizeof(merged) - strlen(merged) - 1);
            }

            if (merged[0] != '\0') {
                (void)cli_scrollback_push_line(scrollback, merged);
            }

            if (image_cache != NULL && image_index < image_cache->count) {
                (void)cli_scrollback_push_line(scrollback, "[Image]");
            }
            continue;
        }

        (void)cli_scrollback_push_line(scrollback, line_text);
    }

    (void)cli_scrollback_set_footer(scrollback);
    pagination_free(&layout);
    rc = 0;

cleanup:
    epub_free_text(text);
    return rc;
}

static int show_scrollback_quick(const CliScrollback *scrollback) {
    size_t lines;
    size_t cols;

    if (scrollback == NULL || scrollback->count == 0) {
        printf("No scrollback captured yet.\n");
        return 0;
    }

    cli_page_dims(&lines, &cols);
    (void)cols;
    return cli_scrollback_mode(scrollback, lines);
}

static void cli_generate_special_nav_links(Library *lib,
                                           ReaderRuntime *runtime,
                                           const char *kind,
                                           const char *friendly_name) {
    BookRecord *book;
    size_t added = 0;

    if (lib == NULL || runtime == NULL || runtime->book == NULL || kind == NULL) {
        return;
    }

    book = library_find_by_id(lib, runtime->book->id);
    if (book == NULL) {
        return;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        return;
    }

    if (library_generate_navigation_auto_links(lib,
                                               book,
                                               &runtime->epub,
                                               runtime->pos.chapter,
                                               kind,
                                               &added) == 0 &&
        added > 0) {
        printf("Generated %zu %s fallback link(s) for this page/chapter.\n", added, friendly_name);
    }
}

static void print_reader_help(void) {
    printf("Reader commands:\n");
    printf("  show|s              Show current page\n");
    printf("  more|z              Quick view captured scrollback\n");
    printf("  next|n              Next page\n");
    printf("  prev|p              Previous page\n");
    printf("  f                   Next chapter/page\n");
    printf("  b                   Previous chapter/page\n");
    printf("  up/down             Previous/next chapter/page\n");
    printf("  goto|g <num>        Jump to chapter/page number\n");
    printf("  page|pg <num>       Jump to page (or chapter page for EPUB)\n");
    printf("  where|w             Show current position\n");
    printf("  mark|m <name>       Save bookmark at current spot\n");
    printf("  marks|ml            List bookmarks for this book\n");
    printf("  jump|j <name>       Jump to bookmark\n");
    printf("  toc|t               Jump to table of contents\n");
    printf("  index|ix|i          Jump to index chapter\n");
    printf("  links|ln|l|list     Open link picker (c toggles page/chapter scope)\n");
    printf("  images|img|v        List page images; pick one for fullscreen, then return to page\n");
    printf("  scroll|sc           Browse captured page scrollback\n");
    printf("  mouse|ms            Mouse support is unavailable in plain CLI\n");
    printf("  keybinds            Show shared CLI/GUI keybind map\n");
#if defined(BYTEWHEEL_ENABLE_SIXEL)
    printf("                      (images render inline with SIXEL)\n");
#else
    printf("                      (SIXEL disabled at build)\n");
#endif
    printf("  back|q|esc          Return to library view\n");
}

static void print_shared_keybinds_help(void) {
    printf("Shared keybind map (CLI + GUI intent):\n");
    printf("  /                   Open command input\n");
    printf("  q                   Close current context (image -> page, reader -> library, library -> exit)\n");
    printf("  Left/Right          Previous/next page (reader)\n");
    printf("  Up/Down             Previous/next chapter/page in reader; history in CLI prompt\n");
    printf("  l / links           Open link picker\n");
    printf("  v / images          Open image picker (page-scoped)\n");
    printf("  t / toc             Open table of contents\n");
    printf("  i / index           Open index\n");
    printf("  b / mark            Bookmark commands\n");
    printf("  j / jump            Jump bookmark\n");
    printf("CLI note: mouse clicking is not available in plain terminal mode.\n");
}

static int reader_session(Library *lib, const char *book_id) {
    ReaderRuntime runtime;
    char line[INPUT_MAX];
    char last_cmd[INPUT_MAX] = "";
    CliImageCache image_cache;
    CliLinkScope link_scope = LINK_SCOPE_PAGE;
    CliScrollback scrollback;
    CliHistory history;

    cli_scrollback_init(&scrollback);
    cli_history_init(&history);

    if (reader_runtime_open(lib, book_id, &runtime) != 0) {
        printf("Failed to open this book.\n");
        return -1;
    }

    printf("\nOpened: %s\n", runtime.book->title);
    printf("Author: %s\n", runtime.book->author);
    if (runtime.doc_type == READER_DOC_PDF) {
        printf("PDF pages: %zu\n", reader_runtime_doc_page_count(&runtime));
    } else {
        printf("Chapters: %zu\n", runtime.epub.chapter_count);
    }

    if (runtime.doc_type == READER_DOC_PDF && runtime_total_units(&runtime) == 0) {
        printf("This PDF has no readable pages.\n");
        return -1;
    }
    if (runtime.doc_type == READER_DOC_EPUB && runtime.epub.chapter_count == 0) {
        printf("This EPUB has no readable chapters.\n");
        return -1;
    }

    print_reader_help();

    image_cache.count = 0;
    (void)cli_refresh_images(&runtime, &image_cache);

    (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
    reader_runtime_save_position(lib, &runtime);

    while (1) {
        char *cmd;
        char *args;

        cli_enable_mouse_reporting();

        if (cli_readline_with_history("reader> ",
                                      line,
                                      sizeof(line),
                                      &history,
                                      cli_complete_reader_input,
                                      NULL) != 0) {
            cli_disable_mouse_reporting();
            break;
        }
        cli_disable_mouse_reporting();

        {
            int navigated_by_click = 0;
            size_t term_rows_click = 0;
            size_t term_cols_click = 0;
            cli_page_dims(&term_rows_click, &term_cols_click);
            if (open_cli_link_from_mouse_sequence(line,
                                                  lib,
                                                  &runtime,
                                                  &image_cache,
                                                  term_rows_click + 10,
                                                  term_cols_click + 8,
                                                  &navigated_by_click)) {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
                continue;
            }
        }

        trim_right(line);
        cmd = trim_left(line);
        if (cmd[0] != '\0') {
            (void)cli_history_push(&history, cmd);
        }
        if (cmd[0] == '\0') {
            if (last_cmd[0] == '\0') {
                continue;
            }
            copy_safe(line, sizeof(line), last_cmd);
            cmd = line;
        } else {
            copy_safe(last_cmd, sizeof(last_cmd), cmd);
        }

        args = cmd;
        while (*args != '\0' && !isspace((unsigned char)*args)) {
            args++;
        }
        if (*args != '\0') {
            *args = '\0';
            args++;
        }
        args = normalize_arg(args);

        if (cmd_is(cmd, "help", "h", NULL, NULL)) {
            print_reader_help();
            continue;
        }

        if (strcmp(cmd, "keybinds") == 0) {
            print_shared_keybinds_help();
            continue;
        }

        if (strcmp(cmd, "pg") == 0 && args[0] == '\0') {
            char *text = NULL;
            size_t text_len = 0;
            size_t page_count;
            size_t max_lines;
            size_t max_cols;

            if (reader_runtime_load_current_text(&runtime,
                                                 &text,
                                                 &text_len,
                                                 NULL,
                                                 READER_PAGE_CHARS) != 0) {
                printf("Failed to read current %s.\n", runtime_unit_label_lower(&runtime));
                continue;
            }

            cli_page_dims(&max_lines, &max_cols);
            page_count = pagination_page_count(text, text_len, max_lines, max_cols);
            if (runtime.doc_type == READER_DOC_PDF) {
                printf("PDF has %zu page(s). Usage: page <page-number>\n",
                       reader_runtime_doc_page_count(&runtime));
            } else {
                printf("Current chapter has %zu page(s). Usage: page <page-number>\n", page_count);
            }
            epub_free_text(text);
            continue;
        }

        if (cmd_is(cmd, "show", "s", NULL, NULL)) {
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (cmd_is(cmd, "more", "z", NULL, NULL)) {
            (void)show_scrollback_quick(&scrollback);
            continue;
        }

        if (cmd_is(cmd, "scroll", "sc", NULL, NULL)) {
            size_t lines = 0;
            size_t cols = 0;
            cli_page_dims(&lines, &cols);
            (void)cli_scrollback_mode(&scrollback, lines);
            continue;
        }

        if (cmd_is(cmd, "mouse", "ms", NULL, NULL)) {
            printf("Mouse support in plain CLI depends on your terminal and is limited.\n");
            printf("Enabled: terminal click mapping to links when SGR mouse events are supported.\n");
            printf("Best support is still keyboard: number for links, 'links' picker, 'img' image viewer.\n");
            continue;
        }

        if (cmd_is(cmd, "where", "w", NULL, NULL)) {
            char *text = NULL;
            size_t text_len = 0;
            size_t page_count;
            size_t max_lines;
            size_t max_cols;
            size_t start;
            size_t page_idx;

            if (reader_runtime_load_current_text(&runtime,
                                                 &text,
                                                 &text_len,
                                                 NULL,
                                                 READER_PAGE_CHARS) != 0) {
                printf("Failed to read current %s.\n", runtime_unit_label_lower(&runtime));
                continue;
            }

            cli_page_dims(&max_lines, &max_cols);
            if (pagination_page_start_for_offset(text,
                                                 text_len,
                                                 runtime.pos.char_offset,
                                                 max_lines,
                                                 max_cols,
                                                 &start) != 0) {
                epub_free_text(text);
                printf("Failed to compute current page location.\n");
                continue;
            }

            page_idx = pagination_page_index(text, text_len, start, max_lines, max_cols);
            page_count = pagination_page_count(text, text_len, max_lines, max_cols);

            if (runtime.doc_type == READER_DOC_PDF) {
                printf("Page %zu/%zu\n",
                       runtime.pos.chapter + 1,
                       reader_runtime_doc_page_count(&runtime));
            } else {
                printf("Chapter %zu/%zu, page %zu/%zu\n",
                       runtime.pos.chapter + 1,
                       runtime.epub.chapter_count,
                       page_idx + 1,
                       page_count);
            }

            epub_free_text(text);
            continue;
        }

        if (cmd_is(cmd, "next", "n", NULL, NULL)) {
            size_t max_lines;
            size_t max_cols;
            int rc;
            size_t chapter_before = runtime.pos.chapter;

            cli_page_dims(&max_lines, &max_cols);
            rc = reader_runtime_next_layout(lib, &runtime, max_lines, max_cols);
            if (rc == 1) {
                printf("Already at end of book.\n");
            } else if (rc != 0) {
                printf("Failed to move to next page.\n");
            }
            if (chapter_before != runtime.pos.chapter) {
                (void)cli_refresh_images(&runtime, &image_cache);
            }
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (strcmp(cmd, "f") == 0) {
            size_t next = runtime.pos.chapter + 1;
            if (next >= runtime_total_units(&runtime)) {
                printf("Already at last %s.\n", runtime_unit_label(&runtime));
            } else if (reader_runtime_goto_chapter(lib, &runtime, next) != 0) {
                printf("Failed to open next %s.\n", runtime_unit_label(&runtime));
            } else {
                (void)cli_refresh_images(&runtime, &image_cache);
            }
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (cmd_is(cmd, "prev", "p", NULL, NULL)) {
            size_t max_lines;
            size_t max_cols;
            int rc;
            size_t chapter_before = runtime.pos.chapter;

            cli_page_dims(&max_lines, &max_cols);
            rc = reader_runtime_prev_layout(lib, &runtime, max_lines, max_cols);
            if (rc == 1) {
                printf("Already at beginning of book.\n");
            } else if (rc != 0) {
                printf("Failed to move to previous page.\n");
            }
            if (chapter_before != runtime.pos.chapter) {
                (void)cli_refresh_images(&runtime, &image_cache);
            }
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (cmd_is(cmd, "goto", "g", NULL, NULL)) {
            if (!is_integer_string(args)) {
                printf("Usage: goto <%s-number>\n",
                       runtime.doc_type == READER_DOC_PDF ? "page" : "chapter");
                continue;
            }

            {
                unsigned long chapter = strtoul(args, NULL, 10);
                if (chapter < 1 || chapter > runtime_total_units(&runtime)) {
                    printf("%s out of range (1-%zu).\n",
                           runtime.doc_type == READER_DOC_PDF ? "Page" : "Chapter",
                           runtime_total_units(&runtime));
                    continue;
                }

                if (reader_runtime_goto_chapter(lib, &runtime, chapter - 1) != 0) {
                    printf("Failed to jump %s.\n", runtime_unit_label(&runtime));
                } else {
                    (void)cli_refresh_images(&runtime, &image_cache);
                    (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
                }
            }
            continue;
        }

        if (cmd_is(cmd, "page", "pg", NULL, NULL)) {
            char *text = NULL;
            size_t text_len = 0;
            size_t page_count;
            size_t max_lines;
            size_t max_cols;

            if (reader_runtime_load_current_text(&runtime,
                                                 &text,
                                                 &text_len,
                                                 NULL,
                                                 READER_PAGE_CHARS) != 0) {
                printf("Failed to read current %s.\n", runtime_unit_label_lower(&runtime));
                continue;
            }

            cli_page_dims(&max_lines, &max_cols);
            page_count = pagination_page_count(text, text_len, max_lines, max_cols);

            if (args[0] == '\0') {
                if (runtime.doc_type == READER_DOC_PDF) {
                    printf("PDF has %zu page(s). Usage: page <page-number>\n",
                           reader_runtime_doc_page_count(&runtime));
                } else {
                    printf("Current chapter has %zu page(s). Usage: page <page-number>\n", page_count);
                }
                epub_free_text(text);
                continue;
            }

            if (!is_integer_string(args)) {
                printf("Usage: page <page-number>\n");
                epub_free_text(text);
                continue;
            }

            {
                unsigned long page = strtoul(args, NULL, 10);
                if (runtime.doc_type == READER_DOC_PDF) {
                    size_t total = reader_runtime_doc_page_count(&runtime);
                    if (page < 1 || page > total) {
                        printf("Page out of range (1-%zu).\n", total);
                        epub_free_text(text);
                        continue;
                    }
                    if (reader_runtime_goto_chapter(lib, &runtime, page - 1) != 0) {
                        printf("Failed to jump to PDF page.\n");
                    } else {
                        (void)cli_refresh_images(&runtime, &image_cache);
                        (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
                    }
                    epub_free_text(text);
                    continue;
                }

                if (page < 1 || page > page_count) {
                    printf("Page out of range (1-%zu).\n", page_count);
                    epub_free_text(text);
                    continue;
                }

                if (reader_runtime_goto_page_layout(lib,
                                                    &runtime,
                                                    page - 1,
                                                    max_lines,
                                                    max_cols) != 0) {
                    printf("Failed to jump to page.\n");
                } else {
                    (void)cli_refresh_images(&runtime, &image_cache);
                    (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
                }
            }

            epub_free_text(text);
            continue;
        }

        if (strcmp(cmd, "b") == 0) {
            if (runtime.pos.chapter == 0) {
                printf("Already at first %s.\n", runtime_unit_label(&runtime));
            } else if (reader_runtime_goto_chapter(lib, &runtime, runtime.pos.chapter - 1) != 0) {
                printf("Failed to open previous %s.\n", runtime_unit_label(&runtime));
            } else {
                (void)cli_refresh_images(&runtime, &image_cache);
            }
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (cmd_is(cmd, "mark", "m", NULL, NULL)) {
            if (args[0] == '\0') {
                printf("Usage: mark <bookmark-name>\n");
                continue;
            }

            if (reader_runtime_add_bookmark(lib, &runtime, args) == 0) {
                char cfi[CFI_MAX];
                if (runtime.doc_type == READER_DOC_EPUB && runtime.pos.chapter < runtime.epub.chapter_count &&
                    epub_build_local_cfi(runtime.book->path,
                                         runtime.epub.chapter_paths[runtime.pos.chapter],
                                         runtime.pos.char_offset,
                                         cfi,
                                         sizeof(cfi)) == 0) {
                    size_t spine_component = (runtime.pos.chapter + 1) * 2;
                    char full_cfi[CFI_MAX];
                    snprintf(full_cfi, sizeof(full_cfi), "epubcfi(/6/%zu!%s)", spine_component, cfi);
                    copy_safe(cfi, sizeof(cfi), full_cfi);
                } else {
                    reader_position_to_cfi(&runtime.pos, cfi, sizeof(cfi));
                }
                printf("Saved bookmark '%s' at %s\n", args, cfi);
            } else {
                printf("Failed to save bookmark (maybe bookmark limit reached).\n");
            }
            continue;
        }

        if (cmd_is(cmd, "marks", "ml", NULL, NULL)) {
            runtime.book = library_find_by_id(lib, book_id);
            if (runtime.book != NULL) {
                library_print_bookmarks(runtime.book);
            }
            continue;
        }

        if (cmd_is(cmd, "jump", "j", NULL, NULL)) {
            if (args[0] == '\0') {
                printf("Usage: jump <bookmark-name>\n");
                continue;
            }

            if (reader_runtime_jump_bookmark(lib, &runtime, args) != 0) {
                printf("Bookmark '%s' not found or invalid.\n", args);
            } else {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (cmd_is(cmd, "toc", "t", NULL, NULL)) {
            if (runtime.doc_type == READER_DOC_PDF) {
                printf("TOC navigation is not available for native PDF mode yet.\n");
                continue;
            }
            cli_generate_special_nav_links(lib, &runtime, "toc", "TOC");
            if (cli_reader_jump_special(lib, &runtime, "toc") == 0) {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (cmd_is(cmd, "index", "ix", NULL, NULL) || strcmp(cmd, "i") == 0) {
            if (runtime.doc_type == READER_DOC_PDF) {
                printf("Index navigation is not available for native PDF mode yet.\n");
                continue;
            }
            cli_generate_special_nav_links(lib, &runtime, "index", "index");
            if (cli_reader_jump_special(lib, &runtime, "index") == 0) {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (strcmp(cmd, "down") == 0) {
            size_t next = runtime.pos.chapter + 1;
            if (next >= runtime_total_units(&runtime)) {
                printf("Already at last %s.\n", runtime_unit_label(&runtime));
                continue;
            }
            if (reader_runtime_goto_chapter(lib, &runtime, next) != 0) {
                printf("Failed to open next %s.\n", runtime_unit_label(&runtime));
            } else {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (strcmp(cmd, "up") == 0) {
            if (runtime.pos.chapter == 0) {
                printf("Already at first %s.\n", runtime_unit_label(&runtime));
                continue;
            }
            if (reader_runtime_goto_chapter(lib, &runtime, runtime.pos.chapter - 1) != 0) {
                printf("Failed to open previous %s.\n", runtime_unit_label(&runtime));
            } else {
                (void)cli_refresh_images(&runtime, &image_cache);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (cmd_is(cmd, "links", "ln", NULL, NULL) || strcmp(cmd, "l") == 0 || strcmp(cmd, "list") == 0) {
            size_t max_lines = 0;
            size_t max_cols = 0;
            cli_page_dims(&max_lines, &max_cols);
            cli_reader_open_link_picker(lib,
                                        &runtime,
                                        &link_scope,
                                        max_lines,
                                        max_cols);
            (void)cli_refresh_images(&runtime, &image_cache);
            (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            continue;
        }

        if (cmd_is(cmd, "images", "img", NULL, NULL) || strcmp(cmd, "v") == 0) {
            size_t term_rows = 0;
            size_t term_cols = 0;
            size_t max_lines = 0;
            size_t max_cols = 0;

            if (cli_refresh_images(&runtime, &image_cache) != 0) {
                printf("Failed to collect images from current %s.\n", runtime_unit_label_lower(&runtime));
            } else {
                cli_page_dims(&term_rows, &term_cols);
                max_lines = term_rows;
                max_cols = term_cols;
                term_rows += 8;
                term_cols += 2;
                (void)cli_image_picker_and_view(&runtime,
                                                &image_cache,
                                                term_rows,
                                                term_cols,
                                                max_lines,
                                                max_cols);
                (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
            }
            continue;
        }

        if (is_integer_string(cmd)) {
            unsigned long n = strtoul(cmd, NULL, 10);
            EpubLink links[CLI_LINK_PICKER_LIMIT];
            size_t link_count = 0;
            const char *source_chapter = runtime_source_chapter(&runtime);

            if (reader_runtime_collect_links(lib,
                                             &runtime,
                                             links,
                                             sizeof(links) / sizeof(links[0]),
                                             &link_count) == 0 &&
                n >= 1 && n <= link_count) {
                if (open_cli_link_by_index(lib,
                                           &runtime,
                                           source_chapter,
                                           links,
                                           link_count,
                                           n - 1,
                                           NULL) == 0) {
                    (void)cli_refresh_images(&runtime, &image_cache);
                    (void)show_current_page_with_scrollback(lib, &runtime, &scrollback, &image_cache);
                    continue;
                }
                continue;
            } else if (runtime.doc_type == READER_DOC_PDF && link_count == 0) {
                printf("No hyperlinks found in this PDF page.\n");
                continue;
            }
        }

        if (strcmp(cmd, "back") == 0 || strcmp(cmd, "q") == 0 || strcmp(cmd, "esc") == 0) {
            reader_runtime_save_position(lib, &runtime);
            break;
        }

        if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
            reader_runtime_save_position(lib, &runtime);
            break;
        }

        printf("Unknown reader command: %s\n", cmd);
        print_reader_help();
    }

    cli_scrollback_clear(&scrollback);
    cli_history_clear(&history);
    return 0;
}

static void print_main_help(void) {
    printf("Library commands:\n");
    printf("  help|h                   Show this help\n");
    printf("  add|a <epub/pdf_path>    Add EPUB/PDF to library (PDF converts)\n");
    printf("  remove|rm <book_id|index> Remove a book from library\n");
    printf("  convert <epub2pdf|pdf2epub> <in> <out>  Convert formats\n");
    printf("  list|l                   List books in library\n");
    printf("  open|o <book_id|index>   Open book for reading\n");
    printf("  marks|m <book_id|index>  List bookmarks for a book\n");
    printf("  keybinds                 Show shared keybind map\n");
    printf("  quit|q                   Exit program\n");
}

int main(int argc, char **argv) {
    Library *library;
    char db_path[PATH_MAX_LEN] = "bytewheel_library.db";
    char line[INPUT_MAX];
    char last_cmd[INPUT_MAX] = "";
    CliHistory history;

    cli_history_init(&history);

    library = (Library *)malloc(sizeof(*library));
    if (library == NULL) {
        fprintf(stderr, "Out of memory allocating library state.\n");
        return 1;
    }

    if (argc == 3 && strcmp(argv[1], "--db") == 0) {
        copy_safe(db_path, sizeof(db_path), argv[2]);
    }

    if (library_init(library, db_path) != 0) {
        fprintf(stderr, "Failed to initialize library state.\n");
        free(library);
        return 1;
    }

    if (library_load(library) != 0) {
        fprintf(stderr, "Failed to load library database: %s\n", db_path);
        free(library);
        return 1;
    }

    printf("ByteWheel eReader (C edition)\n");
    printf("Database: %s\n", db_path);
    print_main_help();

    while (1) {
        char *cmd;
        char *args;

        if (cli_readline_with_history("library> ",
                                      line,
                                      sizeof(line),
                                      &history,
                                      cli_complete_library_input,
                                      library) != 0) {
            break;
        }

        trim_right(line);
        cmd = trim_left(line);
        if (cmd[0] != '\0') {
            (void)cli_history_push(&history, cmd);
        }
        if (cmd[0] == '\0') {
            if (last_cmd[0] == '\0') {
                continue;
            }
            copy_safe(line, sizeof(line), last_cmd);
            cmd = line;
        } else {
            copy_safe(last_cmd, sizeof(last_cmd), cmd);
        }

        args = cmd;
        while (*args != '\0' && !isspace((unsigned char)*args)) {
            args++;
        }
        if (*args != '\0') {
            *args = '\0';
            args++;
        }
        args = normalize_arg(args);

        {
            char expanded_arg[PATH_MAX_LEN];
            if ((strcmp(cmd, "add") == 0 || strcmp(cmd, "a") == 0) &&
                library_expand_user_path(args, expanded_arg, sizeof(expanded_arg)) == 0) {
                size_t room = sizeof(line) - (size_t)(args - line);
                copy_safe(args, room, expanded_arg);
            }

            if (strcmp(cmd, "convert") == 0) {
                char mode[32];
                char in_arg[PATH_MAX_LEN];
                char out_arg[PATH_MAX_LEN];
                char in_exp[PATH_MAX_LEN];
                char out_exp[PATH_MAX_LEN];

                if (parse_convert_tokens(args,
                                         mode,
                                         sizeof(mode),
                                         in_arg,
                                         sizeof(in_arg),
                                         out_arg,
                                         sizeof(out_arg)) == 0 &&
                    library_is_mode_token(mode)) {
                    if (library_expand_user_path(in_arg, in_exp, sizeof(in_exp)) == 0 &&
                        library_expand_user_path(out_arg, out_exp, sizeof(out_exp)) == 0) {
                        snprintf(args,
                                 INPUT_MAX - (size_t)(args - line),
                                 "%s \"%s\" \"%s\"",
                                 mode,
                                 in_exp,
                                 out_exp);
                    }
                }
            }
        }

        if (cmd_is(cmd, "help", "h", NULL, NULL)) {
            print_main_help();
            continue;
        }

        if (strcmp(cmd, "keybinds") == 0) {
            print_shared_keybinds_help();
            continue;
        }

        if (cmd_is(cmd, "list", "l", NULL, NULL)) {
            library_print(library);
            continue;
        }

        if (cmd_is(cmd, "add", "a", NULL, NULL)) {
            BookRecord *book = NULL;
            size_t chapter_count = 0;
            int already_exists = 0;

            if (args[0] == '\0') {
                printf("Usage: add <epub/pdf_path>\n");
                continue;
            }

            if (library_add_epub_path(library,
                                      args,
                                      &book,
                                      &chapter_count,
                                      &already_exists) != 0) {
                printf("Failed to parse EPUB/PDF or save to library: '%s'.\n", args);
                continue;
            }

            if (already_exists) {
                if (book != NULL) {
                    printf("Book already in library: %s (ID %s)\n", book->title, book->id);
                } else {
                    printf("Book already in library.\n");
                }
            } else {
                printf("Added '%s' by %s\n", book->title, book->author);
                printf("ID: %s\n", book->id);
                printf("Sections indexed: %zu\n", chapter_count);
            }
            continue;
        }

        if (cmd_is(cmd, "remove", "rm", "del", NULL)) {
            BookRecord removed;
            char full_id[41];

            if (args[0] == '\0') {
                printf("Usage: remove <book_id|index>\n");
                continue;
            }

            if (library_selector_to_full_id(library, args, full_id, sizeof(full_id))) {
                copy_safe(args, INPUT_MAX - (size_t)(args - line), full_id);
            }

            if (is_integer_string(args)) {
                unsigned long idx = strtoul(args, NULL, 10);
                if (idx >= 1 && idx <= library->count) {
                    const BookRecord *b = &library->books[idx - 1];
                    copy_safe(args, INPUT_MAX - (size_t)(args - line), b->id);
                }
            }

            if (library_remove_book_selector(library, args, &removed) != 0) {
                printf("Failed to remove book: %s\n", args);
                continue;
            }

            printf("Removed '%s' (%s)\n", removed.title, removed.id);
            if (library->count == 0) {
                printf("Library is now empty.\n");
            }
            continue;
        }

        if (strcmp(cmd, "convert") == 0) {
            char mode[32];
            char in_path[PATH_MAX_LEN];
            char out_path[PATH_MAX_LEN];

            mode[0] = '\0';
            in_path[0] = '\0';
            out_path[0] = '\0';

            if (parse_convert_tokens(args,
                                     mode,
                                     sizeof(mode),
                                     in_path,
                                     sizeof(in_path),
                                     out_path,
                                     sizeof(out_path)) != 0) {
                printf("Usage: convert <epub2pdf|pdf2epub> <in> <out>\n");
                continue;
            }

            if (strcmp(mode, "epub2pdf") == 0) {
                if (library_convert_epub_to_pdf(in_path, out_path) != 0) {
                    printf("Conversion failed.\n");
                } else {
                    printf("Converted EPUB -> PDF: %s\n", out_path);
                }
                continue;
            }

            if (strcmp(mode, "pdf2epub") == 0) {
                if (library_convert_pdf_to_epub(in_path, out_path) != 0) {
                    printf("Conversion failed.\n");
                } else {
                    printf("Converted PDF -> EPUB: %s\n", out_path);
                }
                continue;
            }

            printf("Unknown conversion mode: %s\n", mode);
            continue;
        }

        if (cmd_is(cmd, "open", "o", NULL, NULL)) {
            BookRecord *book;
            char full_id[41];

            if (args[0] == '\0') {
                printf("Usage: open <book_id|index>\n");
                continue;
            }

            if (library_selector_to_full_id(library, args, full_id, sizeof(full_id))) {
                copy_safe(args, INPUT_MAX - (size_t)(args - line), full_id);
            }

            book = library_select_book(library, args);
            if (book == NULL) {
                printf("Book not found: %s\n", args);
                continue;
            }

            reader_session(library, book->id);
            continue;
        }

        if (cmd_is(cmd, "marks", "m", NULL, NULL)) {
            BookRecord *book;
            char full_id[41];

            if (args[0] == '\0') {
                printf("Usage: marks <book_id|index>\n");
                continue;
            }

            if (library_selector_to_full_id(library, args, full_id, sizeof(full_id))) {
                copy_safe(args, INPUT_MAX - (size_t)(args - line), full_id);
            }

            book = library_select_book(library, args);
            if (book == NULL) {
                printf("Book not found: %s\n", args);
                continue;
            }

            library_print_bookmarks(book);
            continue;
        }

        if (cmd_is(cmd, "quit", "q", "exit", NULL)) {
            if (library_save(library) != 0) {
                printf("Warning: failed to save database before exit.\n");
            }
            break;
        }

        printf("Unknown command: %s\n", cmd);
        print_main_help();
    }

    cli_history_clear(&history);
    free(library);
    return 0;
}
    char page_contexts[CLI_LINK_PICKER_LIMIT][EPUB_LINK_LABEL_MAX];
