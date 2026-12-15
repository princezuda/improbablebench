/* GDI32: the USER/GDI lock, the shared heap, the object table, stock objects
 * and one-time initialisation. */
#include "gdi.h"
#include "dispinfo.h"

static GLOCK glock;
static HANDLE shared_heap;
GOBJ *gdi_objects;
static volatile LONG initialised;
static int alloc_hint = 64;
SURF *screen_surface;
struct dispinfo *disp_info;
static HGDIOBJ stock[STOCK_LAST + 2];

/* ------------------------------------------------------------------ lock */
/* The lock is deliberately unfair (whoever asks first when it is free gets
 * it: cheap, and no convoys under CPU load), with one guard against
 * starvation: a waiter that has waited GLOCK_STARVE_MS keeps refreshing
 * starve_tick, and while that is fresh an unlock does not free the lock but
 * reserves it (GLOCK_HANDOFF) for a starving waiter. If nobody claims a
 * reservation within GLOCK_CLAIM_MS (the waiter died, or is not being
 * scheduled), anyone may take it, so a reservation can never hang USER.
 * Without this, a program in a tight loop of USER calls held the lock nearly
 * all the time and a process trying to exit waited tens of seconds. */
#define GLOCK_STARVE_MS 200
#define GLOCK_CLAIM_MS 50
void WINAPI InfUserLock(void)
{
    LONG me = GetCurrentThreadId();
    if (glock.owner == me) {
        glock.recursion++;
        return;
    }
    DWORD t0 = GetTickCount();
    BOOL starving = FALSE;
    for (;;) {
        LONG cur = glock.owner;
        if (cur == 0 && __sync_bool_compare_and_swap(&glock.owner, 0, me))
            break;
        if (cur == GLOCK_HANDOFF &&
            (starving || GetTickCount() - glock.handoff_tick > GLOCK_CLAIM_MS) &&
            __sync_bool_compare_and_swap(&glock.owner, GLOCK_HANDOFF, me))
            break;
        if (!starving && GetTickCount() - t0 >= GLOCK_STARVE_MS)
            starving = TRUE;
        if (starving)
            glock.starve_tick = GetTickCount();
        cur = glock.owner;
        if (cur) {
            __sync_add_and_fetch(&glock.waiters, 1);
            SYSCALL(SYS_WAIT_ADDRESS, (u32)&glock.owner, (u32)cur, cur == GLOCK_HANDOFF ? 5 : 10);
            __sync_sub_and_fetch(&glock.waiters, 1);
        }
    }
    glock.recursion = 1;
}

void WINAPI InfUserUnlock(void)
{
    LONG me = GetCurrentThreadId();
    if (glock.owner != me)
        return;
    if (--glock.recursion > 0)
        return;
    glock.recursion = 0;
    if (glock.waiters && GetTickCount() - glock.starve_tick < GLOCK_CLAIM_MS) {
        glock.handoff_tick = GetTickCount();
        glock.owner = GLOCK_HANDOFF;            /* reserved for whoever is starving */
        SYSCALL(SYS_WAKE_ADDRESS, (u32)&glock.owner, 64);
        return;
    }
    __sync_lock_release(&glock.owner);
    if (glock.waiters)
        SYSCALL(SYS_WAKE_ADDRESS, (u32)&glock.owner, 1);
}

BOOL WINAPI InfUserLockHeld(void) { return glock.owner == (LONG)GetCurrentThreadId(); }

/* ------------------------------------------------------------------ shared heap */
void *WINAPI InfSharedAlloc(DWORD n) { return HeapAlloc(shared_heap, 0, n ? n : 1); }
void *WINAPI InfSharedZalloc(DWORD n) { return HeapAlloc(shared_heap, HEAP_ZERO_MEMORY, n ? n : 1); }
void *WINAPI InfSharedRealloc(void *p, DWORD n)
{
    if (!p)
        return InfSharedAlloc(n);
    return HeapReAlloc(shared_heap, 0, p, n ? n : 1);
}
void WINAPI InfSharedFree(void *p)
{
    if (p)
        HeapFree(shared_heap, 0, p);
}
char *WINAPI InfSharedStrdup(const char *s)
{
    if (!s)
        return NULL;
    int l = lstrlenA(s) + 1;
    char *d = InfSharedAlloc(l);
    if (d)
        memcpy(d, s, l);
    return d;
}

