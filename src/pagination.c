#include "pagination.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static size_t utf8_next_index(const char *s, size_t len, size_t i) {
    unsigned char c;
    size_t n;

    if (s == NULL || i >= len) {
        return len;
    }

    c = (unsigned char)s[i];
    if ((c & 0x80) == 0) {
        return i + 1;
    }

    if ((c & 0xE0) == 0xC0) {
        n = 2;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4;
    } else {
        return i + 1;
    }

    if (i + n > len) {
        return i + 1;
    }

    while (n > 1) {
        if (((unsigned char)s[i + n - 1] & 0xC0) != 0x80) {
            return i + 1;
        }
        n--;
    }

    if ((c & 0xE0) == 0xC0) {
        return i + 2;
    }
    if ((c & 0xF0) == 0xE0) {
        return i + 3;
    }
    return i + 4;
}

static size_t utf8_prev_index(const char *s, size_t start, size_t i) {
    size_t p;

    if (s == NULL || i <= start) {
        return start;
    }

    p = i - 1;
    while (p > start && ((unsigned char)s[p] & 0xC0) == 0x80) {
        p--;
    }
    return p;
}

static int is_space_no_newline(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f';
}

static int is_utf8_nbsp_at(const char *s, size_t len, size_t i) {
    if (s == NULL || i + 1 >= len) {
        return 0;
    }

    return (unsigned char)s[i] == 0xC2 && (unsigned char)s[i + 1] == 0xA0;
}

static int is_utf8_soft_hyphen_at(const char *s, size_t len, size_t i) {
    if (s == NULL || i + 1 >= len) {
        return 0;
    }

    return (unsigned char)s[i] == 0xC2 && (unsigned char)s[i + 1] == 0xAD;
}

