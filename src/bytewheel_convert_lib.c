#include "bytewheel_convert_lib.h"

#include "library.h"
#include "epub.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include <zip.h>

#if !defined(_WIN32)
#include <strings.h>
#include <unistd.h>
#endif

#if defined(BYTEWHEEL_HAVE_MUPDF)
#include <mupdf/fitz.h>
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

static int detect_pdf_metadata_pdfinfo(const char *pdf_path,
                                       char *title_out,
                                       size_t title_out_size,
                                       char *author_out,
                                       size_t author_out_size);

static int infer_pdf_author_from_first_page(const char *pdf_path,
                                            const char *title_hint,
                                            char *author_out,
                                            size_t author_out_size);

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

static int run_command(const char *cmd) {
    if (cmd == NULL || cmd[0] == '\0') {
        return -1;
    }

    return system(cmd) == 0 ? 0 : -1;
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
            unsigned char *grown = (unsigned char *)realloc(buf, cap * 2);
            if (grown == NULL) {
                free(buf);
                fclose(f);
                return -1;
            }
            buf = grown;
            cap *= 2;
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
    size_t i;
    size_t o;
    static const char *mimetype = "application/epub+zip";
    static const char *container_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "  <rootfiles>\n"
        "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
        "  </rootfiles>\n"
        "</container>\n";

    if (out_path == NULL || xhtml_data == NULL || xhtml_size == 0) {
        return -1;
    }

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
             "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"bookid\">\n"
             "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
             "    <dc:title>%s</dc:title>\n"
             "    <dc:creator>%s</dc:creator>\n"
             "    <dc:identifier id=\"bookid\">bytewheel:pdf2epub</dc:identifier>\n"
             "    <dc:language>en</dc:language>\n"
             "  </metadata>\n"
             "  <manifest>\n"
             "    <item id=\"chap1\" href=\"chapter1.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
             "  </manifest>\n"
             "  <spine>\n"
             "    <itemref idref=\"chap1\"/>\n"
             "  </spine>\n"
             "</package>\n",
             escaped_title,
             escaped_author);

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
    base = base != NULL ? base + 1 : path;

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
        fz_context *ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
        fz_document *doc = NULL;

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

    (void)detect_pdf_metadata_pdfinfo(pdf_path,
                                      meta_title,
                                      sizeof(meta_title),
                                      meta_author,
                                      sizeof(meta_author));

    trim_spaces_inplace(meta_title);
    trim_spaces_inplace(meta_author);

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
    } else if (infer_pdf_author_from_first_page(pdf_path, title_out, author_out, author_out_size) == 0 &&
               author_out[0] != '\0' && !looks_generic_text(author_out)) {
        /* author_out already set by heuristic inference */
    } else {
        copy_safe(author_out, author_out_size, "Unknown Author");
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

static int read_line(FILE *f, char *out, size_t out_size) {
    if (f == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    if (fgets(out, (int)out_size, f) == NULL) {
        return -1;
    }

    trim_spaces_inplace(out);
    return 0;
}

static int detect_pdf_metadata_pdfinfo(const char *pdf_path,
                                       char *title_out,
                                       size_t title_out_size,
                                       char *author_out,
                                       size_t author_out_size) {
#if defined(_WIN32)
    (void)pdf_path;
    (void)title_out;
    (void)title_out_size;
    (void)author_out;
    (void)author_out_size;
    return -1;
#else
    char path_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 3];
    FILE *pipe;
    char line[1024];

    if (pdf_path == NULL || title_out == NULL || title_out_size == 0 || author_out == NULL ||
        author_out_size == 0) {
        return -1;
    }

    if (!tool_exists("pdfinfo")) {
        return -1;
    }

    quote_path(pdf_path, path_q, sizeof(path_q));
    snprintf(cmd, sizeof(cmd), "pdfinfo %s", path_q);

    pipe = popen(cmd, "r");
    if (pipe == NULL) {
        return -1;
    }

    while (read_line(pipe, line, sizeof(line)) == 0) {
        char *value;

        if (starts_with_ci(line, "Title:")) {
            value = line + 6;
            trim_spaces_inplace(value);
            if (value[0] != '\0' && !looks_generic_text(value)) {
                copy_safe(title_out, title_out_size, value);
            }
        } else if (starts_with_ci(line, "Author:")) {
            value = line + 7;
            trim_spaces_inplace(value);
            if (value[0] != '\0' && !looks_generic_text(value)) {
                copy_safe(author_out, author_out_size, value);
            }
        }
    }

    (void)pclose(pipe);

    return 0;
#endif
}

static int contains_ci_substr(const char *s, const char *needle) {
    size_t i;

    if (s == NULL || needle == NULL || needle[0] == '\0') {
        return 0;
    }

    for (i = 0; s[i] != '\0'; ++i) {
        if (starts_with_ci(s + i, needle)) {
            return 1;
        }
    }

    return 0;
}

static void collapse_spaces_inplace(char *s) {
    size_t i;
    size_t o = 0;
    int prev_space = 1;

    if (s == NULL) {
        return;
    }

    for (i = 0; s[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (isspace(c)) {
            if (!prev_space) {
                s[o++] = ' ';
                prev_space = 1;
            }
        } else {
            s[o++] = (char)c;
            prev_space = 0;
        }
    }

    s[o] = '\0';
    trim_spaces_inplace(s);
}

static int line_looks_non_author(const char *line) {
    static const char *bad_phrases[] = {
        "copyright",
        "all rights reserved",
        "chapter",
        "contents",
        "table of contents",
        "published by",
        "publisher",
        "publications",
        "department",
        "special sales",
        "email",
        "po box",
        "road",
        "street",
        "avenue",
        "printed in",
        "development editor",
        "technical editor",
        "review editor",
        "project editor",
        "copy editor",
        "proofreader",
        "typesetter",
        "cover designer",
        "isbn",
        "edition",
        "www.",
        "http",
        "@",
        "mailto:",
        "figure",
        "appendix",
        "preface",
        "introduction"
    };
    size_t i;

    if (line == NULL || line[0] == '\0') {
        return 1;
    }

    for (i = 0; i < sizeof(bad_phrases) / sizeof(bad_phrases[0]); ++i) {
        if (contains_ci_substr(line, bad_phrases[i])) {
            return 1;
        }
    }

    return 0;
}

static int score_author_candidate_line(const char *line,
                                       const char *title_hint,
                                       int by_context_bonus,
                                       char *normalized_out,
                                       size_t normalized_out_size) {
    char work[AUTHOR_MAX];
    size_t i = 0;
    int words = 0;
    int cap_words = 0;
    int letters = 0;
    int digits = 0;
    int invalid = 0;
    int score;

    if (line == NULL || normalized_out == NULL || normalized_out_size == 0) {
        return -1;
    }

    normalized_out[0] = '\0';
    copy_safe(work, sizeof(work), line);
    trim_spaces_inplace(work);
    collapse_spaces_inplace(work);

    if (starts_with_ci(work, "written by ")) {
        memmove(work, work + 11, strlen(work + 11) + 1);
        by_context_bonus += 24;
    } else if (starts_with_ci(work, "by: ")) {
        memmove(work, work + 4, strlen(work + 4) + 1);
        by_context_bonus += 24;
    } else if (starts_with_ci(work, "by ")) {
        memmove(work, work + 3, strlen(work + 3) + 1);
        by_context_bonus += 24;
    }

    trim_spaces_inplace(work);
    collapse_spaces_inplace(work);

    if (work[0] == '\0' || strlen(work) > 96 || line_looks_non_author(work)) {
        return -1;
    }

    if (strchr(work, ':') != NULL) {
        return -1;
    }

    if (title_hint != NULL && title_hint[0] != '\0' &&
        (contains_ci_substr(work, title_hint) || contains_ci_substr(title_hint, work))) {
        return -1;
    }

    while (work[i] != '\0') {
        int token_letters = 0;
        int first_alpha = 0;

        while (work[i] == ' ') {
            i++;
        }
        if (work[i] == '\0') {
            break;
        }

        words++;

        while (work[i] != '\0' && work[i] != ' ') {
            unsigned char c = (unsigned char)work[i];
            if (isalpha(c)) {
                if (first_alpha == 0) {
                    first_alpha = c;
                }
                letters++;
                token_letters++;
            } else if (isdigit(c)) {
                digits++;
            } else if (c == '.' || c == ',' || c == '-' || c == '\'' || c == '&') {
                /* acceptable punctuation in names */
            } else {
                invalid++;
            }
            i++;
        }

        if (token_letters > 0 && isupper((unsigned char)first_alpha)) {
            cap_words++;
        }
    }

    if (words < 2 || words > 6 || letters < 4 || digits > 0 || invalid > 2) {
        return -1;
    }

    if (cap_words + 1 < words) {
        return -1;
    }

    score = words * 9 + cap_words * 6 + by_context_bonus;
    if (contains_ci_substr(work, " and ")) {
        score += 4;
    }
    if (contains_ci_substr(work, ", ")) {
        score += 3;
    }

    copy_safe(normalized_out, normalized_out_size, work);
    return score;
}

static int infer_author_from_text_block(const char *text,
                                        const char *title_hint,
                                        char *author_out,
                                        size_t author_out_size) {
    const char *p;
    int best_score = -1;
    char best_author[AUTHOR_MAX];
    int prev_line_was_by = 0;
    int lines_seen = 0;
    int title_context_window = 0;

    if (text == NULL || author_out == NULL || author_out_size == 0) {
        return -1;
    }

    best_author[0] = '\0';
    p = text;

    while (*p != '\0' && lines_seen < 80) {
        const char *line_start = p;
        const char *line_end = p;
        char line[256];
        char candidate[AUTHOR_MAX];
        size_t o = 0;
        int score;

        while (*line_end != '\0' && *line_end != '\n' && *line_end != '\r') {
            line_end++;
        }

        while (line_start < line_end && o + 1 < sizeof(line)) {
            unsigned char c = (unsigned char)*line_start++;
            if (c == '\t') {
                line[o++] = ' ';
            } else if (c >= 32 && c <= 126) {
                line[o++] = (char)c;
            } else {
                line[o++] = ' ';
            }
        }
        line[o] = '\0';
        trim_spaces_inplace(line);
        collapse_spaces_inplace(line);

        if (line[0] != '\0') {
            int bonus = prev_line_was_by ? 28 : 0;

            if (title_context_window > 0) {
                bonus += 72;
                title_context_window--;
            }

            score = score_author_candidate_line(line,
                                                title_hint,
                                                bonus,
                                                candidate,
                                                sizeof(candidate));
            if (score > best_score) {
                best_score = score;
                copy_safe(best_author, sizeof(best_author), candidate);
            }

            prev_line_was_by = ci_equals(line, "by") || ci_equals(line, "by:") ||
                               starts_with_ci(line, "written by");

            if (title_hint != NULL && title_hint[0] != '\0' && contains_ci_substr(line, title_hint)) {
                title_context_window = 3;
            }
            lines_seen++;
        }

        p = line_end;
        while (*p == '\n' || *p == '\r') {
            p++;
        }
    }

    if (best_score >= 30 && best_author[0] != '\0') {
        copy_safe(author_out, author_out_size, best_author);
        return 0;
    }

    return -1;
}

static int extract_first_page_text_mupdf(const char *pdf_path,
                                         char *out,
                                         size_t out_size) {
#if defined(BYTEWHEEL_HAVE_MUPDF)
    fz_context *ctx = NULL;
    fz_document *doc = NULL;
    int pages = 0;
    int page_limit = 0;
    int page_idx;
    size_t out_len = 0;
    int rc = -1;
    fz_stext_options opts;

    if (pdf_path == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    out[0] = '\0';
    memset(&opts, 0, sizeof(opts));
    opts.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_PARAGRAPH_BREAK;

    ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
    if (ctx == NULL) {
        return -1;
    }

    fz_var(doc);

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, pdf_path);
        pages = fz_count_pages(ctx, doc);
        if (pages < 1) {
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "pdf has no pages");
        }

        page_limit = pages < 4 ? pages : 4;

        for (page_idx = 0; page_idx < page_limit && out_len + 1 < out_size; ++page_idx) {
            fz_page *page = NULL;
            fz_stext_page *stext = NULL;
            fz_buffer *buf = NULL;
            const char *txt = NULL;
            size_t txt_len = 0;

            fz_var(page);
            fz_var(stext);
            fz_var(buf);

            fz_try(ctx) {
                page = fz_load_page(ctx, doc, page_idx);
                stext = fz_new_stext_page_from_page(ctx, page, &opts);
                buf = fz_new_buffer_from_stext_page(ctx, stext);
                txt = fz_string_from_buffer(ctx, buf);

                if (txt != NULL && txt[0] != '\0') {
                    txt_len = strlen(txt);
                    if (txt_len > out_size - out_len - 1) {
                        txt_len = out_size - out_len - 1;
                    }

                    if (txt_len > 0) {
                        memcpy(out + out_len, txt, txt_len);
                        out_len += txt_len;
                        if (out_len + 1 < out_size) {
                            out[out_len++] = '\n';
                        }
                        out[out_len] = '\0';
                    }
                }
            }
            fz_always(ctx) {
                if (buf != NULL) {
                    fz_drop_buffer(ctx, buf);
                }
                if (stext != NULL) {
                    fz_drop_stext_page(ctx, stext);
                }
                if (page != NULL) {
                    fz_drop_page(ctx, page);
                }
            }
            fz_catch(ctx) {
                fz_rethrow(ctx);
            }
        }

        if (out_len > 0) {
            rc = 0;
        }
    }
    fz_always(ctx) {
        if (doc != NULL) {
            fz_drop_document(ctx, doc);
        }
    }
    fz_catch(ctx) {
        rc = -1;
    }

    fz_drop_context(ctx);
    return rc;
#else
    (void)pdf_path;
    (void)out;
    (void)out_size;
    return -1;
#endif
}

