#include "theme.h"
#include <windows.h>
#include <commctrl.h>
#include <stdlib.h>

#include <dwmapi.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "msimg32.lib")

#define HEX(rgb) RGB(((rgb) >> 16) & 0xFF, ((rgb) >> 8) & 0xFF, (rgb) & 0xFF)

/* Single global theme: LabVIEW Silver Series front panel + classic black waveform graph. */
static const Theme labview_silver_theme = {
    .dark = false,
    .high_contrast = false,
    .window_bg = HEX(0xD5DAE2),
    .panel_bg = HEX(0xE1E5EC),
    .group_bg = HEX(0xEAEEF3),
    .control_bg = HEX(0xFFFFFF),
    .indicator_bg = HEX(0xE4E8EF),
    .bevel_light = HEX(0xFAFBFD),
    .bevel_dark = HEX(0x939CA9),
    .border = HEX(0x747E8C),
    .splitter = HEX(0x8D97A5),
    .text = HEX(0x181C22),
    .muted_text = HEX(0x47505E),
    .disabled_text = HEX(0x7E8796),
    .accent = HEX(0x1A6ED4),
    .accent_text = HEX(0xFFFFFF),
    .focus = HEX(0x1A6ED4),
    .success = HEX(0x158836),
    .warning = HEX(0xA85E06),
    .danger = HEX(0xB41C22),
    .plot_bg = HEX(0x000000),
    .plot_grid = HEX(0x185826),
    .plot_grid_minor = HEX(0x0C2E14),
    .plot_axis = HEX(0x747E8C),
    .plot_text = HEX(0x1C2128),
    .plot_canvas_text = HEX(0xCFEAD6),
    .plot_trace = HEX(0xFFFFFF),
    .plot_cursor_a = HEX(0xF5E242),
    .plot_cursor_b = HEX(0x62E4FF),
    .plot_cursor_handle = HEX(0x3086F2),
    .plot_hover = HEX(0xE4F5E8),
    .plot_saturation = HEX(0xFF4C4C),
    .plot_selection = HEX(0x64B8FF),
    .plot_overlay_bg = HEX(0x112016)
};

static bool color_is_light(COLORREF color)
{
    return 5 * GetGValue(color) + 2 * GetRValue(color) + GetBValue(color) > 8 * 128;
}

static Theme high_contrast_theme(void)
{
    COLORREF background = GetSysColor(COLOR_WINDOW);
    COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
    COLORREF highlight = GetSysColor(COLOR_HIGHLIGHT);
    COLORREF grid = GetSysColor(COLOR_GRAYTEXT);
    return (Theme){
        .dark = !color_is_light(background),
        .high_contrast = true,
        .window_bg = background,
        .panel_bg = background,
        .group_bg = background,
        .control_bg = background,
        .indicator_bg = background,
        .bevel_light = text,
        .bevel_dark = grid,
        .border = text,
        .splitter = text,
        .text = text,
        .muted_text = text,
        .disabled_text = grid,
        .accent = highlight,
        .accent_text = GetSysColor(COLOR_HIGHLIGHTTEXT),
        .focus = text,
        .success = text,
        .warning = text,
        .danger = text,
        .plot_bg = background,
        .plot_grid = grid,
        .plot_grid_minor = grid,
        .plot_axis = text,
        .plot_text = text,
        .plot_canvas_text = text,
        .plot_trace = text,
        .plot_cursor_a = highlight,
        .plot_cursor_b = text,
        .plot_cursor_handle = highlight,
        .plot_hover = text,
        .plot_saturation = text,
        .plot_selection = highlight,
        .plot_overlay_bg = background
    };
}

void theme_resolve(Theme *theme)
{
    HIGHCONTRASTW contrast = {.cbSize = sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        *theme = high_contrast_theme();
        return;
    }
    *theme = labview_silver_theme;
}

void theme_brushes_destroy(ThemeBrushes *brushes)
{
    if (brushes->window) DeleteObject(brushes->window);
    if (brushes->panel) DeleteObject(brushes->panel);
    if (brushes->group) DeleteObject(brushes->group);
    if (brushes->control) DeleteObject(brushes->control);
    if (brushes->indicator) DeleteObject(brushes->indicator);
    *brushes = (ThemeBrushes){0};
}