/* ------------------------------------------------------------------ quotas
 * The object table and the shared heap are one pool for every process, so
 * each process may hold at most GDI_PROC_MAX objects and GDI_PROC_PIXELS
 * bytes of bitmap memory (Windows has the same per-process GDI quota). A
 * program that leaks objects in a loop runs into its own limit while the
 * desktop and everyone else can still create pens and paint. */
#define GDI_PROC_MAX    4000
#define GDI_PROC_PIXELS (96u * 1024 * 1024)
typedef struct {
    DWORD pid;
    LONG objects;
    DWORD pixels;
} GQUOTA;
static GQUOTA gquota[256];

static GQUOTA *quota_for(DWORD pid, BOOL create)
{
    GQUOTA *freeslot = NULL;
    for (int i = 0; i < 256; i++) {
        if (gquota[i].pid == pid && (gquota[i].objects || gquota[i].pixels))
            return &gquota[i];
        if (!freeslot && !gquota[i].objects && !gquota[i].pixels)
            freeslot = &gquota[i];
    }
    if (!create || !freeslot)
        return NULL;
    freeslot->pid = pid;
    return freeslot;
}

void gdi_quota_release(GOBJ *o)
{
    if (o->type == GT_FREE || o->stock)
        return;
    GQUOTA *q = quota_for(o->owner_pid, FALSE);
    if (q && q->objects > 0)
        q->objects--;
}

BOOL gdi_bitmap_size_ok(int w, int h, int bpp, DWORD *bytes)
{
    if (w <= 0 || h <= 0 || w > 32767 || h > 32767)
        return FALSE;
    unsigned long long rb = (((unsigned long long)w * (unsigned)bpp + 31) / 32) * 4;
    unsigned long long n = rb * (unsigned)h;
    if (n > 64u * 1024 * 1024)
        return FALSE;
    if (bytes)
        *bytes = (DWORD)n;
    return TRUE;
}

BOOL gdi_bitmap_charge(DWORD bytes)
{
    LOCK();
    GQUOTA *q = quota_for(GetCurrentProcessId(), TRUE);
    BOOL ok = !q || q->pixels + bytes <= GDI_PROC_PIXELS;
    if (ok && q)
        q->pixels += bytes;
    UNLOCK();
    if (!ok)
        inf_log("GDI: bitmap memory quota reached");
    return ok;
}

void gdi_bitmap_uncharge(DWORD pid, DWORD bytes)
{
    LOCK();
    GQUOTA *q = quota_for(pid, FALSE);
    if (q)
        q->pixels = q->pixels >= bytes ? q->pixels - bytes : 0;
    UNLOCK();
}

int WINAPI InfGdiProcessObjectCount(DWORD pid)
{
    if (!pid)
        pid = GetCurrentProcessId();
    int n = 0;
    LOCK();
    for (int i = 64; i < GDI_MAX_OBJECTS; i++)
        if (gdi_objects[i].type != GT_FREE && !gdi_objects[i].stock && gdi_objects[i].owner_pid == pid)
            n++;
    /* keep the quota's fast counter honest */
    GQUOTA *q = quota_for(pid, n > 0);
    if (q)
        q->objects = n;
    UNLOCK();
    return n;
}

