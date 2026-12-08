#include "plot.h"
#include "theme.h"

#include <limits.h>
#include <math.h>
#include <windowsx.h>
#include <stdlib.h>
#include <wchar.h>

static const Theme default_theme = {
    .panel_bg = RGB(214, 219, 226), .control_bg = RGB(246, 248, 250), .indicator_bg = RGB(230, 234, 240),
    .bevel_light = RGB(255, 255, 255), .bevel_dark = RGB(122, 130, 142), .border = RGB(114, 122, 134),
    .text = RGB(24, 28, 34), .plot_text = RGB(28, 33, 40), .plot_canvas_text = RGB(207, 234, 214),
    .muted_text = RGB(74, 82, 93), .accent = RGB(14, 102, 208), .focus = RGB(14, 102, 208),
    .plot_bg = RGB(0, 0, 0), .plot_grid = RGB(24, 88, 38), .plot_grid_minor = RGB(12, 46, 20),
    .plot_axis = RGB(122, 130, 142), .plot_trace = RGB(255, 255, 255),
    .plot_hover = RGB(224, 255, 230),
    .plot_selection = RGB(255, 214, 70), .warning = RGB(180, 105, 0),
    .plot_saturation = RGB(255, 76, 76), .plot_overlay_bg = RGB(14, 30, 18)
};

#define SUBPIXEL 16  /* World-transform denominator for sub-pixel trace coordinates. */

static int dip(HWND window, int value)
{
    return MulDiv(value, GetDpiForWindow(window), 96);
}

void plot_reset(Plot *plot)
{
    plot->left_pixel = 0.0;
    plot->right_pixel = CCD_POINTS - 1;
    plot->y_manual = false;
}

static void set_horizontal(Plot *plot, double left, double width)
{
    width = fmin(fmax(width, 8.0), CCD_POINTS - 1);
    plot->left_pixel = fmin(fmax(left, 0.0), CCD_POINTS - 1 - width);
    plot->right_pixel = plot->left_pixel + width;
}

bool plot_set_wavelength_span(Plot *plot, double left_x, double right_x)
{
    const Calibration *cal = plot->calibration;
    if (!cal || !cal->valid || !isfinite(left_x) || !isfinite(right_x)) return false;
    double first = cal->nm[0], last = cal->nm[CCD_POINTS - 1];
    double lower = fmin(first, last), upper = fmax(first, last);
    if (left_x < lower || left_x > upper || right_x < lower || right_x > upper ||
        (first < last ? left_x >= right_x : left_x <= right_x)) return false;
    double left_px = calibration_pixel_at(cal, left_x, 0, CCD_POINTS - 1);
    double right_px = calibration_pixel_at(cal, right_x, 0, CCD_POINTS - 1);
    if (right_px - left_px < 8.0 - 1e-8) return false;
    set_horizontal(plot, left_px, right_px - left_px);
    return true;
}

void plot_scale(Plot *plot, double fraction, double anchor)
{
    double width = (plot->right_pixel - plot->left_pixel) * fraction;
    width = fmin(fmax(width, 8.0), CCD_POINTS - 1);
    double mid = plot->left_pixel + anchor * (plot->right_pixel - plot->left_pixel);
    set_horizontal(plot, mid - anchor * width, width);
}
/* Keep the intensity window within [0, 65535] with a minimum span, anchored at y_low
   like set_horizontal does for the pixel axis. */
static void clamp_y(Plot *plot)
{
    double span = plot->y_high - plot->y_low;
    span = fmin(fmax(span, (double)PLOT_MIN_SPAN_Y), 65535.0);
    double low = fmin(fmax(plot->y_low, 0.0), 65535.0 - span);
    plot->y_low = low;
    plot->y_high = low + span;
}

int plot_ceiling(const Plot *plot);  /* Defined below; used by plot_y_range. */

void plot_y_range(const Plot *plot, double *low, double *high)
{
    if (plot->y_manual) {
        *low = plot->y_low;
        *high = plot->y_high;
    } else {
        *low = 0.0;
        *high = plot_ceiling(plot);
    }
}

void plot_scale_y(Plot *plot, double fraction, double anchor)
{
    double low, high;
    plot_y_range(plot, &low, &high);
    double span = (high - low) * fraction;
    span = fmin(fmax(span, (double)PLOT_MIN_SPAN_Y), 65535.0);
    double mid = low + anchor * (high - low);
    plot->y_low = mid - anchor * span;
    plot->y_high = plot->y_low + span;
    plot->y_manual = true;
    clamp_y(plot);
}

void plot_zoom_to(Plot *plot, double left_pixel, double right_pixel, double y_low, double y_high)
{
    double lo = fmin(left_pixel, right_pixel), hi = fmax(left_pixel, right_pixel);
    set_horizontal(plot, lo, hi - lo);
    plot->y_low = fmin(y_low, y_high);
    plot->y_high = fmax(y_low, y_high);
    plot->y_manual = true;
    clamp_y(plot);
}
static double axis_x(const Plot *plot, double pixel)
{
    return plot->wavelength ? calibration_at(plot->calibration, pixel) : pixel + 1.0;
}

/* Horizontal position in device pixels as a double, so the trace keeps sub-pixel precision. */
static double x_to_screen_f(const Plot *plot, RECT graph, double value)
{
    double left = axis_x(plot, plot->left_pixel);
    double span = axis_x(plot, plot->right_pixel) - left;
    if (span == 0.0) return graph.left;
    double fraction = (value - left) / span;
    fraction = fmin(fmax(fraction, -1.0), 2.0);
    return graph.left + fraction * (graph.right - graph.left);
}

static int x_to_screen(const Plot *plot, RECT graph, double value)
{
    return (int)lround(x_to_screen_f(plot, graph, value));
}

static double screen_x_f(const Plot *plot, RECT graph, double pixel)
{
    return x_to_screen_f(plot, graph, axis_x(plot, pixel));
}

