#ifndef CCD_LAYOUT_H
#define CCD_LAYOUT_H

#include <stdbool.h>
#include <windows.h>

enum {
    LAYOUT_LEFT_MIN_DIP = 240,
    LAYOUT_LEFT_DEFAULT_DIP = 316,
    LAYOUT_LEFT_MAX_DIP = 440,
    LAYOUT_CENTER_MIN_DIP = 400,
    LAYOUT_RIGHT_MIN_DIP = 224,
    LAYOUT_RIGHT_DEFAULT_DIP = 268,
    LAYOUT_RIGHT_MAX_DIP = 440,
    LAYOUT_SPLITTER_DIP = 8,
    LAYOUT_MIN_WIDTH_DIP = LAYOUT_LEFT_MIN_DIP + LAYOUT_CENTER_MIN_DIP +
                           LAYOUT_RIGHT_MIN_DIP + 2 * LAYOUT_SPLITTER_DIP
};

typedef struct {
    int left_dip, right_dip;
} LayoutWidths;

typedef struct {
    RECT left, left_splitter, center, right_splitter, right;
} LayoutColumns;

typedef enum {
    LAYOUT_SPLITTER_NONE,
    LAYOUT_SPLITTER_LEFT,
    LAYOUT_SPLITTER_RIGHT
} LayoutSplitter;

typedef struct {
    LayoutSplitter splitter;
    int start_x, start_width_px;
    LayoutWidths start_widths;
} LayoutDrag;

int layout_dip_to_px(int dip, UINT dpi);
int layout_px_to_dip(int px, UINT dpi);
int layout_min_width_px(UINT dpi);
LayoutWidths layout_clamp_widths(LayoutWidths widths);

/* Rectangles and mouse coordinates use client pixels. Width preferences stay
   in DIPs. The body excludes any toolbar/status area and can have an origin. */
LayoutColumns layout_columns(RECT body, UINT dpi, LayoutWidths widths);
LayoutSplitter layout_splitter_at(const LayoutColumns *columns, POINT point);
bool layout_drag_begin(LayoutDrag *drag, const LayoutColumns *columns, LayoutWidths widths,
                       POINT point);

/* Use the mouse-down snapshot for the full drag. In a compressed layout a
   completed move also saves the opposite pane's displayed width. The host
   manages capture, invalidation and committing the final widths to settings. */
LayoutWidths layout_drag_widths(const LayoutDrag *drag, RECT body, UINT dpi, int mouse_x);

#endif
