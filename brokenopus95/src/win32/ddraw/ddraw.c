/* DDRAW.DLL: DirectDrawCreate(Ex), DirectDrawEnumerate, the class factory
 * and the IDirectDraw / IDirectDraw2 / IDirectDraw4 / IDirectDraw7 object:
 * cooperative levels, display modes (8/16 bit and low resolutions emulated
 * on the 32 bpp screen), capabilities and vertical blank simulation. */
#include "dd.h"

CRITICAL_SECTION dd_cs;
HINSTANCE dd_instance;

/* ------------------------------------------------------------------ GUIDs */
const GUID dd_IID_IUnknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID dd_IID_IClassFactory = { 0x00000001, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID dd_IID_IDirectDraw = { 0x6C14DB80, 0xA733, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
const GUID dd_IID_IDirectDraw2 = { 0xB3A6F3E0, 0x2B43, 0x11CF, { 0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56 } };
const GUID dd_IID_IDirectDraw4 = { 0x9C59509A, 0x39BD, 0x11D1, { 0x8C, 0x4A, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5 } };
const GUID dd_IID_IDirectDraw7 = { 0x15E65EC0, 0x3B9C, 0x11D2, { 0xB9, 0x2F, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } };
const GUID dd_IID_IDirectDrawSurface = { 0x6C14DB81, 0xA733, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
const GUID dd_IID_IDirectDrawSurface2 = { 0x57805885, 0x6EEC, 0x11CF, { 0x94, 0x41, 0xA8, 0x23, 0x03, 0xC1, 0x0E, 0x27 } };
const GUID dd_IID_IDirectDrawSurface3 = { 0xDA044E00, 0x69B2, 0x11D0, { 0xA1, 0xD5, 0x00, 0xAA, 0x00, 0xB8, 0xDF, 0xBB } };
const GUID dd_IID_IDirectDrawSurface4 = { 0x0B2B8630, 0xAD35, 0x11D0, { 0x8E, 0xA6, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } };
const GUID dd_IID_IDirectDrawSurface7 = { 0x06675A80, 0x3B9B, 0x11D2, { 0xB9, 0x2F, 0x00, 0x60, 0x97, 0x97, 0xEA, 0x5B } };
const GUID dd_IID_IDirectDrawPalette = { 0x6C14DB84, 0xA733, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
const GUID dd_IID_IDirectDrawClipper = { 0x6C14DB85, 0xA733, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
const GUID dd_CLSID_DirectDraw = { 0xD7B70EE0, 0x4340, 0x11CF, { 0xB0, 0x63, 0x00, 0x20, 0xAF, 0xC2, 0xCD, 0x35 } };
const GUID dd_CLSID_DirectDraw7 = { 0x3C305196, 0x50DB, 0x11D3, { 0x9C, 0xFE, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5 } };
const GUID dd_CLSID_DirectDrawClipper = { 0x593817A0, 0x7DB3, 0x11CF, { 0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56 } };

BOOL dd_guid_eq(const GUID *a, const GUID *b) { return a && b && !memcmp(a, b, sizeof(GUID)); }

void dd_log(const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "DDRAW: ");
    rtl_vsnprintf(b + 7, sizeof b - 7, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

void present_detach_all(void);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        dd_instance = inst;
        InitializeCriticalSection(&dd_cs);
    } else if (reason == DLL_PROCESS_DETACH) {
        /* a program that exits without releasing DirectDraw gets its desktop back */
        present_detach_all();
    }
    return TRUE;
}

/* ------------------------------------------------------------------ display modes */
void dd_screen_size(int *w, int *h)
{
    *w = GetSystemMetrics(SM_CXSCREEN);
    *h = GetSystemMetrics(SM_CYSCREEN);
}

/* the desktop's depth: 8 in the 256-colour mode, else 32 */
int dd_desktop_bpp(void)
{
    HDC s = GetDC(NULL);
    int bpp = s ? GetDeviceCaps(s, BITSPIXEL) : 32;
    if (s)
        ReleaseDC(NULL, s);
    return bpp == 8 ? 8 : 32;
}

/* the modes applications are offered: low resolutions are scaled up */
static const struct { int w, h; } offered[] = {
    { 320, 200 }, { 320, 240 }, { 640, 400 }, { 640, 480 }, { 800, 600 }, { 1024, 768 },
};
static const int offered_bpp[] = { 8, 16, 32 };

static int real_modes(int *ws, int *hs, int max)
{
    int n = 0;
    DEVMODEA dm;
    for (DWORD i = 0; n < max; i++) {
        memset(&dm, 0, sizeof dm);
        dm.dmSize = sizeof dm;
        if (!EnumDisplaySettingsA(NULL, i, &dm))
            break;
        int dup = 0;
        for (int k = 0; k < n; k++)
            if (ws[k] == (int)dm.dmPelsWidth && hs[k] == (int)dm.dmPelsHeight)
                dup = 1;
        if (!dup) {
            ws[n] = dm.dmPelsWidth;
            hs[n] = dm.dmPelsHeight;
            n++;
        }
    }
    if (!n) {
        dd_screen_size(&ws[0], &hs[0]);
        n = 1;
    }
    return n;
}

/* the real mode an application mode is shown in: the exact size if it
 * exists, otherwise the smallest mode it fits into (integer scaled, centred) */
static BOOL pick_real_mode(int w, int h, int *rw, int *rh, int *scale, int *ox, int *oy)
{
    int ws[32], hs[32];
    int n = real_modes(ws, hs, 32);
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (ws[i] == w && hs[i] == h) {
            best = i;
            break;
        }
        if (ws[i] >= w && hs[i] >= h && (best < 0 || ws[i] * hs[i] < ws[best] * hs[best]))
            best = i;
    }
    if (best < 0)
        return FALSE;
    *rw = ws[best];
    *rh = hs[best];
    int k = imin_dd(*rw / w, *rh / h);
    if (k < 1)
        k = 1;
    *scale = k;
    *ox = (*rw - w * k) / 2;
    *oy = (*rh - h * k) / 2;
    return TRUE;
}

static BOOL mode_offered(int w, int h)
{
    for (unsigned i = 0; i < sizeof offered / sizeof offered[0]; i++)
        if (offered[i].w == w && offered[i].h == h)
            return TRUE;
    return FALSE;
}

static BOOL set_real_mode(int w, int h)
{
    int cw, ch;
    dd_screen_size(&cw, &ch);
    if (cw == w && ch == h)
        return TRUE;
    DEVMODEA dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    /* the resolution only: the desktop keeps its depth (an 8 bpp application
     * mode is converted by DirectDraw, and a 256-colour desktop stays one) */
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    dm.dmPelsWidth = w;
    dm.dmPelsHeight = h;
    LONG r = ChangeDisplaySettingsA(&dm, CDS_FULLSCREEN);
    dd_log("mode change to %dx%d: %d", w, h, (int)r);
    return r == DISP_CHANGE_SUCCESSFUL;
}

/* black out the whole screen (exclusive mode takes it over) */
static void clear_screen(void)
{
    HDC dc = GetDC(NULL);
    if (!dc)
        return;
    int w, h;
    dd_screen_size(&w, &h);
    PatBlt(dc, 0, 0, w, h, BLACKNESS);
    ReleaseDC(NULL, dc);
}

static void window_take_screen(DDOBJ *dd)
{
    if (!dd->hwnd || (dd->coop & DDSCL_NOWINDOWCHANGES))
        return;
    int w, h;
    dd_screen_size(&w, &h);
    if (!dd->window_changed) {
        GetWindowRect(dd->hwnd, &dd->saved_rect);
        dd->window_changed = TRUE;
    }
    SetWindowPos(dd->hwnd, HWND_TOPMOST, 0, 0, w, h, SWP_SHOWWINDOW | SWP_NOCOPYBITS);
    SetForegroundWindow(dd->hwnd);
}

static void window_release_screen(DDOBJ *dd)
{
    if (!dd->hwnd || !IsWindow(dd->hwnd) || !dd->window_changed)
        return;
    dd->window_changed = FALSE;
    SetWindowPos(dd->hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void mark_primary_lost(DDOBJ *dd)
{
    for (SURFOBJ *s = dd->surfaces; s; s = s->next_all)
        if (s->is_primary || (s->chain_front && s->chain_front->is_primary))
            s->lost = TRUE;
}

static HRESULT do_set_mode(DDOBJ *dd, int w, int h, int bpp, int refresh)
{
    if (w <= 0 || h <= 0)
        return DDERR_INVALIDPARAMS;
    if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return DDERR_INVALIDMODE;
    int rw, rh, k, ox, oy;
    if (!pick_real_mode(w, h, &rw, &rh, &k, &ox, &oy))
        return DDERR_INVALIDMODE;
    DDLOCK();
    int cw, ch;
    dd_screen_size(&cw, &ch);
    if (!dd->mode_changed) {
        dd->saved_w = cw;
        dd->saved_h = ch;
    }
    BOOL same = dd->mode_set && dd->mode_w == w && dd->mode_h == h && dd->mode_bpp == bpp;
    DDUNLOCK();
    if (!set_real_mode(rw, rh))
        return DDERR_INVALIDMODE;
    DDLOCK();
    dd->mode_changed = dd->mode_changed || rw != dd->saved_w || rh != dd->saved_h || bpp != 32;
    dd->mode_set = TRUE;
    dd->mode_w = w;
    dd->mode_h = h;
    dd->mode_bpp = bpp;
    dd->mode_refresh = refresh ? refresh : 60;
    dd->real_w = rw;
    dd->real_h = rh;
    dd->scale = k;
    dd->off_x = ox;
    dd->off_y = oy;
    if (!same) {
        dd->mode_seq++;
        mark_primary_lost(dd);
    }
    DDUNLOCK();
    dd_log("SetDisplayMode %dx%dx%d -> screen %dx%d scale %d at %d,%d", w, h, bpp, rw, rh, k, ox, oy);
    if (dd->exclusive) {
        window_take_screen(dd);
        clear_screen();
    }
    return DD_OK;
}

static void do_restore_mode(DDOBJ *dd)
{
    DDLOCK();
    BOOL changed = dd->mode_changed;
    int w = dd->saved_w, h = dd->saved_h;
    dd->mode_changed = FALSE;
    if (dd->mode_set) {
        dd->mode_set = FALSE;
        dd->mode_seq++;
        mark_primary_lost(dd);
    }
    DDUNLOCK();
    if (changed && w && h)
        set_real_mode(w, h);
}

/* the mode the application believes it is in */
static void current_mode(DDOBJ *dd, int *w, int *h, int *bpp, int *refresh)
{
    if (dd->mode_set) {
        *w = dd->mode_w;
        *h = dd->mode_h;
        *bpp = dd->mode_bpp;
        *refresh = dd->mode_refresh;
    } else {
        dd_screen_size(w, h);
        *bpp = dd_desktop_bpp();
        *refresh = 60;
    }
}

static void fill_mode_desc(DDSURFACEDESC2 *d, DWORD size, int w, int h, int bpp, int refresh)
{
    memset(d, 0, size);
    d->dwSize = size;
    d->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    d->dwWidth = w;
    d->dwHeight = h;
    d->lPitch = ((w * bpp / 8) + 3) & ~3;
    d->dwRefreshRate = refresh;
    surf_pixelformat(bpp, &d->ddpfPixelFormat);
}

/* ------------------------------------------------------------------ the exclusive window */
/* An exclusive application that loses the foreground gives the desktop
 * back: its display mode is undone, its window leaves the topmost band and
 * is minimised, and its primary surface is lost; activating it again
 * restores the mode (the application Restore()s its surfaces as usual). */
typedef struct {
    HWND hwnd;
    WNDPROC old;
    DDOBJ *dd;
} SUBCLASS;
static SUBCLASS subclassed[8];

static SUBCLASS *sub_find(HWND h)
{
    for (int i = 0; i < 8; i++)
        if (subclassed[i].hwnd == h)
            return &subclassed[i];
    return NULL;
}

static void app_deactivated(DDOBJ *dd)
{
    if (dd->suspended)
        return;
    dd->suspended = TRUE;
    dd_log("exclusive application deactivated: desktop mode restored");
    DDLOCK();
    mark_primary_lost(dd);
    DDUNLOCK();
    if (dd->mode_set && (dd->real_w != dd->saved_w || dd->real_h != dd->saved_h) && dd->saved_w)
        set_real_mode(dd->saved_w, dd->saved_h);
    if (dd->hwnd && IsWindow(dd->hwnd) && !(dd->coop & DDSCL_NOWINDOWCHANGES)) {
        SetWindowPos(dd->hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(dd->hwnd, SW_SHOWMINNOACTIVE);
    }
    InfScreenRefresh();         /* a 256-colour desktop: its plane was never drawn over */
}

static void app_activated(DDOBJ *dd)
{
    if (!dd->suspended)
        return;
    dd->suspended = FALSE;
    dd_log("exclusive application activated again");
    if (dd->hwnd && IsIconic(dd->hwnd))
        ShowWindow(dd->hwnd, SW_RESTORE);
    if (dd->mode_set)
        set_real_mode(dd->real_w, dd->real_h);
    window_take_screen(dd);
    clear_screen();
}

static LRESULT CALLBACK dd_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    SUBCLASS *sc = sub_find(h);
    WNDPROC old = sc ? sc->old : NULL;
    DDOBJ *dd = sc ? sc->dd : NULL;
    if (dd && dd->exclusive && msg == WM_ACTIVATEAPP) {
        if (wp)
            app_activated(dd);
        else
            app_deactivated(dd);
    }
    if (msg == WM_NCDESTROY && sc) {
        SetWindowLongA(h, GWL_WNDPROC, (LONG)old);
        sc->hwnd = NULL;
    }
    return old ? CallWindowProcA(old, h, msg, wp, lp) : DefWindowProcA(h, msg, wp, lp);
}

static void subclass_window(DDOBJ *dd, HWND h)
{
    DWORD pid = 0;
    if (!h || !GetWindowThreadProcessId(h, &pid) || pid != GetCurrentProcessId())
        return;
    SUBCLASS *sc = sub_find(h);
    if (sc) {
        sc->dd = dd;
        return;
    }
    sc = sub_find(NULL);
    if (!sc)
        return;
    sc->dd = dd;
    sc->hwnd = h;
    sc->old = (WNDPROC)SetWindowLongA(h, GWL_WNDPROC, (LONG)dd_wndproc);
}

static void unsubclass_window(DDOBJ *dd)
{
    for (int i = 0; i < 8; i++)
        if (subclassed[i].hwnd && subclassed[i].dd == dd) {
            /* leave the procedure in place if someone subclassed after us */
            if (IsWindow(subclassed[i].hwnd) &&
                GetWindowLongA(subclassed[i].hwnd, GWL_WNDPROC) == (LONG)dd_wndproc) {
                SetWindowLongA(subclassed[i].hwnd, GWL_WNDPROC, (LONG)subclassed[i].old);
                subclassed[i].hwnd = NULL;
            } else
                subclassed[i].dd = NULL;
        }
}

/* the application is done with the screen: its mode, window and presenting */
static void dd_leave_screen(DDOBJ *dd)
{
    present_forget(dd);
    do_restore_mode(dd);
    window_release_screen(dd);
    unsubclass_window(dd);
    dd->exclusive = FALSE;
    InfScreenRefresh();
}

void dd_detach(DDOBJ *dd) { dd_leave_screen(dd); }

/* ------------------------------------------------------------------ IUnknown */
static void *dd_face(DDOBJ *dd, int ver)
{
    switch (ver) {
    case 1: return &dd->f1;
    case 2: return &dd->f2;
    case 4: return &dd->f4;
    default: return &dd->f7;
    }
}

int dd_surface_version(int ddver) { return ddver >= 7 ? SV7 : ddver >= 4 ? SV4 : SV1; }

static HRESULT WINAPI dd_QueryInterface(void *this, REFIID iid, void **out)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!out)
        return E_POINTER;
    *out = NULL;
    int v = 0;
    if (dd_guid_eq(iid, &dd_IID_IUnknown) || dd_guid_eq(iid, &dd_IID_IDirectDraw))
        v = 1;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDraw2))
        v = 2;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDraw4))
        v = 4;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDraw7))
        v = 7;
    if (!v)
        return E_NOINTERFACE;       /* no Direct3D: applications fall back to software */
    *out = dd_face(dd, v);
    InterlockedIncrement(&dd->ref);
    return S_OK;
}

