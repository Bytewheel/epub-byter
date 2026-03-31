#include "epub.h"

#include <ctype.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

#ifdef _WIN32
#define CASECMP _stricmp
#else
#include <strings.h>
#define CASECMP strcasecmp
#endif

#define MANIFEST_MAX_ITEMS 4096

typedef struct {
    char id[128];
    char href[PATH_MAX_LEN];
    char media_type[128];
} ManifestItem;

typedef struct {
    char path[PATH_MAX_LEN];
    char title[EPUB_LINK_LABEL_MAX];
    char nav[64];
    char media_type[128];
} SpineEntry;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StringBuilder;

typedef struct {
    char path[CFI_MAX];
    char normalized[CFI_MAX];
    char id[128];
} ElementPath;

typedef struct {
    size_t element_id;
    size_t local_offset;
} ChapterCharMapEntry;

typedef struct {
    StringBuilder raw_text;
    ChapterCharMapEntry *raw_map;
    size_t raw_map_len;
    size_t raw_map_cap;
    ElementPath *elements;
    size_t *element_offsets;
    size_t element_count;
    size_t element_cap;
    size_t *stack;
    size_t stack_len;
    size_t stack_cap;
} CfiMapBuilder;

typedef struct {
    char *text;
    size_t text_len;
    ChapterCharMapEntry *map;
    size_t map_len;
    ElementPath *elements;
    size_t element_count;
} ChapterTextMap;