static int read_text_from_command(const char *cmd, char *out, size_t out_size) {
#if defined(_WIN32)
    (void)cmd;
    (void)out;
    (void)out_size;
    return -1;
#else
    FILE *pipe;
    size_t len = 0;

    if (cmd == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    out[0] = '\0';
    pipe = popen(cmd, "r");
    if (pipe == NULL) {
        return -1;
    }

    while (len + 1 < out_size) {
        size_t n = fread(out + len, 1, out_size - len - 1, pipe);
        len += n;
        if (n == 0) {
            break;
        }
    }

    out[len] = '\0';
    (void)pclose(pipe);
    trim_spaces_inplace(out);
    return out[0] != '\0' ? 0 : -1;
#endif
}

static int extract_first_page_text_tool(const char *pdf_path,
                                        char *out,
                                        size_t out_size) {
#if defined(_WIN32)
    (void)pdf_path;
    (void)out;
    (void)out_size;
    return -1;
#else
    char path_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 4];

    if (pdf_path == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    quote_path(pdf_path, path_q, sizeof(path_q));

    if (tool_exists("pdftotext")) {
        snprintf(cmd, sizeof(cmd), "pdftotext -f 1 -l 4 %s -", path_q);
        if (read_text_from_command(cmd, out, out_size) == 0) {
            return 0;
        }
    }

    if (tool_exists("mutool")) {
        snprintf(cmd, sizeof(cmd), "mutool draw -F txt -i -o - %s 1-4 2>/dev/null", path_q);
        if (read_text_from_command(cmd, out, out_size) == 0) {
            return 0;
        }
    }

    return -1;
#endif
}

static int infer_pdf_author_from_first_page(const char *pdf_path,
                                            const char *title_hint,
                                            char *author_out,
                                            size_t author_out_size) {
    char text[32768];

    if (pdf_path == NULL || author_out == NULL || author_out_size == 0) {
        return -1;
    }

    text[0] = '\0';
    if (extract_first_page_text_mupdf(pdf_path, text, sizeof(text)) != 0 &&
        extract_first_page_text_tool(pdf_path, text, sizeof(text)) != 0) {
        return -1;
    }

    return infer_author_from_text_block(text, title_hint, author_out, author_out_size);
}

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} LineList;