static ULONG WINAPI dd_AddRef(void *this) { return InterlockedIncrement(&OBJ(DDOBJ, this)->ref); }

static ULONG WINAPI dd_Release(void *this)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    LONG r = InterlockedDecrement(&dd->ref);
    if (r > 0)
        return r;
    dd_leave_screen(dd);
    /* surfaces the application still holds stay usable (they are no longer
     * shown); the object goes when the last of them does */
    DDLOCK();
    dd->dead = TRUE;
    DDUNLOCK();
    dd_maybe_free(dd);
    return 0;
}

void dd_maybe_free(DDOBJ *dd)
{
    DDLOCK();
    BOOL go = dd->dead && !dd->surfaces;
    if (go)
        dd->dead = FALSE;       /* only once */
    DDUNLOCK();
    if (go)
        HeapFree(GetProcessHeap(), 0, dd);
}

/* ------------------------------------------------------------------ IDirectDraw methods */
static HRESULT WINAPI dd_Compact(void *this) { return DD_OK; }

static HRESULT WINAPI dd_CreateClipper(void *this, DWORD flags, void **out, IUnknown *outer)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    CLIPOBJ *c;
    HRESULT hr = clip_create(OBJ(DDOBJ, this), &c);
    *out = hr == DD_OK ? &c->f : NULL;
    return hr;
}