static int screen_x(const Plot *plot, RECT graph, double pixel)
{
    return x_to_screen(plot, graph, axis_x(plot, pixel));
}

static double screen_pixel(const Plot *plot, RECT graph, int x)
{
    if (graph.right <= graph.left) return plot->left_pixel;
    double ratio = (double)(x - graph.left) / (graph.right - graph.left);
    ratio = fmin(fmax(ratio, 0.0), 1.0);
    double left = plot->left_pixel, right = plot->right_pixel;
    if (!plot->wavelength) return left + ratio * (right - left);
    double start = axis_x(plot, left), end = axis_x(plot, right);
    return calibration_pixel_at(plot->calibration, start + ratio * (end - start), left, right);
}

double plot_cursor_x(const Plot *plot, CursorId id)
{
    const Cursor *cursor = cursor_set_find(plot->cursors, id);
    return cursor ? axis_x(plot, cursor->pixel) : NAN;
}

static void reveal_cursor(Plot *plot, int pixel)
{
    if (pixel < plot->left_pixel || pixel > plot->right_pixel) {
        double width = plot->right_pixel - plot->left_pixel;
        set_horizontal(plot, pixel - width / 2.0, width);
    }
}

bool plot_set_cursor_x(Plot *plot, CursorId id, double x)
{
    const Cursor *cursor = cursor_set_find(plot->cursors, id);
    if (!cursor || !isfinite(x)) return false;
    double first = axis_x(plot, 0), last = axis_x(plot, CCD_POINTS - 1);
    double low = fmin(first, last), high = fmax(first, last);
    if (plot->wavelength && (x < low || x > high)) {
        /* An endpoint shown in the input may be rounded to ten significant digits. */
        double edge = x < low ? low : high;
        wchar_t displayed[40];
        double rounded;
        swprintf_s(displayed, _countof(displayed), L"%.10g", edge);
        if (parse_number(displayed, &rounded) && x == rounded) x = edge;
    }
    if (x < low || x > high || (!plot->wavelength && x != floor(x))) return false;
    double pixel = plot->wavelength
                       ? calibration_pixel_at(plot->calibration, x, 0, CCD_POINTS - 1)
                       : x - 1.0;
    if (!cursor_set_move(plot->cursors, id, pixel)) return false;
    reveal_cursor(plot, cursor->pixel);
    return true;
}

bool plot_step_cursor(Plot *plot, CursorId id, int step)
{
    const Cursor *cursor = cursor_set_find(plot->cursors, id);
    return cursor && cursor_set_move(plot->cursors, id, (double)cursor->pixel + step);
}

/* Leave 72 DIP below the canvas for X-axis ticks, 3 LabVIEW coordinate boxes, and axis caption. */
static RECT graph_rect(HWND window)
{
    RECT box;
    GetClientRect(window, &box);
    box.left += dip(window, 62);
    box.top += dip(window, 54);
    box.right -= dip(window, 26);
    box.bottom -= dip(window, 72);
    return box;
}

RECT plot_axis_box_rect(HWND window, PlotAxisBox box)
{
    RECT g = graph_rect(window);
    int gap = dip(window, 6);
    int span = max(0, g.right - g.left - 2 * gap);
    int side_w = min(dip(window, 94), span * 28 / 100);
    int mid_w = min(dip(window, 154), span - 2 * side_w);
    int box_h = dip(window, 24);
    int y = g.bottom + dip(window, 25);
    int mid = g.left + (g.right - g.left) / 2;
    if (box == PLOT_AXIS_LEFT_MIN) return (RECT){g.left, y, g.left + side_w, y + box_h};
    if (box == PLOT_AXIS_RIGHT_MAX) return (RECT){g.right - side_w, y, g.right, y + box_h};
    if (box == PLOT_AXIS_TARGET) return (RECT){mid - mid_w / 2, y, mid + mid_w / 2, y + box_h};
    return (RECT){0};
}

PlotAxisBox plot_axis_hit_test(HWND window, POINT pt)
{
    for (int i = PLOT_AXIS_LEFT_MIN; i <= PLOT_AXIS_RIGHT_MAX; ++i) {
        RECT r = plot_axis_box_rect(window, (PlotAxisBox)i);
        if (PtInRect(&r, pt)) return (PlotAxisBox)i;
    }
    return PLOT_AXIS_NONE;
}

static int visible_peak(const Plot *plot)
{
    int peak = 0;
    for (int i = (int)floor(plot->left_pixel); i <= (int)ceil(plot->right_pixel); ++i) {
        if (plot->camera->samples[i] > peak) peak = plot->camera->samples[i];
    }
    return peak;
}

double plot_grid_step(double minimum)
{
    if (minimum <= 0.0 || !isfinite(minimum)) return 0.0;
    double decade = pow(10.0, floor(log10(minimum)));
    if (decade <= 0.0) return minimum;
    const double factors[] = {1.0, 2.0, 2.5, 5.0, 10.0};
    for (int i = 0; i < _countof(factors); ++i) {
        double step = factors[i] * decade;
        if (step >= minimum) return step;
    }
    return minimum;
}

int plot_ceiling(const Plot *plot)
{
    if (plot->fixed_ceiling) return plot->fixed_ceiling;
    if (!plot->camera || !plot->camera->frame_count) return 65535;
    int peak = visible_peak(plot);
    double step = fmax(1.0, plot_grid_step(peak / 7.0));
    double ceiling = ceil(peak * 1.05 / step) * step;
    return (int)fmax(10.0, fmin(65535.0, ceiling));
}

/* Map an intensity count to a device-pixel Y within the graph's current range. */
static double screen_y_f(RECT graph, double value, double low, double high)
{
    double span = high - low;
    if (span <= 0.0) return graph.bottom;
    double fraction = (value - low) / span;
    return graph.bottom - fraction * (graph.bottom - graph.top);
}

