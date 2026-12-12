#include "plot.h"
#include "calibration_dialog.h"
#include "resource.h"
#include "command.h"
#include "notify.h"
#include "model_job.h"
#include "settings.h"
#include "theme.h"
#include "analysis.h"
#include "calibration.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>


enum { UI_REFRESH = 1 };
typedef enum { HG_IDLE, HG_COLLECTING, HG_PREVIEW } HgState;
static const struct {
    int id;
    const wchar_t *label;
    double min, max;
} optical_fields[] = {
    {ID_OPT_SLIT, L"狭缝 (µm)", 0.1, 5000.0},
    {ID_OPT_SLIT_FOCAL, L"狭缝焦距 (mm)", 1.0, 5000.0},
    {ID_OPT_GRATING, L"光栅 (线/mm)", 10.0, 6000.0},
    {ID_OPT_IMG_FOCAL, L"像方焦距 (mm)", 1.0, 5000.0}
};
static const int fixed_limits[] = {0, 5000, 10000, 20000, 40000, 65535};
static const wchar_t left_class[] = L"MightexSpectrumLeftPanel";

typedef struct {
    HINSTANCE instance;
    HWND window, chart, left_panel;
    HWND connect, start, start_menu, stop, export_xlsx, exposure, apply, slider, pixel, nm, import, calibrate;
    HWND range, range_value, range_apply, zoom_in, zoom_out, reset, trace_mode, help, model;
    HWND devices, live, output, quick, precision;
    HWND cursor_list, cursor_add, cursor_delete, cursor_rename, cursor_a, cursor_b, cursor_unassign;
    HWND cursor_unit, cursor_x, cursor_go, cursor_delta, cursor_snap, cursor_precision;
    HWND data, table, copy;
    HWND device_title, device_text, state_text, exposure_title, exposure_label;
    HWND frame_title, frame_text, diagnostics, cal_title, cal_text, cursor_title, status, hg_calibrate;
    HWND hg_apply, hg_cancel, hg_status, hg_details, hg_rows[HG_STANDARD_COUNT + 3][3];
    HWND axis_edit, left_stop, threshold, threshold_label, resolving;
    HWND optical[_countof(optical_fields)], optical_labels[_countof(optical_fields)];
    PlotAxisBox axis_box;
    HgState hg_state;
    Calibration hg_candidate;
    HgAverage hg_average;
    uint64_t hg_session;
    bool illuminated;
    int slider_before;
    HFONT section_font, text_font, strong_font;
    Theme theme;
    ThemeBrushes brushes;
    AppSettings settings;
    LayoutColumns columns;
    LayoutDrag drag;
    RECT body;
    int left_scroll, wheel_delta, hg_wheel_delta;
    int left_content, left_hg_height, left_cal_height, left_frame_height;
    bool left_preview;
    HWND last_focus;
    CameraView view;
    Spectrum presented;
    uint64_t cleared_generation;
    Calibration cal, pending_cal;
    Calibration startup_cal;
    bool has_startup_cal, autostart, started, profile_invalid, compare_intensity, live_every_frame;
    int startup_exposure, precision_digits;
    int capture_request;
    ULONGLONG request_until;
    const wchar_t *preferred_serial;
    CameraDevices device_list;
    Spectrum reference;
    OutputView output_view;
    OutputStatus single_output;
    Plot plot;
    CursorSet cursors;
    CursorId synced_cursor;
    double synced_x;
    bool syncing_list, synced_wave;
    bool data_open, wants_wave, slider_pending;
    int custom_ceiling;
    wchar_t toast[200];
    ULONGLONG toast_end;
} App;

static App app;

static bool action(int id);
static void reset_hg(void);
static bool hg_available(void);
static void try_hg_frame(void);
static void position_axis_edit(void);
static void finish_axis_edit(bool apply);
static bool available(int id);
static void refresh_status(void);
static void show_status(const wchar_t *message);
static void refresh_measurements(void);
static void refresh_diagnostics(void);
static INT_PTR CALLBACK theme_dialog_colors(UINT message, WPARAM wp, LPARAM lp);
static void redraw_cursors(void);
static bool presented_frame(void);
static bool presented_calibrated(void);
static Spectrum spectrum_snapshot(void);
static void show_output_details(void);

static UINT window_dpi(void)
{
    return GetDpiForWindow(app.window);
}

static int dip(int n)
{
    return layout_dip_to_px(n, window_dpi());
}

static int to_dip(int n)
{
    return layout_px_to_dip(n, window_dpi());
}

static void move(HWND window, RECT origin, int x, int y, int width, int height)
{
    MoveWindow(window, origin.left + dip(x), origin.top + dip(y), dip(width), dip(height), TRUE);
}

static void move_pixels(HWND window, RECT area)
{
    MoveWindow(window, area.left, area.top, area.right - area.left, area.bottom - area.top, TRUE);
}

static void button_state(HWND window, bool enabled)
{
    if ((IsWindowEnabled(window) != FALSE) != enabled) EnableWindow(window, enabled);
}

static bool set_text(HWND window, const wchar_t *text)
{
    wchar_t current[512];
    if (!window) return false;
    GetWindowTextW(window, current, _countof(current));
    return wcscmp(current, text) && SetWindowTextW(window, text);
}

static HWND child(HWND parent, const wchar_t *cls, const wchar_t *name, DWORD style, DWORD ex, int id)
{
    return CreateWindowExW(ex, cls, name, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1,
                           parent, (HMENU)(INT_PTR)id, app.instance, NULL);
}

static HWND control(const wchar_t *cls, const wchar_t *name, DWORD style, DWORD ex, int id)
{
    return child(app.window, cls, name, style, ex, id);
}

static HWND button_on(HWND parent, const wchar_t *text, int id)
{
    return child(parent, WC_BUTTONW, text, BS_OWNERDRAW | WS_TABSTOP, 0, id);
}

static HWND button(const wchar_t *text, int id)
{
    return button_on(app.window, text, id);
}

static HWND label(HWND parent, const wchar_t *text, DWORD style, int id)
{
    return child(parent, WC_STATICW, text, SS_NOPREFIX | style, 0, id);
}

