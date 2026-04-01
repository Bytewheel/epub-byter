#include "library_actions.h"

#include "bytewheel_convert_lib.h"

#include "epub.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#if !defined(_WIN32)
#include <strings.h>
#endif

#if defined(_WIN32)
#define CASECMP _stricmp
#else
#define CASECMP strcasecmp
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

static int contains_ci(const char *s, const char *needle) {
    size_t i;
    size_t j;
    size_t slen;
    size_t nlen;

    if (s == NULL || needle == NULL) {
        return 0;
    }

    slen = strlen(s);
    nlen = strlen(needle);
    if (nlen == 0 || nlen > slen) {
        return 0;
    }

    for (i = 0; i + nlen <= slen; ++i) {
        for (j = 0; j < nlen; ++j) {
            if (tolower((unsigned char)s[i + j]) != tolower((unsigned char)needle[j])) {
                break;
            }
        }
        if (j == nlen) {
            return 1;
        }
    }

    return 0;
}

static void trim_spaces_inplace(char *s) {
    size_t start;
    size_t end;

    if (s == NULL) {
        return;
    }

    start = 0;
    while (s[start] != '\0' && isspace((unsigned char)s[start])) {
        start++;
    }

    end = strlen(s);
    while (end > start && isspace((unsigned char)s[end - 1])) {
        end--;
    }

    if (start > 0) {
        memmove(s, s + start, end - start);
    }
    s[end - start] = '\0';
}

static void collapse_spaces_inplace(char *s) {
    size_t i;
    size_t o;
    int last_space = 0;

    if (s == NULL) {
        return;
    }

    for (i = 0, o = 0; s[i] != '\0'; ++i) {
        if (isspace((unsigned char)s[i])) {
            if (!last_space && o > 0) {
                s[o++] = ' ';
            }
            last_space = 1;
            continue;
        }
        s[o++] = s[i];
        last_space = 0;
    }
    s[o] = '\0';
}

static int mostly_digits_or_punct(const char *s) {
    size_t i;
    size_t alpha = 0;

    if (s == NULL || s[0] == '\0') {
        return 1;
    }

    for (i = 0; s[i] != '\0'; ++i) {
        if (isalpha((unsigned char)s[i])) {
            alpha++;
        }
    }

    return alpha < 2;
}

static void clean_candidate_line(char *line) {
    size_t pos = 0;

    if (line == NULL) {
        return;
    }

    trim_spaces_inplace(line);
    collapse_spaces_inplace(line);

    while (line[pos] != '\0' && (line[pos] == '#' || line[pos] == '*' || line[pos] == '>' || line[pos] == '-')) {
        pos++;
    }
    while (line[pos] != '\0' && isspace((unsigned char)line[pos])) {
        pos++;
    }

    if (pos > 0) {
        memmove(line, line + pos, strlen(line + pos) + 1);
    }

    trim_spaces_inplace(line);
    collapse_spaces_inplace(line);
}

static int extract_first_title_line(const char *text, char *out, size_t out_size) {
    const char *p;

    if (out == NULL || out_size == 0) {
        return -1;
    }
    out[0] = '\0';

    if (text == NULL) {
        return -1;
    }

    p = text;
    while (*p != '\0') {
        const char *line_start = p;
        const char *line_end;
        char line[EPUB_LINK_LABEL_MAX];
        size_t n;

        while (*p != '\0' && *p != '\n' && *p != '\r') {
            p++;
        }
        line_end = p;

        n = (size_t)(line_end - line_start);
        if (n >= sizeof(line)) {
            n = sizeof(line) - 1;
        }
        memcpy(line, line_start, n);
        line[n] = '\0';

        clean_candidate_line(line);
        if (line[0] != '\0' && strlen(line) >= 4 && !mostly_digits_or_punct(line)) {
            strncpy(out, line, out_size - 1);
            out[out_size - 1] = '\0';
            return 0;
        }

        while (*p == '\n' || *p == '\r') {
            p++;
        }
    }

    return -1;
}