static void line_list_free(LineList *list) {
    size_t i;

    if (list == NULL) {
        return;
    }

    for (i = 0; i < list->count; ++i) {
        free(list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static int line_list_push(LineList *list, const char *line) {
    char **grown;
    size_t new_cap;
    size_t len;
    char *copy;

    if (list == NULL || line == NULL) {
        return -1;
    }

    if (list->count == list->cap) {
        new_cap = list->cap == 0 ? 16 : list->cap * 2;
        grown = (char **)realloc(list->items, new_cap * sizeof(*grown));
        if (grown == NULL) {
            return -1;
        }
        list->items = grown;
        list->cap = new_cap;
    }

    len = strlen(line);
    copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return -1;
    }
    memcpy(copy, line, len + 1);

    list->items[list->count++] = copy;
    return 0;
}

static int line_has_alpha(const char *line) {
    size_t i;
    int alpha = 0;
    int vowel = 0;
    int digit = 0;
    int punct = 0;
    int visible = 0;

    if (line == NULL) {
        return 0;
    }

    for (i = 0; line[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)line[i];
        if (isalpha(c)) {
            alpha++;
            if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' ||
                c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U') {
                vowel++;
            }
            visible++;
        } else if (isdigit(c)) {
            digit++;
            visible++;
        } else if (ispunct(c)) {
            punct++;
            visible++;
        }
    }

    if (visible < 3) {
        return 0;
    }
    if (alpha < 3) {
        return 0;
    }
    if (alpha * 2 < visible) {
        return 0;
    }
    if (vowel == 0 && alpha > 4) {
        return 0;
    }
    if (punct > alpha && digit == 0) {
        return 0;
    }

    return 1;
}

static void normalize_line_ascii_inplace(char *line) {
    size_t i;
    size_t o;
    int prev_space = 1;

    if (line == NULL) {
        return;
    }

    for (i = 0, o = 0; line[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)line[i];
        if (c < 32) {
            continue;
        }
        if (c > 126) {
            if (!prev_space) {
                line[o++] = ' ';
                prev_space = 1;
            }
            continue;
        }

        if (isspace(c)) {
            if (!prev_space) {
                line[o++] = ' ';
                prev_space = 1;
            }
        } else {
            line[o++] = (char)c;
            prev_space = 0;
        }
    }

    line[o] = '\0';
    trim_spaces_inplace(line);
}

static int line_has_word_shape(const char *line) {
    size_t i = 0;
    int good_words = 0;

    if (line == NULL) {
        return 0;
    }

    while (line[i] != '\0') {
        int len = 0;
        int vowels = 0;

        while (line[i] != '\0' && !isalpha((unsigned char)line[i])) {
            i++;
        }

        while (line[i] != '\0' && isalpha((unsigned char)line[i])) {
            unsigned char c = (unsigned char)line[i];
            len++;
            if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' ||
                c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U' || c == 'y' || c == 'Y') {
                vowels++;
            }
            i++;
        }

        if (len >= 3 && vowels >= 1) {
            good_words++;
        }
    }

    return good_words >= 1;
}

