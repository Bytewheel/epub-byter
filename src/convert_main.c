#include "library_actions.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

#if defined(BYTEWHEEL_HAVE_MUPDF)
#include <mupdf/fitz.h>
#endif

#if !defined(_WIN32)
#include <strings.h>
#include <unistd.h>
#endif

static void copy_safe(char *dst, size_t dst_size, const char *src) {
    if (dst == NULL || dst_size == 0) {
        return;
    }

    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static int run_command(const char *cmd) {
    int rc;

    if (cmd == NULL || cmd[0] == '\0') {
        return -1;
    }

    rc = system(cmd);
    if (rc != 0) {
        return -1;
    }
    return 0;
}

static void quote_path(const char *in, char *out, size_t out_size) {
    size_t i;
    size_t o = 0;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (in == NULL) {
        return;
    }

    if (o + 1 < out_size) {
        out[o++] = '\'';
    }
    for (i = 0; in[i] != '\0' && o + 5 < out_size; ++i) {
        if (in[i] == '\'') {
            out[o++] = '\'';
            out[o++] = '\\';
            out[o++] = '\'';
            out[o++] = '\'';
        } else {
            out[o++] = in[i];
        }
    }
    if (o + 1 < out_size) {
        out[o++] = '\'';
    }
    out[o] = '\0';
}

static int tool_exists(const char *name) {
    char name_q[128];
    char cmd[256];

    if (name == NULL || name[0] == '\0') {
        return 0;
    }

    quote_path(name, name_q, sizeof(name_q));
    snprintf(cmd, sizeof(cmd), "command -v %s >/dev/null 2>&1", name_q);
    return system(cmd) == 0;
}

static void trim_spaces_inplace(char *s) {
    size_t start;
    size_t end;

    if (s == NULL) {
        return;
    }

    start = 0;
    while (s[start] != '\0' && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n' || s[start] == '\r')) {
        start++;
    }

    end = strlen(s);
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r')) {
        end--;
    }

    if (start > 0) {
        memmove(s, s + start, end - start);
    }
    s[end - start] = '\0';
}

static int ci_equals(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return 0;
    }
#if defined(_WIN32)
    return _stricmp(a, b) == 0;
#else
    return strcasecmp(a, b) == 0;
#endif
}

static int looks_generic_text(const char *s) {
    if (s == NULL || s[0] == '\0') {
        return 1;
    }

    if (ci_equals(s, "index") ||
        ci_equals(s, "untitled") ||
        ci_equals(s, "unknown") ||
        ci_equals(s, "unknown author") ||
        ci_equals(s, "document") ||
        ci_equals(s, "book")) {
        return 1;
    }

    return 0;
}

static void derive_title_author_from_filename(const char *path,
                                              char *title_out,
                                              size_t title_out_size,
                                              char *author_out,
                                              size_t author_out_size) {
    const char *base;
    const char *dot;
    char stem[PATH_MAX_LEN];
    char *sep = NULL;
    size_t i;

    if (title_out == NULL || title_out_size == 0 || author_out == NULL || author_out_size == 0) {
        return;
    }

    title_out[0] = '\0';
    author_out[0] = '\0';

    if (path == NULL || path[0] == '\0') {
        return;
    }

    base = strrchr(path, '/');
    if (base != NULL) {
        base++;
    } else {
        base = path;
    }

#if defined(_WIN32)
    {
        const char *back = strrchr(base, '\\');
        if (back != NULL) {
            base = back + 1;
        }
    }
#endif

    copy_safe(stem, sizeof(stem), base);
    dot = strrchr(stem, '.');
    if (dot != NULL) {
        stem[(size_t)(dot - stem)] = '\0';
    }

    for (i = 0; stem[i] != '\0'; ++i) {
        if (stem[i] == '_') {
            stem[i] = ' ';
        }
    }

    for (i = 0; stem[i] != '\0'; ++i) {
        if (stem[i] == '-' && stem[i + 1] == ' ') {
            sep = &stem[i];
        }
    }

    if (sep != NULL && sep > stem && sep[1] == ' ' && sep[2] != '\0') {
        *sep = '\0';
        trim_spaces_inplace(stem);
        trim_spaces_inplace(sep + 2);
        copy_safe(title_out, title_out_size, stem);
        copy_safe(author_out, author_out_size, sep + 2);
    } else {
        trim_spaces_inplace(stem);
        copy_safe(title_out, title_out_size, stem);
    }
}

