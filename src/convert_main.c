#include "library_actions.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <errno.h>
#else
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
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

static int path_join2(const char *a,
                      const char *b,
                      char *out,
                      size_t out_size) {
    if (a == NULL || b == NULL || out == NULL || out_size == 0) {
        return -1;
    }

    if (snprintf(out, out_size, "%s/%s", a, b) < 0) {
        return -1;
    }
    return 0;
}

static int write_text_file(const char *path, const char *text) {
    FILE *f;
    size_t n;

    if (path == NULL || text == NULL) {
        return -1;
    }

    f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }

    n = strlen(text);
    if (n > 0 && fwrite(text, 1, n, f) != n) {
        fclose(f);
        return -1;
    }

    fclose(f);
    return 0;
}

static int make_dir_path(const char *path) {
#if defined(_WIN32)
    if (_mkdir(path) == 0 || errno == EEXIST) {
        return 0;
    }
    return -1;
#else
    if (mkdir(path, 0700) == 0 || errno == EEXIST) {
        return 0;
    }
    return -1;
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

static int convert_pdf_to_epub_native(const char *in_path, const char *out_path) {
    char in_q[PATH_MAX_LEN * 2];
    char out_q[PATH_MAX_LEN * 2];
    char tmp_template[PATH_MAX_LEN];
    char *tmp_dir;
    char meta_dir[PATH_MAX_LEN];
    char oebps_dir[PATH_MAX_LEN];
    char mimetype_path[PATH_MAX_LEN];
    char container_path[PATH_MAX_LEN];
    char opf_path[PATH_MAX_LEN];
    char chapter_path[PATH_MAX_LEN];
    char tmp_q[PATH_MAX_LEN * 2];
    char chapter_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 10];
    int rc = -1;
    static const char *container_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<container version=\"1.0\" "
        "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "  <rootfiles>\n"
        "    <rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/>\n"
        "  </rootfiles>\n"
        "</container>\n";
    static const char *content_opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" "
        "version=\"2.0\" unique-identifier=\"bookid\">\n"
        "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        "    <dc:title>Converted PDF</dc:title>\n"
        "    <dc:creator>ByteWheel</dc:creator>\n"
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
        "</package>\n";

    if (!tool_exists("mutool") || !tool_exists("zip")) {
        return -1;
    }

#if defined(_WIN32)
    return -1;
#else
    if (snprintf(tmp_template, sizeof(tmp_template), "/tmp/bytewheel_epub_XXXXXX") < 0) {
        return -1;
    }
    tmp_dir = mkdtemp(tmp_template);
    if (tmp_dir == NULL) {
        return -1;
    }
    quote_path(tmp_dir, tmp_q, sizeof(tmp_q));

    if (path_join2(tmp_dir, "META-INF", meta_dir, sizeof(meta_dir)) != 0 ||
        path_join2(tmp_dir, "OEBPS", oebps_dir, sizeof(oebps_dir)) != 0 ||
        path_join2(tmp_dir, "mimetype", mimetype_path, sizeof(mimetype_path)) != 0 ||
        path_join2(meta_dir, "container.xml", container_path, sizeof(container_path)) != 0 ||
        path_join2(oebps_dir, "content.opf", opf_path, sizeof(opf_path)) != 0 ||
        path_join2(oebps_dir, "chapter1.xhtml", chapter_path, sizeof(chapter_path)) != 0) {
        return -1;
    }

    if (make_dir_path(meta_dir) != 0 || make_dir_path(oebps_dir) != 0) {
        goto cleanup;
    }

    if (write_text_file(mimetype_path, "application/epub+zip") != 0 ||
        write_text_file(container_path, container_xml) != 0 ||
        write_text_file(opf_path, content_opf) != 0) {
        goto cleanup;
    }

    quote_path(in_path, in_q, sizeof(in_q));
    quote_path(out_path, out_q, sizeof(out_q));
    quote_path(chapter_path, chapter_q, sizeof(chapter_q));

    snprintf(cmd,
             sizeof(cmd),
             "mutool convert -F xhtml -o %s %s",
             chapter_q,
             in_q);
    if (run_command(cmd) != 0) {
        goto cleanup;
    }

    snprintf(cmd,
             sizeof(cmd),
             "(cd %s && zip -q -X0 %s mimetype && zip -q -Xr9D %s META-INF OEBPS)",
             tmp_q,
             out_q,
             out_q);
    if (run_command(cmd) != 0) {
        goto cleanup;
    }

    rc = 0;

cleanup:
    snprintf(cmd,
             sizeof(cmd),
             "rm -rf %s",
             tmp_q);
    (void)run_command(cmd);
    return rc;
#endif
}

static int convert_epub_to_pdf_native(const char *in_path, const char *out_path) {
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

static int convert_epub_to_pdf(const char *in_path, const char *out_path) {
    char in_q[PATH_MAX_LEN * 2];
    char out_q[PATH_MAX_LEN * 2];
    char cmd[PATH_MAX_LEN * 6];

    if (convert_epub_to_pdf_native(in_path, out_path) == 0) {
        return 0;
    }

    if (!tool_exists("pandoc")) {
        return -1;
    }

    quote_path(in_path, in_q, sizeof(in_q));
    quote_path(out_path, out_q, sizeof(out_q));
    snprintf(cmd, sizeof(cmd), "pandoc %s -o %s", in_q, out_q);
    return run_command(cmd);
}

static int convert_pdf_to_epub(const char *in_path, const char *out_path) {
    if (convert_pdf_to_epub_native(in_path, out_path) == 0) {
        return 0;
    }

    return -1;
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
