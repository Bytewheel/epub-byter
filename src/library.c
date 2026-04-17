#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 8192
#define FIELD_MAX_LEN 2048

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

static void trim_trailing_newlines(char *s) {
    size_t len;

    if (s == NULL) {
        return;
    }

    len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[len - 1] = '\0';
        len--;
    }
}

static int write_escaped(FILE *f, const char *s) {
    const char *p;

    if (f == NULL || s == NULL) {
        return -1;
    }

    for (p = s; *p != '\0'; ++p) {
        if (*p == '\\') {
            if (fputs("\\\\", f) == EOF) {
                return -1;
            }
        } else if (*p == '|') {
            if (fputs("\\|", f) == EOF) {
                return -1;
            }
        } else if (*p == '\n') {
            if (fputs("\\n", f) == EOF) {
                return -1;
            }
        } else if (*p == '\r') {
            if (fputs("\\r", f) == EOF) {
                return -1;
            }
        } else {
            if (fputc(*p, f) == EOF) {
                return -1;
            }
        }
    }

    return 0;
}

static size_t split_escaped_line(const char *line, char fields[][FIELD_MAX_LEN], size_t max_fields) {
    size_t field_idx = 0;
    size_t out_pos = 0;
    size_t i;
    size_t line_len;

    if (line == NULL || max_fields == 0) {
        return 0;
    }

    line_len = strlen(line);
    fields[0][0] = '\0';

    for (i = 0; i < line_len; ++i) {
        char c = line[i];

        if (c == '|' && field_idx + 1 < max_fields) {
            fields[field_idx][out_pos] = '\0';
            field_idx++;
            out_pos = 0;
            fields[field_idx][0] = '\0';
            continue;
        }

        if (c == '\\' && i + 1 < line_len) {
            i++;
            c = line[i];
            if (c == 'n') {
                c = '\n';
            } else if (c == 'r') {
                c = '\r';
            } else if (c == '|') {
                c = '|';
            } else if (c == '\\') {
                c = '\\';
            }
        }

        if (out_pos + 1 < FIELD_MAX_LEN) {
            fields[field_idx][out_pos++] = c;
            fields[field_idx][out_pos] = '\0';
        }
    }

    fields[field_idx][out_pos] = '\0';
    return field_idx + 1;
}

int library_init(Library *lib, const char *db_path) {
    if (lib == NULL || db_path == NULL) {
        return -1;
    }

    memset(lib, 0, sizeof(*lib));
    copy_safe(lib->db_path, sizeof(lib->db_path), db_path);
    return 0;
}

BookRecord *library_find_by_id(Library *lib, const char *id) {
    size_t i;

    if (lib == NULL || id == NULL) {
        return NULL;
    }

    for (i = 0; i < lib->count; ++i) {
        if (strcmp(lib->books[i].id, id) == 0) {
            return &lib->books[i];
        }
    }

    return NULL;
}

BookRecord *library_find_by_path(Library *lib, const char *path) {
    size_t i;

    if (lib == NULL || path == NULL) {
        return NULL;
    }

    for (i = 0; i < lib->count; ++i) {
        if (strcmp(lib->books[i].path, path) == 0) {
            return &lib->books[i];
        }
    }

    return NULL;
}

BookRecord *library_find_by_source_path(Library *lib, const char *source_path) {
    size_t i;

    if (lib == NULL || source_path == NULL || source_path[0] == '\0') {
        return NULL;
    }

    for (i = 0; i < lib->count; ++i) {
        if (strcmp(lib->books[i].source_path, source_path) == 0) {
            return &lib->books[i];
        }
    }

    return NULL;
}

BookRecord *library_find_by_source_sig(Library *lib, const char *source_sig) {
    size_t i;

    if (lib == NULL || source_sig == NULL || source_sig[0] == '\0') {
        return NULL;
    }

    for (i = 0; i < lib->count; ++i) {
        if (strcmp(lib->books[i].source_sig, source_sig) == 0) {
            return &lib->books[i];
        }
    }

    return NULL;
}