/* ------------------------------------------------------------------ objects */
HGDIOBJ gdi_alloc(int type)
{
    LOCK();
    DWORD me = GetCurrentProcessId();
    GQUOTA *q = quota_for(me, TRUE);
    if (q && q->objects >= GDI_PROC_MAX) {
        /* the counter is a fast path: recount exactly before refusing */
        int n = 0;
        for (int i = 64; i < GDI_MAX_OBJECTS; i++)
            if (gdi_objects[i].type != GT_FREE && !gdi_objects[i].stock && gdi_objects[i].owner_pid == me)
                n++;
        q->objects = n;
    }
    if (q && q->objects >= GDI_PROC_MAX) {
        UNLOCK();
        static DWORD last;
        if (GetTickCount() - last > 1000) {
            last = GetTickCount();
            inf_log("GDI: process object quota reached");
        }
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    HGDIOBJ h = NULL;
    for (int k = 0; k < GDI_MAX_OBJECTS; k++) {
        int i = alloc_hint + k;
        if (i >= GDI_MAX_OBJECTS)
            i = 64 + (i - GDI_MAX_OBJECTS);
        if (i < 64)
            continue;
        if (gdi_objects[i].type == GT_FREE) {
            GOBJ *o = &gdi_objects[i];
            memset(&o->u, 0, sizeof o->u);
            o->type = type;
            o->stock = 0;
            o->owner_pid = me;
            o->seq++;
            alloc_hint = i + 1;
            if (q)
                q->objects++;
            h = (HGDIOBJ)((i << 4) | type);
            break;
        }
    }
    UNLOCK();
    if (!h)
        inf_log("GDI object table full");
    return h;
}

GOBJ *gdi_get(HGDIOBJ h, int type)
{
    u32 v = (u32)h;
    u32 i = (v >> 4) & 0x3FFF;
    if (!v || (v >> 18) || i >= GDI_MAX_OBJECTS)
        return NULL;
    GOBJ *o = &gdi_objects[i];
    if (o->type == GT_FREE || (int)(v & 15) != o->type)
        return NULL;
    if (type >= 0 && o->type != type)
        return NULL;
    return o;
}

void gdi_free(HGDIOBJ h)
{
    GOBJ *o = gdi_get(h, -1);
    if (o && !o->stock) {
        gdi_quota_release(o);
        o->type = GT_FREE;
    }
}

DWORD WINAPI GetObjectType(HGDIOBJ h)
{
    GOBJ *o = gdi_get(h, -1);
    if (!o)
        return 0;
    switch (o->type) {
    case GT_DC: return o->u.dc && o->u.dc->type == DCT_MEMORY ? OBJ_MEMDC : OBJ_DC;
    case GT_PEN: return OBJ_PEN;
    case GT_BRUSH: return OBJ_BRUSH;
    case GT_FONT: return OBJ_FONT;
    case GT_BITMAP: return OBJ_BITMAP;
    case GT_REGION: return OBJ_REGION;
    case GT_PALETTE: return OBJ_PAL;
    case GT_METADC: return OBJ_METADC;
    case GT_METAFILE: return OBJ_METAFILE;
    case GT_EXTPEN: return OBJ_EXTPEN;
    case GT_ENHMETA: return OBJ_ENHMETAFILE;
    }
    return 0;
}

static HGDIOBJ make_stock(int slot, int type)
{
    GOBJ *o = &gdi_objects[slot];
    memset(o, 0, sizeof *o);
    o->type = type;
    o->stock = 1;
    return (HGDIOBJ)((slot << 4) | type);
}

HGDIOBJ WINAPI GetStockObject(int i)
{
    if (i < 0 || i > STOCK_LAST)
        return NULL;
    return stock[i];
}

HPALETTE default_palette;

static void make_stock_objects(void)
{
    int slot = 2;   /* handles from 0x20 up: 1..31 are COLOR_x + 1 brush values to USER */
    HGDIOBJ h;
#define SBRUSH(idx, c, st)                                                                                           \
    h = make_stock(slot++, GT_BRUSH);                                                                                \
    gdi_objects[H2I(h)].u.brush.style = st;                                                                          \
    gdi_objects[H2I(h)].u.brush.color = c;                                                                           \
    gdi_objects[H2I(h)].u.brush.syscolor = -1;                                                                       \
    stock[idx] = h;
    SBRUSH(WHITE_BRUSH, RGB(255, 255, 255), BS_SOLID);
    SBRUSH(LTGRAY_BRUSH, RGB(192, 192, 192), BS_SOLID);
    SBRUSH(GRAY_BRUSH, RGB(128, 128, 128), BS_SOLID);
    SBRUSH(DKGRAY_BRUSH, RGB(64, 64, 64), BS_SOLID);
    SBRUSH(BLACK_BRUSH, RGB(0, 0, 0), BS_SOLID);
    SBRUSH(NULL_BRUSH, 0, BS_NULL);
#define SPEN(idx, c, st)                                                                                             \
    h = make_stock(slot++, GT_PEN);                                                                                  \
    gdi_objects[H2I(h)].u.pen.style = st;                                                                            \
    gdi_objects[H2I(h)].u.pen.width = 0;                                                                             \
    gdi_objects[H2I(h)].u.pen.color = c;                                                                             \
    stock[idx] = h;
    SPEN(WHITE_PEN, RGB(255, 255, 255), PS_SOLID);
    SPEN(BLACK_PEN, 0, PS_SOLID);
    SPEN(NULL_PEN, 0, PS_NULL);
    static const struct { int idx; const char *face; int h; int w; int pitch; int cs; } fonts[] = {
        { OEM_FIXED_FONT, "Terminal", 12, 400, FIXED_PITCH, OEM_CHARSET },
        { ANSI_FIXED_FONT, "Courier", 13, 400, FIXED_PITCH, ANSI_CHARSET },
        { ANSI_VAR_FONT, "MS Sans Serif", 13, 400, VARIABLE_PITCH, ANSI_CHARSET },
        { SYSTEM_FONT, "System", 16, 700, VARIABLE_PITCH, ANSI_CHARSET },
        { DEVICE_DEFAULT_FONT, "System", 16, 700, VARIABLE_PITCH, ANSI_CHARSET },
        { SYSTEM_FIXED_FONT, "Fixedsys", 15, 400, FIXED_PITCH, ANSI_CHARSET },
        { DEFAULT_GUI_FONT, "MS Sans Serif", 13, 400, VARIABLE_PITCH, ANSI_CHARSET },
    };
    for (unsigned k = 0; k < sizeof fonts / sizeof fonts[0]; k++) {
        h = make_stock(slot++, GT_FONT);
        LOGFONTA *lf = &gdi_objects[H2I(h)].u.font.lf;
        memset(lf, 0, sizeof *lf);
        lf->lfHeight = fonts[k].h;
        lf->lfWeight = fonts[k].w;
        lf->lfPitchAndFamily = fonts[k].pitch;
        lf->lfCharSet = fonts[k].cs;
        lstrcpyA(lf->lfFaceName, fonts[k].face);
        stock[fonts[k].idx] = h;
    }
    /* default palette: the 20 static colours */
    h = make_stock(slot++, GT_PALETTE);
    PALETTE_OBJ *p = InfSharedZalloc(sizeof *p);
    static const u32 sys20[20] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080,
                                   0xC0C0C0, 0xC0DCC0, 0xA6CAF0, 0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000,
                                   0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
    p->n = 20;
    for (int i = 0; i < 20; i++) {
        p->e[i].peRed = GetRValue(sys20[i] >> 0) ? (sys20[i] >> 16) & 0xFF : (sys20[i] >> 16) & 0xFF;
        p->e[i].peGreen = (sys20[i] >> 8) & 0xFF;
        p->e[i].peBlue = sys20[i] & 0xFF;
    }
    gdi_objects[H2I(h)].u.pal = p;
    stock[DEFAULT_PALETTE] = h;
    default_palette = h;
    /* DC_BRUSH / DC_PEN (not Win95, but harmless) */
    SBRUSH(DC_BRUSH, RGB(255, 255, 255), BS_SOLID);
    SPEN(DC_PEN, 0, PS_SOLID);
}

static void screen_init(void)
{
    disp_info = (struct dispinfo *)SYSCALL0(SYS_DISPLAY_INFO);
    if (!screen_surface)
        screen_surface = InfSharedZalloc(sizeof(SURF));
    SURF *s = screen_surface;
    if (!disp_info || SYSERR((u32)disp_info)) {
        disp_info = NULL;
        s->w = 640;
        s->h = 480;
        s->bpp = 32;
        s->stride = 640 * 4;
        s->bits = InfSharedZalloc(640 * 480 * 4);
    } else if (palette_screen_setup(s, disp_info->width, disp_info->height)) {
        /* 256 colours: GDI draws indices into the plane, the palette paints the framebuffer */
    } else {
        s->w = disp_info->width;
        s->h = disp_info->height;
        s->bpp = 32;
        s->stride = disp_info->stride * 4;
        s->bits = (u8 *)SHADOW_VA;
        s->devpal = FALSE;
        s->ncolors = 0;
    }
    s->is_screen = TRUE;
    s->masks[0] = 0xFF0000;
    s->masks[1] = 0x00FF00;
    s->masks[2] = 0x0000FF;
}

void WINAPI InfDisplayChanged(void)
{
    LOCK();
    screen_init();
    UNLOCK();
}

SURF *WINAPI InfScreenSurface(void) { return screen_surface; }

void surf_mark_dirty(SURF *s, int l, int t, int r, int b)
{
    if (!s->is_screen || !disp_info)
        return;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > s->w) r = s->w;
    if (b > s->h) b = s->h;
    if (l >= r || t >= b)
        return;
    if (s->devpal)
        palette_flush(l, t, r, b);
    struct dispinfo *in = disp_info;
    for (int ty = t >> TILE_SHIFT; ty <= (b - 1) >> TILE_SHIFT; ty++)
        for (int tx = l >> TILE_SHIFT; tx <= (r - 1) >> TILE_SHIFT; tx++)
            in->dirty[ty * in->tiles_x + tx] = 1;
    in->dirty_any = 1;
}