static void copy_safe(char *dst, size_t dst_size, const char *src) {
    if (dst_size == 0) {
        return;
    }

    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static int string_builder_init(StringBuilder *sb) {
    if (sb == NULL) {
        return -1;
    }

    sb->cap = 4096;
    sb->len = 0;
    sb->data = (char *)malloc(sb->cap);
    if (sb->data == NULL) {
        sb->cap = 0;
        return -1;
    }

    sb->data[0] = '\0';
    return 0;
}

static void string_builder_free(StringBuilder *sb) {
    if (sb == NULL) {
        return;
    }

    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static int string_builder_reserve(StringBuilder *sb, size_t extra) {
    size_t needed;
    char *new_data;

    if (sb == NULL) {
        return -1;
    }

    needed = sb->len + extra + 1;
    if (needed <= sb->cap) {
        return 0;
    }

    while (sb->cap < needed) {
        sb->cap *= 2;
    }

    new_data = (char *)realloc(sb->data, sb->cap);
    if (new_data == NULL) {
        return -1;
    }

    sb->data = new_data;
    return 0;
}

static int string_builder_append_char(StringBuilder *sb, char c) {
    if (string_builder_reserve(sb, 1) != 0) {
        return -1;
    }

    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
    return 0;
}

static int string_builder_append(StringBuilder *sb, const char *s) {
    size_t n;

    if (sb == NULL || s == NULL) {
        return -1;
    }

    n = strlen(s);
    if (string_builder_reserve(sb, n) != 0) {
        return -1;
    }

    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

static char string_builder_last_char(const StringBuilder *sb) {
    if (sb == NULL || sb->len == 0) {
        return '\0';
    }

    return sb->data[sb->len - 1];
}

static int string_builder_ensure_newline(StringBuilder *sb) {
    char last;

    if (sb == NULL) {
        return -1;
    }

    last = string_builder_last_char(sb);
    if (last == '\0' || last == '\n') {
        return 0;
    }

    return string_builder_append_char(sb, '\n');
}

static int cfi_map_builder_init(CfiMapBuilder *b) {
    if (b == NULL) {
        return -1;
    }

    memset(b, 0, sizeof(*b));

    if (string_builder_init(&b->raw_text) != 0) {
        return -1;
    }

    b->raw_map_cap = 4096;
    b->raw_map = (ChapterCharMapEntry *)malloc(sizeof(ChapterCharMapEntry) * b->raw_map_cap);
    if (b->raw_map == NULL) {
        string_builder_free(&b->raw_text);
        return -1;
    }

    b->element_cap = 128;
    b->elements = (ElementPath *)malloc(sizeof(ElementPath) * b->element_cap);
    if (b->elements == NULL) {
        free(b->raw_map);
        b->raw_map = NULL;
        string_builder_free(&b->raw_text);
        return -1;
    }

    b->element_offsets = (size_t *)malloc(sizeof(size_t) * b->element_cap);
    if (b->element_offsets == NULL) {
        free(b->elements);
        b->elements = NULL;
        free(b->raw_map);
        b->raw_map = NULL;
        string_builder_free(&b->raw_text);
        return -1;
    }

    b->stack_cap = 128;
    b->stack = (size_t *)malloc(sizeof(size_t) * b->stack_cap);
    if (b->stack == NULL) {
        free(b->element_offsets);
        b->element_offsets = NULL;
        free(b->elements);
        b->elements = NULL;
        free(b->raw_map);
        b->raw_map = NULL;
        string_builder_free(&b->raw_text);
        return -1;
    }

    return 0;
}

static void cfi_map_builder_free(CfiMapBuilder *b) {
    if (b == NULL) {
        return;
    }

    string_builder_free(&b->raw_text);
    free(b->raw_map);
    free(b->elements);
    free(b->element_offsets);
    free(b->stack);

    b->raw_map = NULL;
    b->elements = NULL;
    b->element_offsets = NULL;
    b->stack = NULL;
    b->raw_map_len = 0;
    b->raw_map_cap = 0;
    b->element_count = 0;
    b->element_cap = 0;
    b->stack_len = 0;
    b->stack_cap = 0;
}

static int cfi_map_builder_reserve_raw(CfiMapBuilder *b, size_t n) {
    size_t new_cap;
    ChapterCharMapEntry *new_map;

    if (b == NULL) {
        return -1;
    }

    if (b->raw_map_len + n <= b->raw_map_cap) {
        return 0;
    }

    new_cap = b->raw_map_cap;
    while (new_cap < b->raw_map_len + n) {
        new_cap *= 2;
    }

    new_map = (ChapterCharMapEntry *)realloc(b->raw_map, sizeof(ChapterCharMapEntry) * new_cap);
    if (new_map == NULL) {
        return -1;
    }

    b->raw_map = new_map;
    b->raw_map_cap = new_cap;
    return 0;
}

static int cfi_map_builder_reserve_elements(CfiMapBuilder *b, size_t n) {
    size_t new_cap;
    ElementPath *new_elements;

    if (b == NULL) {
        return -1;
    }

    if (b->element_count + n <= b->element_cap) {
        return 0;
    }

    new_cap = b->element_cap;
    while (new_cap < b->element_count + n) {
        new_cap *= 2;
    }

    new_elements = (ElementPath *)realloc(b->elements, sizeof(ElementPath) * new_cap);
    if (new_elements == NULL) {
        return -1;
    }

    {
        size_t *new_offsets = (size_t *)realloc(b->element_offsets, sizeof(size_t) * new_cap);
        if (new_offsets == NULL) {
            return -1;
        }

        b->element_offsets = new_offsets;
    }

    b->elements = new_elements;
    b->element_cap = new_cap;
    return 0;
}

static int cfi_map_builder_reserve_stack(CfiMapBuilder *b, size_t n) {
    size_t new_cap;
    size_t *new_stack;

    if (b == NULL) {
        return -1;
    }

    if (b->stack_len + n <= b->stack_cap) {
        return 0;
    }

    new_cap = b->stack_cap;
    while (new_cap < b->stack_len + n) {
        new_cap *= 2;
    }

    new_stack = (size_t *)realloc(b->stack, sizeof(size_t) * new_cap);
    if (new_stack == NULL) {
        return -1;
    }

    b->stack = new_stack;
    b->stack_cap = new_cap;
    return 0;
}

static int cfi_map_register_path(CfiMapBuilder *b, const char *path) {
    size_t i;

    if (b == NULL || path == NULL || path[0] == '\0') {
        return -1;
    }

    for (i = 0; i < b->element_count; ++i) {
        if (strcmp(b->elements[i].path, path) == 0) {
            return (int)i;
        }
    }

    if (cfi_map_builder_reserve_elements(b, 1) != 0) {
        return -1;
    }

    copy_safe(b->elements[b->element_count].path,
              sizeof(b->elements[b->element_count].path),
              path);
    copy_safe(b->elements[b->element_count].normalized,
              sizeof(b->elements[b->element_count].normalized),
              path);
    b->elements[b->element_count].id[0] = '\0';
    b->element_offsets[b->element_count] = 0;
    b->element_count++;
    return (int)(b->element_count - 1);
}

static int cfi_map_register_path_pair(CfiMapBuilder *b,
                                      const char *asserted_path,
                                      const char *normalized_path,
                                      const char *id_opt) {
    size_t i;

    if (b == NULL || asserted_path == NULL || normalized_path == NULL ||
        asserted_path[0] == '\0' || normalized_path[0] == '\0') {
        return -1;
    }

    for (i = 0; i < b->element_count; ++i) {
        if (strcmp(b->elements[i].path, asserted_path) == 0 ||
            strcmp(b->elements[i].normalized, normalized_path) == 0) {
            return (int)i;
        }
    }

    if (cfi_map_builder_reserve_elements(b, 1) != 0) {
        return -1;
    }

    copy_safe(b->elements[b->element_count].path,
              sizeof(b->elements[b->element_count].path),
              asserted_path);
    copy_safe(b->elements[b->element_count].normalized,
              sizeof(b->elements[b->element_count].normalized),
              normalized_path);
    if (id_opt != NULL) {
        copy_safe(b->elements[b->element_count].id,
                  sizeof(b->elements[b->element_count].id),
                  id_opt);
    } else {
        b->elements[b->element_count].id[0] = '\0';
    }
    b->element_offsets[b->element_count] = 0;
    b->element_count++;
    return (int)(b->element_count - 1);
}

static int cfi_map_push_anchor(CfiMapBuilder *b, size_t element_id) {
    if (b == NULL) {
        return -1;
    }

    if (cfi_map_builder_reserve_stack(b, 1) != 0) {
        return -1;
    }

    b->stack[b->stack_len++] = element_id;
    return 0;
}

static void cfi_map_pop_anchor(CfiMapBuilder *b) {
    if (b == NULL || b->stack_len == 0) {
        return;
    }

    b->stack_len--;
}

static size_t cfi_map_current_anchor(const CfiMapBuilder *b) {
    if (b == NULL || b->stack_len == 0) {
        return 0;
    }

    return b->stack[b->stack_len - 1];
}

static int cfi_map_append_char(CfiMapBuilder *b, char c, size_t element_id) {
    if (b == NULL) {
        return -1;
    }

    if (string_builder_append_char(&b->raw_text, c) != 0) {
        return -1;
    }

    if (cfi_map_builder_reserve_raw(b, 1) != 0) {
        return -1;
    }

    b->raw_map[b->raw_map_len].element_id = element_id;
    b->raw_map[b->raw_map_len].local_offset = b->element_offsets[element_id];
    b->raw_map_len++;
    b->element_offsets[element_id]++;
    return 0;
}

static int cfi_map_ensure_newline(CfiMapBuilder *b, size_t element_id) {
    char last;

    if (b == NULL) {
        return -1;
    }

    last = string_builder_last_char(&b->raw_text);
    if (last == '\0' || last == '\n') {
        return 0;
    }

    return cfi_map_append_char(b, '\n', element_id);
}

static int cfi_map_ensure_blank_line(CfiMapBuilder *b, size_t element_id) {
    if (b == NULL) {
        return -1;
    }

    if (cfi_map_ensure_newline(b, element_id) != 0) {
        return -1;
    }

    if (b->raw_text.len < 2 || b->raw_text.data[b->raw_text.len - 2] != '\n') {
        if (cfi_map_append_char(b, '\n', element_id) != 0) {
            return -1;
        }
    }

    return 0;
}

static int read_zip_entry(zip_t *archive, const char *entry_path, char **data_out, size_t *size_out) {
    zip_stat_t st;
    zip_file_t *zf;
    char *buffer;
    zip_int64_t total_read = 0;

    if (archive == NULL || entry_path == NULL || data_out == NULL) {
        return -1;
    }

    zip_stat_init(&st);
    if (zip_stat(archive, entry_path, 0, &st) != 0) {
        return -1;
    }

    if (st.size > (zip_uint64_t)(SIZE_MAX - 1)) {
        return -1;
    }

    zf = zip_fopen(archive, entry_path, 0);
    if (zf == NULL) {
        return -1;
    }

    buffer = (char *)malloc((size_t)st.size + 1);
    if (buffer == NULL) {
        zip_fclose(zf);
        return -1;
    }

    while (total_read < (zip_int64_t)st.size) {
        zip_int64_t n = zip_fread(zf,
                                  buffer + total_read,
                                  (zip_uint64_t)st.size - (zip_uint64_t)total_read);
        if (n < 0) {
            free(buffer);
            zip_fclose(zf);
            return -1;
        }

        if (n == 0) {
            break;
        }

        total_read += n;
    }

    buffer[total_read] = '\0';
    zip_fclose(zf);

    *data_out = buffer;
    if (size_out != NULL) {
        *size_out = (size_t)total_read;
    }

    return 0;
}

static xmlNode *find_first_element(xmlNode *node, const char *name) {
    xmlNode *cur;

    if (node == NULL || name == NULL) {
        return NULL;
    }

    for (cur = node; cur != NULL; cur = cur->next) {
        if (cur->type == XML_ELEMENT_NODE && xmlStrcasecmp(cur->name, BAD_CAST name) == 0) {
            return cur;
        }

        if (cur->children != NULL) {
            xmlNode *found = find_first_element(cur->children, name);
            if (found != NULL) {
                return found;
            }
        }
    }

    return NULL;
}

static void normalize_path(const char *in_path, char *out_path, size_t out_size) {
    char temp[PATH_MAX_LEN * 2];
    char token[PATH_MAX_LEN];
    char segments[256][PATH_MAX_LEN];
    size_t seg_count = 0;
    size_t i;
    size_t token_len = 0;
    size_t out_pos = 0;

    if (out_size == 0) {
        return;
    }

    out_path[0] = '\0';
    if (in_path == NULL || in_path[0] == '\0') {
        return;
    }

    copy_safe(temp, sizeof(temp), in_path);
    for (i = 0; temp[i] != '\0'; ++i) {
        if (temp[i] == '\\') {
            temp[i] = '/';
        }
    }

    for (i = 0;; ++i) {
        char c = temp[i];
        if (c == '/' || c == '\0') {
            token[token_len] = '\0';

            if (token_len > 0 && strcmp(token, ".") != 0) {
                if (strcmp(token, "..") == 0) {
                    if (seg_count > 0) {
                        seg_count--;
                    }
                } else if (seg_count < sizeof(segments) / sizeof(segments[0])) {
                    copy_safe(segments[seg_count], sizeof(segments[seg_count]), token);
                    seg_count++;
                }
            }

            token_len = 0;
            if (c == '\0') {
                break;
            }
            continue;
        }

        if (token_len + 1 < sizeof(token)) {
            token[token_len++] = c;
        }
    }

    for (i = 0; i < seg_count; ++i) {
        size_t part_len = strlen(segments[i]);

        if (i > 0) {
            if (out_pos + 1 >= out_size) {
                break;
            }
            out_path[out_pos++] = '/';
        }

        if (out_pos + part_len >= out_size) {
            break;
        }

        memcpy(out_path + out_pos, segments[i], part_len);
        out_pos += part_len;
    }

    out_path[out_pos] = '\0';
}

static void join_archive_path(const char *base_dir,
                              const char *href,
                              char *out_path,
                              size_t out_size) {
    char combined[PATH_MAX_LEN * 2];

    if (out_size == 0) {
        return;
    }

    out_path[0] = '\0';
    if (href == NULL || href[0] == '\0') {
        return;
    }

    if (strstr(href, "://") != NULL) {
        return;
    }

    if (href[0] == '/') {
        copy_safe(combined, sizeof(combined), href + 1);
    } else if (base_dir != NULL && base_dir[0] != '\0') {
        snprintf(combined, sizeof(combined), "%s%s", base_dir, href);
    } else {
        copy_safe(combined, sizeof(combined), href);
    }

    normalize_path(combined, out_path, out_size);
}

static void get_parent_dir(const char *path, char *dir_out, size_t dir_out_size) {
    const char *last_slash;
    size_t len;

    if (dir_out_size == 0) {
        return;
    }

    dir_out[0] = '\0';
    if (path == NULL) {
        return;
    }

    last_slash = strrchr(path, '/');
    if (last_slash == NULL) {
        return;
    }

    len = (size_t)(last_slash - path) + 1;
    if (len >= dir_out_size) {
        len = dir_out_size - 1;
    }

    memcpy(dir_out, path, len);
    dir_out[len] = '\0';
}

static int is_html_media_type(const char *media_type) {
    if (media_type == NULL) {
        return 0;
    }

    return strstr(media_type, "html") != NULL || strstr(media_type, "xml") != NULL;
}

static int has_html_extension(const char *href) {
    const char *dot;

    if (href == NULL) {
        return 0;
    }

    dot = strrchr(href, '.');
    if (dot == NULL) {
        return 0;
    }

    if (CASECMP(dot, ".xhtml") == 0 ||
        CASECMP(dot, ".html") == 0 ||
        CASECMP(dot, ".htm") == 0 ||
        CASECMP(dot, ".xml") == 0) {
        return 1;
    }

    return 0;
}

static int get_text_for_tag(xmlNode *root, const char *tag_name, char *out, size_t out_size) {
    xmlNode *node;
    xmlChar *content;

    if (out_size == 0) {
        return -1;
    }

    out[0] = '\0';
    if (root == NULL || tag_name == NULL) {
        return -1;
    }

    node = find_first_element(root, tag_name);
    if (node == NULL) {
        return -1;
    }

    content = xmlNodeGetContent(node);
    if (content == NULL) {
        return -1;
    }

    copy_safe(out, out_size, (const char *)content);
    xmlFree(content);
    return 0;
}

static int get_rootfile_path(const char *container_xml,
                             size_t container_size,
                             char *rootfile_out,
                             size_t rootfile_out_size) {
    xmlDocPtr doc;
    xmlNode *rootfile;
    xmlChar *path_attr;

    if (rootfile_out_size == 0) {
        return -1;
    }

    rootfile_out[0] = '\0';

    doc = xmlReadMemory(container_xml,
                        (int)container_size,
                        "container.xml",
                        NULL,
                        XML_PARSE_RECOVER | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
                            XML_PARSE_NONET);
    if (doc == NULL) {
        return -1;
    }

    rootfile = find_first_element(xmlDocGetRootElement(doc), "rootfile");
    if (rootfile == NULL) {
        xmlFreeDoc(doc);
        return -1;
    }

    path_attr = xmlGetProp(rootfile, BAD_CAST "full-path");
    if (path_attr == NULL) {
        xmlFreeDoc(doc);
        return -1;
    }

    copy_safe(rootfile_out, rootfile_out_size, (const char *)path_attr);
    xmlFree(path_attr);
    xmlFreeDoc(doc);
    return 0;
}

static int parse_package_document(const char *opf_xml,
                                  size_t opf_size,
                                  const char *opf_path,
                                  EpubBook *out_book) {
    xmlDocPtr doc;
    xmlNode *root;
    xmlNode *manifest;
    xmlNode *spine;
    ManifestItem *items = NULL;
    size_t item_count = 0;
    size_t i;
    char base_dir[PATH_MAX_LEN];

    if (out_book == NULL) {
        return -1;
    }

    doc = xmlReadMemory(opf_xml,
                        (int)opf_size,
                        "package.opf",
                        NULL,
                        XML_PARSE_RECOVER | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
                            XML_PARSE_NONET);
    if (doc == NULL) {
        return -1;
    }

    root = xmlDocGetRootElement(doc);
    if (root == NULL) {
        goto fail;
    }

    items = (ManifestItem *)calloc(MANIFEST_MAX_ITEMS, sizeof(*items));
    if (items == NULL) {
        goto fail;
    }

    get_text_for_tag(root, "title", out_book->title, sizeof(out_book->title));
    get_text_for_tag(root, "creator", out_book->author, sizeof(out_book->author));
    get_text_for_tag(root, "identifier", out_book->identifier, sizeof(out_book->identifier));

    if (out_book->title[0] == '\0') {
        copy_safe(out_book->title, sizeof(out_book->title), "Unknown Title");
    }

    if (out_book->author[0] == '\0') {
        copy_safe(out_book->author, sizeof(out_book->author), "Unknown Author");
    }

    manifest = find_first_element(root, "manifest");
    spine = find_first_element(root, "spine");
    get_parent_dir(opf_path, base_dir, sizeof(base_dir));

    if (manifest != NULL) {
        xmlNode *item;
        for (item = manifest->children; item != NULL; item = item->next) {
            xmlChar *id_attr;
            xmlChar *href_attr;
            xmlChar *media_attr;

            if (item->type != XML_ELEMENT_NODE ||
                xmlStrcasecmp(item->name, BAD_CAST "item") != 0) {
                continue;
            }

            if (item_count >= MANIFEST_MAX_ITEMS) {
                break;
            }

            id_attr = xmlGetProp(item, BAD_CAST "id");
            href_attr = xmlGetProp(item, BAD_CAST "href");
            media_attr = xmlGetProp(item, BAD_CAST "media-type");

            if (id_attr != NULL) {
                copy_safe(items[item_count].id,
                          sizeof(items[item_count].id),
                          (const char *)id_attr);
            } else {
                items[item_count].id[0] = '\0';
            }

            if (href_attr != NULL) {
                copy_safe(items[item_count].href,
                          sizeof(items[item_count].href),
                          (const char *)href_attr);
            } else {
                items[item_count].href[0] = '\0';
            }

            if (media_attr != NULL) {
                copy_safe(items[item_count].media_type,
                          sizeof(items[item_count].media_type),
                          (const char *)media_attr);
            } else {
                items[item_count].media_type[0] = '\0';
            }

            if (id_attr != NULL) {
                xmlFree(id_attr);
            }
            if (href_attr != NULL) {
                xmlFree(href_attr);
            }
            if (media_attr != NULL) {
                xmlFree(media_attr);
            }

            item_count++;
        }
    }

    out_book->chapter_count = 0;

    if (spine != NULL) {
        xmlNode *itemref;
        for (itemref = spine->children; itemref != NULL; itemref = itemref->next) {
            xmlChar *idref_attr;
            size_t m;

            if (itemref->type != XML_ELEMENT_NODE ||
                xmlStrcasecmp(itemref->name, BAD_CAST "itemref") != 0) {
                continue;
            }

            idref_attr = xmlGetProp(itemref, BAD_CAST "idref");
            if (idref_attr == NULL) {
                continue;
            }

            for (m = 0; m < item_count; ++m) {
                if (strcmp(items[m].id, (const char *)idref_attr) == 0) {
                    char chapter_full_path[PATH_MAX_LEN];
                    if (items[m].href[0] != '\0' &&
                        (is_html_media_type(items[m].media_type) ||
                         has_html_extension(items[m].href))) {
                        join_archive_path(base_dir,
                                          items[m].href,
                                          chapter_full_path,
                                          sizeof(chapter_full_path));
                        if (chapter_full_path[0] != '\0' &&
                            out_book->chapter_count < MAX_CHAPTERS) {
                            copy_safe(out_book->chapter_paths[out_book->chapter_count],
                                      sizeof(out_book->chapter_paths[out_book->chapter_count]),
                                      chapter_full_path);
                            out_book->chapter_count++;
                        }
                    }
                    break;
                }
            }

            xmlFree(idref_attr);
        }
    }

    if (out_book->chapter_count == 0) {
        for (i = 0; i < item_count && out_book->chapter_count < MAX_CHAPTERS; ++i) {
            char chapter_full_path[PATH_MAX_LEN];
            if (items[i].href[0] == '\0') {
                continue;
            }
            if (!is_html_media_type(items[i].media_type) && !has_html_extension(items[i].href)) {
                continue;
            }

            join_archive_path(base_dir,
                              items[i].href,
                              chapter_full_path,
                              sizeof(chapter_full_path));
            if (chapter_full_path[0] == '\0') {
                continue;
            }

            copy_safe(out_book->chapter_paths[out_book->chapter_count],
                      sizeof(out_book->chapter_paths[out_book->chapter_count]),
                      chapter_full_path);
            out_book->chapter_count++;
        }
    }

    xmlFreeDoc(doc);
    free(items);
    return 0;

fail:
    if (doc != NULL) {
        xmlFreeDoc(doc);
    }
    free(items);
    return -1;
}

int epub_load(const char *epub_path, EpubBook *out_book) {
    int zip_error = 0;
    zip_t *archive;
    char *container_xml = NULL;
    size_t container_size = 0;
    char *opf_xml = NULL;
    size_t opf_size = 0;
    char rootfile_path[PATH_MAX_LEN];
    int result = -1;

    if (epub_path == NULL || out_book == NULL) {
        return -1;
    }

    memset(out_book, 0, sizeof(*out_book));

    archive = zip_open(epub_path, ZIP_RDONLY, &zip_error);
    if (archive == NULL) {
        return -1;
    }

    if (read_zip_entry(archive, "META-INF/container.xml", &container_xml, &container_size) != 0) {
        goto cleanup;
    }

    if (get_rootfile_path(container_xml,
                          container_size,
                          rootfile_path,
                          sizeof(rootfile_path)) != 0) {
        goto cleanup;
    }

    if (read_zip_entry(archive, rootfile_path, &opf_xml, &opf_size) != 0) {
        goto cleanup;
    }

    if (parse_package_document(opf_xml, opf_size, rootfile_path, out_book) != 0) {
        goto cleanup;
    }

    if (out_book->identifier[0] == '\0') {
        copy_safe(out_book->identifier, sizeof(out_book->identifier), epub_path);
    }

    result = 0;

cleanup:
    free(container_xml);
    free(opf_xml);
    zip_close(archive);
    return result;
}

int epub_extract_metadata(const char *epub_path,
                          char *title_out,
                          size_t title_out_size,
                          char *author_out,
                          size_t author_out_size,
                          char *identifier_out,
                          size_t identifier_out_size) {
    EpubBook book;

    if (epub_load(epub_path, &book) != 0) {
        return -1;
    }

    copy_safe(title_out, title_out_size, book.title);
    copy_safe(author_out, author_out_size, book.author);
    copy_safe(identifier_out, identifier_out_size, book.identifier);
    return 0;
}

static int is_block_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    if (CASECMP(name, "p") == 0 || CASECMP(name, "div") == 0 ||
        CASECMP(name, "section") == 0 || CASECMP(name, "article") == 0 ||
        CASECMP(name, "aside") == 0 || CASECMP(name, "header") == 0 ||
        CASECMP(name, "footer") == 0 || CASECMP(name, "main") == 0 ||
        CASECMP(name, "figure") == 0 || CASECMP(name, "figcaption") == 0 ||
        CASECMP(name, "caption") == 0 ||
        CASECMP(name, "h1") == 0 || CASECMP(name, "h2") == 0 ||
        CASECMP(name, "h3") == 0 || CASECMP(name, "h4") == 0 ||
        CASECMP(name, "h5") == 0 || CASECMP(name, "h6") == 0 ||
        CASECMP(name, "li") == 0 || CASECMP(name, "ul") == 0 ||
        CASECMP(name, "ol") == 0 || CASECMP(name, "dl") == 0 ||
        CASECMP(name, "dt") == 0 || CASECMP(name, "dd") == 0 ||
        CASECMP(name, "blockquote") == 0 ||
        CASECMP(name, "pre") == 0 || CASECMP(name, "table") == 0 ||
        CASECMP(name, "thead") == 0 || CASECMP(name, "tbody") == 0 ||
        CASECMP(name, "tfoot") == 0 || CASECMP(name, "tr") == 0 ||
        CASECMP(name, "th") == 0 || CASECMP(name, "td") == 0) {
        return 1;
    }

    return 0;
}

static int is_paragraph_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "p") == 0;
}

