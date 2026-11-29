#include "calibration.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

bool parse_number(const wchar_t *text, double *value)
{
    wchar_t *end;
    errno = 0;
    double result = wcstod(text, &end);
    if (end == text || errno == ERANGE || !isfinite(result)) return false;
    while (iswspace(*end)) ++end;
    if (*end) return false;
    *value = result;
    return true;
}

bool parse_exposure(const wchar_t *text, int *us)
{
    double ms;
    if (!parse_number(text, &ms)) return false;
    double ticks = ms * 10.0;
    double nearest = round(ticks);
    if (nearest < CCD_EXPOSURE_MIN / 100 || nearest > CCD_EXPOSURE_MAX / 100 ||
        fabs(ticks - nearest) > 1e-7) return false;
    *us = (int)nearest * 100;
    return true;
}

static bool valid_id(const wchar_t *text)
{
    size_t count = wcslen(text);
    if (!count || count >= 32) return false;
    for (const wchar_t *p = text; *p; ++p) {
        wchar_t c = *p;
        if (!(c >= L'0' && c <= L'9') && !(c >= L'A' && c <= L'Z') &&
            !(c >= L'a' && c <= L'z') && c != L'-' && c != L'_') return false;
    }
    return true;
}

static bool line_read(FILE *file, wchar_t *line, int size)
{
    if (!fgetws(line, size, file)) return false;
    size_t count = wcslen(line);
    if (count == (size_t)size - 1 && line[count - 1] != L'\n') return false;
    while (count && (line[count - 1] == L'\r' || line[count - 1] == L'\n'))
        line[--count] = 0;
    return true;
}

static bool valid_wavelength(double nm)
{
    return isfinite(nm) && nm > 0.0;
}

static bool read_calibration(const wchar_t *path, Calibration *out, bool profile, const wchar_t **error)
{
    FILE *file = NULL;
    if (_wfopen_s(&file, path, L"rt, ccs=UTF-8")) {
        *error = L"无法打开标定文件。";
        return false;
    }

    Calibration result = {0};
    wchar_t line[1100];
    bool ok = false;
    *error = L"标定文件头错误。需要 model、serial 和 pixel,wavelength_nm 三行。";
    if (!line_read(file, line, _countof(line)) || wcsncmp(line, L"model,", 6) ||
        !valid_id(line + 6)) goto done;
    wcscpy_s(result.model, _countof(result.model), line + 6);
    if (!line_read(file, line, _countof(line)) || wcsncmp(line, L"serial,", 7) ||
        !valid_id(line + 7)) goto done;
    wcscpy_s(result.serial, _countof(result.serial), line + 7);
    if (!line_read(file, line, _countof(line)) || wcscmp(line, L"pixel,wavelength_nm")) goto done;

    *error = L"标定需要 3648 行，像素从 0 到 3647，波长须为正数且严格单调。";
    bool descending = false;
    for (int i = 0; i < CCD_POINTS; ++i) {
        if (!line_read(file, line, _countof(line))) goto done;
        wchar_t *end;
        if (!line[0] || wcstol(line, &end, 10) != i || end == line || *end != L',') goto done;
        if (!parse_number(end + 1, &result.nm[i]) || !valid_wavelength(result.nm[i])) goto done;
        if (i == 1) descending = result.nm[1] < result.nm[0];
        if (i && (descending ? result.nm[i] >= result.nm[i - 1]
                             : result.nm[i] <= result.nm[i - 1])) goto done;
    }
    if (profile) {
        *error = L"设备标定记录已损坏。";
        const wchar_t *header = L"references_v1,";
        size_t length = wcslen(header);
        if (!line_read(file, line, _countof(line)) || wcsncmp(line, header, length)) goto done;
        wchar_t *end;
        long count = wcstol(line + length, &end, 10);
        if (end == line + length || *end || count < 0 || count > CAL_MAX_REFERENCES || count == 1)
            goto done;
        result.count = (int)count;
        bool used[CCD_POINTS + 1] = {0};
        for (int i = 0; i < result.count; ++i) {
            if (!line_read(file, line, _countof(line))) goto done;
            long pixel = wcstol(line, &end, 10);
            double wavelength;
            if (end == line || *end != L',' || pixel < 1 || pixel > CCD_POINTS || used[pixel] ||
                !parse_number(end + 1, &wavelength) || !valid_wavelength(wavelength)) goto done;
            used[pixel] = true;
            result.reference[i] = (ReferencePoint){ (int)pixel, wavelength };
        }
        wint_t first = fgetwc(file);
        if (first != WEOF && !iswspace(first)) {
            if (ungetwc(first, file) == WEOF || !line_read(file, line, _countof(line)) ||
                wcsncmp(line, L"source_v2,", 10)) goto done;
            long source = wcstol(line + 10, &end, 10);
            if (end == line + 10 || *end || source < CAL_LOCAL || source > CAL_AUTO_HG) goto done;
            result.source = (CalSource)source;
            if (!line_read(file, line, _countof(line)) || wcsncmp(line, L"last_import,", 12) ||
                wcscpy_s(result.last_import, _countof(result.last_import), line + 12)) goto done;
        } else if (first != WEOF && ungetwc(first, file) == WEOF) goto done;
    }
    for (wint_t ch; (ch = fgetwc(file)) != WEOF;) {
        if (!iswspace(ch)) goto done;
    }
    if (ferror(file)) goto done;
    result.valid = true;
    *out = result;
    ok = true;
done:
    fclose(file);
    return ok;
}