bool theme_brushes_update(ThemeBrushes *brushes, const Theme *theme)
{
    ThemeBrushes next = {
        CreateSolidBrush(theme->window_bg),
        CreateSolidBrush(theme->panel_bg),
        CreateSolidBrush(theme->group_bg),
        CreateSolidBrush(theme->control_bg),
        CreateSolidBrush(theme->indicator_bg)
    };
    if (!next.window || !next.panel || !next.group || !next.control || !next.indicator) {
        theme_brushes_destroy(&next);
        return false;
    }
    theme_brushes_destroy(brushes);
    *brushes = next;
    return true;
}

void theme_apply_title_bar(HWND window, const Theme *theme)
{
    BOOL immersive = theme->dark && !theme->high_contrast;
    COLORREF caption = theme->high_contrast ? DWMWA_COLOR_DEFAULT : theme->window_bg;
    COLORREF text = theme->high_contrast ? DWMWA_COLOR_DEFAULT : theme->text;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &text, sizeof(text));
    DWM_WINDOW_CORNER_PREFERENCE corner = theme->high_contrast ? DWMWCP_DEFAULT : DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
}

enum { CONTROL_CORNER_DIP = 8, PANEL_CORNER_DIP = 12 };

static int corner_size(RECT rc, int size_dip, UINT dpi)
{
    return min(MulDiv(size_dip, dpi, 96), min(rc.right - rc.left, rc.bottom - rc.top));
}

static LRESULT CALLBACK edit_border_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                         UINT_PTR id, DWORD_PTR data)
{
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, edit_border_proc, id);
    LRESULT result = DefSubclassProc(window, message, wp, lp);
    const Theme *theme = (const Theme *)data;
    if (message != WM_NCPAINT || theme->high_contrast) return result;

    RECT frame, client;
    GetWindowRect(window, &frame);
    GetClientRect(window, &client);
    MapWindowPoints(window, HWND_DESKTOP, (POINT *)&client, 2);
    OffsetRect(&client, -frame.left, -frame.top);
    OffsetRect(&frame, -frame.left, -frame.top);
    HDC dc = GetWindowDC(window);
    if (!dc) return result;
    ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    SetDCBrushColor(dc, id == 2 ? theme->window_bg : theme->panel_bg);
    FillRect(dc, &frame, GetStockObject(DC_BRUSH));
    SetDCPenColor(dc, theme->border);
    SetDCBrushColor(dc, (GetWindowLongW(window, GWL_STYLE) & ES_READONLY) ?
                     theme->indicator_bg : theme->control_bg);
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ pen = SelectObject(dc, GetStockObject(DC_PEN));
    int corner = corner_size(frame, CONTROL_CORNER_DIP, GetDpiForWindow(window));
    RoundRect(dc, frame.left, frame.top, frame.right, frame.bottom, corner, corner);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
    ReleaseDC(window, dc);
    return result;
}

