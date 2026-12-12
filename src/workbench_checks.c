/* Exercise the real UI handlers without the SDK, hardware, interactive dialogs,
   system clipboard changes, or the user's calibration/settings directory. */
#include "camera.h"
#include <commdlg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static CameraView latest;
static UINT test_dpi = 96;
static HGLOBAL clipboard_data;
static wchar_t save_path[1024];
static bool advance_in_dialog, disconnect_in_dialog;
static unsigned starts;
static UINT WINAPI check_dpi(HWND window) { (void)window; return test_dpi; }
static BOOL WINAPI check_open_clipboard(HWND window) { (void)window; return TRUE; }
static BOOL WINAPI check_empty_clipboard(void)
{
    if (clipboard_data) GlobalFree(clipboard_data);
    clipboard_data = NULL;
    return TRUE;
}
static HANDLE WINAPI check_set_clipboard(UINT format, HANDLE data)
{
    if (format != CF_UNICODETEXT) return NULL;
    clipboard_data = data;
    return data;
}
static BOOL WINAPI check_close_clipboard(void) { return TRUE; }
static BOOL WINAPI check_save_dialog(LPOPENFILENAMEW file);
static INT_PTR WINAPI check_input_dialog(HINSTANCE instance, LPCWSTR name, HWND owner, DLGPROC proc, LPARAM data);

#define GetDpiForWindow check_dpi
#define GetSaveFileNameW check_save_dialog
#define DialogBoxParamW check_input_dialog
#define OpenClipboard check_open_clipboard
#define EmptyClipboard check_empty_clipboard
#define SetClipboardData check_set_clipboard
#define CloseClipboard check_close_clipboard
#include "main.c"
#undef GetDpiForWindow
#undef GetSaveFileNameW
#undef DialogBoxParamW
#undef OpenClipboard
#undef EmptyClipboard
#undef SetClipboardData
#undef CloseClipboard

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "workbench check failed at %d: %s\n", __LINE__, #test); return 1; } } while (0)

void camera_set_ui(HWND window, CameraSessionSink sink) { (void)window; (void)sink; }
bool camera_open(const wchar_t *serial, CameraFrameSink sink) { (void)serial; (void)sink; return true; }
void camera_devices(CameraDevices *devices) { *devices = (CameraDevices){0}; }
bool camera_send(CameraCommand command, int value)
{
    (void)value;
    if (command == CAM_START || command == CAM_START_RECORD) ++starts;
    return true;
}
void camera_snapshot(CameraView *view) { *view = latest; }
void camera_snapshot_ui(CameraView *view) { *view = latest; }
void camera_close(void) {}

static void during_dialog(void)
{
    if (advance_in_dialog) {
        app.presented.frame = app.view;
        app.presented.cal = app.cal;
        app.reference = app.presented;
    }
    if (disconnect_in_dialog) ++latest.connection_epoch;
}

static BOOL WINAPI check_save_dialog(LPOPENFILENAMEW file)
{
    during_dialog();
    wcscpy_s(file->lpstrFile, file->nMaxFile, save_path);
    return TRUE;
}

static INT_PTR WINAPI check_input_dialog(HINSTANCE instance, LPCWSTR name, HWND owner, DLGPROC proc, LPARAM data)
{
    if (name == MAKEINTRESOURCEW(IDD_OUTPUT_OPTIONS)) {
        OutputInput *input = (OutputInput *)data;
        wcscpy_s(input->value, _countof(input->value), L"400, 500");
        during_dialog();
        return IDOK;
    }
    return DialogBoxParamW(instance, name, owner, proc, data);
}