int library_add_book_ex(Library *lib,
                        const char *id,
                        const char *path,
                        const char *title,
                        const char *author,
                        const char *source_path,
                        const char *source_sig) {
    BookRecord *book;

    if (lib == NULL || id == NULL || path == NULL || title == NULL || author == NULL) {
        return -1;
    }

    if (library_find_by_id(lib, id) != NULL || library_find_by_path(lib, path) != NULL) {
        return 1;
    }

    if (source_path != NULL && source_path[0] != '\0' && library_find_by_source_path(lib, source_path) != NULL) {
        return 1;
    }

    if (source_sig != NULL && source_sig[0] != '\0' && library_find_by_source_sig(lib, source_sig) != NULL) {
        return 1;
    }

    if (lib->count >= MAX_BOOKS) {
        return -1;
    }

    book = &lib->books[lib->count];
    memset(book, 0, sizeof(*book));
    copy_safe(book->id, sizeof(book->id), id);
    copy_safe(book->path, sizeof(book->path), path);
    copy_safe(book->title, sizeof(book->title), title);
    copy_safe(book->author, sizeof(book->author), author);
    copy_safe(book->last_cfi, sizeof(book->last_cfi), "chapter:0");
    if (source_path != NULL) {
        copy_safe(book->source_path, sizeof(book->source_path), source_path);
    }
    if (source_sig != NULL) {
        copy_safe(book->source_sig, sizeof(book->source_sig), source_sig);
    }

    lib->count++;
    return 0;
}

int library_add_book(Library *lib,
                     const char *id,
                     const char *path,
                     const char *title,
                     const char *author) {
    return library_add_book_ex(lib, id, path, title, author, NULL, NULL);
}

int library_remove_book(Library *lib, size_t index) {
    size_t i;

    if (lib == NULL || index >= lib->count) {
        return -1;
    }

    for (i = index; i + 1 < lib->count; ++i) {
        lib->books[i] = lib->books[i + 1];
    }

    memset(&lib->books[lib->count - 1], 0, sizeof(lib->books[lib->count - 1]));
    lib->count--;
    return 0;
}

int library_set_last_cfi(Library *lib, const char *book_id, const char *cfi) {
    BookRecord *book;

    if (lib == NULL || book_id == NULL || cfi == NULL) {
        return -1;
    }

    book = library_find_by_id(lib, book_id);
    if (book == NULL) {
        return -1;
    }

    copy_safe(book->last_cfi, sizeof(book->last_cfi), cfi);
    return 0;
}

int library_add_bookmark(Library *lib,
                         const char *book_id,
                         const char *bookmark_name,
                         const char *cfi) {
    BookRecord *book;
    size_t i;

    if (lib == NULL || book_id == NULL || bookmark_name == NULL || cfi == NULL) {
        return -1;
    }

    book = library_find_by_id(lib, book_id);
    if (book == NULL) {
        return -1;
    }

    for (i = 0; i < book->bookmark_count; ++i) {
        if (strcmp(book->bookmarks[i].name, bookmark_name) == 0) {
            copy_safe(book->bookmarks[i].cfi, sizeof(book->bookmarks[i].cfi), cfi);
            return 0;
        }
    }

    if (book->bookmark_count >= MAX_BOOKMARKS) {
        return -2;
    }

    copy_safe(book->bookmarks[book->bookmark_count].name,
              sizeof(book->bookmarks[book->bookmark_count].name),
              bookmark_name);
    copy_safe(book->bookmarks[book->bookmark_count].cfi,
              sizeof(book->bookmarks[book->bookmark_count].cfi),
              cfi);
    book->bookmark_count++;
    return 0;
}

