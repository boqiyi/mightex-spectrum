#include "camera.h"

#include <cfgmgr32.h>
#include <realtimeapiset.h>
#include <setupapi.h>
#include <dbt.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>

enum {
    WM_CAMERA_COMMAND = WM_APP + 53,
    WM_CAMERA_FAULT,
    CAM_HEARTBEAT = 1,
    GRAB_FOREVER = 0x8888
};

/* Layout and calling conventions are from the Mightex x64/x86 C++ SDK header. */
typedef struct {
    int camera_id;
    int exposure_ticks;
    int timestamp;
    int triggered;
    int trigger_count;
    int saturated;
    int optical_black;
} FrameProperties;

typedef void (__cdecl *FrameCallback)(int, int, int, FrameProperties *, unsigned char *);
typedef void (__cdecl *FaultCallback)(int);

typedef struct {
    HMODULE dll;
    int (__cdecl *init)(void);
    int (__cdecl *uninit)(void);
    int (__cdecl *identify)(int, char *, char *);
    int (__cdecl *add)(int);
    int (__cdecl *start_engine)(HWND);
    int (__cdecl *stop_engine)(void);
    int (__cdecl *mode)(int, int);
    int (__cdecl *exposure)(int, int, bool);
    int (__cdecl *frame_hook)(int, FrameCallback);
    int (__cdecl *fault_hook)(FaultCallback);
    int (__cdecl *grab)(int);
    int (__cdecl *stop_grab)(void);
} Sdk;

static const wchar_t usb_fault_detail[] = L"相机 USB 连接中断。重新插好设备后点击「重新连接」。";

static struct {
    SRWLOCK lock;
    CameraView view;
    HANDLE thread;
    HANDLE quit;
    HWND window;
    HWND ui_window;
    bool ui_pending;
    uint64_t usb_signature;
    ULONGLONG next_presence_check;
    bool initialized;
    bool engine;
    bool grab_requested;
    bool session_record;
    bool fault_hook_active;
    bool fault_pending;
    volatile LONG64 callback_epoch;
    int device;
    wchar_t preferred_serial[32];
    bool serial_requested;
    CameraDevices devices;
    CameraFrameSink sink;
    CameraSessionSink session_sink;
    uint64_t next_session;
    uint64_t active_session;
    ULONGLONG watchdog_tick;
    Sdk sdk;
} camera = { .lock = SRWLOCK_INIT };

static ULONGLONG monotonic_ms(void)
{
    ULONGLONG ticks;
    QueryInterruptTimePrecise(&ticks);
    return ticks / 10000;
}

static void notify_ui_locked(void)
{
    if (camera.ui_window && !camera.ui_pending)
        camera.ui_pending = PostMessageW(camera.ui_window, WM_CAMERA_UPDATED, 0, 0) != 0;
}

static void clear_view_locked(void);

static void change_state_locked(CameraState state, const wchar_t *detail)
{
    if (state == CAM_ERROR && (camera.view.serial[0] || camera.view.frame_count))
        clear_view_locked();
    camera.view.state = state;
    wcscpy_s(camera.view.detail, _countof(camera.view.detail), detail);
    notify_ui_locked();
}

static void change_state(CameraState state, const wchar_t *detail)
{
    AcquireSRWLockExclusive(&camera.lock);
    change_state_locked(state, detail);
    ReleaseSRWLockExclusive(&camera.lock);
}

static void show_sdk_error(const wchar_t *operation, int code)
{
    wchar_t detail[180];
    swprintf_s(detail, _countof(detail), L"%ls（SDK 返回 %d）", operation, code);
    change_state(CAM_ERROR, detail);
}

