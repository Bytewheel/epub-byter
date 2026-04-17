#ifndef BYTEWHEEL_CONVERT_LIB_H
#define BYTEWHEEL_CONVERT_LIB_H

#include <stddef.h>

typedef enum {
    BW_CONVERT_BACKEND_AUTO = -1,
    BW_CONVERT_BACKEND_INTERNAL = 0,
    BW_CONVERT_BACKEND_MUPDF = 1,
    BW_CONVERT_BACKEND_MUTOOL = 2
} BwConvertBackend;

typedef struct {
    BwConvertBackend backend_used;
    char title[256];
    char author[256];
} BwPdfToEpubInfo;

int bw_convert_epub_to_pdf(const char *in_epub,
                           const char *out_pdf,
                           BwConvertBackend preferred,
                           BwConvertBackend *backend_used_out);

int bw_convert_pdf_to_epub(const char *in_pdf,
                           const char *out_epub,
                           BwConvertBackend preferred,
                           BwPdfToEpubInfo *info_out);

int bw_detect_pdf_metadata(const char *in_pdf,
                           char *title_out,
                           size_t title_out_size,
                           char *author_out,
                           size_t author_out_size);

int bw_pdf_page_count(const char *pdf_path, size_t *page_count_out);

int bw_pdf_read_page_text(const char *pdf_path,
                          size_t page_index,
                          char **text_out,
                          size_t *text_len_out);

void bw_free_text(char *text);

#endif
