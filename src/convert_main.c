#include "bytewheel_convert_lib.h"
#include "library_actions.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <strings.h>
#endif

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

int main(int argc, char **argv) {
    char in_path[PATH_MAX_LEN];
    char out_path[PATH_MAX_LEN];

    if (argc != 4) {
        printf("Usage: bytewheel_convert <epub2pdf|pdf2epub> <input> <output>\n");
        return 1;
    }

    if (library_expand_user_path(argv[2], in_path, sizeof(in_path)) != 0 ||
        library_expand_user_path(argv[3], out_path, sizeof(out_path)) != 0) {
        fprintf(stderr, "Failed to expand paths.\n");
        return 1;
    }

    if (strcmp(argv[1], "epub2pdf") == 0) {
        BwConvertBackend used = BW_CONVERT_BACKEND_AUTO;

        if (!has_epub_ext(in_path) || !has_pdf_ext(out_path)) {
            fprintf(stderr, "Expected EPUB input and PDF output.\n");
            return 1;
        }

        if (bw_convert_epub_to_pdf(in_path, out_path, BW_CONVERT_BACKEND_AUTO, &used) != 0) {
            fprintf(stderr, "EPUB to PDF conversion failed.\n");
            return 1;
        }

        printf("Converted EPUB -> PDF: %s\n", out_path);
        return 0;
    }

    if (strcmp(argv[1], "pdf2epub") == 0) {
        BwPdfToEpubInfo info;
        memset(&info, 0, sizeof(info));
        info.backend_used = BW_CONVERT_BACKEND_AUTO;

        if (!has_pdf_ext(in_path) || !has_epub_ext(out_path)) {
            fprintf(stderr, "Expected PDF input and EPUB output.\n");
            return 1;
        }

        if (bw_convert_pdf_to_epub(in_path, out_path, BW_CONVERT_BACKEND_AUTO, &info) != 0) {
            fprintf(stderr, "PDF to EPUB conversion failed.\n");
            return 1;
        }

        printf("Converted PDF -> EPUB: %s\n", out_path);
        return 0;
    }

    fprintf(stderr, "Unknown mode: %s\n", argv[1]);
    return 1;
}