bool calibration_read(const wchar_t *path, Calibration *out, const wchar_t **error)
{
    return read_calibration(path, out, false, error);
}

static bool write_calibration(const wchar_t *path, const Calibration *cal, bool profile,
                              const wchar_t **error)
{
    wchar_t temporary[32768];
    if (swprintf_s(temporary, _countof(temporary), L"%ls.%lu.%llu.tmp", path, GetCurrentProcessId(),
                   (unsigned long long)GetTickCount64()) < 0) {
        *error = L"标定文件路径过长。";
        return false;
    }
    FILE *file = NULL;
    if (_wfopen_s(&file, temporary, L"wt, ccs=UTF-8")) {
        *error = L"无法在选择的位置保存标定文件。";
        return false;
    }
    bool ok = fwprintf(file, L"model,%ls\nserial,%ls\npixel,wavelength_nm\n", cal->model, cal->serial) >= 0;
    for (int i = 0; ok && i < CCD_POINTS; ++i) {
        ok = fwprintf(file, L"%d,%.17g\n", i, cal->nm[i]) >= 0;
    }
    if (ok && profile) {
        ok = fwprintf(file, L"references_v1,%d\n", cal->count) >= 0;
        for (int i = 0; ok && i < cal->count; ++i) {
            const ReferencePoint point = cal->reference[i];
            ok = fwprintf(file, L"%d,%.17g\n", point.pixel, point.wavelength) >= 0;
        }
        if (ok) ok = fwprintf(file, L"source_v2,%d\nlast_import,%ls\n", cal->source, cal->last_import) >= 0;
    }
    if (fclose(file) != 0) ok = false;

    if (ok && MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary);
    *error = L"标定文件写入失败，请检查目录权限或文件占用。";
    return false;
}

bool calibration_write(const wchar_t *path, const Calibration *cal, const wchar_t **error)
{
    return write_calibration(path, cal, false, error);
}

static bool linear_map(Calibration *out, const wchar_t *model, const wchar_t *serial,
                       double first, double step, const wchar_t **error)
{
    if (!valid_id(model) || !valid_id(serial)) {
        *error = L"请先连接相机，读取有效的型号和序列号。";
        return false;
    }
    Calibration result = {0};
    for (int i = 0; i < CCD_POINTS; ++i) {
        result.nm[i] = first + i * step;
        if (!valid_wavelength(result.nm[i]) || (i && result.nm[i] == result.nm[i - 1])) {
            *error = L"全部像素的波长都须为正数且严格单调。";
            return false;
        }
    }
    wcscpy_s(result.model, _countof(result.model), model);
    wcscpy_s(result.serial, _countof(result.serial), serial);
    result.valid = true;
    *out = result;
    return true;
}

