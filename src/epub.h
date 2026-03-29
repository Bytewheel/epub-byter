#ifndef EPUB_H
#define EPUB_H

#include "library.h"

#define MAX_CHAPTERS 2048
#define EPUB_MAX_LINKS 512
#define EPUB_LINK_LABEL_MAX 192
#define EPUB_MAX_IMAGES 512
#define EPUB_IMAGE_LABEL_MAX 192

typedef struct {
    char label[EPUB_LINK_LABEL_MAX];
    char href[PATH_MAX_LEN];
} EpubLink;

typedef struct {
    char label[EPUB_IMAGE_LABEL_MAX];
    char path[PATH_MAX_LEN];
    char alt[EPUB_IMAGE_LABEL_MAX];
} EpubImage;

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

int epub_extract_links(const char *epub_path,
                       const char *chapter_path,
                       EpubLink *links_out,
                       size_t max_links,
                       size_t *link_count_out);

int epub_extract_images(const char *epub_path,
                        const char *chapter_path,
                        EpubImage *images_out,
                        size_t max_images,
                        size_t *image_count_out);

int epub_read_asset_bytes(const char *epub_path,
                          const char *asset_path,
                          unsigned char **data_out,
                          size_t *size_out);

int epub_resolve_href_target(const EpubBook *book,
                             const char *source_chapter_path,
                             const char *href,
                             size_t *chapter_idx_out,
                             char *local_cfi_out,
                             size_t local_cfi_out_size);

int epub_find_special_chapter(const char *epub_path,
                              const EpubBook *book,
                              const char *kind,
                              size_t *chapter_idx_out);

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
void epub_free_bytes(unsigned char *data);

#endif