static void fixture(void)
{
    app.view = (CameraView){.state = CAM_RUNNING, .frame_count = 11, .generation = 11,
        .connection_epoch = 3, .session_id = 7, .active_session_id = 7, .frame_exposure_us = 10000};
    wcscpy_s(app.view.model, 32, L"TCN-1304-U");
    wcscpy_s(app.view.serial, 32, L"13-141028-003");
    GetSystemTimeAsFileTime(&app.view.captured_at);
    calibration_preset(&app.cal, app.view.model, app.view.serial);
    app.presented = (Spectrum){.frame = app.view, .cal = app.cal};
    app.presented.frame.frame_count = app.presented.frame.generation = 10;
    for (int i = 0; i < CCD_POINTS; ++i) {
        app.presented.frame.samples[i] = (uint16_t)(111 + i % 100);
        app.view.samples[i] = (uint16_t)(222 + i % 100);
    }
    app.profile_invalid = false;
    app.cleared_generation = 0;
    app.capture_request = 0;
    app.hg_state = HG_IDLE;
    app.output_view = (OutputView){0};
    app.single_output = (OutputStatus){0};
    latest = app.view;
}

static int check_snapshot(const wchar_t *directory)
{
    fixture();
    Spectrum frozen = spectrum_snapshot();
    CHECK(frozen.frame.frame_count == 10 && frozen.frame.samples[0] == 111);
    NMHDR header = {.idFrom = ID_TABLE};
    wchar_t cell[80];
    LVITEMW item = {.mask = LVIF_TEXT, .iItem = 0, .iSubItem = 2, .pszText = cell, .cchTextMax = 80};
    list_display(&header, &item);
    CHECK(!wcscmp(cell, L"111"));
    CHECK(cursor_set_add(&app.cursors, L"A", 0));
    header.idFrom = ID_CURSOR_LIST;
    item.iSubItem = 3;
    list_display(&header, &item);
    CHECK(!wcscmp(cell, L"111"));
    cursor_set_free(&app.cursors);
    copy_table(&frozen, -INFINITY, INFINITY);
    const wchar_t *copied = GlobalLock(clipboard_data);
    CHECK(copied && wcsstr(copied, L"\t111\r\n"));
    GlobalUnlock(clipboard_data);

    swprintf_s(save_path, _countof(save_path), L"%ls\\frame.csv", directory);
    advance_in_dialog = true;
    export_data(ID_EXPORT);
    Spectrum read;
    CHECK(spectrum_read(save_path, &read) && read.frame.samples[0] == 111 &&
          read.cal.nm[0] == frozen.cal.nm[0]);
    fixture();
    /* A pending calibration must not change the displayed frame's mapping. */
    for (int i = 0; i < CCD_POINTS; ++i) app.cal.nm[i] += 1.0;
    export_data(ID_RANGE_EXPORT);
    FILE *file = NULL;
    char line[512];
    CHECK(!_wfopen_s(&file, save_path, L"rt") && fgets(line, sizeof(line), file) && fgets(line, sizeof(line), file));
    unsigned long long number;
    unsigned pixel, intensity;
    double wavelength;
    CHECK(sscanf_s(line, "%llu,%*[^,],%*[^,],%*[^,],%*[^,],device,%*u,%*u,%u,%lf,%u",
                   &number, &pixel, &wavelength, &intensity) == 4);
    CHECK(number == 10 && pixel >= 1 && pixel <= CCD_POINTS && intensity == frozen.frame.samples[pixel - 1]);
    CHECK(wavelength == frozen.cal.nm[pixel - 1]);
    fclose(file);
    fixture();
    app.reference = frozen;
    app.reference.frame.samples[0] = 80;
    export_data(ID_COMPARE);
    CHECK(!_wfopen_s(&file, save_path, L"rt") && fgets(line, sizeof(line), file) && fgets(line, sizeof(line), file));
    CHECK(strstr(line, ",111,1,80,1,80,80,31,pixel") == NULL); /* calibrated alignment */
    CHECK(strstr(line, ",111,1,80,1,80,80,31,wavelength_linear"));
    fclose(file);
    fixture();
    export_data(ID_REFERENCE);
    CHECK(app.reference.frame.frame_count == 10 && app.reference.frame.samples[0] == 111);
    swprintf_s(save_path, _countof(save_path), L"%ls\\frame.xlsx", directory);
    fixture();
    export_xlsx();
    CHECK(app.single_output.state == OUTPUT_DONE && GetFileAttributesW(save_path) != INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(save_path));
    fixture();
    disconnect_in_dialog = true;
    export_xlsx();
    CHECK(GetFileAttributesW(save_path) == INVALID_FILE_ATTRIBUTES);
    disconnect_in_dialog = advance_in_dialog = false;
    fixture();
    app.profile_invalid = true;
    CHECK(!spectrum_snapshot().cal.valid && !available(ID_RANGE_EXPORT));
    latest.connection_epoch++;
    app.view.connection_epoch++;
    CHECK(!presented_frame() && !spectrum_snapshot().frame.frame_count);
    puts("PASS: displayed frame, table/cursor/copy, modal CSV/range/compare/XLSX snapshots and disconnect guard");
    return 0;
}