static int screen_y(RECT graph, double value, double low, double high)
{
    return (int)lround(screen_y_f(graph, value, low, high));
}
static void text_in(HDC dc, RECT rect, const wchar_t *text, COLORREF color, UINT format)
{
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, format | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}

static void line(HDC dc, int x1, int y1, int x2, int y2)
{
    MoveToEx(dc, x1, y1, NULL);
    LineTo(dc, x2, y2);
}

static bool pixel_grid(const Plot *plot, HWND window, RECT graph)
{
    int first = (int)ceil(plot->left_pixel);
    int last = (int)floor(plot->right_pixel);
    int gap = dip(window, 8);
    if (last - first < 1 || (last - first) * gap > graph.right - graph.left) return false;
    int previous = screen_x(plot, graph, first);
    for (int i = first + 1; i <= last; ++i) {
        int x = screen_x(plot, graph, i);
        if (x - previous < gap) return false;
        previous = x;
    }
    return true;
}

/* True when samples are spread out enough to mark each one with a dot. */
static bool dots_fit(const Plot *plot, HWND window, RECT graph)
{
    int count = (int)floor(plot->right_pixel) - (int)ceil(plot->left_pixel);
    if (count < 1) return false;
    return (double)(graph.right - graph.left) / count >= dip(window, 4);
}

static void format_tick(wchar_t *text, size_t capacity, double value, double step, bool wavelength)
{
    if (!wavelength) {
        swprintf_s(text, capacity, L"%.0f", value);
        return;
    }
    if (step < 0.0001 || fabs(value) >= 1000000.0) {
        swprintf_s(text, capacity, L"%.8g", value);
        return;
    }
    int places = 0;
    while (places < 6 && fabs(step - round(step)) > 1e-8) {
        step *= 10.0;
        ++places;
    }
    swprintf_s(text, capacity, L"%.*f", places, value);
}

/* Format an intensity label with exactly as many decimals as the tick step needs
   (a 2.5-count step labels 102.5, not 102), so every label matches its gridline. */
static void format_intensity(wchar_t *text, size_t capacity, double value, double step)
{
    int places = 0;
    double scaled = step;
    while (places < 3 && fabs(scaled - round(scaled)) > 1e-6 * fmax(1.0, scaled)) {
        scaled *= 10.0;
        ++places;
    }
    swprintf_s(text, capacity, L"%.*f", places, value);
}
static void draw_grid(HWND window, HDC dc, RECT g, const Plot *plot, double y_low, double y_high,
                      bool per_pixel, const Theme *theme)
{
    int width = g.right - g.left, height = g.bottom - g.top;
    double y_span = y_high - y_low;
    double start = axis_x(plot, plot->left_pixel), end = axis_x(plot, plot->right_pixel);
    double low = fmin(start, end), high = fmax(start, end);
    double span = high - low;
    double xs = plot_grid_step(span * dip(window, 49) / width);
    double ys = fmax(1.0, plot_grid_step(y_span * dip(window, 32) / height));
    if (!plot->wavelength) xs = fmax(1.0, ceil(xs));

    HPEN minor = CreatePen(PS_SOLID, 1, theme->plot_grid_minor);
    HPEN major = CreatePen(PS_SOLID, 1, theme->plot_grid);
    HGDIOBJ old = SelectObject(dc, minor);
    if (per_pixel) {
        for (int i = (int)ceil(plot->left_pixel); i <= (int)floor(plot->right_pixel); ++i) {
            int x = screen_x(plot, g, i);
            line(dc, x, g.top, x, g.bottom);
        }
    } else if (xs > 0.0) {
        double xsub = plot->wavelength ? xs / 5.0 : fmax(1.0, xs / 5.0);
        if (xsub / span * width >= dip(window, 6)) {
            double first = ceil(low / xsub) * xsub;
            for (int i = 0; i <= width && first + i * xsub <= high; ++i) {
                int x = x_to_screen(plot, g, first + i * xsub);
                line(dc, x, g.top, x, g.bottom);
            }
        }
    }
    double ysub = ys / 5.0;
    if (ysub > 0.0 && ysub * height / y_span >= dip(window, 5)) {
        double first = ceil(y_low / ysub) * ysub;
        for (double y = first; y < y_high; y += ysub) {
            int sy = (int)lround(screen_y_f(g, y, y_low, y_high));
            if (sy <= g.top || sy >= g.bottom) continue;
            line(dc, g.left, sy, g.right, sy);
        }
    }
    SelectObject(dc, major);
    wchar_t label[48];
    double y_first = ceil(y_low / ys) * ys;
    for (double y = y_first; y <= y_high + ys * 1e-6; y += ys) {
        int sy = (int)lround(screen_y_f(g, y, y_low, y_high));
        if (sy < g.top - 1 || sy > g.bottom + 1) continue;
        line(dc, g.left, sy, g.right, sy);
        line(dc, g.left - dip(window, 5), sy, g.left, sy);
        if (sy - g.top < dip(window, 7) && y < y_high) continue;
        format_intensity(label, _countof(label), y, ys);
        RECT band = {0, sy - dip(window, 9), g.left - dip(window, 8), sy + dip(window, 9)};
        text_in(dc, band, label, theme->plot_text, DT_RIGHT);
    }

    if (xs > 0.0) {
        double first = ceil(low / xs) * xs;
        int previous = start < end ? -100000 : 100000;
        for (int i = 0; i <= width; ++i) {
            double value = first + i * xs;
            if (value > high) break;
            int x = x_to_screen(plot, g, value);
            line(dc, x, g.top, x, g.bottom);
            line(dc, x, g.bottom, x, g.bottom + dip(window, 5));
            format_tick(label, _countof(label), value, xs, plot->wavelength);
            SIZE size;
            GetTextExtentPoint32W(dc, label, (int)wcslen(label), &size);
            int half = (size.cx + 1) / 2;
            int gap = dip(window, 8);
            if ((start < end ? x - half - previous : previous - x - half) < gap ||
                x - half < 0 || x + half > g.right + dip(window, 31)) continue;
            RECT band = {x - half, g.bottom + dip(window, 5),
                         x + half + 1, g.bottom + dip(window, 25)};
            text_in(dc, band, label, theme->plot_text, DT_CENTER);
            previous = start < end ? x + half : x - half;
        }
    }
    SelectObject(dc, old);
    DeleteObject(major);
    DeleteObject(minor);
}
/* A 1-device-pixel cosmetic pen keeps its width under the world transform. */
static HPEN cosmetic_pen(DWORD style, COLORREF color)
{
    LOGBRUSH brush = {BS_SOLID, color, 0};
    return ExtCreatePen(PS_COSMETIC | style, 1, &brush, 0, NULL);
}

