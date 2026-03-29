#include "image_layout.h"

#include <ctype.h>
#include <string.h>

static int is_word_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static int contains_word_ci(const char *text, const char *word) {
    size_t i;
    size_t n;

    if (text == NULL || word == NULL || word[0] == '\0') {
        return 0;
    }

    n = strlen(word);
    for (i = 0; text[i] != '\0'; ++i) {
        size_t j = 0;

        if (i > 0 && is_word_char(text[i - 1])) {
            continue;
        }

        while (word[j] != '\0' && text[i + j] != '\0' &&
               tolower((unsigned char)text[i + j]) == tolower((unsigned char)word[j])) {
            j++;
        }
        if (j == n && (text[i + j] == '\0' || !is_word_char(text[i + j]))) {
            return 1;
        }
    }

    return 0;
}

ImageLayoutKind image_layout_detect_kind(const char *before_text,
                                         const char *after_text,
                                         const char *label_text) {
    if (contains_word_ci(before_text, "figure") || contains_word_ci(after_text, "figure") ||
        contains_word_ci(label_text, "figure") || contains_word_ci(before_text, "fig") ||
        contains_word_ci(after_text, "fig") || contains_word_ci(label_text, "fig")) {
        return IMAGE_LAYOUT_KIND_FIGURE;
    }

    if (contains_word_ci(before_text, "tip") || contains_word_ci(after_text, "tip") ||
        contains_word_ci(label_text, "tip") || contains_word_ci(before_text, "warning") ||
        contains_word_ci(after_text, "warning") || contains_word_ci(label_text, "warning") ||
        contains_word_ci(before_text, "note") || contains_word_ci(after_text, "note") ||
        contains_word_ci(label_text, "note")) {
        return IMAGE_LAYOUT_KIND_TIP;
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

    if (kind == IMAGE_LAYOUT_KIND_DEFAULT && (src_width_px >= 380 || src_height_px >= 380)) {
        kind = IMAGE_LAYOUT_KIND_FIGURE;
    }

    if (kind == IMAGE_LAYOUT_KIND_TIP) {
        int tip_max_rows = cell_height_px <= 18 ? 10 : 7;

        if (min_rows > 5) {
            min_rows = 5;
        }
        if (max_rows > tip_max_rows) {
            max_rows = tip_max_rows;
        }
    } else if (kind == IMAGE_LAYOUT_KIND_FIGURE) {
        int figure_min_rows = cell_height_px <= 18 ? 9 : 6;
        int figure_max_rows = cell_height_px <= 18 ? 18 : 11;

        if (min_rows < figure_min_rows) {
            min_rows = figure_min_rows;
        }
        if (max_rows < min_rows) {
            max_rows = min_rows;
        }
        if (max_rows > figure_max_rows) {
            max_rows = figure_max_rows;
        }
    } else {
        int default_max_rows = cell_height_px <= 18 ? 15 : 9;

        if (max_rows > default_max_rows) {
            max_rows = default_max_rows;
        }
    }

    scale_w = (float)avail_width_px / (float)src_width_px;
    scale_h = (float)avail_height_px / (float)src_height_px;
    scale = scale_w < scale_h ? scale_w : scale_h;

    if (kind == IMAGE_LAYOUT_KIND_TIP) {
        float tip_max_scale = cell_height_px <= 18 ? 1.36f : 1.20f;
        if (scale > tip_max_scale) {
            scale = tip_max_scale;
        }
    } else if (kind == IMAGE_LAYOUT_KIND_FIGURE) {
        float figure_max_scale = cell_height_px <= 18 ? 1.78f : 1.50f;
        if (scale > figure_max_scale) {
            scale = figure_max_scale;
        }
    } else {
        float default_max_scale = cell_height_px <= 18 ? 1.64f : 1.38f;
        if (scale > default_max_scale) {
            scale = default_max_scale;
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