static bool load_sdk(void)
{
    if (camera.sdk.dll) return true;
    wchar_t dll_path[MAX_PATH * 4];
    DWORD length = GetModuleFileNameW(NULL, dll_path, _countof(dll_path));
    if (!length || length >= _countof(dll_path)) return false;
    wchar_t *name = wcsrchr(dll_path, L'\\');
    if (!name || wcscpy_s(name + 1, _countof(dll_path) - (size_t)(name + 1 - dll_path),
                         L"CCD_USBCamera_SDK.dll")) return false;

    Sdk sdk = {0};
    sdk.dll = LoadLibraryExW(dll_path, NULL,
                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!sdk.dll) return false;
#define BIND(member, symbol)                                                      \
    do {                                                                          \
        FARPROC address = GetProcAddress(sdk.dll, #symbol);                         \
        if (!address) { FreeLibrary(sdk.dll); return false; }                      \
        memcpy(&sdk.member, &address, sizeof(address));                            \
    } while (0)
    BIND(init, CCDUSB_InitDevice);
    BIND(uninit, CCDUSB_UnInitDevice);
    BIND(identify, CCDUSB_GetModuleNoSerialNo);
    BIND(add, CCDUSB_AddDeviceToWorkingSet);
    BIND(start_engine, CCDUSB_StartCameraEngine);
    BIND(stop_engine, CCDUSB_StopCameraEngine);
    BIND(mode, CCDUSB_SetCameraWorkMode);
    BIND(exposure, CCDUSB_SetExposureTime);
    BIND(frame_hook, CCDUSB_InstallFrameHooker);
    BIND(fault_hook, CCDUSB_InstallUSBDeviceHooker);
    BIND(grab, CCDUSB_StartFrameGrab);
    BIND(stop_grab, CCDUSB_StopFrameGrab);
#undef BIND
    camera.sdk = sdk;
    return true;
}

static void end_session_locked(void)
{
    uint64_t session = camera.active_session;
    if (!session) return;
    camera.active_session = 0;
    camera.view.active_session_id = 0;
    if (camera.session_sink)
        camera.session_sink(session, false, camera.session_record);
}

static bool release_device(bool report_grab_error)
{
    AcquireSRWLockExclusive(&camera.lock);
    end_session_locked();
    camera.fault_hook_active = false;
    camera.fault_pending = false;
    ReleaseSRWLockExclusive(&camera.lock);

    /* The SDK can run callbacks during teardown. Keep admission closed and
       let stop-engine and uninit retire the old engine outside the lock. */
    int grab_result = 1;
    if (camera.grab_requested) {
        camera.grab_requested = false;
        grab_result = camera.sdk.stop_grab();
    }
    if (camera.engine) {
        int result = camera.sdk.stop_engine();
        if (result != 1) {
            show_sdk_error(L"停止采集引擎失败，请重新连接", result);
            return false;
        }
        camera.engine = false;
    }
    if (camera.initialized) {
        camera.sdk.uninit();
        camera.initialized = false;
    }
    AcquireSRWLockExclusive(&camera.lock);
    camera.device = 0;
    InterlockedIncrement64(&camera.callback_epoch);
    ReleaseSRWLockExclusive(&camera.lock);
    if (report_grab_error && grab_result != 1) {
        show_sdk_error(L"停止取帧失败，请重新连接", grab_result);
        return false;
    }
    return true;
}

static bool check_pnp(uint64_t *signature, bool report)
{
    *signature = 0;
    HDEVINFO devices = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) {
        if (report) change_state(CAM_ERROR, L"无法查询 Windows USB 设备，请重试。");
        return false;
    }

    unsigned found = 0;
    unsigned working = 0;
    ULONG problem = 0;
    SP_DEVINFO_DATA node = { .cbSize = sizeof(node) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &node); ++i) {
        wchar_t id[MAX_DEVICE_ID_LEN];
        if (!SetupDiGetDeviceInstanceIdW(devices, &node, id, _countof(id), NULL) ||
            _wcsnicmp(id, L"USB\\VID_04B4&PID_0328\\", 22) != 0) continue;

        ++found;
        ULONG status = 0;
        if (CM_Get_DevNode_Status(&status, &problem, node.DevInst, 0) == CR_SUCCESS) {
            if ((status & DN_STARTED) && !(status & DN_HAS_PROBLEM)) {
                ++working;
                /* Combine instance IDs independent of enumeration order. */
                uint64_t hash = UINT64_C(14695981039346656037);
                for (const wchar_t *p = id; *p; ++p)
                    hash = (hash ^ (uint16_t)*p) * UINT64_C(1099511628211);
                *signature += hash;
            }
        }
    }
    SetupDiDestroyDeviceInfoList(devices);

    if (working || !report) return working != 0;
    if (found == 0) {
        change_state(CAM_OFFLINE, L"未发现光谱仪 USB 设备。接好设备后点击「重新连接」。");
    } else if (problem == CM_PROB_FAILED_INSTALL) {
        change_state(CAM_OFFLINE, L"已发现 USB-TCD1304-1。请先安装 Mightex Win11 驱动（代码 28）。");
    } else {
        wchar_t detail[180];
        swprintf_s(detail, _countof(detail), L"Windows 找到设备，但驱动未启动（设备问题码 %lu）。", problem);
        change_state(CAM_ERROR, detail);
    }
    return false;
}

