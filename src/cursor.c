#include "cursor.h"

#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <share.h>
#include <sys/stat.h>
#include <wchar.h>
#include <wctype.h>

static size_t cursor_index(const CursorSet *set, CursorId id)
{
    if (!set || id <= 0) return SIZE_MAX;
    size_t lo = 0, hi = set->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->items[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < set->count && set->items[lo].id == id ? lo : SIZE_MAX;
}

void cursor_set_free(CursorSet *set)
{
    free(set->items);
    *set = (CursorSet){0};
}

const Cursor *cursor_set_find(const CursorSet *set, CursorId id)
{
    size_t index = cursor_index(set, id);
    return index == SIZE_MAX ? NULL : &set->items[index];
}

static bool valid_name(const wchar_t *name)
{
    size_t length = wcsnlen(name, CURSOR_NAME_CAPACITY);
    if (!length || length == CURSOR_NAME_CAPACITY) return false;
    bool visible = false;
    for (size_t i = 0; i < length; ++i) {
        wchar_t ch = name[i];
        if (ch < 0x20 || ch == 0x7f || (ch >= 0xdc00 && ch <= 0xdfff)) return false;
        if (ch >= 0xd800 && ch <= 0xdbff) {
            if (++i == length || name[i] < 0xdc00 || name[i] > 0xdfff) return false;
        }
        if (!iswspace(ch)) visible = true;
    }
    return visible;
}

static bool reserve(CursorSet *set, size_t required)
{
    if (required <= set->capacity) return true;
    size_t capacity = set->capacity ? set->capacity * 2 : 8;
    if (capacity < required) capacity = required;
    if (capacity > SIZE_MAX / sizeof(Cursor)) return false;
    Cursor *items = realloc(set->items, capacity * sizeof(*items));
    if (!items) return false;
    set->items = items;
    set->capacity = capacity;
    return true;
}

/* Old IDs are sorted and can only move down, so the active ID can be
   remapped in place without matching a later record. */
static void renumber_cursors(CursorSet *set, size_t first)
{
    for (size_t i = first; i < set->count; ++i) {
        Cursor *cursor = &set->items[i];
        CursorId old_id = cursor->id;
        CursorId new_id = (CursorId)i + 1;
        if (old_id == new_id) continue;
        wchar_t old_default[CURSOR_NAME_CAPACITY];
        swprintf_s(old_default, _countof(old_default), L"游标 %d", old_id);
        if (!wcscmp(cursor->name, old_default))
            swprintf_s(cursor->name, _countof(cursor->name), L"游标 %d", new_id);
        cursor->id = new_id;
        if (set->active_id == old_id) set->active_id = new_id;
    }
    set->next_id = (CursorId)set->count + 1;
}

CursorId cursor_set_add(CursorSet *set, const wchar_t *name, int pixel)
{
    if (set->count >= INT_MAX - 1 || pixel < 0 || pixel >= CCD_POINTS) return 0;
    CursorId id = (CursorId)set->count + 1;
    Cursor cursor = {.id = id, .pixel = pixel};
    if (name) {
        if (!valid_name(name)) return 0;
        wcscpy_s(cursor.name, _countof(cursor.name), name);
    } else {
        swprintf_s(cursor.name, _countof(cursor.name), L"游标 %d", id);
    }
    if (!reserve(set, set->count + 1)) return 0;
    set->items[set->count++] = cursor;
    set->next_id = id + 1;
    set->active_id = id;
    set->defaults_pending = false;
    set->dirty = true;
    return id;
}

bool cursor_set_remove(CursorSet *set, CursorId id)
{
    size_t index = cursor_index(set, id);
    if (index == SIZE_MAX) return false;
    bool removed_active = set->active_id == id;
    --set->count;
    memmove(&set->items[index], &set->items[index + 1], (set->count - index) * sizeof(Cursor));
    renumber_cursors(set, index);
    if (removed_active)
        set->active_id = set->count ? set->items[index < set->count ? index : set->count - 1].id : 0;
    set->dirty = true;
    return true;
}

bool cursor_set_rename(CursorSet *set, CursorId id, const wchar_t *name)
{
    size_t index = cursor_index(set, id);
    if (index == SIZE_MAX || !name || !valid_name(name)) return false;
    Cursor *cursor = &set->items[index];
    if (wcscmp(cursor->name, name)) {
        wcscpy_s(cursor->name, _countof(cursor->name), name);
        set->dirty = true;
    }
    return true;
}

bool cursor_set_select(CursorSet *set, CursorId id)
{
    if (!set || (id != 0 && !cursor_set_find(set, id))) return false;
    if (set->active_id != id) {
        set->active_id = id;
        set->dirty = true;
    }
    return true;
}

bool cursor_set_move(CursorSet *set, CursorId id, double requested_pixel)
{
    size_t index = cursor_index(set, id);
    if (index == SIZE_MAX || !isfinite(requested_pixel)) return false;
    requested_pixel = fmin(fmax(requested_pixel, 0.0), CCD_POINTS - 1);
    int pixel = (int)lround(requested_pixel);
    double snap_error = pixel - requested_pixel;
    Cursor *cursor = &set->items[index];
    if (cursor->pixel != pixel || cursor->snap_error != snap_error) {
        cursor->pixel = pixel;
        cursor->snap_error = snap_error;
        set->dirty = true;
    }
    return true;
}

bool cursor_set_set_role(CursorSet *set, CursorId id, CursorRole role)
{
    size_t index = cursor_index(set, id);
    if (index == SIZE_MAX || (role != CURSOR_ROLE_NONE && role != CURSOR_ROLE_A && role != CURSOR_ROLE_B))
        return false;
    if (set->items[index].role == role) return true;
    if (role != CURSOR_ROLE_NONE) {
        for (size_t i = 0; i < set->count; ++i) {
            if (set->items[i].role == role) {
                set->items[i].role = CURSOR_ROLE_NONE;
                break;
            }
        }
    }
    set->items[index].role = role;
    set->dirty = true;
    return true;
}

void cursor_set_role_pixels(const CursorSet *set, int pixels[2])
{
    pixels[0] = pixels[1] = -1;
    if (!set) return;
    for (size_t i = 0; i < set->count; ++i) {
        const Cursor *cursor = &set->items[i];
        if (cursor->role == CURSOR_ROLE_A) pixels[0] = cursor->pixel;
        if (cursor->role == CURSOR_ROLE_B) pixels[1] = cursor->pixel;
    }
}

static double color_channel(BYTE value)
{
    double channel = value / 255.0;
    return channel <= 0.04045 ? channel / 12.92 : pow((channel + 0.055) / 1.055, 2.4);
}

static double luminance(COLORREF color)
{
    return 0.2126 * color_channel(GetRValue(color)) + 0.7152 * color_channel(GetGValue(color)) +
           0.0722 * color_channel(GetBValue(color));
}

COLORREF cursor_color(CursorId id, COLORREF background)
{
    static const COLORREF bright[] = {
        RGB(255, 193, 107), RGB(103, 224, 207), RGB(245, 149, 204), RGB(159, 191, 255),
        RGB(195, 231, 123), RGB(255, 158, 140), RGB(205, 171, 255), RGB(121, 219, 255)
    };
    static const COLORREF dark[] = {
        RGB(139, 75, 0), RGB(0, 110, 96), RGB(140, 37, 101), RGB(41, 83, 163),
        RGB(68, 101, 0), RGB(156, 52, 38), RGB(99, 57, 157), RGB(0, 101, 137)
    };
    size_t index = id > 0 ? (size_t)(id - 1) % _countof(bright) : 0;
    double base = luminance(background) + 0.05;
    double light = luminance(bright[index]) + 0.05, shade = luminance(dark[index]) + 0.05;
    if (light / base >= 4.5) return bright[index];
    if (base / shade >= 4.5) return dark[index];
    return base / 0.05 > 1.05 / base ? RGB(0, 0, 0) : RGB(255, 255, 255);
}

bool cursor_set_initialize_defaults(CursorSet *set, const CameraView *frame)
{
    if (!set->defaults_pending || !frame || !frame->frame_count) return false;
    int peak = 0;
    for (int i = 1; i < CCD_POINTS; ++i) {
        if (frame->samples[i] > frame->samples[peak]) peak = i;
    }
    CursorId id = cursor_set_add(set, L"峰值", peak);
    if (!id) return false;
    cursor_set_set_role(set, id, CURSOR_ROLE_A);
    return true;
}

/* An explicitly versioned Windows profile. Names are UTF-16 code units. */
typedef struct {
    char magic[8];
    uint32_t count;
    int32_t active_id, next_id;
    uint32_t reserved;
} ProfileHeader;

typedef struct {
    int32_t id, pixel, role, reserved;
    double snap_error;
    wchar_t name[CURSOR_NAME_CAPACITY];
} ProfileCursor;

static const char profile_magic[8] = {'M', 'S', 'C', 'U', 'R', '0', '0', '1'};
_Static_assert(sizeof(ProfileHeader) == 24, "Cursor profile header layout");
_Static_assert(sizeof(ProfileCursor) == 152, "Cursor profile record layout");

/* Separate components preserve identity even when names contain punctuation or separators. */
static bool encode_identity(const wchar_t *identity, wchar_t encoded[125])
{
    static const wchar_t hex[] = L"0123456789abcdef";
    if (!identity) return false;
    size_t length = wcsnlen(identity, 32);
    if (!length || length == 32) return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned code = towupper(identity[i]);
        encoded[i * 4] = hex[(code >> 12) & 15];
        encoded[i * 4 + 1] = hex[(code >> 8) & 15];
        encoded[i * 4 + 2] = hex[(code >> 4) & 15];
        encoded[i * 4 + 3] = hex[code & 15];
    }
    encoded[length * 4] = 0;
    return true;
}