static int is_section_block_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    if (CASECMP(name, "div") == 0 || CASECMP(name, "section") == 0 || CASECMP(name, "article") == 0 ||
        CASECMP(name, "aside") == 0 || CASECMP(name, "header") == 0 || CASECMP(name, "footer") == 0 ||
        CASECMP(name, "main") == 0 || CASECMP(name, "figure") == 0 || CASECMP(name, "table") == 0 ||
        CASECMP(name, "thead") == 0 || CASECMP(name, "tbody") == 0 || CASECMP(name, "tfoot") == 0) {
        return 1;
    }

    return 0;
}

static int is_table_cell_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "td") == 0 || CASECMP(name, "th") == 0;
}

static int is_pre_like_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "pre") == 0;
}

static int heading_level_for_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    if (CASECMP(name, "h1") == 0) {
        return 1;
    }
    if (CASECMP(name, "h2") == 0) {
        return 2;
    }
    if (CASECMP(name, "h3") == 0) {
        return 3;
    }
    if (CASECMP(name, "h4") == 0) {
        return 4;
    }
    if (CASECMP(name, "h5") == 0) {
        return 5;
    }
    if (CASECMP(name, "h6") == 0) {
        return 6;
    }

    return 0;
}

static int is_list_item_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "li") == 0 || CASECMP(name, "dd") == 0;
}

static int is_quote_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "blockquote") == 0;
}

static int is_caption_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "figcaption") == 0 || CASECMP(name, "caption") == 0;
}

static int is_rule_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    return CASECMP(name, "hr") == 0;
}

static int append_literal_mapped(CfiMapBuilder *b, size_t element_id, const char *text) {
    size_t i;

    if (b == NULL || text == NULL) {
        return -1;
    }

    for (i = 0; text[i] != '\0'; ++i) {
        if (cfi_map_append_char(b, text[i], element_id) != 0) {
            return -1;
        }
    }

    return 0;
}

static int append_visual_prefix_for_tag(CfiMapBuilder *b, const char *name, size_t element_id) {
    int heading_level;
    int i;

    if (b == NULL || name == NULL) {
        return -1;
    }

    heading_level = heading_level_for_tag(name);
    if (heading_level > 0) {
        for (i = 0; i < heading_level; ++i) {
            if (cfi_map_append_char(b, '#', element_id) != 0) {
                return -1;
            }
        }
        if (cfi_map_append_char(b, ' ', element_id) != 0) {
            return -1;
        }
        return 0;
    }

    if (is_list_item_tag(name)) {
        return append_literal_mapped(b, element_id, "* ");
    }

    if (is_quote_tag(name)) {
        return append_literal_mapped(b, element_id, "> ");
    }

    return 0;
}