void WINAPI InfScreenDirty(int l, int t, int r, int b) { surf_mark_dirty(screen_surface, l, t, r, b); }

static void global_init(void)
{
    shared_heap = HeapCreate(0x04000000 /* HEAP_SHARED */, 0, 0);
    gdi_objects = InfSharedZalloc(sizeof(GOBJ) * GDI_MAX_OBJECTS);
    SYSCALL(SYS_USER_LOCK, (u32)&glock);
    make_stock_objects();
    palette_init();
    screen_init();
    fonts_init();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        LOCK();
        if (!initialised) {
            global_init();
            initialised = 1;
        }
        UNLOCK();
    } else if (reason == DLL_PROCESS_DETACH) {
        /* free this process's GDI objects so the shared table does not leak */
        InfGdiProcessCleanup(GetCurrentProcessId());
    }
    return TRUE;
}

/* cleanup for a process that was terminated without running DllMain */
void WINAPI InfGdiProcessCleanup(DWORD pid)
{
    LOCK();
    /* DCs first: a bitmap still selected into one of them refuses to go */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 64; i < GDI_MAX_OBJECTS; i++) {
            GOBJ *o = &gdi_objects[i];
            if (o->type != GT_FREE && !o->stock && o->owner_pid == pid && (pass || o->type == GT_DC))
                DeleteObject((HGDIOBJ)((i << 4) | o->type));
        }
    /* and its quota slot, so the table never fills with the dead */
    GQUOTA *q = quota_for(pid, FALSE);
    if (q)
        q->objects = q->pixels = 0;
    UNLOCK();
}