static HFONT make_font(int size, int weight)
{
    return CreateFontW(-dip(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
}

static BOOL CALLBACK set_control_font(HWND child_window, LPARAM unused)
{
    (void)unused;
    HFONT font = app.text_font;
    if (child_window == app.device_title || child_window == app.exposure_title ||
        child_window == app.frame_title || child_window == app.cal_title || child_window == app.cursor_title)
        font = app.section_font;
    else if (child_window == app.state_text || child_window == app.resolving) font = app.strong_font;
    SendMessageW(child_window, WM_SETFONT, (WPARAM)font, TRUE);
    return TRUE;
}

static void set_fonts(void)
{
    HFONT old[] = {app.section_font, app.text_font, app.strong_font};
    app.section_font = make_font(15, FW_BOLD);
    app.text_font = make_font(13, FW_NORMAL);
    app.strong_font = make_font(13, FW_SEMIBOLD);
    EnumChildWindows(app.window, set_control_font, 0);
    for (int i = 0; i < _countof(old); ++i) DeleteObject(old[i]);
}

static const wchar_t *model_name(void)
{
    return app.view.model;
}

static const wchar_t *serial_number(void)
{
    return app.view.serial;
}

static bool connected_view(const CameraView *view)
{
    return view->model[0] && view->serial[0] &&
           (view->state == CAM_READY || view->state == CAM_WAITING ||
            view->state == CAM_RUNNING || view->state == CAM_STOPPED);
}

static bool connected(void)
{
    return connected_view(&app.view) && app.capture_request != ID_CONNECT && app.capture_request != ID_DEVICE;
}

static bool same_connection(uint64_t epoch)
{
    CameraView current;
    camera_snapshot(&current);
    if (connected() && connected_view(&current) && current.connection_epoch == epoch)
        return true;
    show_status(L"相机连接已变化，请重新连接后再试。");
    return false;
}

static bool matching_cal(void)
{
    return connected() && calibration_matches(&app.cal, model_name(), serial_number());
}


static int wrapped_label_height(HDC dc, HWND label_window, int width, UINT dpi)
{
    wchar_t text[512];
    int length = GetWindowTextW(label_window, text, _countof(text));
    RECT bounds = {0, 0, width, 0};
    int height = DrawTextW(dc, text, length, &bounds,
                           DT_CALCRECT | DT_WORDBREAK | DT_EXPANDTABS | DT_NOPREFIX);
    // Round up when converting back to DIPs so the control can fit the last line.
    return (int)((96 * height + dpi - 1) / dpi) + 2;
}

static void set_left_scroll(int position)
{
    RECT client;
    GetClientRect(app.left_panel, &client);
    int page = to_dip(client.bottom);
    int maximum = max(0, app.left_content - page);
    app.left_scroll = max(0, min(position, maximum));
    SCROLLINFO info = { .cbSize = sizeof(info), .fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL,
                        .nMin = 0, .nMax = max(0, app.left_content - 1), .nPage = (UINT)max(0, page),
                        .nPos = app.left_scroll };
    SetScrollInfo(app.left_panel, SB_VERT, &info, TRUE);
}

static void layout_left(bool force)
{
    RECT client;
    GetClientRect(app.left_panel, &client);
    int w = to_dip(client.right) - 24;
    if (w < 150) return;

    UINT dpi = window_dpi();
    HDC dc = GetDC(app.left_panel);
    if (!dc) return;
    HGDIOBJ previous_font = SelectObject(dc, app.text_font);
    int width_px = layout_dip_to_px(w, dpi);
    int status_height = wrapped_label_height(dc, app.hg_status, width_px, dpi);
    int cal_height = wrapped_label_height(dc, app.cal_text, width_px, dpi);
    int frame_height = max(105, wrapped_label_height(dc, app.frame_text, width_px, dpi));
    if (previous_font) SelectObject(dc, previous_font);
    ReleaseDC(app.left_panel, dc);

    bool preview = app.hg_state == HG_PREVIEW;
    if (!force && status_height == app.left_hg_height && cal_height == app.left_cal_height &&
        frame_height == app.left_frame_height && preview == app.left_preview) return;
    app.left_hg_height = status_height;
    app.left_cal_height = cal_height;
    app.left_frame_height = frame_height;
    app.left_preview = preview;

    const int frame_extra = frame_height - 105;
    const int status_y = 550 + frame_extra;
    int preview_y = status_y + status_height + 4;
    int apply_y = preview_y + 144;
    int cal_y = preview ? apply_y + 39 : preview_y + 4;
    const int table_y = cal_y + 140, row_height = 19;
    const int row_count = (int)_countof(app.hg_rows);
    int fit_y = table_y + row_height * row_count + 4;
    int edit_y = fit_y + cal_height + 3;
    int stop_y = edit_y + 70;
    app.left_content = stop_y + 30 + 9;
    set_left_scroll(app.left_scroll);

    RECT origin = {dip(12), -dip(app.left_scroll), 0, 0};
    int half = (w - 8) / 2, col = w / 3;
    move(app.device_title, origin, 24, 9, w - 24, 22);
    move(app.device_text, origin, 0, 36, w, 36);
    move(app.devices, origin, 0, 75, w, 188);
    move(app.exposure_title, origin, 0, 112, w, 22);
    move(app.slider, origin, 0, 136, 52, 138);
    move(app.exposure_label, origin, 56, 138, w - 56, 20);
    move(app.exposure, origin, 56, 160, w - 120, 27);
    move(app.apply, origin, w - 59, 159, 59, 29);
    move(app.diagnostics, origin, 56, 198, w - 56, 76);
    move(app.live, origin, 0, 278, w, 24);
    move(app.frame_title, origin, 24, 314, w - 24, 21);
    move(app.threshold_label, origin, 0, 342, w - 72, 23);
    move(app.threshold, origin, w - 67, 339, 67, 26);
    move(app.frame_text, origin, 0, 372, w, frame_height);
    move(app.resolving, origin, 0, 483 + frame_extra, w, 27);
    move(app.hg_calibrate, origin, 0, 516 + frame_extra, half, 29);
    move(app.hg_cancel, origin, half + 8, 516 + frame_extra, w - half - 8, 29);
    move(app.hg_status, origin, 0, status_y, w, status_height);
    if (preview) {
        move(app.hg_details, origin, 0, preview_y, w, 143);
        move(app.hg_apply, origin, 0, apply_y, w, 28);
    }
    ShowWindow(app.hg_details, preview ? SW_SHOWNA : SW_HIDE);
    ShowWindow(app.hg_apply, preview ? SW_SHOWNA : SW_HIDE);

    move(app.cal_title, origin, 0, cal_y, w, 22);
    for (int i = 0; i < _countof(app.optical); ++i) {
        move(app.optical_labels[i], origin, 0, cal_y + 30 + 27 * i, w - 86, 23);
        move(app.optical[i], origin, w - 82, cal_y + 27 + 27 * i, 82, 24);
    }
    const int column_edges[] = {origin.left, origin.left + dip(col),
                                origin.left + dip(2 * col), origin.left + dip(w)};
    int row_top = origin.top + dip(table_y);
    for (int row = 0; row < row_count; ++row) {
        int row_bottom = origin.top + dip(table_y + row_height * (row + 1));
        for (int i = 0; i < 3; ++i)
            move_pixels(app.hg_rows[row][i], (RECT){column_edges[i], row_top, column_edges[i + 1], row_bottom});
        row_top = row_bottom;
    }
    move(app.cal_text, origin, 0, fit_y, w, cal_height);
    move(app.calibrate, origin, 0, edit_y, half, 28);
    move(app.quick, origin, half + 8, edit_y, w - half - 8, 28);
    move(app.import, origin, 0, edit_y + 33, w, 28);
    move(app.left_stop, origin, (w - 96) / 2, stop_y, 96, 30);
    RedrawWindow(app.left_panel, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void set_left_text(HWND window, const wchar_t *text)
{
    if (set_text(window, text) || (app.hg_state == HG_PREVIEW) != app.left_preview)
        layout_left(false);
}

static void scroll_left(int position)
{
    int old = app.left_scroll;
    set_left_scroll(position);
    if (old == app.left_scroll) return;

    int delta = dip(old) - dip(app.left_scroll);
    HDWP batch = BeginDeferWindowPos(64);
    for (HWND child = GetWindow(app.left_panel, GW_CHILD); child && batch; child = GetWindow(child, GW_HWNDNEXT)) {
        RECT bounds;
        GetWindowRect(child, &bounds);
        MapWindowPoints(HWND_DESKTOP, app.left_panel, (POINT *)&bounds, 2);
        batch = DeferWindowPos(batch, child, NULL, bounds.left, bounds.top + delta, 0, 0,
                               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOREDRAW);
    }
    if (!batch || !EndDeferWindowPos(batch)) {
        layout_left(true);
        return;
    }

    RedrawWindow(app.left_panel, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void reveal_left_range(HWND first, HWND last)
{
    if (!first || GetParent(first) != app.left_panel) return;
    RECT bounds, panel;
    GetWindowRect(first, &bounds);
    MapWindowPoints(HWND_DESKTOP, app.left_panel, (POINT *)&bounds, 2);
    GetClientRect(app.left_panel, &panel);
    const int margin = dip(6);
    if (last != first) {
        RECT end;
        GetWindowRect(last, &end);
        MapWindowPoints(HWND_DESKTOP, app.left_panel, (POINT *)&end, 2);
        if (end.bottom - bounds.top <= panel.bottom - 2 * margin) bounds.bottom = end.bottom;
    }
    if (bounds.top < margin) scroll_left(app.left_scroll + to_dip(bounds.top - margin));
    else if (bounds.bottom > panel.bottom - margin)
        scroll_left(app.left_scroll + to_dip(bounds.bottom - panel.bottom + margin));
}

static void reveal_left(HWND focus)
{
    reveal_left_range(focus, focus);
}

static bool window_contains(HWND window, POINT pointer)
{
    RECT bounds;
    return IsWindowVisible(window) && GetWindowRect(window, &bounds) && PtInRect(&bounds, pointer);
}

static bool scroll_hg_preview(WPARAM wp, LPARAM lp)
{
    POINT pointer = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (app.hg_state != HG_PREVIEW || !window_contains(app.hg_details, pointer)) return false;

    RECT panel;
    if (!ScreenToClient(app.left_panel, &pointer) || !GetClientRect(app.left_panel, &panel) ||
        !PtInRect(&panel, pointer) || SendMessageW(app.devices, CB_GETDROPPEDSTATE, 0, 0)) return false;

    app.hg_wheel_delta += GET_WHEEL_DELTA_WPARAM(wp);
    int notches = app.hg_wheel_delta / WHEEL_DELTA;
    app.hg_wheel_delta %= WHEEL_DELTA;
    if (notches) {
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (lines == WHEEL_PAGESCROLL) {
            for (int i = 0; i < abs(notches); ++i)
                SendMessageW(app.hg_details, WM_VSCROLL, notches > 0 ? SB_PAGEUP : SB_PAGEDOWN, 0);
        } else if (lines) {
            UINT count = (UINT)SendMessageW(app.hg_details, EM_GETLINECOUNT, 0, 0);
            SendMessageW(app.hg_details, EM_LINESCROLL, 0, -notches * (int)min(lines, count));
        }
    }
    return true;
}

static LRESULT CALLBACK hg_details_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                        UINT_PTR id, DWORD_PTR unused)
{
    (void)unused;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, hg_details_proc, id);
    if (message == WM_MOUSEWHEEL) {
        POINT pointer = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (window_contains(app.left_panel, pointer))
            return SendMessageW(app.left_panel, message, wp, lp);
        if (window_contains(app.chart, pointer))
            return SendMessageW(app.chart, message, wp, lp);
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}

static void layout(void)
{
    RECT client;
    GetClientRect(app.window, &client);
    int width = to_dip(client.right);
    if (!app.chart || width < LAYOUT_MIN_WIDTH_DIP) return;
    RECT top = {dip(10), 0, 0, 0};
    // Compact only the toolbar on narrow screens, keeping all commands in reach.
    bool compact = width < 1030;
    const struct { HWND button; int wide, narrow; } tools[] = {
        {app.connect, 88, 78}, {app.start, 95, 78}, {app.start_menu, 28, 24}, {app.stop, 64, 48},
        {app.export_xlsx, 108, 92}, {app.copy, 86, 72}, {app.data, 88, 72}, {app.output, 84, 80},
        {app.model, 86, 74}, {app.help, 51, 46}
    };
    int x = 0;
    for (int i = 0; i < _countof(tools); ++i) {
        int w = compact ? tools[i].narrow : tools[i].wide;
        move(tools[i].button, top, x, 8, w, 30);
        x += w + (tools[i].button == app.start ? 1 : compact ? 5 : 7);
    }
    move(app.state_text, top, x, 8, width - x - 20, 30);

    int bottom = client.bottom - dip(31);
    if (bottom <= dip(72)) return;
    app.body = (RECT){dip(10), dip(46), client.right - dip(10), bottom};
    app.columns = layout_columns(app.body, window_dpi(), app.settings.widths);
    RECT previous_left;
    GetWindowRect(app.left_panel, &previous_left);
    MapWindowPoints(HWND_DESKTOP, app.window, (POINT *)&previous_left, 2);
    /* Keep the left pane outside the chart while its sibling windows move. */
    bool grow_left = app.columns.left.right > previous_left.right;
    if (!grow_left) move_pixels(app.left_panel, app.columns.left);

    RECT center = app.columns.center;
    int cw = to_dip(center.right - center.left);
    int ch = to_dip(center.bottom - center.top);
    bool custom = SendMessageW(app.range, CB_GETCURSEL, 0, 0) == _countof(fixed_limits);
    int plot_top = custom ? 75 : 40;
    move(app.pixel, center, 5, 4, 49, 28);
    move(app.nm, center, 57, 4, 55, 28);
    move(app.range, center, 120, 5, 110, 200);
    move(app.trace_mode, center, 237, 5, 81, 160);
    bool tight = cw < 445;
    if (tight) {
        plot_top = 75;
        move(app.zoom_out, center, cw - 117, 39, 30, 28);
        move(app.zoom_in, center, cw - 83, 39, 30, 28);
        move(app.reset, center, cw - 49, 39, 45, 28);
    } else {
        move(app.zoom_out, center, cw - 117, 4, 30, 28);
        move(app.zoom_in, center, cw - 83, 4, 30, 28);
        move(app.reset, center, cw - 49, 4, 45, 28);
    }
    move(app.range_value, center, 120, 39, 104, 28);
    move(app.range_apply, center, 231, 39, 49, 28);
    ShowWindow(app.range_value, custom ? SW_SHOW : SW_HIDE);
    ShowWindow(app.range_apply, custom ? SW_SHOW : SW_HIDE);

    int table_height = app.data_open ? min(162, max(84, ch / 3)) : 0;
    int chart_height = max(1, ch - plot_top - table_height - (app.data_open ? 6 : 0));
    move(app.chart, center, 1, plot_top, cw - 2, chart_height);
    position_axis_edit();
    move(app.table, center, 1, plot_top + chart_height + 6, cw - 2, table_height);
    if (app.data_open) {
        int bar = GetSystemMetricsForDpi(SM_CXVSCROLL, window_dpi());
        ListView_SetColumnWidth(app.table, 0, dip(75));
        ListView_SetColumnWidth(app.table, 1, dip(114));
        ListView_SetColumnWidth(app.table, 2, max(dip(70), dip(cw - 196) - bar));
    }
    ShowWindow(app.table, app.data_open ? SW_SHOW : SW_HIDE);

    RECT right = app.columns.right;
    int rw = to_dip(right.right - right.left) - 20;
    int rows = max(68, ch - 270);
    int y = 38 + rows;
    int third = (rw - 8) / 3;
    int role_w = (rw - 8) / 3;
    move(app.cursor_title, right, 10, 9, rw, 23);
    move(app.cursor_list, right, 10, 36, rw, rows);
    /* Reserve the scrollbar even before the list overflows, and let names absorb the remaining width. */
    const UINT dpi = window_dpi();
    const int padding = dip(14);
    const int role_width = max(dip(36), ListView_GetStringWidth(app.cursor_list, L"A/B") + padding);
    const int pixel_width = max(dip(50), ListView_GetStringWidth(app.cursor_list, L"8888") + padding);
    const int intensity_width = max(dip(64), ListView_GetStringWidth(app.cursor_list, L"65535") + padding);
    RECT list_client;
    GetClientRect(app.cursor_list, &list_client);
    int reserved_width = dip(rw) - 2 * GetSystemMetricsForDpi(SM_CXEDGE, dpi) -
                         GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
    int name_width = max(dip(28), min((int)list_client.right, reserved_width) -
                         role_width - pixel_width - intensity_width);
    ListView_SetColumnWidth(app.cursor_list, 0, name_width);
    ListView_SetColumnWidth(app.cursor_list, 1, role_width);
    ListView_SetColumnWidth(app.cursor_list, 2, pixel_width);
    ListView_SetColumnWidth(app.cursor_list, 3, intensity_width);
    move(app.cursor_add, right, 10, y + 5, third, 28);
    move(app.cursor_rename, right, 14 + third, y + 5, third, 28);
    move(app.cursor_delete, right, 18 + 2 * third, y + 5, rw - 2 * third - 8, 28);
    move(app.cursor_a, right, 10, y + 38, role_w, 28);
    move(app.cursor_b, right, 14 + role_w, y + 38, role_w, 28);
    move(app.cursor_unassign, right, 18 + 2 * role_w, y + 38, rw - 2 * role_w - 8, 28);
    move(app.cursor_unit, right, 10, y + 75, rw, 18);
    move(app.cursor_x, right, 10, y + 95, rw - 59, 27);
    move(app.cursor_go, right, 10 + rw - 53, y + 94, 53, 29);
    move(app.cursor_snap, right, 10, y + 130, rw, 20);
    move(app.cursor_delta, right, 10, y + 155, rw, 53);
    move(app.cursor_precision, right, 10, y + 208, rw - 66, 22);
    move(app.precision, right, 10 + rw - 62, y + 206, 62, 158);
    move(app.status, (RECT){dip(12), bottom + dip(4), 0, 0}, 0, 0, width - 24, 22);
    if (grow_left) move_pixels(app.left_panel, app.columns.left);
    layout_left(true);
    InvalidateRect(app.window, NULL, FALSE);
}

static void show_status(const wchar_t *message)
{
    wcscpy_s(app.toast, _countof(app.toast), message);
    app.toast_end = GetTickCount64() + 9000;
    refresh_status();
}

static void show_help(void)
{
    MessageBoxW(app.window,
        L"曲线只连接实测采样点，不做插值或平滑，游标读数都是实测值。\n\n"
        L"显示模式\n"
        L"· 连线：相邻采样点之间画直线，不生成新的强度值。\n"
        L"· 阶梯：每个采样点的强度保持在它自己的像素区间内。\n"
        L"· 仅数据点：只画采样点本身。\n\n"
        L"鼠标\n"
        L"· 左键单击或拖动：放置当前游标，吸附到最近的采样点。\n"
        L"· 点到另一个游标上：切换当前游标。\n"
        L"· 滚轮：以指针为中心缩放波长轴。\n"
        L"· Ctrl + 滚轮：以指针为中心缩放强度轴。\n"
        L"· Shift + 左键拖框：框选放大该区域。\n"
        L"· 右键拖动：平移；强度轴已缩放时同时平移强度轴。\n"
        L"· 双击图区：恢复全图。\n\n"
        L"键盘\n"
        L"· ← →：当前游标移动 1 个采样点，按住 Shift 一次移动 10 个。\n"
        L"· Esc：恢复全图。\n"
        L"· Space：开始普通采集或停止。在编辑框、列表和按钮中保留控件的键盘操作。\n"
        L"· F1：打开本说明。",
        L"光谱图操作说明", MB_OK | MB_ICONINFORMATION);
}

static const wchar_t *state_label(void)
{
    switch (app.view.state) {
    case CAM_SEARCHING: return L"正在连接";
    case CAM_READY: return L"就绪";
    case CAM_WAITING: return L"等待首帧";
    case CAM_RUNNING: return L"正在采集";
    case CAM_STOPPED: return L"采集已停止";
    case CAM_ERROR: return L"连接故障";
    default: return L"相机未就绪";
    }
}


static bool active_capture(void)
{
    return app.view.state == CAM_RUNNING || app.view.state == CAM_WAITING;
}

static bool ready_to_start(void)
{
    return connected() && (app.view.state == CAM_READY || app.view.state == CAM_STOPPED);
}

static bool output_busy(OutputState state)
{
    return state == OUTPUT_ACTIVE || state == OUTPUT_FINISHING;
}

static bool presented_frame(void)
{
    const CameraView *frame = &app.presented.frame;
    return connected() && frame->frame_count && app.view.frame_count && frame->generation > app.cleared_generation &&
           frame->connection_epoch == app.view.connection_epoch &&
           !_wcsicmp(frame->model, app.view.model) && !_wcsicmp(frame->serial, app.view.serial);
}

static bool presented_calibrated(void)
{
    return presented_frame() && !app.profile_invalid &&
           calibration_matches(&app.presented.cal, app.presented.frame.model, app.presented.frame.serial);
}

static const Cursor *selected_cursor(void)
{
    return cursor_set_find(&app.cursors, app.cursors.active_id);
}

static bool available(int id)
{
    CameraState state = app.view.state;
    bool identified = connected();
    bool frozen = output_busy(app.output_view.book.state) || output_busy(app.output_view.batch.state);
    bool frame = presented_frame();
    switch (id) {
    case ID_HELP: case ID_ABOUT: case ID_EXIT: case ID_OUTPUT: case ID_OUTPUT_STATUS: return true;
    case ID_MODEL: return !app.capture_request && state != CAM_SEARCHING && !active_capture() &&
                          !frozen && !app.output_view.writing &&
                          !output_busy(app.single_output.state);
    case ID_CONNECT: return !app.capture_request && state != CAM_SEARCHING && !active_capture();
    case ID_DEVICE:
        return !app.capture_request && state != CAM_SEARCHING && !active_capture() && !frozen &&
               (app.device_list.count > 1 || (app.device_list.count && !identified));
    }
    if (!identified) return false;
    switch (id) {
    case ID_START: case ID_START_MENU:
        return !app.capture_request && ready_to_start();
    case ID_START_RECORD:
        return !app.capture_request && ready_to_start() && !output_busy(app.output_view.book.state);
    case ID_STOP: case ID_LEFT_STOP: return !app.capture_request && active_capture();
    case ID_APPLY: case ID_SLIDER: return state != CAM_SEARCHING && state != CAM_ERROR;
    case ID_NM: return matching_cal();
    case ID_SAVE: return matching_cal() || app.pending_cal.valid;
    case ID_AUTO_HG: return hg_available() && app.hg_state == HG_IDLE;
    case ID_HG_APPLY: return hg_available() && app.hg_state == HG_PREVIEW;
    case ID_HG_CANCEL: return app.hg_state != HG_IDLE;
    case ID_CALIBRATE: case ID_LINEAR: case ID_QUICK: case ID_HISTORY:
        return identified && !frozen;
    case ID_PRESET:
        return identified && !frozen && !_wcsicmp(model_name(), L"TCN-1304-U") &&
               !_wcsicmp(serial_number(), L"13-141028-003");
    case ID_LAST_IMPORT: return identified && !frozen && app.cal.last_import[0];
    case ID_IMPORT: return !frozen;
    case ID_COPY: case ID_EXPORT: case ID_REFERENCE: case ID_DATA:
    case ID_ZOOM_IN: case ID_ZOOM_OUT: case ID_RESET: return frame;
    case ID_RANGE_EXPORT: case ID_RANGE_COPY: return presented_calibrated();
    case ID_EXPORT_XLSX: return presented_frame();
    case ID_COMPARE: return frame && app.reference.frame.frame_count;
    case ID_RESIDUAL: return matching_cal() && app.cal.count;
    case ID_BATCH:
        return !app.capture_request && (ready_to_start() || active_capture()) &&
               !output_busy(app.output_view.batch.state);
    case ID_CURSOR_ADD:
        return frame && !app.cursors.defaults_pending;
    case ID_CURSOR_CLEAR: return frame && app.cursors.count != 0;
    case ID_CURSOR_RENAME: case ID_CURSOR_DELETE: case ID_CURSOR_GO:
    case ID_CURSOR_ROLE_A: case ID_CURSOR_ROLE_B: return frame && selected_cursor() != NULL;
    case ID_CURSOR_UNASSIGN: {
        const Cursor *cursor = selected_cursor();
        return frame && cursor && cursor->role != CURSOR_ROLE_NONE;
    }
    default: return true;
    }
}

static bool checked(int id)
{
    switch (id) {
    case ID_DATA: return app.data_open;
    case ID_LIVE: return app.live_every_frame;
    case ID_COMPARE_MODE: return app.compare_intensity;
    default: return false;
    }
}

static void update_menu(HMENU menu)
{
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        UINT id = GetMenuItemID(menu, i);
        if (!id || id == (UINT)-1) continue;
        EnableMenuItem(menu, id, MF_BYCOMMAND | (available((int)id) ? MF_ENABLED : MF_GRAYED));
        CheckMenuItem(menu, id, MF_BYCOMMAND | (checked((int)id) ? MF_CHECKED : MF_UNCHECKED));
    }
}

static void update_controls(void)
{
    const struct { HWND hwnd; int action_id; } controls[] = {
        {app.connect, ID_CONNECT}, {app.start, ID_START}, {app.start_menu, ID_START_MENU}, {app.stop, ID_STOP},
        {app.export_xlsx, ID_EXPORT_XLSX}, {app.apply, ID_APPLY}, {app.slider, ID_SLIDER}, {app.nm, ID_NM},
        {app.devices, ID_DEVICE}, {app.live, ID_LIVE}, {app.model, ID_MODEL},
        {app.left_stop, ID_LEFT_STOP}, {app.hg_calibrate, ID_AUTO_HG}, {app.hg_apply, ID_HG_APPLY},
        {app.hg_cancel, ID_HG_CANCEL}, {app.calibrate, ID_CALIBRATE}, {app.quick, ID_QUICK},
        {app.import, ID_IMPORT}, {app.copy, ID_COPY}, {app.cursor_add, ID_CURSOR_ADD},
        {app.cursor_delete, ID_CURSOR_DELETE}, {app.cursor_rename, ID_CURSOR_RENAME},
        {app.cursor_a, ID_CURSOR_ROLE_A}, {app.cursor_b, ID_CURSOR_ROLE_B}, {app.cursor_unassign, ID_CURSOR_UNASSIGN},
        {app.cursor_x, ID_CURSOR_GO}, {app.cursor_go, ID_CURSOR_GO},
        {app.exposure, ID_APPLY}, {app.output, ID_OUTPUT}, {app.data, ID_DATA}, {app.pixel, ID_PIXELS},
        {app.chart, ID_DATA}, {app.table, ID_DATA}, {app.cursor_list, ID_DATA}, {app.range, ID_RANGE},
        {app.trace_mode, ID_TRACE_MODE}, {app.range_value, ID_RANGE_APPLY}, {app.range_apply, ID_RANGE_APPLY},
        {app.precision, ID_PRECISION}, {app.zoom_out, ID_ZOOM_OUT}, {app.zoom_in, ID_ZOOM_IN},
        {app.reset, ID_RESET}, {app.threshold, ID_LIGHT_THRESHOLD}
    };
    for (int i = 0; i < _countof(controls); ++i)
        button_state(controls[i].hwnd, available(controls[i].action_id));
    for (int i = 0; i < _countof(app.optical); ++i) button_state(app.optical[i], connected());
}

static const wchar_t *persistent_fault(void)
{
    if (app.profile_invalid) return L"本地标定无法读取：已停用波长，请重新导入、校准或选择有效预设。";
    if (app.output_view.book.state == OUTPUT_FAILED) return app.output_view.book.detail;
    if (app.output_view.batch.state == OUTPUT_FAILED) return app.output_view.batch.detail;
    if (app.output_view.live_failed) return L"实时 CSV 输出失败，请检查文件占用、磁盘和权限。数据输出 → 状态详情。";
    if (app.single_output.state == OUTPUT_FAILED) return app.single_output.detail;
    return NULL;
}

static void refresh_status(void)
{
    wchar_t text[512];
    const wchar_t *state = state_label(), *record = L"";
    switch (app.output_view.book.state) {
    case OUTPUT_ACTIVE: record = L" · Excel 录制中"; break;
    case OUTPUT_FINISHING: record = L" · Excel 结算中"; break;
    case OUTPUT_FAILED: record = L" · Excel 录制失败"; break;
    default: break;
    }
    swprintf_s(text, _countof(text), L"%ls%ls", state, record);
    set_text(app.state_text, text);
    const wchar_t *fault = persistent_fault();
    if (fault) {
        swprintf_s(text, _countof(text), L"%ls%ls | %ls", state, record, fault);
        set_text(app.status, text);
    } else if (app.toast_end) {
        set_text(app.status, app.toast);
    } else {
        swprintf_s(text, _countof(text), L"%ls%ls", app.view.detail[0] ? app.view.detail : state, record);
        set_text(app.status, text);
    }
}

static void refresh_diagnostics(void)
{
    wchar_t text[160];
    if (presented_frame()) {
        const CameraView *frame = &app.presented.frame;
        ULONGLONG ticks;
        QueryInterruptTimePrecise(&ticks);
        ULONGLONG now = ticks / 10000;
        wchar_t interval[28] = L"—";
        if (frame->session_frame_count > 1)
            swprintf_s(interval, _countof(interval), L"%llu ms", frame->frame_interval_ms);
        ULONGLONG delay = app.plot.paint_delay_ms;
        ULONGLONG age = now >= frame->frame_tick_ms ? now - frame->frame_tick_ms : 0;
        swprintf_s(text, _countof(text), L"显示帧 #%llu\n帧间隔 %ls\n绘制延迟 %llu ms\n画面年龄 %llu ms",
                   (unsigned long long)frame->frame_count, interval, delay, age);
    } else {
        wcscpy_s(text, _countof(text), L"显示帧 —\n帧间隔 —\n绘制延迟 —\n画面年龄 —");
    }
    set_text(app.diagnostics, text);
}

static void refresh_calibration_labels(void)
{
    bool matched = matching_cal();
    for (int row = 0; row < HG_STANDARD_COUNT + 2; ++row) {
        wchar_t wavelength[24] = L"—", pixel_label[24] = L"—", predicted[24] = L"—";
        int pixel = 0;
        if (row >= HG_STANDARD_COUNT) {
            pixel = row == HG_STANDARD_COUNT ? 1 : CCD_POINTS;
        } else {
            double reference = hg_standard_wavelengths[row];
            swprintf_s(wavelength, _countof(wavelength), L"%.3f", reference);
            for (int i = 0; matched && i < app.cal.count; ++i) {
                if (fabs(app.cal.reference[i].wavelength - reference) < 0.0005) {
                    pixel = app.cal.reference[i].pixel;
                    break;
                }
            }
        }
        if (pixel) swprintf_s(pixel_label, _countof(pixel_label), L"%d", pixel);
        if (matched && pixel) swprintf_s(predicted, _countof(predicted), L"%.8g", app.cal.nm[pixel - 1]);
        set_text(app.hg_rows[row + 1][0], wavelength);
        set_text(app.hg_rows[row + 1][1], pixel_label);
        set_text(app.hg_rows[row + 1][2], predicted);
    }
    wchar_t text[256];
    LinearFit fit;
    bool has_r2;
    const wchar_t *source = matched ? calibration_source(app.cal.source) :
        app.profile_invalid ? L"本地标定读取失败" : app.pending_cal.valid ? L"等待匹配相机" : L"未标定";
    if (matched && calibration_quality(&app.cal, &fit, &has_r2)) {
        if (has_r2) {
            swprintf_s(text, _countof(text), L"%ls%ls\nslope %.9g\nintercept %.9g\nr %.9g\nRSQ %.9g",
                       source, fit.r_squared < 0.99 ? L" · 拟合偏低" : L"",
                       fit.slope, fit.intercept, fit.r, fit.r_squared);
        } else {
            swprintf_s(text, _countof(text), L"%ls\nslope %.9g\nintercept %.9g\nr —\nRSQ —",
                       source, fit.slope, fit.intercept);
        }
    } else {
        swprintf_s(text, _countof(text), L"%ls%ls\nslope —\nintercept —\nr —\nRSQ —",
                   source, matched ? L" · 非线性映射" : L"");
    }
    set_left_text(app.cal_text, text);
}

static void refresh_measurements(void)
{
    wchar_t text[300];
    if (model_name()[0])
        swprintf_s(text, _countof(text), L"%ls%ls\n%ls", model_name(),
                   !_wcsicmp(model_name(), L"TCN-1304-U") ? L"  ·  增益不可用" : L"",
                   serial_number()[0] ? serial_number() : L"序列号未读出");
    else wcscpy_s(text, _countof(text), L"USB 线阵 CCD\n等待识别设备");
    set_text(app.device_text, text);

    const CameraView *frame = &app.presented.frame;
    RealtimeReading reading;
    analysis_measure(frame->samples, presented_frame(), &app.presented.cal, presented_calibrated(),
                     app.settings.light_threshold, &reading);
    if (app.illuminated != reading.illuminated) {
        app.illuminated = reading.illuminated;
        InvalidateRect(app.left_panel, NULL, FALSE);
    }
    bool saturated = reading.has_frame && (reading.saturated_peak || frame->saturated);
    if (reading.has_frame) {
        wchar_t peak[96] = L"峰值 —", nm[32] = L"—", width[60] = L"—";
        if (reading.illuminated) {
            swprintf_s(peak, _countof(peak), L"峰值像素 %d   强度 %u / 净 %.0f",
                       reading.peak_pixel, (unsigned)reading.peak_raw, reading.net_peak);
            if (reading.calibrated) swprintf_s(nm, _countof(nm), L"%.7g nm", reading.peak_nm);
            if (reading.has_fwhm && !saturated) {
                if (reading.has_resolving_power)
                    swprintf_s(width, _countof(width), L"%.4g nm / %.4g px", reading.fwhm_nm, reading.fwhm_px);
                else swprintf_s(width, _countof(width), L"%.4g px", reading.fwhm_px);
            }
        }
        swprintf_s(text, _countof(text),
                   L"%ls  ·  帧曝光 %.1f ms\n%ls\n峰值波长 %ls\n半高全宽 %ls\n平均 %.1f   满量程 %u 点%ls",
                   reading.illuminated ? L"有光照" : L"无光照", frame->frame_exposure_us / 1000.0,
                   peak, nm, width, frame->mean_intensity, frame->full_scale, frame->saturated ? L" · SDK 饱和" : L"");
    } else {
        wcscpy_s(text, _countof(text), L"等待有效帧\n峰值 —\n峰值波长 —\n半高全宽 —");
    }
    set_left_text(app.frame_text, text);
    if (reading.has_resolving_power && !saturated) {
        swprintf_s(text, _countof(text), L"R = %.6g", reading.resolving_power_r);
    } else {
        const wchar_t *reason = !reading.has_frame ? L"无帧" : saturated ? L"饱和" :
            !reading.illuminated ? L"无光照" : !reading.calibrated ? L"未标定" : L"半高宽不可用";
        swprintf_s(text, _countof(text), L"R = —  ·  %ls", reason);
    }
    set_text(app.resolving, text);
}

static void paint_background(HDC dc, RECT dirty)
{
    FillRect(dc, &dirty, app.brushes.window);
    RECT toolbar;
    GetClientRect(app.window, &toolbar);
    toolbar.bottom = dip(45);
    UINT dpi = window_dpi();
    theme_draw_panel_frame(dc, toolbar, &app.theme, true, dpi);
    theme_draw_panel_frame(dc, app.columns.center, &app.theme, true, dpi);
    theme_draw_panel_frame(dc, app.columns.right, &app.theme, true, dpi);
    HBRUSH split = CreateSolidBrush(app.theme.splitter);
    RECT left = app.columns.left_splitter, right = app.columns.right_splitter;
    left.left += (left.right - left.left) / 2;
    right.left += (right.right - right.left) / 2;
    left.right = left.left + dip(1);
    right.right = right.left + dip(1);
    FillRect(dc, &left, split);
    FillRect(dc, &right, split);
    DeleteObject(split);
}

static void draw_button(const DRAWITEMSTRUCT *item)
{
    bool active = (item->CtlID == ID_PIXELS && !app.plot.wavelength) ||
                  (item->CtlID == ID_NM && app.plot.wavelength);
    wchar_t caption[64];
    if (item->CtlID == ID_START_MENU) wcscpy_s(caption, _countof(caption), L"▾");
    else GetWindowTextW(item->hwndItem, caption, _countof(caption));
    if (!app.theme.high_contrast && app.brushes.panel)
        FillRect(item->hDC, &item->rcItem, app.brushes.panel);
    theme_draw_silver_button(item->hDC, item->rcItem, caption, app.strong_font, &app.theme,
                             !(item->itemState & ODS_DISABLED), (item->itemState & ODS_SELECTED) != 0,
                             active, item->CtlID == ID_STOP || item->CtlID == ID_LEFT_STOP,
                             (item->itemState & ODS_FOCUS) != 0, window_dpi());
}

static void apply_theme(void)
{
    theme_resolve(&app.theme);
    if (!app.theme.high_contrast) app.theme.plot_trace = app.settings.trace_color;
    theme_brushes_update(&app.brushes, &app.theme);
    theme_apply_title_bar(app.window, &app.theme);
    HWND lists[] = {app.table, app.cursor_list};
    for (int i = 0; i < _countof(lists); ++i) {
        ListView_SetBkColor(lists[i], app.theme.control_bg);
        ListView_SetTextBkColor(lists[i], app.theme.control_bg);
        ListView_SetTextColor(lists[i], app.theme.text);
    }
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

static void update_plot(void)
{
    InvalidateRect(app.chart, NULL, FALSE);
}

static void redraw_table(void)
{
    int rows = presented_frame() ? CCD_POINTS : 0;
    if (ListView_GetItemCount(app.table) != rows)
        ListView_SetItemCountEx(app.table, rows, LVSICF_NOSCROLL);
    if (app.data_open && rows) {
        int first = ListView_GetTopIndex(app.table);
        int last = first + ListView_GetCountPerPage(app.table);
        ListView_RedrawItems(app.table, first, min(last, rows - 1));
    }
}

static void redraw_cursors(void)
{
    wchar_t text[185], wave[50] = L"Δλ —", counts[50] = L"Δ强度 —", pixels[40] = L"Δ像素 —";
    const Cursor *selected = selected_cursor();
    if (selected) {
        wchar_t wavelength[40] = L"—";
        if (presented_calibrated()) swprintf_s(wavelength, _countof(wavelength), L"%.7g nm", app.presented.cal.nm[selected->pixel]);
        swprintf_s(text, _countof(text), L"%ls  ·  吸附 %+.3f px", wavelength, selected->snap_error);
    } else wcscpy_s(text, _countof(text), L"未选择游标");
    set_text(app.cursor_snap, text);

    int ab[2];
    cursor_set_role_pixels(&app.cursors, ab);
    if (ab[0] >= 0 && ab[1] >= 0) {
        swprintf_s(pixels, _countof(pixels), L"Δ像素 %d", ab[1] - ab[0]);
        if (presented_frame())
            swprintf_s(counts, _countof(counts), L"Δ强度 %d",
                       (int)app.presented.frame.samples[ab[1]] - (int)app.presented.frame.samples[ab[0]]);
        if (presented_calibrated())
            swprintf_s(wave, _countof(wave), L"Δλ %.*f nm", app.precision_digits, app.presented.cal.nm[ab[1]] - app.presented.cal.nm[ab[0]]);
    }
    swprintf_s(text, _countof(text), L"B − A\n%ls  ·  %ls\n%ls", pixels, counts, wave);
    set_text(app.cursor_delta, text);
    int rows = ListView_GetItemCount(app.cursor_list);
    if (rows) {
        int first = ListView_GetTopIndex(app.cursor_list);
        int last = first + ListView_GetCountPerPage(app.cursor_list);
        ListView_RedrawItems(app.cursor_list, first, min(last, rows - 1));
    }
}

static void sync_cursor_input(void)
{
    wchar_t text[42] = L"";
    const Cursor *cursor = selected_cursor();
    CursorId id = cursor ? cursor->id : 0;
    double x = cursor ? plot_cursor_x(&app.plot, id) : 0;
    if (id != app.synced_cursor || x != app.synced_x || app.synced_wave != app.plot.wavelength) {
        if (cursor && isfinite(x))
            swprintf_s(text, _countof(text), app.plot.wavelength ? L"%.10g" : L"%.0f", x);
        set_text(app.cursor_x, text);
        app.synced_cursor = id;
        app.synced_x = x;
        app.synced_wave = app.plot.wavelength;
    }
    int row = -1;
    for (size_t i = 0; cursor && i < app.cursors.count; ++i) {
        if (app.cursors.items[i].id == id) { row = (int)i; break; }
    }
    app.syncing_list = true;
    if (ListView_GetItemCount(app.cursor_list) != (int)app.cursors.count)
        ListView_SetItemCountEx(app.cursor_list, (int)app.cursors.count, LVSICF_NOSCROLL);
    if (ListView_GetNextItem(app.cursor_list, -1, LVNI_SELECTED) != row) {
        ListView_SetItemState(app.cursor_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        if (row >= 0) {
            ListView_SetItemState(app.cursor_list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(app.cursor_list, row, FALSE);
        }
    }
    app.syncing_list = false;
    set_text(app.cursor_unit, app.plot.wavelength ? L"定位波长 (nm)" : L"定位像素 (1–3648)");
    InvalidateRect(app.pixel, NULL, FALSE);
    InvalidateRect(app.nm, NULL, FALSE);
    redraw_cursors();
}

static bool commit_calibration(const Calibration *candidate, const wchar_t **error)
{
    CameraView current;
    camera_snapshot(&current);
    if (!connected() || !connected_view(&current) || current.connection_epoch != app.view.connection_epoch ||
        !calibration_matches(candidate, current.model, current.serial)) {
        *error = L"相机已改变，请重新打开标定界面。";
        return false;
    }
    OutputView output;
    output_snapshot(&output);
    if (output.book.state == OUTPUT_ACTIVE || output.book.state == OUTPUT_FINISHING ||
        output.batch.state == OUTPUT_ACTIVE || output.batch.state == OUTPUT_FINISHING) {
        *error = L"请先结束录制或限帧采集，再更新标定。";
        return false;
    }
    Calibration next = *candidate;
    if (!next.last_import[0] && matching_cal())
        wcscpy_s(next.last_import, _countof(next.last_import), app.cal.last_import);
    if (!calibration_profile_save(&next, error)) return false;
    reset_hg();
    app.cal = next;
    app.profile_invalid = false;
    output_map(&app.cal);
    if (calibration_matches(&app.pending_cal, model_name(), serial_number()))
        app.pending_cal.valid = false;
    app.wants_wave = true;
    app.plot.wavelength = true;
    refresh_calibration_labels();
    refresh_measurements();
    sync_cursor_input();
    update_controls();
    update_plot();
    return true;
}

static void restore_calibration(void)
{
    app.cal = (Calibration){0};
    if (model_name()[0] && serial_number()[0]) {
        app.profile_invalid = false;
        calibration_preset(&app.cal, model_name(), serial_number());
        {
            ProfileStatus status = calibration_profile_load(&app.cal, model_name(), serial_number());
            if (status == PROFILE_INVALID) {
                app.cal = (Calibration){0};
                app.profile_invalid = true;
                show_status(L"本地标定无法读取：已切换像素轴，原始强度可继续采集。");
            }
        }
        if (app.has_startup_cal) {
            if (calibration_matches(&app.startup_cal, model_name(), serial_number())) {
                app.cal = app.startup_cal;
                app.profile_invalid = false;
            } else show_status(L"启动标定与当前设备不匹配，未应用。");
        }
        if (calibration_matches(&app.pending_cal, model_name(), serial_number())) {
            const wchar_t *error;
            if (!commit_calibration(&app.pending_cal, &error)) show_status(error);
        }
    }
    output_map(&app.cal);
    app.wants_wave = app.cal.valid;
    app.plot.wavelength = matching_cal();
    refresh_calibration_labels();
    refresh_measurements();
    sync_cursor_input();
}

static void preview_exposure(int us);

static void update_device_list(void)
{
    CameraDevices devices;
    camera_devices(&devices);
    bool changed = devices.count != app.device_list.count;
    for (size_t i = 0; !changed && i < devices.count; ++i)
        changed = wcscmp(devices.items[i].serial, app.device_list.items[i].serial) != 0 ||
                  wcscmp(devices.items[i].model, app.device_list.items[i].model) != 0 ||
                  devices.items[i].id != app.device_list.items[i].id;
    if (changed) {
        SendMessageW(app.devices, CB_RESETCONTENT, 0, 0);
        for (size_t i = 0; i < devices.count; ++i) {
            wchar_t label[75];
            swprintf_s(label, _countof(label), L"%ls / %ls", devices.items[i].model, devices.items[i].serial);
            LRESULT row = SendMessageW(app.devices, CB_ADDSTRING, 0, (LPARAM)label);
            if (row >= 0) SendMessageW(app.devices, CB_SETITEMDATA, (WPARAM)row, devices.items[i].id);
        }
        app.device_list = devices;
    }
    int selected = -1;
    for (size_t i = 0; i < devices.count; ++i)
        if (!_wcsicmp(devices.items[i].serial, app.view.serial)) selected = (int)i;
    if (changed || selected >= 0) SendMessageW(app.devices, CB_SETCURSEL, (WPARAM)selected, 0);
}


static void poll_output(void)
{
    OutputView next;
    output_snapshot(&next);
    const OutputStatus *failed = NULL;
    if (next.book.state != app.output_view.book.state) {
        if (next.book.state == OUTPUT_FAILED) failed = &next.book;
        else if (next.book.state == OUTPUT_DONE) show_status(next.book.detail);
    }
    if (next.batch.state != app.output_view.batch.state) {
        if (next.batch.state == OUTPUT_FAILED && !failed) failed = &next.batch;
        else if (next.batch.state == OUTPUT_DONE) show_status(next.batch.detail);
    }
    if (next.live_failed && !app.output_view.live_failed && !failed) {
        const wchar_t *message = L"实时 CSV 写入跟不上或文件被占用，请关闭占用程序或切回每秒更新。";
        show_status(message);
        notify_fault(message);
    }
    app.output_view = next;
    if (app.hg_state != HG_IDLE && (output_busy(next.book.state) || output_busy(next.batch.state))) reset_hg();
    if (failed) {
        show_status(failed->detail[0] ? failed->detail : L"数据写入失败，请检查保存位置和文件占用。");
        if (failed->detail[0]) notify_fault(failed->detail);
    }
}

static void save_cursors(void)
{
    if (app.cursors.dirty && model_name()[0] && serial_number()[0] &&
        !cursor_profile_save(&app.cursors, model_name(), serial_number()))
        show_status(L"无法保存当前设备的游标。");
}

static bool send_capture(int id, CameraCommand command, int exposure)
{
    if (!camera_send(command, exposure)) {
        show_status(L"相机正处理其他请求，请稍后再试。");
        return false;
    }
    app.capture_request = id;
    if (id != ID_START) reset_hg();
    app.request_until = GetTickCount64() + 3000;
    update_controls();
    return true;
}

static void read_camera(bool acknowledged)
{
    CameraView next;
    if (acknowledged) camera_snapshot_ui(&next);
    else camera_snapshot(&next);
    bool connection_changed = next.connection_epoch != app.view.connection_epoch;
    bool identity_changed = wcscmp(next.model, app.view.model) || wcscmp(next.serial, app.view.serial);
    bool reset_device = identity_changed || connection_changed;
    bool state_changed = next.state != app.view.state;
    bool frame_changed = next.generation != app.view.generation;
    bool detail_changed = wcscmp(next.detail, app.view.detail) != 0;
    if (!reset_device && !state_changed && !frame_changed && !detail_changed &&
        next.exposure_us == app.view.exposure_us) return;

    if (reset_device && app.view.model[0]) save_cursors();
    bool had_data = app.view.frame_count != 0;
    app.view = next;
    bool start_failed = (app.capture_request == ID_START || app.capture_request == ID_START_RECORD) &&
                        detail_changed && next.state == CAM_STOPPED && wcsstr(next.detail, L"无法开始");
    if (app.capture_request && (state_changed || reset_device || start_failed)) {
        app.capture_request = 0;
        app.request_until = 0;
    }
    if ((next.state == CAM_ERROR || next.state == CAM_OFFLINE) && state_changed &&
        (wcsstr(next.detail, L"中断") || wcsstr(next.detail, L"超时"))) notify_fault(next.detail);
    if (reset_device || !connected_view(&next)) {
        app.presented = (Spectrum){0};
        if (next.state == CAM_OFFLINE || next.state == CAM_ERROR) app.reference = (Spectrum){0};
        if (GetCapture() == app.chart) ReleaseCapture();
    }
    if (!next.frame_count) app.cleared_generation = next.generation;
    if (!next.frame_count || identity_changed) refresh_diagnostics();

    if (reset_device || (state_changed && !active_capture()) ||
        (app.hg_state != HG_IDLE && next.active_session_id != app.hg_session)) reset_hg();
    if (reset_device) {
        finish_axis_edit(false);
        app.plot.target_wavelength = NAN;
        plot_reset(&app.plot);
        if (model_name()[0] && serial_number()[0]) {
            CursorProfileStatus profile = cursor_profile_load(&app.cursors, model_name(), serial_number());
            if (profile == CURSOR_PROFILE_INVALID) show_status(L"当前设备的游标记录无法读取。");
        } else {
            cursor_set_free(&app.cursors);
        }
        restore_calibration();
    }
    bool new_defaults = next.frame_count && cursor_set_initialize_defaults(&app.cursors, &next);
    if (new_defaults) sync_cursor_input();
    if (identity_changed || state_changed) {
        update_device_list();
        poll_output();
    }
    if (app.autostart && !app.started && next.state == CAM_READY &&
        (!app.has_startup_cal || calibration_matches(&app.startup_cal, model_name(), serial_number()))) {
        app.started = send_capture(ID_START, CAM_START, app.startup_exposure);
        if (app.started) {
            preview_exposure(app.startup_exposure);
        }
    }
    if (!next.frame_count || reset_device || !connected_view(&next)) redraw_table();
    if (identity_changed || (!next.frame_count && had_data)) refresh_measurements();
    if (state_changed) InvalidateRect(app.left_panel, NULL, FALSE);
    if (frame_changed) try_hg_frame();
    if (reset_device || state_changed || detail_changed || new_defaults || had_data != (next.frame_count != 0)) {
        refresh_status();
        update_controls();
    }
    if (frame_changed || reset_device || state_changed) update_plot();
}

static void refresh_timer(void)
{
    read_camera(false);
    if (app.capture_request && GetTickCount64() >= app.request_until) {
        app.capture_request = 0;
        app.request_until = 0;
    }
    if (app.toast_end && GetTickCount64() >= app.toast_end) app.toast_end = 0;
    poll_output();
    refresh_status();
    refresh_diagnostics();
    redraw_cursors();
    if (GetCapture() != app.chart) save_cursors();
    update_controls();
}

static INT_PTR CALLBACK linear_dialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_INITDIALOG) {
        theme_apply_dialog(dialog, &app.theme);
        const Calibration *device = (const Calibration *)lparam;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)device);
        wchar_t text[130];
        swprintf_s(text, _countof(text), L"设备  %ls  /  %ls", model_name(), serial_number());
        SetDlgItemTextW(dialog, IDC_CAL_DEVICE, text);
        if (matching_cal()) {
            double step = (app.cal.nm[CCD_POINTS - 1] - app.cal.nm[0]) / (CCD_POINTS - 1);
            bool linear = true;
            for (int i = 0; i < CCD_POINTS; ++i) {
                if (fabs(app.cal.nm[i] - (app.cal.nm[0] + i * step)) > 1e-9) {
                    linear = false;
                    break;
                }
            }
            if (linear) {
                swprintf_s(text, _countof(text), L"%.17g", app.cal.nm[0]);
                SetDlgItemTextW(dialog, IDC_OFFSET_NM, text);
                swprintf_s(text, _countof(text), L"%.17g", step);
                SetDlgItemTextW(dialog, IDC_STEP_NM, text);
            }
        }
        return TRUE;
    }
    if (message == WM_COMMAND) {
        if (LOWORD(wparam) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (LOWORD(wparam) == IDOK) {
            wchar_t offset[60], step[60];
            GetDlgItemTextW(dialog, IDC_OFFSET_NM, offset, _countof(offset));
            GetDlgItemTextW(dialog, IDC_STEP_NM, step, _countof(step));
            const wchar_t *error;
            const Calibration *device = (const Calibration *)GetWindowLongPtrW(dialog, DWLP_USER);
            Calibration candidate;
            if (calibration_linear(&candidate, device->model, device->serial, offset, step, &error) &&
                commit_calibration(&candidate, &error)) {
                EndDialog(dialog, IDOK);
            } else {
                SetDlgItemTextW(dialog, IDC_CAL_ERROR, error);
            }
            return TRUE;
        }
    }
    return theme_dialog_colors(message, wparam, lparam);
}

static void calibration_dialog(bool save)
{
    uint64_t epoch = app.view.connection_epoch;
    Calibration candidate;
    wchar_t path[2048] = L"";
    if (save) {
        candidate = matching_cal() ? app.cal : app.pending_cal;
        if (!candidate.valid) return;
        wcscpy_s(path, _countof(path), L"波长标定.csv");
    }
    OPENFILENAMEW dlg = {
        .lStructSize = sizeof(dlg), .hwndOwner = app.window,
        .lpstrFilter = L"波长标定文件 (*.csv)\0*.csv\0\0",
        .lpstrFile = path, .nMaxFile = _countof(path), .lpstrDefExt = L"csv",
        .Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                 (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST)
    };
    if (!(save ? GetSaveFileNameW(&dlg) : GetOpenFileNameW(&dlg))) {
        if (CommDlgExtendedError()) show_status(L"无法打开文件选择窗口。");
        return;
    }
    if (!same_connection(epoch)) return;
    const wchar_t *error;
    if (save) {
        if (!calibration_write(path, &candidate, &error)) {
            MessageBoxW(app.window, error, L"保存标定", MB_ICONWARNING | MB_OK);
        } else {
            show_status(L"波长标定已保存。");
        }
    } else if (!calibration_read(path, &candidate, &error)) {
        MessageBoxW(app.window, error, L"导入标定", MB_ICONWARNING | MB_OK);
    } else if (calibration_matches(&candidate, model_name(), serial_number())) {
        candidate.source = CAL_IMPORT;
        wcscpy_s(candidate.last_import, _countof(candidate.last_import), path);
        if (!commit_calibration(&candidate, &error))
            MessageBoxW(app.window, error, L"导入标定", MB_ICONWARNING | MB_OK);
        else
            show_status(L"标定已导入并绑定到当前相机。");
    } else {
        candidate.source = CAL_IMPORT;
        wcscpy_s(candidate.last_import, _countof(candidate.last_import), path);
        app.pending_cal = candidate;
        show_status(L"标定已载入，等待型号和序列号匹配的相机。");
        refresh_calibration_labels();
        update_controls();
    }
}

static void copy_table(const Spectrum *spectrum, double low, double high)
{
    if (!spectrum->frame.frame_count) return;
    bool calibrated = calibration_matches(&spectrum->cal, spectrum->frame.model, spectrum->frame.serial);
    size_t size = 80 + CCD_POINTS * 50;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size * sizeof(wchar_t));
    if (!memory) return;
    wchar_t *data = GlobalLock(memory);
    if (!data) { GlobalFree(memory); return; }
    int written = swprintf_s(data, size, L"像素\t波长 (nm)\t强度 (a.u.)\r\n");
    size_t used = (size_t)written;
    unsigned rows = 0;
    for (int i = 0; i < CCD_POINTS; ++i) {
        if (calibrated && (spectrum->cal.nm[i] < low || spectrum->cal.nm[i] > high)) continue;
        ++rows;
        wchar_t nm[36] = L"";
        if (calibrated) swprintf_s(nm, _countof(nm), L"%.10g", spectrum->cal.nm[i]);
        written = swprintf_s(data + used, size - used, L"%d\t%ls\t%u\r\n", i + 1, nm,
                             (unsigned)spectrum->frame.samples[i]);
        if (written < 0) break;
        used += (size_t)written;
    }
    GlobalUnlock(memory);
    if (!rows) { GlobalFree(memory); show_status(L"所选波长范围没有采样点。"); return; }
    if (written < 0 || !OpenClipboard(app.window)) {
        GlobalFree(memory);
        show_status(L"无法复制光谱表格。");
        return;
    }
    bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
    CloseClipboard();
    if (!copied) GlobalFree(memory);
    wchar_t message[75];
    swprintf_s(message, _countof(message), L"当前帧的 %u 行光谱数据已复制。", rows);
    show_status(copied ? message : L"无法复制光谱表格。");
}

static void preview_exposure(int us)
{
    wchar_t text[32];
    swprintf_s(text, _countof(text), L"%.1f", us / 1000.0);
    set_text(app.exposure, text);
    int ms = (int)lround(us / 1000.0);
    SendMessageW(app.slider, TBM_SETPOS, FALSE, max(1, min(ms, 100)));
    InvalidateRect(app.slider, NULL, FALSE);
}


static void apply_exposure(int id)
{
    wchar_t input[80];
    GetWindowTextW(app.exposure, input, _countof(input));
    int us;
    if (!parse_exposure(input, &us)) {
        show_status(L"曝光时间请输入 0.1 到 6500 ms，按 0.1 ms 递增。");
        SetFocus(app.exposure);
        reveal_left(app.exposure);
        SendMessageW(app.exposure, EM_SETSEL, 0, -1);
        return;
    }
    bool start = id == ID_START || id == ID_START_RECORD;
    if (start) {
        SetFocus(app.chart);
        if (!send_capture(id, id == ID_START_RECORD ? CAM_START_RECORD : CAM_START, us)) return;
    } else if (!camera_send(CAM_EXPOSURE, us)) {
        show_status(L"相机正处理其他请求，请稍后再试。");
        return;
    }
    preview_exposure(us);
    if (start) {
        show_status(id == ID_START_RECORD ? L"正在开始采集并记录 Excel…" : L"正在开始采集…");
        app.toast_end = GetTickCount64() + 650;
    } else if (!active_capture()) {
        show_status(L"已记录曝光设置，开始采集时下发。");
    } else {
        show_status(L"已提交曝光设置，等待实际帧确认。");
    }
}

static int slider_position(LPARAM pointer)
{
    RECT rect;
    GetClientRect(app.slider, &rect);
    int height = max(1, rect.bottom - 14);
    double ratio = (double)(rect.bottom - 7 - GET_Y_LPARAM(pointer)) / height;
    return 1 + (int)lround(99 * fmin(1.0, fmax(0.0, ratio)));
}

static LRESULT CALLBACK slider_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR unused)
{
    (void)unused;
    switch (message) {
    case WM_NCDESTROY: RemoveWindowSubclass(window, slider_proc, id); break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT rect;
        GetClientRect(window, &rect);
        if (app.brushes.panel) FillRect(dc, &rect, app.brushes.panel);
        theme_draw_vertical_slider(dc, rect, (double)SendMessageW(window, TBM_GETPOS, 0, 0),
                                   1, 100, app.text_font, &app.theme, IsWindowEnabled(window) != FALSE,
                                   GetDpiForWindow(window));
        if (GetFocus() == window) DrawFocusRect(dc, &rect);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE:
        InvalidateRect(window, NULL, FALSE);
        break;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_LBUTTONDOWN: {
        if (!available(ID_SLIDER)) return 0;
        SetFocus(window);
        SetCapture(window);
        wchar_t text[40];
        GetWindowTextW(app.exposure, text, _countof(text));
        if (!parse_exposure(text, &app.slider_before)) app.slider_before = app.view.exposure_us;
        app.slider_pending = true;
        preview_exposure(slider_position(lp) * 1000);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (app.slider_pending && GetCapture() == window) preview_exposure(slider_position(lp) * 1000);
        return 0;
    case WM_LBUTTONUP:
        if (app.slider_pending) {
            preview_exposure(slider_position(lp) * 1000);
            app.slider_pending = false;
            ReleaseCapture();
            action(ID_APPLY);
        }
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == window) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (app.slider_pending) {
            app.slider_pending = false;
            preview_exposure(max(CCD_EXPOSURE_MIN, app.slider_before));
        }
        return 0;
    case WM_KEYDOWN: {
        int value = (int)SendMessageW(window, TBM_GETPOS, 0, 0);
        switch (wp) {
        case VK_UP: case VK_RIGHT: ++value; break;
        case VK_DOWN: case VK_LEFT: --value; break;
        case VK_PRIOR: value += 10; break;
        case VK_NEXT: value -= 10; break;
        case VK_HOME: value = 1; break;
        case VK_END: value = 100; break;
        default: return DefSubclassProc(window, message, wp, lp);
        }
        if (available(ID_SLIDER)) {
            preview_exposure(max(1, min(value, 100)) * 1000);
            action(ID_APPLY);
        }
        return 0;
    }
    }
    return DefSubclassProc(window, message, wp, lp);
}

static void range_changed(void)
{
    LRESULT choice = SendMessageW(app.range, CB_GETCURSEL, 0, 0);
    if (choice < 0) return;
    app.plot.y_manual = false;
    if (choice < _countof(fixed_limits)) {
        app.plot.fixed_ceiling = fixed_limits[choice];
    } else {
        app.plot.fixed_ceiling = app.custom_ceiling;
        wchar_t text[16];
        swprintf_s(text, _countof(text), L"%d", app.custom_ceiling);
        SetWindowTextW(app.range_value, text);
    }
    layout();
    update_plot();
}

static void apply_custom_range(void)
{
    wchar_t text[32];
    double limit;
    GetWindowTextW(app.range_value, text, _countof(text));
    if (!parse_number(text, &limit) || limit < 1 || limit > 65535 || limit != floor(limit)) {
        show_status(L"固定强度上限请输入 1 到 65535 之间的整数。");
        SetFocus(app.range_value);
        SendMessageW(app.range_value, EM_SETSEL, 0, -1);
        return;
    }
    app.custom_ceiling = (int)limit;
    app.plot.fixed_ceiling = (int)limit;
    app.plot.y_manual = false;
    app.toast_end = 0;
    update_plot();
}

static void apply_cursor(void)
{
    wchar_t text[40], problem[128];
    double x;
    GetWindowTextW(app.cursor_x, text, _countof(text));
    if (!parse_number(text, &x) || !plot_set_cursor_x(&app.plot, app.cursors.active_id, x)) {
        if (app.plot.wavelength) {
            double a = app.cal.nm[0], b = app.cal.nm[CCD_POINTS - 1];
            swprintf_s(problem, _countof(problem), L"波长请输入 %.9g 到 %.9g nm。",
                       fmin(a, b), fmax(a, b));
        } else {
            wcscpy_s(problem, _countof(problem), L"像素请输入 1 到 3648 之间的整数。");
        }
        show_status(problem);
        SetFocus(app.cursor_x);
        SendMessageW(app.cursor_x, EM_SETSEL, 0, -1);
        return;
    }
    app.toast_end = 0;
    app.synced_cursor = 0;
    sync_cursor_input();
    SetFocus(app.chart);
    update_plot();
}

typedef struct {
    const wchar_t *label, *initial, *hint;
    wchar_t value[100];
} OutputInput;

static INT_PTR CALLBACK input_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        theme_apply_dialog(dialog, &app.theme);
        OutputInput *input = (OutputInput *)lp;
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        SetDlgItemTextW(dialog, IDC_OUTPUT_LABEL, input->label);
        SetDlgItemTextW(dialog, IDC_OUTPUT_VALUE, input->initial);
        SetDlgItemTextW(dialog, IDC_OUTPUT_OCCASION, input->hint);
        SendDlgItemMessageW(dialog, IDC_OUTPUT_VALUE, EM_SETLIMITTEXT, _countof(input->value) - 1, 0);
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        OutputInput *input = (OutputInput *)GetWindowLongPtrW(dialog, DWLP_USER);
        if (LOWORD(wp) == IDOK) GetDlgItemTextW(dialog, IDC_OUTPUT_VALUE, input->value, _countof(input->value));
        EndDialog(dialog, LOWORD(wp));
        return TRUE;
    }
    return theme_dialog_colors(message, wp, lp);
}

