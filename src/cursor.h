#ifndef CCD_CURSOR_H
#define CCD_CURSOR_H

#include "camera.h"

enum { CURSOR_NAME_CAPACITY = 64 };

/* IDs are one-based list positions and can change on deletion. Zero means no cursor. */
typedef int CursorId;

typedef enum { CURSOR_ROLE_NONE, CURSOR_ROLE_A, CURSOR_ROLE_B } CursorRole;

typedef struct {
    CursorId id;
    wchar_t name[CURSOR_NAME_CAPACITY];
    int pixel;          /* Zero-based sample index. */
    double snap_error;  /* Sample index minus requested position, in pixels. */
    CursorRole role;
} Cursor;

/* Zero-initialize before use. Items move when the set is edited. */
typedef struct {
    Cursor *items;
    size_t count, capacity;
    CursorId active_id, next_id;
    bool defaults_pending, dirty;
} CursorSet;

typedef enum { CURSOR_PROFILE_MISSING, CURSOR_PROFILE_LOADED, CURSOR_PROFILE_INVALID } CursorProfileStatus;

void cursor_set_free(CursorSet *set);
const Cursor *cursor_set_find(const CursorSet *set, CursorId id);
CursorId cursor_set_add(CursorSet *set, const wchar_t *name, int pixel);
bool cursor_set_remove(CursorSet *set, CursorId id);
bool cursor_set_rename(CursorSet *set, CursorId id, const wchar_t *name);
bool cursor_set_select(CursorSet *set, CursorId id);
bool cursor_set_move(CursorSet *set, CursorId id, double requested_pixel);
bool cursor_set_set_role(CursorSet *set, CursorId id, CursorRole role);
/* Snapshots ordered A, B. A missing role has pixel -1. */
void cursor_set_role_pixels(const CursorSet *set, int pixels[2]);

/* Choose the color variant against the actual surface. */
COLORREF cursor_color(CursorId id, COLORREF background);

/* Load replaces the contents. Missing storage enables one-time first-frame initialization. */
CursorProfileStatus cursor_profile_load(CursorSet *set, const wchar_t *model, const wchar_t *serial);
bool cursor_profile_save(CursorSet *set, const wchar_t *model, const wchar_t *serial);
bool cursor_set_initialize_defaults(CursorSet *set, const CameraView *frame);

#endif