static void trim_identity(char *text)
{
    char *start = text;
    while (*start == ' ' || *start == '\t') ++start;
    size_t length = strlen(start);
    while (length && (start[length - 1] == ' ' || start[length - 1] == '\t')) --length;
    memmove(text, start, length);
    text[length] = '\0';
}

static void clear_view_locked(void)
{
    ++camera.view.connection_epoch;
    camera.view.model[0] = 0;
    camera.view.serial[0] = 0;
    camera.view.frame_count = 0;
    camera.view.session_id = 0;
    camera.view.session_frame_count = 0;
    camera.view.frame_tick_ms = 0;
    camera.view.frame_interval_ms = 0;
    camera.devices.count = 0;
    camera.view.generation++;
}

static void invalidate_connection(CameraState state, const wchar_t *detail)
{
    AcquireSRWLockExclusive(&camera.lock);
    end_session_locked();
    clear_view_locked();
    change_state_locked(state, detail);
    ReleaseSRWLockExclusive(&camera.lock);
}

static void disconnect_device(CameraState state, const wchar_t *detail)
{
    invalidate_connection(state, detail);
    release_device(false);
}

static void connect_device(void)
{
    invalidate_connection(CAM_SEARCHING, L"正在读取相机型号和序列号…");
    if (!release_device(false)) return;
    if (!check_pnp(&camera.usb_signature, true)) return;
    if (!load_sdk()) {
        change_state(CAM_ERROR, L"无法载入 Mightex SDK。请检查程序旁的两个官方 DLL。");
        return;
    }

    int count = camera.sdk.init();
    camera.initialized = true;
    if (count < 1) {
        release_device(false);
        show_sdk_error(L"相机驱动已启动，但 SDK 未能打开相机。请关闭其他相机程序并重试", count);
        return;
    }
    CameraDevices devices = {0};
    const CameraDevice *selected = NULL;
    for (int i = 1; i <= count && devices.count < CAMERA_MAX_DEVICES; ++i) {
        char model[64] = {0}, serial[64] = {0};
        if (camera.sdk.identify(i, model, serial) != 1) continue;
        model[_countof(model) - 1] = serial[_countof(serial) - 1] = 0;
        trim_identity(model);
        trim_identity(serial);
        if (!serial[0] || (_stricmp(model, "TCN-1304-U") && _stricmp(model, "TCE-1304-U"))) continue;
        CameraDevice *item = &devices.items[devices.count++];
        item->id = i;
        swprintf_s(item->model, _countof(item->model), L"%.31hs", model);
        swprintf_s(item->serial, _countof(item->serial), L"%.31hs", serial);
        if (camera.preferred_serial[0] && !_wcsicmp(camera.preferred_serial, item->serial)) selected = item;
    }
    if (!selected && !camera.serial_requested && devices.count == 1) selected = &devices.items[0];

    AcquireSRWLockExclusive(&camera.lock);
    camera.devices = devices;
    if (selected) {
        camera.device = selected->id;
        wcscpy_s(camera.preferred_serial, _countof(camera.preferred_serial), selected->serial);
        wcscpy_s(camera.view.model, _countof(camera.view.model), selected->model);
        wcscpy_s(camera.view.serial, _countof(camera.view.serial), selected->serial);
    }
    if (!selected) {
        change_state_locked(devices.count ? CAM_OFFLINE : CAM_ERROR, devices.count
            ? L"请从设备列表选择要采集的光谱仪。"
            : L"SDK 未返回受支持的 1304 型号及序列号。");
    } else {
        change_state_locked(CAM_READY, L"相机已连接，可以开始采集。");
    }
    ReleaseSRWLockExclusive(&camera.lock);
}