static int chapter_title_match_score(const char *source_line, const char *target_title) {
    char work[EPUB_LINK_LABEL_MAX];
    char *tok;
    int score = 0;

    if (source_line == NULL || target_title == NULL || source_line[0] == '\0' || target_title[0] == '\0') {
        return 0;
    }

    if (contains_ci(source_line, target_title) || contains_ci(target_title, source_line)) {
        return 100;
    }

    strncpy(work, source_line, sizeof(work) - 1);
    work[sizeof(work) - 1] = '\0';
    tok = strtok(work, " ");
    while (tok != NULL) {
        size_t len = strlen(tok);
        if (len >= 4 && contains_ci(target_title, tok)) {
            score += 16;
        } else if (len >= 3 && contains_ci(target_title, tok)) {
            score += 9;
        }
        tok = strtok(NULL, " ");
    }

    return score;
}

int library_expand_user_path(const char *raw_path, char *expanded_out, size_t expanded_out_size) {
    if (raw_path == NULL || expanded_out == NULL || expanded_out_size == 0) {
        return -1;
    }

    if (raw_path[0] == '~' && (raw_path[1] == '/' || raw_path[1] == '\\' || raw_path[1] == '\0')) {
        const char *home = NULL;
#if defined(_WIN32)
        home = getenv("USERPROFILE");
#else
        home = getenv("HOME");
#endif
        if (home != NULL && home[0] != '\0') {
            if (snprintf(expanded_out, expanded_out_size, "%s%s", home, raw_path + 1) < 0) {
                return -1;
            }
            return 0;
        }
    }

    strncpy(expanded_out, raw_path, expanded_out_size - 1);
    expanded_out[expanded_out_size - 1] = '\0';
    return 0;
}

int library_generate_navigation_auto_links(Library *lib,
                                           const BookRecord *book,
                                           const EpubBook *epub,
                                           size_t source_chapter_idx,
                                           const char *kind,
                                           size_t *added_count_out) {
    char *source_text = NULL;
    char target_titles[MAX_CHAPTERS][EPUB_LINK_LABEL_MAX];
    int linked_targets[MAX_CHAPTERS];
    EpubLink existing[EPUB_MAX_LINKS];
    size_t existing_count = 0;
    size_t i;
    size_t added = 0;
    const char *source_chapter_path;

    if (added_count_out != NULL) {
        *added_count_out = 0;
    }

    if (lib == NULL || book == NULL || epub == NULL || kind == NULL || source_chapter_idx >= epub->chapter_count) {
        return -1;
    }

    source_chapter_path = epub->chapter_paths[source_chapter_idx];
    memset(linked_targets, 0, sizeof(linked_targets));
    for (i = 0; i < epub->chapter_count; ++i) {
        target_titles[i][0] = '\0';
    }

    if (epub_extract_links(book->path,
                           source_chapter_path,
                           existing,
                           sizeof(existing) / sizeof(existing[0]),
                           &existing_count) == 0) {
        for (i = 0; i < existing_count; ++i) {
            size_t target_idx;
            char local_cfi[CFI_MAX];
            if (epub_resolve_href_target(epub,
                                         source_chapter_path,
                                         existing[i].href,
                                         &target_idx,
                                         local_cfi,
                                         sizeof(local_cfi)) == 0 &&
                target_idx < epub->chapter_count) {
                linked_targets[target_idx] = 1;
            }
        }
    }

    for (i = 0; i < epub->chapter_count; ++i) {
        char *chapter_text = NULL;
        if (epub_read_chapter_text(book->path, epub->chapter_paths[i], &chapter_text) == 0 && chapter_text != NULL) {
            (void)extract_first_title_line(chapter_text, target_titles[i], sizeof(target_titles[i]));
            epub_free_text(chapter_text);
        }
        if (target_titles[i][0] == '\0') {
            strncpy(target_titles[i], epub->chapter_paths[i], sizeof(target_titles[i]) - 1);
            target_titles[i][sizeof(target_titles[i]) - 1] = '\0';
        }
    }

    if (epub_read_chapter_text(book->path, source_chapter_path, &source_text) != 0 || source_text == NULL) {
        return -1;
    }

    {
        const char *p = source_text;
        while (*p != '\0') {
            const char *line_start = p;
            const char *line_end;
            char line[EPUB_LINK_LABEL_MAX];
            size_t n;
            int best_score = 0;
            size_t best_idx = (size_t)-1;

            while (*p != '\0' && *p != '\n' && *p != '\r') {
                p++;
            }
            line_end = p;

            n = (size_t)(line_end - line_start);
            if (n >= sizeof(line)) {
                n = sizeof(line) - 1;
            }
            memcpy(line, line_start, n);
            line[n] = '\0';

            clean_candidate_line(line);
            if (line[0] != '\0' && strlen(line) >= 4 && !mostly_digits_or_punct(line)) {
                size_t t;
                for (t = 0; t < epub->chapter_count; ++t) {
                    int score;
                    if (t == source_chapter_idx || linked_targets[t]) {
                        continue;
                    }

                    score = chapter_title_match_score(line, target_titles[t]);
                    if (score > best_score) {
                        best_score = score;
                        best_idx = t;
                    }
                }

                if (best_idx != (size_t)-1) {
                    int threshold = CASECMP(kind, "index") == 0 ? 18 : 24;
                    if (best_score >= threshold) {
                        char href[PATH_MAX_LEN];
                        snprintf(href, sizeof(href), "/%s", epub->chapter_paths[best_idx]);
                        if (library_add_auto_link(lib,
                                                  book->id,
                                                  source_chapter_path,
                                                  line,
                                                  href) == 0) {
                            linked_targets[best_idx] = 1;
                            added++;
                        }
                    }
                }
            }

            while (*p == '\n' || *p == '\r') {
                p++;
            }
        }
    }

    epub_free_text(source_text);

    if (added > 0) {
        (void)library_save(lib);
    }
    if (added_count_out != NULL) {
        *added_count_out = added;
    }
    return 0;
}