static int is_pdf_whitespace(unsigned char c) {
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

static int is_pdf_delim(unsigned char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' ||
           c == '{' || c == '}' || c == '/' || c == '%';
}

static void decode_pdf_bytes_to_text(const unsigned char *bytes,
                                     size_t len,
                                     char *out,
                                     size_t out_size) {
    size_t i;
    size_t o = 0;
    int utf16_be = 0;
    int utf16_le = 0;

    if (out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (bytes == NULL || len == 0) {
        return;
    }

    if (len >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
        utf16_be = 1;
        i = 2;
    } else if (len >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        utf16_le = 1;
        i = 2;
    } else {
        i = 0;
        if (len >= 4 && bytes[0] == 0x00 && bytes[2] == 0x00) {
            utf16_be = 1;
        } else if (len >= 4 && bytes[1] == 0x00 && bytes[3] == 0x00) {
            utf16_le = 1;
        }
    }

    if (utf16_be || utf16_le) {
        while (i + 1 < len && o + 2 < out_size) {
            unsigned code;
            if (utf16_be) {
                code = ((unsigned)bytes[i] << 8) | (unsigned)bytes[i + 1];
            } else {
                code = ((unsigned)bytes[i + 1] << 8) | (unsigned)bytes[i];
            }
            i += 2;

            if (code == 0x2018 || code == 0x2019) {
                out[o++] = '\'';
            } else if (code == 0x201C || code == 0x201D) {
                out[o++] = '"';
            } else if (code == 0x2013 || code == 0x2014) {
                out[o++] = '-';
            } else if (code == 0x00A9) {
                out[o++] = 'c';
            } else if (code == 0xFB00) {
                out[o++] = 'f';
                if (o + 1 < out_size) {
                    out[o++] = 'f';
                }
            } else if (code == 0xFB01) {
                out[o++] = 'f';
                if (o + 1 < out_size) {
                    out[o++] = 'i';
                }
            } else if (code == 0xFB02) {
                out[o++] = 'f';
                if (o + 1 < out_size) {
                    out[o++] = 'l';
                }
            } else if (code == 0xFB03) {
                out[o++] = 'f';
                if (o + 2 < out_size) {
                    out[o++] = 'f';
                    out[o++] = 'i';
                }
            } else if (code == 0xFB04) {
                out[o++] = 'f';
                if (o + 2 < out_size) {
                    out[o++] = 'f';
                    out[o++] = 'l';
                }
            } else if (code >= 32 && code <= 126) {
                out[o++] = (char)code;
            } else if (code == '\n' || code == '\r' || code == '\t') {
                out[o++] = ' ';
            }
        }
        out[o] = '\0';
        return;
    }

    for (i = 0; i < len && o + 2 < out_size; ++i) {
        unsigned char b = bytes[i];
        if (b >= 32 && b <= 126) {
            out[o++] = (char)b;
        } else if (b == '\n' || b == '\r' || b == '\t') {
            out[o++] = ' ';
        } else if (b == 0x91 || b == 0x92) {
            out[o++] = '\'';
        } else if (b == 0x93 || b == 0x94) {
            out[o++] = '"';
        } else if (b == 0x96 || b == 0x97) {
            out[o++] = '-';
        }
    }
    out[o] = '\0';
}

static void parse_pdf_literal_text(const unsigned char *stream,
                                   size_t stream_len,
                                   size_t *idx,
                                   char *out,
                                   size_t out_size) {
    size_t i;
    size_t o = 0;
    int depth = 0;

    if (stream == NULL || idx == NULL || *idx >= stream_len || out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    i = *idx;
    if (stream[i] != '(') {
        return;
    }

    depth = 1;
    i++;
    while (i < stream_len && depth > 0 && o + 2 < out_size) {
        unsigned char c = stream[i++];

        if (c == '\\') {
            unsigned char n;
            if (i >= stream_len) {
                break;
            }
            n = stream[i++];
            if (n == 'n') {
                out[o++] = ' ';
            } else if (n == 'r') {
                out[o++] = ' ';
            } else if (n == 't') {
                out[o++] = ' ';
            } else if (n == 'b' || n == 'f') {
                out[o++] = ' ';
            } else if (n == '(' || n == ')' || n == '\\') {
                out[o++] = (char)n;
            } else if (n >= '0' && n <= '7') {
                int val = n - '0';
                int k;
                for (k = 0; k < 2 && i < stream_len && stream[i] >= '0' && stream[i] <= '7'; ++k) {
                    val = (val * 8) + (stream[i] - '0');
                    i++;
                }
                if (val >= 32 && val <= 126) {
                    out[o++] = (char)val;
                } else {
                    out[o++] = ' ';
                }
            } else if (n == '\n' || n == '\r') {
                if (n == '\r' && i < stream_len && stream[i] == '\n') {
                    i++;
                }
            } else {
                if (n >= 32 && n <= 126) {
                    out[o++] = (char)n;
                }
            }
            continue;
        }

        if (c == '(') {
            depth++;
            if (depth > 1) {
                out[o++] = '(';
            }
            continue;
        }

        if (c == ')') {
            depth--;
            if (depth > 0) {
                out[o++] = ')';
            }
            continue;
        }

        if (c >= 32 && c <= 126) {
            out[o++] = (char)c;
        } else if (c == '\n' || c == '\r' || c == '\t') {
            out[o++] = ' ';
        }
    }

    out[o] = '\0';
    *idx = i;
}

static void parse_pdf_hex_text(const unsigned char *stream,
                               size_t stream_len,
                               size_t *idx,
                               char *out,
                               size_t out_size) {
    unsigned char raw[4096];
    size_t raw_len = 0;
    size_t i;
    int hi = -1;

    if (stream == NULL || idx == NULL || *idx >= stream_len || out == NULL || out_size == 0) {
        return;
    }

    out[0] = '\0';
    i = *idx;
    if (stream[i] != '<') {
        return;
    }
    i++;

    while (i < stream_len && stream[i] != '>' && raw_len < sizeof(raw)) {
        unsigned char c = stream[i++];
        int v;

        if (is_pdf_whitespace(c)) {
            continue;
        }

        if (c >= '0' && c <= '9') {
            v = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            v = 10 + (c - 'a');
        } else if (c >= 'A' && c <= 'F') {
            v = 10 + (c - 'A');
        } else {
            continue;
        }

        if (hi < 0) {
            hi = v;
        } else {
            raw[raw_len++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }

    if (hi >= 0 && raw_len < sizeof(raw)) {
        raw[raw_len++] = (unsigned char)(hi << 4);
    }

    if (i < stream_len && stream[i] == '>') {
        i++;
    }

    decode_pdf_bytes_to_text(raw, raw_len, out, out_size);
    *idx = i;
}

static void text_line_append(char *line, size_t *line_len, const char *text) {
    size_t i;

    if (line == NULL || line_len == NULL || text == NULL) {
        return;
    }

    for (i = 0; text[i] != '\0' && *line_len + 2 < 4096; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (isspace(c)) {
            if (*line_len > 0 && line[*line_len - 1] != ' ') {
                line[(*line_len)++] = ' ';
            }
            continue;
        }
        line[(*line_len)++] = (char)c;
    }

    line[*line_len] = '\0';
}

static void text_line_flush(LineList *lines, char *line, size_t *line_len) {
    if (lines == NULL || line == NULL || line_len == NULL) {
        return;
    }

    line[*line_len] = '\0';
    trim_spaces_inplace(line);
    if (line[0] != '\0') {
        (void)line_list_push(lines, line);
    }
    line[0] = '\0';
    *line_len = 0;
}

static int try_zlib_decompress(const unsigned char *in,
                               size_t in_len,
                               unsigned char **out,
                               size_t *out_len) {
    z_stream zs;
    unsigned char *buf;
    size_t cap = in_len * 8 + 4096;
    int ret;

    if (in == NULL || in_len == 0 || out == NULL || out_len == NULL) {
        return -1;
    }

    *out = NULL;
    *out_len = 0;

    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) {
        return -1;
    }

    buf = (unsigned char *)malloc(cap);
    if (buf == NULL) {
        inflateEnd(&zs);
        return -1;
    }

    zs.next_in = (unsigned char *)in;
    zs.avail_in = (uInt)in_len;
    zs.next_out = buf;
    zs.avail_out = (uInt)cap;

    while ((ret = inflate(&zs, Z_NO_FLUSH)) == Z_OK) {
        if (zs.avail_out == 0) {
            unsigned char *grown;
            size_t used = zs.total_out;
            cap *= 2;
            grown = (unsigned char *)realloc(buf, cap);
            if (grown == NULL) {
                free(buf);
                inflateEnd(&zs);
                return -1;
            }
            buf = grown;
            zs.next_out = buf + used;
            zs.avail_out = (uInt)(cap - used);
        }
    }

    if (ret != Z_STREAM_END) {
        free(buf);
        inflateEnd(&zs);
        return -1;
    }

    *out_len = zs.total_out;
    *out = buf;
    inflateEnd(&zs);
    return 0;
}

static void append_text_lines_from_stream(const unsigned char *stream,
                                          size_t stream_len,
                                          LineList *lines) {
    size_t i = 0;
    int in_text = 0;
    char line[4096];
    size_t line_len = 0;

    if (stream == NULL || lines == NULL) {
        return;
    }

    line[0] = '\0';

    while (i < stream_len) {
        unsigned char c = stream[i];

        if (is_pdf_whitespace(c)) {
            i++;
            continue;
        }

        if (c == '%') {
            while (i < stream_len && stream[i] != '\n' && stream[i] != '\r') {
                i++;
            }
            continue;
        }

        if (c == '(') {
            char decoded[4096];
            parse_pdf_literal_text(stream, stream_len, &i, decoded, sizeof(decoded));
            if (in_text) {
                text_line_append(line, &line_len, decoded);
            }
            continue;
        }

        if (c == '<' && i + 1 < stream_len && stream[i + 1] != '<') {
            char decoded[4096];
            parse_pdf_hex_text(stream, stream_len, &i, decoded, sizeof(decoded));
            if (in_text) {
                text_line_append(line, &line_len, decoded);
            }
            continue;
        }

        if (c == '/' || c == '[' || c == ']' || c == '{' || c == '}' ||
            (c == '<' && i + 1 < stream_len && stream[i + 1] == '<') ||
            (c == '>' && i + 1 < stream_len && stream[i + 1] == '>')) {
            if ((c == '<' || c == '>') && i + 1 < stream_len && stream[i + 1] == c) {
                i += 2;
            } else {
                i++;
                if (c == '/') {
                    while (i < stream_len && !is_pdf_whitespace(stream[i]) && !is_pdf_delim(stream[i])) {
                        i++;
                    }
                }
            }
            continue;
        }

        if (!is_pdf_delim(c)) {
            char tok[32];
            size_t t = 0;

            while (i < stream_len && !is_pdf_whitespace(stream[i]) && !is_pdf_delim(stream[i]) && t + 1 < sizeof(tok)) {
                tok[t++] = (char)stream[i++];
            }
            tok[t] = '\0';

            if (strcmp(tok, "BT") == 0) {
                in_text = 1;
                line[0] = '\0';
                line_len = 0;
            } else if (strcmp(tok, "ET") == 0) {
                text_line_flush(lines, line, &line_len);
                in_text = 0;
            } else if (in_text &&
                       (strcmp(tok, "T*") == 0 || strcmp(tok, "Td") == 0 || strcmp(tok, "TD") == 0 ||
                        strcmp(tok, "Tm") == 0 || strcmp(tok, "'") == 0 || strcmp(tok, "\"") == 0)) {
                text_line_flush(lines, line, &line_len);
            }
            continue;
        }

        i++;
    }

    if (in_text) {
        text_line_flush(lines, line, &line_len);
    }
}

static int extract_pdf_text_lines_internal(const char *pdf_path, LineList *out_lines) {
    unsigned char *pdf_bytes = NULL;
    size_t pdf_len = 0;
    size_t pos = 0;

    if (pdf_path == NULL || out_lines == NULL) {
        return -1;
    }

    if (read_file_bytes(pdf_path, &pdf_bytes, &pdf_len) != 0) {
        return -1;
    }

    while (pos + 6 < pdf_len) {
        size_t s;
        int found = 0;

        for (s = pos; s + 6 < pdf_len; ++s) {
            if (pdf_bytes[s] == 's' && pdf_bytes[s + 1] == 't' && pdf_bytes[s + 2] == 'r' &&
                pdf_bytes[s + 3] == 'e' && pdf_bytes[s + 4] == 'a' && pdf_bytes[s + 5] == 'm') {
                found = 1;
                s += 6;
                while (s < pdf_len && (pdf_bytes[s] == '\r' || pdf_bytes[s] == '\n' || pdf_bytes[s] == ' ' ||
                                       pdf_bytes[s] == '\t')) {
                    s++;
                }
                pos = s;
                break;
            }
        }

        if (!found || pos >= pdf_len) {
            break;
        }

        {
            size_t e;
            for (e = pos; e + 9 < pdf_len; ++e) {
                if (pdf_bytes[e] == 'e' && pdf_bytes[e + 1] == 'n' && pdf_bytes[e + 2] == 'd' &&
                    pdf_bytes[e + 3] == 's' && pdf_bytes[e + 4] == 't' && pdf_bytes[e + 5] == 'r' &&
                    pdf_bytes[e + 6] == 'e' && pdf_bytes[e + 7] == 'a' && pdf_bytes[e + 8] == 'm') {
                    size_t raw_len = e - pos;
                    unsigned char *inflated = NULL;
                    size_t inflated_len = 0;

                    if (try_zlib_decompress(pdf_bytes + pos, raw_len, &inflated, &inflated_len) == 0) {
                        append_text_lines_from_stream(inflated, inflated_len, out_lines);
                        free(inflated);
                    } else {
                        append_text_lines_from_stream(pdf_bytes + pos, raw_len, out_lines);
                    }

                    pos = e + 9;
                    break;
                }
            }
        }
    }

    free(pdf_bytes);
    return 0;
}

static int extract_pdf_text_lines_mupdf(const char *pdf_path, LineList *out_lines) {
#if defined(BYTEWHEEL_HAVE_MUPDF)
    fz_context *ctx = NULL;
    fz_document *doc = NULL;
    int page_count = 0;
    int i;
    int rc = -1;
    fz_stext_options opts;

    if (pdf_path == NULL || out_lines == NULL) {
        return -1;
    }

    memset(&opts, 0, sizeof(opts));
    opts.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_PARAGRAPH_BREAK;

    ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
    if (ctx == NULL) {
        return -1;
    }

    fz_var(doc);

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, pdf_path);
        page_count = fz_count_pages(ctx, doc);

        for (i = 0; i < page_count; ++i) {
            fz_page *page = NULL;
            fz_stext_page *stext = NULL;
            fz_buffer *buf = NULL;
            const char *txt = NULL;
            size_t start = 0;
            size_t n = 0;

            fz_var(page);
            fz_var(stext);
            fz_var(buf);

            fz_try(ctx) {
                page = fz_load_page(ctx, doc, i);
                stext = fz_new_stext_page_from_page(ctx, page, &opts);
                buf = fz_new_buffer_from_stext_page(ctx, stext);
                txt = fz_string_from_buffer(ctx, buf);

                if (txt != NULL) {
                    n = strlen(txt);
                    while (start < n) {
                        size_t end = start;
                        char line[1024];
                        size_t len;

                        while (end < n && txt[end] != '\n' && txt[end] != '\r') {
                            end++;
                        }

                        len = end - start;
                        if (len >= sizeof(line)) {
                            len = sizeof(line) - 1;
                        }

                        memcpy(line, txt + start, len);
                        line[len] = '\0';
                        normalize_line_ascii_inplace(line);
                        if (line_has_alpha(line) && line_has_word_shape(line)) {
                            (void)line_list_push(out_lines, line);
                        }

                        while (end < n && (txt[end] == '\n' || txt[end] == '\r')) {
                            end++;
                        }
                        start = end;
                    }
                }
            }
            fz_always(ctx) {
                if (buf != NULL) {
                    fz_drop_buffer(ctx, buf);
                }
                if (stext != NULL) {
                    fz_drop_stext_page(ctx, stext);
                }
                if (page != NULL) {
                    fz_drop_page(ctx, page);
                }
            }
            fz_catch(ctx) {
                fz_rethrow(ctx);
            }
        }

        rc = 0;
    }
    fz_always(ctx) {
        if (doc != NULL) {
            fz_drop_document(ctx, doc);
        }
    }
    fz_catch(ctx) {
        rc = -1;
    }

    fz_drop_context(ctx);
    return rc;
#else
    (void)pdf_path;
    (void)out_lines;
    return -1;
#endif
}

static char *escape_xml_text(const char *s) {
    size_t i;
    size_t o = 0;
    size_t cap;
    char *out;

    if (s == NULL) {
        return NULL;
    }

    cap = strlen(s) * 6 + 1;
    out = (char *)malloc(cap);
    if (out == NULL) {
        return NULL;
    }

    for (i = 0; s[i] != '\0' && o + 6 < cap; ++i) {
        switch (s[i]) {
            case '&': memcpy(out + o, "&amp;", 5); o += 5; break;
            case '<': memcpy(out + o, "&lt;", 4); o += 4; break;
            case '>': memcpy(out + o, "&gt;", 4); o += 4; break;
            case '"': memcpy(out + o, "&quot;", 6); o += 6; break;
            case '\'': memcpy(out + o, "&apos;", 6); o += 6; break;
            default: out[o++] = s[i]; break;
        }
    }
    out[o] = '\0';
    return out;
}

static unsigned char *build_epub_xhtml_from_lines(const LineList *lines,
                                                   const char *title,
                                                   size_t *out_len) {
    size_t cap = 32768;
    size_t len = 0;
    size_t i;
    unsigned char *buf;
    char *esc_title;

    if (out_len == NULL) {
        return NULL;
    }

    *out_len = 0;
    esc_title = escape_xml_text(title != NULL ? title : "Converted PDF");
    if (esc_title == NULL) {
        return NULL;
    }

    buf = (unsigned char *)malloc(cap);
    if (buf == NULL) {
        free(esc_title);
        return NULL;
    }

    len += (size_t)snprintf((char *)buf + len,
                            cap - len,
                            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                            "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n"
                            "<head><title>%s</title></head>\n"
                            "<body><h1>%s</h1>\n",
                            esc_title,
                            esc_title);

    if (lines != NULL && lines->count > 0) {
        size_t added = 0;
        for (i = 0; i < lines->count; ++i) {
            char *esc = escape_xml_text(lines->items[i]);
            if (esc == NULL) {
                continue;
            }
            if (len + strlen(esc) + 32 >= cap) {
                unsigned char *grown;
                cap *= 2;
                grown = (unsigned char *)realloc(buf, cap);
                if (grown == NULL) {
                    free(esc);
                    break;
                }
                buf = grown;
            }
            len += (size_t)snprintf((char *)buf + len, cap - len, "<p>%s</p>\n", esc);
            added++;
            free(esc);
        }
        if (added == 0) {
            len += (size_t)snprintf((char *)buf + len,
                                    cap - len,
                                    "<p>This EPUB was generated by ByteWheel internal PDF->EPUB converter.</p>\n"
                                    "<p>Native extraction found no readable text in the PDF streams.</p>\n");
        }
    } else {
        len += (size_t)snprintf((char *)buf + len,
                                cap - len,
                                "<p>This EPUB was generated by ByteWheel internal PDF->EPUB converter.</p>\n"
                                "<p>Native extraction found no readable text in the PDF streams.</p>\n");
    }

    len += (size_t)snprintf((char *)buf + len, cap - len, "</body></html>\n");
    *out_len = len;
    free(esc_title);
    return buf;
}

static int extract_epub_text_for_internal_pdf(const char *epub_path,
                                              char *title_out,
                                              size_t title_out_size,
                                              char *author_out,
                                              size_t author_out_size,
                                              char *text_out,
                                              size_t text_out_size) {
    EpubBook book;
    size_t i;
    size_t o = 0;

    if (epub_path == NULL || title_out == NULL || author_out == NULL || text_out == NULL ||
        title_out_size == 0 || author_out_size == 0 || text_out_size == 0) {
        return -1;
    }

    title_out[0] = '\0';
    author_out[0] = '\0';
    text_out[0] = '\0';

    if (epub_load(epub_path, &book) != 0 || book.chapter_count == 0) {
        return -1;
    }

    copy_safe(title_out, title_out_size, book.title);
    copy_safe(author_out, author_out_size, book.author);

    for (i = 0; i < book.chapter_count && o + 4 < text_out_size; ++i) {
        char *chapter_text = NULL;
        size_t j;
        int in_space = 0;

        if (epub_read_chapter_text(epub_path, book.chapter_paths[i], &chapter_text) != 0 || chapter_text == NULL) {
            continue;
        }

        for (j = 0; chapter_text[j] != '\0' && o + 2 < text_out_size; ++j) {
            unsigned char c = (unsigned char)chapter_text[j];
            if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                if (!in_space) {
                    text_out[o++] = ' ';
                    in_space = 1;
                }
                continue;
            }
            if (isprint(c)) {
                text_out[o++] = (char)c;
                in_space = 0;
            }
        }

        epub_free_text(chapter_text);

        if (o + 2 < text_out_size) {
            text_out[o++] = '\n';
            text_out[o++] = '\n';
        }
    }

    text_out[o] = '\0';
    trim_spaces_inplace(text_out);
    return text_out[0] != '\0' ? 0 : -1;
}

static int append_pdf_content_line(char **content,
                                   size_t *content_len,
                                   size_t *content_cap,
                                   const char *line) {
    char escaped[1024];
    size_t i;
    size_t o = 0;

    if (content == NULL || content_len == NULL || content_cap == NULL || line == NULL) {
        return -1;
    }

    for (i = 0; line[i] != '\0' && o + 2 < sizeof(escaped); ++i) {
        char c = line[i];
        if (c == '(' || c == ')' || c == '\\') {
            escaped[o++] = '\\';
        }
        escaped[o++] = c;
    }
    escaped[o] = '\0';

    if (*content_len + o + 16 >= *content_cap) {
        char *grown;
        *content_cap *= 2;
        grown = (char *)realloc(*content, *content_cap);
        if (grown == NULL) {
            return -1;
        }
        *content = grown;
    }

    *content_len += (size_t)snprintf(*content + *content_len,
                                     *content_cap - *content_len,
                                     "(%s) Tj T* ",
                                     escaped);
    return 0;
}

static int append_pdf_wrapped_text(char **content,
                                   size_t *content_len,
                                   size_t *content_cap,
                                   const char *text,
                                   int max_lines,
                                   int *line_counter) {
    size_t i = 0;
    char line[256];
    size_t line_len = 0;

    if (content == NULL || content_len == NULL || content_cap == NULL || text == NULL ||
        line_counter == NULL) {
        return -1;
    }

    while (text[i] != '\0' && *line_counter < max_lines) {
        unsigned char c = (unsigned char)text[i++];

        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            line[line_len] = '\0';
            trim_spaces_inplace(line);
            if (line[0] != '\0') {
                if (append_pdf_content_line(content, content_len, content_cap, line) != 0) {
                    return -1;
                }
                (*line_counter)++;
            }
            line_len = 0;
            continue;
        }

        if (c < 32 || c > 126) {
            c = ' ';
        }

        if (line_len + 2 < sizeof(line)) {
            line[line_len++] = (char)c;
        }

        if (line_len >= 120) {
            line[line_len] = '\0';
            trim_spaces_inplace(line);
            if (line[0] != '\0') {
                if (append_pdf_content_line(content, content_len, content_cap, line) != 0) {
                    return -1;
                }
                (*line_counter)++;
            }
            line_len = 0;
        }
    }

    if (line_len > 0 && *line_counter < max_lines) {
        line[line_len] = '\0';
        trim_spaces_inplace(line);
        if (line[0] != '\0') {
            if (append_pdf_content_line(content, content_len, content_cap, line) != 0) {
                return -1;
            }
            (*line_counter)++;
        }
    }

    return 0;
}