static void publish_frame_locked(void)
{
    CameraView *view = &camera.view;
    ULONGLONG now = monotonic_ms();
    GetSystemTimePreciseAsFileTime(&view->captured_at);
    bool same_session = view->session_id == camera.active_session;
    view->frame_interval_ms = same_session ? now - view->frame_tick_ms : 0;
    view->frame_tick_ms = camera.watchdog_tick = now;
    view->session_frame_count = same_session ? view->session_frame_count + 1 : 1;
    view->session_id = camera.active_session;

    uint32_t sum = 0;
    view->full_scale = 0;
    view->peak_pixel = 0;
    view->peak_intensity = view->samples[0];
    for (int i = 0; i < CCD_POINTS; ++i) {
        uint16_t intensity = view->samples[i];
        sum += intensity;
        if (intensity == UINT16_MAX) ++view->full_scale;
        if (intensity > view->peak_intensity) {
            view->peak_intensity = intensity;
            view->peak_pixel = i;
        }
    }
    view->mean_intensity = (double)sum / CCD_POINTS;
    ++view->frame_count;
    ++view->generation;
    if (view->state == CAM_WAITING)
        change_state_locked(CAM_RUNNING, L"正在采集实时光谱。");
    if (camera.sink) camera.sink(view);
    notify_ui_locked();
}

static void __cdecl frame_received(int type, int row, int columns, FrameProperties *meta, unsigned char *data)
{
    LONG64 epoch = InterlockedCompareExchange64(&camera.callback_epoch, 0, 0);
    if (type != 0 || row != 1 || columns != CCD_POINTS || !meta || !data) return;
    AcquireSRWLockExclusive(&camera.lock);
    if (epoch == InterlockedCompareExchange64(&camera.callback_epoch, 0, 0) &&
        camera.active_session && !camera.fault_pending && meta->camera_id == camera.device) {
        /* The SDK callback already starts at the first active pixel. The polled
           API and the on-wire frame have different layouts. */
        memcpy(camera.view.samples, data, sizeof(camera.view.samples));
        /* The 1304 metadata counts 100 us ticks, unlike SetExposureTime. */
        camera.view.frame_exposure_us = meta->exposure_ticks >= 0 && meta->exposure_ticks <= 65535
            ? meta->exposure_ticks * 100 : 0;
        camera.view.saturated = meta->saturated != 0;
        publish_frame_locked();
    }
    ReleaseSRWLockExclusive(&camera.lock);
}

static void __cdecl device_fault(int type)
{
    (void)type;
    LONG64 epoch = InterlockedCompareExchange64(&camera.callback_epoch, 0, 0);
    AcquireSRWLockExclusive(&camera.lock);
    if (epoch == InterlockedCompareExchange64(&camera.callback_epoch, 0, 0) &&
        camera.fault_hook_active && !camera.fault_pending) {
        camera.fault_pending = true;
        PostMessageW(camera.window, WM_CAMERA_FAULT, 0, 0);
    }
    ReleaseSRWLockExclusive(&camera.lock);
}

static void cancel_failed_start_locked(void)
{
    if (!camera.active_session && camera.session_sink)
        camera.session_sink(0, false, false);
}