enum { PROFILE_PATH_CAPACITY = 2400 };

static bool ensure_directory(const wchar_t *path)
{
    return CreateDirectoryW(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool profile_path(wchar_t path[PROFILE_PATH_CAPACITY],
                         const wchar_t *model, const wchar_t *serial, bool create)
{
    wchar_t local[2048], absolute[2048], root[2100], profiles[2140], folder[2300];
    wchar_t encoded_model[125], encoded_serial[125];
    if (!encode_identity(model, encoded_model) || !encode_identity(serial, encoded_serial))
        return false;
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, _countof(local));
    if (!length || length >= _countof(local)) return false;
    length = GetFullPathNameW(local, _countof(absolute), absolute, NULL);
    if (!length || length >= _countof(absolute)) return false;
    /* The complete encoded model and serial can exceed MAX_PATH. */
    const wchar_t *prefix = L"\\\\?\\";
    const wchar_t *base = absolute;
    if (!wcsncmp(absolute, L"\\\\?\\", 4)) {
        prefix = L"";
    } else if (!wcsncmp(absolute, L"\\\\", 2)) {
        prefix = L"\\\\?\\UNC\\";
        base += 2;
    }
    if (swprintf_s(root, _countof(root), L"%ls%ls\\MightexSpectrum", prefix, base) < 0 ||
        swprintf_s(profiles, _countof(profiles), L"%ls\\cursors", root) < 0) return false;
    if (swprintf_s(folder, _countof(folder), L"%ls\\device-%ls", profiles, encoded_model) < 0 ||
        swprintf_s(path, PROFILE_PATH_CAPACITY, L"%ls\\%ls.bin", folder, encoded_serial) < 0) return false;
    return !create || (ensure_directory(root) && ensure_directory(profiles) && ensure_directory(folder));
}

static bool read_profile(FILE *file, CursorSet *set)
{
    ProfileHeader header;
    if (fread(&header, sizeof(header), 1, file) != 1 ||
        memcmp(header.magic, profile_magic, sizeof(profile_magic)) || header.reserved ||
        header.next_id <= 0 || header.count >= (uint32_t)header.next_id ||
        _filelengthi64(_fileno(file)) != (int64_t)sizeof(header) + header.count * (int64_t)sizeof(ProfileCursor) ||
        !reserve(set, header.count)) return false;

    unsigned used_roles = 0;
    CursorId last_id = 0;
    for (uint32_t i = 0; i < header.count; ++i) {
        ProfileCursor record;
        if (fread(&record, sizeof(record), 1, file) != 1 || record.id <= last_id ||
            record.id >= header.next_id || record.pixel < 0 || record.pixel >= CCD_POINTS ||
            record.role < CURSOR_ROLE_NONE || record.role > CURSOR_ROLE_B || record.reserved ||
            !isfinite(record.snap_error) || fabs(record.snap_error) > 0.5 || !valid_name(record.name))
            return false;
        if (record.role != CURSOR_ROLE_NONE) {
            unsigned bit = 1u << record.role;
            if (used_roles & bit) return false;
            used_roles |= bit;
        }
        Cursor *cursor = &set->items[set->count++];
        *cursor = (Cursor){.id = record.id, .pixel = record.pixel, .snap_error = record.snap_error,
                           .role = (CursorRole)record.role};
        wcscpy_s(cursor->name, _countof(cursor->name), record.name);
        last_id = record.id;
    }
    if (header.active_id && !cursor_set_find(set, header.active_id)) return false;
    set->active_id = header.active_id;
    renumber_cursors(set, 0);
    return true;
}

CursorProfileStatus cursor_profile_load(CursorSet *set, const wchar_t *model, const wchar_t *serial)
{
    cursor_set_free(set);
    wchar_t path[PROFILE_PATH_CAPACITY];
    if (!profile_path(path, model, serial, false)) return CURSOR_PROFILE_INVALID;
    FILE *file = NULL;
    if (_wfopen_s(&file, path, L"rb")) {
        DWORD error = GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return CURSOR_PROFILE_INVALID;
        set->defaults_pending = true;
        return CURSOR_PROFILE_MISSING;
    }
    bool loaded = read_profile(file, set);
    fclose(file);
    if (loaded) return CURSOR_PROFILE_LOADED;
    cursor_set_free(set);
    return CURSOR_PROFILE_INVALID;
}

bool cursor_profile_save(CursorSet *set, const wchar_t *model, const wchar_t *serial)
{
    if (set->defaults_pending || !set->dirty) return true;
    static volatile LONG save_sequence;
    wchar_t path[PROFILE_PATH_CAPACITY], temporary[PROFILE_PATH_CAPACITY + 32];
    if (!profile_path(path, model, serial, true) ||
        swprintf_s(temporary, _countof(temporary), L"%ls.%08lx.%08lx.tmp", path,
                   GetCurrentProcessId(), (DWORD)InterlockedIncrement(&save_sequence)) < 0) return false;
    int descriptor;
    if (_wsopen_s(&descriptor, temporary, _O_BINARY | _O_WRONLY | _O_CREAT | _O_EXCL,
                  _SH_DENYRW, _S_IREAD | _S_IWRITE)) return false;
    FILE *file = _wfdopen(descriptor, L"wb");
    if (!file) {
        _close(descriptor);
        DeleteFileW(temporary);
        return false;
    }

    ProfileHeader header = {.count = (uint32_t)set->count, .active_id = set->active_id,
                            .next_id = set->next_id ? set->next_id : 1};
    memcpy(header.magic, profile_magic, sizeof(profile_magic));
    bool saved = fwrite(&header, sizeof(header), 1, file) == 1;
    for (size_t i = 0; saved && i < set->count; ++i) {
        const Cursor *cursor = &set->items[i];
        ProfileCursor record = {.id = cursor->id, .pixel = cursor->pixel, .role = cursor->role,
                                .snap_error = cursor->snap_error};
        wcscpy_s(record.name, _countof(record.name), cursor->name);
        saved = fwrite(&record, sizeof(record), 1, file) == 1;
    }
    if (saved) saved = !fflush(file) && !_commit(_fileno(file));
    if (fclose(file)) saved = false;
    if (saved) saved = MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!saved) DeleteFileW(temporary);
    else set->dirty = false;
    return saved;
}
