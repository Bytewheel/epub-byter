#include "library.h"
#include "library_actions.h"
#include "reader_position.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures = 0;

static void expect_true(int condition, const char *label) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", label);
        g_failures++;
    }
}

static void expect_size_eq(size_t got, size_t want, const char *label) {
    if (got != want) {
        fprintf(stderr, "FAIL: %s (got=%zu want=%zu)\n", label, got, want);
        g_failures++;
    }
}

static void expect_int_eq(int got, int want, const char *label) {
    if (got != want) {
        fprintf(stderr, "FAIL: %s (got=%d want=%d)\n", label, got, want);
        g_failures++;
    }
}

static void expect_str_eq(const char *got, const char *want, const char *label) {
    const char *safe_got = got != NULL ? got : "(null)";
    const char *safe_want = want != NULL ? want : "(null)";

    if (strcmp(safe_got, safe_want) != 0) {
        fprintf(stderr, "FAIL: %s (got='%s' want='%s')\n", label, safe_got, safe_want);
        g_failures++;
    }
}

static void make_temp_db_path(char *out, size_t out_size) {
    const char *tmpdir = getenv("TMPDIR");
    unsigned int r1;
    unsigned int r2;

    if (tmpdir == NULL || tmpdir[0] == '\0') {
        tmpdir = "/tmp";
    }

    srand((unsigned int)time(NULL));
    r1 = (unsigned int)rand();
    r2 = (unsigned int)rand();
    snprintf(out, out_size, "%s/bytewheel_smoke_%u_%u.db", tmpdir, r1, r2);
}

int main(void) {
    char db_path[PATH_MAX_LEN];
    Library *lib;
    Library *loaded;
    BookRecord *book;
    BookRecord *selected;
    ReaderPosition pos;
    ReaderPosition parsed;
    char cfi[CFI_MAX];

    lib = (Library *)malloc(sizeof(*lib));
    loaded = (Library *)malloc(sizeof(*loaded));
    if (lib == NULL || loaded == NULL) {
        fprintf(stderr, "FAIL: out of memory allocating library state\n");
        free(lib);
        free(loaded);
        return 1;
    }

    make_temp_db_path(db_path, sizeof(db_path));
    remove(db_path);

    expect_int_eq(library_init(lib, db_path), 0, "library_init");
    expect_int_eq(library_load(lib), 0, "library_load missing db");
    expect_size_eq(lib->count, 0, "initial library empty");

    expect_int_eq(library_add_book(lib,
                                   "book-001",
                                   "/tmp/sample-book.epub",
                                   "Title|One",
                                   "Author\\Name"),
                  0,
                  "library_add_book first");
    expect_size_eq(lib->count, 1, "library count after first add");

    expect_int_eq(library_add_book(lib,
                                   "book-002",
                                   "/tmp/sample-book.epub",
                                   "Duplicate path",
                                   "Someone"),
                  1,
                  "library_add_book duplicate path");

    expect_int_eq(library_add_book(lib,
                                   "book-001",
                                   "/tmp/other-book.epub",
                                   "Duplicate id",
                                   "Someone"),
                  1,
                  "library_add_book duplicate id");

    expect_int_eq(library_set_last_cfi(lib, "book-001", "epubcfi(/6/2!/4:123)"),
                  0,
                  "library_set_last_cfi");

    expect_int_eq(library_add_bookmark(lib,
                                       "book-001",
                                       "mark|one",
                                       "epubcfi(/6/2!/4:123)"),
                  0,
                  "library_add_bookmark first");
    expect_size_eq(lib->books[0].bookmark_count, 1, "bookmark count after first add");

    expect_int_eq(library_add_bookmark(lib,
                                       "book-001",
                                       "mark|one",
                                       "chapter:3:offset:77"),
                  0,
                  "library_add_bookmark overwrite");
    expect_size_eq(lib->books[0].bookmark_count, 1, "bookmark count after overwrite");
    expect_str_eq(lib->books[0].bookmarks[0].cfi,
                  "chapter:3:offset:77",
                  "bookmark cfi updated");

    expect_int_eq(library_save(lib), 0, "library_save");

    expect_int_eq(library_init(loaded, db_path), 0, "library_init reload");
    expect_int_eq(library_load(loaded), 0, "library_load reload");
    expect_size_eq(loaded->count, 1, "reload library count");

    book = &loaded->books[0];
    expect_str_eq(book->id, "book-001", "reload id");
    expect_str_eq(book->path, "/tmp/sample-book.epub", "reload path");
    expect_str_eq(book->title, "Title|One", "reload title");
    expect_str_eq(book->author, "Author\\Name", "reload author");
    expect_str_eq(book->last_cfi, "epubcfi(/6/2!/4:123)", "reload last cfi");
    expect_str_eq(book->source_path, "/tmp/sample-book.epub", "reload source path default");
    expect_str_eq(book->source_sig, "", "reload source sig default");
    expect_size_eq(book->bookmark_count, 1, "reload bookmark count");
    expect_str_eq(book->bookmarks[0].name, "mark|one", "reload bookmark name");
    expect_str_eq(book->bookmarks[0].cfi, "chapter:3:offset:77", "reload bookmark cfi");

    selected = library_select_book(loaded, "1");
    expect_true(selected != NULL, "library_select_book by index");
    if (selected != NULL) {
        expect_str_eq(selected->id, "book-001", "select by index id");
    }

    selected = library_select_book(loaded, "book-001");
    expect_true(selected != NULL, "library_select_book by id");
    if (selected != NULL) {
        expect_str_eq(selected->path, "/tmp/sample-book.epub", "select by id path");
    }

    {
        BookRecord removed;
        expect_int_eq(library_remove_book_selector(loaded, "book-001", &removed),
                      0,
                      "library_remove_book_selector by id");
        expect_size_eq(loaded->count, 0, "library count after remove");
    }

    pos.chapter = 3;
    pos.char_offset = 9876;
    reader_position_to_cfi(&pos, cfi, sizeof(cfi));
    expect_str_eq(cfi, "epubcfi(/6/8!/4:9876)", "reader_position_to_cfi");

    expect_int_eq(reader_position_from_cfi(cfi, &parsed), 0, "reader_position_from_cfi canonical");
    expect_size_eq(parsed.chapter, 3, "parsed canonical chapter");
    expect_size_eq(parsed.char_offset, 9876, "parsed canonical offset");

    expect_int_eq(reader_position_from_cfi("chapter:2:page:3", &parsed),
                  0,
                  "reader_position_from_cfi legacy page");
    expect_size_eq(parsed.chapter, 2, "parsed legacy page chapter");
    expect_size_eq(parsed.char_offset, 5400, "parsed legacy page offset");

    expect_int_eq(reader_position_from_cfi("chapter:5:offset:77", &parsed),
                  0,
                  "reader_position_from_cfi legacy offset");
    expect_size_eq(parsed.chapter, 5, "parsed legacy offset chapter");
    expect_size_eq(parsed.char_offset, 77, "parsed legacy offset value");

    expect_int_eq(reader_position_from_cfi("not-a-cfi", &parsed),
                  -1,
                  "reader_position_from_cfi invalid value");

    remove(db_path);

    free(lib);
    free(loaded);

    if (g_failures != 0) {
        fprintf(stderr, "Smoke test failed with %d error(s).\n", g_failures);
        return 1;
    }

    printf("Smoke test passed.\n");
    return 0;
}
