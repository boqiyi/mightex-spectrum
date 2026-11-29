#include "settings.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static const wchar_t section_name[] = L"Workbench";

AppSettings settings_defaults(void)
{
    return (AppSettings){
        .widths = {LAYOUT_LEFT_DEFAULT_DIP, LAYOUT_RIGHT_DEFAULT_DIP},
        .slit_um = 10.0,
        .slit_focal_mm = 75.0,
        .grating_lines = 600.0,
        .image_focal_mm = 150.0,
        .light_threshold = 350,
        .trace_color = RGB(255, 255, 255)
    };
}

static AppSettings sanitize_settings(AppSettings s)
{
    const AppSettings d = settings_defaults();
    s.widths = layout_clamp_widths(s.widths);
    if (!isfinite(s.slit_um) || s.slit_um < 0.1 || s.slit_um > 5000.0) s.slit_um = d.slit_um;
    if (!isfinite(s.slit_focal_mm) || s.slit_focal_mm < 1.0 || s.slit_focal_mm > 5000.0) s.slit_focal_mm = d.slit_focal_mm;
    if (!isfinite(s.grating_lines) || s.grating_lines < 10.0 || s.grating_lines > 6000.0) s.grating_lines = d.grating_lines;
    if (!isfinite(s.image_focal_mm) || s.image_focal_mm < 1.0 || s.image_focal_mm > 5000.0) s.image_focal_mm = d.image_focal_mm;
    if (s.light_threshold < 10 || s.light_threshold > 60000) s.light_threshold = d.light_threshold;
    if (s.trace_color > 0xFFFFFF) s.trace_color = d.trace_color;
    return s;
}

static bool settings_paths(wchar_t directory[MAX_PATH], wchar_t file[MAX_PATH])
{
    wchar_t local[MAX_PATH], absolute[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, _countof(local));
    if (!length || length >= _countof(local)) return false;
    length = GetFullPathNameW(local, _countof(absolute), absolute, NULL);
    if (!length || length >= _countof(absolute)) return false;

    const wchar_t *separator = absolute[length - 1] == L'\\' ? L"" : L"\\";
    return swprintf_s(directory, MAX_PATH, L"%ls%lsMightexSpectrum", absolute, separator) > 0 &&
           swprintf_s(file, MAX_PATH, L"%ls\\settings.ini", directory) > 0;
}

static const wchar_t *section_value(const wchar_t *entries, const wchar_t *key)
{
    size_t length = wcslen(key);
    for (const wchar_t *entry = entries; *entry; entry += wcslen(entry) + 1) {
        const wchar_t *equals = wcschr(entry, L'=');
        if (equals && (size_t)(equals - entry) == length && !_wcsnicmp(entry, key, length))
            return equals + 1;
    }
    return L"";
}

static int read_int(const wchar_t *entries, const wchar_t *key, int fallback)
{
    const wchar_t *value = section_value(entries, key);
    wchar_t *end;
    errno = 0;
    long parsed = wcstol(value, &end, 10);
    return end == value || *end || errno == ERANGE ? fallback : (int)parsed;
}

static double read_double(const wchar_t *entries, const wchar_t *key, double fallback)
{
    const wchar_t *value = section_value(entries, key);
    wchar_t *end;
    errno = 0;
    double parsed = wcstod(value, &end);
    return end == value || *end || errno == ERANGE || !isfinite(parsed) ? fallback : parsed;
}

void settings_load(AppSettings *settings)
{
    *settings = settings_defaults();
    wchar_t directory[MAX_PATH], file[MAX_PATH];
    if (!settings_paths(directory, file)) return;

    wchar_t entries[1024];
    DWORD length = GetPrivateProfileSectionW(section_name, entries, _countof(entries), file);
    if (length && length < _countof(entries) - 2) {
        settings->widths.left_dip = read_int(entries, L"LeftWidthDip", settings->widths.left_dip);
        settings->widths.right_dip = read_int(entries, L"RightWidthDip", settings->widths.right_dip);
        settings->slit_um = read_double(entries, L"SlitUm", settings->slit_um);
        settings->slit_focal_mm = read_double(entries, L"SlitFocalMm", settings->slit_focal_mm);
        settings->grating_lines = read_double(entries, L"GratingLines", settings->grating_lines);
        settings->image_focal_mm = read_double(entries, L"ImageFocalMm", settings->image_focal_mm);
        settings->light_threshold = read_int(entries, L"LightThreshold", settings->light_threshold);
    }
    wchar_t color[32], extra;
    unsigned red, green, blue;
    DWORD chars = GetPrivateProfileStringW(L"Display", L"TraceColor", L"", color, _countof(color), file);
    if (chars && chars < _countof(color) - 1 &&
        swscanf_s(color, L"%3u,%3u,%3u %lc", &red, &green, &blue, &extra, 1u) == 3 &&
        red <= 255 && green <= 255 && blue <= 255) {
        settings->trace_color = RGB(red, green, blue);
    }
    *settings = sanitize_settings(*settings);
}

bool settings_save(const AppSettings *settings)
{
    wchar_t directory[MAX_PATH], file[MAX_PATH];
    if (!settings_paths(directory, file)) return false;
    if (!CreateDirectoryW(directory, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;

    AppSettings values = sanitize_settings(*settings);
    char contents[384];
    int size = snprintf(contents, _countof(contents),
                        "[Workbench]\r\n"
                        "LeftWidthDip=%d\r\n"
                        "RightWidthDip=%d\r\n"
                        "SlitUm=%.9g\r\n"
                        "SlitFocalMm=%.9g\r\n"
                        "GratingLines=%.9g\r\n"
                        "ImageFocalMm=%.9g\r\n"
                        "LightThreshold=%d\r\n"
                        "\r\n[Display]\r\n"
                        "TraceColor=%u,%u,%u\r\n",
                        values.widths.left_dip, values.widths.right_dip,
                        values.slit_um, values.slit_focal_mm,
                        values.grating_lines, values.image_focal_mm,
                        values.light_threshold, (unsigned)GetRValue(values.trace_color),
                        (unsigned)GetGValue(values.trace_color), (unsigned)GetBValue(values.trace_color));
    if (size <= 0 || size >= (int)_countof(contents)) return false;

    wchar_t temporary[MAX_PATH];
    if (!GetTempFileNameW(directory, L"msp", 0, temporary)) return false;
    HANDLE output = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    bool saved = false;
    if (output != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        saved = WriteFile(output, contents, (DWORD)size, &written, NULL) &&
                written == (DWORD)size && FlushFileBuffers(output);
        if (!CloseHandle(output)) saved = false;
    }
    if (saved && MoveFileExW(temporary, file, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temporary);
    return false;
}