bool calibration_linear(Calibration *out, const wchar_t *model, const wchar_t *serial,
                        const wchar_t *first_nm, const wchar_t *step, const wchar_t **error)
{
    double first, spacing;
    if (!parse_number(first_nm, &first) || !parse_number(step, &spacing) || spacing == 0.0) {
        *error = L"请输入有效的起始波长和非零步长。";
        return false;
    }
    if (!linear_map(out, model, serial, first, spacing, error)) return false;
    out->source = CAL_LINEAR;
    return true;
}

bool calibration_fit(Calibration *out, LinearFit *fit, const wchar_t *model, const wchar_t *serial,
                     const ReferencePoint *points, int count, const wchar_t **error)
{
    if (count < 2 || count > CAL_MAX_REFERENCES) {
        *error = L"至少需要两个参考点。";
        return false;
    }
    bool used[CCD_POINTS + 1] = {0};
    double average_pixel = 0.0, average_nm = 0.0;
    for (int i = 0; i < count; ++i) {
        int pixel = points[i].pixel;
        if (pixel < 1 || pixel > CCD_POINTS || !valid_wavelength(points[i].wavelength)) {
            *error = L"参考点需要 1–3648 之间的整数像素和正波长。";
            return false;
        }
        if (used[pixel]) {
            *error = L"存在重复的参考像素，请修改或删除重复行。";
            return false;
        }
        used[pixel] = true;
        average_pixel += (double)pixel / count;
        average_nm += points[i].wavelength / count;
    }
    double xx = 0.0, xy = 0.0, yy = 0.0;
    for (int i = 0; i < count; ++i) {
        double x = points[i].pixel - average_pixel;
        double y = points[i].wavelength - average_nm;
        xx += x * x;
        xy += x * y;
        yy += y * y;
    }
    double slope = xy / xx;
    if (!isfinite(slope) || slope == 0.0 || !isfinite(yy) || yy <= 0.0) {
        *error = L"这些参考点无法得到有效的线性关系。";
        return false;
    }
    double intercept = average_nm - slope * average_pixel;
    double residuals = 0.0;
    for (int i = 0; i < count; ++i) {
        double residual = points[i].wavelength - (intercept + slope * points[i].pixel);
        residuals += residual * residual;
    }
    double r_squared = 1.0 - residuals / yy;
    if (!isfinite(r_squared)) {
        *error = L"拟合残差超出有效数值范围。";
        return false;
    }
    double first = intercept + slope, last = intercept + slope * CCD_POINTS;
    if (!valid_wavelength(first) || !valid_wavelength(last)) {
        *error = L"拟合后的波长范围无效。";
        return false;
    }
    if (out) {
        Calibration result;
        if (!linear_map(&result, model, serial, first, slope, error)) return false;
        memcpy(result.reference, points, (size_t)count * sizeof(*points));
        result.count = count;
        result.source = CAL_FIT;
        *out = result;
    }
    double r = (slope >= 0.0 ? 1.0 : -1.0) * sqrt(fmax(0.0, r_squared));
    *fit = (LinearFit){ slope, intercept, r_squared, r };
    return true;
}

bool calibration_align_target(Calibration *out, LinearFit *fit, const Calibration *base,
                              const wchar_t *model, const wchar_t *serial,
                              double peak_pixel_1based, double target_nm, const wchar_t **error)
{
    if (!isfinite(peak_pixel_1based) || peak_pixel_1based < 1.0 || peak_pixel_1based > CCD_POINTS ||
        !valid_wavelength(target_nm)) {
        *error = L"需要有效的实测峰值像素 (1–3648) 和正目标波长。";
        return false;
    }
    if (!base || !calibration_matches(base, model, serial)) {
        *error = L"单峰对准需要当前设备的波长标定，请先做多峰标定。";
        return false;
    }
    double shift = target_nm - calibration_at(base, peak_pixel_1based - 1.0);
    Calibration result = *base;
    for (int i = 0; i < CCD_POINTS; ++i) {
        result.nm[i] += shift;
        if (!valid_wavelength(result.nm[i]) || (i && result.nm[i] == result.nm[i - 1])) {
            *error = L"对准后波长范围无效，请检查目标波长。";
            return false;
        }
    }
    result.count = 0;
    result.source = CAL_AUTO_HG;
    *out = result;
    if (fit) {
        bool has_r2;
        if (!calibration_quality(&result, fit, &has_r2)) *fit = (LinearFit){NAN, NAN, NAN, NAN};
        else fit->r_squared = fit->r = NAN;
    }
    return true;
}