static int has_pdf_ext(const char *path) {
    const char *dot;

    if (path == NULL) {
        return 0;
    }

    dot = strrchr(path, '.');
    if (dot == NULL) {
        return 0;
    }

#if defined(_WIN32)
    return _stricmp(dot, ".pdf") == 0;
#else
    return strcasecmp(dot, ".pdf") == 0;
#endif
}

static int has_epub_ext(const char *path) {
    const char *dot;

    if (path == NULL) {
        return 0;
    }

    dot = strrchr(path, '.');
    if (dot == NULL) {
        return 0;
    }

#if defined(_WIN32)
    return _stricmp(dot, ".epub") == 0;
#else
    return strcasecmp(dot, ".epub") == 0;
#endif
}

static int make_absolute_path(const char *in_path,
                              char *out,
                              size_t out_size) {
#if defined(_WIN32)
    copy_safe(out, out_size, in_path);
    return 0;
#else
    char cwd[PATH_MAX_LEN];

    if (in_path == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    if (in_path[0] == '/') {
        copy_safe(out, out_size, in_path);
        return 0;
    }

    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        return -1;
    }

    if (snprintf(out, out_size, "%s/%s", cwd, in_path) < 0) {
        return -1;
    }

    return 0;
#endif
}

static int replace_or_append_ext(const char *in_path,
                                 const char *new_ext,
                                 char *out,
                                 size_t out_size) {
    const char *dot;
    size_t base_len;

    if (in_path == NULL || new_ext == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    dot = strrchr(in_path, '.');
    if (dot != NULL) {
        base_len = (size_t)(dot - in_path);
    } else {
        base_len = strlen(in_path);
    }

    if (base_len + strlen(new_ext) + 1 > out_size) {
        return -1;
    }

    memcpy(out, in_path, base_len);
    out[base_len] = '\0';
    strcat(out, new_ext);
    return 0;
}

static int read_file_bytes(const char *path,
                           unsigned char **data_out,
                           size_t *size_out) {
    FILE *f;
    unsigned char *buf;
    size_t len = 0;
    size_t cap = 65536;

    if (path == NULL || data_out == NULL || size_out == NULL) {
        return -1;
    }

    *data_out = NULL;
    *size_out = 0;

    f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }

    buf = (unsigned char *)malloc(cap);
    if (buf == NULL) {
        fclose(f);
        return -1;
    }

    while (1) {
        size_t n;

        if (len == cap) {
            unsigned char *grown;
            size_t new_cap = cap * 2;
            grown = (unsigned char *)realloc(buf, new_cap);
            if (grown == NULL) {
                free(buf);
                fclose(f);
                return -1;
            }
            buf = grown;
            cap = new_cap;
        }

        n = fread(buf + len, 1, cap - len, f);
        if (n > 0) {
            len += n;
        }

        if (n == 0) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return -1;
            }
            break;
        }
    }

    fclose(f);
    *data_out = buf;
    *size_out = len;
    return 0;
}

static int zip_add_buffer(zip_t *archive,
                          const char *name,
                          const void *data,
                          size_t size,
                          zip_int64_t *index_out) {
    zip_source_t *src;
    zip_int64_t idx;

    if (archive == NULL || name == NULL || data == NULL) {
        return -1;
    }

    src = zip_source_buffer(archive, data, size, 0);
    if (src == NULL) {
        return -1;
    }

    idx = zip_file_add(archive, name, src, ZIP_FL_ENC_UTF_8);
    if (idx < 0) {
        zip_source_free(src);
        return -1;
    }

    if (index_out != NULL) {
        *index_out = idx;
    }
    return 0;
}

