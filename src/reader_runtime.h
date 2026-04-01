#ifndef READER_RUNTIME_H
#define READER_RUNTIME_H

#include "epub.h"
#include "library.h"
#include "reader_position.h"

#include <stddef.h>

#define READER_PAGE_CHARS 1800

typedef enum {
    READER_DOC_EPUB = 0,
    READER_DOC_PDF = 1
} ReaderDocType;

typedef struct {
    BookRecord *book;
    ReaderDocType doc_type;
    EpubBook epub;
    size_t pdf_page_count;
    char *pdf_page_text;
    size_t pdf_page_text_len;
    size_t pdf_cached_page;
    int pdf_cache_valid;
    ReaderPosition pos;
} ReaderRuntime;

size_t reader_runtime_doc_page_count(const ReaderRuntime *runtime);

int reader_runtime_open(Library *lib, const char *book_id, ReaderRuntime *runtime);

int reader_runtime_load_current_text(const ReaderRuntime *runtime,
                                     char **text_out,
                                     size_t *text_len_out,
                                     size_t *page_count_out,
                                     size_t page_chars);

int reader_runtime_save_position(Library *lib, const ReaderRuntime *runtime);

int reader_runtime_next(Library *lib, ReaderRuntime *runtime, size_t page_chars);
int reader_runtime_prev(Library *lib, ReaderRuntime *runtime, size_t page_chars);
int reader_runtime_goto_chapter(Library *lib, ReaderRuntime *runtime, size_t chapter_idx);
int reader_runtime_goto_page(Library *lib,
                             ReaderRuntime *runtime,
                             size_t page_idx,
                             size_t page_chars);

int reader_runtime_next_layout(Library *lib,
                               ReaderRuntime *runtime,
                               size_t max_lines,
                               size_t max_cols);
int reader_runtime_prev_layout(Library *lib,
                               ReaderRuntime *runtime,
                               size_t max_lines,
                               size_t max_cols);
int reader_runtime_goto_page_layout(Library *lib,
                                    ReaderRuntime *runtime,
                                    size_t page_idx,
                                    size_t max_lines,
                                    size_t max_cols);

int reader_runtime_open_link(Library *lib,
                             ReaderRuntime *runtime,
                             const char *source_chapter_path,
                             const char *href);

int reader_runtime_open_external_link(const char *href);

int reader_runtime_open_special(Library *lib,
                                ReaderRuntime *runtime,
                                const char *kind);

int reader_runtime_collect_links(const Library *lib,
                                 const ReaderRuntime *runtime,
                                 EpubLink *links_out,
                                 size_t max_links,
                                 size_t *count_out);

int reader_runtime_collect_images(const ReaderRuntime *runtime,
                                  EpubImage *images_out,
                                  size_t max_images,
                                  size_t *count_out);

int reader_runtime_read_image_bytes(const ReaderRuntime *runtime,
                                    const char *image_path,
                                    unsigned char **data_out,
                                    size_t *size_out);

int reader_runtime_add_bookmark(Library *lib, const ReaderRuntime *runtime, const char *name);
int reader_runtime_jump_bookmark(Library *lib, ReaderRuntime *runtime, const char *name);

#endif