static void mark_dot(HDC dc, int x, int y, int radius, COLORREF color)
{
    RECT dot = {x - radius, y - radius, x + radius + 1, y + radius + 1};
    SetDCBrushColor(dc, color);
    FillRect(dc, &dot, GetStockObject(DC_BRUSH));
}

static bool draw_trace(HWND window, HDC dc, RECT graph, const Plot *plot,
                       double y_low, double y_high, const Theme *theme)
{
    int saved = SaveDC(dc);
    if (!saved) return false;
    int clip = IntersectClipRect(dc, graph.left, graph.top, graph.right + 1, graph.bottom + 1);
    if (clip == ERROR || clip == NULLREGION) {
        RestoreDC(dc, saved);
        return false;
    }
    int first = (int)floor(plot->left_pixel), last = (int)ceil(plot->right_pixel);

    /* Build the polyline in sub-pixel fixed point, then rasterize through a 1/SUBPIXEL
       world transform so endpoints land between device pixels without blurring. */
    static POINT points[2 * CCD_POINTS + 2];
    int count = 0;
    if (plot->trace_mode == PLOT_STEPS) {
        for (int i = first; i <= last; ++i) {
            double xl = screen_x_f(plot, graph, i - 0.5) * SUBPIXEL;
            double xr = screen_x_f(plot, graph, i + 0.5) * SUBPIXEL;
            double y = screen_y_f(graph, plot->camera->samples[i], y_low, y_high) * SUBPIXEL;
            points[count++] = (POINT){(LONG)lround(xl), (LONG)lround(y)};
            points[count++] = (POINT){(LONG)lround(xr), (LONG)lround(y)};
        }
    } else {
        for (int i = first; i <= last; ++i) {
            double x = screen_x_f(plot, graph, i) * SUBPIXEL;
            double y = screen_y_f(graph, plot->camera->samples[i], y_low, y_high) * SUBPIXEL;
            points[count++] = (POINT){(LONG)lround(x), (LONG)lround(y)};
        }
    }

    HPEN trace = cosmetic_pen(PS_SOLID, theme->plot_trace);
    HGDIOBJ old_pen = SelectObject(dc, trace);
    bool rendered = false;
    if (plot->trace_mode != PLOT_POINTS && count >= 2) {
        SetGraphicsMode(dc, GM_ADVANCED);
        XFORM xform = {1.0f / SUBPIXEL, 0, 0, 1.0f / SUBPIXEL, 0, 0};
        SetWorldTransform(dc, &xform);
        rendered = Polyline(dc, points, count) != 0;
        ModifyWorldTransform(dc, NULL, MWT_IDENTITY);
        SetGraphicsMode(dc, GM_COMPATIBLE);
    }

    bool dots = plot->trace_mode == PLOT_POINTS || dots_fit(plot, window, graph);
    if (dots) {
        int radius = plot->trace_mode == PLOT_POINTS ? dip(window, 1) : dip(window, 1);
        for (int i = first; i <= last; ++i) {
            int x = screen_x(plot, graph, i);
            int y = screen_y(graph, plot->camera->samples[i], y_low, y_high);
            if (y < graph.top || y > graph.bottom) continue;
            mark_dot(dc, x, y, radius, theme->plot_trace);
        }
    }
    if (plot->camera->full_scale) {
        for (int i = first; i <= last; ++i) {
            if (plot->camera->samples[i] != UINT16_MAX) continue;
            int x = screen_x(plot, graph, i);
            int y = screen_y(graph, UINT16_MAX, y_low, y_high);
            if (y < graph.top + 2) y = graph.top + 2;
            if (y <= graph.bottom) mark_dot(dc, x, y, dip(window, 2), theme->plot_saturation);
        }
    }
    SelectObject(dc, old_pen);
    DeleteObject(trace);

    RestoreDC(dc, saved);
    return rendered || dots;
}

