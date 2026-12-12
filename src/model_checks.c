/* Offline integration: real Win32 controls, native exporters and the isolated local worker.
   This executable is built only in a private disposable model-checks directory. */
#include "model_job.h"
static UINT test_dpi = 96;
static UINT WINAPI check_dpi(HWND w) { (void)w; return test_dpi; }
#define GetDpiForWindow check_dpi
#include "model_dialog.c"
#include "output.c" /* use the exact batch CSV encoder as well as the public exporters */
#include <shlobj.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); return false; } } while (0)

static bool make_sample(const wchar_t *folder, int i)
{
    wchar_t path[SPECTRUM_PATH];
    CHECK(CreateDirectoryW(folder, NULL));
    swprintf_s(path, _countof(path), L"%ls\\3 0_4 45.%ls", folder, i <= 2 ? L"xlsx" : L"csv");
    Spectrum s = {0};
    const wchar_t *error = NULL;
    CameraView *f = &s.frame;
    wcscpy_s(f->model, _countof(f->model), L"TCN-1304-U");
    wcscpy_s(f->serial, _countof(f->serial), L"DEMO-01");
    CHECK(calibration_linear(&s.cal, f->model, f->serial, L"300", L"0.2", &error));
    f->simulated = true;
    f->frame_count = 1;
    f->frame_exposure_us = 10000;
    GetSystemTimeAsFileTime(&f->captured_at);
    for (int k = 0; k < CCD_POINTS; k++) f->samples[k] = (uint16_t)(300 + 15 * i + (k % 2) * (i % 6) * 28);
    if (i == 1) return spectrum_write_xlsx(path, &s);
    if (i == 2) {
        SpectrumWorkbook *book = xlsx_open(path, &s.cal);
        CHECK(book);
        bool ok = xlsx_frame(book, f, "2026-12-12T00:00:01.000");
        f->frame_count++;
        ok = ok && xlsx_frame(book, f, "2026-12-12T00:00:02.000");
        return xlsx_close(book) && ok;
    }
    if (i == 3) return spectrum_write(path, &s, -INFINITY, INFINITY);
    if (i == 4) {
        FILE *out;
        CHECK(!_wfopen_s(&out, path, L"wbx"));
        bool ok = fputs(FRAME_CSV, out) >= 0 && csv_frame(out, &s, -INFINITY, INFINITY);
        f->frame_count++;
        ok = ok && csv_frame(out, &s, -INFINITY, INFINITY);
        return !fclose(out) && ok;
    }
    return spectrum_write(path, &s, s.cal.nm[3], s.cal.nm[24]);
}

static bool drop_path(Dialog *d, const wchar_t *path)
{
    size_t n = wcslen(path) + 2;
    HGLOBAL handle = GlobalAlloc(GHND, sizeof(DROPFILES) + n * sizeof(wchar_t));
    DROPFILES *drop = GlobalLock(handle);
    CHECK(drop);
    drop->pFiles = sizeof(*drop);
    drop->fWide = TRUE;
    wcscpy_s((wchar_t *)(drop + 1), n, path);
    GlobalUnlock(handle);
    SendMessageW(d->window, WM_DROPFILES, (WPARAM)handle, 0);
    return d->job.process != NULL;
}

static bool wait_job(Dialog *d)
{
    CHECK(d->job.process);
    ULONGLONG end = GetTickCount64() + 40000;
    while (d->job.process) {
        CHECK(GetTickCount64() < end);
        Sleep(30);
        SendMessageW(d->window, WM_TIMER, TIMER_JOB, 0);
    }
    return true;
}

