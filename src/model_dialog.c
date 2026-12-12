/* Offline modeling: the modal UI owns the selection, one worker and one reviewed snapshot. */
#define COBJMACROS
#include "model_job.h"
#include "resource.h"
#include "theme.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <stdlib.h>
#include <wchar.h>

enum { TIMER_JOB = 1, MIN_W = 760, MIN_H = 500 };
typedef enum { HISTORY, PREVIEW, TRAIN, PREDICT } Task;
static const wchar_t *actions[] = { L"history", L"preview", L"train", L"predict" };
static const wchar_t *algos[] = { L"auto", L"pls", L"ridge", L"svr", L"forest" };
static const wchar_t *criteria[] = { L"both", L"mae", L"r2" };

typedef struct {
    wchar_t id[40], *info;
    bool passed;
} History;

typedef struct {
    HWND window, list;
    Theme theme;
    ThemeBrushes brushes;
    ModelJob job;
    Task task;
    ULONGLONG cancelling;
    bool predicting, reviewed, exported, polling;
    wchar_t **paths, saved[40];
    size_t count;
    History *models;
    int total;
} Dialog;

static HWND control(Dialog *d, int id) { return GetDlgItem(d->window, id); }
static void text(Dialog *d, int id, const wchar_t *s) { SetDlgItemTextW(d->window, id, s); }
static int choice(Dialog *d, int id) { return (int)SendDlgItemMessageW(d->window, id, CB_GETCURSEL, 0, 0); }
static void enable(Dialog *d, int id, bool on) { EnableWindow(control(d, id), on); }
static int px(Dialog *d, int units) { return MulDiv(units, GetDpiForWindow(d->window), 96); }

static void place(Dialog *d, int id, int x, int y, int w, int h)
{
    int left = px(d, x), top = px(d, y);
    MoveWindow(control(d, id), left, top, px(d, x + w) - left, px(d, y + h) - top, TRUE);
}

static void arrange(Dialog *d)
{
    RECT rc;
    GetClientRect(d->window, &rc);
    int dpi = (int)GetDpiForWindow(d->window);
    int w = MulDiv(rc.right, 96, dpi), h = MulDiv(rc.bottom, 96, dpi);
    if (w <= 0 || h <= 0) return;
    int right = w - 14, width = right - 14;
    place(d, MD_TAB, 12, 9, w - 24, 30);
    int y = 46;
    if (d->predicting) {
        place(d, MD_HISTORY, 14, y, width - 111, 260);
        place(d, MD_REFRESH, right - 102, y - 2, 102, 27);
        place(d, MD_DETAILS, 14, y + 32, width, 65);
        y += 107;
    }
    place(d, MD_DROP, 16, y, width - 409, 30);
    place(d, MD_FILES, right - 399, y, 94, 30);
    place(d, MD_FOLDER, right - 298, y, 108, 30);
    place(d, MD_REVIEW, right - 183, y, 88, 30);
    place(d, MD_CLEAR, right - 88, y, 88, 30);
    y += 40;
    int row = h - 192;
    int bottom = d->predicting ? h - 90 : row - 10;
    int info = (bottom - y) / 3;
    place(d, MD_LIST, 14, y, width, bottom - info - 8 - y);
    place(d, MD_INFO, 14, bottom - info, width, info);
    GetClientRect(d->list, &rc);
    int used = 0;
    const int cols[] = {15, 17, 17, 11};
    for (int i = 0; i < 4; i++) {
        int size = MulDiv(rc.right, cols[i], 100);
        ListView_SetColumnWidth(d->list, i, size);
        used += size;
    }
    ListView_SetColumnWidth(d->list, 4, rc.right - used - 2);
    if (!d->predicting) {
        const int label[] = {70, 70, 70, 144, 144, 70, 70, 70, 110};
        for (int i = 0; i < 9; ++i) {
            int id = MD_ALGO + 2 * i, left = 14 + i % 3 * (width + 12) / 3;
            int top = row + 34 * (i / 3);
            bool combo = id == MD_ALGO || id == MD_MODE || id == MD_CRITERION || id == MD_RETRY;
            place(d, id - 1, left, top, label[i], 25);
            place(d, id, left + label[i], top, (width - 24) / 3 - label[i], combo ? 210 : 25);
        }
    }
    place(d, MD_STATE, 15, h - 86, width, 22);
    place(d, MD_PROGRESS, 14, h - 61, width, 6);
    place(d, MD_OPEN, 14, h - 44, 122, 31);
    place(d, MD_EXPORT, 144, h - 44, 136, 31);
    place(d, IDCANCEL, right - 221, h - 44, 92, 31);
    place(d, IDOK, right - 120, h - 44, 120, 31);
    InvalidateRect(d->window, NULL, TRUE);
}