/* leak diagnostics: log who owns the live (non-stock) objects, by type */
void WINAPI InfGdiOwnerSummary(void)
{
    struct { DWORD pid; int n[16]; int total; } own[12];
    int nown = 0, other = 0;
    LOCK();
    for (int i = 64; i < GDI_MAX_OBJECTS; i++) {
        GOBJ *o = &gdi_objects[i];
        if (o->type == GT_FREE || o->stock)
            continue;
        int k;
        for (k = 0; k < nown && own[k].pid != o->owner_pid; k++)
            ;
        if (k == nown) {
            if (nown == 12) {
                other++;
                continue;
            }
            memset(&own[k], 0, sizeof own[k]);
            own[k].pid = o->owner_pid;
            nown++;
        }
        own[k].n[o->type & 15]++;
        own[k].total++;
    }
    UNLOCK();
    for (int k = 0; k < nown; k++) {
        GQUOTA *q = quota_for(own[k].pid, FALSE);
        inf_log("GDI owners: pid %u has %d (quota count %d): dc %d pen %d brush %d font %d bitmap %d region %d pal %d",
                (unsigned)own[k].pid, own[k].total, q ? (int)q->objects : 0, own[k].n[GT_DC], own[k].n[GT_PEN],
                own[k].n[GT_BRUSH], own[k].n[GT_FONT], own[k].n[GT_BITMAP], own[k].n[GT_REGION],
                own[k].n[GT_PALETTE]);
    }
    if (other)
        inf_log("GDI owners: %d more objects of other owners", other);
    /* and a few of the caller's own bitmaps, the usual suspects in a leak */
    DWORD me = GetCurrentProcessId();
    int shown = 0;
    LOCK();
    for (int i = 64; i < GDI_MAX_OBJECTS && shown < 8; i++) {
        GOBJ *o = &gdi_objects[i];
        if (o->type != GT_BITMAP || o->stock || o->owner_pid != me || !o->u.bmp)
            continue;
        BITMAP_OBJ *b = o->u.bmp;
        inf_log("GDI owners:   bitmap %x %dx%d %d bpp, selected in %x%s", (unsigned)((i << 4) | o->type), b->s.w,
                b->s.h, b->s.bpp, (unsigned)(DWORD_PTR)b->selected_in, b->dib_section ? ", DIB section" : "");
        shown++;
    }
    UNLOCK();
}

