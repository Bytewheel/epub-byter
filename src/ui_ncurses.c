#include "ui_ncurses.h"

#include "library_actions.h"
#include "reader_position.h"
#include "reader_runtime.h"

#include <ctype.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    SCREEN_LIBRARY = 0,
    SCREEN_READER = 1,
    SCREEN_PROMPT = 2
} ScreenMode;

typedef struct {
    Library *lib;
    ScreenMode mode;
    int selected;
    int status_timeout;
    char status[256];
    ReaderRuntime runtime;
    int has_runtime;
    char prompt_label[64];
    char prompt_buffer[PATH_MAX_LEN];
    size_t prompt_len;
    int prompt_action;
} NcursesState;

enum {
    PROMPT_ADD_BOOK = 1,
    PROMPT_BOOKMARK_NAME = 2,
    PROMPT_JUMP_BOOKMARK = 3
};

static void set_status(NcursesState *st, const char *msg) {
    if (st == NULL || msg == NULL) {
        return;
    }

    strncpy(st->status, msg, sizeof(st->status) - 1);
    st->status[sizeof(st->status) - 1] = '\0';
    st->status_timeout = 40;
}

static void draw_status(NcursesState *st, int rows, int cols) {
    if (st == NULL || rows < 1 || cols < 1) {
        return;
    }

    move(rows - 1, 0);
    clrtoeol();
    if (st->status[0] != '\0') {
        mvprintw(rows - 1, 0, "%.*s", cols - 1, st->status);
    }

    if (st->status_timeout > 0) {
        st->status_timeout--;
        if (st->status_timeout == 0) {
            st->status[0] = '\0';
        }
    }
}

static void render_library(NcursesState *st) {
    int rows;
    int cols;
    int i;
    int list_rows;

    getmaxyx(stdscr, rows, cols);
    erase();

    mvprintw(0, 0, "ByteWheel ncurses | Library (%zu books)", st->lib->count);
    mvprintw(1, 0, "Arrows: select  Enter: open  a: add  m: marks  q: quit");

    list_rows = rows - 4;
    if (list_rows < 1) {
        list_rows = 1;
    }

    if (st->lib->count == 0) {
        mvprintw(3, 0, "Library is empty. Press 'a' to add an EPUB.");
    } else {
        int start = 0;
        if (st->selected >= list_rows) {
            start = st->selected - list_rows + 1;
        }

        for (i = 0; i < list_rows && (size_t)(start + i) < st->lib->count; ++i) {
            int idx = start + i;
            BookRecord *book = &st->lib->books[idx];
            if (idx == st->selected) {
                attron(A_REVERSE);
            }

            mvprintw(3 + i,
                     0,
                     "%3d) %-30.30s  by %-20.20s  [marks:%zu]",
                     idx + 1,
                     book->title,
                     book->author,
                     book->bookmark_count);

            if (idx == st->selected) {
                attroff(A_REVERSE);
            }
        }
    }

    draw_status(st, rows, cols);
    refresh();
}

static int render_reader_page(NcursesState *st) {
    int rows;
    int cols;
    char *text = NULL;
    size_t text_len = 0;
    size_t page_count = 1;
    size_t page_idx;
    size_t start;
    size_t end;
    int line;
    int y;

    getmaxyx(stdscr, rows, cols);
    erase();

    if (!st->has_runtime) {
        mvprintw(0, 0, "No active book");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }

    if (reader_runtime_load_current_text(&st->runtime,
                                         &text,
                                         &text_len,
                                         &page_count,
                                         READER_PAGE_CHARS) != 0) {
        mvprintw(0, 0, "Failed to load chapter text");
        draw_status(st, rows, cols);
        refresh();
        return -1;
    }

    page_idx = reader_page_index(&st->runtime.pos, READER_PAGE_CHARS);
    if (page_idx >= page_count) {
        page_idx = page_count - 1;
        reader_set_page_offset(&st->runtime.pos, page_idx, READER_PAGE_CHARS);
        reader_runtime_save_position(st->lib, &st->runtime);
    }

    start = st->runtime.pos.char_offset;
    end = start + READER_PAGE_CHARS;
    if (start > text_len) {
        start = text_len;
    }
    if (end > text_len) {
        end = text_len;
    }

    mvprintw(0,
             0,
             "%s | Chapter %zu/%zu | Page %zu/%zu",
             st->runtime.book->title,
             st->runtime.pos.chapter + 1,
             st->runtime.epub.chapter_count,
             page_idx + 1,
             page_count);
    mvprintw(1,
             0,
             "Left/Right: page  Up/Down: chapter  b: bookmark  j: jump mark  m: list marks  Esc: back");

    y = 3;
    line = 0;
    while (start < end && y < rows - 1) {
        size_t l = 0;
        while (start + l < end && text[start + l] != '\n' && l < (size_t)(cols - 1)) {
            l++;
        }

        mvprintw(y, 0, "%.*s", (int)l, text + start);
        y++;
        line++;

        start += l;
        if (start < end && text[start] == '\n') {
            start++;
        }
    }

    epub_free_text(text);

    draw_status(st, rows, cols);
    refresh();
    return 0;
}

