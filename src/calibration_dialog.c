#include "calibration_dialog.h"
#include "resource.h"
#include "theme.h"

#include <commctrl.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>
#include <string.h>

typedef struct {
    wchar_t wave[40];
    wchar_t pixel[24];
} ReferenceRow;

typedef struct {
    const Calibration *current;
    wchar_t model[32], serial[32];
    int pixel[2];
    const Theme *theme;
    const wchar_t *optics;
    ThemeBrushes brushes;
    bool (*apply)(const Calibration *, const wchar_t **);
    HWND list;
    ReferenceRow rows[CAL_MAX_REFERENCES];
    int count, selected;
    bool syncing, fitted, has_preset;
    Calibration preset, candidate;
} Editor;

static void update_row_buttons(HWND dialog, const Editor *editor)
{
    BOOL selected = editor->selected >= 0;
    EnableWindow(GetDlgItem(dialog, IDC_REF_WAVE), selected);
    EnableWindow(GetDlgItem(dialog, IDC_REF_PIXEL), selected);
    EnableWindow(GetDlgItem(dialog, IDC_REF_DELETE), selected);
    EnableWindow(GetDlgItem(dialog, IDC_REF_A), selected && editor->pixel[0] > 0);
    EnableWindow(GetDlgItem(dialog, IDC_REF_B), selected && editor->pixel[1] > 0);
    EnableWindow(GetDlgItem(dialog, IDC_REF_ADD), editor->count < CAL_MAX_REFERENCES);
}

