#ifndef COMMAND_KEYBINDS_H
#define COMMAND_KEYBINDS_H

static const char *const BW_LIBRARY_COMMAND_WORDS[] = {
    "help", "h", "add", "a", "remove", "rm", "del", "convert", "list", "l", "open", "o", "marks", "m", "keybinds", "quit", "q", "exit"
};

static const char *const BW_READER_COMMAND_WORDS[] = {
    "help",   "h",      "show",   "s",      "more",   "z",      "next",   "n",      "f",      "prev",
    "p",      "goto",   "g",      "page",   "pg",     "where",  "w",      "mark",   "m",      "b",
    "marks",  "ml",     "jump",   "j",      "toc",    "t",      "up",     "down",
    "index",  "ix",     "i",      "links",  "ln",     "l",      "list",   "images", "img",    "v",
    "scroll", "sc",     "mouse",  "ms",     "back",   "q",      "quit",   "exit",   "esc",    "keybinds"
};

static const char *const BW_GUI_COMMAND_WORDS[] = {
    "help", "h", "add", "a", "remove", "rm", "del", "convert", "list", "l", "open", "o", "marks", "m", "quit", "q", "exit",
    "show", "s", "more", "z", "next", "n", "f", "right", "prev", "p", "left", "up", "down",
    "goto", "g", "page", "pg", "where", "w", "mark", "b", "jump", "j", "ml", "toc", "t",
    "index", "ix", "i", "links", "ln", "images", "img", "v", "scroll", "sc", "mouse", "ms",
    "back", "keybinds", "esc"
};

#define BW_LIBRARY_COMMAND_WORD_COUNT (sizeof(BW_LIBRARY_COMMAND_WORDS) / sizeof(BW_LIBRARY_COMMAND_WORDS[0]))
#define BW_READER_COMMAND_WORD_COUNT (sizeof(BW_READER_COMMAND_WORDS) / sizeof(BW_READER_COMMAND_WORDS[0]))
#define BW_GUI_COMMAND_WORD_COUNT (sizeof(BW_GUI_COMMAND_WORDS) / sizeof(BW_GUI_COMMAND_WORDS[0]))

#define BW_GUI_LIBRARY_KEYBINDS \
    "Arrows select | Enter open | A file picker | Del remove | T TOC | I index | / command | 1 light 2 dark 3 system | Q quit"

#define BW_GUI_READER_KEYBINDS \
    "Left/Right page | Up/Down chapter | L links | V images | T TOC | I index | B/J/M marks | / command | Esc library"

#define BW_GUI_LINK_PICKER_KEYBINDS \
    "Up/Down select | Enter open link | C toggle page/chapter | Q/Esc close | / command"

#define BW_GUI_IMAGE_PICKER_KEYBINDS \
    "Up/Down select | Enter view image | Q/Esc close | / command"

#define BW_GUI_IMAGE_VIEW_KEYBINDS \
    "Q/Esc/click: back to reader | Left/Right: prev/next image | / command"

#endif
