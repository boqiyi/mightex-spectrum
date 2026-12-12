#pragma once
#include <windows.h>
#include <stdio.h>
#include <stdbool.h>

#define MODEL_PATH 2048
#define MODEL_PROTOCOL L"spectra-v1"

typedef struct {
    wchar_t directory[MODEL_PATH], root[MODEL_PATH];
    HANDLE process, group;
    ULONGLONG start;
} ModelJob;

bool model_init(ModelJob *job);
void model_destroy(ModelJob *job);
void model_file(const ModelJob *job, const wchar_t *name, wchar_t path[MODEL_PATH]);
wchar_t *model_read(const ModelJob *job, const wchar_t *name);
bool model_signal(const ModelJob *job, const wchar_t *name, const char *text);
FILE *model_request(const ModelJob *job, const wchar_t *action);
const wchar_t *model_launch(ModelJob *job, FILE *request);
void model_show(HWND owner, HINSTANCE instance);
