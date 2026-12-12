#include "output.h"
#include "xlsx.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <errno.h>
#include <math.h>
#include <string.h>

#define FRAME_CSV "frame,captured_local,exposure_ms,model,serial,source,full_scale,sdk_saturation,pixel,wavelength_nm,intensity\n"
enum { QUEUE_SIZE = 128, WRITE_BOOK = 1, WRITE_BATCH = 2, WRITE_LIVE = 4 };
typedef struct {
    CameraView frame;
    unsigned targets;
    Calibration live_cal;
} Record;
typedef struct {
    OutputStatus status;
    Calibration cal;
    uint64_t session;
    wchar_t model[32], serial[32];
    wchar_t final[SPECTRUM_PATH], pending[SPECTRUM_PATH], folder[SPECTRUM_PATH];
    unsigned remaining;
    bool overflow, identity_changed, destination_error;
    FILE *csv;
    SpectrumWorkbook *xlsx;
    SYSTEMTIME first;
} Job;
static struct {
    SRWLOCK lock;
    HANDLE event, thread;
    bool closing, live, full_rate, live_pending, live_queued, live_failed, live_writing;
    wchar_t recording_root[SPECTRUM_PATH];
    uint64_t session;
    ULONGLONG next_live;
    unsigned live_errors;
    DWORD live_error;
    wchar_t live_path[SPECTRUM_PATH];
    Spectrum latest;
    Calibration map;
    Job book, batch;
    unsigned start, count;
    Record queue[QUEUE_SIZE];
} writer = { .lock = SRWLOCK_INIT };

static bool local_time(FILETIME utc, SYSTEMTIME *local, char stamp[40])
{
    FILETIME local_file;
    if (!FileTimeToLocalFileTime(&utc, &local_file) || !FileTimeToSystemTime(&local_file, local)) return false;
    sprintf_s(stamp, 40, "%04u-%02u-%02uT%02u:%02u:%02u.%03u", local->wYear, local->wMonth, local->wDay,
              local->wHour, local->wMinute, local->wSecond, local->wMilliseconds);
    return true;
}

static bool csv_frame(FILE *file, const Spectrum *spectrum, double low, double high)
{
    const CameraView *frame = &spectrum->frame;
    SYSTEMTIME time;
    char stamp[40], model[100], serial[100], prefix[360];
    if (!local_time(frame->captured_at, &time, stamp) ||
        !WideCharToMultiByte(CP_UTF8, 0, frame->model, -1, model, sizeof(model), NULL, NULL) ||
        !WideCharToMultiByte(CP_UTF8, 0, frame->serial, -1, serial, sizeof(serial), NULL, NULL))
        return false;
    if (strpbrk(model, ",\r\n\"") || strpbrk(serial, ",\r\n\"")) return false;
    sprintf_s(prefix, sizeof(prefix), "%llu,%s,%.1f,%s,%s,%s,%u,%u,", frame->frame_count, stamp,
              frame->frame_exposure_us / 1000.0, model, serial,
              frame->simulated ? "demo" : "device", frame->full_scale, (unsigned)frame->saturated);
    bool calibrated = calibration_matches(&spectrum->cal, frame->model, frame->serial);
    bool any = false;
    for (int i = 0; i < CCD_POINTS; ++i) {
        if (calibrated) {
            double wavelength = spectrum->cal.nm[i];
            if (wavelength < low || wavelength > high) continue;
            if (fprintf(file, "%s%d,%.17g,%u\n", prefix, i + 1, wavelength, (unsigned)frame->samples[i]) < 0)
                return false;
        } else if (fprintf(file, "%s%d,,%u\n", prefix, i + 1, (unsigned)frame->samples[i]) < 0) {
            return false;
        }
        any = true;
    }
    return any;
}

static bool temporary_name(const wchar_t *path, wchar_t pending[SPECTRUM_PATH])
{
    static volatile LONG sequence;
    wchar_t absolute[SPECTRUM_PATH], *name;
    DWORD length = GetFullPathNameW(path, _countof(absolute), absolute, &name);
    if (!length || length >= _countof(absolute) || !name || !*name) return false;
    return _snwprintf_s(pending, SPECTRUM_PATH, _TRUNCATE, L"%.*ls.spectrum-%lu-%llu-%ld.tmp",
                        (int)(name - absolute), absolute, GetCurrentProcessId(), GetTickCount64(),
                        InterlockedIncrement(&sequence)) > 0 && _wcsicmp(pending, absolute);
}