static bool csv_path(wchar_t path[SPECTRUM_PATH], const wchar_t *name, bool save)
{
    wcscpy_s(path, SPECTRUM_PATH, name);
    OPENFILENAMEW file = {
        .lStructSize = sizeof(file), .hwndOwner = app.window,
        .lpstrFilter = L"CSV 文件 (*.csv)\0*.csv\0\0", .lpstrFile = path, .nMaxFile = SPECTRUM_PATH,
        .Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST),
        .lpstrDefExt = L"csv"
    };
    return (save ? GetSaveFileNameW(&file) : GetOpenFileNameW(&file)) != 0;
}

static Spectrum spectrum_snapshot(void)
{
    Spectrum spectrum = presented_frame() ? app.presented : (Spectrum){0};
    if (!presented_calibrated()) spectrum.cal.valid = false;
    return spectrum;
}

static void report_output(bool success, const wchar_t *message, const wchar_t *path, unsigned frames)
{
    DWORD error = success ? ERROR_SUCCESS : GetLastError();
    app.single_output = (OutputStatus){.error = error ? error : (success ? ERROR_SUCCESS : ERROR_WRITE_FAULT), .state = success ? OUTPUT_DONE : OUTPUT_FAILED,
        .frames = success ? frames : 0, .saved_frames = success ? frames : 0, .file_complete = success};
    wcscpy_s(app.single_output.path, _countof(app.single_output.path), path);
    wcscpy_s(app.single_output.reason, _countof(app.single_output.reason), message);
    wcscpy_s(app.single_output.detail, _countof(app.single_output.detail), message);
    show_status(message);
}

