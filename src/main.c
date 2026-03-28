#include "library.h"
#include "library_actions.h"
#include "reader_position.h"
#include "reader_runtime.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INPUT_MAX 2048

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

static char *trim_left(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    return s;
}

static void trim_right(char *s) {
    size_t len;

    if (s == NULL) {
        return;
    }

    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[len - 1] = '\0';
        len--;
    }
}

static char *normalize_arg(char *s) {
    size_t len;

    s = trim_left(s);
    trim_right(s);

    len = strlen(s);
    if (len >= 2) {
        if ((s[0] == '"' && s[len - 1] == '"') || (s[0] == '\'' && s[len - 1] == '\'')) {
            s[len - 1] = '\0';
            s++;
        }
    }

    return s;
}

static int is_integer_string(const char *s) {
    size_t i;

    if (s == NULL || s[0] == '\0') {
        return 0;
    }

    for (i = 0; s[i] != '\0'; ++i) {
        if (!isdigit((unsigned char)s[i])) {
            return 0;
        }
    }

    return 1;
}

static void print_page(const ReaderRuntime *runtime,
                       const char *text,
                       size_t text_len,
                       size_t page_count,
                       size_t page_chars) {
    size_t page_idx = reader_page_index(&runtime->pos, page_chars);
    size_t start = runtime->pos.char_offset;
    size_t end = start + page_chars;

    if (page_idx >= page_count) {
        page_idx = page_count - 1;
        start = page_idx * page_chars;
    }

    if (start > text_len) {
        start = text_len;
    }
    if (end > text_len) {
        end = text_len;
    }

    printf("\n=== %s ===\n", runtime->book->title);
    printf("Chapter %zu/%zu | Page %zu/%zu\n",
           runtime->pos.chapter + 1,
           runtime->epub.chapter_count,
           page_idx + 1,
           page_count);
    printf("----------------------------------------\n");
    if (end > start) {
        fwrite(text + start, 1, end - start, stdout);
    }
    printf("\n----------------------------------------\n");
}

