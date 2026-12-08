#include "calibration.h"
#include "analysis.h"
#include "theme.h"
#include "layout.h"
#include "plot.h"
#include "output.h"
#include "settings.h"
#include "xlsx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #test); return 1; } } while (0)

static int check_layout(void)
{
    const UINT scales[] = {96, 120, 144, 192};
    const AppSettings defaults = settings_defaults();
    CHECK(defaults.widths.left_dip == LAYOUT_LEFT_DEFAULT_DIP &&
          defaults.widths.right_dip == LAYOUT_RIGHT_DEFAULT_DIP);
    for (size_t i = 0; i < _countof(scales); ++i) {
        UINT dpi = scales[i];
        RECT body = {13, 42, 13 + layout_dip_to_px(1250, dpi), 590};
        LayoutColumns base = layout_columns(body, dpi, defaults.widths);
        CHECK(base.left.left == body.left && base.right.right == body.right);
        CHECK(base.center.top == body.top && base.center.bottom == body.bottom);
        CHECK(base.left.right == base.left_splitter.left && base.left_splitter.right == base.center.left);
        CHECK(base.center.right == base.right_splitter.left && base.right_splitter.right == base.right.left);
        CHECK(base.left_splitter.right - base.left_splitter.left == layout_dip_to_px(LAYOUT_SPLITTER_DIP, dpi));
        CHECK(base.right_splitter.right - base.right_splitter.left == layout_dip_to_px(LAYOUT_SPLITTER_DIP, dpi));
        CHECK(base.left.right - base.left.left == layout_dip_to_px(LAYOUT_LEFT_DEFAULT_DIP, dpi));
        CHECK(base.right.right - base.right.left == layout_dip_to_px(LAYOUT_RIGHT_DEFAULT_DIP, dpi));
        CHECK(layout_splitter_at(&base, (POINT){base.left_splitter.left, body.top - 1}) ==
              LAYOUT_SPLITTER_NONE);

        LayoutDrag drag;
        POINT left = {base.left_splitter.left, body.top};
        CHECK(layout_splitter_at(&base, left) == LAYOUT_SPLITTER_LEFT);
        CHECK(layout_drag_begin(&drag, &base, defaults.widths, left));
        LayoutWidths widths = layout_drag_widths(&drag, body, dpi, left.x + layout_dip_to_px(40, dpi));
        CHECK(widths.left_dip == LAYOUT_LEFT_DEFAULT_DIP + 40 && widths.right_dip == LAYOUT_RIGHT_DEFAULT_DIP);
        widths = layout_drag_widths(&drag, body, dpi, left.x - 10000);
        CHECK(widths.left_dip == LAYOUT_LEFT_MIN_DIP);
        POINT right = {base.right_splitter.left, body.top};
        CHECK(layout_splitter_at(&base, right) == LAYOUT_SPLITTER_RIGHT);
        CHECK(layout_drag_begin(&drag, &base, defaults.widths, right));
        widths = layout_drag_widths(&drag, body, dpi, right.x - layout_dip_to_px(40, dpi));
        CHECK(widths.right_dip == LAYOUT_RIGHT_DEFAULT_DIP + 40 && widths.left_dip == LAYOUT_LEFT_DEFAULT_DIP);

        body.right = body.left + layout_min_width_px(dpi);
        LayoutColumns minimum = layout_columns(body, dpi, (LayoutWidths){440, 440});
        CHECK(minimum.left.right - minimum.left.left == layout_dip_to_px(LAYOUT_LEFT_MIN_DIP, dpi));
        CHECK(minimum.right.right - minimum.right.left == layout_dip_to_px(LAYOUT_RIGHT_MIN_DIP, dpi));
        CHECK(minimum.center.right - minimum.center.left == layout_dip_to_px(LAYOUT_CENTER_MIN_DIP, dpi));
        CHECK(minimum.left.left == body.left && minimum.right.right == body.right);
        CHECK(minimum.left.right == minimum.left_splitter.left &&
              minimum.left_splitter.right == minimum.center.left &&
              minimum.center.right == minimum.right_splitter.left &&
              minimum.right_splitter.right == minimum.right.left);
    }
    return 0;
}

