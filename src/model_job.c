/* One local job directory per dialog. No hardware handles or user-selected paths on the command line. */
#include "model_job.h"
#include <objbase.h>
#include <stdlib.h>
#include <wchar.h>

void model_file(const ModelJob *job, const wchar_t *name, wchar_t path[MODEL_PATH])
{
    swprintf_s(path, MODEL_PATH, L"%ls\\%ls", job->directory, name);
}

static void discard(const ModelJob *job, const wchar_t *name)
{
    wchar_t path[MODEL_PATH];
    model_file(job, name, path);
    DeleteFileW(path);
}

static void reset_task(const ModelJob *job)
{
    static const wchar_t *files[] = { L"request.tsv", L"progress.tsv", L"progress.tsv.tmp", L"result.tsv",
        L"result.tsv.tmp", L"question", L"question.tmp", L"answer", L"answer.tmp", L"cancel", L"cancel.tmp" };
    for (int i = 0; i < _countof(files); ++i) discard(job, files[i]);
}

bool model_init(ModelJob *job)
{
    wchar_t temp[MODEL_PATH], guid[48];
    GUID id;
    DWORD n = GetModuleFileNameW(NULL, job->root, MODEL_PATH);
    if (!n || n >= MODEL_PATH - 128) return false;
    for (int i = 0; i < 2; ++i) {
        wchar_t *sep = wcsrchr(job->root, L'\\');
        if (!sep) return false;
        *sep = 0;
    }
    n = GetTempPathW(MODEL_PATH, temp);
    if (!n || n >= MODEL_PATH - 128 || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, guid, _countof(guid)))
        return false;
    swprintf_s(job->directory, MODEL_PATH, L"%lsSpectrumModel-%ls", temp, guid);
    if (!CreateDirectoryW(job->directory, NULL)) {
        job->directory[0] = 0;
        return false;
    }
    job->group = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    return job->group && SetInformationJobObject(job->group, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
}

void model_destroy(ModelJob *job)
{
    if (job->group) CloseHandle(job->group);
    if (job->process) CloseHandle(job->process);
    if (job->directory[0]) {
        reset_task(job);
        discard(job, L"preview.npz");
        discard(job, L"export.csv");
        RemoveDirectoryW(job->directory);
    }
}

wchar_t *model_read(const ModelJob *job, const wchar_t *name)
{
    wchar_t path[MODEL_PATH];
    model_file(job, name, path);
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    DWORD length = GetFileSize(file, NULL), read = 0;
    char *bytes = length && length <= 32 * 1024 * 1024 ? malloc(length) : NULL;
    wchar_t *text = NULL;
    if (bytes && ReadFile(file, bytes, length, &read, NULL) && read == length) {
        text = calloc((size_t)length + 1, sizeof(wchar_t));
        if (text && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)length, text, (int)length)) {
            free(text);
            text = NULL;
        }
    }
    CloseHandle(file);
    free(bytes);
    return text;
}

bool model_signal(const ModelJob *job, const wchar_t *name, const char *text)
{
    wchar_t path[MODEL_PATH], pending[MODEL_PATH];
    model_file(job, name, path);
    swprintf_s(pending, MODEL_PATH, L"%ls.tmp", path);
    FILE *file;
    if (_wfopen_s(&file, pending, L"wb")) return false;
    bool ok = fputs(text, file) >= 0;
    return fclose(file) == 0 && ok && MoveFileExW(pending, path, MOVEFILE_REPLACE_EXISTING);
}

FILE *model_request(const ModelJob *job, const wchar_t *action)
{
    reset_task(job);
    wchar_t path[MODEL_PATH];
    model_file(job, L"request.tsv", path);
    FILE *file;
    if (_wfopen_s(&file, path, L"wt, ccs=UTF-8")) return NULL;
    fwprintf(file, MODEL_PROTOCOL L"\t%ls\n", action);
    return file;
}

static bool python_path(wchar_t *path)
{
    const HKEY hives[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (int i = 0; i < _countof(hives); ++i) {
        DWORD size = MODEL_PATH * sizeof(wchar_t);
        if (RegGetValueW(hives[i], L"Software\\Python\\PythonCore\\3.11\\InstallPath", L"ExecutablePath",
                         RRF_RT_REG_SZ, NULL, path, &size) == ERROR_SUCCESS &&
            GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}

const wchar_t *model_launch(ModelJob *job, FILE *request)
{
    if (!request) return L"无法创建任务，请检查临时目录权限。";
    bool ok = !ferror(request);
    if (fclose(request) || !ok) return L"无法写入任务，请检查磁盘空间。";
    wchar_t python[MODEL_PATH], script[MODEL_PATH], command[3 * MODEL_PATH + 64];
    swprintf_s(script, MODEL_PATH, L"%ls\\modeling\\worker.py", job->root);
    if (GetFileAttributesW(script) == INVALID_FILE_ATTRIBUTES)
        return L"找不到 modeling\\worker.py，请将程序保留在原项目的 dist 文件夹中。";
    if (!python_path(python)) return L"未找到 Python 3.11，请检查本机 Python 安装。";
    swprintf_s(command, _countof(command), L"\"%ls\" -I -B -X utf8 \"%ls\" \"%ls\"", python, script, job->directory);
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(python, command, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        NULL, job->directory, &si, &pi)) return L"无法启动本机 Python 3.11。";
    ok = AssignProcessToJobObject(job->group, pi.hProcess) && ResumeThread(pi.hThread) != (DWORD)-1;
    CloseHandle(pi.hThread);
    if (!ok) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        return L"无法建立独立计算进程，请检查系统权限。";
    }
    job->process = pi.hProcess;
    job->start = GetTickCount64();
    return NULL;
}