bool calibration_matches(const Calibration *cal, const wchar_t *model, const wchar_t *serial)
{
    return cal->valid && !_wcsicmp(cal->model, model) && !_wcsicmp(cal->serial, serial);
}

bool calibration_preset(Calibration *out, const wchar_t *model, const wchar_t *serial)
{
    if (_wcsicmp(model, L"TCN-1304-U") ||
        _wcsicmp(serial, L"13-141028-003")) return false;
    const ReferencePoint points[] = {
        {2085, 579.066}, {2061, 576.960}, {1720, 546.074},
        {497, 435.833}, {185, 407.783}, {151, 404.656}
    };
    const wchar_t *error;
    LinearFit fit;
    if (!calibration_fit(out, &fit, model, serial, points, _countof(points), &error)) return false;
    out->source = CAL_PRESET;
    return true;
}

static bool profile_path(wchar_t *path, size_t capacity, const wchar_t *model,
                         const wchar_t *serial, bool create)
{
    if (!valid_id(model) || !valid_id(serial)) return false;
    wchar_t local[2048], root[2100], folder[2140];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, _countof(local));
    if (length == 0 || length >= _countof(local)) return false;
    if (swprintf_s(root, _countof(root), L"%ls\\MightexSpectrum", local) < 0 ||
        swprintf_s(folder, _countof(folder), L"%ls\\calibration", root) < 0) return false;
    if (create &&
        ((!CreateDirectoryW(root, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ||
         (!CreateDirectoryW(folder, NULL) && GetLastError() != ERROR_ALREADY_EXISTS))) return false;
    return swprintf_s(path, capacity, L"%ls\\%ls.%ls.profile", folder, model, serial) >= 0;
}

bool calibration_profile_save(const Calibration *cal, const wchar_t **error)
{
    wchar_t path[2300];
    if (!cal->valid || !profile_path(path, _countof(path), cal->model, cal->serial, true)) {
        *error = L"无法创建当前相机的本地标定记录。";
        return false;
    }
    wchar_t legacy[2300], version[2300];
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    if (swprintf_s(legacy, _countof(legacy), L"%ls.legacy.history", path) < 0 ||
        swprintf_s(version, _countof(version), L"%ls.%08lx%08lx.history", path,
                   now.dwHighDateTime, now.dwLowDateTime) < 0) {
        *error = L"标定历史路径过长。";
        return false;
    }
    /* Keep the original active profile as the first historical version. */
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(legacy) == INVALID_FILE_ATTRIBUTES) {
        wchar_t pattern[2300];
        WIN32_FIND_DATAW data;
        swprintf_s(pattern, _countof(pattern), L"%ls.*.history", path);
        HANDLE found = FindFirstFileW(pattern, &data);
        if (found != INVALID_HANDLE_VALUE) FindClose(found);
        else if (!CopyFileW(path, legacy, TRUE)) {
            *error = L"无法保存原标定的历史版本。";
            return false;
        }
    }
    if (!write_calibration(version, cal, true, error)) return false;
    if (write_calibration(path, cal, true, error)) return true;
    DeleteFileW(version);
    return false;
}

ProfileStatus calibration_profile_load(Calibration *out, const wchar_t *model, const wchar_t *serial)
{
    wchar_t path[2300];
    if (!profile_path(path, _countof(path), model, serial, false)) return PROFILE_INVALID;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        DWORD status = GetLastError();
        return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND
                   ? PROFILE_MISSING : PROFILE_INVALID;
    }
    Calibration candidate;
    const wchar_t *error;
    if (!read_calibration(path, &candidate, true, &error) ||
        !calibration_matches(&candidate, model, serial)) return PROFILE_INVALID;
    *out = candidate;
    return PROFILE_LOADED;
}

double calibration_at(const Calibration *cal, double pixel)
{
    if (pixel <= 0.0) return cal->nm[0];
    if (pixel >= CCD_POINTS - 1) return cal->nm[CCD_POINTS - 1];
    int lower = (int)pixel;
    return cal->nm[lower] + (pixel - lower) * (cal->nm[lower + 1] - cal->nm[lower]);
}