static const wchar_t *output_state_name(OutputState state)
{
    switch (state) {
    case OUTPUT_ACTIVE: return L"写入中";
    case OUTPUT_FINISHING: return L"结算中";
    case OUTPUT_DONE: return L"已结束";
    case OUTPUT_FAILED: return L"失败";
    default: return L"未开始";
    }
}

static void output_details_text(wchar_t *text, size_t capacity)
{
    poll_output();
    swprintf_s(text, capacity, L"采集：%ls\r\n设备：%ls / %ls\r\n"
               L"标定：%ls\r\n\r\n", state_label(), model_name(), serial_number(),
               app.profile_invalid ? L"本地记录损坏或不可读；已停用波长。请导入、校准或明确选择有效预设。" :
               matching_cal() ? L"当前设备标定有效" : L"未标定；仅像素及原始强度");
    const OutputStatus *jobs[] = {&app.output_view.book, &app.output_view.batch, &app.single_output};
    const wchar_t *names[] = {L"Excel 录制", L"限帧 CSV", L"单帧/分析导出"};
    for (int i = 0; i < _countof(jobs); ++i) {
        const OutputStatus *job = jobs[i];
        wchar_t section[SPECTRUM_PATH + 1000];
        swprintf_s(section, _countof(section),
            L"%ls：%ls\r\n已写入帧数：%u；完整文件帧数：%u\r\n文件：%ls\r\n"
            L"路径：%ls\r\n原因：%ls\r\n系统错误码：%lu\r\n\r\n",
            names[i], output_state_name(job->state), job->frames, job->saved_frames,
            job->file_complete ? L"已完整封装" : L"未完成或无完整文件",
            job->path[0] ? job->path : L"—", job->reason[0] ? job->reason : L"—", job->error);
        wcscat_s(text, capacity, section);
    }
    wchar_t live[SPECTRUM_PATH + 180];
    swprintf_s(live, _countof(live), L"实时 CSV：%ls\r\n失败次数：%u\r\n系统错误码：%lu\r\n路径：%ls\r\n",
        app.output_view.live_failed ? L"失败；请检查文件占用、磁盘和权限" : L"无未解决故障",
        app.output_view.live_errors, app.output_view.live_error,
        app.output_view.live_path[0] ? app.output_view.live_path : L"—");
    wcscat_s(text, capacity, live);
}