static void open_prompt(NcursesState *st, int prompt_action, const char *label) {
    st->mode = SCREEN_PROMPT;
    st->prompt_action = prompt_action;
    strncpy(st->prompt_label, label, sizeof(st->prompt_label) - 1);
    st->prompt_label[sizeof(st->prompt_label) - 1] = '\0';
    st->prompt_buffer[0] = '\0';
    st->prompt_len = 0;
}

static void render_prompt(NcursesState *st) {
    int rows;
    int cols;

    getmaxyx(stdscr, rows, cols);
    erase();
    mvprintw(0, 0, "%s", st->prompt_label);
    mvprintw(1, 0, "Enter to confirm, Esc to cancel");
    mvprintw(3, 0, "> %s", st->prompt_buffer);
    draw_status(st, rows, cols);
    move(3, 2 + (int)st->prompt_len);
    refresh();
}

static void prompt_complete(NcursesState *st) {
    if (st->prompt_action == PROMPT_ADD_BOOK) {
        BookRecord *book = NULL;
        size_t chapter_count = 0;
        int already_exists = 0;

        if (library_add_epub_path(st->lib,
                                  st->prompt_buffer,
                                  &book,
                                  &chapter_count,
                                  &already_exists) != 0) {
            set_status(st, "Failed to add EPUB");
        } else if (already_exists) {
            set_status(st, "Book already exists in library");
        } else {
            set_status(st, "Book added to library");
            if (book != NULL) {
                st->selected = (int)(book - st->lib->books);
            }
            (void)chapter_count;
        }
        st->mode = SCREEN_LIBRARY;
        return;
    }

    if (st->prompt_action == PROMPT_BOOKMARK_NAME) {
        if (!st->has_runtime) {
            st->mode = SCREEN_LIBRARY;
            return;
        }

        if (reader_runtime_add_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Failed to create bookmark");
        } else {
            set_status(st, "Bookmark saved");
            st->runtime.book = library_find_by_id(st->lib, st->runtime.book->id);
        }
        st->mode = SCREEN_READER;
        return;
    }

    if (st->prompt_action == PROMPT_JUMP_BOOKMARK) {
        if (!st->has_runtime) {
            st->mode = SCREEN_LIBRARY;
            return;
        }

        if (reader_runtime_jump_bookmark(st->lib, &st->runtime, st->prompt_buffer) != 0) {
            set_status(st, "Bookmark not found");
        } else {
            set_status(st, "Jumped to bookmark");
        }
        st->mode = SCREEN_READER;
        return;
    }

    st->mode = SCREEN_LIBRARY;
}

static void handle_library_input(NcursesState *st, int ch, int *running) {
    if (ch == 'q' || ch == 'Q') {
        *running = 0;
        return;
    }

    if (ch == KEY_UP) {
        if (st->selected > 0) {
            st->selected--;
        }
        return;
    }

    if (ch == KEY_DOWN) {
        if ((size_t)(st->selected + 1) < st->lib->count) {
            st->selected++;
        }
        return;
    }

    if (ch == 'a' || ch == 'A') {
        open_prompt(st, PROMPT_ADD_BOOK, "Add EPUB path:");
        return;
    }

    if (ch == 'm' || ch == 'M') {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        {
            BookRecord *book = &st->lib->books[st->selected];
            if (book->bookmark_count == 0) {
                set_status(st, "Selected book has no bookmarks");
            } else {
                char msg[256];
                snprintf(msg,
                         sizeof(msg),
                         "Bookmarks: %s -> %s",
                         book->bookmarks[0].name,
                         book->bookmarks[0].cfi);
                set_status(st, msg);
            }
        }
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->lib->count == 0) {
            set_status(st, "No books in library");
            return;
        }

        if (reader_runtime_open(st->lib, st->lib->books[st->selected].id, &st->runtime) != 0) {
            set_status(st, "Failed to open selected book");
            st->has_runtime = 0;
            return;
        }

        st->has_runtime = 1;
        st->mode = SCREEN_READER;
        set_status(st, "Opened book");
        return;
    }
}

