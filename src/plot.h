#ifndef CCD_PLOT_H
#define CCD_PLOT_H

#include "calibration.h"
#include "cursor.h"

typedef struct Theme Theme;

#define WM_PLOT_CHANGED (WM_APP + 12)
#define WM_PLOT_AXIS_EDIT (WM_APP + 14)

/* How measured samples are joined. None of the modes interpolates intensity. */
enum { PLOT_LINES, PLOT_STEPS, PLOT_POINTS };
enum { PLOT_MIN_SPAN_Y = 8 };  /* Smallest intensity span, in counts. */
typedef enum { PLOT_AXIS_NONE = 0, PLOT_AXIS_LEFT_MIN = 1, PLOT_AXIS_TARGET = 2, PLOT_AXIS_RIGHT_MAX = 3 } PlotAxisBox;

typedef struct {
    const CameraView *camera;
    const Calibration *calibration;
    const Theme *theme;
    CursorSet *cursors;
    CameraView *presented_camera;         /* Optional, App-owned UI-thread snapshots. */
    Calibration *presented_calibration;
    /* Timestamp of the last new trace paint, latency from camera publish, and inter-paint interval. */
    ULONGLONG painted_frame_tick_ms, paint_delay_ms, painted_interval_ms;
    uint64_t painted_generation, painted_frames, presentation_revision;
    bool wavelength;
    double target_wavelength;
    int fixed_ceiling;  /* Zero selects automatic scaling. */
    double left_pixel;
    double right_pixel;
    CursorId drag_cursor_id;
    bool panning;
    int last_pan;
    int last_pan_y;
    int trace_mode;
    bool y_manual;      /* True after the intensity axis is zoomed or panned. */
    double y_low, y_high;
    bool hover, tracking;
    POINT hover_pt;
    bool boxing;
    POINT box_from, box_to;
} Plot;

bool plot_register(HINSTANCE instance);
void plot_reset(Plot *plot);
void plot_scale(Plot *plot, double fraction, double anchor);
void plot_scale_y(Plot *plot, double fraction, double anchor);
void plot_zoom_to(Plot *plot, double left_pixel, double right_pixel, double y_low, double y_high);
void plot_y_range(const Plot *plot, double *low, double *high);
/* Missing IDs return NAN on read and false on move. */
double plot_cursor_x(const Plot *plot, CursorId id);
bool plot_set_cursor_x(Plot *plot, CursorId id, double x);
bool plot_step_cursor(Plot *plot, CursorId id, int step);
int plot_ceiling(const Plot *plot);
double plot_grid_step(double minimum);
bool plot_set_wavelength_span(Plot *plot, double left_x, double right_x);
RECT plot_axis_box_rect(HWND window, PlotAxisBox box);
PlotAxisBox plot_axis_hit_test(HWND window, POINT pt);

#endif
