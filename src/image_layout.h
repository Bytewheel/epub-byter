#ifndef IMAGE_LAYOUT_H
#define IMAGE_LAYOUT_H

typedef enum {
    IMAGE_LAYOUT_KIND_DEFAULT = 0,
    IMAGE_LAYOUT_KIND_TIP = 1,
    IMAGE_LAYOUT_KIND_FIGURE = 2
} ImageLayoutKind;

typedef struct {
    int width_px;
    int height_px;
    int cell_rows;
} ImageLayoutPlan;

ImageLayoutKind image_layout_detect_kind(const char *before_text,
                                         const char *after_text,
                                         const char *label_text);

int image_layout_plan(int src_width_px,
                      int src_height_px,
                      int avail_width_px,
                      int avail_height_px,
                      int cell_height_px,
                      int base_rows,
                      ImageLayoutKind kind,
                      ImageLayoutPlan *out);

#endif