static int check_profile(const wchar_t *directory)
{
    fixture();
    Calibration cal;
    CHECK(command_calibration(&cal, app.view.model, app.view.serial, NULL) && cal.valid);
    const wchar_t *error;
    CHECK(calibration_profile_save(&app.cal, &error));
    wchar_t path[1024], explicit_path[1024];
    swprintf_s(path, _countof(path), L"%ls\\MightexSpectrum\\calibration\\TCN-1304-U.13-141028-003.profile", directory);
    swprintf_s(explicit_path, _countof(explicit_path), L"%ls\\cal.csv", directory);
    CHECK(calibration_write(explicit_path, &app.cal, &error));
    FILE *file = NULL;
    CHECK(!_wfopen_s(&file, path, L"wb"));
    fputs("corrupt profile", file);
    fclose(file);
    CHECK(!command_calibration(&cal, app.view.model, app.view.serial, NULL) && !cal.valid);
    CHECK(command_calibration(&cal, app.view.model, app.view.serial, explicit_path) && cal.valid);
    CHECK(!command_calibration(&cal, app.view.model, L"OTHER", explicit_path));
    Options options = {.csv = L"must-not-exist.csv", .frames = 10};
    latest.state = CAM_READY;
    CHECK(command_capture(&options) == 2 && !starts);
    CHECK(GetFileAttributesW(options.csv) == INVALID_FILE_ATTRIBUTES);
    restore_calibration();
    CHECK(app.profile_invalid && !app.cal.valid && !app.plot.wavelength && !spectrum_snapshot().cal.valid);
    CHECK(available(ID_START) == false && available(ID_STOP));
    CHECK(!available(ID_MODEL));
    CHECK(command_calibration(&cal, app.view.model, app.view.serial, explicit_path));
    CHECK(commit_calibration(&cal, &error) && !app.profile_invalid && app.cal.valid);
    Options parsed;
    wchar_t *args[] = {L"spectrum", L"--export-csv", L"ordinary.csv"};
    CHECK(command_parse(&parsed, 3, args) && parsed.frames == 10);
    puts("PASS: missing/corrupt/mismatched/explicit calibration, pixel fallback, recovery, CLI exit 2 and default 10");
    return 0;
}