static int write_epub_archive(const char *out_path,
                              const char *title,
                              const char *author,
                              const unsigned char *xhtml_data,
                              size_t xhtml_size) {
    int zerr = 0;
    zip_t *archive;
    zip_int64_t mimetype_idx;
    char escaped_title[512];
    char escaped_author[512];
    char content_opf[2048];
    static const char *mimetype = "application/epub+zip";
    static const char *container_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<container version=\"1.0\" "
        "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "  <rootfiles>\n"
        "    <rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/>\n"
        "  </rootfiles>\n"
        "</container>\n";
    size_t i;
    size_t o;

    if (title == NULL || title[0] == '\0') {
        title = "Converted PDF";
    }
    if (author == NULL || author[0] == '\0') {
        author = "Unknown Author";
    }

    o = 0;
    for (i = 0; title[i] != '\0' && o + 6 < sizeof(escaped_title); ++i) {
        switch (title[i]) {
            case '&': memcpy(escaped_title + o, "&amp;", 5); o += 5; break;
            case '<': memcpy(escaped_title + o, "&lt;", 4); o += 4; break;
            case '>': memcpy(escaped_title + o, "&gt;", 4); o += 4; break;
            case '"': memcpy(escaped_title + o, "&quot;", 6); o += 6; break;
            case '\'': memcpy(escaped_title + o, "&apos;", 6); o += 6; break;
            default: escaped_title[o++] = title[i]; break;
        }
    }
    escaped_title[o] = '\0';

    o = 0;
    for (i = 0; author[i] != '\0' && o + 6 < sizeof(escaped_author); ++i) {
        switch (author[i]) {
            case '&': memcpy(escaped_author + o, "&amp;", 5); o += 5; break;
            case '<': memcpy(escaped_author + o, "&lt;", 4); o += 4; break;
            case '>': memcpy(escaped_author + o, "&gt;", 4); o += 4; break;
            case '"': memcpy(escaped_author + o, "&quot;", 6); o += 6; break;
            case '\'': memcpy(escaped_author + o, "&apos;", 6); o += 6; break;
            default: escaped_author[o++] = author[i]; break;
        }
    }
    escaped_author[o] = '\0';

    snprintf(content_opf,
             sizeof(content_opf),
             "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
             "<package xmlns=\"http://www.idpf.org/2007/opf\" "
             "version=\"2.0\" unique-identifier=\"bookid\">\n"
             "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
             "    <dc:title>%s</dc:title>\n"
             "    <dc:creator>%s</dc:creator>\n"
             "    <dc:identifier id=\"bookid\">bytewheel:pdf2epub</dc:identifier>\n"
             "    <dc:language>en</dc:language>\n"
             "  </metadata>\n"
             "  <manifest>\n"
             "    <item id=\"chap1\" href=\"chapter1.xhtml\" "
             "media-type=\"application/xhtml+xml\"/>\n"
             "  </manifest>\n"
             "  <spine>\n"
             "    <itemref idref=\"chap1\"/>\n"
             "  </spine>\n"
             "</package>\n",
             escaped_title,
             escaped_author);

    if (out_path == NULL || xhtml_data == NULL || xhtml_size == 0) {
        return -1;
    }

    archive = zip_open(out_path, ZIP_CREATE | ZIP_TRUNCATE, &zerr);
    if (archive == NULL) {
        return -1;
    }

    if (zip_add_buffer(archive,
                       "mimetype",
                       mimetype,
                       strlen(mimetype),
                       &mimetype_idx) != 0) {
        zip_discard(archive);
        return -1;
    }

    if (zip_set_file_compression(archive, mimetype_idx, ZIP_CM_STORE, 0) != 0) {
        zip_discard(archive);
        return -1;
    }

    if (zip_add_buffer(archive,
                       "META-INF/container.xml",
                       container_xml,
                       strlen(container_xml),
                       NULL) != 0 ||
        zip_add_buffer(archive,
                       "OEBPS/content.opf",
                       content_opf,
                       strlen(content_opf),
                       NULL) != 0 ||
        zip_add_buffer(archive,
                       "OEBPS/chapter1.xhtml",
                       xhtml_data,
                       xhtml_size,
                       NULL) != 0) {
        zip_discard(archive);
        return -1;
    }

    if (zip_close(archive) != 0) {
        zip_discard(archive);
        return -1;
    }

    return 0;
}

#if defined(BYTEWHEEL_HAVE_MUPDF)
static int convert_epub_to_pdf_mupdf(const char *in_path, const char *out_path) {
    fz_context *ctx = NULL;
    fz_document *doc = NULL;
    fz_document_writer *writer = NULL;
    int rc = -1;

    ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
    if (ctx == NULL) {
        return -1;
    }

    fz_var(doc);
    fz_var(writer);

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, in_path);
        writer = fz_new_document_writer(ctx, out_path, "pdf", NULL);
        fz_write_document(ctx, writer, doc);
        fz_close_document_writer(ctx, writer);
        rc = 0;
    }
    fz_always(ctx) {
        if (writer != NULL) {
            fz_drop_document_writer(ctx, writer);
        }
        if (doc != NULL) {
            fz_drop_document(ctx, doc);
        }
    }
    fz_catch(ctx) {
        rc = -1;
    }

    fz_drop_context(ctx);
    return rc;
}