/* distinct processes that own GDI objects (the window system's reaper
 * sweeps these, so a process that died without a message queue, e.g. one
 * that only drew into memory DCs and was terminated, is still cleaned up) */
int WINAPI InfGdiOwnerPids(DWORD *out, int max)
{
    int n = 0;
    LOCK();
    for (int i = 64; i < GDI_MAX_OBJECTS && n < max; i++) {
        GOBJ *o = &gdi_objects[i];
        if (o->type == GT_FREE || o->stock || !o->owner_pid)
            continue;
        int k;
        for (k = 0; k < n && out[k] != o->owner_pid; k++)
            ;
        if (k == n)
            out[n++] = o->owner_pid;
    }
    UNLOCK();
    return n;
}

int WINAPI InfGdiObjectCount(void)
{
    int n = 0;
    for (int i = 0; i < GDI_MAX_OBJECTS; i++)
        if (gdi_objects[i].type != GT_FREE)
            n++;
    return n;
}

BOOL WINAPI GdiFlush(void) { return TRUE; }
DWORD WINAPI GdiSetBatchLimit(DWORD n) { return 1; }
DWORD WINAPI GdiGetBatchLimit(void) { return 1; }

/* USER keeps a few objects for the life of the system (fonts, icon
 * bitmaps): owner 0 is never cleaned up with a process */
void WINAPI InfGdiSetOwner(HGDIOBJ h, DWORD pid)
{
    LOCK();
    GOBJ *o = gdi_get(h, -1);
    if (o && !o->stock && o->owner_pid != pid) {
        gdi_quota_release(o);
        if (o->type == GT_BITMAP && o->u.bmp && o->u.bmp->charged) {
            gdi_bitmap_uncharge(o->owner_pid, o->u.bmp->charged);
            o->u.bmp->charged = 0;      /* system-owned pixels count against nobody */
        }
        o->owner_pid = pid;
        GQUOTA *q = pid ? quota_for(pid, TRUE) : NULL;
        if (q)
            q->objects++;
    }
    UNLOCK();
}