static int check_hg_collection(void)
{
    fixture();
    app.hg_state = HG_COLLECTING;
    app.hg_session = 7;
    app.hg_average = (HgAverage){0};
    app.plot.target_wavelength = NAN;
    for (int p = 0; p < CCD_POINTS; ++p) app.view.samples[p] = 100;
    for (int i = 0; i < HG_STANDARD_COUNT; ++i) {
        double center = hg_preset_pixels[i] + 32;
        for (int p = 0; p < CCD_POINTS; ++p) {
            double z = (p + 1 - center) / 1.25;
            app.view.samples[p] += (uint16_t)(20000 * exp(-0.5 * z * z));
        }
    }
    for (int n = 1; n <= 99; ++n) {
        app.view.generation = (uint64_t)n;
        try_hg_frame();
        CHECK(app.hg_state == HG_COLLECTING && app.hg_average.count == n && !app.hg_candidate.valid);
    }
    try_hg_frame();
    CHECK(app.hg_average.count == 99);
    app.view.generation++;
    app.view.saturated = true;
    try_hg_frame();
    CHECK(app.hg_average.count == 99 && app.hg_state == HG_COLLECTING);
    app.view.generation++;
    app.view.saturated = false;
    uint16_t original[CCD_POINTS];
    memcpy(original, app.view.samples, sizeof(original));
    try_hg_frame();
    CHECK(app.hg_state == HG_PREVIEW && app.hg_average.count == 100 && app.hg_candidate.valid);
    Calibration candidate = app.hg_candidate;
    app.view.generation++;
    try_hg_frame();
    CHECK(!memcmp(&candidate, &app.hg_candidate, sizeof(candidate)) && !memcmp(original, app.view.samples, sizeof(original)));
    reset_hg();
    CHECK(app.hg_state == HG_IDLE);
    mercury_calibration();
    CHECK(app.hg_state == HG_COLLECTING);
    app.view.generation++;
    try_hg_frame();
    app.view.frame_exposure_us = 20000;
    app.view.generation++;
    try_hg_frame();
    CHECK(app.hg_average.count == 1 && app.hg_average.exposure_us == 20000);
    latest = app.view;
    latest.state = CAM_STOPPED;
    latest.active_session_id = 0;
    read_camera(false);
    CHECK(app.hg_state == HG_IDLE);
    fixture();
    mercury_calibration();
    latest.state = CAM_ERROR;
    latest.connection_epoch++;
    read_camera(false);
    CHECK(app.hg_state == HG_IDLE);
    fixture();
    app.plot.target_wavelength = 546.074;
    mercury_calibration();
    CHECK(app.hg_state == HG_COLLECTING);
    for (int p = 0; p < CCD_POINTS; ++p) {
        double z = (p + 1 - 1720.25) / 1.25;
        app.view.samples[p] = (uint16_t)(100 + 20000 * exp(-0.5 * z * z));
    }
    for (int n = 1; n <= 100; ++n) {
        ++app.view.generation;
        try_hg_frame();
        CHECK(app.hg_average.count == n);
        CHECK(app.hg_state == (n < 100 ? HG_COLLECTING : HG_PREVIEW));
    }
    reset_hg();
    mercury_calibration();
    latest.active_session_id = 8;
    latest.generation = app.view.generation + 1;
    read_camera(false);
    CHECK(app.hg_state == HG_IDLE);
    puts("PASS: Hg multi/single 99/100 boundary, one preview, dedup/saturation/exposure/cancel/stop/disconnect/session isolation");
    return 0;
}

static double luminance(COLORREF color)
{
    double channels[] = {GetRValue(color) / 255.0, GetGValue(color) / 255.0, GetBValue(color) / 255.0};
    for (int i = 0; i < 3; ++i)
        channels[i] = channels[i] <= 0.04045 ? channels[i] / 12.92 : pow((channels[i] + 0.055) / 1.055, 2.4);
    return channels[0] * 0.2126 + channels[1] * 0.7152 + channels[2] * 0.0722;
}

