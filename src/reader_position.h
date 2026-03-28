#ifndef READER_POSITION_H
#define READER_POSITION_H

#include <stddef.h>

typedef struct {
    size_t chapter;
    size_t char_offset;
} ReaderPosition;

int reader_position_from_cfi(const char *cfi, ReaderPosition *out_pos);
void reader_position_to_cfi(const ReaderPosition *pos, char *out_cfi, size_t out_size);

size_t reader_page_index(const ReaderPosition *pos, size_t page_chars);
void reader_set_page_offset(ReaderPosition *pos, size_t page_idx, size_t page_chars);

#endif