int library_add_auto_link(Library *lib,
                          const char *book_id,
                          const char *source_chapter,
                          const char *label,
                          const char *href) {
    size_t i;

    if (lib == NULL || book_id == NULL || source_chapter == NULL || href == NULL || href[0] == '\0') {
        return -1;
    }

    for (i = 0; i < lib->auto_link_count; ++i) {
        AutoLinkRecord *rec = &lib->auto_links[i];
        if (strcmp(rec->book_id, book_id) == 0 && strcmp(rec->source_chapter, source_chapter) == 0 &&
            strcmp(rec->href, href) == 0) {
            if (label != NULL && label[0] != '\0') {
                copy_safe(rec->label, sizeof(rec->label), label);
            }
            return 0;
        }
    }

    if (lib->auto_link_count >= MAX_AUTO_LINKS) {
        return -1;
    }

    copy_safe(lib->auto_links[lib->auto_link_count].book_id,
              sizeof(lib->auto_links[lib->auto_link_count].book_id),
              book_id);
    copy_safe(lib->auto_links[lib->auto_link_count].source_chapter,
              sizeof(lib->auto_links[lib->auto_link_count].source_chapter),
              source_chapter);
    copy_safe(lib->auto_links[lib->auto_link_count].href,
              sizeof(lib->auto_links[lib->auto_link_count].href),
              href);
    if (label != NULL && label[0] != '\0') {
        copy_safe(lib->auto_links[lib->auto_link_count].label,
                  sizeof(lib->auto_links[lib->auto_link_count].label),
                  label);
    } else {
        copy_safe(lib->auto_links[lib->auto_link_count].label,
                  sizeof(lib->auto_links[lib->auto_link_count].label),
                  href);
    }

    lib->auto_link_count++;
    return 0;
}

int library_collect_auto_links(const Library *lib,
                               const char *book_id,
                               const char *source_chapter,
                               AutoLinkRecord *out,
                               size_t max_out,
                               size_t *count_out) {
    size_t i;
    size_t n = 0;

    if (lib == NULL || book_id == NULL || source_chapter == NULL || out == NULL || count_out == NULL) {
        return -1;
    }

    for (i = 0; i < lib->auto_link_count; ++i) {
        const AutoLinkRecord *rec = &lib->auto_links[i];
        if (strcmp(rec->book_id, book_id) == 0 && strcmp(rec->source_chapter, source_chapter) == 0) {
            if (n < max_out) {
                out[n] = *rec;
            }
            n++;
        }
    }

    if (n > max_out) {
        n = max_out;
    }
    *count_out = n;
    return 0;
}

int library_load(Library *lib) {
    FILE *f;
    char line[LINE_MAX_LEN];
    int header_seen = 0;

    if (lib == NULL) {
        return -1;
    }

    f = fopen(lib->db_path, "r");
    if (f == NULL) {
        return 0;
    }

    lib->count = 0;

    while (fgets(line, sizeof(line), f) != NULL) {
        char fields[8][FIELD_MAX_LEN];
        size_t n;

        trim_trailing_newlines(line);
        if (line[0] == '\0') {
            continue;
        }

        n = split_escaped_line(line, fields, 8);
        if (n == 0) {
            continue;
        }

        if (!header_seen && strcmp(fields[0], "BYTEWHEEL_DB_V1") == 0) {
            header_seen = 1;
            continue;
        }

        if (strcmp(fields[0], "BOOK") == 0 && n >= 6) {
            if (lib->count < MAX_BOOKS) {
                BookRecord *book = &lib->books[lib->count];
                memset(book, 0, sizeof(*book));
                copy_safe(book->id, sizeof(book->id), fields[1]);
                copy_safe(book->path, sizeof(book->path), fields[2]);
                copy_safe(book->title, sizeof(book->title), fields[3]);
                copy_safe(book->author, sizeof(book->author), fields[4]);
                copy_safe(book->last_cfi, sizeof(book->last_cfi), fields[5]);
                if (n >= 7) {
                    copy_safe(book->source_path, sizeof(book->source_path), fields[6]);
                }
                if (n >= 8) {
                    copy_safe(book->source_sig, sizeof(book->source_sig), fields[7]);
                }

                if (book->source_path[0] == '\0') {
                    copy_safe(book->source_path, sizeof(book->source_path), book->path);
                }

                lib->count++;
            }
            continue;
        }

        if (strcmp(fields[0], "BOOKMARK") == 0 && n >= 4) {
            BookRecord *book = library_find_by_id(lib, fields[1]);
            if (book != NULL && book->bookmark_count < MAX_BOOKMARKS) {
                copy_safe(book->bookmarks[book->bookmark_count].name,
                          sizeof(book->bookmarks[book->bookmark_count].name),
                          fields[2]);
                copy_safe(book->bookmarks[book->bookmark_count].cfi,
                          sizeof(book->bookmarks[book->bookmark_count].cfi),
                          fields[3]);
                book->bookmark_count++;
            }
            continue;
        }

        if (strcmp(fields[0], "AUTO_LINK") == 0 && n >= 5) {
            (void)library_add_auto_link(lib,
                                        fields[1],
                                        fields[2],
                                        fields[3],
                                        fields[4]);
            continue;
        }
    }

    fclose(f);
    return 0;
}