static LRESULT CALLBACK edit_selection_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                            UINT_PTR id, DWORD_PTR unused)
{
    (void)unused;
    switch (message) {
    case WM_SETFOCUS:
    case WM_LBUTTONDOWN: {
        bool select_all = message == WM_SETFOCUS || GetFocus() != window;
        LRESULT result = DefSubclassProc(window, message, wp, lp);
        if (select_all && GetFocus() == window) SendMessageW(window, EM_SETSEL, 0, -1);
        return result;
    }
    case WM_LBUTTONDBLCLK:
        return DefSubclassProc(window, WM_LBUTTONDOWN, wp & ~(WPARAM)MK_SHIFT, lp);
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, edit_selection_proc, id);
        break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

void theme_style_edit(HWND edit, const Theme *theme, bool dialog)
{
    SetWindowSubclass(edit, edit_border_proc, dialog ? 2 : 1, (DWORD_PTR)theme);
    if (!(GetWindowLongW(edit, GWL_STYLE) & (ES_READONLY | ES_MULTILINE)))
        SetWindowSubclass(edit, edit_selection_proc, 1, 0);
}

static LRESULT CALLBACK dialog_button_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                           UINT_PTR id, DWORD_PTR data)
{
    const Theme *theme = (const Theme *)data;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, dialog_button_proc, id);
    if (message == WM_PAINT && !theme->high_contrast) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT bounds;
        wchar_t caption[96];
        GetClientRect(window, &bounds);
        GetWindowTextW(window, caption, _countof(caption));
        HFONT font = (HFONT)SendMessageW(window, WM_GETFONT, 0, 0);
        if (!font) font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        LRESULT state = SendMessageW(window, BM_GETSTATE, 0, 0);
        LONG type = GetWindowLongW(window, GWL_STYLE) & BS_TYPEMASK;
        SetDCBrushColor(dc, theme->window_bg);
        FillRect(dc, &bounds, GetStockObject(DC_BRUSH));
        theme_draw_silver_button(dc, bounds, caption, font, theme, IsWindowEnabled(window) != FALSE,
                                 (state & BST_PUSHED) != 0, type == BS_DEFPUSHBUTTON, false,
                                 GetFocus() == window, GetDpiForWindow(window));
        EndPaint(window, &ps);
        return 0;
    }
    LRESULT result = DefSubclassProc(window, message, wp, lp);
    switch (message) {
    case BM_SETSTATE: case BM_SETSTYLE: case WM_ENABLE: case WM_SETFOCUS: case WM_KILLFOCUS:
    case WM_SETTEXT: case WM_UPDATEUISTATE:
        InvalidateRect(window, NULL, FALSE);
        break;
    }
    return result;
}

static BOOL CALLBACK theme_dialog_child(HWND child, LPARAM theme)
{
    wchar_t cls[16];
    LONG type = GetWindowLongW(child, GWL_STYLE) & BS_TYPEMASK;
    if (!GetClassNameW(child, cls, _countof(cls))) return TRUE;
    if ((type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON) && !_wcsicmp(cls, WC_BUTTONW))
        SetWindowSubclass(child, dialog_button_proc, 1, (DWORD_PTR)theme);
    else if (!_wcsicmp(cls, WC_EDITW))
        theme_style_edit(child, (const Theme *)theme, true);
    return TRUE;
}

void theme_apply_dialog(HWND dialog, const Theme *theme)
{
    theme_apply_title_bar(dialog, theme);
    EnumChildWindows(dialog, theme_dialog_child, (LPARAM)theme);
}

HBRUSH theme_control_brush(const Theme *theme, const ThemeBrushes *brushes,
                           UINT message, HDC dc, HWND control, bool panel_surface)
{
    if (theme->high_contrast) return NULL;

    HBRUSH surface = panel_surface ? brushes->panel : brushes->window;
    if (message == WM_CTLCOLORDLG) return surface;

    bool field = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX;
    bool readonly_edit = false;
    if (message == WM_CTLCOLORSTATIC) {
        wchar_t class_name[16];
        if (GetClassNameW(control, class_name, _countof(class_name)) && !_wcsicmp(class_name, L"Edit")) {
            if (!IsWindowEnabled(control)) return NULL;
            field = true;
            readonly_edit = (GetWindowLongW(control, GWL_STYLE) & ES_READONLY) != 0;
        }
    } else if (!field) {
        return NULL;
    }

    HBRUSH background = readonly_edit ? brushes->indicator : (field ? brushes->control : surface);
    COLORREF bk_color = readonly_edit ? theme->indicator_bg
                                      : (field ? theme->control_bg : (panel_surface ? theme->panel_bg : theme->window_bg));
    if (!background) return NULL;
    SetTextColor(dc, IsWindowEnabled(control) ? theme->text : theme->disabled_text);
    SetBkColor(dc, bk_color);
    SetBkMode(dc, field ? OPAQUE : TRANSPARENT);
    return background;
}

static COLOR16 ch16(BYTE value)
{
    return (COLOR16)(((COLOR16)value) << 8);
}