static bool copy_output_details(HWND owner, const wchar_t *text)
{
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    void *destination = GlobalLock(memory);
    if (!destination) { GlobalFree(memory); return false; }
    memcpy(destination, text, bytes);
    GlobalUnlock(memory);
    bool copied = false;
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
}

static INT_PTR CALLBACK output_details_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    (void)lp;
    INT_PTR themed = theme_dialog_colors(message, wp, lp);
    if (themed) return themed;
    if (message == WM_INITDIALOG) theme_apply_dialog(dialog, &app.theme);
    if (message == WM_INITDIALOG || (message == WM_COMMAND && LOWORD(wp) == IDC_STATUS_REFRESH)) {
        wchar_t text[9000];
        output_details_text(text, _countof(text));
        SetDlgItemTextW(dialog, IDC_STATUS_TEXT, text);
        return TRUE;
    }
    if (message == WM_COMMAND) {
        if (LOWORD(wp) == IDC_STATUS_COPY) {
            wchar_t text[9000];
            GetDlgItemTextW(dialog, IDC_STATUS_TEXT, text, _countof(text));
            if (!copy_output_details(dialog, text))
                MessageBoxW(dialog, L"无法复制详情，请稍后重试。", L"状态详情", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) { EndDialog(dialog, IDOK); return TRUE; }
    }
    return FALSE;
}

static void show_output_details(void)
{
    DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_OUTPUT_STATUS), app.window, output_details_proc, 0);
}

static bool choose_range(double *low, double *high)
{
    OutputInput input = {L"输入波长范围 (nm)", L"500, 600", L"用英文逗号分隔下限和上限，包含端点。"};
    if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_OUTPUT_OPTIONS), app.window, input_proc, (LPARAM)&input) != IDOK) return false;
    wchar_t *comma = wcschr(input.value, L',');
    if (comma) {
        *comma = 0;
        if (parse_number(input.value, low) && parse_number(comma + 1, high) && *low > 0 && *low <= *high) return true;
    }
    show_status(L"请输入有效波长范围，例如 500, 600。");
    return false;
}

static void export_data(int id)
{
    /* Freeze all inputs before any dialog starts its nested message loop. */
    const Spectrum spectrum = spectrum_snapshot();
    const Spectrum reference = app.reference;
    const Calibration residual_cal = app.cal;
    uint64_t epoch = app.view.connection_epoch;
    wchar_t path[SPECTRUM_PATH];
    const wchar_t *name = L"光谱.csv";
    double low = -INFINITY, high = INFINITY;
    if (id == ID_RANGE_COPY || id == ID_RANGE_EXPORT) {
        if (!spectrum.cal.valid) { show_status(L"按波长筛选需要显示帧的有效标定。"); return; }
        if (!choose_range(&low, &high)) return;
    }
    if (id == ID_RANGE_COPY) {
        if (!same_connection(epoch)) return;
        copy_table(&spectrum, low, high);
        return;
    }
    if (id == ID_RESIDUAL) {
        if (!residual_cal.valid || !residual_cal.count) { show_status(L"当前标定没有参考点。"); return; }
        if (csv_path(path, L"波长校准误差.csv", true) && same_connection(epoch))
        {
            bool success = spectrum_residuals(path, &residual_cal);
            report_output(success, success ? L"已导出波长校准误差。" : L"无法写入校准误差 CSV。", path, 0);
        }
        return;
    }
    if (!spectrum.frame.frame_count) { show_status(L"当前没有可导出的光谱帧。"); return; }
    if (id == ID_REFERENCE) {
        app.reference = spectrum;
        show_status(L"已将当前帧设为强度对比基线。");
        return;
    }
    if (id == ID_COMPARE) {
        if (!reference.frame.frame_count) { show_status(L"请先选择强度对比基线。"); return; }
        if (!csv_path(path, L"光谱强度对比.csv", true) || !same_connection(epoch)) return;
        unsigned rows;
        if (!spectrum_compare(path, &spectrum, &reference, &rows)) {
            report_output(false, L"对比导出失败。请检查数据来源、重叠波长、设备或保存位置。", path, 0);
        } else {
            bool different = spectrum.frame.frame_exposure_us != reference.frame.frame_exposure_us;
            report_output(true, different ? L"已导出强度对比。两份光谱的实际曝光不同。" : L"已导出光谱强度对比。", path, 1);
        }
        return;
    }
    if (id == ID_RANGE_EXPORT) name = L"指定波长范围.csv";
    if (id == ID_RANGE_EXPORT && !spectrum.cal.valid) { show_status(L"相机或标定已经变化，请重选波长范围。"); return; }
    if (csv_path(path, name, true) && same_connection(epoch))
    {
        bool success = spectrum_write(path, &spectrum, low, high);
        report_output(success, success ? L"已导出光谱 CSV。" : L"无法导出 CSV，请检查范围或保存位置。", path, 1);
    }
}


static void export_xlsx(void)
{
    /* A modal dialog runs a nested message loop. Freeze the last successful paint first. */
    const Spectrum spectrum = spectrum_snapshot();
    if (!spectrum.frame.frame_count) return;
    uint64_t epoch = app.view.connection_epoch;
    wchar_t path[SPECTRUM_PATH] = L"光谱.xlsx";
    OPENFILENAMEW file = {
        .lStructSize = sizeof(file), .hwndOwner = app.window,
        .lpstrTitle = L"保存当前帧为 Excel",
        .lpstrFilter = L"Excel 工作簿 (*.xlsx)\0*.xlsx\0\0", .lpstrFile = path,
        .nMaxFile = SPECTRUM_PATH, .lpstrDefExt = L"xlsx",
        .Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT
    };
    if (!GetSaveFileNameW(&file)) {
        if (CommDlgExtendedError()) show_status(L"无法打开 Excel 保存窗口。");
        return;
    }
    if (!same_connection(epoch)) return;
    SetLastError(ERROR_SUCCESS);
    if (!spectrum_write_xlsx(path, &spectrum)) {
        DWORD error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
            report_output(false, L"Excel 文件正在使用，请关闭该文件后重试。", path, 0);
        else
            report_output(false, L"无法保存 Excel。请检查保存位置、写入权限，或关闭占用该文件的程序。", path, 0);
        return;
    }
    wchar_t status[100];
    swprintf_s(status, _countof(status), L"已保存显示帧 #%llu 到 Excel。",
               (unsigned long long)spectrum.frame.frame_count);
    report_output(true, status, path, 1);
}

static void start_batch(void)
{
    OutputInput input = {L"连续采集的帧数", L"10", L"采够指定帧数后输出时间序列 CSV。"};
    if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_OUTPUT_OPTIONS), app.window, input_proc, (LPARAM)&input) != IDOK) return;
    unsigned frames;
    if (!output_parse_count(input.value, &frames)) { show_status(L"请输入 1–1000000 内的整数。"); return; }
    wchar_t path[SPECTRUM_PATH];
    if (!csv_path(path, L"限帧采集.csv", true)) return;
    read_camera(false);
    poll_output();
    if (!available(ID_BATCH)) { show_status(L"当前无法开始限帧采集。"); return; }
    int exposure = app.view.exposure_us;
    bool start = ready_to_start();
    if (start) {
        wchar_t entry[80];
        GetWindowTextW(app.exposure, entry, _countof(entry));
        if (!parse_exposure(entry, &exposure)) { show_status(L"请先输入有效曝光时间。"); return; }
    }
    if (!output_batch(path, frames)) { show_status(L"无法启动限帧采集。"); return; }
    reset_hg();
    if (start && !send_capture(ID_START, CAM_START, exposure)) {
        output_stop();
        show_status(L"相机无法开始采集。");
        return;
    }
    show_status(L"限帧采集已开始。");
}

typedef struct {
    CalibrationVersion *items;
    size_t count;
} History;

static INT_PTR CALLBACK history_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        theme_apply_dialog(dialog, &app.theme);
        History *history = (History *)lp;
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        HWND list = GetDlgItem(dialog, IDC_HISTORY_LIST);
        for (size_t i = 0; i < history->count; ++i) {
            Calibration old;
            const wchar_t *error;
            bool loaded = calibration_version_read(&history->items[i], &old, &error);
            SYSTEMTIME time = {0};
            FILETIME local;
            if (FileTimeToLocalFileTime(&history->items[i].modified, &local)) FileTimeToSystemTime(&local, &time);
            wchar_t text[140];
            swprintf_s(text, _countof(text), L"%04u-%02u-%02u %02u:%02u:%02u · %ls",
                time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
                loaded ? calibration_source(old.source) : L"读取失败");
            LRESULT row = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)text);
            if (row >= 0) SendMessageW(list, LB_SETITEMDATA, (WPARAM)row, (LPARAM)i);
        }
        if (history->count) SendMessageW(list, LB_SETCURSEL, 0, 0);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wp) == IDCANCEL) { EndDialog(dialog, IDCANCEL); return TRUE; }
    if (message == WM_COMMAND && LOWORD(wp) == IDOK) {
        HWND list = GetDlgItem(dialog, IDC_HISTORY_LIST);
        LRESULT selection = SendMessageW(list, LB_GETCURSEL, 0, 0);
        if (selection == LB_ERR) return TRUE;
        History *history = (History *)GetWindowLongPtrW(dialog, DWLP_USER);
        LRESULT idx = SendMessageW(list, LB_GETITEMDATA, (WPARAM)selection, 0);
        if (idx < 0 || (size_t)idx >= history->count) return TRUE;
        Calibration old;
        const wchar_t *error = NULL;
        if (calibration_version_read(&history->items[idx], &old, &error)) {
            old.source = CAL_ROLLBACK;
            wcscpy_s(old.last_import, _countof(old.last_import), app.cal.last_import);
            if (commit_calibration(&old, &error)) { EndDialog(dialog, IDOK); return TRUE; }
        }
        MessageBoxW(dialog, error ? error : L"无法加载此版本。", L"标定历史", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    return theme_dialog_colors(message, wp, lp);
}

static void quick_calibration(int id)
{
    if (id == ID_HISTORY) {
        History history = {0};
        history.count = calibration_history(&history.items, model_name(), serial_number());
        if (!history.count) { show_status(L"当前设备暂无本地标定历史。"); return; }
        if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_CAL_HISTORY), app.window, history_proc, (LPARAM)&history) == IDOK)
            show_status(L"历史标定已应用并保存为新版本。");
        free(history.items);
        return;
    }
    Calibration next;
    const wchar_t *error = L"当前设备没有可用的预设。";
    bool valid;
    if (id == ID_PRESET) valid = calibration_preset(&next, model_name(), serial_number());
    else {
        valid = calibration_read(app.cal.last_import, &next, &error);
        if (valid) {
            next.source = CAL_IMPORT;
            wcscpy_s(next.last_import, _countof(next.last_import), app.cal.last_import);
        }
    }
    if (valid && commit_calibration(&next, &error)) show_status(L"标定已应用。");
    else show_status(error);
}


static void popup(HWND anchor, int group)
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (group == ID_START_MENU) {
        AppendMenuW(menu, MF_STRING, ID_START, L"开始采集");
        AppendMenuW(menu, MF_STRING, ID_START_RECORD, L"开始并记录 Excel");
        SetMenuDefaultItem(menu, ID_START, FALSE);
    } else if (group == ID_QUICK) {
        AppendMenuW(menu, MF_STRING, ID_PRESET, L"使用设备预设");
        AppendMenuW(menu, MF_STRING, ID_LAST_IMPORT, L"重新导入上次的标定文件");
        AppendMenuW(menu, MF_STRING, ID_HISTORY, L"标定历史…");
    } else {
        AppendMenuW(menu, MF_STRING, ID_EXPORT_XLSX, L"保存当前帧为 Excel…");
        AppendMenuW(menu, MF_STRING, ID_EXPORT, L"导出整帧 CSV…");
        AppendMenuW(menu, MF_STRING, ID_RANGE_EXPORT, L"按波长范围导出 CSV…");
        AppendMenuW(menu, MF_STRING, ID_RANGE_COPY, L"按波长范围复制…");
        AppendMenuW(menu, MF_STRING, ID_BATCH, L"指定帧数采集…");
        AppendMenuW(menu, MF_STRING, ID_OUTPUT_STATUS, L"状态详情…");
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuW(menu, MF_STRING, ID_COMPARE_MODE, L"光谱强度对比模式");
        if (app.compare_intensity) {
            AppendMenuW(menu, MF_STRING, ID_REFERENCE, L"将当前帧设为基线");
            AppendMenuW(menu, MF_STRING, ID_REFERENCE_FILE, L"导入单帧基线 CSV…");
            AppendMenuW(menu, MF_STRING, ID_COMPARE, L"导出光谱强度对比…");
        } else {
            AppendMenuW(menu, MF_STRING, ID_RESIDUAL, L"导出波长校准误差…");
        }
    }
    update_menu(menu);
    RECT bounds;
    GetWindowRect(anchor, &bounds);
    UINT chosen = (UINT)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, bounds.left, bounds.bottom, 0, app.window, NULL);
    DestroyMenu(menu);
    if (chosen) action((int)chosen);
}