static uint64_t fnv1a_hash_bytes(uint64_t hash, const unsigned char *data, size_t len) {
    size_t i;

    for (i = 0; i < len; ++i) {
        hash ^= (uint64_t)data[i];
        hash *= UINT64_C(1099511628211);
    }

    return hash;
}

static void quote_shell_arg(const char *in, char *out, size_t out_size) {
    size_t i;
    size_t o = 0;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (in == NULL) {
        return;
    }

    if (o + 1 < out_size) {
        out[o++] = '\'';
    }

    for (i = 0; in[i] != '\0' && o + 5 < out_size; ++i) {
        if (in[i] == '\'') {
            out[o++] = '\'';
            out[o++] = '\\';
            out[o++] = '\'';
            out[o++] = '\'';
        } else {
            out[o++] = in[i];
        }
    }

    if (o + 1 < out_size) {
        out[o++] = '\'';
    }
    out[o] = '\0';
}

static void canonicalize_path_if_possible(char *path) {
#if !defined(_WIN32)
    char resolved[PATH_MAX_LEN];

    if (path == NULL || path[0] == '\0') {
        return;
    }

    if (realpath(path, resolved) != NULL) {
        strncpy(path, resolved, PATH_MAX_LEN - 1);
        path[PATH_MAX_LEN - 1] = '\0';
    }
#else
    (void)path;
#endif
}

static int run_converter_mode(const char *mode,
                              const char *input_path,
                              const char *output_path) {
    char mode_q[64];
    char in_q[PATH_MAX_LEN * 2];
    char out_q[PATH_MAX_LEN * 2];
    char bin_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 8];
    char converter_path[PATH_MAX_LEN];

    if (mode == NULL || input_path == NULL || output_path == NULL) {
        return -1;
    }

    converter_path[0] = '\0';
#if !defined(_WIN32)
    {
        char exe_path[PATH_MAX_LEN];
        ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
        if (n > 0) {
            char *slash;
            exe_path[n] = '\0';
            slash = strrchr(exe_path, '/');
            if (slash != NULL) {
                *slash = '\0';
                if (snprintf(converter_path,
                             sizeof(converter_path),
                             "%s/bytewheel_convert",
                             exe_path) > 0 &&
                    access(converter_path, X_OK) == 0) {
                    /* found sibling converter */
                } else {
                    converter_path[0] = '\0';
                }
            }
        }

        if (converter_path[0] == '\0' && access("./bytewheel_convert", X_OK) == 0) {
            copy_safe(converter_path, sizeof(converter_path), "./bytewheel_convert");
        }
    }