static int append_visual_suffix_for_tag(CfiMapBuilder *b, const char *name, size_t element_id) {
    if (b == NULL || name == NULL) {
        return -1;
    }

    if (is_table_cell_tag(name)) {
        return append_literal_mapped(b, element_id, " | ");
    }

    return 0;
}

static int ensure_block_spacing_before(CfiMapBuilder *b,
                                       const char *name,
                                       size_t element_id,
                                       int preserve_whitespace) {
    if (b == NULL || name == NULL) {
        return -1;
    }

    if (!is_block_tag(name)) {
        return 0;
    }

    if (cfi_map_ensure_newline(b, element_id) != 0) {
        return -1;
    }

    if (preserve_whitespace) {
        return 0;
    }

    if (is_paragraph_tag(name) || is_section_block_tag(name) || heading_level_for_tag(name) > 0 ||
        is_quote_tag(name) || is_caption_tag(name)) {
        if (cfi_map_ensure_blank_line(b, element_id) != 0) {
            return -1;
        }
    }

    return 0;
}

static int ensure_block_spacing_after(CfiMapBuilder *b,
                                      const char *name,
                                      size_t element_id,
                                      int preserve_whitespace) {
    if (b == NULL || name == NULL) {
        return -1;
    }

    if (!is_block_tag(name)) {
        return 0;
    }

    if (cfi_map_ensure_newline(b, element_id) != 0) {
        return -1;
    }

    if (preserve_whitespace) {
        return 0;
    }

    if (is_paragraph_tag(name) || is_section_block_tag(name) || heading_level_for_tag(name) > 0 ||
        is_quote_tag(name) || is_caption_tag(name)) {
        if (cfi_map_ensure_blank_line(b, element_id) != 0) {
            return -1;
        }
    }

    return 0;
}

static int should_skip_tag(const char *name) {
    if (name == NULL) {
        return 0;
    }

    if (CASECMP(name, "script") == 0 || CASECMP(name, "style") == 0 ||
        CASECMP(name, "head") == 0 || CASECMP(name, "svg") == 0 ||
        CASECMP(name, "math") == 0) {
        return 1;
    }

    return 0;
}

static int resolve_internal_asset_path(const char *source_chapter_path,
                                       const char *href,
                                       char *path_out,
                                       size_t path_out_size);

static size_t element_step_for_node(const xmlNode *node) {
    size_t idx = 0;
    const xmlNode *cur;

    if (node == NULL) {
        return 2;
    }

    if (node->parent == NULL) {
        return 2;
    }

    for (cur = node->parent->children; cur != NULL; cur = cur->next) {
        if (cur->type == XML_ELEMENT_NODE) {
            idx++;
            if (cur == node) {
                break;
            }
        }
    }

    if (idx == 0) {
        idx = 1;
    }

    return idx * 2;
}

static int is_safe_assertion_char(char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':') {
        return 1;
    }

    return 0;
}

static int is_safe_assertion_id(const char *id) {
    size_t i;

    if (id == NULL || id[0] == '\0') {
        return 0;
    }

    for (i = 0; id[i] != '\0'; ++i) {
        if (!is_safe_assertion_char(id[i])) {
            return 0;
        }
    }

    return 1;
}

static int append_asserted_step(char *dst,
                                size_t dst_size,
                                size_t *pos,
                                size_t step,
                                const char *id_opt) {
    int written;

    if (dst == NULL || pos == NULL || *pos >= dst_size) {
        return -1;
    }

    if (id_opt != NULL && id_opt[0] != '\0') {
        written = snprintf(dst + *pos, dst_size - *pos, "/%zu[%s]", step, id_opt);
    } else {
        written = snprintf(dst + *pos, dst_size - *pos, "/%zu", step);
    }

    if (written < 0 || (size_t)written >= dst_size - *pos) {
        return -1;
    }

    *pos += (size_t)written;
    return 0;
}

static int build_element_path_with_assertions(const CfiMapBuilder *b,
                                              const xmlNode *node,
                                              char *normalized_out,
                                              size_t normalized_out_size,
                                              char *asserted_out,
                                              size_t asserted_out_size) {
    const xmlNode *chain[512];
    size_t chain_len = 0;
    const xmlNode *cur;
    size_t npos = 0;
    size_t apos = 0;
    size_t i;

    if (b == NULL || node == NULL || normalized_out == NULL || normalized_out_size == 0 ||
        asserted_out == NULL || asserted_out_size == 0) {
        return -1;
    }

    normalized_out[0] = '\0';
    asserted_out[0] = '\0';

    cur = node;
    while (cur != NULL && cur->parent != NULL && chain_len < sizeof(chain) / sizeof(chain[0])) {
        chain[chain_len++] = cur;
        cur = cur->parent;

        if (cur != NULL && cur->type == XML_ELEMENT_NODE && xmlStrcasecmp(cur->name, BAD_CAST "body") == 0) {
            break;
        }
    }

    if (chain_len == 0) {
        copy_safe(normalized_out, normalized_out_size, "/4");
        copy_safe(asserted_out, asserted_out_size, "/4");
        return 0;
    }

    copy_safe(normalized_out, normalized_out_size, "/4");
    copy_safe(asserted_out, asserted_out_size, "/4");
    npos = strlen(normalized_out);
    apos = strlen(asserted_out);

    for (i = chain_len; i > 0; --i) {
        const xmlNode *n = chain[i - 1];
        xmlChar *id_attr;
        char id_buf[128];
        size_t step;

        if (n->type != XML_ELEMENT_NODE) {
            continue;
        }

        step = element_step_for_node(n);
        if (append_asserted_step(normalized_out, normalized_out_size, &npos, step, NULL) != 0) {
            return -1;
        }

        id_buf[0] = '\0';
        id_attr = xmlGetProp((xmlNode *)n, BAD_CAST "id");
        if (id_attr != NULL) {
            copy_safe(id_buf, sizeof(id_buf), (const char *)id_attr);
            xmlFree(id_attr);
            if (!is_safe_assertion_id(id_buf)) {
                id_buf[0] = '\0';
            }
        }

        if (append_asserted_step(asserted_out,
                                 asserted_out_size,
                                 &apos,
                                 step,
                                 id_buf[0] == '\0' ? NULL : id_buf) != 0) {
            return -1;
        }
    }

    return 0;
}

static int append_normalized_text_mapped(CfiMapBuilder *b,
                                         const char *text,
                                         int preserve_whitespace,
                                         size_t element_id) {
    size_t i;

    if (b == NULL || text == NULL) {
        return 0;
    }

    for (i = 0; text[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)text[i];

        if (preserve_whitespace) {
            if (cfi_map_append_char(b, (char)c, element_id) != 0) {
                return -1;
            }
            continue;
        }

        if (isspace(c)) {
            char last = string_builder_last_char(&b->raw_text);
            if (last != '\0' && last != ' ' && last != '\n') {
                if (cfi_map_append_char(b, ' ', element_id) != 0) {
                    return -1;
                }
            }
        } else {
            if (cfi_map_append_char(b, (char)c, element_id) != 0) {
                return -1;
            }
        }
    }

    return 0;
}