static bool check_layout(Dialog *d)
{
    const UINT scales[] = {96, 120, 144, 192};
    HWND w = d->window;
    for (size_t i = 0; i < _countof(scales); i++) {
        test_dpi = scales[i];
        for (int extra = 0; extra <= 320; extra += 320) {
            RECT bounds = outer(d, MIN_W + extra, MIN_H + extra);
            SetWindowPos(w, NULL, 0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            arrange(d);
            RECT client;
            GetClientRect(w, &client);
            MapWindowPoints(w, NULL, (POINT *)&client, 2);
            for (HWND a = GetWindow(w, GW_CHILD); a; a = GetWindow(a, GW_HWNDNEXT)) {
                if (!(GetWindowLongW(a, GWL_STYLE) & WS_VISIBLE)) continue;
                RECT r, other, hit;
                GetWindowRect(a, &r);
                CHECK(IntersectRect(&hit, &r, &client) && EqualRect(&hit, &r));
                for (HWND b = GetWindow(a, GW_HWNDNEXT); b; b = GetWindow(b, GW_HWNDNEXT)) {
                    if (!(GetWindowLongW(b, GWL_STYLE) & WS_VISIBLE)) continue;
                    GetWindowRect(b, &other);
                    if (IntersectRect(&hit, &r, &other)) {
                        fprintf(stderr, "overlap: %d and %d at %u DPI\n", GetDlgCtrlID(a), GetDlgCtrlID(b), test_dpi);
                        return false;
                    }
                }
            }
        }
    }
    test_dpi = 96;
    arrange(d);
    return true;
}

static bool check_flow(Dialog *d)
{
    HWND w = d->window;
    CHECK(w && !IsWindowEnabled(control(d, IDOK)) && check_layout(d));
    wchar_t batch[SPECTRUM_PATH], sample[SPECTRUM_PATH], unknown[SPECTRUM_PATH];
    CHECK(wcsrchr(d->job.root, L'\\') && !wcscmp(wcsrchr(d->job.root, L'\\'), L"\\model-checks"));
    swprintf_s(batch, _countof(batch), L"%ls\\模拟 样品-%lu", d->job.root, GetCurrentProcessId());
    CHECK(CreateDirectoryW(batch, NULL));
    for (int i = 1; i <= 20; i++) {
        swprintf_s(sample, _countof(sample), L"%ls\\%02d_A0.%02d_B0.%02d", batch, i, i, i % 6);
        CHECK(make_sample(sample, i));
    }
    CHECK(drop_path(d, batch));
    CHECK(TerminateProcess(d->job.process, 1) && wait_job(d));
    CHECK(!d->reviewed && IsWindowEnabled(control(d, MD_REVIEW)));
    SendMessageW(w, WM_COMMAND, MD_REVIEW, 0);
    CHECK(wait_job(d) && d->reviewed && ListView_GetItemCount(d->list) == 20);
    SendDlgItemMessageW(w, MD_CRITERION, CB_SETCURSEL, 1, 0);
    SendDlgItemMessageW(w, MD_ALGO, CB_SETCURSEL, 2, 0);
    SendMessageW(w, WM_COMMAND, MAKEWPARAM(MD_ALGO, CBN_SELCHANGE), 0);
    text(d, MD_A, L"100");
    text(d, MD_B, L"100");
    SendMessageW(w, WM_COMMAND, IDOK, 0);
    CHECK(d->job.process && !IsWindowEnabled(control(d, MD_TAB)));
    SendMessageW(w, WM_COMMAND, IDCANCEL, 0);
    CHECK(wait_job(d) && !*d->saved && IsWindowEnabled(control(d, IDOK)));
    SendMessageW(w, WM_COMMAND, IDOK, 0);
    CHECK(wait_job(d) && *d->saved && IsWindowEnabled(control(d, MD_OPEN)));
    TabCtrl_SetCurSel(control(d, MD_TAB), 1);
    NMHDR header = {.hwndFrom = control(d, MD_TAB), .idFrom = MD_TAB, .code = TCN_SELCHANGE};
    SendMessageW(w, WM_NOTIFY, MD_TAB, (LPARAM)&header);
    CHECK(wait_job(d) && d->predicting && !d->count && selected(d) && selected(d)->passed);
    CHECK(check_layout(d));
    swprintf_s(unknown, _countof(unknown), L"%ls\\unknown01", batch);
    CHECK(make_sample(unknown, 3));
    swprintf_s(sample, _countof(sample), L"%ls\\3 0_4 45.csv", unknown);
    CHECK(drop_path(d, sample) && wait_job(d) && d->reviewed);
    SendMessageW(w, WM_COMMAND, IDOK, 0);
    CHECK(wait_job(d) && d->exported && IsWindowEnabled(control(d, MD_EXPORT)));
    wchar_t *csv = model_read(&d->job, L"export.csv");
    CHECK(csv && wcsstr(csv, L"unknown01"));
    free(csv);
    puts("PASS: five native formats, Win32 modes, DPI layouts, cancellation, crash recovery, training and prediction");
    return true;
}

int main(void)
{
    INITCOMMONCONTROLSEX ic = {sizeof(ic), ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_PROGRESS_CLASS};
    Dialog d = {0};
    if (!InitCommonControlsEx(&ic) || !model_init(&d.job)) return 1;
    HWND w = CreateDialogParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_MODEL), NULL, model_proc, (LPARAM)&d);
    bool ok = check_flow(&d);
    if (!ok && w) {
        wchar_t info[2048];
        char bytes[8192];
        GetDlgItemTextW(w, MD_INFO, info, _countof(info));
        if (WideCharToMultiByte(CP_UTF8, 0, info, -1, bytes, sizeof(bytes), NULL, NULL)) fprintf(stderr, "%s\n", bytes);
    }
    if (w) DestroyWindow(w);
    model_destroy(&d.job);
    theme_brushes_destroy(&d.brushes);
    return ok ? 0 : 1;
}