static void select_row(HWND dialog, Editor *editor, int index)
{
    editor->syncing = true;
    if (index >= 0) {
        ListView_SetItemState(editor->list, index, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(editor->list, index, FALSE);
    }
    editor->selected = index;
    SetDlgItemTextW(dialog, IDC_REF_WAVE, index >= 0 ? editor->rows[index].wave : L"");
    SetDlgItemTextW(dialog, IDC_REF_PIXEL, index >= 0 ? editor->rows[index].pixel : L"");
    update_row_buttons(dialog, editor);
    editor->syncing = false;
}

static void clear_preview(HWND dialog, Editor *editor)
{
    editor->fitted = false;
    EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
    SetDlgItemTextW(dialog, IDC_REF_RESULT, L"编辑参考点后，点击「拟合预览」。");
    SetDlgItemTextW(dialog, IDC_REF_RANGE, L"");
    InvalidateRect(editor->list, NULL, FALSE);
}

static void load_points(HWND dialog, Editor *editor, const Calibration *cal)
{
    editor->count = cal ? cal->count : 0;
    for (int i = 0; i < editor->count; ++i) {
        const ReferencePoint *point = &cal->reference[i];
        ReferenceRow *row = &editor->rows[i];
        swprintf_s(row->wave, _countof(row->wave), L"%.17g", point->wavelength);
        /* Remove binary representation noise without rounding user-supplied precision unnecessarily. */
        wchar_t shorter[40];
        double parsed;
        swprintf_s(shorter, _countof(shorter), L"%.15g", point->wavelength);
        if (parse_number(shorter, &parsed) && parsed == point->wavelength)
            wcscpy_s(row->wave, _countof(row->wave), shorter);
        swprintf_s(row->pixel, _countof(row->pixel), L"%d", point->pixel);
    }
    editor->syncing = true;
    ListView_SetItemCount(editor->list, editor->count);
    editor->syncing = false;
    select_row(dialog, editor, editor->count ? 0 : -1);
    clear_preview(dialog, editor);
}

static void preview_fit(HWND dialog, Editor *editor)
{
    ReferencePoint points[CAL_MAX_REFERENCES];
    wchar_t text[180];
    clear_preview(dialog, editor);
    for (int i = 0; i < editor->count; ++i) {
        const ReferenceRow *row = &editor->rows[i];
        double pixel, wave;
        if (!parse_number(row->pixel, &pixel) || pixel < 1 || pixel > CCD_POINTS ||
            pixel != floor(pixel) || !parse_number(row->wave, &wave) || wave <= 0.0) {
            swprintf_s(text, _countof(text), L"第 %d 行需要正波长和 1–3648 之间的整数像素。", i + 1);
            SetDlgItemTextW(dialog, IDC_REF_RESULT, text);
            select_row(dialog, editor, i);
            return;
        }
        points[i] = (ReferencePoint){ (int)pixel, wave };
    }
    LinearFit fit;
    const wchar_t *error;
    if (!calibration_fit(&editor->candidate, &fit, editor->model, editor->serial,
                         points, editor->count, &error)) {
        SetDlgItemTextW(dialog, IDC_REF_RESULT, error);
        return;
    }
    editor->fitted = true;
    EnableWindow(GetDlgItem(dialog, IDOK), TRUE);
    swprintf_s(text, _countof(text), L"斜率 %.10g nm/像素     截距 %.10g nm     R² %.9f",
               fit.slope, fit.intercept, fit.r_squared);
    SetDlgItemTextW(dialog, IDC_REF_RESULT, text);
    swprintf_s(text, _countof(text), L"像素 1：%.9g nm     像素 3648：%.9g nm",
               editor->candidate.nm[0], editor->candidate.nm[CCD_POINTS - 1]);
    SetDlgItemTextW(dialog, IDC_REF_RANGE, text);
    InvalidateRect(editor->list, NULL, FALSE);
}

static INT_PTR CALLBACK editor_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    Editor *editor = (Editor *)GetWindowLongPtrW(dialog, DWLP_USER);
    if (message == WM_INITDIALOG) {
        editor = (Editor *)lp;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)editor);
        editor->list = GetDlgItem(dialog, IDC_REF_LIST);
        ListView_SetExtendedListViewStyle(editor->list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
        if (editor->theme) {
            theme_apply_dialog(dialog, editor->theme);
            ListView_SetBkColor(editor->list, editor->theme->control_bg);
            ListView_SetTextColor(editor->list, editor->theme->text);
        } else {
            ListView_SetBkColor(editor->list, RGB(249, 251, 253));
        }
        ListView_SetTextBkColor(editor->list, CLR_NONE);
        wchar_t *headers[] = { L"参考波长 (nm)", L"像素", L"预测波长 (nm)", L"残差 (nm)" };
        int widths[] = {140, 84, 148, 120};
        RECT area;
        GetClientRect(editor->list, &area);
        for (int i = 0; i < _countof(headers); ++i) {
            LVCOLUMNW column = { .mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT, .pszText = headers[i], .fmt = LVCFMT_RIGHT,
                .cx = MulDiv(area.right - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(dialog)) - 4,
                             widths[i], 492) };
            ListView_InsertColumn(editor->list, i, &column);
        }
        SendDlgItemMessageW(dialog, IDC_REF_WAVE, EM_SETLIMITTEXT, 39, 0);
        SendDlgItemMessageW(dialog, IDC_REF_PIXEL, EM_SETLIMITTEXT, 23, 0);
        wchar_t identity[128];
        swprintf_s(identity, _countof(identity), L"%ls  /  %ls", editor->model, editor->serial);
        SetDlgItemTextW(dialog, IDC_REF_DEVICE, identity);
        editor->has_preset = calibration_preset(&editor->preset, editor->model, editor->serial);
        EnableWindow(GetDlgItem(dialog, IDC_REF_PRESET), editor->has_preset);
        SetDlgItemTextW(dialog, IDC_REF_OPTICS, editor->optics);
        load_points(dialog, editor, editor->current);
        if (editor->count) preview_fit(dialog, editor);
        return TRUE;
    }
    if (!editor) return FALSE;
    if (message == WM_CTLCOLORDLG && editor->theme && !editor->theme->high_contrast)
        return (INT_PTR)editor->brushes.panel;
    if (editor->theme &&
        (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT || message == WM_CTLCOLORBTN)) {
        HBRUSH brush = theme_control_brush(editor->theme, &editor->brushes, message,
                                          (HDC)wp, (HWND)lp, true);
        return (INT_PTR)brush;
    }
    if (message == WM_NOTIFY) {
        const NMHDR *notice = (const NMHDR *)lp;
        if (notice->idFrom != IDC_REF_LIST) return FALSE;
        if (notice->code == NM_CUSTOMDRAW) {
            NMLVCUSTOMDRAW *draw = (NMLVCUSTOMDRAW *)lp;
            if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                if (!(draw->nmcd.uItemState & CDIS_SELECTED)) {
                    if (editor->theme) {
                        draw->clrText = editor->theme->text;
                        draw->clrTextBk = draw->nmcd.dwItemSpec % 2 ? editor->theme->panel_bg
                                                                   : editor->theme->control_bg;
                    } else {
                        draw->clrTextBk = draw->nmcd.dwItemSpec % 2 ? RGB(238, 244, 250) : RGB(249, 251, 253);
                    }
                }
                SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_NEWFONT);
            } else {
                SetWindowLongPtrW(dialog, DWLP_MSGRESULT,
                    draw->nmcd.dwDrawStage == CDDS_PREPAINT ? CDRF_NOTIFYITEMDRAW : CDRF_DODEFAULT);
            }
            return TRUE;
        }
        if (notice->code == LVN_ITEMCHANGED && !editor->syncing) {
            const NMLISTVIEW *change = (const NMLISTVIEW *)lp;
            if ((change->uChanged & LVIF_STATE) && (change->uNewState & LVIS_SELECTED) &&
                !(change->uOldState & LVIS_SELECTED) && change->iItem >= 0)
                select_row(dialog, editor, change->iItem);
        } else if (notice->code == LVN_GETDISPINFOW) {
            LVITEMW *item = &((NMLVDISPINFOW *)lp)->item;
            if (!(item->mask & LVIF_TEXT) || item->iItem < 0 || item->iItem >= editor->count ||
                item->cchTextMax <= 0) return FALSE;
            const ReferenceRow *row = &editor->rows[item->iItem];
            if (item->iSubItem < 2) {
                wcsncpy_s(item->pszText, item->cchTextMax,
                          item->iSubItem == 0 ? row->wave : row->pixel, _TRUNCATE);
            } else if (editor->fitted) {
                const ReferencePoint point = editor->candidate.reference[item->iItem];
                double predicted = editor->candidate.nm[point.pixel - 1];
                if (item->iSubItem == 2)
                    swprintf_s(item->pszText, item->cchTextMax, L"%.10g", predicted);
                else
                    swprintf_s(item->pszText, item->cchTextMax, L"%+.7g", point.wavelength - predicted);
            } else {
                item->pszText[0] = 0;
            }
        }
        return FALSE;
    }
    if (message != WM_COMMAND) return FALSE;
    int id = LOWORD(wp);
    if ((id == IDC_REF_WAVE || id == IDC_REF_PIXEL) && HIWORD(wp) == EN_CHANGE) {
        if (!editor->syncing && editor->selected >= 0) {
            ReferenceRow *row = &editor->rows[editor->selected];
            if (id == IDC_REF_WAVE)
                GetDlgItemTextW(dialog, id, row->wave, _countof(row->wave));
            else
                GetDlgItemTextW(dialog, id, row->pixel, _countof(row->pixel));
            clear_preview(dialog, editor);
        }
        return TRUE;
    }
    switch (id) {
    case IDC_REF_ADD:
        if (editor->count >= CAL_MAX_REFERENCES) return TRUE;
        editor->rows[editor->count++] = (ReferenceRow){0};
        ListView_SetItemCount(editor->list, editor->count);
        select_row(dialog, editor, editor->count - 1);
        clear_preview(dialog, editor);
        SetFocus(GetDlgItem(dialog, IDC_REF_WAVE));
        return TRUE;
    case IDC_REF_DELETE: {
        int old = editor->selected;
        if (old < 0) return TRUE;
        --editor->count;
        memmove(&editor->rows[old], &editor->rows[old + 1],
                (size_t)(editor->count - old) * sizeof(editor->rows[0]));
        editor->syncing = true;
        ListView_SetItemCount(editor->list, editor->count);
        editor->syncing = false;
        select_row(dialog, editor, old < editor->count ? old : editor->count - 1);
        clear_preview(dialog, editor);
        return TRUE;
    }
    case IDC_REF_A:
    case IDC_REF_B: {
        int pixel = editor->pixel[id == IDC_REF_B];
        if (editor->selected >= 0 && pixel > 0)
            SetDlgItemInt(dialog, IDC_REF_PIXEL, (UINT)pixel, FALSE);
        return TRUE;
    }
    case IDC_REF_PRESET:
        if (editor->has_preset) {
            load_points(dialog, editor, &editor->preset);
            preview_fit(dialog, editor);
        }
        return TRUE;
    case IDC_REF_FIT:
        preview_fit(dialog, editor);
        return TRUE;
    case IDOK: {
        if (!editor->fitted) return TRUE;
        const wchar_t *error;
        if (editor->apply(&editor->candidate, &error)) EndDialog(dialog, IDOK);
        else SetDlgItemTextW(dialog, IDC_REF_RESULT, error);
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

INT_PTR calibration_edit(HINSTANCE instance, HWND parent, const Calibration *current,
                         const wchar_t *model, const wchar_t *serial, const int cursor[2],
                         const wchar_t *optics, const Theme *theme,
                         bool (*apply)(const Calibration *, const wchar_t **))
{
    Editor editor = { .current = current, .apply = apply, .selected = -1, .theme = theme, .optics = optics };
    for (int i = 0; i < _countof(editor.pixel); ++i) {
        if (cursor && cursor[i] >= 0 && cursor[i] < CCD_POINTS) editor.pixel[i] = cursor[i] + 1;
    }
    if (theme && !theme_brushes_update(&editor.brushes, theme)) editor.theme = NULL;
    wcscpy_s(editor.model, _countof(editor.model), model);
    wcscpy_s(editor.serial, _countof(editor.serial), serial);
    INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_REFERENCE_CALIBRATION), parent,
                                   editor_proc, (LPARAM)&editor);
    theme_brushes_destroy(&editor.brushes);
    return result;
}