static int collect_text_from_node_mapped(xmlNode *node,
                                         CfiMapBuilder *b,
                                         int preserve_whitespace,
                                         const char *chapter_path,
                                         size_t *image_counter) {
    xmlNode *cur;

    for (cur = node; cur != NULL; cur = cur->next) {
        if (cur->type == XML_TEXT_NODE || cur->type == XML_CDATA_SECTION_NODE) {
            size_t anchor = cfi_map_current_anchor(b);
            if (append_normalized_text_mapped(b,
                                              (const char *)cur->content,
                                              preserve_whitespace,
                                              anchor) != 0) {
                return -1;
            }
            continue;
        }

        if (cur->type == XML_ELEMENT_NODE) {
            const char *name = (const char *)cur->name;
            int is_pre = preserve_whitespace || CASECMP(name, "pre") == 0;
            char asserted_path[CFI_MAX];
            char normalized_path[CFI_MAX];
            xmlChar *id_attr;
            char id_buf[128];
            int element_id;

            if (should_skip_tag(name)) {
                continue;
            }

            if (build_element_path_with_assertions(b,
                                                   cur,
                                                   normalized_path,
                                                   sizeof(normalized_path),
                                                   asserted_path,
                                                   sizeof(asserted_path)) != 0) {
                return -1;
            }

            id_buf[0] = '\0';
            id_attr = xmlGetProp(cur, BAD_CAST "id");
            if (id_attr != NULL) {
                copy_safe(id_buf, sizeof(id_buf), (const char *)id_attr);
                xmlFree(id_attr);
                if (!is_safe_assertion_id(id_buf)) {
                    id_buf[0] = '\0';
                }
            }

            element_id = cfi_map_register_path_pair(b,
                                                    asserted_path,
                                                    normalized_path,
                                                    id_buf[0] == '\0' ? NULL : id_buf);
            if (element_id < 0) {
                return -1;
            }

            if (cfi_map_push_anchor(b, (size_t)element_id) != 0) {
                return -1;
            }

            if (CASECMP(name, "br") == 0) {
                if (cfi_map_append_char(b, '\n', (size_t)element_id) != 0) {
                    cfi_map_pop_anchor(b);
                    return -1;
                }
                cfi_map_pop_anchor(b);
                continue;
            }

            if ((CASECMP(name, "img") == 0 || CASECMP(name, "image") == 0) &&
                chapter_path != NULL && image_counter != NULL) {
                xmlChar *src_attr = xmlGetProp(cur, BAD_CAST "src");
                xmlChar *href_attr = xmlGetProp(cur, BAD_CAST "href");
                xmlChar *xlink_href_attr = xmlGetNsProp(cur,
                                                        BAD_CAST "href",
                                                        BAD_CAST "http://www.w3.org/1999/xlink");
                const char *raw_ref = NULL;
                char resolved_path[PATH_MAX_LEN];
                char marker[32];
                size_t k;

                if (src_attr != NULL) {
                    raw_ref = (const char *)src_attr;
                } else if (href_attr != NULL) {
                    raw_ref = (const char *)href_attr;
                } else if (xlink_href_attr != NULL) {
                    raw_ref = (const char *)xlink_href_attr;
                }

                if (raw_ref != NULL &&
                    resolve_internal_asset_path(chapter_path,
                                                raw_ref,
                                                resolved_path,
                                                sizeof(resolved_path)) == 0) {
                    (*image_counter)++;

                    if (cfi_map_ensure_newline(b, (size_t)element_id) != 0) {
                        if (src_attr != NULL) {
                            xmlFree(src_attr);
                        }
                        if (href_attr != NULL) {
                            xmlFree(href_attr);
                        }
                        if (xlink_href_attr != NULL) {
                            xmlFree(xlink_href_attr);
                        }
                        cfi_map_pop_anchor(b);
                        return -1;
                    }

                    snprintf(marker, sizeof(marker), "[IMG:%zu]", *image_counter);
                    for (k = 0; marker[k] != '\0'; ++k) {
                        if (cfi_map_append_char(b, marker[k], (size_t)element_id) != 0) {
                            if (src_attr != NULL) {
                                xmlFree(src_attr);
                            }
                            if (href_attr != NULL) {
                                xmlFree(href_attr);
                            }
                            if (xlink_href_attr != NULL) {
                                xmlFree(xlink_href_attr);
                            }
                            cfi_map_pop_anchor(b);
                            return -1;
                        }
                    }

                    if (cfi_map_ensure_newline(b, (size_t)element_id) != 0) {
                        if (src_attr != NULL) {
                            xmlFree(src_attr);
                        }
                        if (href_attr != NULL) {
                            xmlFree(href_attr);
                        }
                        if (xlink_href_attr != NULL) {
                            xmlFree(xlink_href_attr);
                        }
                        cfi_map_pop_anchor(b);
                        return -1;
                    }
                }

                if (src_attr != NULL) {
                    xmlFree(src_attr);
                }
                if (href_attr != NULL) {
                    xmlFree(href_attr);
                }
                if (xlink_href_attr != NULL) {
                    xmlFree(xlink_href_attr);
                }

                cfi_map_pop_anchor(b);
                continue;
            }

            if (is_rule_tag(name)) {
                if (cfi_map_ensure_newline(b, (size_t)element_id) != 0) {
                    cfi_map_pop_anchor(b);
                    return -1;
                }

                if (append_literal_mapped(b, (size_t)element_id, "---") != 0) {
                    cfi_map_pop_anchor(b);
                    return -1;
                }

                if (cfi_map_ensure_newline(b, (size_t)element_id) != 0) {
                    cfi_map_pop_anchor(b);
                    return -1;
                }

                cfi_map_pop_anchor(b);
                continue;
            }

            if (ensure_block_spacing_before(b,
                                            name,
                                            (size_t)element_id,
                                            is_pre_like_tag(name) || preserve_whitespace) != 0) {
                cfi_map_pop_anchor(b);
                return -1;
            }

            if (append_visual_prefix_for_tag(b, name, (size_t)element_id) != 0) {
                cfi_map_pop_anchor(b);
                return -1;
            }

            if (collect_text_from_node_mapped(cur->children,
                                              b,
                                              is_pre,
                                              chapter_path,
                                              image_counter) != 0) {
                cfi_map_pop_anchor(b);
                return -1;
            }

            if (append_visual_suffix_for_tag(b, name, (size_t)element_id) != 0) {
                cfi_map_pop_anchor(b);
                return -1;
            }

            if (ensure_block_spacing_after(b,
                                           name,
                                           (size_t)element_id,
                                           is_pre_like_tag(name) || preserve_whitespace) != 0) {
                cfi_map_pop_anchor(b);
                return -1;
            }

            cfi_map_pop_anchor(b);
        }
    }

    return 0;
}

static void chapter_text_map_free(ChapterTextMap *map) {
    if (map == NULL) {
        return;
    }

    free(map->text);
    free(map->map);
    free(map->elements);

    map->text = NULL;
    map->text_len = 0;
    map->map = NULL;
    map->map_len = 0;
    map->elements = NULL;
    map->element_count = 0;
}

static int finalize_chapter_text_map(const CfiMapBuilder *b, ChapterTextMap *map_out) {
    char *clean;
    ChapterCharMapEntry *clean_map;
    size_t read_pos = 0;
    size_t write_pos = 0;
    int newline_streak = 0;
    int space_pending = 0;
    ChapterCharMapEntry pending = {0, 0};

    if (b == NULL || map_out == NULL) {
        return -1;
    }

    memset(map_out, 0, sizeof(*map_out));

    clean = (char *)malloc(b->raw_text.len + 1);
    clean_map = (ChapterCharMapEntry *)malloc(sizeof(ChapterCharMapEntry) *
                                              (b->raw_text.len == 0 ? 1 : b->raw_text.len));
    if (clean == NULL || clean_map == NULL) {
        free(clean);
        free(clean_map);
        return -1;
    }

    while (read_pos < b->raw_text.len) {
        unsigned char c = (unsigned char)b->raw_text.data[read_pos];
        ChapterCharMapEntry source = b->raw_map[read_pos];
        read_pos++;

        if (c == '\r') {
            continue;
        }

        if (c == '\n') {
            while (write_pos > 0 && clean[write_pos - 1] == ' ') {
                write_pos--;
            }

            if (newline_streak < 2) {
                clean[write_pos] = '\n';
                clean_map[write_pos] = source;
                write_pos++;
            }

            newline_streak++;
            space_pending = 0;
            continue;
        }

        if (isspace(c)) {
            if (write_pos > 0 && clean[write_pos - 1] != '\n') {
                space_pending = 1;
                pending = source;
            }
            continue;
        }

        if (space_pending && write_pos > 0 && clean[write_pos - 1] != '\n') {
            clean[write_pos] = ' ';
            clean_map[write_pos] = pending;
            write_pos++;
        }

        clean[write_pos] = (char)c;
        clean_map[write_pos] = source;
        write_pos++;
        newline_streak = 0;
        space_pending = 0;
    }

    while (write_pos > 0 && (clean[write_pos - 1] == '\n' || clean[write_pos - 1] == ' ')) {
        write_pos--;
    }

    clean[write_pos] = '\0';

    if (write_pos == 0) {
        copy_safe(clean, b->raw_text.len + 1, "");
    }

    if (b->element_count > 0) {
        map_out->elements = (ElementPath *)malloc(sizeof(ElementPath) * b->element_count);
        if (map_out->elements == NULL) {
            free(clean);
            free(clean_map);
            return -1;
        }

        memcpy(map_out->elements, b->elements, sizeof(ElementPath) * b->element_count);
        map_out->element_count = b->element_count;
    } else {
        map_out->elements = (ElementPath *)malloc(sizeof(ElementPath));
        if (map_out->elements == NULL) {
            free(clean);
            free(clean_map);
            return -1;
        }

        copy_safe(map_out->elements[0].path, sizeof(map_out->elements[0].path), "/4");
        map_out->element_count = 1;
    }

    map_out->text = clean;
    map_out->text_len = write_pos;
    map_out->map = clean_map;
    map_out->map_len = write_pos;
    return 0;
}

static int load_chapter_document(const char *epub_path,
                                 const char *chapter_path,
                                 xmlDocPtr *doc_out) {
    int zip_error = 0;
    zip_t *archive;
    char *chapter_xml = NULL;
    size_t chapter_size = 0;
    xmlDocPtr doc = NULL;
    int result = -1;

    if (epub_path == NULL || chapter_path == NULL || doc_out == NULL) {
        return -1;
    }

    *doc_out = NULL;
    archive = zip_open(epub_path, ZIP_RDONLY, &zip_error);
    if (archive == NULL) {
        return -1;
    }

    if (read_zip_entry(archive, chapter_path, &chapter_xml, &chapter_size) != 0) {
        if (chapter_path[0] == '/' && read_zip_entry(archive, chapter_path + 1, &chapter_xml, &chapter_size) != 0) {
            goto cleanup;
        }
    }

    doc = xmlReadMemory(chapter_xml,
                        (int)chapter_size,
                        "chapter.xhtml",
                        NULL,
                        XML_PARSE_RECOVER | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
                            XML_PARSE_NONET);
    if (doc == NULL) {
        doc = htmlReadMemory(chapter_xml,
                             (int)chapter_size,
                             "chapter.xhtml",
                             NULL,
                             HTML_PARSE_RECOVER | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING |
                                 HTML_PARSE_NONET);
    }

    if (doc == NULL) {
        goto cleanup;
    }

    *doc_out = doc;
    result = 0;

cleanup:
    free(chapter_xml);
    zip_close(archive);
    return result;
}

static int build_chapter_text_map(const char *epub_path,
                                  const char *chapter_path,
                                  ChapterTextMap *map_out) {
    xmlDocPtr doc = NULL;
    xmlNode *root;
    xmlNode *body;
    CfiMapBuilder builder;
    int result = -1;

    if (map_out == NULL) {
        return -1;
    }

    memset(map_out, 0, sizeof(*map_out));

    if (load_chapter_document(epub_path, chapter_path, &doc) != 0) {
        return -1;
    }

    if (cfi_map_builder_init(&builder) != 0) {
        xmlFreeDoc(doc);
        return -1;
    }

    root = xmlDocGetRootElement(doc);
    body = find_first_element(root, "body");
    if (body == NULL) {
        body = root;
    }

    if (body == NULL) {
        goto cleanup;
    }

    {
        int body_id = cfi_map_register_path(&builder, "/4");
        size_t image_counter = 0;
        if (body_id < 0) {
            goto cleanup;
        }

        copy_safe(builder.elements[(size_t)body_id].id,
                  sizeof(builder.elements[(size_t)body_id].id),
                  "body");

        if (cfi_map_push_anchor(&builder, (size_t)body_id) != 0) {
            goto cleanup;
        }

        if (collect_text_from_node_mapped(body,
                                          &builder,
                                          0,
                                          chapter_path,
                                          &image_counter) != 0) {
            cfi_map_pop_anchor(&builder);
            goto cleanup;
        }

        cfi_map_pop_anchor(&builder);
    }

    if (finalize_chapter_text_map(&builder, map_out) != 0) {
        goto cleanup;
    }

    if (map_out->text[0] == '\0') {
        free(map_out->text);
        map_out->text = NULL;
        map_out->text = (char *)malloc(31);
        if (map_out->text == NULL) {
            chapter_text_map_free(map_out);
            goto cleanup;
        }
        copy_safe(map_out->text, 31, "(No readable text in this chapter)");
        map_out->text_len = strlen(map_out->text);
        map_out->map_len = 0;
    }

    result = 0;

cleanup:
    cfi_map_builder_free(&builder);
    xmlFreeDoc(doc);
    return result;
}

