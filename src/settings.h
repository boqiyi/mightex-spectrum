#ifndef CCD_SETTINGS_H
#define CCD_SETTINGS_H

#include "layout.h"

typedef struct {
    LayoutWidths widths;
    double slit_um;
    double slit_focal_mm;
    double grating_lines;
    double image_focal_mm;
    int light_threshold;
    COLORREF trace_color;
} AppSettings;

AppSettings settings_defaults(void);

/* Missing or invalid keys use defaults. Legacy theme keys are ignored cleanly.
   Both operations resolve LOCALAPPDATA from the current process. */
void settings_load(AppSettings *settings);
bool settings_save(const AppSettings *settings);

#endif