static int check_cursor_set(void)
{
    CursorSet set = {0};
    CursorId a = cursor_set_add(&set, L"Original A", 0);
    CursorId b = cursor_set_add(&set, L"Original B", CCD_POINTS - 1);
    CHECK(a && b && a != b && set.count == 2);
    CHECK(cursor_set_rename(&set, a, L"Renamed A") && !wcscmp(cursor_set_find(&set, a)->name, L"Renamed A"));
    CHECK(cursor_set_select(&set, a) && set.active_id == a);
    CHECK(cursor_set_move(&set, a, 57.25) && cursor_set_find(&set, a)->pixel == 57 &&
          cursor_set_find(&set, a)->snap_error == -0.25);
    CHECK(cursor_set_set_role(&set, a, CURSOR_ROLE_A) && cursor_set_set_role(&set, b, CURSOR_ROLE_B));
    int roles[2];
    cursor_set_role_pixels(&set, roles);
    CHECK(roles[0] == 57 && roles[1] == CCD_POINTS - 1);

    CursorId ids[100];
    for (size_t i = 0; i < _countof(ids); ++i) {
        wchar_t name[CURSOR_NAME_CAPACITY];
        CHECK(swprintf_s(name, _countof(name), L"Sample %zu", i) > 0);
        ids[i] = cursor_set_add(&set, name, (int)i + 100);
        CHECK(ids[i] && ids[i] != a && ids[i] != b && cursor_set_find(&set, ids[i])->pixel == (int)i + 100);
    }
    CHECK(set.count == 102);
    CHECK(cursor_set_set_role(&set, ids[50], CURSOR_ROLE_A));
    CHECK(cursor_set_find(&set, a)->role == CURSOR_ROLE_NONE);
    cursor_set_role_pixels(&set, roles);
    CHECK(roles[0] == 150 && roles[1] == CCD_POINTS - 1);
    for (size_t i = _countof(ids); i > 0; --i) {
        CHECK(cursor_set_remove(&set, ids[i - 1]) && !cursor_set_find(&set, ids[i - 1]));
        CHECK(set.active_id == (CursorId)set.count);
    }
    CHECK(set.count == 2 && cursor_set_find(&set, a)->pixel == 57);
    cursor_set_role_pixels(&set, roles);
    CHECK(roles[0] == -1 && roles[1] == CCD_POINTS - 1);

    CHECK(cursor_set_add(&set, NULL, 13) == 3);
    CHECK(cursor_set_move(&set, 3, 14.25) && cursor_set_set_role(&set, 3, CURSOR_ROLE_A));
    CHECK(cursor_set_select(&set, 2) && cursor_set_remove(&set, 2));
    CHECK(set.count == 2 && set.active_id == 2 && set.next_id == 3);
    const Cursor *shifted = cursor_set_find(&set, 2);
    CHECK(shifted && !wcscmp(shifted->name, L"游标 2") && shifted->pixel == 14 &&
          shifted->snap_error == -0.25 && shifted->role == CURSOR_ROLE_A);
    CHECK(!wcscmp(cursor_set_find(&set, 1)->name, L"Renamed A"));
    cursor_set_role_pixels(&set, roles);
    CHECK(roles[0] == 14 && roles[1] == -1);

    CHECK(cursor_set_add(&set, L"Custom B", CCD_POINTS - 1) == 3);
    CHECK(cursor_set_set_role(&set, 3, CURSOR_ROLE_B) && cursor_set_remove(&set, 1));
    CHECK(set.active_id == 2 && !wcscmp(cursor_set_find(&set, 1)->name, L"游标 1"));
    CHECK(!wcscmp(cursor_set_find(&set, 2)->name, L"Custom B"));
    cursor_set_role_pixels(&set, roles);
    CHECK(roles[0] == 14 && roles[1] == CCD_POINTS - 1);
    CHECK(cursor_set_remove(&set, 2) && set.active_id == 1);
    CHECK(cursor_set_remove(&set, 1) && set.active_id == 0 && set.next_id == 1);
    CHECK(cursor_set_add(&set, NULL, 0) == 1);
    CHECK(!wcscmp(cursor_set_find(&set, 1)->name, L"游标 1"));
    cursor_set_free(&set);
    return 0;
}

static int check_cursor_profile(const wchar_t *directory)
{
    /* MSCUR001 as written by releases that allowed gaps. */
    struct {
        char magic[8];
        uint32_t count;
        int32_t active_id, next_id;
        uint32_t reserved;
    } header = {{'M', 'S', 'C', 'U', 'R', '0', '0', '1'}, 3, 3, 6, 0}, saved_header;
    struct {
        int32_t id, pixel, role, reserved;
        double snap_error;
        wchar_t name[CURSOR_NAME_CAPACITY];
    } records[] = {
        {1, 0, CURSOR_ROLE_A, 0, 0.0, L"峰值"},
        {3, 125, CURSOR_ROLE_B, 0, -0.25, L"游标 3"},
        {5, CCD_POINTS - 1, CURSOR_ROLE_NONE, 0, 0.0, L"自定义游标"}
    }, saved_records[_countof(records)];
    wchar_t profiles[MAX_PATH], folder[MAX_PATH], path[MAX_PATH];
    CHECK(swprintf_s(profiles, _countof(profiles), L"%ls\\MightexSpectrum\\cursors", directory) > 0);
    CHECK(CreateDirectoryW(profiles, NULL));
    CHECK(swprintf_s(folder, _countof(folder), L"%ls\\device-004d", profiles) > 0);
    CHECK(CreateDirectoryW(folder, NULL));
    CHECK(swprintf_s(path, _countof(path), L"%ls\\0053.bin", folder) > 0);
    FILE *file;
    CHECK(!_wfopen_s(&file, path, L"wb"));
    CHECK(fwrite(&header, sizeof(header), 1, file) == 1 &&
          fwrite(records, sizeof(records), 1, file) == 1 && !fclose(file));

    CursorSet set = {0};
    CHECK(cursor_profile_load(&set, L"M", L"S") == CURSOR_PROFILE_LOADED);
    CHECK(set.count == 3 && set.active_id == 2 && set.next_id == 4 && !set.dirty);
    const Cursor *active = cursor_set_find(&set, set.active_id);
    CHECK(active && active->pixel == 125 && active->snap_error == -0.25 &&
          active->role == CURSOR_ROLE_B && !wcscmp(active->name, L"游标 2"));
    CHECK(cursor_set_find(&set, 1)->role == CURSOR_ROLE_A);
    CHECK(!wcscmp(cursor_set_find(&set, 3)->name, L"自定义游标") &&
          cursor_set_find(&set, 3)->pixel == CCD_POINTS - 1);
    CHECK(cursor_profile_save(&set, L"M", L"S"));
    CHECK(!_wfopen_s(&file, path, L"rb"));
    CHECK(fread(&saved_header, sizeof(saved_header), 1, file) == 1 &&
          fread(saved_records, sizeof(saved_records), 1, file) == 1 && !fclose(file));
    CHECK(saved_header.active_id == 3 && saved_header.next_id == 6 &&
          saved_records[1].id == 3 && saved_records[2].id == 5);

    CHECK(cursor_set_rename(&set, 3, L"编辑后") && cursor_profile_save(&set, L"M", L"S"));
    CHECK(!_wfopen_s(&file, path, L"rb"));
    CHECK(fread(&saved_header, sizeof(saved_header), 1, file) == 1 &&
          fread(saved_records, sizeof(saved_records), 1, file) == 1 && !fclose(file));
    CHECK(saved_header.active_id == 2 && saved_header.next_id == 4 &&
          saved_records[1].id == 2 && saved_records[2].id == 3);
    CHECK(cursor_profile_load(&set, L"M", L"S") == CURSOR_PROFILE_LOADED);
    CHECK(set.active_id == 2 && cursor_set_find(&set, 2)->pixel == 125 &&
          !wcscmp(cursor_set_find(&set, 3)->name, L"编辑后"));

    header.active_id = 2;
    CHECK(!_wfopen_s(&file, path, L"wb"));
    CHECK(fwrite(&header, sizeof(header), 1, file) == 1 &&
          fwrite(records, sizeof(records), 1, file) == 1 && !fclose(file));
    CHECK(cursor_profile_load(&set, L"M", L"S") == CURSOR_PROFILE_INVALID && !set.count);
    cursor_set_free(&set);
    CHECK(DeleteFileW(path) && RemoveDirectoryW(folder) && RemoveDirectoryW(profiles));
    return 0;
}