static int starts_with_ci(const char *s, const char *prefix);

static int is_external_href(const char *href) {
    if (href == NULL || href[0] == '\0') {
        return 1;
    }

    if (strstr(href, "://") != NULL) {
        return 1;
    }

    if (starts_with_ci(href, "mailto:") || starts_with_ci(href, "javascript:") ||
        starts_with_ci(href, "tel:") || starts_with_ci(href, "data:")) {
        return 1;
    }

    return 0;
}

static void split_href_parts(const char *href,
                             char *path_out,
                             size_t path_out_size,
                             char *frag_out,
                             size_t frag_out_size) {
    const char *hash;
    const char *qmark;
    size_t path_len;

    if (path_out != NULL && path_out_size > 0) {
        path_out[0] = '\0';
    }
    if (frag_out != NULL && frag_out_size > 0) {
        frag_out[0] = '\0';
    }
    if (href == NULL) {
        return;
    }

    hash = strchr(href, '#');
    if (hash == NULL) {
        qmark = strchr(href, '?');
        if (qmark == NULL) {
            copy_safe(path_out, path_out_size, href);
        } else {
            path_len = (size_t)(qmark - href);
            if (path_out != NULL && path_out_size > 0) {
                if (path_len >= path_out_size) {
                    path_len = path_out_size - 1;
                }
                memcpy(path_out, href, path_len);
                path_out[path_len] = '\0';
            }
        }
        return;
    }

    qmark = strchr(href, '?');
    if (qmark != NULL && qmark < hash) {
        path_len = (size_t)(qmark - href);
    } else {
        path_len = (size_t)(hash - href);
    }
    if (path_out != NULL && path_out_size > 0) {
        if (path_len >= path_out_size) {
            path_len = path_out_size - 1;
        }
        memcpy(path_out, href, path_len);
        path_out[path_len] = '\0';
    }

    copy_safe(frag_out, frag_out_size, hash + 1);
}

static int hex_digit_value(char c) {
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A' + 10);
    }
    return -1;
}

static void decode_percent_inplace(char *s) {
    size_t i;
    size_t j;

    if (s == NULL) {
        return;
    }

    i = 0;
    j = 0;
    while (s[i] != '\0') {
        if (s[i] == '%' && s[i + 1] != '\0' && s[i + 2] != '\0') {
            int hi = hex_digit_value(s[i + 1]);
            int lo = hex_digit_value(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                s[j++] = (char)((hi << 4) | lo);
                i += 3;
                continue;
            }
        }

        if (s[i] == '+') {
            s[j++] = ' ';
            i++;
            continue;
        }

        s[j++] = s[i++];
    }

    s[j] = '\0';
}

static void normalize_anchor_id(char *id) {
    if (id == NULL || id[0] == '\0') {
        return;
    }

    decode_percent_inplace(id);
}

static int chapter_index_for_path(const EpubBook *book, const char *path) {
    size_t i;

    if (book == NULL || path == NULL || path[0] == '\0') {
        return -1;
    }

    for (i = 0; i < book->chapter_count; ++i) {
        if (strcmp(book->chapter_paths[i], path) == 0) {
            return (int)i;
        }
    }

    if (path[0] == '/') {
        for (i = 0; i < book->chapter_count; ++i) {
            if (strcmp(book->chapter_paths[i], path + 1) == 0) {
                return (int)i;
            }
        }
    } else {
        char tmp[PATH_MAX_LEN];
        snprintf(tmp, sizeof(tmp), "/%s", path);
        for (i = 0; i < book->chapter_count; ++i) {
            if (strcmp(book->chapter_paths[i], tmp) == 0) {
                return (int)i;
            }
        }
    }

    return -1;
}

static void trim_and_collapse_spaces(char *s) {
    size_t i;
    size_t j;
    int prev_space;

    if (s == NULL || s[0] == '\0') {
        return;
    }

    i = 0;
    while (s[i] != '\0' && isspace((unsigned char)s[i])) {
        i++;
    }

    j = 0;
    prev_space = 0;
    for (; s[i] != '\0'; ++i) {
        if (isspace((unsigned char)s[i])) {
            prev_space = 1;
            continue;
        }

        if (prev_space && j > 0) {
            s[j++] = ' ';
        }

        s[j++] = s[i];
        prev_space = 0;
    }

    s[j] = '\0';
}

static int append_link(EpubLink *links_out,
                       size_t max_links,
                       size_t *count_io,
                       const char *href,
                       const char *label) {
    if (links_out == NULL || count_io == NULL || href == NULL || href[0] == '\0') {
        return 0;
    }

    if (*count_io >= max_links) {
        return 1;
    }

    copy_safe(links_out[*count_io].href, sizeof(links_out[*count_io].href), href);
    if (label != NULL && label[0] != '\0') {
        copy_safe(links_out[*count_io].label, sizeof(links_out[*count_io].label), label);
    } else {
        copy_safe(links_out[*count_io].label, sizeof(links_out[*count_io].label), href);
    }

    (*count_io)++;
    return 0;
}

static const char *base_name_ptr(const char *path);

static int append_image(EpubImage *images_out,
                        size_t max_images,
                        size_t *count_io,
                        const char *path,
                        const char *label,
                        const char *alt) {
    if (images_out == NULL || count_io == NULL || path == NULL || path[0] == '\0') {
        return 0;
    }

    if (*count_io >= max_images) {
        return 1;
    }

    copy_safe(images_out[*count_io].path, sizeof(images_out[*count_io].path), path);
    images_out[*count_io].alt[0] = '\0';
    if (alt != NULL && alt[0] != '\0') {
        copy_safe(images_out[*count_io].alt, sizeof(images_out[*count_io].alt), alt);
    }

    if (label != NULL && label[0] != '\0') {
        copy_safe(images_out[*count_io].label, sizeof(images_out[*count_io].label), label);
    } else {
        const char *base = base_name_ptr(path);
        copy_safe(images_out[*count_io].label,
                  sizeof(images_out[*count_io].label),
                  base != NULL ? base : path);
    }

    (*count_io)++;
    return 0;
}

static int resolve_internal_asset_path(const char *source_chapter_path,
                                       const char *href,
                                       char *path_out,
                                       size_t path_out_size) {
    char href_path[PATH_MAX_LEN];
    char frag[PATH_MAX_LEN];
    char base_dir[PATH_MAX_LEN];

    if (path_out == NULL || path_out_size == 0) {
        return -1;
    }

    path_out[0] = '\0';
    if (source_chapter_path == NULL || href == NULL || href[0] == '\0') {
        return -1;
    }

    if (is_external_href(href)) {
        return -1;
    }

    split_href_parts(href, href_path, sizeof(href_path), frag, sizeof(frag));
    decode_percent_inplace(href_path);

    if (href_path[0] == '\0') {
        return -1;
    }

    if (href_path[0] == '/') {
        copy_safe(path_out, path_out_size, href_path + 1);
    } else {
        get_parent_dir(source_chapter_path, base_dir, sizeof(base_dir));
        join_archive_path(base_dir, href_path, path_out, path_out_size);
    }

    return path_out[0] == '\0' ? -1 : 0;
}

static int collect_links_from_nodes(xmlNode *node,
                                    EpubLink *links_out,
                                    size_t max_links,
                                    size_t *count_io) {
    xmlNode *cur;

    for (cur = node; cur != NULL; cur = cur->next) {
        if (cur->type == XML_ELEMENT_NODE && xmlStrcasecmp(cur->name, BAD_CAST "a") == 0) {
            xmlChar *href_attr = xmlGetProp(cur, BAD_CAST "href");
            if (href_attr != NULL) {
                const char *href = (const char *)href_attr;
                xmlChar *content = xmlNodeGetContent(cur);
                char label[EPUB_LINK_LABEL_MAX];

                label[0] = '\0';
                if (content != NULL) {
                    copy_safe(label, sizeof(label), (const char *)content);
                    xmlFree(content);
                }

                trim_and_collapse_spaces(label);

                if (append_link(links_out, max_links, count_io, href, label) != 0) {
                    xmlFree(href_attr);
                    return 1;
                }

                xmlFree(href_attr);
            }
        }

        if (cur->children != NULL) {
            int rc = collect_links_from_nodes(cur->children, links_out, max_links, count_io);
            if (rc != 0) {
                return rc;
            }
        }
    }

    return 0;
}

static int collect_images_from_nodes(xmlNode *node,
                                     const char *source_chapter_path,
                                     EpubImage *images_out,
                                     size_t max_images,
                                     size_t *count_io) {
    xmlNode *cur;

    for (cur = node; cur != NULL; cur = cur->next) {
        if (cur->type == XML_ELEMENT_NODE &&
            (xmlStrcasecmp(cur->name, BAD_CAST "img") == 0 ||
             xmlStrcasecmp(cur->name, BAD_CAST "image") == 0)) {
            xmlChar *src_attr = xmlGetProp(cur, BAD_CAST "src");
            xmlChar *href_attr = xmlGetProp(cur, BAD_CAST "href");
            xmlChar *xlink_href_attr = xmlGetNsProp(cur,
                                                    BAD_CAST "href",
                                                    BAD_CAST "http://www.w3.org/1999/xlink");
            const char *raw_ref = NULL;
            xmlChar *alt_attr;
            xmlChar *title_attr;
            char label[EPUB_IMAGE_LABEL_MAX];
            char resolved_path[PATH_MAX_LEN];

            if (src_attr != NULL) {
                raw_ref = (const char *)src_attr;
            } else if (href_attr != NULL) {
                raw_ref = (const char *)href_attr;
            } else if (xlink_href_attr != NULL) {
                raw_ref = (const char *)xlink_href_attr;
            }

            alt_attr = xmlGetProp(cur, BAD_CAST "alt");
            title_attr = xmlGetProp(cur, BAD_CAST "title");

            label[0] = '\0';
            if (alt_attr != NULL && ((const char *)alt_attr)[0] != '\0') {
                copy_safe(label, sizeof(label), (const char *)alt_attr);
            } else if (title_attr != NULL && ((const char *)title_attr)[0] != '\0') {
                copy_safe(label, sizeof(label), (const char *)title_attr);
            }
            trim_and_collapse_spaces(label);

            if (raw_ref != NULL &&
                resolve_internal_asset_path(source_chapter_path,
                                            raw_ref,
                                            resolved_path,
                                            sizeof(resolved_path)) == 0) {
                if (append_image(images_out,
                                 max_images,
                                 count_io,
                                 resolved_path,
                                 label,
                                 label) != 0) {
                    if (src_attr != NULL) {
                        xmlFree(src_attr);
                    }
                    if (href_attr != NULL) {
                        xmlFree(href_attr);
                    }
                    if (xlink_href_attr != NULL) {
                        xmlFree(xlink_href_attr);
                    }
                    if (alt_attr != NULL) {
                        xmlFree(alt_attr);
                    }
                    if (title_attr != NULL) {
                        xmlFree(title_attr);
                    }
                    return 1;
                }
            }

            if (src_attr != NULL) {
                xmlFree(src_attr);
            }
            if (href_attr != NULL) {
                xmlFree(href_attr);
            }
            if (xlink_href_attr != NULL) {
                xmlFree(xlink_href_attr);
            }
            if (alt_attr != NULL) {
                xmlFree(alt_attr);
            }
            if (title_attr != NULL) {
                xmlFree(title_attr);
            }
        }

        if (cur->children != NULL) {
            int rc = collect_images_from_nodes(cur->children,
                                               source_chapter_path,
                                               images_out,
                                               max_images,
                                               count_io);
            if (rc != 0) {
                return rc;
            }
        }
    }

    return 0;
}

