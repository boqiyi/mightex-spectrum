/* Failure injection is compiled only into this regression executable. */
#include "output.h"
#include "xlsx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { NO_FAULT, RENAME_FAULT, CLOSE_FAULT, WRITE_FAULT, INITIAL_FAULT };
static int fault;
static size_t check_fwrite(const void *data, size_t size, size_t count, FILE *file)
{
    if (fault == INITIAL_FAULT) { SetLastError(ERROR_DISK_FULL); return 0; }
    return fwrite(data, size, count, file);
}
#define fwrite check_fwrite
#include "xlsx.c"
#undef fwrite

static BOOL WINAPI check_move(LPCWSTR from, LPCWSTR to, DWORD flags)
{
    if (fault == RENAME_FAULT && wcsstr(to, L".xlsx")) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return MoveFileExW(from, to, flags);
}

static bool check_frame(SpectrumWorkbook *book, const CameraView *frame, const char *timestamp)
{
    if (fault == WRITE_FAULT) { book->failed = true; SetLastError(ERROR_DISK_FULL); return false; }
    return xlsx_frame(book, frame, timestamp);
}

static bool check_close(SpectrumWorkbook *book)
{
    if (fault == CLOSE_FAULT) { book->failed = true; SetLastError(ERROR_DISK_FULL); }
    return xlsx_close(book);
}

#define MoveFileExW check_move
#define xlsx_frame check_frame
#define xlsx_close check_close
#include "output.c"
#undef MoveFileExW
#undef xlsx_frame
#undef xlsx_close

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "output check failed at %d: %s\n", __LINE__, #test); return 1; } } while (0)

static bool wait_state(OutputState state, unsigned frames)
{
    ULONGLONG until = GetTickCount64() + 5000;
    do {
        OutputView view;
        output_snapshot(&view);
        if (view.book.state == state && view.book.frames == frames) return true;
        Sleep(1);
    } while (GetTickCount64() < until);
    return false;
}

static unsigned le16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const unsigned char *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