static int show_current_page(Library *lib, ReaderRuntime *runtime) {
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;

    if (runtime->epub.chapter_count == 0) {
        printf("This EPUB has no readable chapters.\n");
        return -1;
    }

    if (reader_runtime_load_current_text(runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        printf("Failed to read chapter %zu.\n", runtime->pos.chapter + 1);
        return -1;
    }

    if (runtime->pos.char_offset >= text_len && page_count > 0) {
        reader_set_page_offset(&runtime->pos, page_count - 1, READER_PAGE_CHARS);
        reader_runtime_save_position(lib, runtime);
    }

    print_page(runtime, text, text_len, page_count, READER_PAGE_CHARS);
    epub_free_text(text);
    return 0;
}

static void print_reader_help(void) {
    printf("Reader commands:\n");
    printf("  show                Show current page\n");
    printf("  next                Next page (or chapter)\n");
    printf("  prev                Previous page (or chapter)\n");
    printf("  goto <chapter>      Jump to chapter number\n");
    printf("  page <num>          Jump to page within chapter\n");
    printf("  where               Show current position\n");
    printf("  mark <name>         Save bookmark at current spot\n");
    printf("  marks               List bookmarks for this book\n");
    printf("  jump <name>         Jump to bookmark\n");
    printf("  back                Return to library view\n");
}

static int reader_session(Library *lib, const char *book_id) {
    ReaderRuntime runtime;
    char line[INPUT_MAX];

    if (reader_runtime_open(lib, book_id, &runtime) != 0) {
        printf("Failed to open this EPUB book.\n");
        return -1;
    }

    printf("\nOpened: %s\n", runtime.book->title);
    printf("Author: %s\n", runtime.book->author);
    printf("Chapters: %zu\n", runtime.epub.chapter_count);
    print_reader_help();

    show_current_page(lib, &runtime);
    reader_runtime_save_position(lib, &runtime);

    while (1) {
        char *cmd;
        char *args;

        printf("reader> ");
        if (fgets(line, sizeof(line), stdin) == NULL) {
            printf("\n");
            break;
        }

        trim_right(line);
        cmd = trim_left(line);
        if (cmd[0] == '\0') {
            continue;
        }

        args = cmd;
        while (*args != '\0' && !isspace((unsigned char)*args)) {
            args++;
        }
        if (*args != '\0') {
            *args = '\0';
            args++;
        }
        args = normalize_arg(args);

        if (strcmp(cmd, "help") == 0) {
            print_reader_help();
            continue;
        }

        if (strcmp(cmd, "show") == 0) {
            show_current_page(lib, &runtime);
            continue;
        }

        if (strcmp(cmd, "where") == 0) {
            size_t page_idx = reader_page_index(&runtime.pos, READER_PAGE_CHARS);
            printf("Chapter %zu/%zu, page %zu\n",
                   runtime.pos.chapter + 1,
                   runtime.epub.chapter_count,
                   page_idx + 1);
            continue;
        }

        if (strcmp(cmd, "next") == 0) {
            int rc = reader_runtime_next(lib, &runtime, READER_PAGE_CHARS);
            if (rc == 1) {
                printf("Already at end of book.\n");
            } else if (rc != 0) {
                printf("Failed to move to next page.\n");
            }
            show_current_page(lib, &runtime);
            continue;
        }

        if (strcmp(cmd, "prev") == 0) {
            int rc = reader_runtime_prev(lib, &runtime, READER_PAGE_CHARS);
            if (rc == 1) {
                printf("Already at beginning of book.\n");
            } else if (rc != 0) {
                printf("Failed to move to previous page.\n");
            }
            show_current_page(lib, &runtime);
            continue;
        }

        if (strcmp(cmd, "goto") == 0) {
            if (!is_integer_string(args)) {
                printf("Usage: goto <chapter-number>\n");
                continue;
            }

            {
                unsigned long chapter = strtoul(args, NULL, 10);
                if (chapter < 1 || chapter > runtime.epub.chapter_count) {
                    printf("Chapter out of range (1-%zu).\n", runtime.epub.chapter_count);
                    continue;
                }

                if (reader_runtime_goto_chapter(lib, &runtime, chapter - 1) != 0) {
                    printf("Failed to jump chapter.\n");
                } else {
                    show_current_page(lib, &runtime);
                }
            }
            continue;
        }

        if (strcmp(cmd, "page") == 0) {
            char *text = NULL;
            size_t text_len = 0;
            size_t page_count = 1;

            if (!is_integer_string(args)) {
                printf("Usage: page <page-number>\n");
                continue;
            }

            if (reader_runtime_load_current_text(&runtime,
                                                 &text,
                                                 &text_len,
                                                 &page_count,
                                                 READER_PAGE_CHARS) != 0) {
                printf("Failed to read current chapter.\n");
                continue;
            }

            {
                unsigned long page = strtoul(args, NULL, 10);
                if (page < 1 || page > page_count) {
                    printf("Page out of range (1-%zu).\n", page_count);
                    epub_free_text(text);
                    continue;
                }

                if (reader_runtime_goto_page(lib, &runtime, page - 1, READER_PAGE_CHARS) != 0) {
                    printf("Failed to jump to page.\n");
                } else {
                    show_current_page(lib, &runtime);
                }
            }

            epub_free_text(text);
            continue;
        }

        if (strcmp(cmd, "mark") == 0) {
            if (args[0] == '\0') {
                printf("Usage: mark <bookmark-name>\n");
                continue;
            }

            if (reader_runtime_add_bookmark(lib, &runtime, args) == 0) {
                char cfi[CFI_MAX];
                if (runtime.pos.chapter < runtime.epub.chapter_count &&
                    epub_build_local_cfi(runtime.book->path,
                                         runtime.epub.chapter_paths[runtime.pos.chapter],
                                         runtime.pos.char_offset,
                                         cfi,
                                         sizeof(cfi)) == 0) {
                    size_t spine_component = (runtime.pos.chapter + 1) * 2;
                    char full_cfi[CFI_MAX];
                    snprintf(full_cfi, sizeof(full_cfi), "epubcfi(/6/%zu!%s)", spine_component, cfi);
                    copy_safe(cfi, sizeof(cfi), full_cfi);
                } else {
                    reader_position_to_cfi(&runtime.pos, cfi, sizeof(cfi));
                }
                printf("Saved bookmark '%s' at %s\n", args, cfi);
            } else {
                printf("Failed to save bookmark (maybe bookmark limit reached).\n");
            }
            continue;
        }

        if (strcmp(cmd, "marks") == 0) {
            runtime.book = library_find_by_id(lib, book_id);
            if (runtime.book != NULL) {
                library_print_bookmarks(runtime.book);
            }
            continue;
        }

        if (strcmp(cmd, "jump") == 0) {
            if (args[0] == '\0') {
                printf("Usage: jump <bookmark-name>\n");
                continue;
            }

            if (reader_runtime_jump_bookmark(lib, &runtime, args) != 0) {
                printf("Bookmark '%s' not found or invalid.\n", args);
            } else {
                show_current_page(lib, &runtime);
            }
            continue;
        }

        if (strcmp(cmd, "back") == 0 || strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0) {
            reader_runtime_save_position(lib, &runtime);
            break;
        }

        printf("Unknown reader command: %s\n", cmd);
        print_reader_help();
    }

    return 0;
}

static void print_main_help(void) {
    printf("Library commands:\n");
    printf("  help                     Show this help\n");
    printf("  add <epub_path>          Add EPUB to library\n");
    printf("  list                     List books in library\n");
    printf("  open <book_id|index>     Open book for reading\n");
    printf("  marks <book_id|index>    List bookmarks for a book\n");
    printf("  quit                     Exit program\n");
}

int main(int argc, char **argv) {
    Library *library;
    char db_path[PATH_MAX_LEN] = "bytewheel_library.db";
    char line[INPUT_MAX];

    library = (Library *)malloc(sizeof(*library));
    if (library == NULL) {
        fprintf(stderr, "Out of memory allocating library state.\n");
        return 1;
    }

    if (argc == 3 && strcmp(argv[1], "--db") == 0) {
        copy_safe(db_path, sizeof(db_path), argv[2]);
    }

    if (library_init(library, db_path) != 0) {
        fprintf(stderr, "Failed to initialize library state.\n");
        free(library);
        return 1;
    }

    if (library_load(library) != 0) {
        fprintf(stderr, "Failed to load library database: %s\n", db_path);
        free(library);
        return 1;
    }

    printf("ByteWheel eReader (C edition)\n");
    printf("Database: %s\n", db_path);
    print_main_help();

    while (1) {
        char *cmd;
        char *args;

        printf("library> ");
        if (fgets(line, sizeof(line), stdin) == NULL) {
            printf("\n");
            break;
        }

        trim_right(line);
        cmd = trim_left(line);
        if (cmd[0] == '\0') {
            continue;
        }

        args = cmd;
        while (*args != '\0' && !isspace((unsigned char)*args)) {
            args++;
        }
        if (*args != '\0') {
            *args = '\0';
            args++;
        }
        args = normalize_arg(args);

        if (strcmp(cmd, "help") == 0) {
            print_main_help();
            continue;
        }

        if (strcmp(cmd, "list") == 0) {
            library_print(library);
            continue;
        }

        if (strcmp(cmd, "add") == 0) {
            BookRecord *book = NULL;
            size_t chapter_count = 0;
            int already_exists = 0;

            if (args[0] == '\0') {
                printf("Usage: add <epub_path>\n");
                continue;
            }

            if (library_add_epub_path(library,
                                      args,
                                      &book,
                                      &chapter_count,
                                      &already_exists) != 0) {
                printf("Failed to parse EPUB or save to library: '%s'.\n", args);
                continue;
            }

            if (already_exists) {
                if (book != NULL) {
                    printf("Book already in library: %s (ID %s)\n", book->title, book->id);
                } else {
                    printf("Book already in library.\n");
                }
            } else {
                printf("Added '%s' by %s\n", book->title, book->author);
                printf("ID: %s\n", book->id);
                printf("Chapters indexed: %zu\n", chapter_count);
            }
            continue;
        }

        if (strcmp(cmd, "open") == 0) {
            BookRecord *book;

            if (args[0] == '\0') {
                printf("Usage: open <book_id|index>\n");
                continue;
            }

            book = library_select_book(library, args);
            if (book == NULL) {
                printf("Book not found: %s\n", args);
                continue;
            }

            reader_session(library, book->id);
            continue;
        }

        if (strcmp(cmd, "marks") == 0) {
            BookRecord *book;

            if (args[0] == '\0') {
                printf("Usage: marks <book_id|index>\n");
                continue;
            }

            book = library_select_book(library, args);
            if (book == NULL) {
                printf("Book not found: %s\n", args);
                continue;
            }

            library_print_bookmarks(book);
            continue;
        }

        if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
            if (library_save(library) != 0) {
                printf("Warning: failed to save database before exit.\n");
            }
            break;
        }

        printf("Unknown command: %s\n", cmd);
        print_main_help();
    }

    free(library);
    return 0;
}
