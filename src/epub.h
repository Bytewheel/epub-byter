#ifndef EPUB_H
#define EPUB_H

#include "library.h"

#define MAX_CHAPTERS 2048

typedef struct {
    char title[TITLE_MAX];
    char author[AUTHOR_MAX];
    char identifier[CFI_MAX];
    char chapter_paths[MAX_CHAPTERS][PATH_MAX_LEN];
    size_t chapter_count;
} EpubBook;

int epub_extract_metadata(const char *epub_path,
                          char *title_out,
                          size_t title_out_size,
                          char *author_out,
                          size_t author_out_size,
                          char *identifier_out,
                          size_t identifier_out_size);

int epub_load(const char *epub_path, EpubBook *out_book);

int epub_read_chapter_text(const char *epub_path,
                           const char *chapter_path,
                           char **text_out);

int epub_build_local_cfi(const char *epub_path,
                         const char *chapter_path,
                         size_t char_offset,
                         char *local_cfi_out,
                         size_t local_cfi_out_size);

int epub_offset_from_local_cfi(const char *epub_path,
                               const char *chapter_path,
                               const char *local_cfi,
                               size_t *char_offset_out);

void epub_free_text(char *text);

#endif
