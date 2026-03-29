#include "library_actions.h"

#include "epub.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <strings.h>
#endif

#if defined(_WIN32)
#define CASECMP _stricmp
#else
#define CASECMP strcasecmp
#endif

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
    char book_id[41];
    int add_result;
    BookRecord *book;

    if (lib == NULL || epub_path == NULL || out_book == NULL || out_chapter_count == NULL ||
        out_already_exists == NULL) {
        return -1;
    }

    *out_book = NULL;
    *out_chapter_count = 0;
    *out_already_exists = 0;

    if (library_expand_user_path(epub_path, expanded_path, sizeof(expanded_path)) != 0) {
        return -1;
    }

    if (epub_load(expanded_path, &epub) != 0) {
        return -1;
    }

    if (epub.chapter_count == 0) {
        return -1;
    }

    build_book_id(epub.identifier, expanded_path, book_id);
    add_result = library_add_book(lib, book_id, expanded_path, epub.title, epub.author);

    if (add_result == 1) {
        *out_already_exists = 1;
        book = library_find_by_path(lib, expanded_path);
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
