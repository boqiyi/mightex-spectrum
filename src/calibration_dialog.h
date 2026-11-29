#ifndef CCD_CALIBRATION_DIALOG_H
#define CCD_CALIBRATION_DIALOG_H

#include "calibration.h"

typedef struct Theme Theme;

/* Cursor pixels are zero-based. Use -1 when the corresponding A/B role is unavailable. */
INT_PTR calibration_edit(HINSTANCE instance, HWND parent, const Calibration *current,
                         const wchar_t *model, const wchar_t *serial, const int cursor[2],
                         const wchar_t *optics, const Theme *theme,
                         bool (*apply)(const Calibration *, const wchar_t **));

#endif