static void cancel_failed_start(void)
{
    AcquireSRWLockExclusive(&camera.lock);
    cancel_failed_start_locked();
    ReleaseSRWLockExclusive(&camera.lock);
}

static bool begin_session(int exposure, bool record)
{
    AcquireSRWLockExclusive(&camera.lock);
    bool started = false;
    if (camera.fault_pending) {
        cancel_failed_start_locked();
        change_state_locked(CAM_ERROR, usb_fault_detail);
    } else {
        uint64_t session = ++camera.next_session;
        if (camera.session_sink && !camera.session_sink(session, true, record)) {
            cancel_failed_start_locked();
            change_state_locked(CAM_STOPPED, record
                ? L"无法开始光谱录制，请检查输出状态后重试。"
                : L"无法开始采集会话，请检查输出状态后重试。");
        } else {
            camera.view.exposure_us = exposure;
            camera.watchdog_tick = monotonic_ms();
            camera.session_record = record;
            camera.active_session = session;
            camera.view.active_session_id = session;
            change_state_locked(CAM_WAITING, L"正在等待第一帧实测光谱…");
            started = true;
        }
    }
    ReleaseSRWLockExclusive(&camera.lock);
    return started;
}

static bool valid_exposure(LPARAM exposure)
{
    return exposure >= CCD_EXPOSURE_MIN && exposure <= CCD_EXPOSURE_MAX && exposure % 100 == 0;
}

static void start_acquisition(LPARAM argument, bool record)
{
    if (camera.active_session) return;
    if (!valid_exposure(argument)) {
        cancel_failed_start();
        return;
    }
    int exposure = (int)argument;
    if (!camera.device && camera.view.state == CAM_STOPPED)
        connect_device();
    if (!camera.device || camera.view.state != CAM_READY) {
        cancel_failed_start();
        return;
    }
    int result = camera.sdk.add(camera.device);
    const wchar_t *operation = L"无法将相机加入采集";
    if (result == 1) {
        operation = L"无法启动相机采集引擎";
        result = camera.sdk.start_engine(camera.window);
        camera.engine = result == 1;
    }
    if (result == 1) {
        operation = L"无法切换到实时采集模式";
        result = camera.sdk.mode(camera.device, 0);
    }
    if (result == 1) {
        operation = L"相机拒绝曝光设置";
        result = camera.sdk.exposure(camera.device, exposure, false);
    }
    if (result == 1) {
        operation = L"无法注册采集回调";
        result = camera.sdk.frame_hook(0, frame_received);
    }
    if (result == 1) {
        operation = L"无法注册 USB 状态回调";
        AcquireSRWLockExclusive(&camera.lock);
        camera.fault_hook_active = true;
        ReleaseSRWLockExclusive(&camera.lock);
        result = camera.sdk.fault_hook(device_fault);
    }
    if (result != 1) {
        if (release_device(false)) show_sdk_error(operation, result);
        cancel_failed_start();
        return;
    }
    if (!begin_session(exposure, record)) {
        release_device(false);
        return;
    }
    camera.grab_requested = true;
    result = camera.sdk.grab(GRAB_FOREVER);
    if (result != 1 && release_device(false))
        show_sdk_error(L"相机无法开始取帧", result);
}

static void stop_acquisition(void)
{
    if (camera.active_session && release_device(true))
        change_state(CAM_STOPPED, L"采集已停止，保留最后一帧。");
}

static void set_exposure(int exposure)
{
    if (camera.active_session) {
        int result = camera.sdk.exposure(camera.device, exposure, false);
        if (result != 1) {
            wchar_t detail[120];
            swprintf_s(detail, _countof(detail), L"曝光设置未生效（SDK 返回 %d），继续采集。", result);
            AcquireSRWLockExclusive(&camera.lock);
            change_state_locked(camera.view.state, detail);
            ReleaseSRWLockExclusive(&camera.lock);
            return;
        }
    }
    AcquireSRWLockExclusive(&camera.lock);
    camera.view.exposure_us = exposure;
    if (camera.active_session) {
        camera.watchdog_tick = monotonic_ms();
        wcscpy_s(camera.view.detail, _countof(camera.view.detail), camera.view.state == CAM_WAITING
            ? L"正在等待有效光谱帧…" : L"已应用曝光设置，实际曝光见帧读数。");
    }
    notify_ui_locked();
    ReleaseSRWLockExclusive(&camera.lock);
}