int library_save(const Library *lib) {
    FILE *f;
    size_t i;

    if (lib == NULL) {
        return -1;
    }

    f = fopen(lib->db_path, "w");
    if (f == NULL) {
        return -1;
    }

    if (fputs("BYTEWHEEL_DB_V1\n", f) == EOF) {
        fclose(f);
        return -1;
    }

    for (i = 0; i < lib->count; ++i) {
        const BookRecord *book = &lib->books[i];
        size_t j;

        if (fputs("BOOK|", f) == EOF ||
            write_escaped(f, book->id) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->path) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->title) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->author) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->last_cfi) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->source_path) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, book->source_sig) != 0 ||
            fputc('\n', f) == EOF) {
            fclose(f);
            return -1;
        }

        for (j = 0; j < book->bookmark_count; ++j) {
            const Bookmark *bookmark = &book->bookmarks[j];
            if (fputs("BOOKMARK|", f) == EOF ||
                write_escaped(f, book->id) != 0 ||
                fputc('|', f) == EOF ||
                write_escaped(f, bookmark->name) != 0 ||
                fputc('|', f) == EOF ||
                write_escaped(f, bookmark->cfi) != 0 ||
                fputc('\n', f) == EOF) {
                fclose(f);
                return -1;
            }
        }
    }

    for (i = 0; i < lib->auto_link_count; ++i) {
        const AutoLinkRecord *rec = &lib->auto_links[i];
        if (fputs("AUTO_LINK|", f) == EOF ||
            write_escaped(f, rec->book_id) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, rec->source_chapter) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, rec->label) != 0 ||
            fputc('|', f) == EOF ||
            write_escaped(f, rec->href) != 0 ||
            fputc('\n', f) == EOF) {
            fclose(f);
            return -1;
        }
    }

    fclose(f);
    return 0;
}

void library_print(const Library *lib) {
    size_t i;

    if (lib == NULL) {
        return;
    }

    if (lib->count == 0) {
        printf("Library is empty. Add an EPUB with: add <path>\n");
        return;
    }

    printf("Books in library (%zu):\n", lib->count);
    for (i = 0; i < lib->count; ++i) {
        const BookRecord *book = &lib->books[i];
        printf("%3zu) %s\n", i + 1, book->title);
        printf("     Author: %s\n", book->author);
        printf("     ID: %s\n", book->id);
        printf("     Path: %s\n", book->path);
        if (book->source_path[0] != '\0') {
            printf("     Source: %s\n", book->source_path);
        }
        printf("     Last Spot: %s\n", book->last_cfi[0] ? book->last_cfi : "(none)");
        printf("     Bookmarks: %zu\n", book->bookmark_count);
    }
}

void library_print_bookmarks(const BookRecord *book) {
    size_t i;

    if (book == NULL) {
        return;
    }

    if (book->bookmark_count == 0) {
        printf("No bookmarks for '%s'.\n", book->title);
        return;
    }

    printf("Bookmarks for '%s':\n", book->title);
    for (i = 0; i < book->bookmark_count; ++i) {
        printf("%3zu) %s -> %s\n", i + 1, book->bookmarks[i].name, book->bookmarks[i].cfi);
    }
}