static void draw_cursors(HWND window, HDC dc, RECT graph, const Plot *plot,
                         double y_low, double y_high, const Theme *theme)
{
    const CursorSet *set = plot->cursors;
    if (!set || !set->count) return;
    int saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc, graph.left, graph.top, graph.right + 1, graph.bottom + 1);
    int label_height = dip(window, 17);
    /* Draw the selected cursor above the others, including coincident positions. */
    for (int layer = 0; layer < 2; ++layer) {
        for (size_t i = 0; i < set->count; ++i) {
            const Cursor *cursor = &set->items[i];
            if ((cursor->id == set->active_id) != (layer != 0) ||
                cursor->pixel < plot->left_pixel || cursor->pixel > plot->right_pixel) continue;
            COLORREF color = cursor_color(cursor->id, theme->plot_bg);
            HPEN pen = cosmetic_pen(layer ? PS_DASH : PS_DOT, color);
            HGDIOBJ old_pen = SelectObject(dc, pen);
            int x = screen_x(plot, graph, cursor->pixel);
            int y = screen_y(graph, plot->camera->samples[cursor->pixel], y_low, y_high);
            line(dc, x, graph.top, x, graph.bottom);
            if (y >= graph.top && y <= graph.bottom) {
                line(dc, graph.left, y, graph.right, y);
                int radius = dip(window, layer ? 5 : 4);
                SelectObject(dc, GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc, color);
                Ellipse(dc, x - radius, y - radius, x + radius + 1, y + radius + 1);
            }
            SelectObject(dc, old_pen);
            DeleteObject(pen);

            wchar_t title[CURSOR_NAME_CAPACITY + 5];
            const wchar_t *prefix = cursor->role == CURSOR_ROLE_A ? L"A · " :
                                    cursor->role == CURSOR_ROLE_B ? L"B · " : L"";
            swprintf_s(title, _countof(title), L"%ls%ls", prefix, cursor->name);
            SIZE extent;
            GetTextExtentPoint32W(dc, title, (int)wcslen(title), &extent);
            int width = min(extent.cx + dip(window, 8), min(dip(window, 128), graph.right - graph.left));
            int label_x = max(graph.left, min(graph.right - width, x + dip(window, 6)));
            int rows = max(1, min(5, (graph.bottom - graph.top) / label_height));
            int label_y = graph.top + dip(window, 3) + (int)(i % rows) * label_height;
            RECT label = {label_x, label_y, label_x + width, label_y + label_height};
            SetDCBrushColor(dc, theme->plot_bg);
            FillRect(dc, &label, GetStockObject(DC_BRUSH));
            text_in(dc, label, title, color, DT_CENTER | DT_END_ELLIPSIS);
        }
    }
    RestoreDC(dc, saved);
}
/* Readout of the measured sample nearest the pointer, plus the intensity under it. */
static void draw_hover(HWND window, HDC dc, RECT graph, const Plot *plot,
                       double y_low, double y_high, const Theme *theme)
{
    if (!plot->hover || !plot->camera->frame_count) return;
    int pixel = (int)lround(screen_pixel(plot, graph, plot->hover_pt.x));
    pixel = (int)fmin(fmax(pixel, 0), CCD_POINTS - 1);
    double span = y_high - y_low;
    double under = y_low + (double)(graph.bottom - plot->hover_pt.y) / (graph.bottom - graph.top) * span;

    wchar_t text[160];
    if (plot->wavelength) {
        swprintf_s(text, _countof(text), L"像素 %d   ·   %.7g nm   ·   强度 %u   ·   指针 %.0f",
                   pixel + 1, plot->calibration->nm[pixel],
                   (unsigned)plot->camera->samples[pixel], under);
    } else {
        swprintf_s(text, _countof(text), L"像素 %d   ·   强度 %u   ·   指针 %.0f",
                   pixel + 1, (unsigned)plot->camera->samples[pixel], under);
    }
    SIZE size;
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
    int pad = dip(window, 6);
    RECT box = {graph.right - size.cx - pad * 2 - dip(window, 4), graph.top + dip(window, 4),
                graph.right - dip(window, 4), graph.top + dip(window, 4) + size.cy + pad};
    SetDCBrushColor(dc, theme->plot_overlay_bg);
    FillRect(dc, &box, GetStockObject(DC_BRUSH));
    text_in(dc, box, text, theme->plot_hover, DT_CENTER);

    int x = screen_x(plot, graph, pixel);
    int y = screen_y(graph, plot->camera->samples[pixel], y_low, y_high);
    if (y >= graph.top && y <= graph.bottom) {
        HPEN pen = cosmetic_pen(PS_SOLID, theme->plot_hover);
        HGDIOBJ old = SelectObject(dc, pen);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        int r = dip(window, 3);
        Rectangle(dc, x - r, y - r, x + r + 1, y + r + 1);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
}

static void draw_box(HDC dc, const Plot *plot, const Theme *theme)
{
    if (!plot->boxing) return;
    int left = min(plot->box_from.x, plot->box_to.x);
    int right = max(plot->box_from.x, plot->box_to.x);
    int top = min(plot->box_from.y, plot->box_to.y);
    int bottom = max(plot->box_from.y, plot->box_to.y);
    if (right - left < 2 && bottom - top < 2) return;
    HPEN pen = cosmetic_pen(PS_DOT, theme->plot_selection);
    HGDIOBJ old = SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, left, top, right, bottom);
    SelectObject(dc, old);
    DeleteObject(pen);
}