static int convert_pdf_to_xhtml_mupdf(const char *in_path, const char *xhtml_out_path) {
    fz_context *ctx = NULL;
    fz_document *doc = NULL;
    fz_document_writer *writer = NULL;
    int pages;
    int i;
    int rc = -1;

    ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
    if (ctx == NULL) {
        return -1;
    }

    fz_var(doc);
    fz_var(writer);

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, in_path);
        pages = fz_count_pages(ctx, doc);
        writer = fz_new_document_writer(ctx, xhtml_out_path, "xhtml", NULL);

        for (i = 0; i < pages; ++i) {
            fz_page *page = NULL;
            fz_device *dev = NULL;
            fz_rect box;

            fz_var(page);
            fz_var(dev);

            fz_try(ctx) {
                page = fz_load_page(ctx, doc, i);
                box = fz_bound_page(ctx, page);
                dev = fz_begin_page(ctx, writer, box);
                fz_run_page(ctx, page, dev, fz_identity, NULL);
                fz_end_page(ctx, writer);
            }
            fz_always(ctx) {
                if (page != NULL) {
                    fz_drop_page(ctx, page);
                }
            }
            fz_catch(ctx) {
                fz_rethrow(ctx);
            }
        }

        fz_close_document_writer(ctx, writer);
        rc = 0;
    }
    fz_always(ctx) {
        if (writer != NULL) {
            fz_drop_document_writer(ctx, writer);
        }
        if (doc != NULL) {
            fz_drop_document(ctx, doc);
        }
    }
    fz_catch(ctx) {
        rc = -1;
    }

    fz_drop_context(ctx);
    return rc;
}
#endif

static int detect_pdf_metadata(const char *pdf_path,
                               char *title_out,
                               size_t title_out_size,
                               char *author_out,
                               size_t author_out_size) {
    char meta_title[TITLE_MAX];
    char meta_author[AUTHOR_MAX];
    char meta_creator[AUTHOR_MAX];
    char meta_producer[AUTHOR_MAX];
    char file_title[TITLE_MAX];
    char file_author[AUTHOR_MAX];

    if (title_out == NULL || title_out_size == 0 || author_out == NULL || author_out_size == 0) {
        return -1;
    }

    title_out[0] = '\0';
    author_out[0] = '\0';
    meta_title[0] = '\0';
    meta_author[0] = '\0';
    meta_creator[0] = '\0';
    meta_producer[0] = '\0';

    derive_title_author_from_filename(pdf_path,
                                      file_title,
                                      sizeof(file_title),
                                      file_author,
                                      sizeof(file_author));

#if defined(BYTEWHEEL_HAVE_MUPDF)
    {
        fz_context *ctx = NULL;
        fz_document *doc = NULL;

        ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
        if (ctx != NULL) {
            fz_var(doc);
            fz_try(ctx) {
                fz_register_document_handlers(ctx);
                doc = fz_open_document(ctx, pdf_path);
                (void)fz_lookup_metadata(ctx, doc, FZ_META_INFO_TITLE, meta_title, sizeof(meta_title));
                (void)fz_lookup_metadata(ctx, doc, FZ_META_INFO_AUTHOR, meta_author, sizeof(meta_author));
                (void)fz_lookup_metadata(ctx, doc, FZ_META_INFO_CREATOR, meta_creator, sizeof(meta_creator));
                (void)fz_lookup_metadata(ctx, doc, FZ_META_INFO_PRODUCER, meta_producer, sizeof(meta_producer));
            }
            fz_always(ctx) {
                if (doc != NULL) {
                    fz_drop_document(ctx, doc);
                }
            }
            fz_catch(ctx) {
                meta_title[0] = '\0';
                meta_author[0] = '\0';
                meta_creator[0] = '\0';
                meta_producer[0] = '\0';
            }
            fz_drop_context(ctx);
        }
    }
#endif

    trim_spaces_inplace(meta_title);
    trim_spaces_inplace(meta_author);
    trim_spaces_inplace(meta_creator);
    trim_spaces_inplace(meta_producer);
    trim_spaces_inplace(file_title);
    trim_spaces_inplace(file_author);

    if (meta_title[0] != '\0' && !looks_generic_text(meta_title)) {
        copy_safe(title_out, title_out_size, meta_title);
    } else if (file_title[0] != '\0') {
        copy_safe(title_out, title_out_size, file_title);
    } else {
        copy_safe(title_out, title_out_size, "Converted PDF");
    }

    if (meta_author[0] != '\0' &&
        !looks_generic_text(meta_author) &&
        !ci_equals(meta_author, meta_creator) &&
        !ci_equals(meta_author, meta_producer)) {
        copy_safe(author_out, author_out_size, meta_author);
    } else if (file_author[0] != '\0' && !looks_generic_text(file_author)) {
        copy_safe(author_out, author_out_size, file_author);
    } else {
        copy_safe(author_out, author_out_size, "Unknown Author");
    }

    return 0;
}

