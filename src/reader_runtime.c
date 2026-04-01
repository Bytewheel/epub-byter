#include "reader_runtime.h"

#include "bytewheel_convert_lib.h"
#include "pagination.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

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

static int starts_with_ci(const char *s, const char *prefix) {
    size_t i;

    if (s == NULL || prefix == NULL) {
        return 0;
    }

    for (i = 0; prefix[i] != '\0'; ++i) {
        if (s[i] == '\0') {
            return 0;
        }
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) {
            return 0;
        }
    }

    return 1;
}

static int path_has_ext(const char *path, const char *ext) {
    const char *dot;

    if (path == NULL || ext == NULL) {
        return 0;
    }

    dot = strrchr(path, '.');
    if (dot == NULL) {
        return 0;
    }

#if defined(_WIN32)
    return _stricmp(dot, ext) == 0;
#else
    return strcasecmp(dot, ext) == 0;
#endif
}

static const char *runtime_pdf_path(const ReaderRuntime *runtime) {
    if (runtime == NULL || runtime->book == NULL) {
        return NULL;
    }

    if (path_has_ext(runtime->book->path, ".pdf")) {
        return runtime->book->path;
    }

    if (path_has_ext(runtime->book->source_path, ".pdf")) {
        return runtime->book->source_path;
    }

    return NULL;
}

static void reader_runtime_clear_pdf_cache(ReaderRuntime *runtime) {
    if (runtime == NULL) {
        return;
    }

    if (runtime->pdf_page_text != NULL) {
        bw_free_text(runtime->pdf_page_text);
        runtime->pdf_page_text = NULL;
    }
    runtime->pdf_page_text_len = 0;
    runtime->pdf_cached_page = 0;
    runtime->pdf_cache_valid = 0;
}

static int reader_runtime_load_pdf_page_text(ReaderRuntime *runtime) {
    const char *pdf_path;

    if (runtime == NULL || runtime->book == NULL || runtime->doc_type != READER_DOC_PDF) {
        return -1;
    }

    pdf_path = runtime_pdf_path(runtime);
    if (pdf_path == NULL) {
        return -1;
    }

    if (runtime->pdf_cache_valid && runtime->pdf_cached_page == runtime->pos.chapter && runtime->pdf_page_text != NULL) {
        return 0;
    }

    reader_runtime_clear_pdf_cache(runtime);
    if (bw_pdf_read_page_text(pdf_path,
                              runtime->pos.chapter,
                              &runtime->pdf_page_text,
                              &runtime->pdf_page_text_len) != 0) {
        return -1;
    }

    runtime->pdf_cached_page = runtime->pos.chapter;
    runtime->pdf_cache_valid = 1;
    return 0;
}

static int is_external_href(const char *href) {
    if (href == NULL || href[0] == '\0') {
        return 0;
    }

    if (strstr(href, "://") != NULL) {
        return 1;
    }

    if (starts_with_ci(href, "mailto:") || starts_with_ci(href, "tel:") || starts_with_ci(href, "data:") ||
        starts_with_ci(href, "javascript:")) {
        return 1;
    }

    return 0;
}

int reader_runtime_open_external_link(const char *href) {
    char quoted[PATH_MAX_LEN * 2 + 8];
    char launch[PATH_MAX_LEN * 2 + 128];
    size_t i;
    size_t j = 0;

    if (!is_external_href(href)) {
        return -1;
    }

    quoted[j++] = '\'';
    for (i = 0; href[i] != '\0' && j + 8 < sizeof(quoted); ++i) {
        if (href[i] == '\'') {
            quoted[j++] = '\'';
            quoted[j++] = '\\';
            quoted[j++] = '\'';
            quoted[j++] = '\'';
        } else {
            quoted[j++] = href[i];
        }
    }
    quoted[j++] = '\'';
    quoted[j] = '\0';

#if defined(_WIN32)
    snprintf(launch,
             sizeof(launch),
             "powershell -NoProfile -Command \"Start-Process -FilePath %s\"",
             quoted);
#elif defined(__APPLE__)
    snprintf(launch, sizeof(launch), "open %s >/dev/null 2>&1", quoted);
#else
    snprintf(launch, sizeof(launch), "xdg-open %s >/dev/null 2>&1", quoted);
#endif

    return system(launch) == 0 ? 0 : -1;
}