#endif

    if (converter_path[0] == '\0') {
        copy_safe(converter_path, sizeof(converter_path), "bytewheel_convert");
    }

    quote_shell_arg(converter_path, bin_q, sizeof(bin_q));
    quote_shell_arg(mode, mode_q, sizeof(mode_q));
    quote_shell_arg(input_path, in_q, sizeof(in_q));
    quote_shell_arg(output_path, out_q, sizeof(out_q));

    snprintf(cmd,
             sizeof(cmd),
             "%s %s %s %s",
             bin_q,
             mode_q,
             in_q,
             out_q);
    return system(cmd) == 0 ? 0 : -1;
}

static void build_book_id(const char *identifier, const char *path, char out_id[41]) {
    uint64_t hash = UINT64_C(1469598103934665603);

    if (identifier != NULL) {
        hash = fnv1a_hash_bytes(hash,
                                (const unsigned char *)identifier,
                                strlen(identifier));
    }

    hash = fnv1a_hash_bytes(hash, (const unsigned char *)"|", 1);

    if (path != NULL) {
        hash = fnv1a_hash_bytes(hash, (const unsigned char *)path, strlen(path));
    }

    snprintf(out_id, 41, "%016" PRIx64, hash);
}

static int compute_file_signature(const char *path, char out_sig[41]) {
    FILE *f;
    unsigned char buf[8192];
    size_t n;
    uint64_t hash = UINT64_C(1469598103934665603);

    if (path == NULL || out_sig == NULL) {
        return -1;
    }

    f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }

    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        hash = fnv1a_hash_bytes(hash, buf, n);
    }

    fclose(f);
    snprintf(out_sig, 41, "%016" PRIx64, hash);
    return 0;
}

static BookRecord *find_duplicate_by_signature(Library *lib,
                                               const char *candidate_sig,
                                               int *changed_out) {
    size_t i;

    if (changed_out != NULL) {
        *changed_out = 0;
    }

    if (lib == NULL || candidate_sig == NULL || candidate_sig[0] == '\0') {
        return NULL;
    }

    for (i = 0; i < lib->count; ++i) {
        BookRecord *book = &lib->books[i];

        if (book->source_sig[0] == '\0') {
            const char *sig_path = book->source_path[0] != '\0' ? book->source_path : book->path;
            char sig[41];

            if (sig_path[0] != '\0' && compute_file_signature(sig_path, sig) == 0) {
                copy_safe(book->source_sig, sizeof(book->source_sig), sig);
                if (book->source_path[0] == '\0') {
                    copy_safe(book->source_path, sizeof(book->source_path), sig_path);
                }
                if (changed_out != NULL) {
                    *changed_out = 1;
                }
            }
        }

        if (book->source_sig[0] != '\0' && strcmp(book->source_sig, candidate_sig) == 0) {
            return book;
        }
    }

    return NULL;
}

static int has_pdf_ext(const char *path) {
    const char *dot;

    if (path == NULL) {
        return 0;
    }

    dot = strrchr(path, '.');
    if (dot == NULL) {
        return 0;
    }

    return CASECMP(dot, ".pdf") == 0;
}

static int file_exists_readable(const char *path) {
    FILE *f;

    if (path == NULL || path[0] == '\0') {
        return 0;
    }

    f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }

    fclose(f);
    return 1;
}

static int convert_pdf_to_epub_path(const char *pdf_path, char *epub_out, size_t epub_out_size) {
    const char *dot;
    size_t base_len;

    if (pdf_path == NULL || epub_out == NULL || epub_out_size == 0) {
        return -1;
    }

    dot = strrchr(pdf_path, '.');
    base_len = dot != NULL ? (size_t)(dot - pdf_path) : strlen(pdf_path);
    if (base_len + 6 >= epub_out_size) {
        return -1;
    }

    memcpy(epub_out, pdf_path, base_len);
    epub_out[base_len] = '\0';
    strcat(epub_out, ".epub");

    if (run_converter_mode("pdf2epub", pdf_path, epub_out) != 0) {
        if (bw_convert_pdf_to_epub(pdf_path, epub_out, BW_CONVERT_BACKEND_AUTO, NULL) != 0) {
            return -1;
        }
    }

    return 0;
}

