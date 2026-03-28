#ifndef PAGINATION_H
#define PAGINATION_H

#include <stddef.h>

typedef struct {
    char **lines;
    size_t line_count;
    size_t start_offset;
    size_t next_offset;
    int has_more;
} PageLayout;

int pagination_layout(const char *text,
                      size_t text_len,
                      size_t start_offset,
                      size_t max_lines,
                      size_t max_cols,
                      PageLayout *out);

void pagination_free(PageLayout *layout);

int pagination_page_start_for_offset(const char *text,
                                     size_t text_len,
                                     size_t offset,
                                     size_t max_lines,
                                     size_t max_cols,
                                     size_t *out_start);

int pagination_prev_page_start(const char *text,
                               size_t text_len,
                               size_t current_start,
                               size_t max_lines,
                               size_t max_cols,
                               size_t *out_prev_start);

int pagination_last_page_start(const char *text,
                               size_t text_len,
                               size_t max_lines,
                               size_t max_cols,
                               size_t *out_last_start);

int pagination_page_start_for_index(const char *text,
                                    size_t text_len,
                                    size_t page_index,
                                    size_t max_lines,
                                    size_t max_cols,
                                    size_t *out_start);

size_t pagination_page_index(const char *text,
                             size_t text_len,
                             size_t start_offset,
                             size_t max_lines,
                             size_t max_cols);

size_t pagination_page_count(const char *text,
                             size_t text_len,
                             size_t max_lines,
                             size_t max_cols);

#endif
