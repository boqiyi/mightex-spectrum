#ifndef CCD_ANALYSIS_H
#define CCD_ANALYSIS_H

#include "calibration.h"

enum {
    ANALYSIS_DEFAULT_THRESHOLD = 350,
    ANALYSIS_MAX_PEAKS = 24,
    HG_STANDARD_COUNT = 6,
    HG_AVERAGE_FRAMES = 100
};

/* Standard mercury lamp emission wavelengths matching the LabVIEW reference table. */
extern const double hg_standard_wavelengths[HG_STANDARD_COUNT];
extern const int hg_preset_pixels[HG_STANDARD_COUNT];

typedef struct {
    bool has_frame;
    bool illuminated;
    bool saturated_peak;
    bool calibrated;
    bool has_fwhm;
    bool has_resolving_power;
    uint16_t baseline;
    uint16_t peak_raw;
    double net_peak;
    int peak_pixel;           /* 1-based sample index (1..3648). */
    double peak_center_px;    /* 1-based sub-pixel center. */
    double peak_nm;           /* Wavelength at peak_center_px when calibrated. */
    double fwhm_px;           /* Sub-pixel FWHM in pixels. */
    double fwhm_nm;           /* FWHM in nanometers when calibrated. */
    double resolving_power_r; /* Spectral resolving power R = lambda / delta_lambda. */
} RealtimeReading;

typedef struct {
    int pixel;                /* 1-based integer pixel (1..3648). */
    double subpixel;          /* 1-based parabolic sub-pixel center. */
    double prominence;        /* Local prominence above baseline/valleys. */
    uint16_t raw;
} DetectedPeak;

typedef struct {
    bool single_target_mode;
    int matched_count;
    int anchor_pixel;         /* 1-based pixel used in single-target mode. */
    double anchor_center_px;  /* 1-based sub-pixel center aligned to the target. */
    double target_nm;
    int row_pixels[HG_STANDARD_COUNT]; /* Matched 1-based pixel per input row (0 if unmatched). */
    LinearFit fit;
} HgCalResult;

typedef struct {
    uint32_t sum[CCD_POINTS];
    uint64_t generation;
    int count, exposure_us;
} HgAverage;

typedef enum { HG_FRAME_IGNORED, HG_FRAME_SATURATED, HG_FRAME_ACCEPTED } HgFrameStatus;

/* Initialize generation to the frame already present when calibration starts. */
HgFrameStatus analysis_hg_add_frame(HgAverage *average, const CameraView *frame);
void analysis_hg_mean(const HgAverage *average, uint16_t samples[CCD_POINTS]);

/* Computes dark baseline, illumination state, sub-pixel peak/FWHM, and resolving power R. */
void analysis_measure(const uint16_t samples[CCD_POINTS], bool has_frame,
                      const Calibration *cal, bool cal_matched,
                      int light_threshold, RealtimeReading *out);

/* Extracts prominent spectral peaks sorted by 1-based pixel ascending. */
int analysis_find_peaks(const uint16_t samples[CCD_POINTS], int light_threshold,
                        DetectedPeak *peaks, int max_peaks);

/* Automatically calibrates wavelength mapping from an illuminated mercury lamp frame.
   - If single_target_nm > 0 and finite: aligns the strongest peak directly to single_target_nm.
   - Otherwise: matches detected Hg spectral peaks against ref_wavelengths[0..ref_count-1]
     and performs linear least-squares regression. */
bool analysis_hg_auto_calibrate(const uint16_t samples[CCD_POINTS], int light_threshold,
                                const double *ref_wavelengths, int ref_count,
                                double single_target_nm, const Calibration *current_cal,
                                const wchar_t *model, const wchar_t *serial,
                                Calibration *out_cal, HgCalResult *result,
                                const wchar_t **error);

#endif