static INT_PTR CALLBACK cursor_name_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        theme_apply_dialog(dialog, &app.theme);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        HWND edit = GetDlgItem(dialog, ID_CURSOR_NAME);
        SendMessageW(edit, EM_SETLIMITTEXT, CURSOR_NAME_CAPACITY - 1, 0);
        SetWindowTextW(edit, (const wchar_t *)lp);
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (message == WM_COMMAND) {
        if (LOWORD(wp) == IDOK) {
            GetDlgItemTextW(dialog, ID_CURSOR_NAME, (wchar_t *)GetWindowLongPtrW(dialog, DWLP_USER), CURSOR_NAME_CAPACITY);
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) { EndDialog(dialog, IDCANCEL); return TRUE; }
    }
    return theme_dialog_colors(message, wp, lp);
}

static void change_cursor(int id)
{
    const Cursor *current = selected_cursor();
    CursorId selected = current ? current->id : 0;
    if (id == ID_CURSOR_DELETE || id == ID_CURSOR_CLEAR) {
        if (app.plot.drag_cursor_id && GetCapture() == app.chart) ReleaseCapture();
        app.synced_cursor = -1;
    }
    switch (id) {
    case ID_CURSOR_ADD: {
        int center = (int)lround((app.plot.left_pixel + app.plot.right_pixel) * 0.5);
        int pixel = current ? current->pixel : max(0, min(CCD_POINTS - 1, center));
        if (!cursor_set_add(&app.cursors, NULL, pixel)) show_status(L"无法新增游标。");
        break;
    }
    case ID_CURSOR_RENAME: {
        wchar_t name[CURSOR_NAME_CAPACITY], model[32], serial[32];
        wcscpy_s(name, _countof(name), current->name);
        wcscpy_s(model, _countof(model), model_name());
        wcscpy_s(serial, _countof(serial), serial_number());
        if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_CURSOR_NAME), app.window, cursor_name_proc, (LPARAM)name) != IDOK) return;
        if (wcscmp(model, model_name()) || wcscmp(serial, serial_number()) || !cursor_set_find(&app.cursors, selected))
            show_status(L"设备或游标已改变，请重新选择游标。");
        else if (!cursor_set_rename(&app.cursors, selected, name))
            show_status(L"请输入有效的游标名称。");
        break;
    }
    case ID_CURSOR_DELETE: cursor_set_remove(&app.cursors, selected); break;
    case ID_CURSOR_CLEAR:
        while (app.cursors.count)
            cursor_set_remove(&app.cursors, app.cursors.items[app.cursors.count - 1].id);
        break;
    case ID_CURSOR_ROLE_A: cursor_set_set_role(&app.cursors, selected, CURSOR_ROLE_A); break;
    case ID_CURSOR_ROLE_B: cursor_set_set_role(&app.cursors, selected, CURSOR_ROLE_B); break;
    case ID_CURSOR_UNASSIGN: cursor_set_set_role(&app.cursors, selected, CURSOR_ROLE_NONE); break;
    }
    SetFocus(app.cursor_list);
    sync_cursor_input();
    update_controls();
    update_plot();
}

static void finish_hg(const wchar_t *status)
{
    if (app.hg_state == HG_IDLE) return;
    app.hg_state = HG_IDLE;
    app.hg_average = (HgAverage){0};
    app.hg_session = 0;
    app.hg_candidate.valid = false;
    set_left_text(app.hg_status, status);
    update_controls();
}

static void reset_hg(void)
{
    finish_hg(L"照亮狭缝后可自动校准。");
}

static bool hg_available(void)
{
    return !app.capture_request && active_capture() && model_name()[0] && serial_number()[0] &&
           !output_busy(app.output_view.book.state) && !output_busy(app.output_view.batch.state);
}

static void hg_preview(const HgCalResult *result)
{
    wchar_t summary[136], lines[512] = L"";
    bool old = matching_cal();
    if (result->single_target_mode) {
        double center = result->anchor_center_px - 1.0;
        double before = calibration_at(&app.cal, center);
        double after = calibration_at(&app.hg_candidate, center);
        swprintf_s(summary, _countof(summary), L"(%d/%d) 单峰像素 %.5f\n对准偏差 %+.6g nm",
                   HG_AVERAGE_FRAMES, HG_AVERAGE_FRAMES, result->anchor_center_px, after - result->target_nm);
        swprintf_s(lines, _countof(lines), L"校准前 %.7g nm\r\n校准后 %.7g nm\r\n差值 %+.6g nm",
                   before, after, after - before);
    } else {
        swprintf_s(summary, _countof(summary), L"(%d/%d) 匹配 %d/%d\nRSQ %.9g\nslope %.7g\nintercept %.7g",
                   HG_AVERAGE_FRAMES, HG_AVERAGE_FRAMES,
                   result->matched_count, HG_STANDARD_COUNT, result->fit.r_squared,
                   result->fit.slope, result->fit.intercept);
        wcscpy_s(lines, _countof(lines), L"像素   校准前 → 校准后 (nm)   差值");
        for (int i = 0; i < HG_STANDARD_COUNT; ++i) {
            int p = result->row_pixels[i];
            if (!p) continue;
            double after = app.hg_candidate.nm[p - 1];
            wchar_t row[72];
            if (old) {
                double before = app.cal.nm[p - 1];
                swprintf_s(row, _countof(row), L"\r\n%d   %.3f → %.3f   %+.3f", p, before, after, after - before);
            } else {
                swprintf_s(row, _countof(row), L"\r\n%d   — → %.3f   —", p, after);
            }
            wcscat_s(lines, _countof(lines), row);
        }
    }
    app.hg_state = HG_PREVIEW;
    app.hg_wheel_delta = 0;
    SetWindowTextW(app.hg_details, lines);
    set_left_text(app.hg_status, summary);
    SendMessageW(app.hg_details, WM_VSCROLL, SB_TOP, 0);
    reveal_left_range(app.hg_status, app.hg_apply);
    update_controls();
}

static void try_hg_frame(void)
{
    if (app.hg_state != HG_COLLECTING || !app.view.frame_count || !hg_available() ||
        app.view.session_id != app.hg_session || app.view.active_session_id != app.hg_session) return;

    HgFrameStatus frame = analysis_hg_add_frame(&app.hg_average, &app.view);
    if (frame == HG_FRAME_IGNORED) return;
    wchar_t status[180];
    if (app.hg_average.count < HG_AVERAGE_FRAMES) {
        swprintf_s(status, _countof(status), L"%ls (%d/%d)",
                   frame == HG_FRAME_SATURATED ? L"跳过饱和帧，请降低曝光。" : L"正在采集汞灯光谱",
                   app.hg_average.count, HG_AVERAGE_FRAMES);
        set_left_text(app.hg_status, status);
        return;
    }

    uint16_t samples[CCD_POINTS];
    analysis_hg_mean(&app.hg_average, samples);
    const wchar_t *error = NULL;
    HgCalResult result;
    if (analysis_hg_auto_calibrate(samples, app.settings.light_threshold,
                                  hg_standard_wavelengths, HG_STANDARD_COUNT, app.plot.target_wavelength,
                                  matching_cal() ? &app.cal : NULL, model_name(), serial_number(),
                                  &app.hg_candidate, &result, &error)) {
        hg_preview(&result);
    } else {
        swprintf_s(status, _countof(status), L"自动校准失败：%ls", error ? error : L"未识别到合格谱线。");
        finish_hg(status);
        reveal_left(app.hg_status);
        show_status(status);
    }
}

static void mercury_calibration(void)
{
    read_camera(false);
    poll_output();
    if (!hg_available()) {
        show_status(L"请先开始普通采集，再进行汞灯校准。");
        return;
    }
    if (isfinite(app.plot.target_wavelength) && !matching_cal()) {
        show_status(L"单峰对准需要当前设备的波长标定，请先做多峰标定。");
        return;
    }
    app.hg_state = HG_COLLECTING;
    app.hg_average = (HgAverage){.generation = app.view.generation};
    app.hg_session = app.view.active_session_id;
    wchar_t status[80];
    swprintf_s(status, _countof(status), L"正在采集汞灯光谱 (0/%d)", HG_AVERAGE_FRAMES);
    set_left_text(app.hg_status, status);
    reveal_left(app.hg_status);
    update_controls();
}

static void apply_hg(void)
{
    read_camera(false);
    poll_output();
    if (app.hg_state != HG_PREVIEW || !hg_available()) return;
    const wchar_t *error;
    if (!commit_calibration(&app.hg_candidate, &error)) {
        show_status(error);
        return;
    }
    if (isfinite(app.plot.target_wavelength)) {
        double left = calibration_at(&app.cal, app.plot.left_pixel);
        double right = calibration_at(&app.cal, app.plot.right_pixel);
        if (app.plot.target_wavelength < fmin(left, right) || app.plot.target_wavelength > fmax(left, right)) {
            app.plot.left_pixel = 0.0;
            app.plot.right_pixel = CCD_POINTS - 1;
            update_plot();
        }
    }
    set_left_text(app.hg_status, L"汞灯校准已应用。");
    show_status(L"汞灯校准已应用。");
}

static void choose_trace_color(void)
{
    static COLORREF custom[16];
    CHOOSECOLORW pick = {
        .lStructSize = sizeof(pick), .hwndOwner = app.window,
        .rgbResult = app.settings.trace_color, .lpCustColors = custom,
        .Flags = CC_RGBINIT | CC_FULLOPEN
    };
    if (!ChooseColorW(&pick) || pick.rgbResult == app.settings.trace_color) return;
    AppSettings next = app.settings;
    next.trace_color = pick.rgbResult;
    if (!settings_save(&next)) {
        show_status(L"无法保存光谱曲线颜色。");
        return;
    }
    app.settings = next;
    if (!app.theme.high_contrast) {
        app.theme.plot_trace = next.trace_color;
        InvalidateRect(app.chart, NULL, FALSE);
    }
}

static bool action(int id)
{
    read_camera(false);
    if (id == ID_MODEL) poll_output();
    if (!available(id)) return true;
    switch (id) {
    case ID_MODEL: model_show(app.window, app.instance); return true;
    case ID_QUICK: popup(app.quick, id); return true;
    case ID_OUTPUT: popup(app.output, id); return true;
    case ID_OUTPUT_STATUS: show_output_details(); return true;
    case ID_START_MENU: popup(app.start_menu, id); return true;
    case ID_PRESET: case ID_LAST_IMPORT: case ID_HISTORY:
        quick_calibration(id); return true;
    case ID_TRACE_COLOR: choose_trace_color(); return true;
    case ID_AUTO_HG: mercury_calibration(); return true;
    case ID_HG_APPLY: apply_hg(); return true;
    case ID_HG_CANCEL: reset_hg(); return true;
    case ID_LEFT_STOP: return action(ID_STOP);
    case ID_EXPORT_XLSX: export_xlsx(); return true;
    case ID_EXPORT: case ID_RANGE_EXPORT: case ID_RANGE_COPY: case ID_REFERENCE: case ID_RESIDUAL: case ID_COMPARE:
        export_data(id); return true;
    case ID_BATCH: start_batch(); return true;
    case ID_COMPARE_MODE:
        app.compare_intensity = !app.compare_intensity;
        show_status(app.compare_intensity ? L"已切换至光谱强度对比。" : L"已切换至波长校准误差。");
        return true;
    case ID_REFERENCE_FILE: {
        wchar_t path[SPECTRUM_PATH];
        uint64_t epoch = app.view.connection_epoch;
        if (csv_path(path, L"", false) && same_connection(epoch)) {
            Spectrum reference;
            if (spectrum_read(path, &reference) && !reference.frame.simulated) {
                app.reference = reference;
                show_status(L"已导入参考光谱。");
            } else {
                show_status(L"请选择本程序导出的完整真机单帧 CSV。");
            }
        }
        return true;
    }
    case ID_LIVE:
        app.live_every_frame = !app.live_every_frame;
        SendMessageW(app.live, BM_SETCHECK, app.live_every_frame ? BST_CHECKED : BST_UNCHECKED, 0);
        output_live_rate(app.live_every_frame);
        show_status(app.live_every_frame ? L"实时 CSV：逐帧更新。" : L"实时 CSV：每秒更新。");
        return true;
    case ID_DEVICE: {
        LRESULT row = SendMessageW(app.devices, CB_GETCURSEL, 0, 0);
        if (row != CB_ERR) {
            LRESULT device = SendMessageW(app.devices, CB_GETITEMDATA, (WPARAM)row, 0);
            if (device > 0 && send_capture(id, CAM_SELECT, (int)device)) save_cursors();
        }
        return true;
    }
    case ID_CONNECT:
    case ID_STOP:
        SetFocus(app.chart);
        if (send_capture(id, id == ID_CONNECT ? CAM_CONNECT : CAM_STOP, 0)) {
            if (id == ID_CONNECT) save_cursors();
            show_status(id == ID_CONNECT ? L"正在重新连接…" : L"正在停止采集…");
            app.toast_end = GetTickCount64() + 650;
        }
        return true;
    case ID_START: case ID_START_RECORD: case ID_APPLY:
        apply_exposure(id);
        return true;
    case ID_PIXELS: case ID_NM:
        app.wants_wave = id == ID_NM;
        app.plot.wavelength = app.wants_wave && matching_cal();
        sync_cursor_input();
        break;
    case ID_RANGE: range_changed(); return true;
    case ID_RANGE_APPLY: apply_custom_range(); return true;
    case ID_TRACE_MODE: {
        LRESULT mode = SendMessageW(app.trace_mode, CB_GETCURSEL, 0, 0);
        if (mode != CB_ERR) app.plot.trace_mode = (int)mode;
        break;
    }
    case ID_PRECISION: {
        LRESULT row = SendMessageW(app.precision, CB_GETCURSEL, 0, 0);
        if (row != CB_ERR) app.precision_digits = (int)row + 1;
        redraw_cursors();
        return true;
    }
    case ID_ZOOM_IN: case ID_ZOOM_OUT:
        plot_scale(&app.plot, id == ID_ZOOM_IN ? 0.8 : 1.25, 0.5);
        break;
    case ID_RESET:
        plot_reset(&app.plot);
        SendMessageW(app.range, CB_SETCURSEL, 0, 0);
        range_changed();
        return true;
    case ID_HELP: show_help(); return true;
    case ID_ABOUT:
        MessageBoxW(app.window, L"Mightex 光谱仪采集\n3648 像素 · 16 位原始强度", L"关于光谱仪采集", MB_OK | MB_ICONINFORMATION);
        return true;
    case ID_EXIT: SendMessageW(app.window, WM_CLOSE, 0, 0); return true;
    case ID_CURSOR_ADD: case ID_CURSOR_RENAME: case ID_CURSOR_DELETE: case ID_CURSOR_CLEAR:
    case ID_CURSOR_ROLE_A: case ID_CURSOR_ROLE_B: case ID_CURSOR_UNASSIGN:
        change_cursor(id);
        return true;
    case ID_CURSOR_GO: apply_cursor(); return true;
    case ID_DATA:
        if (app.data_open && GetFocus() == app.table) SetFocus(app.data);
        app.data_open = !app.data_open;
        set_text(app.data, app.data_open ? L"收起数组" : L"光谱数组");
        layout();
        break;
    case ID_COPY: {
        const Spectrum spectrum = spectrum_snapshot();
        copy_table(&spectrum, -INFINITY, INFINITY);
        return true;
    }
    case ID_IMPORT: case ID_SAVE: calibration_dialog(id == ID_SAVE); return true;
    case ID_CALIBRATE: {
        int pixels[2];
        wchar_t optics[160];
        cursor_set_role_pixels(&app.cursors, pixels);
        swprintf_s(optics, _countof(optics), L"狭缝 %.6g µm    狭缝焦距 %.6g mm    光栅 %.6g 线/mm    像方焦距 %.6g mm",
                   app.settings.slit_um, app.settings.slit_focal_mm,
                   app.settings.grating_lines, app.settings.image_focal_mm);
        if (calibration_edit(app.instance, app.window, matching_cal() ? &app.cal : NULL,
                            model_name(), serial_number(), pixels, optics, &app.theme, commit_calibration) == IDOK)
            show_status(L"参考点标定已应用。");
        return true;
    }
    case ID_LINEAR: {
        Calibration device = {0};
        wcscpy_s(device.model, _countof(device.model), model_name());
        wcscpy_s(device.serial, _countof(device.serial), serial_number());
        if (DialogBoxParamW(app.instance, MAKEINTRESOURCEW(IDD_LINEAR_CALIBRATION), app.window,
                            linear_dialog, (LPARAM)&device) == IDOK)
            show_status(L"线性标定已应用。");
        return true;
    }
    default: return false;
    }
    update_plot();
    return true;
}


