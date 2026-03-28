#include "library_actions.h"

#include "epub.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

    if (epub_load(epub_path, &epub) != 0) {
        return -1;
    }

    if (epub.chapter_count == 0) {
        return -1;
    }

    build_book_id(epub.identifier, epub_path, book_id);
    add_result = library_add_book(lib, book_id, epub_path, epub.title, epub.author);

    if (add_result == 1) {
        *out_already_exists = 1;
        book = library_find_by_path(lib, epub_path);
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