double calibration_pixel_at(const Calibration *cal, double wavelength, double left, double right)
{
    double start = calibration_at(cal, left);
    double end = calibration_at(cal, right);
    bool ascending = start < end;
    if (ascending ? wavelength <= start : wavelength >= start) return left;
    if (ascending ? wavelength >= end : wavelength <= end) return right;
    while (right - left > 1e-7) {
        double mid = (left + right) / 2.0;
        if ((calibration_at(cal, mid) < wavelength) == ascending) left = mid;
        else right = mid;
    }
    return (left + right) / 2.0;
}

const wchar_t *calibration_source(CalSource source)
{
    switch (source) {
    case CAL_PRESET: return L"设备预设";
    case CAL_FIT: return L"本地参考点拟合";
    case CAL_LINEAR: return L"本地线性系数";
    case CAL_IMPORT: return L"本地 CSV 导入";
    case CAL_ROLLBACK: return L"历史回滚";
    case CAL_TEMPORARY: return L"启动时临时载入";
    case CAL_AUTO_HG: return L"汞灯自动校准";
    default: return L"本地保存";
    }
}

bool calibration_quality(const Calibration *cal, LinearFit *quality, bool *has_r2)
{
    *has_r2 = false;
    if (!cal->valid) return false;
    if (cal->count >= 2) {
        const wchar_t *error;
        if (!calibration_fit(NULL, quality, cal->model, cal->serial, cal->reference, cal->count, &error))
            return false;
        *has_r2 = true;
        return true;
    }
    double slope = (cal->nm[CCD_POINTS - 1] - cal->nm[0]) / (CCD_POINTS - 1);
    for (int i = 1; i < CCD_POINTS - 1; ++i)
        if (fabs(cal->nm[i] - (cal->nm[0] + i * slope)) > 1e-9 * fmax(1.0, cal->nm[i])) return false;
    *quality = (LinearFit){ slope, cal->nm[0] - slope, 0.0, 0.0 };
    return true;
}

static int newer_first(const void *left, const void *right)
{
    const CalibrationVersion *a = left, *b = right;
    return (int)CompareFileTime(&b->modified, &a->modified);
}

size_t calibration_history(CalibrationVersion **out, const wchar_t *model, const wchar_t *serial)
{
    *out = NULL;
    wchar_t path[2300], pattern[2300];
    if (!profile_path(path, _countof(path), model, serial, false) ||
        swprintf_s(pattern, _countof(pattern), L"%ls.*.history", path) < 0) return 0;
    WIN32_FIND_DATAW data;
    HANDLE found = FindFirstFileW(pattern, &data);
    if (found == INVALID_HANDLE_VALUE) {
        WIN32_FILE_ATTRIBUTE_DATA info;
        if (!GetFileAttributesExW(path, GetFileExInfoStandard, &info)) return 0;
        CalibrationVersion *legacy = calloc(1, sizeof(*legacy));
        if (!legacy) return 0;
        wcscpy_s(legacy->path, _countof(legacy->path), path);
        legacy->modified = info.ftLastWriteTime;
        *out = legacy;
        return 1;
    }
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash) { FindClose(found); return 0; }
    slash[1] = 0;
    size_t count = 0, capacity = 0;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (count == capacity) {
            size_t size = capacity ? capacity * 2 : 16;
            CalibrationVersion *list = realloc(*out, size * sizeof(*list));
            if (!list) break;
            *out = list;
            capacity = size;
        }
        CalibrationVersion *item = &(*out)[count];
        if (swprintf_s(item->path, _countof(item->path), L"%ls%ls", path, data.cFileName) < 0) continue;
        item->modified = data.ftLastWriteTime;
        ++count;
    } while (FindNextFileW(found, &data));
    FindClose(found);
    if (count > 1) qsort(*out, count, sizeof(**out), newer_first);
    return count;
}

bool calibration_version_read(const CalibrationVersion *version, Calibration *out, const wchar_t **error)
{
    return read_calibration(version->path, out, true, error);
}
