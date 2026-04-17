#include "library.h"
#include "ui_sdl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int main(int argc, char **argv) {
    Library *library;
    char db_path[PATH_MAX_LEN] = "bytewheel_library.db";
    const char *font_path = NULL;
    const char *theme_override = NULL;
    int i;

    library = (Library *)malloc(sizeof(*library));
    if (library == NULL) {
        fprintf(stderr, "Out of memory allocating library state\n");
        return 1;
    }

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            copy_safe(db_path, sizeof(db_path), argv[++i]);
            continue;
        }

        if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) {
            font_path = argv[++i];
            continue;
        }

        if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            theme_override = argv[++i];
            continue;
        }
    }

    if (library_init(library, db_path) != 0) {
        fprintf(stderr, "Failed to initialize library state\n");
        free(library);
        return 1;
    }

    if (library_load(library) != 0) {
        fprintf(stderr, "Failed to load library DB: %s\n", db_path);
        free(library);
        return 1;
    }

    {
        int rc = ui_sdl_run(library, font_path, theme_override);
        free(library);
        return rc;
    }
}
