#ifndef CCD_CAMERA_H
#define CCD_CAMERA_H

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

#define WM_CAMERA_UPDATED (WM_APP + 13)

enum {
    CCD_POINTS = 3648,
    CCD_EXPOSURE_MIN = 100,
    CCD_EXPOSURE_DEFAULT = 10000,
    CCD_EXPOSURE_MAX = 6500000
};

typedef enum {
    CAM_SEARCHING, CAM_OFFLINE, CAM_READY, CAM_WAITING, CAM_RUNNING, CAM_STOPPED, CAM_ERROR
} CameraState;

typedef enum { CAM_CONNECT, CAM_START, CAM_STOP, CAM_EXPOSURE, CAM_SELECT, CAM_START_RECORD } CameraCommand;

typedef struct {
    CameraState state;
    wchar_t detail[180];
    wchar_t model[32];
    wchar_t serial[32];
    int exposure_us;
    int frame_exposure_us;
    bool saturated, simulated;
    unsigned full_scale;
    FILETIME captured_at;
    uint64_t frame_count;
    uint64_t generation;
    uint64_t connection_epoch; /* Changes whenever the selected connection is cleared. */
    /* The session of the retained frame and its 1-based position in it. */
    uint64_t session_id, session_frame_count;
    uint64_t active_session_id; /* Zero during stopped or disconnected states. */
    /* Interrupt time in milliseconds; the first frame's interval is zero. */
    ULONGLONG frame_tick_ms, frame_interval_ms;
    int peak_pixel; /* Zero-based; ties go to the first pixel. */
    uint16_t peak_intensity;
    double mean_intensity;
    uint16_t samples[CCD_POINTS];
} CameraView;

enum { CAMERA_MAX_DEVICES = 32 };
typedef struct {
    int id;
    wchar_t model[32], serial[32];
} CameraDevice;
typedef struct {
    size_t count;
    CameraDevice items[CAMERA_MAX_DEVICES];
} CameraDevices;

/* Sinks run under the acquisition lock. They may copy data, but cannot
   perform file I/O or call the camera API. A false start refuses the session;
   the result of an end notification is ignored. */
typedef void (*CameraFrameSink)(const CameraView *);
/* (0, false, false) reports a failed start before any session was accepted. */
typedef bool (*CameraSessionSink)(uint64_t session, bool starting, bool record);
/* Install before camera_open. A non-NULL window must outlive acquisition. */
void camera_set_ui(HWND window, CameraSessionSink session_sink);
bool camera_open(const wchar_t *serial, CameraFrameSink sink);
void camera_devices(CameraDevices *devices);
bool camera_send(CameraCommand command, int value);
void camera_snapshot(CameraView *view);
/* Handle WM_CAMERA_UPDATED by copying the view and acknowledging the post. */
void camera_snapshot_ui(CameraView *view);
void camera_close(void);

#endif