static History *selected(Dialog *d)
{
    int i = choice(d, MD_HISTORY);
    return i >= 0 && i < d->total ? &d->models[i] : NULL;
}

static const wchar_t *result_id(Dialog *d)
{
    if (!d->predicting) return d->saved;
    History *item = selected(d);
    return item ? item->id : L"";
}

static void update(Dialog *d)
{
    bool idle = !d->job.process, ready = idle && (!d->predicting || selected(d));
    int metric = choice(d, MD_CRITERION), algo = choice(d, MD_ALGO);
    enable(d, MD_TAB, idle);
    enable(d, MD_HISTORY, idle && d->total > 0);
    enable(d, MD_REFRESH, idle);
    enable(d, MD_FILES, ready);
    enable(d, MD_FOLDER, ready);
    enable(d, MD_REVIEW, ready && d->count);
    enable(d, MD_CLEAR, idle && d->count);
    enable(d, MD_OPEN, idle && result_id(d)[0]);
    enable(d, MD_EXPORT, idle && d->exported);
    enable(d, IDOK, ready && d->reviewed);
    enable(d, IDCANCEL, !d->cancelling);
    text(d, IDCANCEL, idle ? L"关闭" : d->cancelling ? L"取消中…" : L"取消任务");
    for (int id = MD_ALGO; id <= MD_PARAM; id += 2) {
        bool on = idle && (id != MD_PARAM || algo > 0) && (id != MD_R2 || metric != 1) &&
                  ((id != MD_A && id != MD_B) || metric != 2);
        enable(d, id - 1, on);
        enable(d, id, on);
    }
    DragAcceptFiles(d->window, ready);
}

static void clear_history(Dialog *d)
{
    SendDlgItemMessageW(d->window, MD_HISTORY, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < d->total; i++) free(d->models[i].info);
    free(d->models);
    d->models = NULL;
    d->total = 0;
    text(d, MD_DETAILS, L"");
}

static void reset_preview(Dialog *d)
{
    d->reviewed = d->exported = false;
    ListView_DeleteAllItems(d->list);
    SendDlgItemMessageW(d->window, MD_PROGRESS, PBM_SETPOS, 0, 0);
}

static void clear_files(Dialog *d)
{
    for (size_t i = 0; i < d->count; i++) free(d->paths[i]);
    free(d->paths);
    d->paths = NULL;
    d->count = 0;
    reset_preview(d);
    text(d, MD_STATE, L"仅在本机处理 · 不连接光谱仪 · 切换页面会清空导入列表，不删除原文件");
    text(d, MD_INFO, d->predicting ? L"请选择历史模型，再导入未知样品（例如 unknown01 文件夹）。" :
         L"每瓶一个文件夹，例如 01_A0.10_B0.20，文件名如 3 0_4 45.xlsx。请核对预览后再训练。\r\n"
         L"平均误差上限以浓度百分点填写，例如从 0.10 到 0.11 相差 0.01。详见 training_data\\README.md。");
    update(d);
}