int library_extract_pdf_metadata(const char *pdf_path,
                                 char *title_out,
                                 size_t title_out_size,
                                 char *author_out,
                                 size_t author_out_size) {
    if (pdf_path == NULL || title_out == NULL || title_out_size == 0 || author_out == NULL || author_out_size == 0) {
        return -1;
    }

    return bw_detect_pdf_metadata(pdf_path,
                                  title_out,
                                  title_out_size,
                                  author_out,
                                  author_out_size);
}

BookRecord *library_select_book(Library *lib, const char *selector) {
    if (lib == NULL || selector == NULL || selector[0] == '\0') {
        return NULL;
    }

    if (is_integer_string(selector)) {
        unsigned long idx = strtoul(selector, NULL, 10);
        if (idx >= 1 && idx <= lib->count) {
            return &lib->books[idx - 1];
        }
        return NULL;
    }

    return library_find_by_id(lib, selector);
}

int library_add_epub_path(Library *lib,
                          const char *epub_path,
                          BookRecord **out_book,
                          size_t *out_chapter_count,
                          int *out_already_exists) {
    EpubBook epub;
    char expanded_path[PATH_MAX_LEN];
    char source_path[PATH_MAX_LEN];
    char source_sig[41];
    char book_id[41];
    int add_result;
    BookRecord *book;
    int changed = 0;

    if (lib == NULL || epub_path == NULL || out_book == NULL || out_chapter_count == NULL ||
        out_already_exists == NULL) {
        return -1;
    }

    *out_book = NULL;
    *out_chapter_count = 0;
    *out_already_exists = 0;
    source_sig[0] = '\0';

    if (library_expand_user_path(epub_path, expanded_path, sizeof(expanded_path)) != 0) {
        return -1;
    }

    strncpy(source_path, expanded_path, sizeof(source_path) - 1);
    source_path[sizeof(source_path) - 1] = '\0';
    canonicalize_path_if_possible(source_path);

    strncpy(expanded_path, source_path, sizeof(expanded_path) - 1);
    expanded_path[sizeof(expanded_path) - 1] = '\0';

    if (has_pdf_ext(expanded_path)) {
        char converted[PATH_MAX_LEN];
        BookRecord *existing_epub;
        const char *dot;
        size_t base_len;

        dot = strrchr(source_path, '.');
        base_len = dot != NULL ? (size_t)(dot - source_path) : strlen(source_path);
        if (base_len + 6 < sizeof(converted)) {
            memcpy(converted, source_path, base_len);
            converted[base_len] = '\0';
            strcat(converted, ".epub");
            canonicalize_path_if_possible(converted);

            if (file_exists_readable(converted)) {
                strncpy(expanded_path, converted, sizeof(expanded_path) - 1);
                expanded_path[sizeof(expanded_path) - 1] = '\0';
            }

            existing_epub = library_find_by_path(lib, converted);
            if (existing_epub != NULL) {
                *out_already_exists = 1;
                *out_book = existing_epub;
                return 0;
            }
        }

        if (has_pdf_ext(expanded_path)) {
            if (convert_pdf_to_epub_path(source_path, converted, sizeof(converted)) != 0) {
                return -1;
            }
            strncpy(expanded_path, converted, sizeof(expanded_path) - 1);
            expanded_path[sizeof(expanded_path) - 1] = '\0';
            canonicalize_path_if_possible(expanded_path);
        }
    }

    if (compute_file_signature(source_path, source_sig) != 0) {
        source_sig[0] = '\0';
    }

    book = library_find_by_source_path(lib, source_path);
    if (book == NULL && source_sig[0] != '\0') {
        book = library_find_by_source_sig(lib, source_sig);
    }
    if (book == NULL && source_sig[0] != '\0') {
        book = find_duplicate_by_signature(lib, source_sig, &changed);
    }

    if (changed) {
        (void)library_save(lib);
    }

    if (book == NULL) {
        book = library_find_by_path(lib, expanded_path);
    }

    if (book != NULL) {
        *out_already_exists = 1;
        *out_book = book;
        return 0;
    }

    if (epub_load(expanded_path, &epub) != 0) {
        return -1;
    }

    if (epub.chapter_count == 0) {
        return -1;
    }

    build_book_id(epub.identifier, expanded_path, book_id);
    add_result = library_add_book_ex(lib,
                                     book_id,
                                     expanded_path,
                                     epub.title,
                                     epub.author,
                                     source_path,
                                     source_sig);

    if (add_result == 1) {
        *out_already_exists = 1;
        book = library_find_by_path(lib, expanded_path);
        if (book == NULL) {
            book = library_find_by_source_path(lib, source_path);
        }
        if (book == NULL && source_sig[0] != '\0') {
            book = library_find_by_source_sig(lib, source_sig);
        }
        if (book == NULL) {
            book = library_find_by_id(lib, book_id);
        }

        *out_book = book;
        return 0;
    }

    if (add_result != 0) {
        return -1;
    }

    if (library_save(lib) != 0) {
        return -1;
    }

    book = library_find_by_id(lib, book_id);
    *out_book = book;
    *out_chapter_count = epub.chapter_count;
    return 0;
}