static bool paint_chart(HWND window, HDC dc, RECT client, RECT graph, const Plot *plot)
{
    const Theme *theme = plot->theme ? plot->theme : &default_theme;
    HFONT font = (HFONT)SendMessageW(window, WM_GETFONT, 0, 0);
    HGDIOBJ old_font = font ? SelectObject(dc, font) : NULL;

    UINT dpi = GetDpiForWindow(window);
    SetDCBrushColor(dc, theme->panel_bg);
    FillRect(dc, &client, GetStockObject(DC_BRUSH));
    theme_draw_panel_frame(dc, client, theme, true, dpi);
    SetBkMode(dc, TRANSPARENT);

    RECT header = {dip(window, 14), dip(window, 8), client.right - dip(window, 14), dip(window, 30)};
    text_in(dc, header, L"可见光谱仪数据", theme->text, DT_LEFT);

    bool has_frame = plot->camera && plot->camera->frame_count > 0;
    double y_low = 0.0, y_high = 65535.0;
    plot_y_range(plot, &y_low, &y_high);
    bool clipped = has_frame && visible_peak(plot) > y_high + 0.5;

    const wchar_t *badge = NULL;
    COLORREF badge_color = theme->muted_text;
    if (clipped) {
        badge = L"曲线超出当前量程";
        badge_color = theme->warning;
    } else if (has_frame && plot->camera->state != CAM_RUNNING) {
        badge = L"保留最后一帧";
        badge_color = theme->muted_text;
    }
    if (badge) text_in(dc, header, badge, badge_color, DT_RIGHT);

    RECT y_unit = {dip(window, 10), graph.top - dip(window, 22),
                   graph.left + dip(window, 90), graph.top - dip(window, 4)};
    text_in(dc, y_unit, L"Intensity(a.u.)", theme->plot_text, DT_LEFT);

    if (graph.right <= graph.left + 8 || graph.bottom <= graph.top + 8) {
        if (old_font) SelectObject(dc, old_font);
        return false;
    }

    RECT sunken = {graph.left - 2, graph.top - 2, graph.right + 2, graph.bottom + 2};
    theme_draw_sunken_box(dc, sunken, theme->plot_bg, theme, dpi);

    bool per_pixel = pixel_grid(plot, window, graph);
    draw_grid(window, dc, graph, plot, y_low, y_high, per_pixel, theme);

    if (plot->wavelength && isfinite(plot->target_wavelength) && plot->target_wavelength > 0.0) {
        int saved = SaveDC(dc);
        if (saved) {
            IntersectClipRect(dc, graph.left, graph.top, graph.right + 1, graph.bottom + 1);
            int tx = x_to_screen(plot, graph, plot->target_wavelength);
            if (tx >= graph.left && tx <= graph.right) {
                COLORREF target_color = theme->high_contrast ? theme->focus : RGB(0, 212, 255);
                HPEN marker = cosmetic_pen(PS_DASH, target_color);
                HGDIOBJ old_pen = SelectObject(dc, marker);
                line(dc, tx, graph.top, tx, graph.bottom);
                SelectObject(dc, old_pen);
                DeleteObject(marker);

                wchar_t tag[48];
                swprintf_s(tag, _countof(tag), L"对准 %.7g nm", plot->target_wavelength);
                SIZE extent;
                GetTextExtentPoint32W(dc, tag, (int)wcslen(tag), &extent);
                int tw = extent.cx + dip(window, 10), th = dip(window, 18);
                int lx = max(graph.left + 2, min(graph.right - tw - 2, tx + dip(window, 4)));
                RECT tag_rc = {lx, graph.bottom - th - dip(window, 4), lx + tw, graph.bottom - dip(window, 4)};
                SetDCBrushColor(dc, theme->plot_overlay_bg);
                FillRect(dc, &tag_rc, GetStockObject(DC_BRUSH));
                text_in(dc, tag_rc, tag, target_color, DT_CENTER);
            }
            RestoreDC(dc, saved);
        }
    }

    bool rendered = false;
    if (has_frame) {
        rendered = draw_trace(window, dc, graph, plot, y_low, y_high, theme);
        draw_cursors(window, dc, graph, plot, y_low, y_high, theme);
        draw_hover(window, dc, graph, plot, y_low, y_high, theme);
    } else {
        const wchar_t *empty = plot->camera && plot->camera->detail[0]
            ? plot->camera->detail : L"请连接 Mightex 光谱仪。";
        RECT prompt = {graph.left + dip(window, 12), graph.top, graph.right - dip(window, 12), graph.bottom};
        text_in(dc, prompt, empty, theme->plot_canvas_text, DT_CENTER | DT_END_ELLIPSIS);
        rendered = true;
    }

    draw_box(dc, plot, theme);

    for (int i = PLOT_AXIS_LEFT_MIN; i <= PLOT_AXIS_RIGHT_MAX; ++i) {
        RECT r = plot_axis_box_rect(window, (PlotAxisBox)i);
        bool active_target = (i == PLOT_AXIS_TARGET && isfinite(plot->target_wavelength) && plot->target_wavelength > 0.0);
        theme_draw_sunken_box(dc, r, active_target ? theme->indicator_bg : theme->control_bg, theme, dpi);

        wchar_t label[64];
        if (i == PLOT_AXIS_LEFT_MIN) {
            swprintf_s(label, _countof(label), plot->wavelength ? L"%.4f" : L"%.0f", axis_x(plot, plot->left_pixel));
        } else if (i == PLOT_AXIS_RIGHT_MAX) {
            swprintf_s(label, _countof(label), plot->wavelength ? L"%.4f" : L"%.0f", axis_x(plot, plot->right_pixel));
        } else if (active_target) {
            swprintf_s(label, _countof(label), L"对准: %.7g nm", plot->target_wavelength);
        } else {
            wcscpy_s(label, _countof(label), L"对准: 自动多峰");
        }
        RECT inner = {r.left + dip(window, 4), r.top, r.right - dip(window, 4), r.bottom};
        text_in(dc, inner, label, active_target ? theme->accent : theme->text, DT_CENTER | DT_END_ELLIPSIS);
    }

    RECT x_caption = {graph.left, graph.bottom + dip(window, 50), graph.right, graph.bottom + dip(window, 70)};
    text_in(dc, x_caption,
            plot->wavelength ? L"波长 (nm)  ·  点击左/右框输入横轴范围，点击中间框输入汞灯对准波长"
                                 : L"像素 (1–3648)  ·  中间框设置汞灯对准波长",
            theme->muted_text, DT_CENTER | DT_END_ELLIPSIS);

    if (old_font) SelectObject(dc, old_font);
    return rendered;
}

static void remember_paint(Plot *plot)
{
    ++plot->presentation_revision;
    const CameraView *frame = plot->camera;
    bool has_frame = frame && frame->frame_count;
    if (has_frame && (!plot->painted_frames || plot->painted_generation != frame->generation)) {
        ULONGLONG ticks;
        QueryInterruptTimePrecise(&ticks);
        ULONGLONG now = ticks / 10000;
        plot->paint_delay_ms = frame->frame_tick_ms && now >= frame->frame_tick_ms
            ? now - frame->frame_tick_ms : 0;
        plot->painted_interval_ms = plot->painted_frames ? now - plot->painted_frame_tick_ms : 0;
        plot->painted_frame_tick_ms = now;
        plot->painted_generation = frame->generation;
        ++plot->painted_frames;
    }
    if (plot->presented_camera)
        *plot->presented_camera = has_frame ? *frame : (CameraView){0};
    if (plot->presented_calibration) {
        const Calibration *cal = plot->calibration;
        bool matches = frame && frame->model[0] && frame->serial[0] && cal &&
                       calibration_matches(cal, frame->model, frame->serial);
        *plot->presented_calibration = matches ? *cal : (Calibration){0};
    }
}

