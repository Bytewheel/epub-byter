#include "reader_position.h"

#include <stdio.h>

int reader_position_from_cfi(const char *cfi, ReaderPosition *out_pos) {
    size_t spine_component;
    size_t chapter;
    size_t page;
    size_t offset;

    if (out_pos == NULL) {
        return -1;
    }

    out_pos->chapter = 0;
    out_pos->char_offset = 0;

    if (cfi == NULL || cfi[0] == '\0') {
        return 0;
    }

    if (sscanf(cfi, "epubcfi(/6/%zu!/4:%zu", &spine_component, &offset) == 2) {
        if (spine_component >= 2) {
            out_pos->chapter = (spine_component / 2) - 1;
        } else {
            out_pos->chapter = 0;
        }
        out_pos->char_offset = offset;
        return 0;
    }

    if (sscanf(cfi, "epubcfi(/6/%zu!/4/%zu", &spine_component, &offset) == 2) {
        if (spine_component >= 2) {
            out_pos->chapter = (spine_component / 2) - 1;
        } else {
            out_pos->chapter = 0;
        }
        out_pos->char_offset = offset;
        return 0;
    }

    if (sscanf(cfi, "chapter:%zu:offset:%zu", &chapter, &offset) == 2) {
        out_pos->chapter = chapter;
        out_pos->char_offset = offset;
        return 0;
    }

    if (sscanf(cfi, "chapter:%zu:page:%zu", &chapter, &page) == 2) {
        out_pos->chapter = chapter;
        out_pos->char_offset = page * 1800;
        return 0;
    }

    if (sscanf(cfi, "chapter:%zu", &chapter) == 1) {
        out_pos->chapter = chapter;
        out_pos->char_offset = 0;
        return 0;
    }

    return -1;
}

void reader_position_to_cfi(const ReaderPosition *pos, char *out_cfi, size_t out_size) {
    size_t spine_component;

    if (pos == NULL || out_cfi == NULL || out_size == 0) {
        return;
    }

    spine_component = (pos->chapter + 1) * 2;
    snprintf(out_cfi, out_size, "epubcfi(/6/%zu!/4:%zu)", spine_component, pos->char_offset);
}

size_t reader_page_index(const ReaderPosition *pos, size_t page_chars) {
    if (pos == NULL || page_chars == 0) {
        return 0;
    }

    return pos->char_offset / page_chars;
}

void reader_set_page_offset(ReaderPosition *pos, size_t page_idx, size_t page_chars) {
    if (pos == NULL || page_chars == 0) {
        return;
    }

    pos->char_offset = page_idx * page_chars;
}