static void launch(Dialog *d, Task task)
{
    History *item = selected(d);
    if (d->job.process || (d->predicting && task != HISTORY && !item)) return;
    int algo = choice(d, MD_ALGO), metric = choice(d, MD_CRITERION);
    if (task == TRAIN && (algo < 0 || algo >= _countof(algos) || metric < 0 || metric >= _countof(criteria))) {
        text(d, MD_INFO, L"请重新选择训练方式和评估标准。");
        return;
    }
    if (task == PREVIEW) reset_preview(d);
    if (task == PREDICT) {
        if (!item->passed && MessageBoxW(d->window, L"此模型未达标，结果仅供试验。仍要预测吗？",
                L"试验性预测", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        d->exported = false;
    }
    if (!SetTimer(d->window, TIMER_JOB, 150, NULL)) {
        text(d, MD_INFO, L"无法监视任务进度，请关闭模型窗口后重试。");
        update(d);
        return;
    }
    FILE *file = model_request(&d->job, actions[task]);
    if (file) {
        if (task == PREVIEW) {
            fwprintf(file, L"mode\t%ls\n", choice(d, MD_MODE) ? L"corrected" : L"raw");
            for (size_t i = 0; i < d->count; i++) fwprintf(file, L"path\t%ls\n", d->paths[i]);
        }
        if (task == TRAIN) {
            fwprintf(file, L"algorithm\t%ls\ncriterion\t%ls\nretry\t%ls\n", algos[algo],
                     criteria[metric], choice(d, MD_RETRY) ? L"manual" : L"auto");
            const int ids[] = { MD_A, MD_B, MD_R2, MD_ROUNDS, MD_PARAM };
            const wchar_t *keys[] = { L"A", L"B", L"r2", L"rounds", L"parameter" };
            for (int i = 0; i < _countof(ids); i++) {
                wchar_t value[64];
                GetDlgItemTextW(d->window, ids[i], value, _countof(value));
                fwprintf(file, L"%ls\t%ls\n", keys[i], value);
            }
        }
        if (d->predicting && item) fwprintf(file, L"run\t%ls\ntrial\t%d\n", item->id, !item->passed);
    }
    const wchar_t *error = model_launch(&d->job, file);
    if (error) {
        KillTimer(d->window, TIMER_JOB);
        text(d, MD_INFO, error);
        text(d, MD_STATE, L"任务未启动");
    } else {
        d->task = task;
        text(d, MD_STATE, L"正在启动本地计算…");
        SendDlgItemMessageW(d->window, MD_PROGRESS, PBM_SETPOS, 0, 0);
    }
    update(d);
}

static void review(Dialog *d)
{
    History *item = selected(d);
    if (item) text(d, MD_DETAILS, item->info);
    if (d->count && (!d->predicting || item)) launch(d, PREVIEW);
    else update(d);
}

static bool add_path(Dialog *d, const wchar_t *path)
{
    if (!path || !*path || wcspbrk(path, L"\r\n\t")) return false;
    wchar_t **paths = realloc(d->paths, (d->count + 1) * sizeof(*paths));
    if (!paths) return false;
    d->paths = paths;
    if (!(paths[d->count] = _wcsdup(path))) return false;
    d->count++;
    return true;
}

static void finish_selection(Dialog *d, size_t before, bool ok)
{
    if (!ok) {
        while (d->count > before) free(d->paths[--d->count]);
        MessageBoxW(d->window, L"无法添加所选路径，请检查文件位置或重新选择。", L"导入失败", MB_ICONERROR);
    } else if (d->count > before) review(d);
}

static void drop_files(Dialog *d, HDROP drop)
{
    size_t before = d->count;
    UINT count = DragQueryFileW(drop, 0xffffffff, NULL, 0);
    bool ok = true;
    for (UINT i = 0; ok && i < count; ++i) {
        UINT n = DragQueryFileW(drop, i, NULL, 0);
        wchar_t *path = calloc((size_t)n + 1, sizeof(*path));
        ok = path && DragQueryFileW(drop, i, path, n + 1) && add_path(d, path);
        free(path);
    }
    DragFinish(drop);
    finish_selection(d, before, ok);
}

static void choose(Dialog *d, bool folder)
{
    IFileOpenDialog *picker = NULL;
    IShellItemArray *items = NULL;
    size_t before = d->count;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IFileOpenDialog, (void **)&picker);
    if (SUCCEEDED(hr)) {
        DWORD flags = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | FOS_ALLOWMULTISELECT;
        hr = IFileOpenDialog_SetOptions(picker, flags | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
        COMDLG_FILTERSPEC filter = { L"光谱文件 (*.xlsx; *.csv)", L"*.xlsx;*.csv" };
        if (SUCCEEDED(hr) && !folder) hr = IFileOpenDialog_SetFileTypes(picker, 1, &filter);
        if (SUCCEEDED(hr)) hr = IFileOpenDialog_Show(picker, d->window);
        if (SUCCEEDED(hr)) hr = IFileOpenDialog_GetResults(picker, &items);
        DWORD count = 0;
        if (SUCCEEDED(hr)) hr = IShellItemArray_GetCount(items, &count);
        for (DWORD i = 0; SUCCEEDED(hr) && i < count; ++i) {
            IShellItem *item = NULL;
            hr = IShellItemArray_GetItemAt(items, i, &item);
            if (SUCCEEDED(hr)) {
                PWSTR path = NULL;
                hr = IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path);
                if (SUCCEEDED(hr) && !add_path(d, path)) hr = E_FAIL;
                CoTaskMemFree(path);
                IShellItem_Release(item);
            }
        }
        if (items) IShellItemArray_Release(items);
        IFileOpenDialog_Release(picker);
    }
    if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) finish_selection(d, before, SUCCEEDED(hr));
}

