/* 16 <-> 32-bit handle translation.
 *
 * Windows (HWND) need none: USER32 window handles are below 0x8000 by design.
 * GDI32 objects are (index << 4 | type) with index < 16384, which does not
 * fit in 16 bits, so a GDI handle becomes (index << 2 | 2) and the table
 * remembers the full 32-bit value. Other USER objects (icons, cursors,
 * menus, accelerator tables) pass through when they fit and otherwise get
 * an entry in a small two-way table. */
#include "w16.h"

static u32 gdi32_of[16384];

u16 H16(HGDIOBJ h)
{
    u32 v = (u32)h;
    if (!v)
        return 0;
    u32 idx = v >> 4;
    if (idx >= 16384 || (v >> 18)) {
        /* not a GDI32 table handle (should not happen): keep a mapping */
        return HU16((HANDLE)h);
    }
    gdi32_of[idx] = v;
    return (u16)((idx << 2) | 2);
}

HGDIOBJ H32(u16 h)
{
    if (!h)
        return NULL;
    if ((h & 3) == 2) {
        u32 v = gdi32_of[h >> 2];
        if (v)
            return (HGDIOBJ)v;
    }
    return (HGDIOBJ)HU32(h);
}

#define NU 4096
static u32 u32_of[NU];

u16 HU16(HANDLE h)
{
    u32 v = (u32)h;
    if (!v)
        return 0;
    if (v < 0x10000 && (v & 3) != 1)
        return (u16)v;
    for (int i = 0; i < NU; i++)
        if (u32_of[i] == v)
            return (u16)(0x4001 + i * 4);
    for (int i = 0; i < NU; i++)
        if (!u32_of[i]) {
            u32_of[i] = v;
            return (u16)(0x4001 + i * 4);
        }
    w16_log("WIN16: handle table full");
    return 0;
}

HANDLE HU32(u16 h)
{
    if (!h)
        return NULL;
    if ((h & 3) == 1 && h >= 0x4001) {
        u32 i = (h - 0x4001) / 4;
        if (i < NU && u32_of[i])
            return (HANDLE)u32_of[i];
    }
    return (HANDLE)(u32)h;
}

/* per-window 16-bit instance handle (GWW_HINSTANCE) */
static u16 winst[0x10000];
u16 hinst16_of_window(HWND h)
{
    u32 v = (u32)h;
    if (v >= 0x10000)
        return 0;
    return winst[v];
}
void set_hinst16_of_window(HWND h, u16 inst)
{
    u32 v = (u32)h;
    if (v < 0x10000)
        winst[v] = inst;
}