static int is_ascii_letter(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_ascii_vowel(unsigned char c) {
    c = (unsigned char)tolower(c);
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y';
}

static int is_disfavored_pair(unsigned char left, unsigned char right) {
    left = (unsigned char)tolower(left);
    right = (unsigned char)tolower(right);

    if ((left == 't' && right == 'h') || (left == 'c' && right == 'h') ||
        (left == 's' && right == 'h') || (left == 'p' && right == 'h') ||
        (left == 'w' && right == 'h') || (left == 'q' && right == 'u') ||
        (left == 'c' && right == 'k') || (left == 'n' && right == 'g') ||
        (left == 'g' && right == 'h')) {
        return 1;
    }

    return 0;
}

static size_t utf8_cols_between(const char *s, size_t start, size_t end) {
    size_t cols = 0;
    size_t i = start;

    while (i < end) {
        size_t next = utf8_next_index(s, end, i);
        if (next <= i) {
            break;
        }
        cols++;
        i = next;
    }

    return cols;
}

static size_t utf8_index_for_cols(const char *s,
                                  size_t len,
                                  size_t start,
                                  size_t end,
                                  size_t cols) {
    size_t i = start;
    size_t used = 0;

    if (end > len) {
        end = len;
    }

    while (i < end && used < cols) {
        size_t next = utf8_next_index(s, end, i);
        if (next <= i) {
            break;
        }
        i = next;
        used++;
    }

    return i;
}

static size_t choose_hyphen_split(const char *text,
                                  size_t word_start,
                                  size_t word_end,
                                  size_t max_prefix_cols) {
    size_t candidate;
    size_t min_split;
    size_t i;

    if (text == NULL || word_start >= word_end || max_prefix_cols < 2) {
        return word_start;
    }

    candidate = utf8_index_for_cols(text,
                                    word_end,
                                    word_start,
                                    word_end,
                                    max_prefix_cols);
    if (candidate <= word_start || candidate >= word_end) {
        return candidate;
    }

    min_split = utf8_index_for_cols(text, word_end, word_start, word_end, 2);
    if (min_split <= word_start) {
        min_split = word_start;
    }

    i = candidate;
    while (i > min_split) {
        size_t left_start = utf8_prev_index(text, word_start, i);
        size_t right_end = utf8_next_index(text, word_end, i);
        unsigned char left;
        unsigned char right;

        if (left_start >= i || i >= word_end || right_end <= i) {
            break;
        }

        if (i - left_start != 1 || right_end - i != 1) {
            i = left_start;
            continue;
        }

        left = (unsigned char)text[left_start];
        right = (unsigned char)text[i];

        if (is_ascii_letter(left) && is_ascii_letter(right) && !is_disfavored_pair(left, right) &&
            is_ascii_vowel(left) != is_ascii_vowel(right)) {
            return i;
        }

        i = left_start;
    }

    return candidate;
}

static int append_bytes(char *dst,
                        size_t dst_cap,
                        size_t *dst_len,
                        const char *src,
                        size_t src_start,
                        size_t src_end) {
    size_t n;

    if (dst == NULL || dst_len == NULL || src == NULL || src_end < src_start) {
        return -1;
    }

    n = src_end - src_start;
    if (*dst_len + n + 1 > dst_cap) {
        return -1;
    }

    memcpy(dst + *dst_len, src + src_start, n);
    *dst_len += n;
    dst[*dst_len] = '\0';
    return 0;
}

static int append_char(char *dst, size_t dst_cap, size_t *dst_len, char c) {
    if (dst == NULL || dst_len == NULL) {
        return -1;
    }

    if (*dst_len + 2 > dst_cap) {
        return -1;
    }

    dst[*dst_len] = c;
    *dst_len += 1;
    dst[*dst_len] = '\0';
    return 0;
}

static void free_line_array(char **lines, size_t line_count) {
    size_t i;

    if (lines == NULL) {
        return;
    }

    for (i = 0; i < line_count; ++i) {
        free(lines[i]);
    }
    free(lines);
}

void pagination_free(PageLayout *layout) {
    size_t i;

    if (layout == NULL) {
        return;
    }

    if (layout->lines != NULL) {
        for (i = 0; i < layout->line_count; ++i) {
            free(layout->lines[i]);
        }
        free(layout->lines);
    }

    memset(layout, 0, sizeof(*layout));
}

int pagination_layout(const char *text,
                      size_t text_len,
                      size_t start_offset,
                      size_t max_lines,
                      size_t max_cols,
                      PageLayout *out) {
    char **lines;
    size_t line_idx;
    size_t pos;

    if (text == NULL || out == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    memset(out, 0, sizeof(*out));

    if (start_offset > text_len) {
        start_offset = text_len;
    }

    lines = (char **)calloc(max_lines, sizeof(*lines));
    if (lines == NULL) {
        return -1;
    }

    pos = start_offset;
    for (line_idx = 0; line_idx < max_lines; ++line_idx) {
        char *line_buf;
        size_t line_cap;
        size_t line_len = 0;
        size_t line_cols = 0;
        int has_word = 0;
        int pending_space = 0;
        int forced_break = 0;

        if (pos >= text_len) {
            break;
        }

        line_cap = max_cols * 6 + 32;
        line_buf = (char *)malloc(line_cap);
        if (line_buf == NULL) {
            free_line_array(lines, out->line_count);
            memset(out, 0, sizeof(*out));
            return -1;
        }
        line_buf[0] = '\0';

        while (pos < text_len) {
            unsigned char c = (unsigned char)text[pos];

            if (c == '\r') {
                pos++;
                continue;
            }

            if (c == '\n') {
                pos++;
                forced_break = 1;
                break;
            }

            if (is_utf8_nbsp_at(text, text_len, pos)) {
                pos += 2;
                if (has_word) {
                    pending_space = 1;
                }
                continue;
            }

            if (is_utf8_soft_hyphen_at(text, text_len, pos)) {
                pos += 2;
                continue;
            }

            if (is_space_no_newline(c)) {
                pos++;
                if (has_word) {
                    pending_space = 1;
                }
                continue;
            }

            {
                size_t word_start = pos;
                size_t word_end;
                size_t word_pos;

                while (pos < text_len) {
                    unsigned char wc = (unsigned char)text[pos];
                    if (wc == '\r' || wc == '\n' || is_space_no_newline(wc) ||
                        is_utf8_nbsp_at(text, text_len, pos) ||
                        is_utf8_soft_hyphen_at(text, text_len, pos)) {
                        break;
                    }
                    pos = utf8_next_index(text, text_len, pos);
                }
                word_end = pos;
                word_pos = word_start;

                while (word_pos < word_end) {
                    size_t avail;
                    size_t word_cols;

                    if (pending_space && has_word) {
                        if (line_cols + 1 > max_cols) {
                            pos = word_pos;
                            goto line_done;
                        }
                        if (append_char(line_buf, line_cap, &line_len, ' ') != 0) {
                            free(line_buf);
                            free_line_array(lines, out->line_count);
                            memset(out, 0, sizeof(*out));
                            return -1;
                        }
                        line_cols++;
                        pending_space = 0;
                    }

                    avail = max_cols - line_cols;
                    if (avail == 0) {
                        pos = word_pos;
                        goto line_done;
                    }

                    word_cols = utf8_cols_between(text, word_pos, word_end);
                    if (word_cols <= avail) {
                        if (append_bytes(line_buf,
                                         line_cap,
                                         &line_len,
                                         text,
                                         word_pos,
                                         word_end) != 0) {
                            free(line_buf);
                            free_line_array(lines, out->line_count);
                            memset(out, 0, sizeof(*out));
                            return -1;
                        }
                        line_cols += word_cols;
                        has_word = 1;
                        word_pos = word_end;
                    } else {
                        if (line_cols > 0) {
                            pos = word_pos;
                            goto line_done;
                        }

                        if (avail <= 1) {
                            size_t split = utf8_index_for_cols(text,
                                                               text_len,
                                                               word_pos,
                                                               word_end,
                                                               1);
                            if (split <= word_pos) {
                                split = utf8_next_index(text, text_len, word_pos);
                            }

                            if (append_bytes(line_buf,
                                             line_cap,
                                             &line_len,
                                             text,
                                             word_pos,
                                             split) != 0) {
                                free(line_buf);
                                free_line_array(lines, out->line_count);
                                memset(out, 0, sizeof(*out));
                                return -1;
                            }
                            line_cols += utf8_cols_between(text, word_pos, split);
                            has_word = 1;
                            pos = split;
                            goto line_done;
                        }

                        {
                            size_t split = choose_hyphen_split(text,
                                                               word_pos,
                                                               word_end,
                                                               avail - 1);

                            if (split <= word_pos || split >= word_end) {
                                split = utf8_index_for_cols(text,
                                                            text_len,
                                                            word_pos,
                                                            word_end,
                                                            avail - 1);
                            }
                            if (split <= word_pos) {
                                split = utf8_next_index(text, text_len, word_pos);
                            }

                            if (append_bytes(line_buf,
                                             line_cap,
                                             &line_len,
                                             text,
                                             word_pos,
                                             split) != 0 ||
                                append_char(line_buf, line_cap, &line_len, '-') != 0) {
                                free(line_buf);
                                free_line_array(lines, out->line_count);
                                memset(out, 0, sizeof(*out));
                                return -1;
                            }

                            line_cols += utf8_cols_between(text, word_pos, split) + 1;
                            has_word = 1;
                            pos = split;
                            goto line_done;
                        }
                    }
                }
            }
        }

line_done:
        if (line_len == 0 && !forced_break && pos >= text_len) {
            free(line_buf);
            break;
        }

        lines[out->line_count] = (char *)malloc(line_len + 1);
        if (lines[out->line_count] == NULL) {
            free(line_buf);
            free_line_array(lines, out->line_count);
            memset(out, 0, sizeof(*out));
            return -1;
        }

        memcpy(lines[out->line_count], line_buf, line_len + 1);
        out->line_count++;
        free(line_buf);

        if (pos >= text_len) {
            break;
        }
    }

    out->lines = lines;
    out->start_offset = start_offset;
    out->next_offset = pos;
    out->has_more = pos < text_len;
    return 0;
}

int pagination_page_start_for_offset(const char *text,
                                     size_t text_len,
                                     size_t offset,
                                     size_t max_lines,
                                     size_t max_cols,
                                     size_t *out_start) {
    size_t start = 0;

    if (text == NULL || out_start == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (offset > text_len) {
        offset = text_len;
    }

    if (text_len == 0 || offset == 0) {
        *out_start = 0;
        return 0;
    }

    while (start < text_len) {
        PageLayout layout;
        size_t next;

        if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
            return -1;
        }

        next = layout.next_offset;
        if (next <= start) {
            pagination_free(&layout);
            *out_start = start;
            return 0;
        }

        if (offset < next || !layout.has_more) {
            pagination_free(&layout);
            *out_start = start;
            return 0;
        }

        pagination_free(&layout);
        start = next;
    }

    *out_start = 0;
    return 0;
}

int pagination_prev_page_start(const char *text,
                               size_t text_len,
                               size_t current_start,
                               size_t max_lines,
                               size_t max_cols,
                               size_t *out_prev_start) {
    size_t probe;

    if (text == NULL || out_prev_start == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (text_len == 0 || current_start == 0) {
        *out_prev_start = 0;
        return 0;
    }

    if (current_start > text_len) {
        current_start = text_len;
    }

    probe = current_start - 1;
    return pagination_page_start_for_offset(text,
                                            text_len,
                                            probe,
                                            max_lines,
                                            max_cols,
                                            out_prev_start);
}

int pagination_last_page_start(const char *text,
                               size_t text_len,
                               size_t max_lines,
                               size_t max_cols,
                               size_t *out_last_start) {
    size_t start = 0;
    size_t last = 0;

    if (text == NULL || out_last_start == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (text_len == 0) {
        *out_last_start = 0;
        return 0;
    }

    while (start < text_len) {
        PageLayout layout;
        size_t next;

        last = start;
        if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
            return -1;
        }

        next = layout.next_offset;
        if (!layout.has_more || next <= start) {
            pagination_free(&layout);
            *out_last_start = last;
            return 0;
        }

        pagination_free(&layout);
        start = next;
    }

    *out_last_start = last;
    return 0;
}

int pagination_page_start_for_index(const char *text,
                                    size_t text_len,
                                    size_t page_index,
                                    size_t max_lines,
                                    size_t max_cols,
                                    size_t *out_start) {
    size_t start = 0;
    size_t i;

    if (text == NULL || out_start == NULL || max_lines == 0 || max_cols == 0) {
        return -1;
    }

    if (text_len == 0 || page_index == 0) {
        *out_start = 0;
        return 0;
    }

    for (i = 0; i < page_index && start < text_len; ++i) {
        PageLayout layout;
        size_t next;

        if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
            return -1;
        }

        next = layout.next_offset;
        if (!layout.has_more || next <= start) {
            pagination_free(&layout);
            break;
        }

        pagination_free(&layout);
        start = next;
    }

    *out_start = start;
    return 0;
}

size_t pagination_page_index(const char *text,
                             size_t text_len,
                             size_t start_offset,
                             size_t max_lines,
                             size_t max_cols) {
    size_t start = 0;
    size_t index = 0;

    if (text == NULL || max_lines == 0 || max_cols == 0) {
        return 0;
    }

    if (start_offset > text_len) {
        start_offset = text_len;
    }

    while (start < text_len) {
        PageLayout layout;
        size_t next;

        if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
            return index;
        }

        next = layout.next_offset;
        if (start == start_offset || start_offset < next || !layout.has_more || next <= start) {
            pagination_free(&layout);
            return index;
        }

        pagination_free(&layout);
        start = next;
        index++;
    }

    return index;
}

size_t pagination_page_count(const char *text,
                             size_t text_len,
                             size_t max_lines,
                             size_t max_cols) {
    size_t start = 0;
    size_t count = 0;

    if (text == NULL || max_lines == 0 || max_cols == 0) {
        return 1;
    }

    if (text_len == 0) {
        return 1;
    }

    while (start < text_len) {
        PageLayout layout;
        size_t next;

        if (pagination_layout(text, text_len, start, max_lines, max_cols, &layout) != 0) {
            return count == 0 ? 1 : count;
        }

        count++;
        next = layout.next_offset;
        if (!layout.has_more || next <= start) {
            pagination_free(&layout);
            break;
        }

        pagination_free(&layout);
        start = next;
    }

    return count == 0 ? 1 : count;
}
