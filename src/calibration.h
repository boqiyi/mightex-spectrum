#ifndef CCD_CALIBRATION_H
#define CCD_CALIBRATION_H

#include "camera.h"

enum { CAL_MAX_REFERENCES = 64 };

typedef struct {
    int pixel;  /* Instrument numbering, 1 through CCD_POINTS. */
    double wavelength;
} ReferencePoint;

typedef struct {
    double slope, intercept, r_squared, r;
} LinearFit;

typedef enum {
    CAL_LOCAL, CAL_PRESET, CAL_FIT, CAL_LINEAR, CAL_IMPORT, CAL_ROLLBACK, CAL_TEMPORARY, CAL_AUTO_HG
} CalSource;

typedef struct {
    wchar_t model[32];
    wchar_t serial[32];
    double nm[CCD_POINTS];  /* Sample and public CSV index, 0 through CCD_POINTS - 1. */
    ReferencePoint reference[CAL_MAX_REFERENCES];
    int count;
    bool valid;
    CalSource source;
    wchar_t last_import[1024];
} Calibration;

typedef enum { PROFILE_MISSING, PROFILE_LOADED, PROFILE_INVALID } ProfileStatus;

bool parse_number(const wchar_t *text, double *value);
bool parse_exposure(const wchar_t *text, int *us);
bool calibration_read(const wchar_t *path, Calibration *out, const wchar_t **error);
bool calibration_write(const wchar_t *path, const Calibration *cal, const wchar_t **error);
bool calibration_linear(Calibration *out, const wchar_t *model, const wchar_t *serial,
                        const wchar_t *first_nm, const wchar_t *step, const wchar_t **error);
/* Pass NULL for out to compute and validate the fit without filling a wavelength table. */
bool calibration_fit(Calibration *out, LinearFit *fit, const wchar_t *model, const wchar_t *serial,
                     const ReferencePoint *points, int count, const wchar_t **error);
bool calibration_align_target(Calibration *out, LinearFit *fit, const Calibration *base,
                              const wchar_t *model, const wchar_t *serial,
                              double peak_pixel_1based, double target_nm, const wchar_t **error);
bool calibration_matches(const Calibration *cal, const wchar_t *model, const wchar_t *serial);
bool calibration_preset(Calibration *out, const wchar_t *model, const wchar_t *serial);
bool calibration_profile_save(const Calibration *cal, const wchar_t **error);
ProfileStatus calibration_profile_load(Calibration *out, const wchar_t *model, const wchar_t *serial);
bool calibration_quality(const Calibration *cal, LinearFit *quality, bool *has_r2);
const wchar_t *calibration_source(CalSource source);
typedef struct {
    wchar_t path[2300];
    FILETIME modified;
} CalibrationVersion;
size_t calibration_history(CalibrationVersion **out, const wchar_t *model, const wchar_t *serial);
bool calibration_version_read(const CalibrationVersion *version, Calibration *out, const wchar_t **error);
double calibration_at(const Calibration *cal, double pixel);
double calibration_pixel_at(const Calibration *cal, double wavelength, double left, double right);

#endif