static CursorId cursor_near_mouse(HWND window, const Plot *plot, RECT graph, POINT mouse)
{
    const CursorSet *set = plot->cursors;
    if (!set) return 0;
    CursorId hit = set->active_id;
    if (!plot->camera || !plot->camera->frame_count) return hit;
    double low, high;
    plot_y_range(plot, &low, &high);
    int best_x = dip(window, 7) + 1, best_y = INT_MAX;
    for (size_t i = 0; i < set->count; ++i) {
        const Cursor *cursor = &set->items[i];
        int pixel = cursor->pixel;
        if (pixel < plot->left_pixel || pixel > plot->right_pixel) continue;
        int dx = abs(screen_x(plot, graph, pixel) - mouse.x);
        if (dx > dip(window, 7) || dx > best_x) continue;
        int dy = abs(screen_y(graph, plot->camera->samples[pixel], low, high) - mouse.y);
        if (dx < best_x || dy < best_y || (dy == best_y && cursor->id == set->active_id)) {
            hit = cursor->id;
            best_x = dx;
            best_y = dy;
        }
    }
    return hit;
}

static void cursor_from_mouse(HWND window, Plot *plot, RECT graph, int x)
{
    if (!cursor_set_move(plot->cursors, plot->drag_cursor_id, screen_pixel(plot, graph, x))) return;
    InvalidateRect(window, NULL, FALSE);
    SendMessageW(GetParent(window), WM_PLOT_CHANGED, 0, 0);
}

static void begin_tracking(HWND window, Plot *plot)
{
    if (plot->tracking) return;
    TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, window, 0};
    if (TrackMouseEvent(&track)) plot->tracking = true;
}

/* Convert a rubber-band rectangle into a zoomed view, ignoring a click-sized box. */
static void commit_box(HWND window, Plot *plot, RECT graph)
{
    int left = min(plot->box_from.x, plot->box_to.x);
    int right = max(plot->box_from.x, plot->box_to.x);
    int top = min(plot->box_from.y, plot->box_to.y);
    int bottom = max(plot->box_from.y, plot->box_to.y);
    if (right - left < dip(window, 6) || bottom - top < dip(window, 6)) return;
    double px_left = screen_pixel(plot, graph, left);
    double px_right = screen_pixel(plot, graph, right);
    double y_low_now, y_high_now;
    plot_y_range(plot, &y_low_now, &y_high_now);
    double span = y_high_now - y_low_now;
    int height = graph.bottom - graph.top;
    double y_high = y_low_now + (double)(graph.bottom - top) / height * span;
    double y_low = y_low_now + (double)(graph.bottom - bottom) / height * span;
    plot_zoom_to(plot, px_left, px_right, y_low, y_high);
}

static void pan_by(Plot *plot, RECT graph, int dx, int dy)
{
    double width = plot->right_pixel - plot->left_pixel;
    double shift = (double)dx * width / (graph.right - graph.left);
    set_horizontal(plot, plot->left_pixel + shift, width);
    if (plot->y_manual) {
        double y_span = plot->y_high - plot->y_low;
        /* Screen Y grows downward while intensity grows upward, so the sign flips. */
        double y_shift = -(double)dy * y_span / (graph.bottom - graph.top);
        plot->y_low += y_shift;
        plot->y_high += y_shift;
        clamp_y(plot);
    }
}