static HRESULT WINAPI dd_CreatePalette(void *this, DWORD flags, LPPALETTEENTRY e, void **out, IUnknown *outer)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    PALOBJ *p;
    HRESULT hr = pal_create(OBJ(DDOBJ, this), flags, e, &p);
    *out = hr == DD_OK ? &p->f : NULL;
    return hr;
}

static HRESULT WINAPI dd_CreateSurface(void *this, void *desc, void **out, IUnknown *outer)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!desc || !out)
        return DDERR_INVALIDPARAMS;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!dd->initialised)
        return DDERR_NOTINITIALIZED;
    DDSURFACEDESC2 d;
    DWORD size = ((DDSURFACEDESC2 *)desc)->dwSize;
    memset(&d, 0, sizeof d);
    if (VER(this) >= 4) {
        if (size != sizeof(DDSURFACEDESC2))
            return DDERR_INVALIDPARAMS;
        memcpy(&d, desc, sizeof d);
    } else {
        if (size != sizeof(DDSURFACEDESC))
            return DDERR_INVALIDPARAMS;
        memcpy(&d, desc, sizeof(DDSURFACEDESC) - sizeof(DDSCAPS));
        d.ddsCaps.dwCaps = ((DDSURFACEDESC *)desc)->ddsCaps.dwCaps;
    }
    d.dwSize = sizeof d;
    SURFOBJ *s;
    int sv = dd_surface_version(VER(this));
    HRESULT hr = surf_create(dd, &d, &s, sv);
    if (hr == DD_OK)
        *out = surf_face(s, sv);
    return hr;
}