void theme_fill_gradient_v(HDC dc, RECT rc, COLORREF top_color, COLORREF bottom_color)
{
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (top_color == bottom_color) {
        SetDCBrushColor(dc, top_color);
        FillRect(dc, &rc, GetStockObject(DC_BRUSH));
        return;
    }
    TRIVERTEX verts[2] = {
        {rc.left, rc.top, ch16(GetRValue(top_color)), ch16(GetGValue(top_color)), ch16(GetBValue(top_color)), 0},
        {rc.right, rc.bottom, ch16(GetRValue(bottom_color)), ch16(GetGValue(bottom_color)), ch16(GetBValue(bottom_color)), 0}
    };
    GRADIENT_RECT mesh = {0, 1};
    if (!GradientFill(dc, verts, 2, &mesh, 1, GRADIENT_FILL_RECT_V)) {
        SetDCBrushColor(dc, top_color);
        FillRect(dc, &rc, GetStockObject(DC_BRUSH));
    }
}

static void draw_line(HDC dc, int x1, int y1, int x2, int y2)
{
    MoveToEx(dc, x1, y1, NULL);
    LineTo(dc, x2, y2);
}

static int clip_round_rect(HDC dc, RECT rc, int corner)
{
    HRGN region = CreateRoundRectRgn(rc.left, rc.top, rc.right, rc.bottom, corner, corner);
    if (!region) return 0;
    int saved = SaveDC(dc);
    if (saved) ExtSelectClipRgn(dc, region, RGN_AND);
    DeleteObject(region);
    return saved;
}

void theme_draw_panel_frame(HDC dc, RECT rc, const Theme *theme, bool raised, UINT dpi)
{
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (theme->high_contrast) {
        SetDCBrushColor(dc, theme->panel_bg);
        FillRect(dc, &rc, GetStockObject(DC_BRUSH));
        HPEN pen = CreatePen(PS_SOLID, 1, theme->border);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, rc.left, rc.top, rc.right, rc.bottom);
        SelectObject(dc, old_brush);
        SelectObject(dc, old_pen);
        DeleteObject(pen);
        return;
    }
    int corner = corner_size(rc, PANEL_CORNER_DIP, dpi);
    int saved = clip_round_rect(dc, rc, corner);
    theme_fill_gradient_v(dc, rc, raised ? HEX(0xEBEEF3) : theme->group_bg,
                          raised ? theme->panel_bg : HEX(0xDCE1E9));
    if (saved) RestoreDC(dc, saved);
    HPEN border = CreatePen(PS_SOLID, 1, theme->border);
    HPEN light = CreatePen(PS_SOLID, 1, raised ? theme->bevel_light : theme->bevel_dark);
    HPEN dark = CreatePen(PS_SOLID, 1, raised ? theme->bevel_dark : theme->bevel_light);
    HGDIOBJ old_pen = SelectObject(dc, border);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, corner, corner);
    int inset = max(2, corner / 2);
    if (rc.right - rc.left > 2 * inset && rc.bottom - rc.top > 2 * inset) {
        SelectObject(dc, light);
        draw_line(dc, rc.left + 1, rc.bottom - inset, rc.left + 1, rc.top + inset);
        draw_line(dc, rc.left + inset, rc.top + 1, rc.right - inset, rc.top + 1);
        SelectObject(dc, dark);
        draw_line(dc, rc.left + inset, rc.bottom - 2, rc.right - inset, rc.bottom - 2);
        draw_line(dc, rc.right - 2, rc.top + inset, rc.right - 2, rc.bottom - inset);
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(dark);
    DeleteObject(light);
    DeleteObject(border);
}

