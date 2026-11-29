#include "layout.h"

#include <limits.h>
#include <stdint.h>

static int smaller(int a, int b)
{
    return a < b ? a : b;
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

static UINT effective_dpi(UINT dpi)
{
    return dpi == 0 || dpi > INT_MAX / 16 ? 96 : dpi;
}

int layout_dip_to_px(int dip, UINT dpi)
{
    return MulDiv(dip, (int)effective_dpi(dpi), 96);
}

int layout_px_to_dip(int px, UINT dpi)
{
    return MulDiv(px, 96, (int)effective_dpi(dpi));
}

static int horizontal_extent(LONG left, LONG right)
{
    int64_t width = (int64_t)right - left;
    return width <= 0 ? 0 : (int)(width > INT_MAX ? INT_MAX : width);
}

static int splitter_px(UINT dpi)
{
    int width = layout_dip_to_px(LAYOUT_SPLITTER_DIP, dpi);
    return width > 0 ? width : 1;
}

int layout_min_width_px(UINT dpi)
{
    return layout_dip_to_px(LAYOUT_LEFT_MIN_DIP, dpi) +
           layout_dip_to_px(LAYOUT_CENTER_MIN_DIP, dpi) +
           layout_dip_to_px(LAYOUT_RIGHT_MIN_DIP, dpi) + 2 * splitter_px(dpi);
}

LayoutWidths layout_clamp_widths(LayoutWidths widths)
{
    return (LayoutWidths){
        clamp(widths.left_dip, LAYOUT_LEFT_MIN_DIP, LAYOUT_LEFT_MAX_DIP),
        clamp(widths.right_dip, LAYOUT_RIGHT_MIN_DIP, LAYOUT_RIGHT_MAX_DIP)
    };
}

LayoutColumns layout_columns(RECT body, UINT dpi, LayoutWidths widths)
{
    widths = layout_clamp_widths(widths);
    int total = horizontal_extent(body.left, body.right);
    int center_min = layout_dip_to_px(LAYOUT_CENTER_MIN_DIP, dpi);
    int left_min = layout_dip_to_px(LAYOUT_LEFT_MIN_DIP, dpi);
    int right_min = layout_dip_to_px(LAYOUT_RIGHT_MIN_DIP, dpi);
    int side_room = total - smaller(total, center_min);
    int splitter = smaller(splitter_px(dpi), side_room / 2);
    side_room -= 2 * splitter;
    int left = layout_dip_to_px(widths.left_dip, dpi);
    int right = layout_dip_to_px(widths.right_dip, dpi);
    if (side_room < left_min + right_min) {
        left = MulDiv(side_room, left_min, left_min + right_min);
        right = side_room - left;
    } else if (side_room < left + right) {
        /* Share the available growth above each pane's minimum. */
        int extra = side_room - left_min - right_min;
        left = left_min + MulDiv(extra, left - left_min, left + right - left_min - right_min);
        right = side_room - left;
    }
    int center = total - left - right - 2 * splitter;
    LONG x1 = body.left + left;
    LONG x2 = x1 + splitter;
    LONG x3 = x2 + center;
    LONG x4 = x3 + splitter;
    LONG bottom = body.bottom > body.top ? body.bottom : body.top;
    return (LayoutColumns){
        {body.left, body.top, x1, bottom},
        {x1, body.top, x2, bottom},
        {x2, body.top, x3, bottom},
        {x3, body.top, x4, bottom},
        {x4, body.top, x4 + right, bottom}
    };
}

LayoutSplitter layout_splitter_at(const LayoutColumns *columns, POINT point)
{
    if (PtInRect(&columns->left_splitter, point)) return LAYOUT_SPLITTER_LEFT;
    if (PtInRect(&columns->right_splitter, point)) return LAYOUT_SPLITTER_RIGHT;
    return LAYOUT_SPLITTER_NONE;
}

bool layout_drag_begin(LayoutDrag *drag, const LayoutColumns *columns, LayoutWidths widths,
                       POINT point)
{
    LayoutSplitter splitter = layout_splitter_at(columns, point);
    *drag = (LayoutDrag){.splitter = splitter, .start_widths = layout_clamp_widths(widths)};
    if (splitter == LAYOUT_SPLITTER_NONE) return false;

    RECT side = splitter == LAYOUT_SPLITTER_LEFT ? columns->left : columns->right;
    drag->start_x = point.x;
    drag->start_width_px = horizontal_extent(side.left, side.right);
    return true;
}

LayoutWidths layout_drag_widths(const LayoutDrag *drag, RECT body, UINT dpi, int mouse_x)
{
    LayoutWidths widths = drag->start_widths;
    if (drag->splitter == LAYOUT_SPLITTER_NONE || mouse_x == drag->start_x ||
        horizontal_extent(body.left, body.right) <= layout_min_width_px(dpi))
        return widths;

    bool left = drag->splitter == LAYOUT_SPLITTER_LEFT;
    LayoutColumns start = layout_columns(body, dpi, widths);
    RECT other = left ? start.right : start.left;
    int other_min = left ? LAYOUT_RIGHT_MIN_DIP : LAYOUT_LEFT_MIN_DIP;
    int other_max = left ? LAYOUT_RIGHT_MAX_DIP : LAYOUT_LEFT_MAX_DIP;
    int other_dip = clamp(layout_px_to_dip(horizontal_extent(other.left, other.right), dpi),
                          other_min, other_max);
    int available = horizontal_extent(body.left, body.right) -
                    2 * splitter_px(dpi) - layout_dip_to_px(LAYOUT_CENTER_MIN_DIP, dpi) -
                    layout_dip_to_px(other_dip, dpi);
    int low = left ? LAYOUT_LEFT_MIN_DIP : LAYOUT_RIGHT_MIN_DIP;
    int high = smaller(left ? LAYOUT_LEFT_MAX_DIP : LAYOUT_RIGHT_MAX_DIP,
                       layout_px_to_dip(available, dpi));
    if (high < low) return widths;
    /* Converting the bound back to pixels can round up at fractional DPI. */
    if (high > low && layout_dip_to_px(high, dpi) > available) --high;

    int64_t delta = (int64_t)mouse_x - drag->start_x;
    int64_t target_px = drag->start_width_px + (left ? delta : -delta);
    int max_px = layout_dip_to_px(high, dpi);
    int bounded_px = target_px < 0 ? 0 : (int)(target_px > max_px ? max_px : target_px);
    int target_dip = clamp(layout_px_to_dip(bounded_px, dpi), low, high);
    if (target_dip == layout_px_to_dip(drag->start_width_px, dpi)) return widths;

    /* If the window was already compressed, keep the opposite splitter at
       its displayed position by using the actual width as its preference. */
    return left ? (LayoutWidths){target_dip, other_dip} : (LayoutWidths){other_dip, target_dip};
}