static LRESULT CALLBACK chart_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *create = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
    }
    Plot *plot = (Plot *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (!plot) return DefWindowProcW(window, message, wparam, lparam);
    switch (message) {
    case WM_PAINT: {
        RECT graph = graph_rect(window);
        /* A pending paint must present one generation throughout the graph, even when
           the initial invalid region only covered a newly uncovered part of the window. */
        if (GetUpdateRect(window, NULL, FALSE)) InvalidateRect(window, &graph, FALSE);
        PAINTSTRUCT paint;
        HDC output = BeginPaint(window, &paint);
        RECT client;
        GetClientRect(window, &client);
        bool rendered = false;
        if (output && client.right && client.bottom && !IsRectEmpty(&paint.rcPaint)) {
            bool visible = RectVisible(output, &graph) != 0;
            HDC buffer = CreateCompatibleDC(output);
            HBITMAP bitmap = CreateCompatibleBitmap(output, client.right, client.bottom);
            if (buffer && bitmap) {
                HGDIOBJ old = SelectObject(buffer, bitmap);
                if (old && old != HGDI_ERROR) {
                    rendered = paint_chart(window, buffer, client, graph, plot);
                    if (!BitBlt(output, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY))
                        rendered = paint_chart(window, output, client, graph, plot);
                    SelectObject(buffer, old);
                } else {
                    rendered = paint_chart(window, output, client, graph, plot);
                }
            } else {
                rendered = paint_chart(window, output, client, graph, plot);
            }
            if (bitmap) DeleteObject(bitmap);
            if (buffer) DeleteDC(buffer);
            rendered = rendered && visible;
        }
        if (EndPaint(window, &paint) && rendered) remember_paint(plot);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(window, &pt);
            if (plot_axis_hit_test(window, pt) != PLOT_AXIS_NONE) {
                SetCursor(LoadCursorW(NULL, IDC_IBEAM));
                return TRUE;
            }
            RECT graph = graph_rect(window);
            if (!PtInRect(&graph, pt)) {
                SetCursor(LoadCursorW(NULL, IDC_ARROW));
                return TRUE;
            }
        }
        break;
    case WM_GETDLGCODE: {
        /* Arrows move the cursor; Esc resets the view. Tab and Enter stay with the
           dialog manager so keyboard focus can still leave the chart. */
        const MSG *msg = (const MSG *)lparam;
        LRESULT code = DLGC_WANTARROWS;
        if (msg && (msg->message == WM_KEYDOWN || msg->message == WM_CHAR) &&
            msg->wParam == VK_ESCAPE)
            code |= DLGC_WANTMESSAGE;
        return code;
    }
    case WM_CAPTURECHANGED:
        /* Capture taken away mid-gesture (modal dialog, Alt+Tab, other button):
           drop the gesture so a stale box or pan never applies later. */
        if ((HWND)lparam != window) {
            plot->drag_cursor_id = 0;
            if (plot->boxing || plot->panning) {
                plot->boxing = false;
                plot->panning = false;
                InvalidateRect(window, NULL, FALSE);
            }
        }
        return 0;
    case WM_MOUSEMOVE: {
        RECT graph = graph_rect(window);
        POINT mouse = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        bool inside = PtInRect(&graph, mouse) != FALSE;
        if (inside != plot->hover || (inside && (mouse.x != plot->hover_pt.x || mouse.y != plot->hover_pt.y))) {
            plot->hover = inside;
            plot->hover_pt = mouse;
            InvalidateRect(window, NULL, FALSE);
        }
        if (inside) begin_tracking(window, plot);
        if (GetCapture() == window) {
            if (plot->boxing) {
                plot->box_to = mouse;
                InvalidateRect(window, NULL, FALSE);
            } else if ((wparam & MK_RBUTTON) && plot->panning) {
                pan_by(plot, graph, plot->last_pan - mouse.x, plot->last_pan_y - mouse.y);
                plot->last_pan = mouse.x;
                plot->last_pan_y = mouse.y;
                InvalidateRect(window, NULL, FALSE);
            } else if (wparam & MK_LBUTTON) {
                cursor_from_mouse(window, plot, graph, mouse.x);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        plot->tracking = false;
        if (plot->hover) {
            plot->hover = false;
            InvalidateRect(window, NULL, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            plot_reset(plot);
            InvalidateRect(window, NULL, FALSE);
            return 0;
        }
        if (plot->cursors && (wparam == VK_LEFT || wparam == VK_RIGHT)) {
            int step = (GetKeyState(VK_SHIFT) & 0x8000) ? 10 : 1;
            if (plot_step_cursor(plot, plot->cursors->active_id, wparam == VK_LEFT ? -step : step)) {
                SendMessageW(GetParent(window), WM_PLOT_CHANGED, 0, 0);
                InvalidateRect(window, NULL, FALSE);
            }
            return 0;
        }
        break;
    case WM_LBUTTONDBLCLK: {
        POINT mouse = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        RECT graph = graph_rect(window);
        if (!PtInRect(&graph, mouse)) return 0;
        if (!(wparam & MK_SHIFT)) {
            plot_reset(plot);
            InvalidateRect(window, NULL, FALSE);
            return 0;
        }
    }
    /* fall through: a quick Shift+press still starts a box zoom. */
    case WM_LBUTTONDOWN: {
        POINT mouse = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        RECT graph = graph_rect(window);

        PlotAxisBox axis_box = plot_axis_hit_test(window, mouse);
        if (axis_box != PLOT_AXIS_NONE) {
            SendMessageW(GetParent(window), WM_PLOT_AXIS_EDIT, (WPARAM)axis_box, 0);
            return 0;
        }

        if (!PtInRect(&graph, mouse)) return 0;
        SetFocus(window);
        plot->drag_cursor_id = 0;
        if (wparam & MK_SHIFT) {
            SetCapture(window);
            plot->boxing = true;
            plot->box_from = plot->box_to = mouse;
            return 0;
        }
        plot->boxing = false;
        CursorId id = cursor_near_mouse(window, plot, graph, mouse);
        if (id && cursor_set_select(plot->cursors, id)) {
            plot->drag_cursor_id = id;
            SetCapture(window);
            cursor_from_mouse(window, plot, graph, mouse.x);
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        RECT graph = graph_rect(window);
        if (graph.right <= graph.left || plot->boxing) return 0;
        plot->last_pan = GET_X_LPARAM(lparam);
        plot->last_pan_y = GET_Y_LPARAM(lparam);
        plot->panning = true;
        SetCapture(window);
        return 0;
    }
    case WM_LBUTTONUP:
        plot->drag_cursor_id = 0;
        if (plot->boxing) {
            RECT graph = graph_rect(window);
            commit_box(window, plot, graph);
            plot->boxing = false;
            InvalidateRect(window, NULL, FALSE);
        }
        /* Keep capture while a right-button pan is still in progress. */
        if (GetCapture() == window && !plot->panning) ReleaseCapture();
        return 0;
    case WM_RBUTTONUP:
        plot->panning = false;
        /* Keep capture while the left button is still dragging a cursor. */
        if (GetCapture() == window && !(wparam & MK_LBUTTON)) ReleaseCapture();
        return 0;
    case WM_MOUSEWHEEL: {
        POINT mouse = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &mouse);
        RECT graph = graph_rect(window);
        if (!PtInRect(&graph, mouse)) break;
        double notches = GET_WHEEL_DELTA_WPARAM(wparam) / 120.0;
        if (wparam & MK_CONTROL) {
            double y_low, y_high;
            plot_y_range(plot, &y_low, &y_high);
            double fraction = (graph.bottom - mouse.y) / (double)(graph.bottom - graph.top);
            plot_scale_y(plot, pow(0.8, notches), fraction);
        } else {
            double pixel = screen_pixel(plot, graph, mouse.x);
            double anchor = (pixel - plot->left_pixel) / (plot->right_pixel - plot->left_pixel);
            plot_scale(plot, pow(0.8, notches), anchor);
        }
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool plot_register(HINSTANCE instance)
{
    WNDCLASSW wc = {
        .style = CS_DBLCLKS,
        .lpfnWndProc = chart_proc,
        .hInstance = instance,
        .hCursor = LoadCursorW(NULL, IDC_CROSS),
        .lpszClassName = L"MightexSpectrumChart"
    };
    return RegisterClassW(&wc) != 0;
}