void theme_draw_sunken_box(HDC dc, RECT rc, COLORREF fill, const Theme *theme, UINT dpi)
{
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    SetDCBrushColor(dc, fill);
    if (!theme->high_contrast) {
        int corner = corner_size(rc, CONTROL_CORNER_DIP, dpi);
        SetDCPenColor(dc, theme->border);
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        HGDIOBJ old_pen = SelectObject(dc, GetStockObject(DC_PEN));
        RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, corner, corner);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        return;
    }
    FillRect(dc, &rc, GetStockObject(DC_BRUSH));
    HPEN outer_tl = CreatePen(PS_SOLID, 1, theme->border);
    HPEN outer_br = CreatePen(PS_SOLID, 1, theme->bevel_light);
    HGDIOBJ old = SelectObject(dc, outer_tl);
    draw_line(dc, rc.left, rc.bottom - 1, rc.left, rc.top);
    draw_line(dc, rc.left, rc.top, rc.right - 1, rc.top);
    SelectObject(dc, outer_br);
    draw_line(dc, rc.left, rc.bottom - 1, rc.right, rc.bottom - 1);
    draw_line(dc, rc.right - 1, rc.top, rc.right - 1, rc.bottom);
    SelectObject(dc, old);
    DeleteObject(outer_br);
    DeleteObject(outer_tl);
}

void theme_draw_silver_button(HDC dc, RECT rc, const wchar_t *caption, HFONT font,
                              const Theme *theme, bool enabled, bool pressed,
                              bool active, bool stop_style, bool focused, UINT dpi)
{
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    if (theme->high_contrast) {
        COLORREF fill = (active || pressed) ? theme->accent : theme->control_bg;
        COLORREF fg = (active || pressed) ? theme->accent_text : (enabled ? theme->text : theme->disabled_text);
        SetDCBrushColor(dc, fill);
        FillRect(dc, &rc, GetStockObject(DC_BRUSH));
        HPEN pen = CreatePen(PS_SOLID, focused ? 2 : 1, theme->border);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, rc.left, rc.top, rc.right, rc.bottom);
        SelectObject(dc, old_brush);
        SelectObject(dc, old_pen);
        DeleteObject(pen);
        HGDIOBJ old_font = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, fg);
        DrawTextW(dc, caption, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old_font);
        return;
    }

    /* Authentic LabVIEW Silver two-band metallic gradient button. */
    COLORREF t1, t2, b1, b2, frame_color = theme->border, text_color = theme->text;
    if (!enabled) {
        t1 = HEX(0xE8ECF1);
        t2 = HEX(0xDFE4EB);
        b1 = HEX(0xD9DFE8);
        b2 = HEX(0xD2D9E3);
        frame_color = HEX(0x9BA4B2);
        text_color = theme->disabled_text;
    } else if (pressed) {
        t1 = HEX(0xBCC5D2);
        t2 = HEX(0xC9D1DC);
        b1 = HEX(0xD2D9E3);
        b2 = HEX(0xDFE5ED);
        frame_color = HEX(0x5A6472);
    } else if (active && stop_style) {
        t1 = HEX(0xFCE8E8);
        t2 = HEX(0xF6D0D0);
        b1 = HEX(0xEEBABA);
        b2 = HEX(0xE4A4A4);
        frame_color = theme->danger;
        text_color = HEX(0x8C1014);
    } else if (active) {
        t1 = HEX(0xE3F0FD);
        t2 = HEX(0xC6E0FA);
        b1 = HEX(0xAED2F6);
        b2 = HEX(0x96C3F0);
        frame_color = theme->accent;
        text_color = HEX(0x0B386E);
    } else {
        t1 = HEX(0xFAFBFD);
        t2 = HEX(0xE6EAF0);
        b1 = HEX(0xD6DCE5);
        b2 = HEX(0xC5CDD8);
        if (stop_style) text_color = theme->danger;
    }
    if (focused && enabled) frame_color = theme->focus;

    LONG mid = rc.top + (rc.bottom - rc.top) / 2;
    RECT upper = {rc.left + 1, rc.top + 1, rc.right - 1, mid};
    RECT lower = {rc.left + 1, mid, rc.right - 1, rc.bottom - 1};
    int corner = corner_size(rc, CONTROL_CORNER_DIP, dpi);
    int saved = clip_round_rect(dc, rc, corner);
    theme_fill_gradient_v(dc, upper, t1, t2);
    theme_fill_gradient_v(dc, lower, b1, b2);
    if (saved) RestoreDC(dc, saved);

    HPEN outer = CreatePen(PS_SOLID, 1, frame_color);
    HPEN highlight = CreatePen(PS_SOLID, 1, pressed ? HEX(0xA6B0BE) : HEX(0xFFFFFF));
    HPEN shadow = CreatePen(PS_SOLID, 1, pressed ? HEX(0xE6EBF2) : HEX(0xA7B1BF));
    HGDIOBJ old_pen = SelectObject(dc, outer);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, corner, corner);
    int inset = max(2, corner / 2);
    if (rc.right - rc.left > 2 * inset && rc.bottom - rc.top > 2 * inset) {
        SelectObject(dc, highlight);
        draw_line(dc, rc.left + inset, rc.top + 1, rc.right - inset, rc.top + 1);
        draw_line(dc, rc.left + 1, rc.top + inset, rc.left + 1, rc.bottom - inset);
        SelectObject(dc, shadow);
        draw_line(dc, rc.left + inset, rc.bottom - 2, rc.right - inset, rc.bottom - 2);
        draw_line(dc, rc.right - 2, rc.top + inset, rc.right - 2, rc.bottom - inset);
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(shadow);
    DeleteObject(highlight);
    DeleteObject(outer);

    RECT label_rc = rc;
    if (pressed && enabled) OffsetRect(&label_rc, 0, 1);
    HGDIOBJ old_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text_color);
    DrawTextW(dc, caption, -1, &label_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old_font);

    if (focused && enabled) {
        RECT focus_rc = rc;
        InflateRect(&focus_rc, -3, -3);
        DrawFocusRect(dc, &focus_rc);
    }
}