static void handle_reader_input(NcursesState *st, int ch) {
    if (!st->has_runtime) {
        st->mode = SCREEN_LIBRARY;
        return;
    }

    if (ch == 27) {
        st->mode = SCREEN_LIBRARY;
        reader_runtime_save_position(st->lib, &st->runtime);
        return;
    }

    if (ch == KEY_RIGHT) {
        int rc = reader_runtime_next(st->lib, &st->runtime, READER_PAGE_CHARS);
        if (rc == 1) {
            set_status(st, "End of book");
        } else if (rc != 0) {
            set_status(st, "Failed to move next");
        }
        return;
    }

    if (ch == KEY_LEFT) {
        int rc = reader_runtime_prev(st->lib, &st->runtime, READER_PAGE_CHARS);
        if (rc == 1) {
            set_status(st, "At beginning");
        } else if (rc != 0) {
            set_status(st, "Failed to move prev");
        }
        return;
    }

    if (ch == KEY_DOWN) {
        size_t chapter = st->runtime.pos.chapter + 1;
        if (chapter < st->runtime.epub.chapter_count) {
            if (reader_runtime_goto_chapter(st->lib, &st->runtime, chapter) != 0) {
                set_status(st, "Failed to jump chapter");
            }
        }
        return;
    }

    if (ch == KEY_UP) {
        if (st->runtime.pos.chapter > 0) {
            if (reader_runtime_goto_chapter(st->lib,
                                            &st->runtime,
                                            st->runtime.pos.chapter - 1) != 0) {
                set_status(st, "Failed to jump chapter");
            }
        }
        return;
    }

    if (ch == 'b' || ch == 'B') {
        open_prompt(st, PROMPT_BOOKMARK_NAME, "Bookmark name:");
        return;
    }

    if (ch == 'j' || ch == 'J') {
        open_prompt(st, PROMPT_JUMP_BOOKMARK, "Jump to bookmark:");
        return;
    }

    if (ch == 'm' || ch == 'M') {
        if (st->runtime.book->bookmark_count == 0) {
            set_status(st, "No bookmarks in this book");
        } else {
            char msg[256];
            snprintf(msg,
                     sizeof(msg),
                     "Marks: %s (%s)",
                     st->runtime.book->bookmarks[0].name,
                     st->runtime.book->bookmarks[0].cfi);
            set_status(st, msg);
        }
        return;
    }
}

static void handle_prompt_input(NcursesState *st, int ch) {
    if (ch == 27) {
        st->mode = st->has_runtime ? SCREEN_READER : SCREEN_LIBRARY;
        return;
    }

    if (ch == 10 || ch == KEY_ENTER) {
        if (st->prompt_len == 0) {
            set_status(st, "Input cannot be empty");
            return;
        }
        prompt_complete(st);
        return;
    }

    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (st->prompt_len > 0) {
            st->prompt_len--;
            st->prompt_buffer[st->prompt_len] = '\0';
        }
        return;
    }

    if (isprint(ch) && st->prompt_len + 1 < sizeof(st->prompt_buffer)) {
        st->prompt_buffer[st->prompt_len++] = (char)ch;
        st->prompt_buffer[st->prompt_len] = '\0';
    }
}

int ui_ncurses_run(Library *lib) {
    NcursesState st;
    int running = 1;

    if (lib == NULL) {
        return -1;
    }

    memset(&st, 0, sizeof(st));
    st.lib = lib;
    st.mode = SCREEN_LIBRARY;

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    timeout(100);

    while (running) {
        int ch;

        if (st.mode == SCREEN_LIBRARY) {
            render_library(&st);
        } else if (st.mode == SCREEN_READER) {
            render_reader_page(&st);
        } else {
            render_prompt(&st);
        }

        ch = getch();
        if (ch == ERR) {
            continue;
        }

        if (st.mode == SCREEN_LIBRARY) {
            handle_library_input(&st, ch, &running);
        } else if (st.mode == SCREEN_READER) {
            handle_reader_input(&st, ch);
        } else {
            handle_prompt_input(&st, ch);
        }
    }

    endwin();
    library_save(lib);
    return 0;
}