static HRESULT WINAPI dd_DuplicateSurface(void *this, void *src, void **out)
{
    if (out)
        *out = NULL;
    return DDERR_CANTDUPLICATE;
}

typedef HRESULT(WINAPI *MODECB)(void *desc, void *ctx);

static HRESULT WINAPI dd_EnumDisplayModes(void *this, DWORD flags, void *desc, void *ctx, MODECB cb)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!cb)
        return DDERR_INVALIDPARAMS;
    DWORD size = VER(this) >= 4 ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC);
    const DDSURFACEDESC2 *f = desc;
    int ws[32], hs[32];
    int nreal = real_modes(ws, hs, 32);
    for (unsigned i = 0; i < sizeof offered / sizeof offered[0]; i++) {
        int w = offered[i].w, h = offered[i].h;
        int rw, rh, k, ox, oy;
        if (!pick_real_mode(w, h, &rw, &rh, &k, &ox, &oy))
            continue;
        for (unsigned b = 0; b < sizeof offered_bpp / sizeof offered_bpp[0]; b++) {
            int bpp = offered_bpp[b];
            if (f) {
                if ((f->dwFlags & DDSD_WIDTH) && (int)f->dwWidth != w)
                    continue;
                if ((f->dwFlags & DDSD_HEIGHT) && (int)f->dwHeight != h)
                    continue;
                if ((f->dwFlags & DDSD_PIXELFORMAT) && (int)f->ddpfPixelFormat.dwRGBBitCount != bpp)
                    continue;
                if ((f->dwFlags & DDSD_REFRESHRATE) && f->dwRefreshRate && f->dwRefreshRate != 60)
                    continue;
            }
            DDSURFACEDESC2 d;
            fill_mode_desc(&d, size, w, h, bpp, (flags & DDEDM_REFRESHRATES) ? 60 : 0);
            if (cb(&d, ctx) == DDENUMRET_CANCEL)
                return DD_OK;
        }
    }
    (void)nreal;
    return DD_OK;
}

typedef HRESULT(WINAPI *SURFCB)(void *surf, void *desc, void *ctx);