void theme_draw_led(HDC dc, RECT rc, const Theme *theme, LedState state)
{
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int d = w < h ? w : h;
    if (d < 6) return;
    int cx = rc.left + w / 2, cy = rc.top + h / 2;
    RECT bezel = {cx - d / 2, cy - d / 2, cx - d / 2 + d, cy - d / 2 + d};

    COLORREF rim_fill = HEX(0x9FA8B5);
    COLORREF lamp_edge, lamp_core, lamp_spec;
    switch (state) {
    case LED_OK:
        lamp_edge = HEX(0x137A2E);
        lamp_core = HEX(0x3EE668);
        lamp_spec = HEX(0xDCFFE4);
        break;
    case LED_STANDBY:
        lamp_edge = HEX(0xB46908);
        lamp_core = HEX(0xFFCA3A);
        lamp_spec = HEX(0xFFF5D6);
        break;
    case LED_ERROR:
        lamp_edge = HEX(0x9E191E);
        lamp_core = HEX(0xFF5A5F);
        lamp_spec = HEX(0xFFE0E2);
        break;
    default:
        lamp_edge = HEX(0x4F5763);
        lamp_core = HEX(0x7C8594);
        lamp_spec = HEX(0xB8C0CC);
        break;
    }
    if (theme->high_contrast) {
        lamp_core = state == LED_OFF ? theme->panel_bg : theme->accent;
        lamp_edge = theme->border;
        lamp_spec = lamp_core;
    }

    HPEN rim_pen = CreatePen(PS_SOLID, 1, theme->border);
    HBRUSH rim_brush = CreateSolidBrush(rim_fill);
    HGDIOBJ old_pen = SelectObject(dc, rim_pen);
    HGDIOBJ old_brush = SelectObject(dc, rim_brush);
    Ellipse(dc, bezel.left, bezel.top, bezel.right, bezel.bottom);

    RECT inner = bezel;
    int inset = d >= 18 ? 2 : 1;
    InflateRect(&inner, -inset, -inset);
    HPEN edge_pen = CreatePen(PS_SOLID, 1, lamp_edge);
    HBRUSH core_brush = CreateSolidBrush(lamp_core);
    SelectObject(dc, edge_pen);
    SelectObject(dc, core_brush);
    Ellipse(dc, inner.left, inner.top, inner.right, inner.bottom);

    if (d >= 12 && !theme->high_contrast) {
        int sw = d / 4 > 2 ? d / 4 : 3;
        RECT spec = {inner.left + d / 5, inner.top + d / 6, inner.left + d / 5 + sw, inner.top + d / 6 + sw};
        HPEN spec_pen = CreatePen(PS_SOLID, 1, lamp_spec);
        HBRUSH spec_brush = CreateSolidBrush(lamp_spec);
        SelectObject(dc, spec_pen);
        SelectObject(dc, spec_brush);
        Ellipse(dc, spec.left, spec.top, spec.right, spec.bottom);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        DeleteObject(spec_brush);
        DeleteObject(spec_pen);
    } else {
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
    }
    DeleteObject(core_brush);
    DeleteObject(edge_pen);
    DeleteObject(rim_brush);
    DeleteObject(rim_pen);
}

