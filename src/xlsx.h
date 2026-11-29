#ifndef SPECTRUM_XLSX_H
#define SPECTRUM_XLSX_H
#include "calibration.h"

typedef struct SpectrumWorkbook SpectrumWorkbook;
/* Creates a new staging file exclusively. A NULL result leaves no file owned
   by the caller. Pass NULL for a workbook without a matched calibration. */
SpectrumWorkbook *xlsx_open(const wchar_t *path, const Calibration *cal);
bool xlsx_frame(SpectrumWorkbook *book, const CameraView *frame, const char *timestamp);
bool xlsx_close(SpectrumWorkbook *book);
#endif