static void export_csv(Dialog *d)
{
    wchar_t path[MODEL_PATH] = L"浓度预测.csv", source[MODEL_PATH];
    OPENFILENAMEW dialog = { .lStructSize = sizeof(dialog), .hwndOwner = d->window,
        .lpstrFilter = L"CSV (*.csv)\0*.csv\0", .lpstrFile = path, .nMaxFile = MODEL_PATH,
        .lpstrDefExt = L"csv", .Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT };
    model_file(&d->job, L"export.csv", source);
    if (GetSaveFileNameW(&dialog)) {
        if (CopyFileW(source, path, FALSE)) text(d, MD_INFO, path);
        else MessageBoxW(d->window, L"无法保存，请检查权限及文件是否被占用。", L"导出失败", MB_ICONERROR);
    }
}

static bool valid_id(const wchar_t *id)
{
    return wcslen(id) == 28 && wcsspn(id, L"0123456789abcdef_") == 28;
}

static bool add_model(Dialog *d, wchar_t **fields)
{
    if (!valid_id(fields[0])) return false;
    History *models = realloc(d->models, (d->total + 1ull) * sizeof(*models));
    if (!models) return false;
    d->models = models;
    History *item = &models[d->total];
    wcscpy_s(item->id, _countof(item->id), fields[0]);
    item->passed = !wcscmp(fields[3], L"1");
    item->info = _wcsdup(fields[2]);
    if (!item->info) return false;
    if (SendDlgItemMessageW(d->window, MD_HISTORY, CB_ADDSTRING, 0, (LPARAM)fields[1]) < 0) {
        free(item->info);
        return false;
    }
    if (!d->total || !wcscmp(d->saved, item->id))
        SendDlgItemMessageW(d->window, MD_HISTORY, CB_SETCURSEL, d->total, 0);
    ++d->total;
    return true;
}

static void add_row(Dialog *d, wchar_t **fields)
{
    LVITEMW entry = { .mask = LVIF_TEXT, .iItem = ListView_GetItemCount(d->list), .pszText = fields[0] };
    int i = ListView_InsertItem(d->list, &entry);
    for (int col = 1; col < 5; ++col) ListView_SetItemText(d->list, i, col, fields[col]);
}

/* The message buffer only holds values of message records, never longer than the response. */
static bool parse_result(Dialog *d, wchar_t *data, wchar_t *messages, bool *success)
{
    wchar_t *cursor = NULL, *line = wcstok_s(data, L"\r\n", &cursor);
    if (!line) return false;
    *success = !wcscmp(line, MODEL_PROTOCOL L"\tok");
    if (!*success && wcscmp(line, MODEL_PROTOCOL L"\terror") && wcscmp(line, MODEL_PROTOCOL L"\tcancelled"))
        return false;
    if (*success && d->task == PREDICT) ListView_DeleteAllItems(d->list);
    while ((line = wcstok_s(NULL, L"\r\n", &cursor)) != NULL) {
        wchar_t *rest = NULL, *key = wcstok_s(line, L"\t", &rest), *fields[5];
        if (!key) return false;
        int n = 0;
        while (n < 5 && (fields[n] = wcstok_s(NULL, L"\t", &rest)) != NULL) ++n;
        if (n == 1 && !wcscmp(key, L"message")) {
            size_t size = wcslen(fields[0]);
            wmemcpy(messages, fields[0], size);
            messages += size;
            *messages++ = L'\r'; *messages++ = L'\n'; *messages = 0;
        } else if (!*success) return false;
        else if (n == 5 && !wcscmp(key, L"row")) add_row(d, fields);
        else if (n == 4 && !wcscmp(key, L"model") && d->task == HISTORY) {
            if (!add_model(d, fields)) return false;
        } else if (n == 1 && !wcscmp(key, L"saved") && valid_id(fields[0])) {
            wcscpy_s(d->saved, _countof(d->saved), fields[0]);
        } else return false;
    }
    return true;
}