static const char *base_name_ptr(const char *path) {
    const char *slash;

    if (path == NULL) {
        return NULL;
    }

    slash = strrchr(path, '/');
    if (slash == NULL) {
        return path;
    }
    return slash + 1;
}

static int contains_ci(const char *s, const char *needle) {
    size_t i;
    size_t j;
    size_t slen;
    size_t nlen;

    if (s == NULL || needle == NULL) {
        return 0;
    }

    slen = strlen(s);
    nlen = strlen(needle);
    if (nlen == 0 || nlen > slen) {
        return 0;
    }

    for (i = 0; i + nlen <= slen; ++i) {
        for (j = 0; j < nlen; ++j) {
            if (tolower((unsigned char)s[i + j]) != tolower((unsigned char)needle[j])) {
                break;
            }
        }
        if (j == nlen) {
            return 1;
        }
    }

    return 0;
}

static int starts_with_ci(const char *s, const char *prefix) {
    size_t i;

    if (s == NULL || prefix == NULL) {
        return 0;
    }

    for (i = 0; prefix[i] != '\0'; ++i) {
        if (s[i] == '\0') {
            return 0;
        }
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) {
            return 0;
        }
    }

    return 1;
}

static int chapter_matches_kind(const char *chapter_path, const char *kind) {
    const char *base = base_name_ptr(chapter_path);

    if (base == NULL || kind == NULL) {
        return 0;
    }

    if (CASECMP(kind, "toc") == 0) {
        if (contains_ci(base, "toc") || contains_ci(base, "contents") || contains_ci(base, "nav")) {
            return 1;
        }
    }

    if (CASECMP(kind, "index") == 0) {
        if (contains_ci(base, "index")) {
            return 1;
        }
    }

    return 0;
}

static int link_label_or_href_matches_kind(const EpubLink *link, const char *kind) {
    if (link == NULL || kind == NULL) {
        return 0;
    }

    if (CASECMP(kind, "index") == 0) {
        return contains_ci(link->label, "index") || contains_ci(link->href, "index");
    }

    if (CASECMP(kind, "toc") == 0) {
        return contains_ci(link->label, "contents") || contains_ci(link->label, "table of contents") ||
               contains_ci(link->href, "toc") || contains_ci(link->href, "contents");
    }

    return 0;
}

static size_t count_internal_links(const char *epub_path, const EpubBook *book, size_t chapter_idx) {
    EpubLink links[EPUB_MAX_LINKS];
    size_t count = 0;
    size_t i;
    size_t n = 0;

    if (epub_path == NULL || book == NULL || chapter_idx >= book->chapter_count) {
        return 0;
    }

    if (epub_extract_links(epub_path,
                           book->chapter_paths[chapter_idx],
                           links,
                           EPUB_MAX_LINKS,
                           &n) != 0) {
        return 0;
    }

    for (i = 0; i < n; ++i) {
        size_t target_idx;
        char local_cfi[CFI_MAX];
        if (epub_resolve_href_target(book,
                                     book->chapter_paths[chapter_idx],
                                     links[i].href,
                                     &target_idx,
                                     local_cfi,
                                     sizeof(local_cfi)) == 0) {
            if (target_idx < book->chapter_count) {
                count++;
            }
        }
    }

    return count;
}

static int parse_decimal_prefix(const char *s, size_t *value_out) {
    size_t i = 0;
    size_t value = 0;

    if (s == NULL || value_out == NULL || !isdigit((unsigned char)s[0])) {
        return -1;
    }

    while (isdigit((unsigned char)s[i])) {
        size_t digit = (size_t)(s[i] - '0');
        if (value > (SIZE_MAX - digit) / 10) {
            return -1;
        }
        value = value * 10 + digit;
        i++;
    }

    *value_out = value;
    return (int)i;
}

static int parse_local_cfi_parts(const char *local_cfi,
                                 char *path_out,
                                 size_t path_out_size,
                                 size_t *offset_out) {
    const char *colon;
    size_t src_idx;
    size_t dst_idx;
    int seen_assertion = 0;
    size_t offset = 0;

    if (local_cfi == NULL || path_out == NULL || path_out_size == 0 || offset_out == NULL) {
        return -1;
    }

    copy_safe(path_out, path_out_size, "/4");
    *offset_out = 0;

    if (local_cfi[0] != '/') {
        return -1;
    }

    colon = strchr(local_cfi, ':');
    src_idx = 0;
    dst_idx = 0;

    while (local_cfi[src_idx] != '\0' && &local_cfi[src_idx] != colon) {
        char c = local_cfi[src_idx++];

        if (c == '[') {
            seen_assertion = 1;
            continue;
        }

        if (c == ']') {
            seen_assertion = 0;
            continue;
        }

        if (seen_assertion) {
            continue;
        }

        if (dst_idx + 1 >= path_out_size) {
            return -1;
        }

        path_out[dst_idx++] = c;
    }

    if (dst_idx == 0) {
        copy_safe(path_out, path_out_size, "/4");
    } else {
        path_out[dst_idx] = '\0';
    }

    if (colon != NULL) {
        int consumed = parse_decimal_prefix(colon + 1, &offset);
        if (consumed < 0) {
            offset = 0;
        }
    }

    *offset_out = 0;
    *offset_out = offset;
    return 0;
}