static const char *replacement_for_codepoint(unsigned value, size_t *len_out) {
    if (len_out == NULL) {
        return NULL;
    }

    switch (value) {
        case 0xFFFD:
            *len_out = 1;
            return "f";
        case 0xFB00:
            *len_out = 2;
            return "ff";
        case 0xFB01:
            *len_out = 2;
            return "fi";
        case 0xFB02:
            *len_out = 2;
            return "fl";
        case 0xFB03:
            *len_out = 3;
            return "ffi";
        case 0xFB04:
            *len_out = 3;
            return "ffl";
        case 0xFB05:
        case 0xFB06:
            *len_out = 2;
            return "st";
        default:
            *len_out = 0;
            return NULL;
    }
}

static size_t sanitize_xhtml_text(unsigned char *data, size_t len) {
    size_t r = 0;
    size_t w = 0;

    if (data == NULL || len == 0) {
        return len;
    }

    while (r < len) {
        if (data[r] == '&' && r + 4 < len && data[r + 1] == '#') {
            size_t p = r + 2;
            int hex = 0;
            unsigned value = 0;
            size_t digits = 0;

            if (p < len && (data[p] == 'x' || data[p] == 'X')) {
                hex = 1;
                p++;
            }

            while (p < len && digits < 8) {
                unsigned d;
                if (hex) {
                    if (data[p] >= '0' && data[p] <= '9') {
                        d = (unsigned)(data[p] - '0');
                    } else if (data[p] >= 'a' && data[p] <= 'f') {
                        d = (unsigned)(10 + data[p] - 'a');
                    } else if (data[p] >= 'A' && data[p] <= 'F') {
                        d = (unsigned)(10 + data[p] - 'A');
                    } else {
                        break;
                    }
                    value = (value << 4) | d;
                } else {
                    if (data[p] < '0' || data[p] > '9') {
                        break;
                    }
                    d = (unsigned)(data[p] - '0');
                    value = value * 10U + d;
                }
                p++;
                digits++;
            }

            if (digits > 0 && p < len && data[p] == ';') {
                size_t rep_len = 0;
                const char *rep = replacement_for_codepoint(value, &rep_len);
                if (rep != NULL && rep_len > 0 && w + rep_len <= len) {
                    memcpy(data + w, rep, rep_len);
                    w += rep_len;
                    r = p + 1;
                    continue;
                }
            }
        }

        if (r + 3 <= len && data[r] == 0xEF && data[r + 1] == 0xBF && data[r + 2] == 0xBD) {
            data[w++] = 'f';
            r += 3;
            continue;
        }

        if (r + 3 <= len && data[r] == 0xEF && data[r + 1] == 0xAC && data[r + 2] >= 0x80 && data[r + 2] <= 0x86) {
            static const char *lig_repl[] = {"ff", "fi", "fl", "ffi", "ffl", "st", "st"};
            const char *rep = lig_repl[data[r + 2] - 0x80];
            size_t rep_len = strlen(rep);
            if (w + rep_len <= len) {
                memcpy(data + w, rep, rep_len);
                w += rep_len;
                r += 3;
                continue;
            }
        }

        data[w++] = data[r++];
    }

    return w;
}

static int convert_epub_to_pdf(const char *in_path, const char *out_path) {
#if defined(BYTEWHEEL_HAVE_MUPDF)
    if (convert_epub_to_pdf_mupdf(in_path, out_path) == 0) {
        return 0;
    }
#endif

    if (!tool_exists("mutool")) {
        return -1;
    }

    {
        char in_q[PATH_MAX_LEN * 2];
        char out_q[PATH_MAX_LEN * 2];
        char cmd[PATH_MAX_LEN * 6];

        quote_path(in_path, in_q, sizeof(in_q));
        quote_path(out_path, out_q, sizeof(out_q));
        snprintf(cmd,
                 sizeof(cmd),
                 "mutool convert -F pdf -o %s %s",
                 out_q,
                 in_q);
        return run_command(cmd);
    }
}

