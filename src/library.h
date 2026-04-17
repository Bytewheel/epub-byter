#ifndef LIBRARY_H
#define LIBRARY_H

#include <stddef.h>

#define TITLE_MAX 256
#define AUTHOR_MAX 256
#define PATH_MAX_LEN 512
#define CFI_MAX 512
#define BOOKMARK_NAME_MAX 96
#define NAV_LINK_LABEL_MAX 192

#define MAX_BOOKS 256
#define MAX_BOOKMARKS 64
#define MAX_AUTO_LINKS 2048

typedef struct {
    char name[BOOKMARK_NAME_MAX];
    char cfi[CFI_MAX];
} Bookmark;

typedef struct {
    char book_id[41];
    char source_chapter[PATH_MAX_LEN];
    char label[NAV_LINK_LABEL_MAX];
    char href[PATH_MAX_LEN];
} AutoLinkRecord;

typedef struct {
    char id[41];
    char title[TITLE_MAX];
    char author[AUTHOR_MAX];
    char path[PATH_MAX_LEN];
    char source_path[PATH_MAX_LEN];
    char source_sig[41];
    char last_cfi[CFI_MAX];
    Bookmark bookmarks[MAX_BOOKMARKS];
    size_t bookmark_count;
} BookRecord;

typedef struct {
    BookRecord books[MAX_BOOKS];
    size_t count;
    AutoLinkRecord auto_links[MAX_AUTO_LINKS];
    size_t auto_link_count;
    char db_path[PATH_MAX_LEN];
} Library;

int library_init(Library *lib, const char *db_path);
int library_load(Library *lib);
int library_save(const Library *lib);

BookRecord *library_find_by_id(Library *lib, const char *id);
BookRecord *library_find_by_path(Library *lib, const char *path);

int library_add_book(Library *lib,
                     const char *id,
                     const char *path,
                     const char *title,
                     const char *author);

int library_add_book_ex(Library *lib,
                        const char *id,
                        const char *path,
                        const char *title,
                        const char *author,
                        const char *source_path,
                        const char *source_sig);

BookRecord *library_find_by_source_path(Library *lib, const char *source_path);
BookRecord *library_find_by_source_sig(Library *lib, const char *source_sig);

int library_remove_book(Library *lib, size_t index);

int library_set_last_cfi(Library *lib, const char *book_id, const char *cfi);
int library_add_bookmark(Library *lib,
                         const char *book_id,
                         const char *bookmark_name,
                         const char *cfi);

int library_add_auto_link(Library *lib,
                          const char *book_id,
                          const char *source_chapter,
                          const char *label,
                          const char *href);

int library_collect_auto_links(const Library *lib,
                               const char *book_id,
                               const char *source_chapter,
                               AutoLinkRecord *out,
                               size_t max_out,
                               size_t *count_out);

void library_print(const Library *lib);
void library_print_bookmarks(const BookRecord *book);

#endif
