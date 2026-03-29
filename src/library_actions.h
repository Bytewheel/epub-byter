#ifndef LIBRARY_ACTIONS_H
#define LIBRARY_ACTIONS_H

#include "epub.h"
#include "library.h"

#include <stddef.h>

BookRecord *library_select_book(Library *lib, const char *selector);

int library_expand_user_path(const char *raw_path, char *expanded_out, size_t expanded_out_size);

int library_generate_navigation_auto_links(Library *lib,
                                           const BookRecord *book,
                                           const EpubBook *epub,
                                           size_t source_chapter_idx,
                                           const char *kind,
                                           size_t *added_count_out);

int library_add_epub_path(Library *lib,
                          const char *epub_path,
                          BookRecord **out_book,
                          size_t *out_chapter_count,
                          int *out_already_exists);

#endif