static int write_simple_pdf_with_text(const char *out_pdf,
                                      const char *title,
                                      const char *author,
                                      const char *text) {
    FILE *f;
    char *safe_text = NULL;
    size_t i;
    size_t len;
    char *title_esc = NULL;
    char *author_esc = NULL;
    char *content = NULL;
    size_t content_cap = 32768;
    size_t content_len = 0;
    long xref;
    int rc = -1;

    if (out_pdf == NULL || title == NULL || author == NULL || text == NULL) {
        return -1;
    }

    len = strlen(text);
    if (len > 20000) {
        len = 20000;
    }
    safe_text = (char *)malloc(len + 1);
    if (safe_text == NULL) {
        goto cleanup;
    }
    memcpy(safe_text, text, len);
    safe_text[len] = '\0';

    title_esc = (char *)malloc(strlen(title) * 2 + 1);
    author_esc = (char *)malloc(strlen(author) * 2 + 1);
    if (title_esc == NULL || author_esc == NULL) {
        goto cleanup;
    }

    {
        size_t ti = 0;
        size_t to = 0;
        for (; title[ti] != '\0'; ++ti) {
            char c = title[ti];
            if (c == '(' || c == ')' || c == '\\') {
                title_esc[to++] = '\\';
            }
            title_esc[to++] = c;
        }
        title_esc[to] = '\0';
    }

    {
        size_t ai = 0;
        size_t ao = 0;
        for (; author[ai] != '\0'; ++ai) {
            char c = author[ai];
            if (c == '(' || c == ')' || c == '\\') {
                author_esc[ao++] = '\\';
            }
            author_esc[ao++] = c;
        }
        author_esc[ao] = '\0';
    }

    content = (char *)malloc(content_cap);
    if (content == NULL) {
        goto cleanup;
    }

    content_len += (size_t)snprintf(content + content_len,
                                    content_cap - content_len,
                                    "BT /F1 14 Tf 72 760 Td (%s) Tj T* /F1 11 Tf (%s) Tj T* T* ",
                                    title_esc,
                                    author_esc);

    {
        int rendered = 0;
        if (append_pdf_wrapped_text(&content,
                                    &content_len,
                                    &content_cap,
                                    safe_text,
                                    360,
                                    &rendered) != 0) {
            goto cleanup;
        }
    }

    content_len += (size_t)snprintf(content + content_len, content_cap - content_len, "ET\n");

    f = fopen(out_pdf, "wb");
    if (f == NULL) {
        goto cleanup;
    }

    fprintf(f, "%%PDF-1.4\n");
    fprintf(f, "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n");
    fprintf(f, "2 0 obj << /Type /Pages /Count 1 /Kids [3 0 R] >> endobj\n");
    fprintf(f, "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >> endobj\n");
    fprintf(f, "4 0 obj << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> endobj\n");
    fprintf(f, "5 0 obj << /Length %zu >> stream\n%sendstream endobj\n", content_len, content);
    xref = ftell(f);
    fprintf(f,
            "xref\n0 6\n"
            "0000000000 65535 f \n"
            "0000000010 00000 n \n"
            "0000000060 00000 n \n"
            "0000000117 00000 n \n"
            "0000000243 00000 n \n"
            "0000000313 00000 n \n"
            "trailer << /Size 6 /Root 1 0 R >>\n"
            "startxref\n%ld\n%%%%EOF\n",
            xref);
    fclose(f);
    f = NULL;
    rc = 0;

cleanup:
    if (f != NULL) {
        fclose(f);
    }
    free(safe_text);
    free(title_esc);
    free(author_esc);
    free(content);
    return rc;
}