/* Verify actual stored ZIP members, CRCs, all intensities, and frame metadata. */
static int check_workbook(const wchar_t *path, const CameraView *frame)
{
    FILE *file = NULL;
    CHECK(!_wfopen_s(&file, path, L"rb"));
    CHECK(!fseek(file, 0, SEEK_END));
    long length = ftell(file);
    CHECK(length > 22 && !fseek(file, 0, SEEK_SET));
    unsigned char *data = calloc((size_t)length + 1, 1);
    CHECK(data && fread(data, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    CHECK(le32(data + length - 22) == 0x06054b50u);
    size_t position = 0;
    unsigned parts = 0;
    while (position + 30 < (size_t)length && le32(data + position) == 0x04034b50u) {
        const unsigned char *header = data + position;
        size_t size = le32(header + 18), name_length = le16(header + 26);
        size_t begin = position + 30 + name_length + le16(header + 28);
        CHECK(le16(header + 8) == 0 && begin + size <= (size_t)length);
        uint32_t crc = 0xffffffffu;
        for (size_t i = begin; i < begin + size; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
        CHECK(~crc == le32(header + 14));
        char *xml = calloc(size + 1, 1);
        CHECK(xml);
        memcpy(xml, data + begin, size);
        if (name_length == strlen("xl/worksheets/sheet1.xml") &&
            !memcmp(header + 30, "xl/worksheets/sheet1.xml", name_length)) {
            const char *row = strstr(xml, "第 10 帧");
            CHECK(row);
            for (int i = 0; i < CCD_POINTS; ++i) {
                char value[40];
                sprintf_s(value, sizeof(value), "<c><v>%u</v></c>", (unsigned)frame->samples[i]);
                const char *cell = strstr(row, value);
                CHECK(cell && (i || cell > row));
                row = cell + strlen(value);
            }
            CHECK(!strncmp(row, "</row>", 6));
        }
        if (name_length == strlen("xl/worksheets/sheet2.xml") &&
            !memcmp(header + 30, "xl/worksheets/sheet2.xml", name_length)) {
            CHECK(strstr(xml, "TCN-1304-U") && strstr(xml, "FAULT-CHECK") && strstr(xml, "<v>10</v>"));
        }
        free(xml);
        position = begin + size;
        ++parts;
    }
    CHECK(parts == 6 && le32(data + position) == 0x02014b50u && le16(data + length - 12) == parts);
    free(data);
    return 0;
}

int wmain(void)
{
    wchar_t temp[MAX_PATH], root[MAX_PATH], folder[MAX_PATH], sentinel[MAX_PATH];
    CHECK(GetTempPathW(MAX_PATH, temp));
    swprintf_s(root, _countof(root), L"%lsMightexOutput-%lu-%llu", temp, GetCurrentProcessId(), GetTickCount64());
    CHECK(CreateDirectoryW(root, NULL));
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", root));
    swprintf_s(folder, _countof(folder), L"%ls\\recordings", root);
    CHECK(CreateDirectoryW(folder, NULL));
    SYSTEMTIME local = {.wYear = 2026, .wMonth = 12, .wDay = 8, .wHour = 12};
    FILETIME local_file, utc;
    CHECK(SystemTimeToFileTime(&local, &local_file) && LocalFileTimeToFileTime(&local_file, &utc));
    swprintf_s(sentinel, _countof(sentinel), L"%ls\\20261208-01.xlsx", folder);
    FILE *existing = NULL;
    CHECK(!_wfopen_s(&existing, sentinel, L"wb"));
    fputs("sentinel", existing);
    fclose(existing);
    CameraView frame = {.state = CAM_RUNNING, .frame_count = 10, .generation = 10,
        .session_frame_count = 1, .captured_at = utc, .frame_exposure_us = 10000};
    wcscpy_s(frame.model, 32, L"TCN-1304-U");
    wcscpy_s(frame.serial, 32, L"FAULT-CHECK");
    for (int i = 0; i < CCD_POINTS; ++i) frame.samples[i] = (uint16_t)(1000 + i);
    for (int scenario = RENAME_FAULT; scenario <= INITIAL_FAULT; ++scenario) {
        fault = scenario == INITIAL_FAULT ? INITIAL_FAULT : NO_FAULT;
        CHECK(output_open(false, root));
        uint64_t session = (uint64_t)scenario;
        CHECK(output_camera_session(session, true, true));
        frame.session_id = frame.active_session_id = session;
        output_frame(&frame);
        if (scenario != INITIAL_FAULT) {
            CHECK(wait_state(OUTPUT_ACTIVE, 1));
            fault = scenario;
            if (scenario == WRITE_FAULT) {
                ++frame.session_frame_count;
                output_frame(&frame);
            }
            output_camera_session(session, false, false);
        }
        CHECK(wait_state(OUTPUT_FAILED, scenario == INITIAL_FAULT ? 0 : 1));
        output_close();
        OutputView view;
        output_snapshot(&view);
        const OutputStatus *status = &view.book;
        CHECK(status->path[0] && GetFileAttributesW(status->path) != INVALID_FILE_ATTRIBUTES && status->error);
        CHECK(status->file_complete == (scenario == RENAME_FAULT));
        CHECK(status->saved_frames == (scenario == RENAME_FAULT ? 1u : 0u));
        if (scenario == RENAME_FAULT) {
            CHECK(status->error == ERROR_ACCESS_DENIED && check_workbook(status->path, &frame) == 0);
            CHECK(wcsstr(status->reason, L"命名失败"));
        } else {
            CHECK(wcsstr(status->detail, L"未完成") && !wcsstr(status->detail, L"已保存"));
        }
        printf("PASS: output failure %d retains %u written frames, complete=%d\n", scenario, status->frames, status->file_complete);
    }
    fault = NO_FAULT;
    CHECK(output_open(false, root) && output_camera_session(50, true, true));
    frame.session_id = frame.active_session_id = 50;
    frame.session_frame_count = 1;
    output_frame(&frame);
    output_camera_session(50, false, false);
    CHECK(wait_state(OUTPUT_DONE, 1));
    output_close();
    OutputView view;
    output_snapshot(&view);
    CHECK(wcsstr(view.book.path, L"20261208-02.xlsx") && check_workbook(view.book.path, &frame) == 0);
    char line[20];
    CHECK(!_wfopen_s(&existing, sentinel, L"rb") && fgets(line, sizeof(line), existing) && !strcmp(line, "sentinel"));
    fclose(existing);
    puts("PASS: valid ZIP members/CRCs, 3648 intensities, metadata and existing recording preserved");
    wchar_t live_folder[MAX_PATH], live_file[MAX_PATH];
    swprintf_s(live_folder, _countof(live_folder), L"%ls\\MightexSpectrum", root);
    CHECK(CreateDirectoryW(live_folder, NULL));
    swprintf_s(live_file, _countof(live_file), L"%ls\\live.csv", live_folder);
    CHECK(CreateDirectoryW(live_file, NULL));
    CHECK(output_open(true, root) && output_camera_session(70, true, false));
    output_live_rate(true);
    frame.session_id = frame.active_session_id = 70;
    output_frame(&frame);
    ULONGLONG deadline = GetTickCount64() + 5000;
    do {
        output_snapshot(&view);
        if (view.live_failed) break;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    CHECK(view.live_failed && view.live_errors && !wcscmp(view.live_path, live_file));
    output_live_rate(false);
    output_snapshot(&view);
    CHECK(view.live_failed);
    CHECK(RemoveDirectoryW(live_file));
    ++frame.session_frame_count;
    output_frame(&frame);
    deadline = GetTickCount64() + 5000;
    do {
        output_snapshot(&view);
        if (!view.live_failed) break;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    CHECK(!view.live_failed);
    output_camera_session(70, false, false);
    output_close();
    Spectrum live;
    CHECK(spectrum_read(live_file, &live) && live.frame.samples[0] == frame.samples[0]);
    puts("PASS: live CSV failure persists across rate switch and clears only after a successful write");
    wprintf(L"Output fixtures (isolated): %ls\n", root);
    return 0;
}
