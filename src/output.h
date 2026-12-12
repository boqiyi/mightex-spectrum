#ifndef SPECTRUM_OUTPUT_H
#define SPECTRUM_OUTPUT_H
#include "calibration.h"

#define SPECTRUM_PATH 1024
typedef struct {
    CameraView frame;
    Calibration cal;
} Spectrum;

typedef enum { OUTPUT_IDLE, OUTPUT_ACTIVE, OUTPUT_FINISHING, OUTPUT_DONE, OUTPUT_FAILED } OutputState;
typedef struct {
    OutputState state;
    unsigned frames;       /* Frames written before finalization; retained on failure. */
    unsigned saved_frames; /* Frames in a complete workbook/CSV at path, including a retained staging file. */
    bool file_complete;
    DWORD error;
    wchar_t path[SPECTRUM_PATH];
    wchar_t reason[240];
    wchar_t detail[200];
} OutputStatus;
typedef struct {
    OutputStatus book, batch;
    unsigned live_errors;
    bool live_failed;
    bool writing; /* Includes queued and in-flight live exports after the camera stops. */
    DWORD live_error;
    wchar_t live_path[SPECTRUM_PATH];
} OutputView;

/* NULL places recordings beside the running executable. */
bool output_open(bool live, const wchar_t *recording_root);
void output_close(void);
/* Called under the camera lock before the first frame and after closing the
   session's frame gate. End every accepted nonzero start, including aborted
   starts. A selected recording may refuse a start. The (0, false, false)
   sentinel cancels only an active batch that has yet to bind to a session.
   It succeeds even if there is no such batch. */
bool output_camera_session(uint64_t session, bool starting, bool record);
void output_frame(const CameraView *frame);
void output_map(const Calibration *cal);
void output_live_rate(bool every_frame);
bool output_batch(const wchar_t *path, unsigned frames);
void output_stop(void);
void output_snapshot(OutputView *view);

bool spectrum_write(const wchar_t *path, const Spectrum *spectrum, double low, double high);
bool spectrum_write_xlsx(const wchar_t *path, const Spectrum *spectrum);
bool spectrum_read(const wchar_t *path, Spectrum *spectrum);
bool spectrum_compare(const wchar_t *path, const Spectrum *current, const Spectrum *reference, unsigned *rows);
bool spectrum_residuals(const wchar_t *path, const Calibration *cal);
bool output_parse_count(const wchar_t *text, unsigned *out);

#endif