int bw_detect_pdf_metadata(const char *in_pdf,
                           char *title_out,
                           size_t title_out_size,
                           char *author_out,
                           size_t author_out_size) {
    return detect_pdf_metadata(in_pdf,
                               title_out,
                               title_out_size,
                               author_out,
                               author_out_size);
}

int bw_pdf_page_count(const char *pdf_path, size_t *page_count_out) {
    if (pdf_path == NULL || page_count_out == NULL) {
        return -1;
    }

#if defined(BYTEWHEEL_HAVE_MUPDF)
    {
        fz_context *ctx = NULL;
        fz_document *doc = NULL;
        int pages = 0;
        int rc = -1;

        ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
        if (ctx == NULL) {
            return -1;
        }

        fz_var(doc);
        fz_try(ctx) {
            fz_register_document_handlers(ctx);
            doc = fz_open_document(ctx, pdf_path);
            pages = fz_count_pages(ctx, doc);
            rc = 0;
        }
        fz_always(ctx) {
            if (doc != NULL) {
                fz_drop_document(ctx, doc);
            }
        }
        fz_catch(ctx) {
            rc = -1;
        }
        fz_drop_context(ctx);

        if (rc == 0 && pages > 0) {
            *page_count_out = (size_t)pages;
            return 0;
        }
    }
#endif

    {
        LineList lines;
        memset(&lines, 0, sizeof(lines));
        if (extract_pdf_text_lines_internal(pdf_path, &lines) == 0 && lines.count > 0) {
            *page_count_out = 1;
            line_list_free(&lines);
            return 0;
        }
        line_list_free(&lines);
    }

    return -1;
}