static bool handle_device_fault(void)
{
    AcquireSRWLockShared(&camera.lock);
    bool faulted = camera.fault_pending;
    ReleaseSRWLockShared(&camera.lock);
    if (faulted) disconnect_device(CAM_ERROR, usb_fault_detail);
    return faulted;
}

static void check_presence(void)
{
    AcquireSRWLockShared(&camera.lock);
    CameraState state = camera.view.state;
    bool selected = camera.view.serial[0] != 0;
    ReleaseSRWLockShared(&camera.lock);
    if (!selected || state == CAM_ERROR || state == CAM_OFFLINE || state == CAM_SEARCHING) return;

    uint64_t signature;
    if (!check_pnp(&signature, false) || signature != camera.usb_signature)
        disconnect_device(CAM_OFFLINE, usb_fault_detail);
}

static void heartbeat(void)
{
    if (handle_device_fault()) return;
    ULONGLONG now = monotonic_ms();
    if (now >= camera.next_presence_check) {
        camera.next_presence_check = now + 1000;
        check_presence();
    }
    if (!camera.active_session) return;
    AcquireSRWLockExclusive(&camera.lock);
    ULONGLONG timeout = 3000 + 3 * (ULONGLONG)(camera.view.exposure_us / 1000);
    bool timed_out = !camera.fault_pending && monotonic_ms() - camera.watchdog_tick > timeout;
    if (timed_out) end_session_locked();
    ReleaseSRWLockExclusive(&camera.lock);
    if (timed_out)
        disconnect_device(CAM_ERROR, L"有效光谱帧读取超时。请检查 USB 连接后重新连接。");
}

static LRESULT CALLBACK camera_window(HWND window, UINT message, WPARAM cmd, LPARAM argument)
{
    switch (message) {
    case WM_CAMERA_COMMAND:
        if (cmd == CAM_CONNECT) connect_device();
        else if (cmd == CAM_STOP) stop_acquisition();
        else if (cmd == CAM_SELECT) {
            for (size_t i = 0; i < camera.devices.count; ++i) {
                const CameraDevice *item = &camera.devices.items[i];
                if (item->id != (int)argument) continue;
                wcscpy_s(camera.preferred_serial, _countof(camera.preferred_serial), item->serial);
                camera.serial_requested = false;
                connect_device();
                break;
            }
        }
        else if (cmd == CAM_START || cmd == CAM_START_RECORD) {
            start_acquisition(argument, cmd == CAM_START_RECORD);
        } else if (cmd == CAM_EXPOSURE && valid_exposure(argument)) {
            set_exposure((int)argument);
        }
        return 0;
    case WM_DEVICECHANGE:
        if (cmd == DBT_DEVNODES_CHANGED) check_presence();
        return TRUE;
    case WM_CAMERA_FAULT:
        handle_device_fault();
        return 0;
    case WM_TIMER:
        if (cmd == CAM_HEARTBEAT) heartbeat();
        return 0;
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, cmd, argument);
}