void theme_draw_vertical_slider(HDC dc, RECT rc, double value_ms, double min_ms, double max_ms,
                                HFONT font, const Theme *theme, bool enabled, UINT dpi)
{
    if (rc.right <= rc.left || rc.bottom <= rc.top || max_ms <= min_ms) return;
    int pad_y = 7;
    int top = rc.top + pad_y;
    int bottom = rc.bottom - pad_y;
    if (bottom <= top + 8) return;

    int bar_w = 13;
    RECT housing = {rc.left + 2, top, rc.left + 2 + bar_w, bottom};
    theme_draw_sunken_box(dc, housing, theme->control_bg, theme, dpi);

    double clamped = fmin(fmax(value_ms, min_ms), max_ms);
    double ratio = (clamped - min_ms) / (max_ms - min_ms);
    int fill_top = bottom - 2 - (int)lround(ratio * (double)(bottom - top - 4));
    RECT liquid = {housing.left + 2, fill_top, housing.right - 2, bottom - 2};
    if (liquid.bottom > liquid.top) {
        COLORREF top_c = enabled ? HEX(0x2F88EE) : HEX(0x8EA2BC);
        COLORREF bot_c = enabled ? HEX(0x125BB5) : HEX(0x7589A3);
        if (theme->high_contrast) top_c = bot_c = enabled ? theme->accent : theme->disabled_text;
        theme_fill_gradient_v(dc, liquid, top_c, bot_c);
    }

    /* Metallic thumb marker across the track. */
    int thumb_y = bottom - (int)lround(ratio * (double)(bottom - top));
    RECT thumb = {housing.left - 2, thumb_y - 4, housing.right + 3, thumb_y + 4};
    theme_draw_panel_frame(dc, thumb, theme, true, dpi);

    /* Right-hand scale ticks: 1, 10, 20, ..., 100 matching LabVIEW reference photo. */
    HGDIOBJ old_font = SelectObject(dc, font);
    HPEN tick_pen = CreatePen(PS_SOLID, 1, theme->border);
    HGDIOBJ old_pen = SelectObject(dc, tick_pen);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, enabled ? theme->text : theme->disabled_text);

    static const int major_ticks[] = {1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
    int span_px = bottom - top;
    TEXTMETRICW metrics = {0};
    GetTextMetricsW(dc, &metrics);
    int half_text = max(6, (int)metrics.tmHeight / 2);
    int step_stride = span_px < 22 * half_text ? 2 : 1;
    for (int i = 0; i < (int)_countof(major_ticks); ++i) {
        double tv = (double)major_ticks[i];
        if (tv < min_ms || tv > max_ms) continue;
        int y = bottom - (int)lround((tv - min_ms) / (max_ms - min_ms) * (double)span_px);
        int tick_len = (i == 0 || major_ticks[i] % 20 == 0) ? 6 : 4;
        draw_line(dc, housing.right + 2, y, housing.right + 2 + tick_len, y);
        if (step_stride == 2 && i != 0 && (major_ticks[i] % 20) != 0) continue;
        wchar_t label[16];
        swprintf_s(label, _countof(label), L"%d", major_ticks[i]);
        RECT tr = {housing.right + 10, y - half_text, rc.right, y + half_text + 1};
        DrawTextW(dc, label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    SelectObject(dc, old_pen);
    SelectObject(dc, old_font);
    DeleteObject(tick_pen);
}
