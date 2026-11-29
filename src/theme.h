#ifndef CCD_THEME_H
#define CCD_THEME_H

#include <stdbool.h>
#include <windows.h>

typedef enum {
    LED_OFF = 0,
    LED_OK = 1,
    LED_STANDBY = 2,
    LED_ERROR = 3
} LedState;

/* LabVIEW Silver Series theme (global single workbench visual style). */
typedef struct Theme {
    bool dark, high_contrast;
    COLORREF window_bg, panel_bg, group_bg, control_bg, indicator_bg;
    COLORREF bevel_light, bevel_dark, border, splitter;
    COLORREF text, muted_text, disabled_text, accent, accent_text, focus;
    COLORREF success, warning, danger;
    COLORREF plot_bg, plot_grid, plot_grid_minor, plot_axis, plot_text, plot_canvas_text;
    COLORREF plot_trace, plot_cursor_a, plot_cursor_b, plot_cursor_handle, plot_hover;
    COLORREF plot_saturation, plot_selection, plot_overlay_bg;
} Theme;

typedef struct {
    HBRUSH window, panel, group, control, indicator;
} ThemeBrushes;

/* Resolves the LabVIEW Silver theme (or OS High Contrast when enabled). */
void theme_resolve(Theme *theme);

/* Start with zeroed handles. Update leaves the old brushes intact on failure. */
bool theme_brushes_update(ThemeBrushes *brushes, const Theme *theme);
void theme_brushes_destroy(ThemeBrushes *brushes);

/* Uses documented DWM attributes and leaves title-bar geometry/input native. */
void theme_apply_title_bar(HWND window, const Theme *theme);
void theme_apply_dialog(HWND dialog, const Theme *theme);
void theme_style_edit(HWND edit, const Theme *theme, bool dialog);

/* Call from each parent that receives WM_CTLCOLOR*. */
HBRUSH theme_control_brush(const Theme *theme, const ThemeBrushes *brushes,
                           UINT message, HDC dc, HWND control, bool panel_surface);

/* LabVIEW Silver GDI surface and control primitives. */
void theme_fill_gradient_v(HDC dc, RECT rc, COLORREF top_color, COLORREF bottom_color);
void theme_draw_panel_frame(HDC dc, RECT rc, const Theme *theme, bool raised, UINT dpi);
void theme_draw_sunken_box(HDC dc, RECT rc, COLORREF fill, const Theme *theme, UINT dpi);
void theme_draw_silver_button(HDC dc, RECT rc, const wchar_t *caption, HFONT font,
                              const Theme *theme, bool enabled, bool pressed,
                              bool active, bool stop_style, bool focused, UINT dpi);
void theme_draw_led(HDC dc, RECT rc, const Theme *theme, LedState state);
void theme_draw_vertical_slider(HDC dc, RECT rc, double value_ms, double min_ms, double max_ms,
                                HFONT font, const Theme *theme, bool enabled, UINT dpi);

#endif