static int convert_pdf_to_epub(const char *in_path, const char *out_path) {
    char tmp_path[PATH_MAX_LEN];
    char title[TITLE_MAX];
    char author[AUTHOR_MAX];
    int fd = -1;
    unsigned char *chapter_bytes = NULL;
    size_t chapter_size = 0;
    int rc = -1;

#if defined(_WIN32)
    return -1;
#else
    if (snprintf(tmp_path, sizeof(tmp_path), "/tmp/bytewheel_xhtml_XXXXXX") < 0) {
        return -1;
    }
    fd = mkstemp(tmp_path);
    if (fd < 0) {
        return -1;
    }
    (void)close(fd);
    fd = -1;
#endif

#if defined(BYTEWHEEL_HAVE_MUPDF)
    if (convert_pdf_to_xhtml_mupdf(in_path, tmp_path) != 0)
#endif
    {
        if (!tool_exists("mutool")) {
            goto cleanup;
        }
        {
            char in_q[PATH_MAX_LEN * 2];
            char chapter_q[PATH_MAX_LEN * 2];
            char cmd[PATH_MAX_LEN * 6];

            quote_path(in_path, in_q, sizeof(in_q));
            quote_path(tmp_path, chapter_q, sizeof(chapter_q));
            snprintf(cmd,
                     sizeof(cmd),
                     "mutool convert -F xhtml -o %s %s",
                     chapter_q,
                     in_q);
            if (run_command(cmd) != 0) {
                goto cleanup;
            }
        }
    }

    if (read_file_bytes(tmp_path, &chapter_bytes, &chapter_size) != 0) {
        goto cleanup;
    }

    chapter_size = sanitize_xhtml_text(chapter_bytes, chapter_size);

    if (detect_pdf_metadata(in_path, title, sizeof(title), author, sizeof(author)) != 0) {
        copy_safe(title, sizeof(title), "Converted PDF");
        copy_safe(author, sizeof(author), "Unknown Author");
    }

    if (write_epub_archive(out_path, title, author, chapter_bytes, chapter_size) != 0) {
        goto cleanup;
    }

    rc = 0;

cleanup:
    if (fd >= 0) {
        (void)close(fd);
    }
    (void)remove(tmp_path);
    free(chapter_bytes);
    return rc;
}

int main(int argc, char **argv) {
    char in_path[PATH_MAX_LEN];
    char out_path[PATH_MAX_LEN];
    char in_abs[PATH_MAX_LEN];
    char out_abs[PATH_MAX_LEN];

    if (argc != 4) {
        printf("Usage: bytewheel_convert <epub2pdf|pdf2epub> <input> <output>\n");
        return 1;
    }

    if (library_expand_user_path(argv[2], in_path, sizeof(in_path)) != 0 ||
        library_expand_user_path(argv[3], out_path, sizeof(out_path)) != 0) {
        fprintf(stderr, "Failed to expand paths.\n");
        return 1;
    }

    if (make_absolute_path(in_path, in_abs, sizeof(in_abs)) != 0 ||
        make_absolute_path(out_path, out_abs, sizeof(out_abs)) != 0) {
        fprintf(stderr, "Failed to build absolute paths.\n");
        return 1;
    }

    copy_safe(in_path, sizeof(in_path), in_abs);
    copy_safe(out_path, sizeof(out_path), out_abs);

    if (strcmp(argv[1], "epub2pdf") == 0) {
        if (!has_epub_ext(in_path) || !has_pdf_ext(out_path)) {
            fprintf(stderr, "Expected EPUB input and PDF output.\n");
            return 1;
        }

        if (convert_epub_to_pdf(in_path, out_path) != 0) {
            fprintf(stderr, "EPUB to PDF conversion failed.\n");
            return 1;
        }
        printf("Converted EPUB -> PDF: %s\n", out_path);
        return 0;
    }

    if (strcmp(argv[1], "pdf2epub") == 0) {
        if (!has_pdf_ext(in_path) || !has_epub_ext(out_path)) {
            fprintf(stderr, "Expected PDF input and EPUB output.\n");
            return 1;
        }

        if (convert_pdf_to_epub(in_path, out_path) != 0) {
            fprintf(stderr, "PDF to EPUB conversion failed.\n");
            return 1;
        }
        printf("Converted PDF -> EPUB: %s\n", out_path);
        return 0;
    }

    fprintf(stderr, "Unknown mode: %s\n", argv[1]);
    return 1;
}