static int check_settings(const wchar_t *directory)
{
    AppSettings readback;
    settings_load(&readback);
    CHECK(readback.trace_color == RGB(255, 255, 255));
    const AppSettings choice = {{317, 274}, 10.0, 75.0, 600.0, 150.0, 350, RGB(17, 90, 230)};
    CHECK(settings_save(&choice));
    settings_load(&readback);
    CHECK(readback.widths.left_dip == 317 && readback.widths.right_dip == 274);
    CHECK(readback.trace_color == choice.trace_color);

    wchar_t path[MAX_PATH];
    CHECK(swprintf_s(path, _countof(path), L"%ls\\MightexSpectrum\\settings.ini", directory) > 0);
    FILE *file = NULL;
    CHECK(_wfopen_s(&file, path, L"wb") == 0);
    CHECK(fputs("[Workbench]\r\n"
                "LeftWidthDip=9999\r\nRightWidthDip=bad\r\n"
                "[Display]\r\nTraceColor=1,256,3\r\n", file) >= 0 && fclose(file) == 0);
    settings_load(&readback);
    CHECK(readback.widths.left_dip == LAYOUT_LEFT_MAX_DIP &&
          readback.widths.right_dip == LAYOUT_RIGHT_DEFAULT_DIP);
    CHECK(readback.trace_color == RGB(255, 255, 255));
    CHECK(DeleteFileW(path));
    return 0;
}

static int check_mercury_average(void)
{
    HgAverage average = {.generation = 7};
    CameraView frame = {.generation = 7, .frame_exposure_us = 10000};
    uint16_t mean[CCD_POINTS];
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_IGNORED && average.count == 0);
    ++frame.generation;
    frame.samples[0] = 12345;
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_ACCEPTED && average.count == 1);
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_IGNORED && average.count == 1);
    ++frame.generation;
    frame.saturated = true;
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_SATURATED && average.count == 1);
    ++frame.generation;
    frame.saturated = false;
    frame.full_scale = 1;
    frame.frame_exposure_us = 20000;
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_SATURATED && average.count == 0);
    frame.full_scale = 0;
    for (int n = 0; n < HG_AVERAGE_FRAMES; ++n) {
        ++frame.generation;
        frame.samples[0] = (uint16_t)(100 + n);
        frame.samples[CCD_POINTS - 1] = 65534;
        CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_ACCEPTED && average.count == n + 1);
    }
    analysis_hg_mean(&average, mean);
    CHECK(mean[0] == 150 && mean[1] == 0 && mean[CCD_POINTS - 1] == 65534);
    CHECK(frame.samples[0] == 199);
    ++frame.generation;
    CHECK(analysis_hg_add_frame(&average, &frame) == HG_FRAME_IGNORED && average.count == 100);
    return 0;
}

static uint16_t injected_intensity(uint64_t frame, unsigned index)
{
    return (uint16_t)(frame * 131u + index * 37u);
}

static void inject_frame(CameraView *frame, uint64_t session, uint64_t index, uint64_t number)
{
    frame->session_id = session;
    frame->session_frame_count = index;
    frame->frame_count = number;
    for (unsigned i = 0; i < CCD_POINTS; ++i) frame->samples[i] = injected_intensity(number, i);
    output_frame(frame);
}