int bw_pdf_read_page_text(const char *pdf_path,
                          size_t page_index,
                          char **text_out,
                          size_t *text_len_out) {
    if (pdf_path == NULL || text_out == NULL) {
        return -1;
    }

    *text_out = NULL;
    if (text_len_out != NULL) {
        *text_len_out = 0;
    }

#if defined(BYTEWHEEL_HAVE_MUPDF)
    {
        fz_context *ctx = NULL;
        fz_document *doc = NULL;
        fz_page *page = NULL;
        fz_stext_page *stext = NULL;
        fz_buffer *buf = NULL;
        const char *txt = NULL;
        char *out_copy = NULL;
        int pages = 0;
        int rc = -1;
        fz_stext_options opts;

        memset(&opts, 0, sizeof(opts));
        opts.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_PARAGRAPH_BREAK;

        ctx = fz_new_context(NULL, NULL, FZ_STORE_DEFAULT);
        if (ctx != NULL) {
            fz_var(doc);
            fz_var(page);
            fz_var(stext);
            fz_var(buf);

            fz_try(ctx) {
                fz_register_document_handlers(ctx);
                doc = fz_open_document(ctx, pdf_path);
                pages = fz_count_pages(ctx, doc);
                if ((int)page_index < 0 || (int)page_index >= pages) {
                    fz_throw(ctx, FZ_ERROR_ARGUMENT, "page index out of range");
                }
                page = fz_load_page(ctx, doc, (int)page_index);
                stext = fz_new_stext_page_from_page(ctx, page, &opts);
                buf = fz_new_buffer_from_stext_page(ctx, stext);
                txt = fz_string_from_buffer(ctx, buf);

                if (txt != NULL) {
                    size_t n = strlen(txt);
                    out_copy = (char *)malloc(n + 1);
                    if (out_copy == NULL) {
                        fz_throw(ctx, FZ_ERROR_GENERIC, "out of memory");
                    }
                    memcpy(out_copy, txt, n + 1);
                    normalize_line_ascii_inplace(out_copy);
                    *text_out = out_copy;
                    if (text_len_out != NULL) {
                        *text_len_out = strlen(out_copy);
                    }
                    rc = 0;
                }
            }
            fz_always(ctx) {
                if (buf != NULL) {
                    fz_drop_buffer(ctx, buf);
                }
                if (stext != NULL) {
                    fz_drop_stext_page(ctx, stext);
                }
                if (page != NULL) {
                    fz_drop_page(ctx, page);
                }
                if (doc != NULL) {
                    fz_drop_document(ctx, doc);
                }
            }
            fz_catch(ctx) {
                rc = -1;
            }

            fz_drop_context(ctx);
            if (rc == 0) {
                return 0;
            }
        }
    }
#endif

    if (page_index == 0) {
        LineList lines;
        unsigned char *xhtml = NULL;
        size_t xhtml_len = 0;
        char title[TITLE_MAX];
        char *out_copy = NULL;

        memset(&lines, 0, sizeof(lines));
        if (extract_pdf_text_lines_internal(pdf_path, &lines) != 0) {
            return -1;
        }

        if (detect_pdf_metadata(pdf_path, title, sizeof(title), title, sizeof(title)) != 0) {
            copy_safe(title, sizeof(title), "PDF Document");
        }

        xhtml = build_epub_xhtml_from_lines(&lines, title, &xhtml_len);
        line_list_free(&lines);
        if (xhtml == NULL || xhtml_len == 0) {
            free(xhtml);
            return -1;
        }

        out_copy = (char *)malloc(xhtml_len + 1);
        if (out_copy == NULL) {
            free(xhtml);
            return -1;
        }
        memcpy(out_copy, xhtml, xhtml_len);
        out_copy[xhtml_len] = '\0';
        free(xhtml);

        *text_out = out_copy;
        if (text_len_out != NULL) {
            *text_len_out = strlen(out_copy);
        }
        return 0;
    }

    return -1;
}

void bw_free_text(char *text) {
    free(text);
}

static int convert_epub_to_pdf_internal(const char *in_epub, const char *out_pdf) {
    char title[TITLE_MAX];
    char author[AUTHOR_MAX];
    char text[8192];

    if (in_epub == NULL || out_pdf == NULL) {
        return -1;
    }

    if (extract_epub_text_for_internal_pdf(in_epub,
                                           title,
                                           sizeof(title),
                                           author,
                                           sizeof(author),
                                           text,
                                           sizeof(text)) != 0) {
        copy_safe(title, sizeof(title), "EPUB Document");
        copy_safe(author, sizeof(author), "Unknown Author");
        copy_safe(text,
                  sizeof(text),
                  "ByteWheel internal EPUB->PDF converter extracted limited text for this file.");
    }

    return write_simple_pdf_with_text(out_pdf, title, author, text);
}

static int convert_pdf_to_epub_internal(const char *in_pdf,
                                        const char *out_epub,
                                        BwPdfToEpubInfo *info_out) {
    unsigned char *xhtml = NULL;
    size_t xhtml_len = 0;
    char title[256];
    char author[256];
    LineList lines;

    if (in_pdf == NULL || out_epub == NULL) {
        return -1;
    }

    memset(&lines, 0, sizeof(lines));

    if (detect_pdf_metadata(in_pdf, title, sizeof(title), author, sizeof(author)) != 0) {
        copy_safe(title, sizeof(title), "Converted PDF");
        copy_safe(author, sizeof(author), "Unknown Author");
    }

    normalize_line_ascii_inplace(title);
    normalize_line_ascii_inplace(author);
    trim_spaces_inplace(title);
    trim_spaces_inplace(author);
    if (title[0] == '\0' || looks_generic_text(title)) {
        copy_safe(title, sizeof(title), "Converted PDF");
    }
    if (author[0] == '\0' || looks_generic_text(author)) {
        copy_safe(author, sizeof(author), "Unknown Author");
    }

    if (extract_pdf_text_lines_mupdf(in_pdf, &lines) != 0 &&
        extract_pdf_text_lines_internal(in_pdf, &lines) != 0) {
        lines.count = 0;
    } else {
        size_t i;
        size_t o = 0;

        for (i = 0; i < lines.count; ++i) {
            normalize_line_ascii_inplace(lines.items[i]);
            if (!line_has_alpha(lines.items[i])) {
                free(lines.items[i]);
                continue;
            }
            if (!line_has_word_shape(lines.items[i])) {
                free(lines.items[i]);
                continue;
            }
            if (o != i) {
                lines.items[o] = lines.items[i];
            }
            o++;
        }
        lines.count = o;

        if (lines.count < 12) {
            line_list_free(&lines);
            memset(&lines, 0, sizeof(lines));
        }
    }

    xhtml = build_epub_xhtml_from_lines(&lines, title, &xhtml_len);
    if (xhtml == NULL) {
        line_list_free(&lines);
        return -1;
    }

    if (write_epub_archive(out_epub, title, author, xhtml, xhtml_len) != 0) {
        free(xhtml);
        line_list_free(&lines);
        return -1;
    }

    if (info_out != NULL) {
        info_out->backend_used = BW_CONVERT_BACKEND_INTERNAL;
        copy_safe(info_out->title, sizeof(info_out->title), title);
        copy_safe(info_out->author, sizeof(info_out->author), author);
    }

    free(xhtml);
    line_list_free(&lines);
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

static int convert_epub_to_pdf_mutool(const char *in_path, const char *out_path) {
    char in_q[PATH_MAX_LEN * 2];
    char out_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 6];

    if (!tool_exists("mutool")) {
        return -1;
    }

    quote_path(in_path, in_q, sizeof(in_q));
    quote_path(out_path, out_q, sizeof(out_q));
    snprintf(cmd,
             sizeof(cmd),
             "mutool convert -F pdf -o %s %s",
             out_q,
             in_q);
    return run_command(cmd);
}