static FILE *temporary(const wchar_t *path, wchar_t pending[SPECTRUM_PATH])
{
    if (!temporary_name(path, pending)) return NULL;
    FILE *file = NULL;
    if (_wfopen_s(&file, pending, L"wbx")) return NULL;
    setvbuf(file, NULL, _IOFBF, 128 * 1024);
    return file;
}

static bool publish(FILE *file, const wchar_t *pending, const wchar_t *path, bool success)
{
    if (fclose(file)) success = false;
    if (success && MoveFileExW(pending, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(pending);
    return false;
}

bool spectrum_write_xlsx(const wchar_t *path, const Spectrum *spectrum)
{
    wchar_t pending[SPECTRUM_PATH];
    SYSTEMTIME time;
    char stamp[40];
    if (!path || !*path || !spectrum || !spectrum->frame.frame_count ||
        !local_time(spectrum->frame.captured_at, &time, stamp) || !temporary_name(path, pending)) return false;

    const CameraView *frame = &spectrum->frame;
    const Calibration *cal = calibration_matches(&spectrum->cal, frame->model, frame->serial) ? &spectrum->cal : NULL;
    SpectrumWorkbook *book = xlsx_open(pending, cal);
    if (!book) return false;
    bool written = xlsx_frame(book, frame, stamp);
    bool closed = xlsx_close(book);
    if (written && closed && MoveFileExW(pending, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(pending);
    return false;
}

bool spectrum_write(const wchar_t *path, const Spectrum *spectrum, double low, double high)
{
    wchar_t pending[SPECTRUM_PATH];
    FILE *file = temporary(path, pending);
    if (!file) return false;
    bool success = fputs(FRAME_CSV, file) >= 0 && csv_frame(file, spectrum, low, high);
    return publish(file, pending, path, success);
}

bool output_parse_count(const wchar_t *text, unsigned *out)
{
    if (*text < L'0' || *text > L'9') return false;
    wchar_t *end;
    unsigned long n = wcstoul(text, &end, 10);
    if (*end || !n || n > 1000000) return false;
    *out = n;
    return true;
}

static bool uint_field(const char *str, unsigned limit, unsigned *out)
{
    if (*str < '0' || *str > '9') return false;
    char *end;
    unsigned long value = strtoul(str, &end, 10);
    if (*end || value > limit) return false;
    *out = value;
    return true;
}

bool spectrum_read(const wchar_t *path, Spectrum *spectrum)
{
    FILE *file = NULL;
    if (_wfopen_s(&file, path, L"rt")) return false;
    Spectrum result = {0};
    char line[500], saved[350] = {0};
    bool valid = fgets(line, sizeof(line), file) && !strcmp(line, FRAME_CSV);
    int direction = 0;
    for (unsigned i = 0; valid && i < CCD_POINTS; ++i) {
        if (!fgets(line, sizeof(line), file)) { valid = false; break; }
        char *newline = strchr(line, '\n');
        if (!newline) { valid = false; break; }
        *newline = 0;
        char *fields[11] = {line};
        for (int j = 1; j < 11; ++j) {
            char *comma = strchr(fields[j - 1], ',');
            if (!comma) { valid = false; break; }
            *comma = 0;
            fields[j] = comma + 1;
        }
        if (!valid) break;
        unsigned pixel, value;
        if (!uint_field(fields[8], CCD_POINTS, &pixel) || pixel != i + 1 ||
            !uint_field(fields[10], UINT16_MAX, &value)) { valid = false; break; }
        result.frame.samples[i] = (uint16_t)value;
        char meta[350];
        int length = snprintf(meta, sizeof(meta), "%s,%s,%s,%s,%s,%s,%s,%s", fields[0], fields[1],
                              fields[2], fields[3], fields[4], fields[5], fields[6], fields[7]);
        if (length < 0 || length >= sizeof(meta)) {
            valid = false; break;
        }
        if (!i) {
            strcpy_s(saved, sizeof(saved), meta);
            wchar_t exposure[32];
            valid = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[3], -1, result.frame.model, 32) &&
                result.frame.model[0] &&
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[4], -1, result.frame.serial, 32) &&
                result.frame.serial[0] &&
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[2], -1, exposure, 32) &&
                (parse_exposure(exposure, &result.frame.frame_exposure_us) || !wcscmp(exposure, L"0.0")) &&
                (!strcmp(fields[5], "device") || !strcmp(fields[5], "demo"));
            result.frame.simulated = !strcmp(fields[5], "demo");
            result.cal.valid = fields[9][0] != 0;
        } else if (strcmp(meta, saved)) valid = false;
        if (result.cal.valid) {
            char *end;
            double wavelength = strtod(fields[9], &end);
            if (*end || end == fields[9] || !isfinite(wavelength) || wavelength <= 0) valid = false;
            result.cal.nm[i] = wavelength;
            if (i) {
                int step = wavelength > result.cal.nm[i - 1] ? 1 : wavelength < result.cal.nm[i - 1] ? -1 : 0;
                if (!step || (direction && direction != step)) valid = false;
                direction = step;
            }
        } else if (fields[9][0]) valid = false;
    }
    valid = valid && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (valid) {
        wcscpy_s(result.cal.model, _countof(result.cal.model), result.frame.model);
        wcscpy_s(result.cal.serial, _countof(result.cal.serial), result.frame.serial);
        result.frame.frame_count = 1;
        *spectrum = result;
    }
    return valid;
}

bool spectrum_compare(const wchar_t *path, const Spectrum *current, const Spectrum *reference, unsigned *rows)
{
    bool wave = current->cal.valid && reference->cal.valid;
    if (current->frame.simulated != reference->frame.simulated ||
        (!wave && (_wcsicmp(current->frame.model, reference->frame.model) ||
                   _wcsicmp(current->frame.serial, reference->frame.serial)))) return false;
    wchar_t pending[SPECTRUM_PATH];
    FILE *file = temporary(path, pending);
    if (!file) return false;
    *rows = 0;
    const double *ref = reference->cal.nm;
    const uint16_t *counts = reference->frame.samples;
    double low = fmin(ref[0], ref[CCD_POINTS - 1]), high = fmax(ref[0], ref[CCD_POINTS - 1]);
    fputs("pixel,wavelength_nm,current_intensity,reference_pixel_left,reference_intensity_left,reference_pixel_right,reference_intensity_right,reference_aligned_intensity,delta_intensity,alignment,current_exposure_ms,reference_exposure_ms,exposure_status,source\n", file);
    for (int i = 0; i < CCD_POINTS; ++i) {
        double wavelength = current->cal.nm[i], pixel = i;
        if (wave) {
            if (wavelength < low || wavelength > high) continue;
            pixel = calibration_pixel_at(&reference->cal, wavelength, 0, CCD_POINTS - 1);
        }
        int left = (int)floor(pixel), right = (int)ceil(pixel);
        double baseline = counts[left] + (counts[right] - (double)counts[left]) * (pixel - left);
        char nm[40] = "";
        if (current->cal.valid) sprintf_s(nm, sizeof(nm), "%.17g", wavelength);
        const CameraView *a = &current->frame, *b = &reference->frame;
        const char *exposure = !a->frame_exposure_us || !b->frame_exposure_us ? "unknown" :
            a->frame_exposure_us == b->frame_exposure_us ? "same" : "different";
        fprintf(file, "%d,%s,%u,%d,%u,%d,%u,%.12g,%.12g,%s,%.1f,%.1f,%s,%s\n", i + 1, nm,
                (unsigned)a->samples[i], left + 1, (unsigned)counts[left], right + 1, (unsigned)counts[right],
                baseline, a->samples[i] - baseline, wave ? "wavelength_linear" : "pixel",
                a->frame_exposure_us / 1000.0, b->frame_exposure_us / 1000.0, exposure,
                a->simulated ? "demo" : "device");
        ++*rows;
    }
    return publish(file, pending, path, *rows && !ferror(file));
}

bool spectrum_residuals(const wchar_t *path, const Calibration *cal)
{
    if (!cal->valid || !cal->count) return false;
    wchar_t pending[SPECTRUM_PATH];
    FILE *file = temporary(path, pending);
    if (!file) return false;
    fputs("reference_nm,pixel,predicted_nm,residual_nm\n", file);
    for (int i = 0; i < cal->count; ++i) {
        const ReferencePoint *point = &cal->reference[i];
        double predicted = cal->nm[point->pixel - 1];
        fprintf(file, "%.17g,%d,%.17g,%.17g\n", point->wavelength, point->pixel,
                predicted, point->wavelength - predicted);
    }
    return publish(file, pending, path, !ferror(file));
}

static bool status_active(const Job *job)
{
    return job->status.state == OUTPUT_ACTIVE || job->status.state == OUTPUT_FINISHING;
}

static void mark_finishing(Job *job)
{
    if (job->status.state == OUTPUT_ACTIVE) job->status.state = OUTPUT_FINISHING;
}

bool output_camera_session(uint64_t session, bool starting, bool record)
{
    if (!session && (starting || record)) return false;
    AcquireSRWLockExclusive(&writer.lock);
    bool accepted = true;
    if (!session) {
        if (writer.event && writer.batch.status.state == OUTPUT_ACTIVE && !writer.batch.session) {
            mark_finishing(&writer.batch);
            SetEvent(writer.event);
        }
    } else if (starting) {
        if (!writer.event || writer.closing) {
            accepted = !record;
        } else if (writer.session || (record && status_active(&writer.book))) {
            accepted = false;
        } else {
            writer.session = session;
            writer.next_live = 0;
            if (record) {
                writer.book = (Job){ .cal = writer.map, .session = session };
                writer.book.status.state = OUTPUT_ACTIVE;
            }
            if (writer.batch.status.state == OUTPUT_ACTIVE && !writer.batch.session)
                writer.batch.session = session;
        }
    } else if (writer.session == session) {
        writer.session = 0;
        if (writer.book.session == session) mark_finishing(&writer.book);
        if (writer.batch.session == session) mark_finishing(&writer.batch);
        if (writer.live_pending) writer.live_queued = true;
        SetEvent(writer.event);
    }
    ReleaseSRWLockExclusive(&writer.lock);
    return accepted;
}

static bool job_accepts(Job *job, const CameraView *frame)
{
    if (job->status.state != OUTPUT_ACTIVE || job->session != frame->session_id) return false;
    if (!frame->model[0] || !frame->serial[0] ||
        (job->model[0] && (_wcsicmp(job->model, frame->model) || _wcsicmp(job->serial, frame->serial)))) {
        job->identity_changed = true;
        mark_finishing(job);
        SetEvent(writer.event);
        return false;
    }
    if (!job->model[0]) {
        wcscpy_s(job->model, _countof(job->model), frame->model);
        wcscpy_s(job->serial, _countof(job->serial), frame->serial);
        if (!calibration_matches(&job->cal, frame->model, frame->serial)) job->cal.valid = false;
    }
    return true;
}

void output_frame(const CameraView *frame)
{
    if (frame->simulated) return;
    AcquireSRWLockExclusive(&writer.lock);
    if (!writer.event || writer.closing || !frame->session_id || frame->session_id != writer.session) goto done;
    unsigned targets = 0;
    if (job_accepts(&writer.book, frame)) targets |= WRITE_BOOK;
    if (job_accepts(&writer.batch, frame)) targets |= WRITE_BATCH;
    if (writer.live && writer.full_rate) targets |= WRITE_LIVE;
    if (targets && writer.count == QUEUE_SIZE) {
        if (targets & WRITE_BOOK) { writer.book.overflow = true; mark_finishing(&writer.book); }
        if (targets & WRITE_BATCH) { writer.batch.overflow = true; mark_finishing(&writer.batch); }
        if (targets & WRITE_LIVE) { ++writer.live_errors; writer.live_failed = true; writer.live_error = ERROR_NOT_ENOUGH_QUOTA; }
        targets = 0;
    }
    if (targets) {
        Record *entry = &writer.queue[(writer.start + writer.count) % QUEUE_SIZE];
        entry->frame = *frame;
        entry->targets = targets;
        if (targets & WRITE_LIVE) entry->live_cal = writer.map;
        ++writer.count;
        if ((targets & WRITE_BATCH) && !--writer.batch.remaining) mark_finishing(&writer.batch);
    }
    if (writer.live && !writer.full_rate) {
        ULONGLONG now = GetTickCount64();
        writer.latest.frame = *frame;
        writer.latest.cal = writer.map;
        writer.live_pending = true;
        if (now >= writer.next_live) {
            writer.live_queued = true;
            writer.next_live = now + 1000;
        }
    }
    if (targets || writer.live_queued || writer.count) SetEvent(writer.event);
done:
    ReleaseSRWLockExclusive(&writer.lock);
}

static bool ensure_directory(const wchar_t *path)
{
    if (CreateDirectoryW(path, NULL)) return true;
    if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static bool book_destination(Job *job, const SYSTEMTIME *time)
{
    job->first = *time;
    if (writer.recording_root[0]) {
        if (swprintf_s(job->folder, _countof(job->folder), L"%ls\\recordings", writer.recording_root) < 0)
            return false;
    } else {
        DWORD length = GetModuleFileNameW(NULL, job->folder, _countof(job->folder));
        if (!length || length >= _countof(job->folder)) return false;
        wchar_t *name = wcsrchr(job->folder, L'\\');
        if (!name || wcscpy_s(name + 1, _countof(job->folder) - (size_t)(name + 1 - job->folder),
                              L"recordings")) return false;
    }
    wchar_t path[SPECTRUM_PATH];
    return ensure_directory(job->folder) &&
        _snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\recording.xlsx", job->folder) > 0 &&
        temporary_name(path, job->pending);
}

static bool publish_book(Job *job)
{
    const SYSTEMTIME *time = &job->first;
    wchar_t prefix[24], pattern[SPECTRUM_PATH];
    int length = swprintf_s(prefix, _countof(prefix), L"%04u%02u%02u-", time->wYear, time->wMonth, time->wDay);
    if (length < 0 || _snwprintf_s(pattern, _countof(pattern), _TRUNCATE, L"%ls\\%ls*.xlsx", job->folder, prefix) < 0)
        return false;
    WIN32_FIND_DATAW entry;
    HANDLE found = FindFirstFileW(pattern, &entry);
    unsigned last = 0;
    if (found != INVALID_HANDLE_VALUE) {
        do {
            wchar_t *ext;
            if (_wcsnicmp(entry.cFileName, prefix, (size_t)length) || entry.cFileName[length] < L'0' ||
                entry.cFileName[length] > L'9' || (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            unsigned long number = wcstoul(entry.cFileName + length, &ext, 10);
            if (!_wcsicmp(ext, L".xlsx") && number > last) last = number;
        } while (FindNextFileW(found, &entry));
        DWORD error = GetLastError();
        FindClose(found);
        if (error != ERROR_NO_MORE_FILES) return false;
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    if (last >= 1000000) return false;
    for (unsigned serial = last + 1; serial <= 1000000; ++serial) {
        if (_snwprintf_s(job->final, _countof(job->final), _TRUNCATE, L"%ls\\%ls%02u.xlsx", job->folder, prefix, serial) < 0)
            return false;
        if (MoveFileExW(job->pending, job->final, MOVEFILE_WRITE_THROUGH)) return true;
        if (GetLastError() != ERROR_ALREADY_EXISTS && GetLastError() != ERROR_FILE_EXISTS) return false;
    }
    return false;
}

static void finish_job(Job *job, bool book, bool failed)
{
    DWORD error = failed ? GetLastError() : ERROR_SUCCESS;
    AcquireSRWLockExclusive(&writer.lock);
    mark_finishing(job);
    unsigned frames = job->status.frames;
    bool overflow = job->overflow;
    bool identity_changed = job->identity_changed;
    bool incomplete = overflow || identity_changed || (!book && job->remaining);
    ReleaseSRWLockExclusive(&writer.lock);
    bool saved = false, complete = false, retained = false, close_failed = false;
    SetLastError(ERROR_SUCCESS);
    if (book && job->xlsx) {
        complete = xlsx_close(job->xlsx);
        job->xlsx = NULL;
        close_failed = !complete;
        if (close_failed && GetLastError()) error = GetLastError();
        if (complete && frames) {
            saved = publish_book(job);
            if (!saved) error = GetLastError();
        }
        /* A failed rename must never destroy a closed workbook. An unfinished
           workbook is also retained, but cannot be advertised as readable. */
        if (!saved) {
            retained = GetFileAttributesW(job->pending) != INVALID_FILE_ATTRIBUTES;
            if (!frames && !failed && complete && retained) {
                DeleteFileW(job->pending);
                retained = false;
            }
        }
    }
    if (book && !saved && !retained && job->pending[0])
        retained = GetFileAttributesW(job->pending) != INVALID_FILE_ATTRIBUTES;
    if (!book && job->csv) {
        saved = publish(job->csv, job->pending, job->final, frames && !failed && !incomplete);
        job->csv = NULL;
        complete = saved;
        if (!saved && !incomplete) error = GetLastError();
    }
    AcquireSRWLockExclusive(&writer.lock);
    OutputStatus *status = &job->status;
    unsigned target = book ? WRITE_BOOK : WRITE_BATCH;
    for (unsigned i = 0; i < writer.count; ++i)
        writer.queue[(writer.start + i) % QUEUE_SIZE].targets &= ~target;
    status->state = failed || incomplete || close_failed || (frames && !saved) ? OUTPUT_FAILED : OUTPUT_DONE;
    status->file_complete = complete && (saved || retained);
    status->saved_frames = status->file_complete ? frames : 0;
    status->error = status->state == OUTPUT_FAILED ? (error ? error : ERROR_WRITE_FAULT) : ERROR_SUCCESS;
    wcscpy_s(status->path, _countof(status->path), saved ? job->final : retained ? job->pending : book ? L"" : job->final);
    const wchar_t *reason = job->destination_error
        ? L"无法创建工作簿，请检查 recordings 文件夹的权限和磁盘空间。"
        : close_failed ? L"工作簿封装失败，残留文件未完成，不能保证恢复。"
        : complete && retained ? L"工作簿已完整封装，但正式命名失败；临时工作簿已保留，请复制到可写位置并改为 .xlsx 后打开。"
        : overflow ? L"写入速度跟不上采集，已结束本次输出。"
        : identity_changed ? L"设备身份改变，已结束本次输出。"
        : !book && incomplete ? L"未收到足够帧，未生成完整 CSV；原有同名文件未被替换。"
        : failed ? L"文件写入失败，请检查磁盘空间、权限或文件占用。"
        : frames && !saved ? L"文件结算失败，请检查磁盘、目录权限或文件占用。"
        : !frames ? L"录制已结束，未收到帧。" : L"输出完成。";
    wcscpy_s(status->reason, _countof(status->reason), reason);
    if (saved) {
        const wchar_t *name = wcsrchr(job->final, L'\\');
        swprintf_s(status->detail, _countof(status->detail), L"%ls %u 帧 · %.118ls",
                   status->state == OUTPUT_FAILED ? L"录制失败，已保留完整文件" : L"已保存",
                   frames, name ? name + 1 : job->final);
    } else if (retained) {
        swprintf_s(status->detail, _countof(status->detail), L"%ls · 已写入 %u 帧；数据输出 → 状态详情查看路径。",
                   complete ? L"正式命名失败，完整临时工作簿已保留" : L"工作簿未完成，残留文件已保留，不能保证恢复", frames);
    } else if (status->state == OUTPUT_FAILED) {
        swprintf_s(status->detail, _countof(status->detail), L"%.140ls · 已写入 %u 帧；无完整输出文件。", reason, frames);
    } else {
        wcscpy_s(status->detail, _countof(status->detail), reason);
    }
    ReleaseSRWLockExclusive(&writer.lock);
}

static void write_job(Job *job, bool book, const CameraView *frame)
{
    AcquireSRWLockShared(&writer.lock);
    bool active = status_active(job);
    ReleaseSRWLockShared(&writer.lock);
    if (!active) return;
    bool success;
    SetLastError(ERROR_SUCCESS);
    if (book) {
        SYSTEMTIME local;
        char stamp[40];
        success = local_time(frame->captured_at, &local, stamp);
        if (success && !job->xlsx) {
            if (book_destination(job, &local)) job->xlsx = xlsx_open(job->pending, &job->cal);
            job->destination_error = job->xlsx == NULL;
        }
        success = success && job->xlsx && xlsx_frame(job->xlsx, frame, stamp);
    } else {
        if (!job->csv) {
            job->csv = temporary(job->final, job->pending);
            if (!job->csv || fputs(FRAME_CSV, job->csv) < 0) {
                finish_job(job, false, true);
                return;
            }
        }
        Spectrum spectrum = { .frame = *frame, .cal = job->cal };
        success = csv_frame(job->csv, &spectrum, -INFINITY, INFINITY);
    }
    if (!success) { finish_job(job, book, true); return; }
    AcquireSRWLockExclusive(&writer.lock);
    ++job->status.frames;
    ReleaseSRWLockExclusive(&writer.lock);
}

static DWORD WINAPI output_worker(void *unused)
{
    (void)unused;
    for (;;) {
        WaitForSingleObject(writer.event, INFINITE);
        for (;;) {
            Record record = {0};
            Spectrum live;
            bool snapshot = false, dequeued = false, finish_book = false, finish_batch = false, exit = false;
            AcquireSRWLockExclusive(&writer.lock);
            if (writer.count) {
                record = writer.queue[writer.start];
                dequeued = true;
                writer.start = (writer.start + 1) % QUEUE_SIZE;
                --writer.count;
            }
            if (!dequeued && writer.live_queued) {
                live = writer.latest;
                snapshot = true;
                writer.live_queued = false;
                writer.live_pending = false;
            }
            writer.live_writing = snapshot || (record.targets & WRITE_LIVE);
            unsigned pending = record.targets;
            for (unsigned i = 0; i < writer.count && (pending & (WRITE_BOOK | WRITE_BATCH)) != (WRITE_BOOK | WRITE_BATCH); ++i)
                pending |= writer.queue[(writer.start + i) % QUEUE_SIZE].targets;
            finish_book = !(pending & WRITE_BOOK) && writer.book.status.state == OUTPUT_FINISHING;
            finish_batch = !(pending & WRITE_BATCH) && writer.batch.status.state == OUTPUT_FINISHING;
            exit = !dequeued && writer.closing;
            ReleaseSRWLockExclusive(&writer.lock);
            if (record.targets & WRITE_BOOK) write_job(&writer.book, true, &record.frame);
            if (record.targets & WRITE_BATCH) write_job(&writer.batch, false, &record.frame);
            if (record.targets & WRITE_LIVE) {
                live.frame = record.frame;
                live.cal = record.live_cal;
                snapshot = true;
            }
            if (snapshot) SetLastError(ERROR_SUCCESS);
            if (snapshot && !spectrum_write(writer.live_path, &live, -INFINITY, INFINITY)) {
                AcquireSRWLockExclusive(&writer.lock);
                ++writer.live_errors;
                writer.live_failed = true;
                writer.live_error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
                ReleaseSRWLockExclusive(&writer.lock);
            } else if (snapshot) {
                AcquireSRWLockExclusive(&writer.lock);
                writer.live_failed = false;
                writer.live_error = ERROR_SUCCESS;
                ReleaseSRWLockExclusive(&writer.lock);
            }
            if (finish_book) finish_job(&writer.book, true, false);
            if (finish_batch) finish_job(&writer.batch, false, false);
            if (exit) return 0;
            if (!dequeued && !snapshot && !finish_book && !finish_batch) break;
        }
    }
}

bool output_open(bool live, const wchar_t *recording_root)
{
    if (writer.event) return false;
    writer.closing = writer.full_rate = writer.live_pending = writer.live_queued = writer.live_failed = false;
    writer.live_writing = false;
    writer.session = writer.next_live = 0;
    writer.live_errors = writer.start = writer.count = 0;
    writer.live_error = ERROR_SUCCESS;
    writer.live_path[0] = 0;
    writer.book = (Job){0};
    writer.batch = (Job){0};
    writer.map = (Calibration){0};
    if (wcscpy_s(writer.recording_root, _countof(writer.recording_root), recording_root ? recording_root : L""))
        return false;
    writer.live = live;
    if (writer.live) {
        wchar_t folder[SPECTRUM_PATH];
        DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", folder, _countof(folder));
        if (!length || length >= _countof(folder) - 30) writer.live = false;
        if (writer.live) {
            wcscat_s(folder, _countof(folder), L"\\MightexSpectrum");
            writer.live = ensure_directory(folder);
        }
        if (writer.live) swprintf_s(writer.live_path, _countof(writer.live_path), L"%ls\\live.csv", folder);
        else { ++writer.live_errors; writer.live_failed = true; writer.live_error = GetLastError(); }
    }
    writer.event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!writer.event) return false;
    writer.thread = CreateThread(NULL, 0, output_worker, NULL, 0, NULL);
    if (writer.thread) return true;
    CloseHandle(writer.event);
    writer.event = NULL;
    return false;
}

void output_map(const Calibration *cal)
{
    AcquireSRWLockExclusive(&writer.lock);
    writer.map = *cal;
    ReleaseSRWLockExclusive(&writer.lock);
}

void output_live_rate(bool every_frame)
{
    AcquireSRWLockExclusive(&writer.lock);
    writer.full_rate = every_frame;
    writer.next_live = 0;
    writer.live_pending = writer.live_queued = false;
    writer.live_errors = 0;
    ReleaseSRWLockExclusive(&writer.lock);
}

bool output_batch(const wchar_t *path, unsigned frames)
{
    if (!frames || !path || !*path || wcslen(path) >= SPECTRUM_PATH - 64) return false;
    wchar_t absolute[SPECTRUM_PATH];
    DWORD length = GetFullPathNameW(path, _countof(absolute), absolute, NULL);
    if (!length || length >= _countof(absolute) - 64) return false;
    AcquireSRWLockExclusive(&writer.lock);
    bool start = writer.event && !writer.closing && !status_active(&writer.batch);
    if (start) {
        writer.batch = (Job){ .cal = writer.map, .session = writer.session, .remaining = frames };
        wcscpy_s(writer.batch.final, _countof(writer.batch.final), absolute);
        wcscpy_s(writer.batch.status.path, _countof(writer.batch.status.path), absolute);
        writer.batch.status.state = OUTPUT_ACTIVE;
    }
    ReleaseSRWLockExclusive(&writer.lock);
    return start;
}

void output_stop(void)
{
    AcquireSRWLockExclusive(&writer.lock);
    mark_finishing(&writer.book);
    mark_finishing(&writer.batch);
    if (writer.live_pending) writer.live_queued = true;
    if (writer.event) SetEvent(writer.event);
    ReleaseSRWLockExclusive(&writer.lock);
}

void output_snapshot(OutputView *view)
{
    AcquireSRWLockShared(&writer.lock);
    *view = (OutputView){.book = writer.book.status, .batch = writer.batch.status,
        .writing = writer.count || writer.live_queued || writer.live_writing,
        .live_errors = writer.live_errors, .live_failed = writer.live_failed, .live_error = writer.live_error};
    wcscpy_s(view->live_path, _countof(view->live_path), writer.live_path);
    ReleaseSRWLockShared(&writer.lock);
}

void output_close(void)
{
    if (!writer.thread) return;
    AcquireSRWLockExclusive(&writer.lock);
    writer.closing = true;
    writer.session = 0;
    mark_finishing(&writer.book);
    mark_finishing(&writer.batch);
    if (writer.live_pending) writer.live_queued = true;
    SetEvent(writer.event);
    ReleaseSRWLockExclusive(&writer.lock);
    WaitForSingleObject(writer.thread, INFINITE);
    AcquireSRWLockExclusive(&writer.lock);
    CloseHandle(writer.thread);
    CloseHandle(writer.event);
    writer.thread = writer.event = NULL;
    ReleaseSRWLockExclusive(&writer.lock);
}