static HRESULT WINAPI dd_EnumSurfaces(void *this, DWORD flags, void *desc, void *ctx, SURFCB cb)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!cb)
        return DDERR_INVALIDPARAMS;
    if (!(flags & DDENUMSURFACES_DOESEXIST))
        return DDERR_UNSUPPORTED;   /* "could be created" enumeration: nothing to offer */
    int sv = dd_surface_version(VER(this));
    DWORD size = VER(this) >= 4 ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC);
    SURFOBJ *list[256];
    int n = 0;
    DDLOCK();
    for (SURFOBJ *s = dd->surfaces; s && n < 256; s = s->next_all) {
        const DDSURFACEDESC2 *f = desc;
        if (f && (flags & DDENUMSURFACES_MATCH)) {
            if ((f->dwFlags & DDSD_WIDTH) && (int)f->dwWidth != s->w)
                continue;
            if ((f->dwFlags & DDSD_HEIGHT) && (int)f->dwHeight != s->h)
                continue;
            if ((f->dwFlags & DDSD_CAPS) && (f->ddsCaps.dwCaps & s->caps.dwCaps) != f->ddsCaps.dwCaps)
                continue;
        }
        InterlockedIncrement(&s->ref);
        list[n++] = s;
    }
    DDUNLOCK();
    int i = 0;
    for (; i < n; i++) {
        DDSURFACEDESC2 d;
        surf_fill_desc(list[i], &d, size);
        if (cb(surf_face(list[i], sv), &d, ctx) == DDENUMRET_CANCEL) {
            i++;
            break;
        }
    }
    return DD_OK;
}

static HRESULT WINAPI dd_FlipToGDISurface(void *this)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    present_now(dd);
    return DD_OK;
}

static void fill_caps(DDCAPS *c)
{
    memset(c, 0, sizeof *c);
    c->dwSize = sizeof *c;
    c->dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY | DDCAPS_PALETTE |
                DDCAPS_CANBLTSYSMEM | DDCAPS_CANCLIP | DDCAPS_CANCLIPSTRETCHED | DDCAPS_BLTFOURCC * 0;
    c->dwCaps2 = DDCAPS2_WIDESURFACES | DDCAPS2_PRIMARYGAMMA * 0 | DDCAPS2_NOPAGELOCKREQUIRED;
    c->dwCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT | DDCKEYCAPS_SRCBLTCLRSPACE | DDCKEYCAPS_DESTBLTCLRSPACE;
    c->dwFXCaps = DDFXCAPS_BLTMIRRORLEFTRIGHT | DDFXCAPS_BLTMIRRORUPDOWN | DDFXCAPS_BLTSHRINKX |
                  DDFXCAPS_BLTSHRINKY | DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY | DDFXCAPS_BLTSHRINKXN |
                  DDFXCAPS_BLTSHRINKYN | DDFXCAPS_BLTSTRETCHXN | DDFXCAPS_BLTSTRETCHYN;
    c->dwPalCaps = DDPCAPS_8BIT | DDPCAPS_PRIMARYSURFACE | DDPCAPS_ALLOW256;
    c->dwVidMemTotal = 32 * 1024 * 1024;
    c->dwVidMemFree = 30 * 1024 * 1024;
    c->dwNumFourCCCodes = 0;
    c->dwRops[(SRCCOPY >> 16) / 32] |= 1u << ((SRCCOPY >> 16) % 32);
    c->dwRops[(BLACKNESS >> 16) / 32] |= 1u << ((BLACKNESS >> 16) % 32);
    c->dwRops[(WHITENESS >> 16) / 32] |= 1u << ((WHITENESS >> 16) % 32);
    c->ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_COMPLEX | DDSCAPS_FLIP | DDSCAPS_FRONTBUFFER |
                        DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PALETTE | DDSCAPS_PRIMARYSURFACE | DDSCAPS_SYSTEMMEMORY |
                        DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | DDSCAPS_VISIBLE;
    /* system memory to video memory blits behave the same */
    c->dwSVBCaps = c->dwCaps;
    c->dwSVBCKeyCaps = c->dwCKeyCaps;
    c->dwSVBFXCaps = c->dwFXCaps;
    c->dwVSBCaps = c->dwCaps;
    c->dwVSBCKeyCaps = c->dwCKeyCaps;
    c->dwVSBFXCaps = c->dwFXCaps;
    c->dwSSBCaps = c->dwCaps;
    c->dwSSBCKeyCaps = c->dwCKeyCaps;
    c->dwSSBFXCaps = c->dwFXCaps;
    memcpy(c->dwSVBRops, c->dwRops, sizeof c->dwSVBRops);
    memcpy(c->dwVSBRops, c->dwRops, sizeof c->dwVSBRops);
    memcpy(c->dwSSBRops, c->dwRops, sizeof c->dwSSBRops);
}

static void copy_caps(DDCAPS *out, const DDCAPS *c)
{
    DWORD n = out->dwSize;
    /* DX3 (0x13C), DX5 (0x16C) and DX6/7 (0x17C) layouts are prefixes of each other */
    if (n < 0x13C || n > sizeof(DDCAPS))
        n = n > sizeof(DDCAPS) ? sizeof(DDCAPS) : 0x13C;
    memcpy(out, c, n);
    out->dwSize = n;
}

static HRESULT WINAPI dd_GetCaps(void *this, DDCAPS *drv, DDCAPS *hel)
{
    if (!drv && !hel)
        return DDERR_INVALIDPARAMS;
    DDCAPS c;
    fill_caps(&c);
    if (drv)
        copy_caps(drv, &c);
    if (hel)
        copy_caps(hel, &c);
    return DD_OK;
}