static DWORD WINAPI camera_worker(void *unused)
{
    (void)unused;
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW wc = { .lpfnWndProc = camera_window, .hInstance = instance, .lpszClassName = L"MightexCaptureWorker" };
    if (!RegisterClassW(&wc)) {
        change_state(CAM_ERROR, L"无法初始化采集窗口。");
        return 1;
    }
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP,
                                   0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!window || !SetTimer(window, CAM_HEARTBEAT, 200, NULL)) {
        change_state(CAM_ERROR, L"无法创建采集窗口或计时器。");
        if (window) DestroyWindow(window);
        UnregisterClassW(wc.lpszClassName, instance);
        return 1;
    }
    AcquireSRWLockExclusive(&camera.lock);
    camera.window = window;
    ReleaseSRWLockExclusive(&camera.lock);
    connect_device();
    bool released;
    for (;;) {
        DWORD rc = MsgWaitForMultipleObjects(1, &camera.quit, FALSE, INFINITE, QS_ALLINPUT);
        if (rc != WAIT_OBJECT_0 + 1) break;
        MSG message;
        while (WaitForSingleObject(camera.quit, 0) == WAIT_TIMEOUT &&
               PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) goto shutdown;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
shutdown:
    released = release_device(false);
    AcquireSRWLockExclusive(&camera.lock);
    camera.window = NULL;
    ReleaseSRWLockExclusive(&camera.lock);
    if (IsWindow(window)) DestroyWindow(window);
    UnregisterClassW(wc.lpszClassName, instance);
    /* Keep the SDK loaded if the engine could still enter a callback. */
    if (released && camera.sdk.dll) {
        FreeLibrary(camera.sdk.dll);
        camera.sdk = (Sdk){0};
    }
    return 0;
}

void camera_set_ui(HWND window, CameraSessionSink session_sink)
{
    AcquireSRWLockExclusive(&camera.lock);
    camera.ui_window = window;
    camera.ui_pending = false;
    camera.session_sink = session_sink;
    ReleaseSRWLockExclusive(&camera.lock);
}

bool camera_open(const wchar_t *serial, CameraFrameSink sink)
{
    if (camera.thread) return false;
    AcquireSRWLockExclusive(&camera.lock);
    camera.view = (CameraView){0};
    camera.sink = sink;
    camera.serial_requested = serial != NULL;
    camera.preferred_serial[0] = 0;
    if (serial) wcscpy_s(camera.preferred_serial, _countof(camera.preferred_serial), serial);
    change_state_locked(CAM_SEARCHING, L"正在检查设备…");
    ReleaseSRWLockExclusive(&camera.lock);
    camera.quit = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!camera.quit) {
        change_state(CAM_ERROR, L"无法创建采集停止事件。");
        return false;
    }
    camera.thread = CreateThread(NULL, 0, camera_worker, NULL, 0, NULL);
    if (camera.thread) return true;
    CloseHandle(camera.quit);
    camera.quit = NULL;
    change_state(CAM_ERROR, L"无法启动采集线程。");
    return false;
}

bool camera_send(CameraCommand command, int value)
{
    AcquireSRWLockShared(&camera.lock);
    HWND window = camera.window;
    bool sent = window && PostMessageW(window, WM_CAMERA_COMMAND, command, value);
    ReleaseSRWLockShared(&camera.lock);
    return sent;
}

void camera_devices(CameraDevices *devices)
{
    AcquireSRWLockShared(&camera.lock);
    *devices = camera.devices;
    ReleaseSRWLockShared(&camera.lock);
}

void camera_snapshot(CameraView *view)
{
    AcquireSRWLockShared(&camera.lock);
    *view = camera.view;
    ReleaseSRWLockShared(&camera.lock);
}

void camera_snapshot_ui(CameraView *view)
{
    AcquireSRWLockExclusive(&camera.lock);
    *view = camera.view;
    camera.ui_pending = false;
    ReleaseSRWLockExclusive(&camera.lock);
}

void camera_close(void)
{
    if (!camera.thread) return;
    SetEvent(camera.quit);
    if (WaitForSingleObject(camera.thread, 10000) != WAIT_OBJECT_0) {
        /* Returning through the CRT could unload a still-running SDK. */
        TerminateProcess(GetCurrentProcess(), 1);
    }
    CloseHandle(camera.thread);
    CloseHandle(camera.quit);
    camera.thread = camera.quit = NULL;
    camera_set_ui(NULL, NULL);
}
