#include "image_layout.h"

#include <ctype.h>
#include <string.h>

static int contains_word_ci(const char *text, const char *word) {
    size_t i;
    size_t n;

    if (text == NULL || word == NULL || word[0] == '\0') {
        return 0;
    }

    n = strlen(word);
    for (i = 0; text[i] != '\0'; ++i) {
        size_t j = 0;
        while (word[j] != '\0' && text[i + j] != '\0' &&
               tolower((unsigned char)text[i + j]) == tolower((unsigned char)word[j])) {
            j++;
        }
        if (j == n) {
            return 1;
        }
    }

    return 0;
}

ImageLayoutKind image_layout_detect_kind(const char *before_text,
                                         const char *after_text,
                                         const char *label_text) {
    if (contains_word_ci(before_text, "tip") || contains_word_ci(after_text, "tip") ||
        contains_word_ci(label_text, "tip") || contains_word_ci(before_text, "warning") ||
        contains_word_ci(after_text, "warning") || contains_word_ci(label_text, "warning") ||
        contains_word_ci(before_text, "note") || contains_word_ci(after_text, "note") ||
        contains_word_ci(label_text, "note")) {
        return IMAGE_LAYOUT_KIND_TIP;
    }

    if (contains_word_ci(before_text, "figure") || contains_word_ci(after_text, "figure") ||
        contains_word_ci(label_text, "figure") || contains_word_ci(before_text, "fig") ||
        contains_word_ci(after_text, "fig") || contains_word_ci(label_text, "fig")) {
        return IMAGE_LAYOUT_KIND_FIGURE;
    }

    return IMAGE_LAYOUT_KIND_DEFAULT;
}

int image_layout_plan(int src_width_px,
                      int src_height_px,
                      int avail_width_px,
                      int avail_height_px,
                      int cell_height_px,
                      int base_rows,
                      ImageLayoutKind kind,
                      ImageLayoutPlan *out) {
    float scale_w;
    float scale_h;
    float scale;
    int min_rows;
    int max_rows;
    int rows;
    int draw_w;
    int draw_h;

    if (out == NULL || src_width_px <= 0 || src_height_px <= 0 || avail_width_px <= 0 ||
        avail_height_px <= 0 || cell_height_px <= 0) {
        return -1;
    }

    min_rows = 3;
    if (base_rows > min_rows) {
        min_rows = base_rows;
    }

    max_rows = avail_height_px / cell_height_px;
    if (max_rows < min_rows) {
        max_rows = min_rows;
    }

    if (kind == IMAGE_LAYOUT_KIND_DEFAULT && (src_width_px >= 520 || src_height_px >= 520)) {
        kind = IMAGE_LAYOUT_KIND_FIGURE;
    }

    if (kind == IMAGE_LAYOUT_KIND_TIP) {
        if (min_rows > 5) {
            min_rows = 5;
        }
        if (max_rows > 9) {
            max_rows = 9;
        }
    } else if (kind == IMAGE_LAYOUT_KIND_FIGURE) {
        if (min_rows < 7) {
            min_rows = 7;
        }
        if (max_rows < min_rows) {
            max_rows = min_rows;
        }
    } else {
        if (max_rows > 12) {
            max_rows = 12;
        }
    }

    scale_w = (float)avail_width_px / (float)src_width_px;
    scale_h = (float)avail_height_px / (float)src_height_px;
    scale = scale_w < scale_h ? scale_w : scale_h;

    if (kind == IMAGE_LAYOUT_KIND_TIP) {
        if (scale > 1.25f) {
            scale = 1.25f;
        }
    } else if (kind == IMAGE_LAYOUT_KIND_FIGURE) {
        if (scale > 1.55f) {
            scale = 1.55f;
        }
    } else {
        if (scale > 1.45f) {
            scale = 1.45f;
        }
    }

    if (scale < 0.10f) {
        scale = 0.10f;
    }

    draw_w = (int)((float)src_width_px * scale + 0.5f);
    draw_h = (int)((float)src_height_px * scale + 0.5f);
    if (draw_w < 1) {
        draw_w = 1;
    }
    if (draw_h < 1) {
        draw_h = 1;
    }

    rows = (draw_h + cell_height_px - 1) / cell_height_px;
    if (rows < min_rows) {
        rows = min_rows;
        draw_h = rows * cell_height_px;
        draw_w = (int)((float)draw_h * ((float)src_width_px / (float)src_height_px) + 0.5f);
    }
    if (rows > max_rows) {
        rows = max_rows;
        draw_h = rows * cell_height_px;
        draw_w = (int)((float)draw_h * ((float)src_width_px / (float)src_height_px) + 0.5f);
    }

    if (draw_w > avail_width_px) {
        draw_w = avail_width_px;
        draw_h = (int)((float)draw_w * ((float)src_height_px / (float)src_width_px) + 0.5f);
        rows = (draw_h + cell_height_px - 1) / cell_height_px;
        if (rows < min_rows) {
            rows = min_rows;
        }
        if (rows > max_rows) {
            rows = max_rows;
        }
        draw_h = rows * cell_height_px;
    }

    out->width_px = draw_w;
    out->height_px = draw_h;
    out->cell_rows = rows;
    return 0;
}