static HWND number_input(HWND parent, const wchar_t *value, int id)
{
    HWND edit = child(parent, WC_EDITW, value, ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, id);
    if (edit) {
        SendMessageW(edit, EM_SETLIMITTEXT, 38, 0);
        theme_style_edit(edit, &app.theme, false);
    }
    return edit;
}

static bool insert_columns(HWND list, wchar_t *const *names, int count)
{
    for (int i = 0; i < count; ++i) {
        LVCOLUMNW column = { .mask = LVCF_TEXT | LVCF_WIDTH, .cx = 100, .pszText = names[i] };
        if (ListView_InsertColumn(list, i, &column) == -1) return false;
    }
    return true;
}

static bool fill_combo(HWND combo, const wchar_t *const *names, int count, int selected)
{
    for (int i = 0; i < count; ++i)
        if (SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)names[i]) < 0) return false;
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)selected, 0);
    return true;
}



static void position_axis_edit(void)
{
    if (app.axis_box != PLOT_AXIS_NONE)
        move_pixels(app.axis_edit, plot_axis_box_rect(app.chart, app.axis_box));
}

static void finish_axis_edit(bool apply)
{
    PlotAxisBox box = app.axis_box;
    if (box == PLOT_AXIS_NONE) return;
    wchar_t input[40];
    GetWindowTextW(app.axis_edit, input, _countof(input));
    app.axis_box = PLOT_AXIS_NONE;
    ShowWindow(app.axis_edit, SW_HIDE);
    if (!apply || !connected()) return;

    double value;
    const wchar_t *p = input;
    while (*p && iswspace(*p)) ++p;
    if (box == PLOT_AXIS_TARGET && (!*p || (parse_number(input, &value) && value == 0.0))) {
        if (isfinite(app.plot.target_wavelength)) reset_hg();
        app.plot.target_wavelength = NAN;
    } else if (!parse_number(input, &value) || value <= 0.0) {
        show_status(L"请输入有效的正波长（nm）。");
        return;
    } else if (box == PLOT_AXIS_TARGET) {
        if (app.plot.target_wavelength != value) reset_hg();
        app.plot.target_wavelength = value;
        if (matching_cal()) app.plot.wavelength = app.wants_wave = true;
    } else {
        double left = calibration_at(&app.cal, app.plot.left_pixel);
        double right = calibration_at(&app.cal, app.plot.right_pixel);
        if (box == PLOT_AXIS_LEFT_MIN) left = value;
        else right = value;
        if (!matching_cal() || !plot_set_wavelength_span(&app.plot, left, right)) {
            show_status(L"起止波长需在标定范围内、与横轴方向一致，并跨至少 8 像素。");
            return;
        }
        app.plot.wavelength = app.wants_wave = true;
    }
    sync_cursor_input();
    update_controls();
    update_plot();
}

static void begin_axis_edit(PlotAxisBox box)
{
    finish_axis_edit(true);
    if (box != PLOT_AXIS_TARGET && !matching_cal()) {
        show_status(L"请先完成波长标定，再设置波长范围。");
        return;
    }
    wchar_t text[40] = L"";
    if (box == PLOT_AXIS_TARGET) {
        if (isfinite(app.plot.target_wavelength))
            swprintf_s(text, _countof(text), L"%.15g", app.plot.target_wavelength);
    } else {
        double pixel = box == PLOT_AXIS_LEFT_MIN ? app.plot.left_pixel : app.plot.right_pixel;
        swprintf_s(text, _countof(text), L"%.17g", calibration_at(&app.cal, pixel));
    }
    app.axis_box = box;
    set_text(app.axis_edit, text);
    position_axis_edit();
    ShowWindow(app.axis_edit, SW_SHOWNA);
    SetFocus(app.axis_edit);
    SendMessageW(app.axis_edit, EM_SETSEL, 0, -1);
}

static LRESULT CALLBACK axis_edit_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                       UINT_PTR id, DWORD_PTR unused)
{
    (void)unused;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, axis_edit_proc, id);
    if (message == WM_KILLFOCUS) finish_axis_edit(true);
    if (message == WM_MOUSEWHEEL) {
        if (scroll_hg_preview(wp, lp)) return 0;
        finish_axis_edit(true);
        return SendMessageW(app.chart, message, wp, lp);
    }
    return DefSubclassProc(window, message, wp, lp);
}

static double *optical_setting(AppSettings *settings, int index)
{
    switch (index) {
    case 0: return &settings->slit_um;
    case 1: return &settings->slit_focal_mm;
    case 2: return &settings->grating_lines;
    default: return &settings->image_focal_mm;
    }
}

static bool edit_measurement_setting(HWND edit)
{
    int index = 0;
    while (index < _countof(app.optical) && edit != app.optical[index]) ++index;
    bool threshold = edit == app.threshold;
    if (!connected() || (!threshold && index == _countof(app.optical))) return false;

    wchar_t input[40];
    GetWindowTextW(edit, input, _countof(input));
    AppSettings next = app.settings;
    double old = threshold ? (double)next.light_threshold : *optical_setting(&next, index);
    double low = threshold ? 10.0 : optical_fields[index].min;
    double high = threshold ? 60000.0 : optical_fields[index].max;
    double value;
    if (!parse_number(input, &value) || value < low || value > high ||
        (threshold && value != floor(value))) {
        wchar_t message[110];
        swprintf_s(message, _countof(message), L"请输入 %.6g–%.6g 范围内的%ls。",
                   low, high, threshold ? L"整数" : L"数值");
        show_status(message);
    } else if (old != value) {
        if (threshold) next.light_threshold = (int)value;
        else *optical_setting(&next, index) = value;
        if (settings_save(&next)) {
            app.settings = next;
            old = value;
            if (threshold) {
                if (app.hg_state == HG_PREVIEW) reset_hg();
                refresh_measurements();
            }
        } else {
            show_status(L"无法保存测量设置。");
        }
    }
    swprintf_s(input, _countof(input), L"%.9g", old);
    set_text(edit, input);
    return true;
}

static LRESULT CALLBACK chart_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                  UINT_PTR id, DWORD_PTR unused)
{
    (void)unused;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, chart_proc, id);
    if (message == WM_MOUSEWHEEL) {
        if (scroll_hg_preview(wp, lp)) return 0;
        finish_axis_edit(true);
    }
    if (message == WM_CTLCOLOREDIT)
        return (LRESULT)theme_control_brush(&app.theme, &app.brushes, message, (HDC)wp, (HWND)lp, true);
    uint64_t previous = app.plot.presentation_revision;
    bool had_frame = presented_frame();
    LRESULT result = DefSubclassProc(window, message, wp, lp);
    if (message == WM_PAINT && previous != app.plot.presentation_revision) {
        refresh_measurements();
        refresh_diagnostics();
        redraw_cursors();
        redraw_table();
        if (had_frame != presented_frame()) update_controls();
    }
    return result;
}

static bool create_controls(void)
{
    app.connect = button(L"重新连接", ID_CONNECT);
    app.start = button(L"开始采集", ID_START);
    app.start_menu = button(L"采集模式", ID_START_MENU);
    app.stop = button(L"停止", ID_STOP);
    app.export_xlsx = button(L"保存 Excel…", ID_EXPORT_XLSX);
    app.copy = button(L"复制数组", ID_COPY);
    app.data = button(L"光谱数组", ID_DATA);
    app.output = button(L"数据输出…", ID_OUTPUT);
    app.model = button(L"模型训练", ID_MODEL);
    app.help = button(L"帮助", ID_HELP);
    app.state_text = label(app.window, L"", SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0);

    app.left_panel = child(app.window, left_class, L"设备和实时测量", WS_VSCROLL | WS_CLIPCHILDREN,
                           WS_EX_CONTROLPARENT, ID_LEFT_PANEL);
    if (!app.left_panel) return false;
    HWND left = app.left_panel;
    app.device_title = label(left, L"OK to run", 0, 0);
    app.device_text = label(left, L"", 0, 0);
    app.devices = child(left, WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 0, ID_DEVICE);
    app.exposure_title = label(left, L"曝光", 0, 0);
    app.exposure_label = label(left, L"Exposure Time (ms)", 0, 0);
    app.exposure = number_input(left, L"", ID_EXPOSURE);
    app.apply = button_on(left, L"应用", ID_APPLY);
    app.slider = child(left, TRACKBAR_CLASSW, L"曝光快调", TBS_VERT | TBS_NOTICKS | WS_TABSTOP, 0, ID_SLIDER);
    app.live = child(left, WC_BUTTONW, L"实时 CSV 逐帧更新", BS_CHECKBOX | WS_TABSTOP, 0, ID_LIVE);
    app.frame_title = label(left, L"实时测量", 0, 0);
    app.diagnostics = label(left, L"", 0, ID_DIAGNOSTICS);
    app.frame_text = label(left, L"", 0, 0);
    app.threshold_label = label(left, L"光照阈值（净计数）", SS_CENTERIMAGE, 0);
    wchar_t initial[40];
    swprintf_s(initial, _countof(initial), L"%d", app.settings.light_threshold);
    app.threshold = number_input(left, initial, ID_LIGHT_THRESHOLD);
    app.resolving = label(left, L"", SS_CENTER | SS_CENTERIMAGE | SS_SUNKEN, ID_RESOLVING_POWER);
    app.cal_title = label(left, L"光谱仪校准数据", 0, 0);
    app.cal_text = label(left, L"", 0, 0);
    app.calibrate = button_on(left, L"编辑标定…", ID_CALIBRATE);
    app.hg_calibrate = button_on(left, L"汞灯自动校准", ID_AUTO_HG);
    app.hg_cancel = button_on(left, L"取消校准", ID_HG_CANCEL);
    app.hg_status = label(left, L"照亮狭缝后可自动校准。", 0, ID_HG_STATE);
    app.hg_details = child(left, WC_EDITW, L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL,
                           WS_EX_STATICEDGE, ID_HG_PREVIEW);
    app.hg_apply = button_on(left, L"应用校准", ID_HG_APPLY);
    ShowWindow(app.hg_details, SW_HIDE);
    ShowWindow(app.hg_apply, SW_HIDE);
    app.left_stop = button_on(left, L"STOP", ID_LEFT_STOP);
    for (int i = 0; i < _countof(optical_fields); ++i) {
        swprintf_s(initial, _countof(initial), L"%.9g", *optical_setting(&app.settings, i));
        app.optical_labels[i] = label(left, optical_fields[i].label, SS_CENTERIMAGE, 0);
        app.optical[i] = number_input(left, initial, optical_fields[i].id);
        if (!app.optical[i] || !app.optical_labels[i]) return false;
    }
    const wchar_t *headings[] = {L"波长 (nm)", L"像素", L"波长预测"};
    for (int row = 0; row < HG_STANDARD_COUNT + 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            app.hg_rows[row][column] = label(left, row == 0 ? headings[column] : L"—",
                                             SS_CENTER | SS_CENTERIMAGE | SS_SUNKEN, 0);
            if (!app.hg_rows[row][column]) return false;
        }
    }
    app.quick = button_on(left, L"快捷标定…", ID_QUICK);
    app.import = button_on(left, L"导入标定 CSV…", ID_IMPORT);

    app.pixel = button(L"像素", ID_PIXELS);
    app.nm = button(L"波长", ID_NM);
    app.range = control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, ID_RANGE);
    app.trace_mode = control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, ID_TRACE_MODE);
    app.range_value = number_input(app.window, L"30000", ID_RANGE_VALUE);
    app.range_apply = button(L"设定", ID_RANGE_APPLY);
    app.zoom_out = button(L"−", ID_ZOOM_OUT);
    app.zoom_in = button(L"＋", ID_ZOOM_IN);
    app.reset = button(L"复位", ID_RESET);
    app.chart = CreateWindowExW(0, L"MightexSpectrumChart", L"实时光谱图",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN, 0, 0, 1, 1, app.window,
        (HMENU)(INT_PTR)ID_CHART, app.instance, &app.plot);
    app.axis_edit = number_input(app.chart, L"", ID_AXIS_EDIT);
    if (app.axis_edit) ShowWindow(app.axis_edit, SW_HIDE);
    app.table = control(WC_LISTVIEWW, L"光谱数组",
                        LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_TABLE);

    app.cursor_title = label(app.window, L"游标读数", 0, 0);
    app.cursor_list = control(WC_LISTVIEWW, L"游标列表", LVS_REPORT | LVS_OWNERDATA |
        LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_CURSOR_LIST);
    app.cursor_add = button(L"新增", ID_CURSOR_ADD);
    app.cursor_rename = button(L"重命名", ID_CURSOR_RENAME);
    app.cursor_delete = button(L"删除", ID_CURSOR_DELETE);
    app.cursor_a = button(L"设为 A", ID_CURSOR_ROLE_A);
    app.cursor_b = button(L"设为 B", ID_CURSOR_ROLE_B);
    app.cursor_unassign = button(L"清除角色", ID_CURSOR_UNASSIGN);
    app.cursor_unit = label(app.window, L"定位像素 (1–3648)", 0, 0);
    app.cursor_x = number_input(app.window, L"", ID_CURSOR_X);
    app.cursor_go = button(L"定位", ID_CURSOR_GO);
    app.cursor_snap = label(app.window, L"", SS_ENDELLIPSIS, ID_CURSOR_SNAP);
    app.cursor_delta = label(app.window, L"", 0, ID_CURSOR_DELTA);
    app.cursor_precision = label(app.window, L"Δλ 小数位", 0, 0);
    app.precision = control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, ID_PRECISION);
    app.status = label(app.window, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS, ID_STATUS);

    HWND children[] = {
        app.connect, app.start, app.start_menu, app.stop, app.export_xlsx, app.copy, app.data, app.output, app.model, app.help,
        app.state_text, app.device_title, app.device_text, app.devices, app.exposure_title, app.exposure_label,
        app.exposure, app.apply, app.slider, app.live, app.frame_title, app.diagnostics,
        app.frame_text, app.cal_title, app.cal_text, app.calibrate, app.quick, app.import, app.pixel,
        app.hg_calibrate, app.hg_cancel, app.hg_status, app.hg_details, app.hg_apply, app.left_stop,
        app.axis_edit, app.resolving, app.threshold_label, app.threshold,
        app.nm, app.range, app.trace_mode, app.range_value, app.range_apply, app.zoom_out, app.zoom_in,
        app.reset, app.chart, app.table, app.cursor_title, app.cursor_list, app.cursor_add, app.cursor_rename,
        app.cursor_delete, app.cursor_a, app.cursor_b, app.cursor_unassign, app.cursor_unit, app.cursor_x,
        app.cursor_go, app.cursor_snap, app.cursor_delta, app.cursor_precision, app.precision, app.status
    };
    for (int i = 0; i < _countof(children); ++i)
        if (!children[i]) return false;

    SendMessageW(app.slider, TBM_SETRANGE, TRUE, MAKELPARAM(1, 100));
    SendMessageW(app.slider, TBM_SETPAGESIZE, 0, 10);
    preview_exposure(CCD_EXPOSURE_DEFAULT);
    app.custom_ceiling = 30000;
    const wchar_t *ranges[] = { L"自动量程", L"0–5,000", L"0–10,000", L"0–20,000", L"0–40,000",
                                L"0–65,535", L"自定义…" };
    const wchar_t *traces[] = { L"连线", L"阶梯", L"仅数据点" };
    const wchar_t *digits[] = { L"1 位", L"2 位", L"3 位", L"4 位", L"5 位", L"6 位" };
    if (!SetWindowSubclass(app.slider, slider_proc, 1, 0) ||
        !SetWindowSubclass(app.hg_details, hg_details_proc, 1, 0) ||
        !SetWindowSubclass(app.axis_edit, axis_edit_proc, 1, 0)) return false;
    if (!fill_combo(app.range, ranges, _countof(ranges), 0) ||
        !fill_combo(app.trace_mode, traces, _countof(traces), 0) ||
        !fill_combo(app.precision, digits, _countof(digits), 2)) return false;

    ListView_SetExtendedListViewStyle(app.table, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetExtendedListViewStyle(app.cursor_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    wchar_t *table_names[] = {L"像素", L"波长 (nm)", L"强度 (a.u.)"};
    wchar_t *cursor_names[] = {L"名称", L"A/B", L"像素", L"强度"};
    return insert_columns(app.table, table_names, _countof(table_names)) &&
           insert_columns(app.cursor_list, cursor_names, _countof(cursor_names)) &&
           SetWindowSubclass(app.chart, chart_proc, 1, 0);
}

static INT_PTR CALLBACK theme_dialog_colors(UINT message, WPARAM wp, LPARAM lp)
{
    if (message >= WM_CTLCOLORMSGBOX && message <= WM_CTLCOLORSTATIC)
        return (INT_PTR)theme_control_brush(&app.theme, &app.brushes, message, (HDC)wp, (HWND)lp, true);
    return FALSE;
}

static LRESULT app_colors(UINT message, HDC dc, HWND control_window, bool panel)
{
    HBRUSH brush = theme_control_brush(&app.theme, &app.brushes, message, dc, control_window, panel);
    if (message == WM_CTLCOLORSTATIC && !app.theme.high_contrast) {
        if (control_window == app.state_text) {
            COLORREF color = active_capture() || ready_to_start() ? app.theme.success : app.theme.muted_text;
            if (app.view.state == CAM_ERROR || app.view.state == CAM_OFFLINE || persistent_fault()) color = app.theme.danger;
            else if (app.view.state == CAM_WAITING) color = app.theme.warning;
            SetTextColor(dc, color);
        } else if (control_window == app.status && persistent_fault()) {
            SetTextColor(dc, app.theme.danger);
        } else if (control_window == app.resolving) {
            SetTextColor(dc, app.theme.accent);
            SetBkColor(dc, app.theme.indicator_bg);
            return (LRESULT)app.brushes.indicator;
        } else if (control_window == app.cal_text && (app.profile_invalid || !matching_cal())) {
            SetTextColor(dc, app.profile_invalid ? app.theme.danger : app.theme.muted_text);
        } else if (control_window == app.frame_text && app.presented.frame.saturated) {
            SetTextColor(dc, app.theme.warning);
        }
    }
    return (LRESULT)brush;
}

static LRESULT CALLBACK left_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        if (app.brushes.panel) {
            RECT bounds;
            GetClientRect(window, &bounds);
            FillRect(dc, &ps.rcPaint, app.brushes.window);
            theme_draw_panel_frame(dc, bounds, &app.theme, true, window_dpi());
            int top = -dip(app.left_scroll);
            LedState run = app.view.state == CAM_ERROR ? LED_ERROR : active_capture() ? LED_OK :
                           ready_to_start() ? LED_STANDBY : LED_OFF;
            theme_draw_led(dc, (RECT){dip(12), top + dip(12), dip(30), top + dip(30)}, &app.theme, run);
            theme_draw_led(dc, (RECT){dip(12), top + dip(316), dip(30), top + dip(334)}, &app.theme,
                           app.illuminated ? LED_OK : LED_OFF);
        }
        EndPaint(window, &ps);
        return 0;
    }
    case WM_DRAWITEM: case WM_COMMAND:
        return SendMessageW(app.window, message, wp, lp);
    case WM_VSCROLL: {
        SCROLLINFO info = {.cbSize = sizeof(info), .fMask = SIF_TRACKPOS | SIF_PAGE };
        GetScrollInfo(window, SB_VERT, &info);
        int position = app.left_scroll;
        switch (LOWORD(wp)) {
        case SB_TOP: position = 0; break;
        case SB_BOTTOM: position = app.left_content; break;
        case SB_LINEUP: position -= 24; break;
        case SB_LINEDOWN: position += 24; break;
        case SB_PAGEUP: position -= (int)info.nPage; break;
        case SB_PAGEDOWN: position += (int)info.nPage; break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK: position = info.nTrackPos; break;
        default: return 0;
        }
        if (position != app.left_scroll) scroll_left(position);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (scroll_hg_preview(wp, lp)) return 0;
        app.wheel_delta += GET_WHEEL_DELTA_WPARAM(wp);
        int notches = app.wheel_delta / WHEEL_DELTA;
        app.wheel_delta %= WHEEL_DELTA;
        if (notches) {
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            RECT panel;
            GetClientRect(window, &panel);
            int step = lines == WHEEL_PAGESCROLL ? to_dip(panel.bottom) : min((int)lines * 18, app.left_content);
            scroll_left(app.left_scroll - notches * step);
        }
        return 0;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: {
        LRESULT brush = app_colors(message, (HDC)wp, (HWND)lp, true);
        if (brush) return brush;
        break;
    }
    }
    return DefWindowProcW(window, message, wp, lp);
}

