#include "command.h"
#include <stdio.h>
#include <wchar.h>

bool command_parse(Options *options, int argc, wchar_t **argv)
{
    *options = (Options){0};
    bool count_given = false;
    for (int i = 1; i < argc; ++i) {
        const wchar_t *flag = argv[i];
        if (!wcscmp(flag, L"--help") && argc == 2) options->help = true;
        else {
            if (++i >= argc || !argv[i][0] || !wcsncmp(argv[i], L"--", 2)) return false;
            const wchar_t *value = argv[i];
            if (!wcscmp(flag, L"--load-calibration") && !options->calibration) options->calibration = value;
            else if (!wcscmp(flag, L"--export-csv") && !options->csv) options->csv = value;
            else if (!wcscmp(flag, L"--exposure") && !options->exposure) {
                if (!parse_exposure(value, &options->exposure)) return false;
            } else if (!wcscmp(flag, L"--frames") && !count_given) {
                if (!output_parse_count(value, &options->frames)) return false;
                count_given = true;
            } else if (!wcscmp(flag, L"--device") && !options->serial && wcslen(value) < 32) options->serial = value;
            else return false;
        }
    }
    if (!options->frames) options->frames = 10;
    return (!count_given || options->csv) &&
           (!options->csv || wcslen(options->csv) < SPECTRUM_PATH - 64);
}

void command_message(const wchar_t *message)
{
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (!err || err == INVALID_HANDLE_VALUE) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
        err = GetStdHandle(STD_ERROR_HANDLE);
    }
    DWORD length = (DWORD)wcslen(message), used;
    DWORD mode;
    if (GetConsoleMode(err, &mode)) {
        WriteConsoleW(err, message, length, &used, NULL);
        WriteConsoleW(err, L"\r\n", 2, &used, NULL);
    } else {
        char utf8[1024];
        int n = WideCharToMultiByte(CP_UTF8, 0, message, (int)length, utf8, sizeof(utf8), NULL, NULL);
        if (n > 0) WriteFile(err, utf8, (DWORD)n, &used, NULL);
        WriteFile(err, "\r\n", 2, &used, NULL);
    }
}

bool command_calibration(Calibration *out, const wchar_t *model, const wchar_t *serial, const wchar_t *path)
{
    *out = (Calibration){0};
    if (path) {
        const wchar_t *error;
        if (!calibration_read(path, out, &error) || !calibration_matches(out, model, serial)) {
            out->valid = false;
            return false;
        }
        out->source = CAL_TEMPORARY;
        return true;
    }
    calibration_preset(out, model, serial);
    if (calibration_profile_load(out, model, serial) == PROFILE_INVALID) {
        *out = (Calibration){0};
        return false;
    }
    return true;
}

int command_capture(const Options *options)
{
    CameraView view = {0};
    if (!output_open(false, NULL)) return 5;
    int result = 3;
    camera_set_ui(NULL, output_camera_session);
    if (!camera_open(options->serial, output_frame)) {
        camera_snapshot(&view);
        camera_set_ui(NULL, NULL);
        goto end_output;
    }
    ULONGLONG deadline = GetTickCount64() + 12000;
    for (;;) {
        camera_snapshot(&view);
        if (view.state == CAM_READY) break;
        if (view.state == CAM_ERROR || view.state == CAM_OFFLINE || GetTickCount64() >= deadline) goto end_camera;
        Sleep(30);
    }
    Calibration cal;
    if (!command_calibration(&cal, view.model, view.serial, options->calibration)) { result = 2; goto end_camera; }
    output_map(&cal);
    if (!output_batch(options->csv, options->frames)) { result = 5; goto end_camera; }
    int exposure = options->exposure ? options->exposure : CCD_EXPOSURE_DEFAULT;
    if (!camera_send(CAM_START, exposure)) goto end_camera;
    uint64_t last_frame = 0;
    ULONGLONG horizon = 5000 + 3 * (ULONGLONG)(exposure / 1000);
    deadline = GetTickCount64() + horizon;
    for (;;) {
        OutputView output;
        output_snapshot(&output);
        camera_snapshot(&view);
        if (output.batch.state == OUTPUT_DONE) { result = 0; break; }
        if (view.state == CAM_ERROR || view.state == CAM_OFFLINE) {
            result = wcsstr(view.detail, L"超时") ? 4 : 3;
            break;
        }
        if (output.batch.state == OUTPUT_FAILED) { result = 5; break; }
        if (output.batch.state == OUTPUT_FINISHING) { Sleep(30); continue; }
        if (view.frame_count != last_frame) {
            last_frame = view.frame_count;
            deadline = GetTickCount64() + horizon;
        }
        if (GetTickCount64() >= deadline) { result = 4; break; }
        Sleep(30);
    }
end_camera:
    camera_close();
end_output:
    output_close();
    if (result && view.detail[0]) command_message(view.detail);
    return result;
}