static size_t page_count_for_len(size_t len, size_t page_chars) {
    size_t pages;

    if (page_chars == 0) {
        return 1;
    }

    pages = (len + page_chars - 1) / page_chars;
    return pages == 0 ? 1 : pages;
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

static int runtime_page_dims(size_t *max_lines_out, size_t *max_cols_out) {
    const char *lines_env;
    const char *cols_env;
    char *end = NULL;
    unsigned long lines_raw;
    unsigned long cols_raw;
    size_t lines;
    size_t cols;

    if (max_lines_out == NULL || max_cols_out == NULL) {
        return -1;
    }

    lines_env = getenv("LINES");
    cols_env = getenv("COLUMNS");

    lines_raw = 30;
    cols_raw = 100;

    if (lines_env != NULL && lines_env[0] != '\0') {
        lines_raw = strtoul(lines_env, &end, 10);
        if (end == lines_env || *end != '\0') {
            lines_raw = 30;
        }
    }

    if (cols_env != NULL && cols_env[0] != '\0') {
        cols_raw = strtoul(cols_env, &end, 10);
        if (end == cols_env || *end != '\0') {
            cols_raw = 100;
        }
    }

    {
        size_t rows;
        size_t cols;
        if (query_terminal_size(&rows, &cols) == 0) {
            lines_raw = (unsigned long)rows;
            cols_raw = (unsigned long)cols;
        }
    }

    lines = lines_raw > 8 ? (size_t)(lines_raw - 8) : 22;
    cols = cols_raw > 4 ? (size_t)(cols_raw - 2) : 78;

    if (lines < 8) {
        lines = 8;
    }
    if (cols < 20) {
        cols = 20;
    }

    *max_lines_out = lines;
    *max_cols_out = cols;
    return 0;
}

static int parse_package_cfi(const char *cfi,
                             size_t *spine_component_out,
                             char *local_cfi_out,
                             size_t local_cfi_out_size) {
    const char *prefix = "epubcfi(";
    const char *p;
    const char *bang;
    const char *end;
    char num_buf[64];
    size_t n;
    char *num_end = NULL;
    unsigned long spine_component;

    if (cfi == NULL || spine_component_out == NULL || local_cfi_out == NULL || local_cfi_out_size == 0) {
        return -1;
    }

    local_cfi_out[0] = '\0';

    if (strncmp(cfi, prefix, strlen(prefix)) != 0) {
        return -1;
    }

    p = cfi + strlen(prefix);
    if (strncmp(p, "/6/", 3) != 0) {
        return -1;
    }

    p += 3;
    bang = strchr(p, '!');
    if (bang == NULL) {
        return -1;
    }

    n = (size_t)(bang - p);
    if (n == 0 || n >= sizeof(num_buf)) {
        return -1;
    }

    memcpy(num_buf, p, n);
    num_buf[n] = '\0';
    spine_component = strtoul(num_buf, &num_end, 10);
    if (num_end == num_buf || *num_end != '\0') {
        return -1;
    }

    p = bang + 1;
    end = strrchr(p, ')');
    if (end == NULL) {
        end = p + strlen(p);
    }

    n = (size_t)(end - p);
    if (n >= local_cfi_out_size) {
        n = local_cfi_out_size - 1;
    }

    memcpy(local_cfi_out, p, n);
    local_cfi_out[n] = '\0';
    *spine_component_out = (size_t)spine_component;
    return 0;
}

static void build_package_cfi(const ReaderRuntime *runtime,
                              const ReaderPosition *pos,
                              char *out_cfi,
                              size_t out_cfi_size) {
    size_t spine_component;
    char local_cfi[CFI_MAX];

    if (runtime == NULL || pos == NULL || out_cfi == NULL || out_cfi_size == 0) {
        return;
    }

    local_cfi[0] = '\0';
    spine_component = (pos->chapter + 1) * 2;

    if (pos->chapter < runtime->epub.chapter_count &&
        epub_build_local_cfi(runtime->book->path,
                             runtime->epub.chapter_paths[pos->chapter],
                             pos->char_offset,
                             local_cfi,
                             sizeof(local_cfi)) == 0 &&
        local_cfi[0] == '/') {
        snprintf(out_cfi, out_cfi_size, "epubcfi(/6/%zu!%s)", spine_component, local_cfi);
        return;
    }

    reader_position_to_cfi(pos, out_cfi, out_cfi_size);
}

static int parse_saved_position(const ReaderRuntime *runtime,
                                const char *cfi,
                                ReaderPosition *out_pos) {
    size_t spine_component;
    char local_cfi[CFI_MAX];
    size_t chapter_idx;
    size_t char_offset;

    if (runtime == NULL || out_pos == NULL) {
        return -1;
    }

    out_pos->chapter = 0;
    out_pos->char_offset = 0;

    if (cfi == NULL || cfi[0] == '\0') {
        return 0;
    }

    if (parse_package_cfi(cfi, &spine_component, local_cfi, sizeof(local_cfi)) == 0) {
        if (spine_component >= 2) {
            chapter_idx = (spine_component / 2) - 1;
        } else {
            chapter_idx = 0;
        }

        if (runtime->epub.chapter_count > 0 && chapter_idx >= runtime->epub.chapter_count) {
            chapter_idx = runtime->epub.chapter_count - 1;
        }

        out_pos->chapter = chapter_idx;
        out_pos->char_offset = 0;

        if (chapter_idx < runtime->epub.chapter_count && local_cfi[0] != '\0' &&
            epub_offset_from_local_cfi(runtime->book->path,
                                       runtime->epub.chapter_paths[chapter_idx],
                                       local_cfi,
                                       &char_offset) == 0) {
            out_pos->char_offset = char_offset;
            return 0;
        }

        if (reader_position_from_cfi(cfi, out_pos) == 0) {
            return 0;
        }

        return 0;
    }

    if (reader_position_from_cfi(cfi, out_pos) == 0) {
        return 0;
    }

    return -1;
}

static int clamp_position(ReaderRuntime *runtime, size_t page_chars) {
    char *text = NULL;
    size_t len = 0;
    size_t page_count = 1;
    size_t max_lines;
    size_t max_cols;
    size_t start;

    if (runtime == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        if (runtime->pdf_page_count == 0) {
            runtime->pos.chapter = 0;
            runtime->pos.char_offset = 0;
            return 0;
        }

        if (runtime->pos.chapter >= runtime->pdf_page_count) {
            runtime->pos.chapter = runtime->pdf_page_count - 1;
            runtime->pos.char_offset = 0;
            (void)reader_runtime_load_pdf_page_text(runtime);
        }

        if (runtime->pdf_cache_valid && runtime->pos.char_offset > runtime->pdf_page_text_len) {
            runtime->pos.char_offset = runtime->pdf_page_text_len;
        }
        return 0;
    }

    if (runtime->epub.chapter_count == 0) {
        runtime->pos.chapter = 0;
        runtime->pos.char_offset = 0;
        return 0;
    }

    if (runtime->pos.chapter >= runtime->epub.chapter_count) {
        runtime->pos.chapter = runtime->epub.chapter_count - 1;
        runtime->pos.char_offset = 0;
    }

    if (reader_runtime_load_current_text(runtime, &text, &len, &page_count, page_chars) != 0) {
        return -1;
    }

    if (runtime->pos.char_offset > len) {
        runtime->pos.char_offset = len;
    }

    if (runtime_page_dims(&max_lines, &max_cols) == 0) {
        if (pagination_page_start_for_offset(text,
                                             len,
                                             runtime->pos.char_offset,
                                             max_lines,
                                             max_cols,
                                             &start) == 0) {
            runtime->pos.char_offset = start;
        }
    } else if (runtime->pos.char_offset >= len && page_count > 0) {
        runtime->pos.char_offset = (page_count - 1) * page_chars;
    }

    if (text != NULL) {
        epub_free_text(text);
    }

    return 0;
}

int reader_runtime_open(Library *lib, const char *book_id, ReaderRuntime *runtime) {
    const char *pdf_path;

    if (lib == NULL || book_id == NULL || runtime == NULL) {
        return -1;
    }

    memset(runtime, 0, sizeof(*runtime));
    runtime->book = library_find_by_id(lib, book_id);
    if (runtime->book == NULL) {
        return -1;
    }

    pdf_path = runtime_pdf_path(runtime);
    runtime->doc_type = READER_DOC_EPUB;

    if (pdf_path != NULL) {
        if (bw_pdf_page_count(pdf_path, &runtime->pdf_page_count) == 0 && runtime->pdf_page_count > 0) {
            runtime->doc_type = READER_DOC_PDF;

            runtime->pos.chapter = 0;
            runtime->pos.char_offset = 0;
            if (parse_saved_position(runtime, runtime->book->last_cfi, &runtime->pos) != 0) {
                runtime->pos.chapter = 0;
                runtime->pos.char_offset = 0;
            }
            if (runtime->pos.chapter >= runtime->pdf_page_count) {
                runtime->pos.chapter = runtime->pdf_page_count - 1;
                runtime->pos.char_offset = 0;
            }
            if (reader_runtime_load_pdf_page_text(runtime) != 0) {
                return -1;
            }
            return 0;
        }

        if (path_has_ext(runtime->book->path, ".pdf")) {
            return -1;
        }
    }

    if (epub_load(runtime->book->path, &runtime->epub) != 0) {
        return -1;
    }

    parse_saved_position(runtime, runtime->book->last_cfi, &runtime->pos);
    if (clamp_position(runtime, READER_PAGE_CHARS) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_load_current_text(const ReaderRuntime *runtime,
                                     char **text_out,
                                     size_t *text_len_out,
                                     size_t *page_count_out,
                                     size_t page_chars) {
    size_t len;

    if (runtime == NULL || text_out == NULL || text_len_out == NULL) {
        return -1;
    }

    *text_out = NULL;
    *text_len_out = 0;
    if (page_count_out != NULL) {
        *page_count_out = 1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        char *copy;
        if (!runtime->pdf_cache_valid || runtime->pdf_page_text == NULL) {
            return -1;
        }
        copy = (char *)malloc(runtime->pdf_page_text_len + 1);
        if (copy == NULL) {
            return -1;
        }
        memcpy(copy, runtime->pdf_page_text, runtime->pdf_page_text_len + 1);
        *text_out = copy;
        len = runtime->pdf_page_text_len;
        *text_len_out = len;
        if (page_count_out != NULL) {
            *page_count_out = page_count_for_len(len, page_chars);
        }
        return 0;
    }

    if (runtime->epub.chapter_count == 0 || runtime->pos.chapter >= runtime->epub.chapter_count) {
        return -1;
    }

    if (epub_read_chapter_text(runtime->book->path,
                               runtime->epub.chapter_paths[runtime->pos.chapter],
                               text_out) != 0) {
        return -1;
    }

    len = strlen(*text_out);
    *text_len_out = len;
    if (page_count_out != NULL) {
        *page_count_out = page_count_for_len(len, page_chars);
    }
    return 0;
}

int reader_runtime_save_position(Library *lib, const ReaderRuntime *runtime) {
    char cfi[CFI_MAX];

    if (lib == NULL || runtime == NULL || runtime->book == NULL) {
        return -1;
    }

    build_package_cfi(runtime, &runtime->pos, cfi, sizeof(cfi));
    if (library_set_last_cfi(lib, runtime->book->id, cfi) != 0) {
        return -1;
    }

    if (library_save(lib) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_next(Library *lib, ReaderRuntime *runtime, size_t page_chars) {
    char *text = NULL;
    size_t len = 0;
    size_t page_count = 1;
    size_t page_idx;

    if (runtime == NULL || page_chars == 0) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        if (runtime->pos.chapter + 1 >= runtime->pdf_page_count) {
            return 1;
        }
        runtime->pos.chapter++;
        runtime->pos.char_offset = 0;
        if (reader_runtime_load_pdf_page_text(runtime) != 0) {
            return -1;
        }
        if (reader_runtime_save_position(lib, runtime) != 0) {
            return -1;
        }
        return 0;
    }

    if (reader_runtime_load_current_text(runtime, &text, &len, &page_count, page_chars) != 0) {
        return -1;
    }

    page_idx = reader_page_index(&runtime->pos, page_chars);
    if (page_idx + 1 < page_count) {
        reader_set_page_offset(&runtime->pos, page_idx + 1, page_chars);
    } else if (runtime->pos.chapter + 1 < runtime->epub.chapter_count) {
        runtime->pos.chapter++;
        runtime->pos.char_offset = 0;
    } else {
        epub_free_text(text);
        return 1;
    }

    epub_free_text(text);
    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_prev(Library *lib, ReaderRuntime *runtime, size_t page_chars) {
    size_t page_idx;

    if (runtime == NULL || page_chars == 0) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        if (runtime->pos.chapter == 0) {
            return 1;
        }
        runtime->pos.chapter--;
        runtime->pos.char_offset = 0;
        if (reader_runtime_load_pdf_page_text(runtime) != 0) {
            return -1;
        }
        if (reader_runtime_save_position(lib, runtime) != 0) {
            return -1;
        }
        return 0;
    }

    page_idx = reader_page_index(&runtime->pos, page_chars);

    if (page_idx > 0) {
        reader_set_page_offset(&runtime->pos, page_idx - 1, page_chars);
    } else if (runtime->pos.chapter > 0) {
        char *text = NULL;
        size_t len = 0;
        size_t page_count = 1;

        runtime->pos.chapter--;
        runtime->pos.char_offset = 0;
        if (reader_runtime_load_current_text(runtime, &text, &len, &page_count, page_chars) != 0) {
            return -1;
        }

        reader_set_page_offset(&runtime->pos, page_count - 1, page_chars);
        epub_free_text(text);
    } else {
        return 1;
    }

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_goto_chapter(Library *lib, ReaderRuntime *runtime, size_t chapter_idx) {
    if (runtime == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        if (chapter_idx >= runtime->pdf_page_count) {
            return -1;
        }
        runtime->pos.chapter = chapter_idx;
        runtime->pos.char_offset = 0;
        if (reader_runtime_load_pdf_page_text(runtime) != 0) {
            return -1;
        }
        if (reader_runtime_save_position(lib, runtime) != 0) {
            return -1;
        }
        return 0;
    }

    if (chapter_idx >= runtime->epub.chapter_count) {
        return -1;
    }

    runtime->pos.chapter = chapter_idx;
    runtime->pos.char_offset = 0;

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_goto_page(Library *lib,
                             ReaderRuntime *runtime,
                             size_t page_idx,
                             size_t page_chars) {
    char *text = NULL;
    size_t len = 0;
    size_t page_count = 1;

    if (runtime->doc_type == READER_DOC_PDF) {
        return reader_runtime_goto_chapter(lib, runtime, page_idx);
    }

    if (runtime == NULL || page_chars == 0) {
        return -1;
    }

    if (reader_runtime_load_current_text(runtime, &text, &len, &page_count, page_chars) != 0) {
        return -1;
    }

    if (page_idx >= page_count) {
        epub_free_text(text);
        return -1;
    }

    reader_set_page_offset(&runtime->pos, page_idx, page_chars);
    epub_free_text(text);

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_next_layout(Library *lib,
                               ReaderRuntime *runtime,
                               size_t max_lines,
                               size_t max_cols) {
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;
    size_t current_start;
    PageLayout layout;
    int rc = 0;

    if (runtime->doc_type == READER_DOC_PDF) {
        (void)max_lines;
        (void)max_cols;
        return reader_runtime_next(lib, runtime, READER_PAGE_CHARS);
    }

    if (runtime == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (reader_runtime_load_current_text(runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        return -1;
    }
    (void)page_count;

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &current_start) != 0) {
        epub_free_text(text);
        return -1;
    }

    if (pagination_layout(text,
                          text_len,
                          current_start,
                          max_lines,
                          max_cols,
                          &layout) != 0) {
        epub_free_text(text);
        return -1;
    }

    if (layout.has_more && layout.next_offset > current_start) {
        runtime->pos.char_offset = layout.next_offset;
    } else if (runtime->pos.chapter + 1 < runtime->epub.chapter_count) {
        runtime->pos.chapter++;
        runtime->pos.char_offset = 0;
    } else {
        rc = 1;
    }

    pagination_free(&layout);
    epub_free_text(text);

    if (rc == 0 && reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return rc;
}

int reader_runtime_prev_layout(Library *lib,
                               ReaderRuntime *runtime,
                               size_t max_lines,
                               size_t max_cols) {
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;
    size_t current_start;
    size_t prev_start;

    if (runtime->doc_type == READER_DOC_PDF) {
        (void)max_lines;
        (void)max_cols;
        return reader_runtime_prev(lib, runtime, READER_PAGE_CHARS);
    }

    if (runtime == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (reader_runtime_load_current_text(runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        return -1;
    }
    (void)page_count;

    if (pagination_page_start_for_offset(text,
                                         text_len,
                                         runtime->pos.char_offset,
                                         max_lines,
                                         max_cols,
                                         &current_start) != 0) {
        epub_free_text(text);
        return -1;
    }

    if (current_start > 0) {
        if (pagination_prev_page_start(text,
                                       text_len,
                                       current_start,
                                       max_lines,
                                       max_cols,
                                       &prev_start) != 0) {
            epub_free_text(text);
            return -1;
        }
        runtime->pos.char_offset = prev_start;
    } else if (runtime->pos.chapter > 0) {
        runtime->pos.chapter--;
        runtime->pos.char_offset = 0;

        epub_free_text(text);
        text = NULL;

        if (reader_runtime_load_current_text(runtime,
                                             &text,
                                             &text_len,
                                             &page_count,
                                             READER_PAGE_CHARS) != 0) {
            return -1;
        }

        if (pagination_last_page_start(text,
                                       text_len,
                                       max_lines,
                                       max_cols,
                                       &prev_start) != 0) {
            epub_free_text(text);
            return -1;
        }
        runtime->pos.char_offset = prev_start;
    } else {
        epub_free_text(text);
        return 1;
    }

    epub_free_text(text);

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_goto_page_layout(Library *lib,
                                    ReaderRuntime *runtime,
                                    size_t page_idx,
                                    size_t max_lines,
                                    size_t max_cols) {
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;
    size_t start;
    size_t total_pages;

    if (runtime->doc_type == READER_DOC_PDF) {
        (void)max_lines;
        (void)max_cols;
        return reader_runtime_goto_chapter(lib, runtime, page_idx);
    }

    if (runtime == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (reader_runtime_load_current_text(runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        return -1;
    }
    (void)page_count;

    total_pages = pagination_page_count(text, text_len, max_lines, max_cols);
    if (page_idx >= total_pages) {
        epub_free_text(text);
        return -1;
    }

    if (pagination_page_start_for_index(text,
                                        text_len,
                                        page_idx,
                                        max_lines,
                                        max_cols,
                                        &start) != 0) {
        epub_free_text(text);
        return -1;
    }

    runtime->pos.char_offset = start;
    epub_free_text(text);

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_open_link(Library *lib,
                             ReaderRuntime *runtime,
                             const char *source_chapter_path,
                             const char *href) {
    size_t chapter_idx;
    char local_cfi[CFI_MAX];
    size_t char_offset = 0;

    if (runtime == NULL || href == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        (void)lib;
        (void)source_chapter_path;
        return is_external_href(href) ? reader_runtime_open_external_link(href) : -1;
    }

    if (source_chapter_path == NULL) {
        return -1;
    }

    if (is_external_href(href)) {
        return reader_runtime_open_external_link(href);
    }

    if (epub_resolve_href_target(&runtime->epub,
                                 source_chapter_path,
                                 href,
                                 &chapter_idx,
                                 local_cfi,
                                 sizeof(local_cfi)) != 0) {
        return -1;
    }

    if (chapter_idx >= runtime->epub.chapter_count) {
        return -1;
    }

    runtime->pos.chapter = chapter_idx;
    runtime->pos.char_offset = 0;

    if (local_cfi[0] != '\0' &&
        epub_offset_from_local_cfi(runtime->book->path,
                                   runtime->epub.chapter_paths[chapter_idx],
                                   local_cfi,
                                   &char_offset) == 0) {
        runtime->pos.char_offset = char_offset;
    }

    if (clamp_position(runtime, READER_PAGE_CHARS) != 0) {
        return -1;
    }

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_open_special(Library *lib,
                                ReaderRuntime *runtime,
                                const char *kind) {
    size_t chapter_idx;

    if (runtime == NULL || kind == NULL) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        (void)lib;
        (void)kind;
        return -1;
    }

    if (epub_find_special_chapter(runtime->book->path, &runtime->epub, kind, &chapter_idx) != 0) {
        return -1;
    }

    if (chapter_idx >= runtime->epub.chapter_count) {
        return -1;
    }

    runtime->pos.chapter = chapter_idx;
    runtime->pos.char_offset = 0;

    if (clamp_position(runtime, READER_PAGE_CHARS) != 0) {
        return -1;
    }

    if (reader_runtime_save_position(lib, runtime) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_collect_links(const Library *lib,
                                 const ReaderRuntime *runtime,
                                 EpubLink *links_out,
                                 size_t max_links,
                                 size_t *count_out) {
    size_t base_count = 0;
    size_t extra_count = 0;

    if (count_out != NULL) {
        *count_out = 0;
    }

    if (runtime == NULL || count_out == NULL || links_out == NULL || max_links == 0) {
        return -1;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        *count_out = 0;
        return 0;
    }

    if (runtime->book == NULL) {
        return -1;
    }

    if (runtime->pos.chapter >= runtime->epub.chapter_count) {
        return -1;
    }

    if (epub_extract_links(runtime->book->path,
                           runtime->epub.chapter_paths[runtime->pos.chapter],
                           links_out,
                           max_links,
                           &base_count) != 0) {
        return -1;
    }

    *count_out = base_count;
    if (lib != NULL && base_count < max_links) {
        AutoLinkRecord extra[MAX_AUTO_LINKS];
        size_t i;
        if (library_collect_auto_links(lib,
                                       runtime->book->id,
                                       runtime->epub.chapter_paths[runtime->pos.chapter],
                                       extra,
                                       sizeof(extra) / sizeof(extra[0]),
                                       &extra_count) == 0) {
            for (i = 0; i < extra_count && *count_out < max_links; ++i) {
                size_t j;
                int dup = 0;
                for (j = 0; j < *count_out; ++j) {
                    if (strcmp(links_out[j].href, extra[i].href) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                copy_safe(links_out[*count_out].href, sizeof(links_out[*count_out].href), extra[i].href);
                copy_safe(links_out[*count_out].label, sizeof(links_out[*count_out].label), extra[i].label);
                (*count_out)++;
            }
        }
    }

    return 0;
}

int reader_runtime_collect_images(const ReaderRuntime *runtime,
                                  EpubImage *images_out,
                                  size_t max_images,
                                  size_t *count_out) {
    if (runtime != NULL && runtime->doc_type == READER_DOC_PDF) {
        if (count_out != NULL) {
            *count_out = 0;
        }
        return 0;
    }

    if (runtime == NULL || runtime->book == NULL || count_out == NULL || images_out == NULL ||
        max_images == 0) {
        return -1;
    }

    if (runtime->pos.chapter >= runtime->epub.chapter_count) {
        return -1;
    }

    return epub_extract_images(runtime->book->path,
                               runtime->epub.chapter_paths[runtime->pos.chapter],
                               images_out,
                               max_images,
                               count_out);
}

int reader_runtime_read_image_bytes(const ReaderRuntime *runtime,
                                    const char *image_path,
                                    unsigned char **data_out,
                                    size_t *size_out) {
    if (runtime != NULL && runtime->doc_type == READER_DOC_PDF) {
        (void)image_path;
        if (data_out != NULL) {
            *data_out = NULL;
        }
        if (size_out != NULL) {
            *size_out = 0;
        }
        return -1;
    }

    if (runtime == NULL || runtime->book == NULL || image_path == NULL || data_out == NULL) {
        return -1;
    }

    return epub_read_asset_bytes(runtime->book->path, image_path, data_out, size_out);
}

int reader_runtime_add_bookmark(Library *lib, const ReaderRuntime *runtime, const char *name) {
    char cfi[CFI_MAX];

    if (lib == NULL || runtime == NULL || runtime->book == NULL || name == NULL) {
        return -1;
    }

    build_package_cfi(runtime, &runtime->pos, cfi, sizeof(cfi));
    if (library_add_bookmark(lib, runtime->book->id, name, cfi) != 0) {
        return -1;
    }

    if (library_save(lib) != 0) {
        return -1;
    }

    return 0;
}

int reader_runtime_jump_bookmark(Library *lib, ReaderRuntime *runtime, const char *name) {
    size_t i;
    ReaderPosition pos;

    if (runtime == NULL || runtime->book == NULL || name == NULL) {
        return -1;
    }

    for (i = 0; i < runtime->book->bookmark_count; ++i) {
        if (strcmp(runtime->book->bookmarks[i].name, name) == 0) {
            if (parse_saved_position(runtime, runtime->book->bookmarks[i].cfi, &pos) != 0) {
                return -1;
            }

            if (pos.chapter >= runtime->epub.chapter_count) {
                if (runtime->doc_type == READER_DOC_PDF && pos.chapter < runtime->pdf_page_count) {
                    /* allow PDF page bookmarks */
                } else {
                    return -1;
                }
            }

            runtime->pos = pos;
            if (runtime->doc_type == READER_DOC_PDF) {
                runtime->pos.char_offset = 0;
                if (reader_runtime_load_pdf_page_text(runtime) != 0) {
                    return -1;
                }
            }
            if (clamp_position(runtime, READER_PAGE_CHARS) != 0) {
                return -1;
            }

            if (reader_runtime_save_position(lib, runtime) != 0) {
                return -1;
            }
            return 0;
        }
    }

    return -1;
}

size_t reader_runtime_doc_page_count(const ReaderRuntime *runtime) {
    if (runtime == NULL) {
        return 0;
    }

    if (runtime->doc_type == READER_DOC_PDF) {
        return runtime->pdf_page_count;
    }

    return runtime->epub.chapter_count;
}
