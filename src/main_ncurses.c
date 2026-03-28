#include "library.h"
#include "ui_ncurses.h"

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

    library = (Library *)malloc(sizeof(*library));
    if (library == NULL) {
        fprintf(stderr, "Out of memory allocating library state\n");
        return 1;
    }

    if (argc == 3 && strcmp(argv[1], "--db") == 0) {
        copy_safe(db_path, sizeof(db_path), argv[2]);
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
        int rc = ui_ncurses_run(library);
        free(library);
        return rc;
    }
}