static bool wait_output(bool book, OutputState expected, unsigned frames)
{
    const ULONGLONG deadline = GetTickCount64() + 5000;
    do {
        OutputView view;
        output_snapshot(&view);
        const OutputStatus *status = book ? &view.book : &view.batch;
        if (status->state == OUTPUT_DONE || status->state == OUTPUT_FAILED)
            return status->state == expected && status->frames == frames;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    return false;
}

static int check_output_sessions(const wchar_t *directory, const wchar_t *path, const Calibration *cal)
{
    CameraView frame = { .frame_exposure_us = CCD_EXPOSURE_DEFAULT };
    wcscpy_s(frame.model, _countof(frame.model), cal->model);
    wcscpy_s(frame.serial, _countof(frame.serial), cal->serial);
    GetSystemTimeAsFileTime(&frame.captured_at);

    FILE *file = NULL;
    CHECK(_wfopen_s(&file, path, L"wb") == 0);
    const char sentinel[] = "existing file\n";
    CHECK(fputs(sentinel, file) >= 0 && fclose(file) == 0);
    CHECK(output_open(false, directory));
    output_map(cal);
    CHECK(output_batch(path, 2));
    output_camera_session(0, false, false);
    CHECK(wait_output(false, OUTPUT_FAILED, 0));
    char line[512];
    CHECK(_wfopen_s(&file, path, L"rb") == 0);
    CHECK(fgets(line, sizeof(line), file) && !strcmp(line, sentinel));
    CHECK(fgetc(file) == EOF && fclose(file) == 0);

    CHECK(output_camera_session(41, true, true));
    output_camera_session(41, false, false);
    inject_frame(&frame, 41, 1, 900);
    CHECK(wait_output(true, OUTPUT_DONE, 0));
    wchar_t records[MAX_PATH], pattern[MAX_PATH], workbook[MAX_PATH];
    CHECK(swprintf_s(records, _countof(records), L"%ls\\recordings", directory) > 0);
    CHECK(GetFileAttributesW(records) == INVALID_FILE_ATTRIBUTES);

    CHECK(output_camera_session(42, true, false));
    CHECK(output_batch(path, 2));
    inject_frame(&frame, 41, 1, 901);
    inject_frame(&frame, 42, 1, 1);
    output_camera_session(42, false, false);
    inject_frame(&frame, 42, 2, 902);
    CHECK(wait_output(false, OUTPUT_FAILED, 1));
    CHECK(_wfopen_s(&file, path, L"rb") == 0);
    CHECK(fgets(line, sizeof(line), file) && !strcmp(line, sentinel));
    CHECK(fgetc(file) == EOF && fclose(file) == 0);

    CHECK(output_camera_session(43, true, true));
    CHECK(output_batch(path, 2));
    output_camera_session(0, false, false);
    inject_frame(&frame, 42, 3, 903);
    output_camera_session(42, false, false);
    inject_frame(&frame, 43, 1, 10);
    inject_frame(&frame, 42, 4, 904);
    inject_frame(&frame, 43, 2, 11);
    output_camera_session(43, false, false);
    CHECK(output_camera_session(44, true, false));
    inject_frame(&frame, 43, 3, 905);
    inject_frame(&frame, 44, 1, 906);
    output_camera_session(44, false, false);
    CHECK(wait_output(false, OUTPUT_DONE, 2));
    CHECK(wait_output(true, OUTPUT_DONE, 2));
    output_close();

    CHECK(swprintf_s(pattern, _countof(pattern), L"%ls\\*.xlsx", records) > 0);
    WIN32_FIND_DATAW record;
    HANDLE found = FindFirstFileW(pattern, &record);
    CHECK(found != INVALID_HANDLE_VALUE && wcslen(record.cFileName) == 16 &&
          !wcscmp(record.cFileName + 8, L"-01.xlsx"));
    CHECK(swprintf_s(workbook, _countof(workbook), L"%ls\\%ls", records, record.cFileName) > 0);
    CHECK(!FindNextFileW(found, &record) && GetLastError() == ERROR_NO_MORE_FILES && FindClose(found));
    CHECK(DeleteFileW(workbook) && RemoveDirectoryW(records));

    CHECK(_wfopen_s(&file, path, L"rt") == 0);
    CHECK(fgets(line, sizeof(line), file) && !strncmp(line, "frame,captured_local,", 21));
    for (uint64_t n = 10; n <= 11; ++n) {
        for (unsigned i = 0; i < CCD_POINTS; ++i) {
            unsigned long long number;
            unsigned pixel, intensity;
            double wavelength;
            CHECK(fgets(line, sizeof(line), file));
            CHECK(sscanf_s(line, "%llu,%*[^,],%*[^,],%*[^,],%*[^,],device,%*u,%*u,%u,%lf,%u",
                           &number, &pixel, &wavelength, &intensity) == 4);
            CHECK(number == n && pixel == i + 1 && intensity == injected_intensity(n, i));
            CHECK(wavelength == cal->nm[i]);
        }
    }
    CHECK(fgetc(file) == EOF && fclose(file) == 0 && DeleteFileW(path));
    return 0;
}


static void test_peak(uint16_t samples[CCD_POINTS], double center, double sigma, double height)
{
    for (int i = 0; i < CCD_POINTS; ++i) {
        double x = (i + 1.0 - center) / sigma;
        samples[i] = (uint16_t)fmin(65535.0, samples[i] + lround(height * exp(-0.5 * x * x)));
    }
}

static int check_hg(const Calibration *preset)
{
    uint16_t samples[CCD_POINTS];
    for (int i = 0; i < CCD_POINTS; ++i) samples[i] = 880;
    RealtimeReading reading;
    analysis_measure(samples, false, preset, true, 350, &reading);
    CHECK(!reading.has_frame);
    analysis_measure(samples, true, preset, true, 350, &reading);
    CHECK(reading.has_frame && !reading.illuminated && !reading.has_resolving_power);

    test_peak(samples, 1720.25, 1.25, 25000);
    analysis_measure(samples, true, preset, true, 350, &reading);
    CHECK(reading.illuminated && reading.peak_pixel == 1720 && reading.has_resolving_power);
    CHECK(reading.peak_raw > 25000 && reading.baseline == 880);
    CHECK(fabs(reading.peak_center_px - 1720.25) < 0.04);
    CHECK(fabs(reading.fwhm_px - 2.9435) < 0.22 && fabs(reading.peak_nm - 546.074) < 0.11);
    CHECK(fabs(reading.resolving_power_r - reading.peak_nm / reading.fwhm_nm) < 1e-9);
    analysis_measure(samples, true, preset, false, 350, &reading);
    CHECK(reading.has_fwhm && !reading.has_resolving_power);
    samples[1719] = UINT16_MAX;
    analysis_measure(samples, true, preset, true, 350, &reading);
    CHECK(reading.saturated_peak && !reading.has_fwhm && !reading.has_resolving_power);
    for (int i = 0; i < CCD_POINTS; ++i) samples[i] = 880;
    test_peak(samples, 1.0, 1.25, 25000);
    analysis_measure(samples, true, preset, true, 350, &reading);
    CHECK(reading.illuminated && reading.peak_pixel == 1 && !reading.has_fwhm);

    for (int i = 0; i < CCD_POINTS; ++i) samples[i] = 880;
    for (int i = 0; i < HG_STANDARD_COUNT; ++i)
        test_peak(samples, hg_preset_pixels[i] + 32, 1.25, i == 2 ? 30000 : 12000);
    Calibration result;
    HgCalResult hg;
    const wchar_t *error;
    CHECK(analysis_hg_auto_calibrate(samples, 350, hg_standard_wavelengths, HG_STANDARD_COUNT,
                                     NAN, preset, preset->model, preset->serial, &result, &hg, &error));
    CHECK(result.source == CAL_AUTO_HG && hg.matched_count == 6 && hg.fit.r_squared > 0.9999);
    for (int i = 0; i < HG_STANDARD_COUNT; ++i) CHECK(hg.row_pixels[i] == hg_preset_pixels[i] + 32);
    CHECK(calibration_profile_save(&result, &error));
    Calibration loaded;
    CHECK(calibration_profile_load(&loaded, result.model, result.serial) == PROFILE_LOADED);
    CHECK(loaded.source == CAL_AUTO_HG && loaded.count == 6 && loaded.nm[1720] == result.nm[1720]);
    for (int i = 0; i < HG_STANDARD_COUNT; ++i)
        test_peak(samples, hg_preset_pixels[i] + 350, 1.25, i == 2 ? 30000 : 12000);
    CHECK(!analysis_hg_auto_calibrate(samples, 350, hg_standard_wavelengths, HG_STANDARD_COUNT,
                                      NAN, preset, preset->model, preset->serial, &result, &hg, &error));
    CHECK(wcsstr(error, L"多组近似") != NULL);

    Calibration nonlinear = *preset;
    nonlinear.count = 0;
    for (int i = 0; i < CCD_POINTS; ++i) nonlinear.nm[i] += 0.000001 * i * i;
    for (int i = 0; i < CCD_POINTS; ++i) samples[i] = 880;
    test_peak(samples, 1752.25, 1.25, 30000);
    CHECK(!analysis_hg_auto_calibrate(samples, 350, hg_standard_wavelengths, HG_STANDARD_COUNT,
                                      546.074, NULL, preset->model, preset->serial, &result, &hg, &error));
    CHECK(analysis_hg_auto_calibrate(samples, 350, hg_standard_wavelengths, HG_STANDARD_COUNT,
                                     546.074, &nonlinear, preset->model, preset->serial, &result, &hg, &error));
    CHECK(hg.single_target_mode && hg.anchor_pixel == 1752 && hg.anchor_center_px > 1752.2);
    CHECK(fabs(calibration_at(&result, hg.anchor_center_px - 1) - 546.074) < 1e-8);
    double shift = result.nm[0] - nonlinear.nm[0];
    for (int i = 0; i < CCD_POINTS; ++i)
        CHECK(fabs(result.nm[i] - nonlinear.nm[i] - shift) < 1e-10);
    CHECK(isnan(hg.fit.r_squared) && result.count == 0);

    for (int i = 0; i < CCD_POINTS; ++i) samples[i] = 880;
    test_peak(samples, 1500, 85, 30000);
    CHECK(!analysis_hg_auto_calibrate(samples, 350, hg_standard_wavelengths, HG_STANDARD_COUNT,
                                      546.074, preset, preset->model, preset->serial, &result, &hg, &error));
    return 0;
}

static int check_wavelength_span(const Calibration *preset)
{
    Plot plot = { .calibration = preset };
    CHECK(plot_set_wavelength_span(&plot, 400.0, 600.0));
    CHECK(fabs(calibration_at(preset, plot.left_pixel) - 400.0) < 1e-7);
    CHECK(!plot_set_wavelength_span(&plot, 400.0, 400.01));
    CHECK(!plot_set_wavelength_span(&plot, NAN, 600.0));
    CHECK(!plot_set_wavelength_span(&plot, 300.0, 600.0));
    Calibration decreasing = *preset;
    for (int i = 0; i < CCD_POINTS; ++i) decreasing.nm[i] = preset->nm[CCD_POINTS - 1 - i];
    plot.calibration = &decreasing;
    CHECK(plot_set_wavelength_span(&plot, 600.0, 400.0));
    CHECK(fabs(calibration_at(&decreasing, plot.right_pixel) - 400.0) < 1e-7);
    CHECK(!plot_set_wavelength_span(&plot, 400.0, 600.0));
    Theme theme;
    theme_resolve(&theme);
    CHECK(theme.high_contrast || theme.plot_bg == RGB(0, 0, 0));
    return 0;
}

int main(void)
{
    CHECK(check_layout() == 0 && check_cursor_set() == 0 && check_mercury_average() == 0);

    int us;
    CHECK(parse_exposure(L" 0.1 ", &us) && us == 100);
    CHECK(parse_exposure(L"1.3", &us) && us == 1300);
    CHECK(parse_exposure(L"10.0", &us) && us == 10000);
    CHECK(parse_exposure(L"6500", &us) && us == CCD_EXPOSURE_MAX);
    CHECK(!parse_exposure(L"6500.1", &us));
    CHECK(!parse_exposure(L"0.15", &us));
    CHECK(!parse_exposure(L"0", &us));
    CHECK(!parse_exposure(L"2 ms", &us));
    CHECK(!parse_exposure(L"nan", &us));

    const wchar_t *model = L"TCN-1304-U";
    const wchar_t *serial = L"13-141028-003";
    const wchar_t *error;
    Calibration preset = {0}, fitted, restored;
    CHECK(!calibration_preset(&preset, model, L"OTHER"));
    CHECK(!calibration_preset(&preset, L"TCE-1304-U", serial));
    CHECK(calibration_preset(&preset, model, serial));
    CHECK(calibration_matches(&preset, L"tcn-1304-u", serial));
    CHECK(!calibration_matches(&preset, model, L""));
    CHECK(preset.count == 6 && preset.reference[0].pixel == 2085);
    LinearFit fit;
    CHECK(calibration_fit(&fitted, &fit, model, serial, preset.reference, preset.count, &error));
    CHECK(fabs(fit.slope - 0.09017376841545) < 1e-13);
    CHECK(fabs(fit.intercept - 391.04965423082) < 1e-10);
    CHECK(fabs(fit.r_squared - 0.99999962776) < 1e-11);
    CHECK(fabs(calibration_at(&preset, 0) - 391.13982799923) < 1e-9);
    CHECK(fabs(calibration_at(&preset, 3647) - 720.00356141038) < 1e-8);
    CHECK(fabs(calibration_at(&preset, 2084) - 579.06196137703) < 1e-8);
    CHECK(!calibration_fit(&fitted, &fit, model, serial, preset.reference, 1, &error));
    const ReferencePoint duplicate[] = {{17, 500}, {17, 522}};
    const ReferencePoint flat[] = {{17, 500}, {40, 500}};
    const ReferencePoint invalid_end[] = {{10, 1}, {20, 3}};
    CHECK(!calibration_fit(&fitted, &fit, model, serial, duplicate, 2, &error));
    CHECK(!calibration_fit(&fitted, &fit, model, serial, flat, 2, &error));
    CHECK(!calibration_fit(&fitted, &fit, model, serial, invalid_end, 2, &error));
    CHECK(!calibration_linear(&fitted, model, serial, L"400", L"0", &error));
    CHECK(!calibration_linear(&fitted, model, serial, L"400", L"-1", &error));

    wchar_t temp[MAX_PATH], dir[MAX_PATH], csv[MAX_PATH], path[MAX_PATH];
    CHECK(GetTempPathW(_countof(temp), temp));
    CHECK(GetTempFileNameW(temp, L"ccd", 0, dir));
    CHECK(DeleteFileW(dir) && CreateDirectoryW(dir, NULL));
    CHECK(swprintf_s(csv, _countof(csv), L"%ls\\export.csv", dir) >= 0);
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", dir));
    CHECK(check_settings(dir) == 0 && check_cursor_profile(dir) == 0);
    CHECK(check_wavelength_span(&preset) == 0);
    Calibration hg_fixture = preset;
    wcscpy_s(hg_fixture.serial, _countof(hg_fixture.serial), L"HG-CHECK");
    CHECK(check_hg(&hg_fixture) == 0);
    wchar_t hg_dir[MAX_PATH];
    CHECK(swprintf_s(hg_dir, _countof(hg_dir), L"%ls\\MightexSpectrum\\calibration", dir) > 0);
    WIN32_FIND_DATAW hg_file;
    wchar_t hg_pattern[MAX_PATH];
    CHECK(swprintf_s(hg_pattern, _countof(hg_pattern), L"%ls\\*.HG-CHECK.profile*", hg_dir) > 0);
    HANDLE hg_files = FindFirstFileW(hg_pattern, &hg_file);
    CHECK(hg_files != INVALID_HANDLE_VALUE);
    do {
        wchar_t hg_path[MAX_PATH];
        CHECK(swprintf_s(hg_path, _countof(hg_path), L"%ls\\%ls", hg_dir, hg_file.cFileName) > 0);
        CHECK(DeleteFileW(hg_path));
    } while (FindNextFileW(hg_files, &hg_file));
    FindClose(hg_files);
    CHECK(calibration_profile_load(&restored, model, serial) == PROFILE_MISSING);
    CHECK(calibration_profile_save(&preset, &error));
    CHECK(calibration_profile_load(&restored, L"tcn-1304-u", serial) == PROFILE_LOADED);
    CHECK(restored.count == 6 && restored.reference[4].pixel == 185 &&
          restored.reference[4].wavelength == preset.reference[4].wavelength);
    CHECK(restored.nm[0] == preset.nm[0] && restored.nm[3647] == preset.nm[3647]);
    CHECK(calibration_profile_load(&restored, model, L"OTHER") == PROFILE_MISSING);
    CHECK(calibration_write(csv, &preset, &error));
    CHECK(calibration_read(csv, &restored, &error));
    CHECK(restored.count == 0 && restored.nm[1655] == preset.nm[1655]);

    CHECK(calibration_linear(&fitted, model, serial, L"710", L"-0.1", &error));
    fitted.nm[1] = 709.91; /* Old CSV may have nonuniform and descending wavelengths. */
    CHECK(calibration_write(csv, &fitted, &error));
    CHECK(calibration_read(csv, &restored, &error));
    CHECK(restored.nm[3647] < restored.nm[0] && restored.nm[1] == fitted.nm[1]);
    CHECK(fabs(calibration_at(&restored, 0.5) - 709.955) < 1e-9);
    CHECK(fabs(calibration_pixel_at(&restored, 709.955, 0, CCD_POINTS - 1) - 0.5) < 1e-6);
    CHECK(calibration_profile_save(&restored, &error));
    CHECK(calibration_profile_load(&restored, model, serial) == PROFILE_LOADED);
    CHECK(restored.nm[1] == fitted.nm[1] && restored.count == 0);

    FILE *file = NULL;
    CHECK(_wfopen_s(&file, csv, L"wt, ccs=UTF-8") == 0);
    CHECK(fwprintf(file, L"model,TCN-1304-U\nserial,13-141028-003\npixel,wavelength_nm\n0,400\n1,400\n") > 0);
    CHECK(fclose(file) == 0);
    CHECK(!calibration_read(csv, &restored, &error) && restored.nm[0] == 710.0);
    CHECK(DeleteFileW(csv));

    LinearFit quality;
    bool has_r2;
    CHECK(calibration_quality(&preset, &quality, &has_r2) && has_r2 &&
          quality.r_squared > 0.99);
    CHECK(!calibration_quality(&restored, &quality, &has_r2) && !has_r2);
    CalibrationVersion *versions;
    size_t version_count = calibration_history(&versions, model, serial);
    CHECK(version_count == 2);
    CHECK(calibration_version_read(&versions[1], &restored, &error));
    CHECK(restored.source == CAL_PRESET && restored.nm[0] == preset.nm[0]);
    restored.source = CAL_ROLLBACK;
    CHECK(calibration_profile_save(&restored, &error));
    CHECK(calibration_profile_load(&restored, model, serial) == PROFILE_LOADED &&
          restored.source == CAL_ROLLBACK && restored.nm[0] == preset.nm[0]);
    free(versions);
    version_count = calibration_history(&versions, model, serial);
    CHECK(version_count == 3);
    for (size_t i = 0; i < version_count; ++i) CHECK(DeleteFileW(versions[i].path));
    free(versions);

    Spectrum original = { .cal = preset }, reference;
    original.frame.frame_count = 8;
    original.frame.frame_exposure_us = 10000;
    GetSystemTimeAsFileTime(&original.frame.captured_at);
    wcscpy_s(original.frame.model, _countof(original.frame.model), model);
    wcscpy_s(original.frame.serial, _countof(original.frame.serial), serial);
    original.frame.samples[0] = 17;
    original.frame.samples[CCD_POINTS - 1] = UINT16_MAX;
    CHECK(spectrum_write(csv, &original, -INFINITY, INFINITY));
    CHECK(spectrum_read(csv, &reference));
    CHECK(reference.frame.samples[0] == 17 && reference.frame.samples[CCD_POINTS - 1] == UINT16_MAX);
    CHECK(reference.cal.nm[143] == original.cal.nm[143]);
    HANDLE occupied = CreateFileW(csv, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(occupied != INVALID_HANDLE_VALUE);
    CHECK(!spectrum_write(csv, &original, -INFINITY, INFINITY));
    CHECK(CloseHandle(occupied) && spectrum_read(csv, &reference));
    CHECK(spectrum_write(csv, &original, preset.nm[3], preset.nm[3]));
    CHECK(!spectrum_read(csv, &reference));
    unsigned compared;
    CHECK(spectrum_compare(csv, &original, &reference, &compared) && compared == CCD_POINTS);
    for (int i = 0; i < CCD_POINTS; ++i) reference.cal.nm[i] = preset.nm[CCD_POINTS - 1 - i];
    CHECK(spectrum_compare(csv, &original, &reference, &compared) && compared == CCD_POINTS);
    CHECK(spectrum_residuals(csv, &preset));
    CHECK(DeleteFileW(csv));
    CHECK(check_output_sessions(dir, csv, &preset) == 0);

    CHECK(swprintf_s(csv, _countof(csv), L"%ls\\workbook.xlsx", dir) >= 0);
    SpectrumWorkbook *book = xlsx_open(csv, &original.cal);
    CHECK(book && xlsx_frame(book, &original.frame, "2026-11-27T20:35:07.123") && xlsx_close(book));
    CHECK(GetFileAttributesW(csv) != INVALID_FILE_ATTRIBUTES && DeleteFileW(csv));
    CHECK(swprintf_s(path, _countof(path), L"%ls\\MightexSpectrum\\calibration\\%ls.%ls.profile",
                    dir, model, serial) >= 0);
    CHECK(DeleteFileW(path));
    CHECK(swprintf_s(path, _countof(path), L"%ls\\MightexSpectrum\\calibration", dir) >= 0);
    CHECK(RemoveDirectoryW(path));
    CHECK(swprintf_s(path, _countof(path), L"%ls\\MightexSpectrum", dir) >= 0);
    CHECK(RemoveDirectoryW(path) && RemoveDirectoryW(dir));

    CameraView camera = { .frame_count = 1 };
    CursorSet cursors = {0};
    CursorId a = cursor_set_add(&cursors, L"A", 0);
    CursorId b = cursor_set_add(&cursors, L"B", CCD_POINTS - 1);
    CHECK(a && b);
    Plot plot = { .camera = &camera, .calibration = &preset, .cursors = &cursors };
    plot_reset(&plot);
    CHECK(plot.left_pixel == 0 && plot.right_pixel == 3647);
    CHECK(isnan(plot_cursor_x(&plot, 0)) && !plot_set_cursor_x(&plot, 0, 40));
    CHECK(plot_set_cursor_x(&plot, a, 3648) && cursor_set_find(&cursors, a)->pixel == 3647);
    CHECK(!plot_set_cursor_x(&plot, a, 3649) && !plot_set_cursor_x(&plot, a, 50.5));
    CHECK(plot_cursor_x(&plot, a) == 3648);
    plot.wavelength = true;
    CHECK(plot_set_cursor_x(&plot, b, preset.nm[100] + 0.02) && cursor_set_find(&cursors, b)->pixel == 100);
    CHECK(plot_step_cursor(&plot, b, 10) && cursor_set_find(&cursors, b)->pixel == 110);
    CHECK(!plot_set_cursor_x(&plot, b, 380.0));
    CHECK(plot_grid_step(2.1) == 2.5 && plot_grid_step(4210.0) == 5000.0);
    CHECK(plot_ceiling(&plot) == 10);
    camera.samples[1900] = 65535;
    CHECK(plot_ceiling(&plot) == 65535);
    plot.fixed_ceiling = 5000;
    plot_scale(&plot, 0.8, 0.5);
    CHECK(plot.left_pixel > 0 && plot.right_pixel < 3647 && plot_ceiling(&plot) == 5000);
    CHECK(fabs((plot.left_pixel + plot.right_pixel) / 2 - 1823.5) < 1e-9);
    plot_scale(&plot, 0.00001, 0);
    CHECK(plot.right_pixel - plot.left_pixel == 8);
    CHECK(plot_set_cursor_x(&plot, a, preset.nm[3647]) && plot.right_pixel == 3647);
    plot_scale(&plot, 100000, 1);
    CHECK(plot.left_pixel == 0 && plot.right_pixel == 3647);
    CHECK(!plot.y_manual);

    double low, high;
    plot.fixed_ceiling = 5000;  /* Set earlier in this test. */
    plot_y_range(&plot, &low, &high);
    CHECK(low == 0 && high == 5000);
    plot.y_manual = true;
    plot.y_low = 1000;
    plot.y_high = 9000;
    plot_y_range(&plot, &low, &high);
    CHECK(low == 1000 && high == 9000);
    plot.y_manual = false;
    plot.fixed_ceiling = 0;  /* Automatic scaling with a saturated sample -> full range. */
    plot_y_range(&plot, &low, &high);
    CHECK(high == 65535);

    plot_scale_y(&plot, 0.5, 0.5);
    CHECK(plot.y_manual && plot.y_high - plot.y_low == 32767.5);
    plot.y_low = 0; plot.y_high = 65535;
    plot_scale_y(&plot, 0.00001, 0);  /* Anchor at the low edge, span clamped to the minimum. */
    CHECK(plot.y_low == 0 && plot.y_high == PLOT_MIN_SPAN_Y);
    plot.y_low = 0; plot.y_high = 65535;
    plot_scale_y(&plot, 0.00001, 1);  /* Anchor at the high edge. */
    CHECK(plot.y_high == 65535 && plot.y_low == 65535 - PLOT_MIN_SPAN_Y);
    plot_scale_y(&plot, 100000, 0.5);
    CHECK(plot.y_low == 0 && plot.y_high == 65535);

    plot_zoom_to(&plot, 200, 100, 4000, 1000);
    CHECK(plot.left_pixel == 100 && plot.right_pixel == 200);
    CHECK(plot.y_low == 1000 && plot.y_high == 4000);
    plot_zoom_to(&plot, -50, 10, -100, 70000);  /* Width 60 after clamping left to 0. */
    CHECK(plot.left_pixel == 0 && plot.right_pixel == 60);
    CHECK(plot.y_low == 0 && plot.y_high == 65535);
    plot_zoom_to(&plot, 3640, 3647, 100, 104);
    CHECK(plot.right_pixel == 3647 && plot.right_pixel - plot.left_pixel == 8);
    CHECK(plot.y_high - plot.y_low == PLOT_MIN_SPAN_Y);
    plot_reset(&plot);
    CHECK(!plot.y_manual && plot.left_pixel == 0 && plot.right_pixel == 3647);
    cursor_set_free(&cursors);
    puts("PASS: exposure, reference fit, pixel numbering, CSV and device profiles, cursors, range, zoom, layout, Hg calibration, resolving power and output sessions");
    return 0;
}