static void finish(Dialog *d)
{
    KillTimer(d->window, TIMER_JOB);
    DWORD exit_code = 1;
    GetExitCodeProcess(d->job.process, &exit_code);
    CloseHandle(d->job.process);
    d->job.process = NULL;
    wchar_t *data = !exit_code ? model_read(&d->job, L"result.tsv") : NULL;
    wchar_t *messages = data ? calloc(wcslen(data) + 1, sizeof(wchar_t)) : NULL;
    bool ok = false;
    if (!messages || !parse_result(d, data, messages, &ok)) {
        ok = false;
        text(d, MD_INFO, d->cancelling ? L"任务已终止。" :
             L"模型计算进程退出或未返回有效结果。请检查 Python 依赖和临时目录，重新检查数据后可重试。");
    } else if (*messages) text(d, MD_INFO, messages);
    else if (d->task == HISTORY) text(d, MD_INFO, L"请按所选模型的角度、曝光及波段要求导入未知样品。未达标模型只能用于试验。");
    free(data);
    free(messages);
    if (d->task == PREVIEW) d->reviewed = ok;
    if (d->task == PREDICT) d->exported = ok;
    if (d->task == HISTORY && !ok) clear_history(d);
    const wchar_t *done[] = {L"已刷新模型", L"已解析 · 核对预览后点击确定", L"训练完成 · 详见结果目录中的报告", L"预测完成 · 请留意数据状态栏"};
    wchar_t status[192];
    swprintf_s(status, _countof(status), L"%ls  ·  耗时 %.1f 秒", ok ? done[d->task] :
              d->cancelling ? L"任务已取消" : L"未完成 · 请查看提示", (GetTickCount64() - d->job.start) / 1000.);
    d->cancelling = 0;
    text(d, MD_STATE, status);
    SendDlgItemMessageW(d->window, MD_PROGRESS, PBM_SETPOS, ok ? 100 : 0, 0);
    arrange(d);
    if (ok && d->task == HISTORY) review(d);
    else update(d);
}

static void cancel(Dialog *d)
{
    if (d->cancelling) return;
    d->cancelling = GetTickCount64();
    model_signal(&d->job, L"cancel", "1");
    text(d, MD_STATE, L"正在取消任务…");
    update(d);
}