static HRESULT WINAPI dd_GetDisplayMode(void *this, void *desc)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!desc)
        return DDERR_INVALIDPARAMS;
    DWORD size = ((DDSURFACEDESC2 *)desc)->dwSize;
    if (size != sizeof(DDSURFACEDESC) && size != sizeof(DDSURFACEDESC2))
        return DDERR_INVALIDPARAMS;
    int w, h, bpp, rf;
    current_mode(dd, &w, &h, &bpp, &rf);
    DDSURFACEDESC2 d;
    fill_mode_desc(&d, size, w, h, bpp, rf);
    memcpy(desc, &d, size);
    return DD_OK;
}

static HRESULT WINAPI dd_GetFourCCCodes(void *this, DWORD *n, DWORD *codes)
{
    if (!n)
        return DDERR_INVALIDPARAMS;
    *n = 0;
    return DD_OK;
}

static HRESULT WINAPI dd_GetGDISurface(void *this, void **out)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (!dd->primary) {
        *out = NULL;
        return DDERR_NOTFOUND;
    }
    InterlockedIncrement(&dd->primary->ref);
    *out = surf_face(dd->primary, dd_surface_version(VER(this)));
    return DD_OK;
}

static HRESULT WINAPI dd_GetMonitorFrequency(void *this, DWORD *f)
{
    if (!f)
        return DDERR_INVALIDPARAMS;
    DDOBJ *dd = OBJ(DDOBJ, this);
    *f = dd->mode_set ? dd->mode_refresh : 60;
    return DD_OK;
}

static HRESULT WINAPI dd_GetScanLine(void *this, DWORD *line)
{
    if (!line)
        return DDERR_INVALIDPARAMS;
    if (dd_in_vblank(line))
        return DDERR_VERTICALBLANKINPROGRESS;
    return DD_OK;
}

static HRESULT WINAPI dd_GetVerticalBlankStatus(void *this, BOOL *in)
{
    if (!in)
        return DDERR_INVALIDPARAMS;
    DWORD l;
    *in = dd_in_vblank(&l);
    return DD_OK;
}

static HRESULT WINAPI dd_Initialize(void *this, GUID *g)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (dd->initialised)
        return DDERR_ALREADYINITIALIZED;
    dd->initialised = TRUE;
    return DD_OK;
}

static HRESULT WINAPI dd_RestoreDisplayMode(void *this)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    do_restore_mode(dd);
    return DD_OK;
}

static HRESULT WINAPI dd_SetCooperativeLevel(void *this, HWND hwnd, DWORD flags)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    BOOL excl = (flags & DDSCL_EXCLUSIVE) != 0, full = (flags & DDSCL_FULLSCREEN) != 0;
    if (excl != full && !(flags & DDSCL_SETFOCUSWINDOW))
        return DDERR_INVALIDPARAMS;
    if ((flags & DDSCL_NORMAL) && excl)
        return DDERR_INVALIDPARAMS;
    if (!(flags & (DDSCL_NORMAL | DDSCL_EXCLUSIVE | DDSCL_SETFOCUSWINDOW | DDSCL_SETDEVICEWINDOW)))
        return DDERR_INVALIDPARAMS;
    if (excl && (!hwnd || !IsWindow(hwnd)))
        return DDERR_INVALIDPARAMS;
    if (hwnd && !IsWindow(hwnd))
        return DDERR_INVALIDPARAMS;
    if (flags & (DDSCL_SETFOCUSWINDOW | DDSCL_SETDEVICEWINDOW)) {
        if (hwnd)
            dd->hwnd = hwnd;
        if (!excl)
            return DD_OK;
    }
    BOOL was = dd->exclusive;
    dd->coop = flags;
    if (hwnd)
        dd->hwnd = hwnd;
    dd->exclusive = excl;
    dd_log("SetCooperativeLevel hwnd=%p flags=%x", hwnd, (unsigned)flags);
    if (excl) {
        subclass_window(dd, dd->hwnd);
        dd->suspended = FALSE;
        window_take_screen(dd);
        if (!was)
            clear_screen();
    } else if (was) {
        do_restore_mode(dd);
        window_release_screen(dd);
        unsubclass_window(dd);
    }
    return DD_OK;
}

static HRESULT WINAPI dd_SetDisplayMode1(void *this, DWORD w, DWORD h, DWORD bpp)
{
    return do_set_mode(OBJ(DDOBJ, this), w, h, bpp, 0);
}

static HRESULT WINAPI dd_SetDisplayMode2(void *this, DWORD w, DWORD h, DWORD bpp, DWORD refresh, DWORD flags)
{
    return do_set_mode(OBJ(DDOBJ, this), w, h, bpp, refresh);
}

static HRESULT WINAPI dd_WaitForVerticalBlank(void *this, DWORD flags, HANDLE ev)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    present_now(dd);
    if (flags & DDWAITVB_BLOCKBEGINEVENT)
        return DDERR_UNSUPPORTED;
    if (flags & DDWAITVB_BLOCKEND) {
        DWORD l;
        if (!dd_in_vblank(&l))
            dd_vblank_wait();
        while (dd_in_vblank(&l))
            Sleep(0);
        return DD_OK;
    }
    dd_vblank_wait();
    return DD_OK;
}

static HRESULT WINAPI dd_GetAvailableVidMem(void *this, DDSCAPS2 *caps, DWORD *total, DWORD *freemem)
{
    if (total)
        *total = 32 * 1024 * 1024;
    if (freemem)
        *freemem = 30 * 1024 * 1024;
    return DD_OK;
}

