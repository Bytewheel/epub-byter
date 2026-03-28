#ifndef LIBRARY_ACTIONS_H
#define LIBRARY_ACTIONS_H

#include "library.h"

#include <stddef.h>

BookRecord *library_select_book(Library *lib, const char *selector);

int library_add_epub_path(Library *lib,
                          const char *epub_path,
                          BookRecord **out_book,
                          size_t *out_chapter_count,
                          int *out_already_exists);

#endif