static int check_feedback_layout(void)
{
    fixture();
    app.output_view.book.state = OUTPUT_FAILED;
    wcscpy_s(app.output_view.book.detail, 200, L"Excel 录制失败，完整临时工作簿已保留");
    show_status(L"普通提示");
    wchar_t text[512];
    GetWindowTextW(app.status, text, _countof(text));
    CHECK(wcsstr(text, L"临时工作簿"));
    app.toast_end = GetTickCount64() - 10000;
    refresh_status();
    GetWindowTextW(app.status, text, _countof(text));
    CHECK(wcsstr(text, L"临时工作簿"));
    GetWindowTextW(app.state_text, text, _countof(text));
    CHECK(wcsstr(text, L"正在采集") && wcsstr(text, L"Excel 录制失败"));
    app.view.state = CAM_OFFLINE;
    CHECK(available(ID_OUTPUT) && available(ID_OUTPUT_STATUS));
    CHECK(available(ID_MODEL));
    app.output_view.writing = true;
    CHECK(!available(ID_MODEL));
    app.output_view.writing = false;
    app.output_view.batch.state = OUTPUT_FINISHING;
    CHECK(!available(ID_MODEL));
    app.output_view.batch.state = OUTPUT_DONE;
    app.output_view.book.state = OUTPUT_ACTIVE;
    CHECK(!available(ID_MODEL));
    app.output_view.book.state = OUTPUT_DONE;
    app.single_output.state = OUTPUT_ACTIVE;
    CHECK(!available(ID_MODEL));
    app.single_output.state = OUTPUT_DONE;
    CHECK(available(ID_MODEL));
    fixture();
    const UINT scales[] = {96, 120, 144, 192};
    for (int i = 0; i < _countof(scales); ++i) {
        test_dpi = scales[i];
        set_fonts();
        for (int extra = 0; extra <= 400; extra += 400) {
            RECT client, window, output, model, help, state;
            GetWindowRect(app.window, &window);
            GetClientRect(app.window, &client);
            SetWindowPos(app.window, NULL, 0, 0, dip(LAYOUT_MIN_WIDTH_DIP + extra) + window.right - window.left - client.right,
                         dip(740), SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
            layout();
            GetWindowRect(app.output, &output);
            GetWindowRect(app.model, &model);
            GetWindowRect(app.help, &help);
            GetWindowRect(app.state_text, &state);
            CHECK(output.right <= model.left && model.right <= help.left && help.right <= state.left);
            CHECK(model.right - model.left >= dip(74) - 1 && state.right > state.left);
        }
        MoveWindow(app.left_panel, 0, 0, dip(LAYOUT_LEFT_MIN_DIP), dip(400), FALSE);
        app.left_scroll = 80;
        set_left_text(app.frame_text, L"有光照  ·  帧曝光 6500.0 ms\n峰值像素 1720   强度 65535 / 净 64655\n峰值波长 546.074 nm\n半高全宽 —\n平均 2500.6   满量程 1 点 · SDK 饱和");
        layout_left(true);
        RECT frame, resolving, hg;
        GetWindowRect(app.frame_text, &frame);
        GetWindowRect(app.resolving, &resolving);
        GetWindowRect(app.hg_calibrate, &hg);
        HDC dc = GetDC(app.left_panel);
        HGDIOBJ old = SelectObject(dc, app.text_font);
        int needed = wrapped_label_height(dc, app.frame_text, frame.right - frame.left, test_dpi);
        SelectObject(dc, old);
        ReleaseDC(app.left_panel, dc);
        CHECK(frame.bottom - frame.top >= dip(needed) && resolving.top >= frame.bottom && hg.top >= resolving.bottom);
        CHECK(app.left_scroll == 80);
        app.hg_state = HG_PREVIEW;
        layout_left(true);
        reveal_left(app.hg_details);
        int preview_scroll = app.left_scroll;
        SetWindowTextW(app.hg_details, L"1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\r\n8\r\n9\r\n10\r\n11\r\n12\r\n13\r\n14\r\n15");
        RECT preview, before, after;
        GetWindowRect(app.hg_details, &preview);
        GetWindowRect(app.hg_apply, &before);
        POINT pointer = {preview.left + 5, preview.top + 5};
        CHECK(scroll_hg_preview(MAKEWPARAM(0, -WHEEL_DELTA), MAKELPARAM(pointer.x, pointer.y)));
        CHECK(GetScrollPos(app.hg_details, SB_VERT) > 0 && app.left_scroll == preview_scroll);
        GetWindowRect(app.hg_apply, &after);
        CHECK(EqualRect(&before, &after));
        app.hg_state = HG_IDLE;
        printf("PASS: measured layout at %u DPI, narrow sidebar, stable scroll and local preview wheel\n", test_dpi);
    }
    test_dpi = 96;
    set_fonts();
    Theme theme;
    theme_resolve(&theme);
    if (!theme.high_contrast) {
        double bg = luminance(theme.panel_bg);
        double success = (bg + 0.05) / (luminance(theme.success) + 0.05);
        double warning = (bg + 0.05) / (luminance(theme.warning) + 0.05);
        CHECK(success >= 4.5 && warning >= 4.5);
        printf("PASS: text contrast success %.2f, warning %.2f\n", success, warning);
    }
    HWND dialog = CreateDialogParamW(app.instance, MAKEINTRESOURCEW(IDD_OUTPUT_STATUS), app.window, output_details_proc, 0);
    CHECK(dialog && GetDlgItem(dialog, IDC_STATUS_TEXT));
    SendMessageW(dialog, WM_COMMAND, IDC_STATUS_COPY, 0);
    const wchar_t *details = GlobalLock(clipboard_data);
    CHECK(details && wcsstr(details, L"完整文件帧数") && wcsstr(details, L"实时 CSV"));
    GlobalUnlock(clipboard_data);
    DestroyWindow(dialog);
    return 0;
}

static int check_presentation_paint(void)
{
    fixture();
    layout();
    update_plot();
    RedrawWindow(app.chart, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
    CHECK(app.presented.frame.frame_count == 11 && app.plot.presentation_revision);
    uint64_t revision = app.plot.presentation_revision, frames = app.plot.painted_frames;
    for (int i = 0; i < CCD_POINTS; ++i) app.cal.nm[i] += 1.0;
    update_plot();
    RedrawWindow(app.chart, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
    CHECK(app.plot.presentation_revision > revision && app.plot.painted_frames == frames);
    CHECK(app.presented.cal.nm[0] == app.cal.nm[0]);
    CHECK(ListView_GetItemCount(app.table) == CCD_POINTS);
    puts("PASS: successful GDI paint publishes frame and same-frame calibration revision to UI/table");
    return 0;
}

static int check_persistent_fault(const wchar_t *directory)
{
    fixture();
    /* A real failing export, followed by timer polls for longer than the old
       nine-second toast lifetime. No camera or output API is bypassed here. */
    swprintf_s(save_path, _countof(save_path), L"%ls\\missing\\failed.csv", directory);
    export_data(ID_EXPORT);
    CHECK(app.single_output.state == OUTPUT_FAILED);
    show_status(L"普通提示");
    ULONGLONG started = GetTickCount64();
    do {
        refresh_timer();
        wchar_t text[512];
        GetWindowTextW(app.status, text, _countof(text));
        CHECK(wcsstr(text, L"无法导出 CSV"));
        Sleep(100);
    } while (GetTickCount64() - started < 9200);
    puts("PASS: real export failure remains visible through timer polls beyond nine seconds and ordinary notices");
    return 0;
}

int wmain(void)
{
    wchar_t temp[MAX_PATH], directory[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp));
    swprintf_s(directory, _countof(directory), L"%lsMightexWorkbench-%lu-%llu", temp, GetCurrentProcessId(), GetTickCount64());
    CHECK(CreateDirectoryW(directory, NULL) && SetEnvironmentVariableW(L"LOCALAPPDATA", directory));
    CHECK(SetCurrentDirectoryW(directory));
    app.instance = GetModuleHandleW(NULL);
    app.settings = settings_defaults();
    app.precision_digits = 3;
    app.plot = (Plot){.camera = &app.view, .calibration = &app.cal, .theme = &app.theme, .cursors = &app.cursors,
        .presented_camera = &app.presented.frame, .presented_calibration = &app.presented.cal, .target_wavelength = NAN};
    INITCOMMONCONTROLSEX common = {.dwSize = sizeof(common), .dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    CHECK(InitCommonControlsEx(&common) && plot_register(app.instance));
    WNDCLASSW side = {.lpfnWndProc = left_proc, .hInstance = app.instance, .lpszClassName = left_class};
    CHECK(RegisterClassW(&side));
    app.window = CreateWindowW(L"STATIC", L"Workbench checks", WS_OVERLAPPEDWINDOW, 0, 0, 1320, 790, NULL, NULL, app.instance, NULL);
    CHECK(app.window && create_controls());
    set_fonts();
    apply_theme();
    layout();
    CHECK(check_snapshot(directory) == 0);
    CHECK(check_profile(directory) == 0);
    CHECK(check_hg_collection() == 0);
    CHECK(check_persistent_fault(directory) == 0);
    ShowWindow(app.window, SW_SHOWNOACTIVATE);
    SetWindowPos(app.window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CHECK(check_presentation_paint() == 0);
    CHECK(check_feedback_layout() == 0);
    DestroyWindow(app.window);
    check_empty_clipboard();
    theme_brushes_destroy(&app.brushes);
    DeleteObject(app.section_font);
    DeleteObject(app.text_font);
    DeleteObject(app.strong_font);
    wprintf(L"Workbench fixtures (isolated): %ls\n", directory);
    return 0;
}