static HRESULT WINAPI dd_GetSurfaceFromDC(void *this, HDC dc, void **out)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = NULL;
    DDLOCK();
    for (SURFOBJ *s = dd->surfaces; s; s = s->next_all)
        if (s->b.dc == dc && s->dc_out) {
            InterlockedIncrement(&s->ref);
            *out = surf_face(s, dd_surface_version(VER(this)));
            break;
        }
    DDUNLOCK();
    return *out ? DD_OK : DDERR_NOTFOUND;
}

static HRESULT WINAPI dd_RestoreAllSurfaces(void *this)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    for (SURFOBJ *s = dd->surfaces; s; s = s->next_all) {
        void **v = s->f[SV7].vtbl;
        ((HRESULT(WINAPI *)(void *))v[27])(&s->f[SV7]);     /* Restore */
    }
    return DD_OK;
}

static HRESULT WINAPI dd_TestCooperativeLevel(void *this)
{
    DDOBJ *dd = OBJ(DDOBJ, this);
    if (dd->exclusive && dd->hwnd && GetForegroundWindow() != dd->hwnd)
        return DDERR_NOEXCLUSIVEMODE;
    return DD_OK;
}

static HRESULT WINAPI dd_GetDeviceIdentifier(void *this, void *out, DWORD flags)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    DDDEVICEIDENTIFIER2 id;
    memset(&id, 0, sizeof id);
    lstrcpyA(id.szDriver, "display");
    lstrcpyA(id.szDescription, "Infinity Display Adapter");
    id.liDriverVersion.HighPart = 0x00040004;
    id.liDriverVersion.LowPart = 0x00000001;
    id.guidDeviceIdentifier = dd_IID_IDirectDraw7;
    id.guidDeviceIdentifier.Data1 ^= 0x1F1F1F1F;
    memcpy(out, &id, VER(this) >= 7 ? sizeof(DDDEVICEIDENTIFIER2) : sizeof(DDDEVICEIDENTIFIER));
    return DD_OK;
}

static HRESULT WINAPI dd_StartModeTest(void *this, LPSIZE modes, DWORD n, DWORD flags) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI dd_EvaluateMode(void *this, DWORD flags, DWORD *timeout) { return DDERR_UNSUPPORTED; }

#define DD_METHODS(setmode)                                                                                          \
    (void *)dd_QueryInterface, (void *)dd_AddRef, (void *)dd_Release, (void *)dd_Compact, (void *)dd_CreateClipper,  \
        (void *)dd_CreatePalette, (void *)dd_CreateSurface, (void *)dd_DuplicateSurface,                             \
        (void *)dd_EnumDisplayModes, (void *)dd_EnumSurfaces, (void *)dd_FlipToGDISurface, (void *)dd_GetCaps,       \
        (void *)dd_GetDisplayMode, (void *)dd_GetFourCCCodes, (void *)dd_GetGDISurface,                              \
        (void *)dd_GetMonitorFrequency, (void *)dd_GetScanLine, (void *)dd_GetVerticalBlankStatus,                   \
        (void *)dd_Initialize, (void *)dd_RestoreDisplayMode, (void *)dd_SetCooperativeLevel, (void *)setmode,       \
        (void *)dd_WaitForVerticalBlank

/* IDirectDraw: SetDisplayMode takes three arguments */
static void *dd1_vtbl[] = { DD_METHODS(dd_SetDisplayMode1) };
/* IDirectDraw2/4/7 share one slot order */
static void *dd7_vtbl[] = {
    DD_METHODS(dd_SetDisplayMode2), (void *)dd_GetAvailableVidMem, (void *)dd_GetSurfaceFromDC,
    (void *)dd_RestoreAllSurfaces, (void *)dd_TestCooperativeLevel, (void *)dd_GetDeviceIdentifier,
    (void *)dd_StartModeTest, (void *)dd_EvaluateMode,
};

HRESULT dd_create(REFIID iid, void **out, BOOL initialised)
{
    DDOBJ *dd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *dd);
    if (!dd)
        return DDERR_OUTOFMEMORY;
    dd->f1.vtbl = dd1_vtbl;
    dd->f1.obj = dd;
    dd->f1.ver = 1;
    dd->f2.vtbl = dd7_vtbl;
    dd->f2.obj = dd;
    dd->f2.ver = 2;
    dd->f4.vtbl = dd7_vtbl;
    dd->f4.obj = dd;
    dd->f4.ver = 4;
    dd->f7.vtbl = dd7_vtbl;
    dd->f7.obj = dd;
    dd->f7.ver = 7;
    dd->initialised = initialised;
    dd->ref = 0;
    HRESULT hr = dd_QueryInterface(&dd->f1, iid, out);
    if (hr != S_OK)
        HeapFree(GetProcessHeap(), 0, dd);
    else
        present_register(dd);
    return hr;
}

/* ------------------------------------------------------------------ exports */
static BOOL driver_guid_ok(GUID *g)
{
    /* NULL, DDCREATE_HARDWAREONLY (1), DDCREATE_EMULATIONONLY (2) or the primary display */
    return (u32)g <= 2 || !IsBadReadPtr(g, sizeof *g);
}

HRESULT WINAPI DirectDrawCreate(GUID *g, void **out, IUnknown *outer)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!driver_guid_ok(g))
        return DDERR_INVALIDDIRECTDRAWGUID;
    dd_log("DirectDrawCreate");
    return dd_create(&dd_IID_IDirectDraw, out, TRUE);
}