static int convert_pdf_to_epub_mutool(const char *in_path,
                                      const char *out_path,
                                      BwPdfToEpubInfo *info_out) {
    char tmp_path[PATH_MAX_LEN];
    int fd = -1;
    unsigned char *chapter_bytes = NULL;
    size_t chapter_size = 0;
    char in_q[PATH_MAX_LEN * 2];
    char chapter_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 6];
    char title[256];
    char author[256];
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

    if (read_file_bytes(tmp_path, &chapter_bytes, &chapter_size) != 0) {
        goto cleanup;
    }

    chapter_size = sanitize_xhtml_text(chapter_bytes, chapter_size);
    if (detect_pdf_metadata(in_path, title, sizeof(title), author, sizeof(author)) != 0) {
        copy_safe(title, sizeof(title), "Converted PDF");
        copy_safe(author, sizeof(author), "Unknown Author");
    }

    normalize_line_ascii_inplace(title);
    normalize_line_ascii_inplace(author);
    trim_spaces_inplace(title);
    trim_spaces_inplace(author);
    if (title[0] == '\0' || looks_generic_text(title)) {
        copy_safe(title, sizeof(title), "Converted PDF");
    }
    if (author[0] == '\0' || looks_generic_text(author)) {
        copy_safe(author, sizeof(author), "Unknown Author");
    }

    if (write_epub_archive(out_path, title, author, chapter_bytes, chapter_size) != 0) {
        goto cleanup;
    }

    if (info_out != NULL) {
        info_out->backend_used = BW_CONVERT_BACKEND_MUTOOL;
        copy_safe(info_out->title, sizeof(info_out->title), title);
        copy_safe(info_out->author, sizeof(info_out->author), author);
    }

    rc = 0;

cleanup:
    if (fd >= 0) {
        (void)close(fd);
    }
    if (tmp_path[0] != '\0') {
        (void)remove(tmp_path);
    }
    free(chapter_bytes);
    return rc;
}

int bw_convert_epub_to_pdf(const char *in_epub,
                           const char *out_pdf,
                           BwConvertBackend preferred,
                           BwConvertBackend *backend_used_out) {
    BwConvertBackend order[3];
    size_t i;

    if (backend_used_out != NULL) {
        *backend_used_out = BW_CONVERT_BACKEND_AUTO;
    }

    if (in_epub == NULL || out_pdf == NULL) {
        return -1;
    }

    if (preferred == BW_CONVERT_BACKEND_INTERNAL) {
        order[0] = BW_CONVERT_BACKEND_INTERNAL;
        order[1] = BW_CONVERT_BACKEND_MUPDF;
        order[2] = BW_CONVERT_BACKEND_MUTOOL;
    } else if (preferred == BW_CONVERT_BACKEND_MUPDF) {
        order[0] = BW_CONVERT_BACKEND_MUPDF;
        order[1] = BW_CONVERT_BACKEND_MUTOOL;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    } else if (preferred == BW_CONVERT_BACKEND_MUTOOL) {
        order[0] = BW_CONVERT_BACKEND_MUTOOL;
        order[1] = BW_CONVERT_BACKEND_MUPDF;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    } else {
        order[0] = BW_CONVERT_BACKEND_MUPDF;
        order[1] = BW_CONVERT_BACKEND_MUTOOL;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    }

    for (i = 0; i < 3; ++i) {
        int rc = -1;
        BwConvertBackend b = order[i];

        if (b == BW_CONVERT_BACKEND_INTERNAL) {
            rc = convert_epub_to_pdf_internal(in_epub, out_pdf);
        } else if (b == BW_CONVERT_BACKEND_MUPDF) {
#if defined(BYTEWHEEL_HAVE_MUPDF)
            rc = convert_epub_to_pdf_mupdf(in_epub, out_pdf);
#endif
        } else if (b == BW_CONVERT_BACKEND_MUTOOL) {
            rc = convert_epub_to_pdf_mutool(in_epub, out_pdf);
        }

        if (rc == 0) {
            if (backend_used_out != NULL) {
                *backend_used_out = b;
            }
            return 0;
        }
    }

    return -1;
}

int bw_convert_pdf_to_epub(const char *in_pdf,
                           const char *out_epub,
                           BwConvertBackend preferred,
                           BwPdfToEpubInfo *info_out) {
    BwConvertBackend order[3];
    size_t i;

    if (info_out != NULL) {
        memset(info_out, 0, sizeof(*info_out));
        info_out->backend_used = BW_CONVERT_BACKEND_AUTO;
    }

    if (in_pdf == NULL || out_epub == NULL) {
        return -1;
    }

    if (preferred == BW_CONVERT_BACKEND_INTERNAL) {
        order[0] = BW_CONVERT_BACKEND_INTERNAL;
        order[1] = BW_CONVERT_BACKEND_MUPDF;
        order[2] = BW_CONVERT_BACKEND_MUTOOL;
    } else if (preferred == BW_CONVERT_BACKEND_MUPDF) {
        order[0] = BW_CONVERT_BACKEND_MUPDF;
        order[1] = BW_CONVERT_BACKEND_MUTOOL;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    } else if (preferred == BW_CONVERT_BACKEND_MUTOOL) {
        order[0] = BW_CONVERT_BACKEND_MUTOOL;
        order[1] = BW_CONVERT_BACKEND_MUPDF;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    } else {
        order[0] = BW_CONVERT_BACKEND_MUPDF;
        order[1] = BW_CONVERT_BACKEND_MUTOOL;
        order[2] = BW_CONVERT_BACKEND_INTERNAL;
    }

    for (i = 0; i < 3; ++i) {
        int rc = -1;
        BwConvertBackend b = order[i];
        BwPdfToEpubInfo local_info;

        memset(&local_info, 0, sizeof(local_info));
        local_info.backend_used = b;

        if (b == BW_CONVERT_BACKEND_INTERNAL) {
            rc = convert_pdf_to_epub_internal(in_pdf, out_epub, &local_info);
        } else if (b == BW_CONVERT_BACKEND_MUPDF || b == BW_CONVERT_BACKEND_MUTOOL) {
            rc = convert_pdf_to_epub_mutool(in_pdf, out_epub, &local_info);
            if (rc == 0 && b == BW_CONVERT_BACKEND_MUPDF && local_info.backend_used == BW_CONVERT_BACKEND_MUTOOL) {
#if defined(BYTEWHEEL_HAVE_MUPDF)
                local_info.backend_used = BW_CONVERT_BACKEND_MUPDF;
#endif
            }
        }

        if (rc == 0) {
            if (info_out != NULL) {
                *info_out = local_info;
            }
            return 0;
        }
    }

    return -1;
}