static void poll(Dialog *d)
{
    if (WaitForSingleObject(d->job.process, 0) == WAIT_OBJECT_0) {
        finish(d);
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (d->cancelling) {
        if (now - d->cancelling > 6000) TerminateProcess(d->job.process, 1);
        return;
    }
    wchar_t *progress = model_read(&d->job, L"progress.tsv");
    wchar_t *title = progress ? wcschr(progress, L'\t') : NULL;
    if (title) {
        *title++ = 0;
        title[wcscspn(title, L"\r\n")] = 0;
        SendDlgItemMessageW(d->window, MD_PROGRESS, PBM_SETPOS, _wtoi(progress), 0);
    }
    wchar_t status[1024];
    _snwprintf_s(status, _countof(status), _TRUNCATE, L"%.1f 秒  ·  %ls", (now - d->job.start) / 1000.,
                 title ? title : L"正在准备本地计算…");
    text(d, MD_STATE, status);
    free(progress);
    if (d->task != TRAIN) return;
    wchar_t *question = model_read(&d->job, L"question");
    if (question) {
        wchar_t path[MODEL_PATH];
        model_file(&d->job, L"question", path);
        if (DeleteFileW(path)) {
            int result = MessageBoxW(d->window, question, L"手动重训 · 取消将放弃本次任务", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (result == IDCANCEL || !model_signal(&d->job, L"answer", result == IDYES ? "yes" : "no")) cancel(d);
        } else cancel(d);
        free(question);
    }
}

static void page(Dialog *d, bool prediction)
{
    d->predicting = prediction;
    for (int id = MD_ALGO_LABEL; id <= MD_PARAM; ++id) ShowWindow(control(d, id), prediction ? SW_HIDE : SW_SHOW);
    const int history_ids[] = {MD_HISTORY, MD_DETAILS, MD_REFRESH, MD_EXPORT};
    for (int i = 0; i < _countof(history_ids); i++) ShowWindow(control(d, history_ids[i]), prediction ? SW_SHOW : SW_HIDE);
    text(d, MD_DROP, prediction ? L"拖入未知样品文件或文件夹，可追加" : L"拖入光谱文件或文件夹，可分次追加");
    text(d, IDOK, prediction ? L"确定并预测" : L"确定并训练");
    clear_history(d);
    clear_files(d);
    arrange(d);
    if (prediction) launch(d, HISTORY);
}

static void combo(Dialog *d, int id, const wchar_t *labels)
{
    for (; *labels; labels += wcslen(labels) + 1)
        SendDlgItemMessageW(d->window, id, CB_ADDSTRING, 0, (LPARAM)labels);
    SendDlgItemMessageW(d->window, id, CB_SETCURSEL, 0, 0);
}

static RECT outer(Dialog *d, int width, int height)
{
    RECT rect = {0, 0, px(d, width), px(d, height)};
    AdjustWindowRectExForDpi(&rect, GetWindowLongW(d->window, GWL_STYLE), FALSE,
                             GetWindowLongW(d->window, GWL_EXSTYLE), GetDpiForWindow(d->window));
    return rect;
}

static void initialize(Dialog *d)
{
    d->list = control(d, MD_LIST);
    const wchar_t *headers[] = {L"样品编号", L"A 浓度 (wt%)", L"B 浓度 (wt%)", L"角度数", L"数据状态"};
    for (int i = 0; i < _countof(headers); i++) {
        LVCOLUMNW col = { .mask = LVCF_TEXT, .pszText = (LPWSTR)headers[i] };
        ListView_InsertColumn(d->list, i, &col);
    }
    ListView_SetExtendedListViewStyle(d->list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES | LVS_EX_LABELTIP);
    TCITEMW tab = { .mask = TCIF_TEXT, .pszText = L"  模型训练  " };
    TabCtrl_InsertItem(control(d, MD_TAB), 0, &tab);
    tab.pszText = L"  浓度预测  ";
    TabCtrl_InsertItem(control(d, MD_TAB), 1, &tab);
    combo(d, MD_ALGO, L"自动比较模型\0偏最小二乘 PLS\0岭回归 Ridge\0支持向量 SVR\0随机森林\0");
    combo(d, MD_MODE, L"原始光谱\0校正光谱\0");
    combo(d, MD_CRITERION, L"同时满足两项\0平均绝对误差 MAE\0决定系数 R²\0");
    combo(d, MD_RETRY, L"自动重训\0每轮询问\0");
    for (int id = MD_A; id <= MD_PARAM; id += 2)
        if (id != MD_RETRY) SendDlgItemMessageW(d->window, id, EM_SETLIMITTEXT, 48, 0);
    SendDlgItemMessageW(d->window, MD_PARAM, EM_SETCUEBANNER, TRUE, (LPARAM)L"留空自动");
    text(d, MD_R2, L"0.90");
    text(d, MD_ROUNDS, L"3");
    theme_resolve(&d->theme);
    if (theme_brushes_update(&d->brushes, &d->theme)) theme_apply_dialog(d->window, &d->theme);
    RECT rect = outer(d, 880, 626);
    MONITORINFO monitor = { .cbSize = sizeof(monitor) };
    GetMonitorInfoW(MonitorFromWindow(d->window, MONITOR_DEFAULTTONEAREST), &monitor);
    RECT work = monitor.rcWork;
    int width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (width > work.right - work.left) width = work.right - work.left;
    if (height > work.bottom - work.top) height = work.bottom - work.top;
    SetWindowPos(d->window, NULL, (work.left + work.right - width) / 2, (work.top + work.bottom - height) / 2,
                 width, height, SWP_NOACTIVATE | SWP_NOZORDER);
    page(d, false);
}

static INT_PTR CALLBACK model_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    Dialog *d = (Dialog *)GetWindowLongPtrW(window, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        d = (Dialog *)lp;
        d->window = window;
        SetWindowLongPtrW(window, DWLP_USER, lp);
        initialize(d);
        return TRUE;
    }
    if (!d) return FALSE;
    switch (msg) {
    case WM_CTLCOLORDLG:
        if (!d->theme.high_contrast) return (INT_PTR)d->brushes.panel;
        return FALSE;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORBTN:
        return (INT_PTR)theme_control_brush(&d->theme, &d->brushes, msg, (HDC)wp, (HWND)lp, true);
    case WM_GETMINMAXINFO: {
        RECT r = outer(d, MIN_W, MIN_H);
        ((MINMAXINFO *)lp)->ptMinTrackSize = (POINT){ r.right - r.left, r.bottom - r.top };
        return TRUE;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && d->list) arrange(d);
        return TRUE;
    case WM_DPICHANGED:
        PostMessageW(window, WM_APP + 1, 0, 0);
        return FALSE; /* let the per-monitor dialog manager rescale fonts first */
    case WM_APP + 1: arrange(d); return TRUE;
    case WM_DROPFILES:
        if (IsWindowEnabled(control(d, MD_FILES))) drop_files(d, (HDROP)wp);
        else DragFinish((HDROP)wp);
        return TRUE;
    case WM_TIMER:
        if (wp == TIMER_JOB && d->job.process && !d->polling) {
            d->polling = true;
            poll(d);
            d->polling = false;
        }
        return TRUE;
    case WM_NOTIFY:
        if (((NMHDR *)lp)->idFrom == MD_TAB && ((NMHDR *)lp)->code == TCN_SELCHANGE && !d->job.process)
            page(d, TabCtrl_GetCurSel(control(d, MD_TAB)) == 1);
        return FALSE;
    case WM_CLOSE:
        if (d->job.process) cancel(d);
        else EndDialog(window, IDCANCEL);
        return TRUE;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDCANCEL) return model_proc(window, WM_CLOSE, 0, 0);
        if (d->job.process || !IsWindowEnabled(control(d, id))) return FALSE;
        if (HIWORD(wp) == CBN_SELCHANGE) {
            if (id == MD_ALGO) {
                const wchar_t *labels[] = { L"首轮参数", L"首轮成分数", L"首轮强度 α", L"首轮参数 C", L"首轮树数" };
                int index = choice(d, id);
                if (index >= 0 && index < _countof(labels)) text(d, MD_PARAM_LABEL, labels[index]);
                text(d, MD_PARAM, L"");
            }
            if (id == MD_MODE || id == MD_HISTORY) review(d);
            else update(d);
            return TRUE;
        }
        if (HIWORD(wp) != BN_CLICKED) return FALSE;
        switch (id) {
        case MD_FILES: case MD_FOLDER: choose(d, id == MD_FOLDER); break;
        case MD_CLEAR: clear_files(d); break;
        case MD_REVIEW: review(d); break;
        case MD_REFRESH: clear_history(d); reset_preview(d); launch(d, HISTORY); break;
        case IDOK: launch(d, d->predicting ? PREDICT : TRAIN); break;
        case MD_EXPORT: export_csv(d); break;
        case MD_OPEN: {
            wchar_t path[MODEL_PATH];
            swprintf_s(path, MODEL_PATH, L"%ls\\model_runs\\%ls", d->job.root, result_id(d));
            if ((INT_PTR)ShellExecuteW(window, L"open", path, NULL, NULL, SW_SHOWNORMAL) <= 32)
                text(d, MD_INFO, L"无法打开结果目录，请检查文件是否已移动。");
            break;
        }
        default: return FALSE;
        }
        return TRUE;
    }
    case WM_DESTROY:
        KillTimer(window, TIMER_JOB);
        clear_history(d);
        for (size_t i = 0; i < d->count; ++i) free(d->paths[i]);
        free(d->paths);
        SetWindowLongPtrW(window, DWLP_USER, 0);
        break;
    }
    return FALSE;
}

void model_show(HWND owner, HINSTANCE instance)
{
    Dialog d = {0};
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!model_init(&d.job) || DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MODEL), owner, model_proc, (LPARAM)&d) == -1)
        MessageBoxW(owner, L"无法打开模型窗口，请检查系统资源与临时目录权限。", L"模型训练", MB_ICONERROR);
    model_destroy(&d.job);
    theme_brushes_destroy(&d.brushes);
    if (SUCCEEDED(hr)) CoUninitialize();
}