HRESULT WINAPI DirectDrawCreateEx(GUID *g, void **out, REFIID iid, IUnknown *outer)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!dd_guid_eq(iid, &dd_IID_IDirectDraw7))
        return DDERR_INVALIDPARAMS;
    dd_log("DirectDrawCreateEx");
    return dd_create(iid, out, TRUE);
}

HRESULT WINAPI DirectDrawCreateClipper(DWORD flags, void **out, IUnknown *outer)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    CLIPOBJ *c;
    HRESULT hr = clip_create(NULL, &c);
    *out = hr == DD_OK ? &c->f : NULL;
    return hr;
}

typedef BOOL(WINAPI *ENUMA)(GUID *, LPSTR, LPSTR, LPVOID);
typedef BOOL(WINAPI *ENUMW)(GUID *, LPWSTR, LPWSTR, LPVOID);
typedef BOOL(WINAPI *ENUMEXA)(GUID *, LPSTR, LPSTR, LPVOID, HMONITOR);
typedef BOOL(WINAPI *ENUMEXW)(GUID *, LPWSTR, LPWSTR, LPVOID, HMONITOR);

HRESULT WINAPI DirectDrawEnumerateA(ENUMA cb, LPVOID ctx)
{
    if (!cb)
        return DDERR_INVALIDPARAMS;
    cb(NULL, "Primary Display Driver", "display", ctx);
    return DD_OK;
}

HRESULT WINAPI DirectDrawEnumerateW(ENUMW cb, LPVOID ctx)
{
    if (!cb)
        return DDERR_INVALIDPARAMS;
    WCHAR desc[32], name[16];
    MultiByteToWideChar(CP_ACP, 0, "Primary Display Driver", -1, desc, 32);
    MultiByteToWideChar(CP_ACP, 0, "display", -1, name, 16);
    cb(NULL, desc, name, ctx);
    return DD_OK;
}

HRESULT WINAPI DirectDrawEnumerateExA(ENUMEXA cb, LPVOID ctx, DWORD flags)
{
    if (!cb)
        return DDERR_INVALIDPARAMS;
    cb(NULL, "Primary Display Driver", "display", ctx, NULL);
    return DD_OK;
}

HRESULT WINAPI DirectDrawEnumerateExW(ENUMEXW cb, LPVOID ctx, DWORD flags)
{
    if (!cb)
        return DDERR_INVALIDPARAMS;
    WCHAR desc[32], name[16];
    MultiByteToWideChar(CP_ACP, 0, "Primary Display Driver", -1, desc, 32);
    MultiByteToWideChar(CP_ACP, 0, "display", -1, name, 16);
    cb(NULL, desc, name, ctx, NULL);
    return DD_OK;
}

/* ------------------------------------------------------------------ class factory (CoCreateInstance) */
typedef struct {
    void **vtbl;
    LONG ref;
    int clipper;
} FACTORY;

static HRESULT WINAPI cf_QueryInterface(FACTORY *f, REFIID iid, void **out)
{
    if (dd_guid_eq(iid, &dd_IID_IUnknown) || dd_guid_eq(iid, &dd_IID_IClassFactory)) {
        InterlockedIncrement(&f->ref);
        *out = f;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI cf_AddRef(FACTORY *f) { return InterlockedIncrement(&f->ref); }
static ULONG WINAPI cf_Release(FACTORY *f)
{
    LONG r = InterlockedDecrement(&f->ref);
    if (!r)
        HeapFree(GetProcessHeap(), 0, f);
    return r;
}
static HRESULT WINAPI cf_CreateInstance(FACTORY *f, IUnknown *outer, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (f->clipper) {
        CLIPOBJ *c;
        HRESULT hr = clip_create(NULL, &c);
        if (hr != DD_OK)
            return hr;
        if (!dd_guid_eq(iid, &dd_IID_IDirectDrawClipper) && !dd_guid_eq(iid, &dd_IID_IUnknown)) {
            clip_release(c);
            return E_NOINTERFACE;
        }
        *out = &c->f;
        return S_OK;
    }
    /* CoCreateInstance objects must be Initialize()d before use */
    return dd_create(iid, out, FALSE);
}
static HRESULT WINAPI cf_LockServer(FACTORY *f, BOOL lock) { return S_OK; }
static void *cf_vtbl[] = { (void *)cf_QueryInterface, (void *)cf_AddRef, (void *)cf_Release,
                           (void *)cf_CreateInstance, (void *)cf_LockServer };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    int clipper;
    if (dd_guid_eq(clsid, &dd_CLSID_DirectDraw) || dd_guid_eq(clsid, &dd_CLSID_DirectDraw7))
        clipper = 0;
    else if (dd_guid_eq(clsid, &dd_CLSID_DirectDrawClipper))
        clipper = 1;
    else
        return CLASS_E_CLASSNOTAVAILABLE;
    FACTORY *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *f);
    if (!f)
        return E_OUTOFMEMORY;
    f->vtbl = cf_vtbl;
    f->clipper = clipper;
    HRESULT hr = cf_QueryInterface(f, iid, out);
    if (hr != S_OK)
        HeapFree(GetProcessHeap(), 0, f);
    return hr;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }

/* the DirectX 5 thread lock exports some applications call */
void WINAPI AcquireDDThreadLock(void) { DDLOCK(); }
void WINAPI ReleaseDDThreadLock(void) { DDUNLOCK(); }