int library_remove_book_selector(Library *lib,
                                 const char *selector,
                                 BookRecord *removed_out) {
    BookRecord *book;
    char removed_id[41];
    size_t index;

    if (lib == NULL || selector == NULL || selector[0] == '\0') {
        return -1;
    }

    book = library_select_book(lib, selector);
    if (book == NULL) {
        return -1;
    }

    index = (size_t)(book - lib->books);
    if (index >= lib->count) {
        return -1;
    }

    if (removed_out != NULL) {
        *removed_out = lib->books[index];
    }
    strncpy(removed_id, lib->books[index].id, sizeof(removed_id) - 1);
    removed_id[sizeof(removed_id) - 1] = '\0';

    if (library_remove_book(lib, index) != 0) {
        return -1;
    }

    {
        size_t i = 0;
        size_t o = 0;
        while (i < lib->auto_link_count) {
            if (strcmp(lib->auto_links[i].book_id, removed_id) != 0) {
                if (o != i) {
                    lib->auto_links[o] = lib->auto_links[i];
                }
                o++;
            }
            i++;
        }
        while (o < lib->auto_link_count) {
            memset(&lib->auto_links[o], 0, sizeof(lib->auto_links[o]));
            o++;
        }
        lib->auto_link_count = o;
    }

    if (library_save(lib) != 0) {
        return -1;
    }

    return 0;
}

int library_convert_epub_to_pdf(const char *input_path,
                                const char *output_path) {
    char in_exp[PATH_MAX_LEN];
    char out_exp[PATH_MAX_LEN];
    BwConvertBackend used = BW_CONVERT_BACKEND_AUTO;

    if (input_path == NULL || output_path == NULL) {
        return -1;
    }

    if (library_expand_user_path(input_path, in_exp, sizeof(in_exp)) != 0 ||
        library_expand_user_path(output_path, out_exp, sizeof(out_exp)) != 0) {
        return -1;
    }

    canonicalize_path_if_possible(in_exp);
    if (bw_convert_epub_to_pdf(in_exp, out_exp, BW_CONVERT_BACKEND_AUTO, &used) == 0) {
        return 0;
    }
    return run_converter_mode("epub2pdf", in_exp, out_exp);
}

int library_convert_pdf_to_epub(const char *input_path,
                                const char *output_path) {
    char in_exp[PATH_MAX_LEN];
    char out_exp[PATH_MAX_LEN];
    BwPdfToEpubInfo info;

    if (input_path == NULL || output_path == NULL) {
        return -1;
    }

    if (library_expand_user_path(input_path, in_exp, sizeof(in_exp)) != 0 ||
        library_expand_user_path(output_path, out_exp, sizeof(out_exp)) != 0) {
        return -1;
    }

    canonicalize_path_if_possible(in_exp);
    memset(&info, 0, sizeof(info));
    if (bw_convert_pdf_to_epub(in_exp, out_exp, BW_CONVERT_BACKEND_AUTO, &info) == 0) {
        return 0;
    }
    return run_converter_mode("pdf2epub", in_exp, out_exp);
}