static int chapter_text_map_find_element(const ChapterTextMap *map, const char *path) {
    size_t i;

    if (map == NULL || path == NULL) {
        return -1;
    }

    for (i = 0; i < map->element_count; ++i) {
        if (strcmp(map->elements[i].path, path) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static int chapter_text_map_find_element_or_ancestor(const ChapterTextMap *map, const char *path) {
    char tmp[CFI_MAX];

    if (map == NULL || path == NULL) {
        return -1;
    }

    copy_safe(tmp, sizeof(tmp), path);

    while (tmp[0] != '\0') {
        int id = chapter_text_map_find_element(map, tmp);
        char *last_slash;

        if (id >= 0) {
            return id;
        }

        last_slash = strrchr(tmp, '/');
        if (last_slash == NULL || last_slash == tmp) {
            break;
        }

        *last_slash = '\0';
    }

    return chapter_text_map_find_element(map, "/4");
}

static int chapter_text_map_find_element_by_id(const ChapterTextMap *map, const char *id) {
    size_t i;

    if (map == NULL || id == NULL || id[0] == '\0') {
        return -1;
    }

    for (i = 0; i < map->element_count; ++i) {
        if (strcmp(map->elements[i].id, id) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static int extract_asserted_id_from_path(const char *local_cfi_path,
                                         char *id_out,
                                         size_t id_out_size) {
    const char *open;
    const char *close;
    size_t n;

    if (id_out == NULL || id_out_size == 0) {
        return -1;
    }

    id_out[0] = '\0';
    if (local_cfi_path == NULL) {
        return 0;
    }

    open = strrchr(local_cfi_path, '[');
    close = strrchr(local_cfi_path, ']');
    if (open == NULL || close == NULL || close <= open + 1) {
        return 0;
    }

    n = (size_t)(close - open - 1);
    if (n >= id_out_size) {
        n = id_out_size - 1;
    }

    memcpy(id_out, open + 1, n);
    id_out[n] = '\0';
    if (!is_safe_assertion_id(id_out)) {
        id_out[0] = '\0';
    }

    return 0;
}

static int chapter_text_map_cfi_for_offset(const ChapterTextMap *map,
                                           size_t char_offset,
                                           char *local_cfi_out,
                                           size_t local_cfi_out_size) {
    ChapterCharMapEntry entry;
    size_t idx;
    size_t local_offset;

    if (map == NULL || local_cfi_out == NULL || local_cfi_out_size == 0) {
        return -1;
    }

    local_cfi_out[0] = '\0';

    if (map->map_len == 0 || map->element_count == 0) {
        snprintf(local_cfi_out, local_cfi_out_size, "/4:0");
        return 0;
    }

    if (char_offset >= map->map_len) {
        idx = map->map_len - 1;
        entry = map->map[idx];
        local_offset = entry.local_offset + (char_offset - idx);
    } else {
        entry = map->map[char_offset];
        local_offset = entry.local_offset;
    }

    if (entry.element_id >= map->element_count) {
        snprintf(local_cfi_out, local_cfi_out_size, "/4:%zu", local_offset);
        return 0;
    }

    snprintf(local_cfi_out,
             local_cfi_out_size,
             "%s:%zu",
             map->elements[entry.element_id].path,
             local_offset);
    return 0;
}

static int chapter_text_map_offset_for_cfi(const ChapterTextMap *map,
                                           const char *local_cfi,
                                           size_t *char_offset_out) {
    char path[CFI_MAX];
    char asserted_id[128];
    size_t local_offset;
    int element_id;
    size_t i;
    int has_any = 0;
    size_t first_idx = 0;
    size_t first_local = 0;
    size_t last_idx = 0;
    size_t last_local = 0;

    if (map == NULL || local_cfi == NULL || char_offset_out == NULL) {
        return -1;
    }

    *char_offset_out = 0;

    if (map->map_len == 0 || map->element_count == 0) {
        return 0;
    }

    if (parse_local_cfi_parts(local_cfi, path, sizeof(path), &local_offset) != 0) {
        return -1;
    }

    asserted_id[0] = '\0';
    extract_asserted_id_from_path(local_cfi, asserted_id, sizeof(asserted_id));

    element_id = chapter_text_map_find_element_or_ancestor(map, path);
    if (asserted_id[0] != '\0') {
        int by_id = chapter_text_map_find_element_by_id(map, asserted_id);
        if (by_id >= 0) {
            element_id = by_id;
        }
    }

    if (element_id < 0) {
        return 0;
    }

    for (i = 0; i < map->map_len; ++i) {
        ChapterCharMapEntry e = map->map[i];
        if ((int)e.element_id != element_id) {
            continue;
        }

        if (!has_any) {
            has_any = 1;
            first_idx = i;
            first_local = e.local_offset;
        }

        last_idx = i;
        last_local = e.local_offset;

        if (e.local_offset == local_offset) {
            *char_offset_out = i;
            return 0;
        }

        if (e.local_offset > local_offset) {
            *char_offset_out = i;
            return 0;
        }
    }

    if (!has_any) {
        return 0;
    }

    if (local_offset < first_local) {
        *char_offset_out = first_idx;
    } else if (local_offset > last_local) {
        *char_offset_out = last_idx + 1;
        if (*char_offset_out > map->text_len) {
            *char_offset_out = map->text_len;
        }
    } else {
        *char_offset_out = first_idx;
    }

    return 0;
}

int epub_read_chapter_text(const char *epub_path, const char *chapter_path, char **text_out) {
    ChapterTextMap map;

    if (epub_path == NULL || chapter_path == NULL || text_out == NULL) {
        return -1;
    }

    *text_out = NULL;

    if (build_chapter_text_map(epub_path, chapter_path, &map) != 0) {
        return -1;
    }

    *text_out = map.text;
    map.text = NULL;
    chapter_text_map_free(&map);
    return 0;
}

int epub_build_local_cfi(const char *epub_path,
                         const char *chapter_path,
                         size_t char_offset,
                         char *local_cfi_out,
                         size_t local_cfi_out_size) {
    ChapterTextMap map;
    int rc;

    if (epub_path == NULL || chapter_path == NULL || local_cfi_out == NULL || local_cfi_out_size == 0) {
        return -1;
    }

    local_cfi_out[0] = '\0';
    if (build_chapter_text_map(epub_path, chapter_path, &map) != 0) {
        return -1;
    }

    rc = chapter_text_map_cfi_for_offset(&map, char_offset, local_cfi_out, local_cfi_out_size);
    chapter_text_map_free(&map);
    return rc;
}

int epub_offset_from_local_cfi(const char *epub_path,
                               const char *chapter_path,
                               const char *local_cfi,
                               size_t *char_offset_out) {
    ChapterTextMap map;
    int rc;

    if (epub_path == NULL || chapter_path == NULL || local_cfi == NULL || char_offset_out == NULL) {
        return -1;
    }

    if (build_chapter_text_map(epub_path, chapter_path, &map) != 0) {
        return -1;
    }

    rc = chapter_text_map_offset_for_cfi(&map, local_cfi, char_offset_out);
    chapter_text_map_free(&map);
    return rc;
}

int epub_extract_links(const char *epub_path,
                        const char *chapter_path,
                        EpubLink *links_out,
                        size_t max_links,
                        size_t *link_count_out) {
    xmlDocPtr doc = NULL;
    xmlNode *root;
    xmlNode *body;
    size_t count = 0;
    int rc;

    if (link_count_out == NULL || max_links == 0 || links_out == NULL || epub_path == NULL ||
        chapter_path == NULL) {
        return -1;
    }

    *link_count_out = 0;

    if (load_chapter_document(epub_path, chapter_path, &doc) != 0) {
        return -1;
    }

    root = xmlDocGetRootElement(doc);
    body = find_first_element(root, "body");
    if (body == NULL) {
        body = root;
    }

    if (body == NULL) {
        xmlFreeDoc(doc);
        return -1;
    }

    rc = collect_links_from_nodes(body, links_out, max_links, &count);
    xmlFreeDoc(doc);

    if (rc < 0) {
        return -1;
    }

    *link_count_out = count;
    return 0;
}

int epub_extract_images(const char *epub_path,
                        const char *chapter_path,
                        EpubImage *images_out,
                        size_t max_images,
                        size_t *image_count_out) {
    xmlDocPtr doc = NULL;
    xmlNode *root;
    xmlNode *body;
    size_t count = 0;
    int rc;

    if (image_count_out == NULL || max_images == 0 || images_out == NULL || epub_path == NULL ||
        chapter_path == NULL) {
        return -1;
    }

    *image_count_out = 0;

    if (load_chapter_document(epub_path, chapter_path, &doc) != 0) {
        return -1;
    }

    root = xmlDocGetRootElement(doc);
    body = find_first_element(root, "body");
    if (body == NULL) {
        body = root;
    }

    if (body == NULL) {
        xmlFreeDoc(doc);
        return -1;
    }

    rc = collect_images_from_nodes(body, chapter_path, images_out, max_images, &count);
    xmlFreeDoc(doc);

    if (rc < 0) {
        return -1;
    }

    *image_count_out = count;
    return 0;
}

int epub_read_asset_bytes(const char *epub_path,
                          const char *asset_path,
                          unsigned char **data_out,
                          size_t *size_out) {
    int zip_error = 0;
    zip_t *archive;
    char *buffer = NULL;
    size_t size = 0;
    int rc;

    if (epub_path == NULL || asset_path == NULL || data_out == NULL) {
        return -1;
    }

    *data_out = NULL;
    if (size_out != NULL) {
        *size_out = 0;
    }

    archive = zip_open(epub_path, ZIP_RDONLY, &zip_error);
    if (archive == NULL) {
        return -1;
    }

    rc = read_zip_entry(archive, asset_path, &buffer, &size);
    if (rc != 0 && asset_path[0] == '/') {
        rc = read_zip_entry(archive, asset_path + 1, &buffer, &size);
    }

    zip_close(archive);

    if (rc != 0 || buffer == NULL) {
        free(buffer);
        return -1;
    }

    *data_out = (unsigned char *)buffer;
    if (size_out != NULL) {
        *size_out = size;
    }
    return 0;
}

int epub_resolve_href_target(const EpubBook *book,
                             const char *source_chapter_path,
                             const char *href,
                             size_t *chapter_idx_out,
                             char *local_cfi_out,
                             size_t local_cfi_out_size) {
    char base_dir[PATH_MAX_LEN];
    char href_path[PATH_MAX_LEN];
    char frag[PATH_MAX_LEN];
    char chapter_path[PATH_MAX_LEN];
    int idx;

    if (book == NULL || source_chapter_path == NULL || href == NULL || chapter_idx_out == NULL ||
        local_cfi_out == NULL || local_cfi_out_size == 0) {
        return -1;
    }

    *chapter_idx_out = 0;
    local_cfi_out[0] = '\0';

    if (is_external_href(href)) {
        return -1;
    }

    split_href_parts(href, href_path, sizeof(href_path), frag, sizeof(frag));
    decode_percent_inplace(href_path);
    decode_percent_inplace(frag);

    if (href_path[0] == '\0') {
        copy_safe(chapter_path, sizeof(chapter_path), source_chapter_path);
    } else {
        get_parent_dir(source_chapter_path, base_dir, sizeof(base_dir));
        join_archive_path(base_dir, href_path, chapter_path, sizeof(chapter_path));
    }

    idx = chapter_index_for_path(book, chapter_path);
    if (idx < 0) {
        return -1;
    }

    *chapter_idx_out = (size_t)idx;

    normalize_anchor_id(frag);
    if (frag[0] != '\0' && is_safe_assertion_id(frag)) {
        snprintf(local_cfi_out, local_cfi_out_size, "/4[%s]:0", frag);
    } else {
        copy_safe(local_cfi_out, local_cfi_out_size, "/4:0");
    }

    return 0;
}

int epub_find_special_chapter(const char *epub_path,
                              const EpubBook *book,
                              const char *kind,
                              size_t *chapter_idx_out) {
    size_t i;

    if (book == NULL || kind == NULL || chapter_idx_out == NULL) {
        return -1;
    }

    if (book->chapter_count == 0) {
        return -1;
    }

    for (i = 0; i < book->chapter_count; ++i) {
        if (chapter_matches_kind(book->chapter_paths[i], kind)) {
            *chapter_idx_out = i;
            return 0;
        }
    }

    if (CASECMP(kind, "toc") == 0 && epub_path != NULL) {
        size_t best_idx = 0;
        size_t best_score = 0;

        for (i = 0; i < book->chapter_count; ++i) {
            size_t score = count_internal_links(epub_path, book, i);
            if (score > best_score) {
                best_score = score;
                best_idx = i;
            }
        }

        if (best_score >= 3) {
            *chapter_idx_out = best_idx;
            return 0;
        }
    }

    if (CASECMP(kind, "index") == 0 && epub_path != NULL) {
        for (i = 0; i < book->chapter_count; ++i) {
            EpubLink links[EPUB_MAX_LINKS];
            size_t n = 0;
            size_t j;

            if (epub_extract_links(epub_path,
                                   book->chapter_paths[i],
                                   links,
                                   EPUB_MAX_LINKS,
                                   &n) != 0) {
                continue;
            }

            for (j = 0; j < n; ++j) {
                if (link_label_or_href_matches_kind(&links[j], kind)) {
                    size_t target_idx;
                    char local_cfi[CFI_MAX];
                    if (epub_resolve_href_target(book,
                                                 book->chapter_paths[i],
                                                 links[j].href,
                                                 &target_idx,
                                                 local_cfi,
                                                 sizeof(local_cfi)) == 0) {
                        *chapter_idx_out = target_idx;
                        return 0;
                    }
                }
            }
        }
    }

    return -1;
}

void epub_free_text(char *text) {
    free(text);
}

void epub_free_bytes(unsigned char *data) {
    free(data);
}