static void list_display(const NMHDR *notice, LVITEMW *item)
{
    if (!(item->mask & LVIF_TEXT) || item->iItem < 0 || item->cchTextMax <= 0) return;
    int row = item->iItem;
    if (notice->idFrom == ID_CURSOR_LIST) {
        if ((size_t)row >= app.cursors.count) return;
        const Cursor *cursor = &app.cursors.items[row];
        if (item->iSubItem == 0) wcsncpy_s(item->pszText, item->cchTextMax, cursor->name, _TRUNCATE);
        else if (item->iSubItem == 1) wcsncpy_s(item->pszText, item->cchTextMax,
            cursor->role == CURSOR_ROLE_A ? L"A" : cursor->role == CURSOR_ROLE_B ? L"B" : L"—", _TRUNCATE);
        else if (item->iSubItem == 2) swprintf_s(item->pszText, item->cchTextMax, L"%d", cursor->pixel + 1);
        else if (presented_frame()) swprintf_s(item->pszText, item->cchTextMax, L"%u",
            (unsigned)app.presented.frame.samples[cursor->pixel]);
        else wcsncpy_s(item->pszText, item->cchTextMax, L"—", _TRUNCATE);
    } else if (row < CCD_POINTS && presented_frame()) {
        if (item->iSubItem == 0) swprintf_s(item->pszText, item->cchTextMax, L"%d", row + 1);
        else if (item->iSubItem == 2) swprintf_s(item->pszText, item->cchTextMax, L"%u", (unsigned)app.presented.frame.samples[row]);
        else if (presented_calibrated()) swprintf_s(item->pszText, item->cchTextMax, L"%.9g", app.presented.cal.nm[row]);
        else item->pszText[0] = 0;
    }
}

static LRESULT list_notification(const NMHDR *notice)
{
    if ((notice->idFrom == ID_TABLE || notice->idFrom == ID_CURSOR_LIST) && notice->code == LVN_GETDISPINFOW) {
        list_display(notice, &((NMLVDISPINFOW *)notice)->item);
    } else if (notice->idFrom == ID_CURSOR_LIST && !app.syncing_list) {
        if (notice->code == LVN_ITEMCHANGED) {
            const NMLISTVIEW *change = (const NMLISTVIEW *)notice;
            if (change->iItem >= 0 && (size_t)change->iItem < app.cursors.count &&
                (change->uChanged & LVIF_STATE) && (change->uNewState & LVIS_SELECTED) &&
                !(change->uOldState & LVIS_SELECTED)) {
                cursor_set_select(&app.cursors, app.cursors.items[change->iItem].id);
                sync_cursor_input();
                update_controls();
                update_plot();
            }
        } else if (notice->code == LVN_KEYDOWN) {
            WORD key = ((const NMLVKEYDOWN *)notice)->wVKey;
            if (key == VK_DELETE) action(ID_CURSOR_DELETE);
            if (key == VK_F2) action(ID_CURSOR_RENAME);
        } else if (notice->code == NM_DBLCLK && ((const NMITEMACTIVATE *)notice)->iItem >= 0) {
            action(ID_CURSOR_RENAME);
        }
    }
    return 0;
}

static bool combo_command(int id)
{
    return id == ID_DEVICE || id == ID_PRECISION || id == ID_RANGE || id == ID_TRACE_MODE;
}

static LRESULT CALLBACK app_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_MOUSEWHEEL:
        if (connected() && scroll_hg_preview(wp, lp)) return 0;
        break;
    case WM_CREATE:
        app.window = window;
        if (!create_controls()) return -1;
        update_controls();
        set_fonts();
        apply_theme();
        refresh_calibration_labels();
        refresh_measurements();
        refresh_diagnostics();
        refresh_status();
        sync_cursor_input();
        if (!output_open(true, NULL)) return -1;
        camera_set_ui(window, output_camera_session);
        if (!camera_open(app.preferred_serial, output_frame) ||
            !SetTimer(window, UI_REFRESH, 150, NULL)) return -1;
        read_camera(false);
        update_controls();
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            layout();
            RedrawWindow(window, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *limits = (MINMAXINFO *)lp;
        UINT dpi = GetDpiForWindow(window);
        if (!dpi) dpi = GetDpiForSystem();
        RECT track = {0, 0, layout_min_width_px(dpi) + 2 * layout_dip_to_px(10, dpi),
                     layout_dip_to_px(515, dpi)};
        AdjustWindowRectExForDpi(&track, WS_OVERLAPPEDWINDOW, TRUE, WS_EX_CONTROLPARENT, dpi);
        limits->ptMinTrackSize.x = track.right - track.left;
        limits->ptMinTrackSize.y = track.bottom - track.top;
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *rect = (const RECT *)lp;
        SetWindowPos(window, NULL, rect->left, rect->top, rect->right - rect->left,
                     rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        set_fonts();
        layout();
        return 0;
    }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_SYSCOLORCHANGE:
        if (app.chart) apply_theme();
        break;
    case WM_SETCURSOR:
        if (connected() && LOWORD(lp) == HTCLIENT && (HWND)wp == window) {
            POINT point;
            GetCursorPos(&point);
            ScreenToClient(window, &point);
            if (app.drag.splitter != LAYOUT_SPLITTER_NONE ||
                layout_splitter_at(&app.columns, point) != LAYOUT_SPLITTER_NONE) {
                SetCursor(LoadCursorW(NULL, IDC_SIZEWE));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        if (connected() && layout_drag_begin(&app.drag, &app.columns, app.settings.widths,
                              (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) SetCapture(window);
        return 0;
    case WM_MOUSEMOVE:
        if (app.drag.splitter != LAYOUT_SPLITTER_NONE && GetCapture() == window) {
            LayoutWidths widths = layout_drag_widths(&app.drag, app.body, window_dpi(), GET_X_LPARAM(lp));
            if (widths.left_dip != app.settings.widths.left_dip || widths.right_dip != app.settings.widths.right_dip) {
                app.settings.widths = widths;
                layout();
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (app.drag.splitter != LAYOUT_SPLITTER_NONE && GetCapture() == window) ReleaseCapture();
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == window) ReleaseCapture();
        break;
    case WM_CAPTURECHANGED:
        if (app.drag.splitter != LAYOUT_SPLITTER_NONE) {
            LayoutWidths before = app.drag.start_widths;
            app.drag.splitter = LAYOUT_SPLITTER_NONE;
            if ((before.left_dip != app.settings.widths.left_dip || before.right_dip != app.settings.widths.right_dip) &&
                !settings_save(&app.settings)) show_status(L"无法保存面板宽度。");
        }
        return 0;
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *item = (const DRAWITEMSTRUCT *)lp;
        if (item->CtlType == ODT_BUTTON) { draw_button(item); return TRUE; }
        break;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX: {
        LRESULT brush = app_colors(message, (HDC)wp, (HWND)lp, (HWND)lp != app.status);
        if (brush) return brush;
        break;
    }

    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        if (app.brushes.window) paint_background(dc, ps.rcPaint);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_INITMENUPOPUP:
        if (!HIWORD(lp)) update_menu((HMENU)wp);
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), event = HIWORD(wp);
        if (event == EN_KILLFOCUS && edit_measurement_setting((HWND)lp)) return 0;
        if ((combo_command(id) && event == CBN_SELCHANGE) || event == BN_CLICKED || !lp) {
            if (action(id)) return 0;
        }
        break;
    }
    case WM_NOTIFY:
        return list_notification((const NMHDR *)lp);
    case WM_TIMER:
        if (wp == UI_REFRESH) refresh_timer();
        return 0;
    case WM_CAMERA_UPDATED:
        read_camera(true);
        return 0;
    case WM_PLOT_AXIS_EDIT:
        if (connected() && app.view.frame_count) begin_axis_edit((PlotAxisBox)wp);
        return 0;
    case WM_PLOT_CHANGED:
        sync_cursor_input();
        update_controls();
        return 0;
    case WM_DESTROY:
        KillTimer(window, UI_REFRESH);
        camera_close();
        output_close();
        save_cursors();
        cursor_set_free(&app.cursors);
        theme_brushes_destroy(&app.brushes);
        DeleteObject(app.section_font);
        DeleteObject(app.text_font);
        DeleteObject(app.strong_font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

static bool handle_key(const MSG *message)
{
    if (message->message != WM_KEYDOWN) return false;
    if (message->wParam == VK_F1) return action(ID_HELP);
    if (message->hwnd == app.axis_edit && (message->wParam == VK_RETURN || message->wParam == VK_ESCAPE)) {
        finish_axis_edit(message->wParam == VK_RETURN);
        SetFocus(app.chart);
        return true;
    }
    if (message->wParam == VK_RETURN) {
        if (edit_measurement_setting(message->hwnd)) return true;
        int id = message->hwnd == app.exposure ? ID_APPLY :
                 message->hwnd == app.cursor_x ? ID_CURSOR_GO :
                 message->hwnd == app.range_value ? ID_RANGE_APPLY : 0;
        if (id) return action(id);
    }
    HWND focus = GetFocus();
    if (message->wParam == VK_SPACE && (focus == app.window || focus == app.chart) &&
        !(GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_SHIFT) < 0)) {
        if (!(message->lParam & (1L << 30))) action(active_capture() ? ID_STOP : ID_START);
        return true;
    }
    return false;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE unused, PWSTR command, int show)
{
    (void)unused;
    (void)command;
    int argc = 0;
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &argc);
    Options options;
    if (!args || !command_parse(&options, argc, args)) {
        command_message(L"参数无效。使用 --help 查看用法。");
        if (args) LocalFree(args);
        return 2;
    }
    if (options.help) {
        command_message(L"光谱仪采集 [--device <serial>] [--exposure <ms>] [--load-calibration <file>] [--export-csv <output> [--frames N]]");
        LocalFree(args);
        return 0;
    }
    static wchar_t command_serial[32];
    if (options.serial) {
        wcscpy_s(command_serial, _countof(command_serial), options.serial);
        app.preferred_serial = command_serial;
    }
    HANDLE existing = CreateMutexW(NULL, FALSE, L"Local\\MightexSpectrumAcquisition");
    if (!existing || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (options.csv) command_message(L"设备正在被另一个光谱仪工作台使用。");
        else MessageBoxW(NULL, L"请使用已经打开的光谱仪采集窗口。", L"光谱仪采集", MB_OK | MB_ICONINFORMATION);
        if (existing) CloseHandle(existing);
        LocalFree(args);
        return 3;
    }
    if (options.csv) {
        int result = command_capture(&options);
        if (result) {
            const wchar_t *explanation = result == 2 ? L"标定文件无效或设备身份不匹配。" :
                result == 3 ? L"连接或采集失败。" : result == 4 ? L"等待有效帧超时。" : L"输出文件写入失败。";
            command_message(explanation);
        }
        if (existing) CloseHandle(existing);
        LocalFree(args);
        return result;
    }
    if (options.calibration) {
        const wchar_t *error;
        if (!calibration_read(options.calibration, &app.startup_cal, &error)) {
            command_message(error);
            if (existing) CloseHandle(existing);
            LocalFree(args);
            return 2;
        }
        app.startup_cal.source = CAL_TEMPORARY;
        app.has_startup_cal = true;
    }
    app.startup_exposure = options.exposure;
    app.autostart = options.exposure != 0;
    app.precision_digits = 3;
    LocalFree(args);

    app.instance = instance;
    settings_load(&app.settings);
    app.plot = (Plot){
        .camera = &app.view, .calibration = &app.cal, .theme = &app.theme, .cursors = &app.cursors,
        .presented_camera = &app.presented.frame, .presented_calibration = &app.presented.cal,
        .target_wavelength = NAN
    };
    plot_reset(&app.plot);

    INITCOMMONCONTROLSEX common = { .dwSize = sizeof(common), .dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_TAB_CLASSES | ICC_PROGRESS_CLASS };
    if (!InitCommonControlsEx(&common) || !plot_register(instance)) return 1;
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc), .lpfnWndProc = app_proc, .hInstance = instance,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_MAINICON)),
        .hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_MAINICON), IMAGE_ICON,
                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED),
        .lpszClassName = L"MightexSpectrumWorkbench", .lpszMenuName = MAKEINTRESOURCEW(IDR_WORKBENCH_MENU)
    };
    WNDCLASSW side = { .lpfnWndProc = left_proc, .hInstance = instance,
                      .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = left_class };
    if (!RegisterClassExW(&wc) || !RegisterClassW(&side)) return 1;
    UINT dpi = GetDpiForSystem();
    RECT area;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int width = MulDiv(1320, dpi, 96);
    int height = MulDiv(790, dpi, 96);
    if (width > area.right - area.left) width = area.right - area.left;
    if (height > area.bottom - area.top) height = area.bottom - area.top;
    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName,
        L"光谱仪采集",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        area.left + (area.right - area.left - width) / 2,
        area.top + (area.bottom - area.top - height) / 2,
        width, height, NULL, NULL, instance, NULL);
    if (!window) {
        MessageBoxW(NULL, L"无法初始化采集工作台。", L"光谱仪采集", MB_OK | MB_ICONERROR);
        camera_close();
        output_close();
        if (existing) CloseHandle(existing);
        return 1;
    }
    ShowWindow(window, show);
    UpdateWindow(window);

    MSG message;
    BOOL status;
    while ((status = GetMessageW(&message, NULL, 0, 0)) > 0) {

        if (handle_key(&message)) continue;
        if (message.message == WM_MOUSEWHEEL && IsWindowVisible(app.left_panel)) {
            RECT panel;
            POINT pointer = {GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)};
            GetWindowRect(app.left_panel, &panel);
            if (PtInRect(&panel, pointer) && !SendMessageW(app.devices, CB_GETDROPPEDSTATE, 0, 0)) {
                SendMessageW(app.left_panel, message.message, message.wParam, message.lParam);
                continue;
            }
        }
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        HWND focus = GetFocus();
        if (focus != app.last_focus) {
            app.last_focus = focus;
            reveal_left(focus);
        }
    }
    if (existing) CloseHandle(existing);
    return status < 0 ? 1 : (int)message.wParam;
}
