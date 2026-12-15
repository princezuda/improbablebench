/* Device contexts: creation, attributes, mapping modes and clipping. */
#include "gdi.h"

VISFN gdi_vis_callback;
volatile DWORD *gdi_vis_generation;
DWORD(WINAPI *gdi_syscolor_fn)(int);
extern HPALETTE default_palette;
static SURF info_surf;          /* 1x1 for information contexts */

void WINAPI InfSetVisCallback(VISFN fn, volatile DWORD *generation)
{
    gdi_vis_callback = fn;
    gdi_vis_generation = generation;
}

void WINAPI InfSetSysColorFn(DWORD(WINAPI *fn)(int)) { gdi_syscolor_fn = fn; }
DWORD WINAPI InfSysColor(int i) { return gdi_syscolor_fn ? gdi_syscolor_fn(i) : RGB(192, 192, 192); }

DC *dc_get(HDC h)
{
    GOBJ *o = gdi_get(h, GT_DC);
    return o ? o->u.dc : NULL;
}

static void dc_defaults(DC *dc)
{
    dc->pen = GetStockObject(BLACK_PEN);
    dc->brush = GetStockObject(WHITE_BRUSH);
    dc->font = GetStockObject(SYSTEM_FONT);
    dc->palette = default_palette;
    dc->text = RGB(0, 0, 0);
    dc->bk = RGB(255, 255, 255);
    dc->bkmode = OPAQUE;
    dc->rop2 = R2_COPYPEN;
    dc->polyfill = ALTERNATE;
    dc->stretch = BLACKONWHITE;
    dc->align = TA_LEFT | TA_TOP | TA_NOUPDATECP;
    dc->mapmode = MM_TEXT;
    dc->arcdir = AD_COUNTERCLOCKWISE;
    dc->wndext.cx = dc->wndext.cy = 1;
    dc->vpext.cx = dc->vpext.cy = 1;
    dc->relabs = 1;
}

static HDC dc_new(int type, DC **out)
{
    HDC h = gdi_alloc(GT_DC);
    if (!h)
        return NULL;
    DC *dc = InfSharedZalloc(sizeof *dc);
    dc->self = h;
    dc->type = type;
    dc->vis = InfRgnNew();
    dc->eff = InfRgnNew();
    dc_defaults(dc);
    dc->owner_tid = GetCurrentThreadId();
    gdi_objects[H2I(h)].u.dc = dc;
    *out = dc;
    return h;
}

/* the 1x1 monochrome bitmap every new memory DC starts with */
static HBITMAP default_mono(void)
{
    static HBITMAP mono;
    if (!mono || !gdi_get(mono, GT_BITMAP)) {
        mono = bitmap_create(1, 1, 1, NULL, NULL, 0, FALSE);
        if (mono) {
            gdi_quota_release(&gdi_objects[H2I(mono)]);   /* now the system's, counted against nobody */
            gdi_objects[H2I(mono)].stock = 1;
            gdi_objects[H2I(mono)].owner_pid = 0;
        }
    }
    return mono;
}

HDC WINAPI CreateCompatibleDC(HDC ref)
{
    DC *dc;
    LOCK();
    HDC h = dc_new(DCT_MEMORY, &dc);
    if (h) {
        dc->bitmap = default_mono();
        GOBJ *b = gdi_get(dc->bitmap, GT_BITMAP);
        dc->surf = &b->u.bmp->s;
        InfRgnSetRect(dc->vis, 0, 0, dc->surf->w, dc->surf->h);
    }
    UNLOCK();
    return h;
}

HDC WINAPI CreateDCA(LPCSTR driver, LPCSTR device, LPCSTR port, const DEVMODEA *dm)
{
    DC *dc;
    LOCK();
    HDC h = dc_new(DCT_WINDOW, &dc);
    if (h) {
        dc->surf = screen_surface;
        dc->hwnd = NULL;
        InfRgnSetRect(dc->vis, 0, 0, screen_surface->w, screen_surface->h);
        if (driver && lstrcmpiA(driver, "DISPLAY")) {
            /* printers and other devices: an information-only context */
            dc->type = DCT_INFO;
            info_surf.w = info_surf.h = 1;
            info_surf.bpp = 32;
            static u32 pix;
            info_surf.bits = (u8 *)&pix;
            info_surf.stride = 4;
            dc->surf = &info_surf;
            InfRgnSetRect(dc->vis, 0, 0, 1, 1);
        }
    }
    UNLOCK();
    return h;
}

HDC WINAPI CreateDCW(LPCWSTR a, LPCWSTR b, LPCWSTR c, const DEVMODEW *d)
{
    char da[64] = "DISPLAY";
    if (a)
        WideCharToMultiByte(CP_ACP, 0, a, -1, da, sizeof da, NULL, NULL);
    return CreateDCA(da, NULL, NULL, NULL);
}

HDC WINAPI CreateICA(LPCSTR a, LPCSTR b, LPCSTR c, const DEVMODEA *d) { return CreateDCA(a, b, c, d); }
HDC WINAPI CreateICW(LPCWSTR a, LPCWSTR b, LPCWSTR c, const DEVMODEW *d) { return CreateDCW(a, b, c, d); }

/* window DCs are made by USER; the visible region comes from the callback */
HDC WINAPI InfCreateWindowDC(HWND hwnd, DWORD flags)
{
    DC *dc;
    LOCK();
    HDC h = dc_new(DCT_WINDOW, &dc);
    if (h) {
        dc->surf = screen_surface;
        dc->hwnd = hwnd;
        dc->dcx_flags = flags;
        dc->vis_gen = (DWORD)-1;
        dc_update_clip(dc);
    }
    UNLOCK();
    return h;
}

static void dc_destroy(DC *dc)
{
    if (dc->bitmap) {
        GOBJ *b = gdi_get(dc->bitmap, GT_BITMAP);
        if (b && b->u.bmp->selected_in == dc->self)
            b->u.bmp->selected_in = NULL;
    }
    while (dc->saved) {
        DC *s = dc->saved;
        dc->saved = s->saved;
        if (s->clip)
            InfRgnFree(s->clip);
        InfSharedFree(s);
    }
    InfRgnFree(dc->vis);
    InfRgnFree(dc->eff);
    if (dc->clip)
        InfRgnFree(dc->clip);
    if (dc->paint)
        InfRgnFree(dc->paint);
    InfSharedFree(dc);
}

void WINAPI InfReleaseWindowDC(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc) {
        dc_destroy(dc);
        gdi_free(h);
    }
    UNLOCK();
}

BOOL WINAPI DeleteDC(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc) {
        dc_destroy(dc);
        gdi_free(h);
    }
    UNLOCK();
    return dc != NULL;
}

/* BeginPaint: restrict drawing to the update region (surface coords) */
void WINAPI InfSetPaintRegion(HDC h, RGN *paint)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc) {
        if (dc->paint)
            InfRgnFree(dc->paint);
        dc->paint = NULL;
        if (paint) {
            dc->paint = InfRgnNew();
            InfRgnCopy(dc->paint, paint);
        }
        dc->eff_valid = FALSE;
    }
    UNLOCK();
}

void dc_update_clip(DC *dc)
{
    if (dc->type == DCT_WINDOW && dc->hwnd && gdi_vis_callback && gdi_vis_generation &&
        dc->vis_gen != *gdi_vis_generation) {
        dc->vis_gen = *gdi_vis_generation;
        POINT org = { 0, 0 };
        gdi_vis_callback(dc->hwnd, dc->dcx_flags, dc->vis, &org);
        dc->origin = org;
        dc->eff_valid = FALSE;
    } else if (dc->type == DCT_WINDOW && !dc->hwnd) {
        /* screen DC: the whole screen (it may have changed size) */
        if (dc->vis->box.right != screen_surface->w || dc->vis->box.bottom != screen_surface->h) {
            InfRgnSetRect(dc->vis, 0, 0, screen_surface->w, screen_surface->h);
            dc->eff_valid = FALSE;
        }
    }
    if (dc->eff_valid)
        return;
    InfRgnCopy(dc->eff, dc->vis);
    if (dc->clip) {
        RGN *c = InfRgnNew();
        InfRgnCopy(c, dc->clip);
        InfRgnOffset(c, dc->origin.x, dc->origin.y);
        InfRgnCombine(dc->eff, dc->eff, c, RGN_AND);
        InfRgnFree(c);
    }
    if (dc->paint)
        InfRgnCombine(dc->eff, dc->eff, dc->paint, RGN_AND);
    /* never outside the surface */
    RECT sr = { 0, 0, dc->surf->w, dc->surf->h };
    InfRgnIntersectRect(dc->eff, &sr);
    dc->eff_valid = TRUE;
}

/* ------------------------------------------------------------------ coordinates */
void lp_to_dp(DC *dc, POINT *p)
{
    if (dc->mapmode == MM_TEXT) {
        p->x = p->x - dc->wndorg.x + dc->vporg.x;
        p->y = p->y - dc->wndorg.y + dc->vporg.y;
        return;
    }
    p->x = MulDiv(p->x - dc->wndorg.x, dc->vpext.cx, dc->wndext.cx ? dc->wndext.cx : 1) + dc->vporg.x;
    p->y = MulDiv(p->y - dc->wndorg.y, dc->vpext.cy, dc->wndext.cy ? dc->wndext.cy : 1) + dc->vporg.y;
}

void dp_to_lp(DC *dc, POINT *p)
{
    if (dc->mapmode == MM_TEXT) {
        p->x = p->x - dc->vporg.x + dc->wndorg.x;
        p->y = p->y - dc->vporg.y + dc->wndorg.y;
        return;
    }
    p->x = MulDiv(p->x - dc->vporg.x, dc->wndext.cx, dc->vpext.cx ? dc->vpext.cx : 1) + dc->wndorg.x;
    p->y = MulDiv(p->y - dc->vporg.y, dc->wndext.cy, dc->vpext.cy ? dc->vpext.cy : 1) + dc->wndorg.y;
}

int lx_to_dx(DC *dc, int len)
{
    if (dc->mapmode == MM_TEXT)
        return len;
    return MulDiv(len, dc->vpext.cx, dc->wndext.cx ? dc->wndext.cx : 1);
}

int ly_to_dy(DC *dc, int len)
{
    if (dc->mapmode == MM_TEXT)
        return len;
    return MulDiv(len, dc->vpext.cy, dc->wndext.cy ? dc->wndext.cy : 1);
}

BOOL WINAPI LPtoDP(HDC h, LPPOINT p, int n)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc)
        for (int i = 0; i < n; i++)
            lp_to_dp(dc, &p[i]);
    UNLOCK();
    return dc != NULL;
}

BOOL WINAPI DPtoLP(HDC h, LPPOINT p, int n)
{
    LOCK();
    DC *dc = dc_get(h);
    if (dc)
        for (int i = 0; i < n; i++)
            dp_to_lp(dc, &p[i]);
    UNLOCK();
    return dc != NULL;
}

static void set_ext_defaults(DC *dc)
{
    switch (dc->mapmode) {
    case MM_LOMETRIC: dc->wndext.cx = 3200; dc->wndext.cy = 2400; dc->vpext.cx = 1280; dc->vpext.cy = -960; break;
    case MM_HIMETRIC: dc->wndext.cx = 32000; dc->wndext.cy = 24000; dc->vpext.cx = 1280; dc->vpext.cy = -960; break;
    case MM_LOENGLISH: dc->wndext.cx = 1260; dc->wndext.cy = 945; dc->vpext.cx = 1280; dc->vpext.cy = -960; break;
    case MM_HIENGLISH: dc->wndext.cx = 12600; dc->wndext.cy = 9450; dc->vpext.cx = 1280; dc->vpext.cy = -960; break;
    case MM_TWIPS: dc->wndext.cx = 18140; dc->wndext.cy = 13605; dc->vpext.cx = 1280; dc->vpext.cy = -960; break;
    case MM_TEXT: dc->wndext.cx = dc->wndext.cy = dc->vpext.cx = dc->vpext.cy = 1; break;
    default: break;
    }
}

int WINAPI SetMapMode(HDC h, int mode)
{
    LOCK();
    DC *dc = dc_get(h);
    int old = 0;
    if (dc) {
        old = dc->mapmode;
        dc->mapmode = mode;
        set_ext_defaults(dc);
    }
    UNLOCK();
    return old;
}

int WINAPI GetMapMode(HDC h)
{
    DC *dc = dc_get(h);
    return dc ? dc->mapmode : 0;
}

#define ORGFN(name, field)                                                                                           \
    BOOL WINAPI name(HDC h, int x, int y, LPPOINT old)                                                               \
    {                                                                                                                \
        LOCK();                                                                                                      \
        DC *dc = dc_get(h);                                                                                          \
        if (dc) {                                                                                                    \
            if (old)                                                                                                 \
                *old = dc->field;                                                                                    \
            dc->field.x = x;                                                                                         \
            dc->field.y = y;                                                                                         \
        }                                                                                                            \
        UNLOCK();                                                                                                    \
        return dc != NULL;                                                                                           \
    }
ORGFN(SetWindowOrgEx, wndorg)
ORGFN(SetViewportOrgEx, vporg)
ORGFN(SetBrushOrgEx, brushorg)

BOOL WINAPI OffsetWindowOrgEx(HDC h, int x, int y, LPPOINT old)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    if (old)
        *old = dc->wndorg;
    dc->wndorg.x += x;
    dc->wndorg.y += y;
    return TRUE;
}

BOOL WINAPI OffsetViewportOrgEx(HDC h, int x, int y, LPPOINT old)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    if (old)
        *old = dc->vporg;
    dc->vporg.x += x;
    dc->vporg.y += y;
    return TRUE;
}

BOOL WINAPI GetWindowOrgEx(HDC h, LPPOINT p)
{
    DC *dc = dc_get(h);
    if (dc) *p = dc->wndorg;
    return dc != NULL;
}
BOOL WINAPI GetViewportOrgEx(HDC h, LPPOINT p)
{
    DC *dc = dc_get(h);
    if (dc) *p = dc->vporg;
    return dc != NULL;
}
BOOL WINAPI GetBrushOrgEx(HDC h, LPPOINT p)
{
    DC *dc = dc_get(h);
    if (dc) *p = dc->brushorg;
    return dc != NULL;
}
BOOL WINAPI GetDCOrgEx(HDC h, LPPOINT p)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    dc_update_clip(dc);
    *p = dc->origin;
    return TRUE;
}

BOOL WINAPI SetWindowExtEx(HDC h, int x, int y, LPSIZE old)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    if (old)
        *old = dc->wndext;
    if (dc->mapmode == MM_ISOTROPIC || dc->mapmode == MM_ANISOTROPIC) {
        if (!x || !y)
            return FALSE;
        dc->wndext.cx = x;
        dc->wndext.cy = y;
    }
    return TRUE;
}

BOOL WINAPI SetViewportExtEx(HDC h, int x, int y, LPSIZE old)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    if (old)
        *old = dc->vpext;
    if (dc->mapmode == MM_ISOTROPIC || dc->mapmode == MM_ANISOTROPIC) {
        if (!x || !y)
            return FALSE;
        dc->vpext.cx = x;
        dc->vpext.cy = y;
        if (dc->mapmode == MM_ISOTROPIC) {
            /* keep the aspect ratio: shrink the larger scale */
            long xs = (long)MulDiv(1000, iabs(dc->vpext.cx), iabs(dc->wndext.cx));
            long ys = (long)MulDiv(1000, iabs(dc->vpext.cy), iabs(dc->wndext.cy));
            if (xs < ys)
                dc->vpext.cy = MulDiv(iabs(dc->wndext.cy), xs, 1000) * (dc->vpext.cy < 0 ? -1 : 1);
            else if (ys < xs)
                dc->vpext.cx = MulDiv(iabs(dc->wndext.cx), ys, 1000) * (dc->vpext.cx < 0 ? -1 : 1);
        }
    }
    return TRUE;
}

BOOL WINAPI GetWindowExtEx(HDC h, LPSIZE s)
{
    DC *dc = dc_get(h);
    if (dc) *s = dc->wndext;
    return dc != NULL;
}
BOOL WINAPI GetViewportExtEx(HDC h, LPSIZE s)
{
    DC *dc = dc_get(h);
    if (dc) *s = dc->vpext;
    return dc != NULL;
}
BOOL WINAPI ScaleViewportExtEx(HDC h, int xn, int xd, int yn, int yd, LPSIZE old)
{
    DC *dc = dc_get(h);
    if (!dc || !xd || !yd)
        return FALSE;
    if (old) *old = dc->vpext;
    return SetViewportExtEx(h, dc->vpext.cx * xn / xd, dc->vpext.cy * yn / yd, NULL);
}
BOOL WINAPI ScaleWindowExtEx(HDC h, int xn, int xd, int yn, int yd, LPSIZE old)
{
    DC *dc = dc_get(h);
    if (!dc || !xd || !yd)
        return FALSE;
    if (old) *old = dc->wndext;
    return SetWindowExtEx(h, dc->wndext.cx * xn / xd, dc->wndext.cy * yn / yd, NULL);
}

/* ------------------------------------------------------------------ attributes */
#define ATTR(getn, setn, field, type, lockfree)                                                                      \
    type WINAPI setn(HDC h, type v)                                                                                  \
    {                                                                                                                \
        DC *dc = dc_get(h);                                                                                          \
        if (!dc)                                                                                                     \
            return (type)0;                                                                                          \
        type o = (type)dc->field;                                                                                    \
        dc->field = v;                                                                                               \
        return o;                                                                                                    \
    }                                                                                                                \
    type WINAPI getn(HDC h)                                                                                          \
    {                                                                                                                \
        DC *dc = dc_get(h);                                                                                          \
        return dc ? (type)dc->field : (type)0;                                                                       \
    }
ATTR(GetTextColor, SetTextColor, text, COLORREF, 1)
ATTR(GetBkColor, SetBkColor, bk, COLORREF, 1)
ATTR(GetBkMode, SetBkMode, bkmode, int, 1)
ATTR(GetROP2, SetROP2, rop2, int, 1)
ATTR(GetPolyFillMode, SetPolyFillMode, polyfill, int, 1)
ATTR(GetStretchBltMode, SetStretchBltMode, stretch, int, 1)
ATTR(GetTextCharacterExtra, SetTextCharacterExtra, charextra, int, 1)
ATTR(GetArcDirection, SetArcDirection, arcdir, int, 1)

UINT WINAPI SetTextAlign(HDC h, UINT a)
{
    DC *dc = dc_get(h);
    if (!dc)
        return GDI_ERROR;
    UINT o = dc->align;
    dc->align = a;
    return o;
}
UINT WINAPI GetTextAlign(HDC h)
{
    DC *dc = dc_get(h);
    return dc ? (UINT)dc->align : GDI_ERROR;
}
BOOL WINAPI SetTextJustification(HDC h, int extra, int count)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    dc->breakextra = extra;
    dc->breakcount = count;
    return TRUE;
}
int WINAPI SetGraphicsMode(HDC h, int m) { return GM_COMPATIBLE; }
int WINAPI GetGraphicsMode(HDC h) { return GM_COMPATIBLE; }
DWORD WINAPI SetLayout(HDC h, DWORD l) { return 0; }
DWORD WINAPI GetLayout(HDC h) { return 0; }
int WINAPI SetRelAbs(HDC h, int m) { return 1; }
int WINAPI GetRelAbs(HDC h, DWORD f) { return 1; }
DWORD WINAPI SetMapperFlags(HDC h, DWORD f) { return 0; }
BOOL WINAPI SetWorldTransform(HDC h, const XFORM *x) { return FALSE; }
BOOL WINAPI GetWorldTransform(HDC h, LPXFORM x)
{
    x->eM11 = x->eM22 = 1;
    x->eM12 = x->eM21 = x->eDx = x->eDy = 0;
    return TRUE;
}
BOOL WINAPI ModifyWorldTransform(HDC h, const XFORM *x, DWORD m) { return FALSE; }
COLORREF WINAPI SetDCBrushColor(HDC h, COLORREF c) { return c; }
COLORREF WINAPI SetDCPenColor(HDC h, COLORREF c) { return c; }

BOOL WINAPI MoveToEx(HDC h, int x, int y, LPPOINT old)
{
    DC *dc = dc_get(h);
    if (!dc)
        return FALSE;
    if (old)
        *old = dc->cur;
    dc->cur.x = x;
    dc->cur.y = y;
    return TRUE;
}

BOOL WINAPI GetCurrentPositionEx(HDC h, LPPOINT p)
{
    DC *dc = dc_get(h);
    if (dc)
        *p = dc->cur;
    return dc != NULL;
}

/* ------------------------------------------------------------------ save / restore */
int WINAPI SaveDC(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    int r = 0;
    if (dc) {
        DC *s = InfSharedAlloc(sizeof *s);
        *s = *dc;
        s->clip = NULL;
        if (dc->clip) {
            s->clip = InfRgnNew();
            InfRgnCopy(s->clip, dc->clip);
        }
        dc->saved = s;
        r = ++dc->save_level;
    }
    UNLOCK();
    return r;
}

BOOL WINAPI RestoreDC(HDC h, int level)
{
    LOCK();
    DC *dc = dc_get(h);
    BOOL ok = FALSE;
    if (dc) {
        if (level < 0)
            level = dc->save_level + level + 1;
        while (dc->saved && dc->save_level >= level) {
            DC *s = dc->saved;
            if (dc->save_level == level) {
                /* restore attributes, keep identity and the window state */
                RGN *vis = dc->vis, *eff = dc->eff, *paint = dc->paint;
                RGN *oldclip = dc->clip;
                HBITMAP bm = s->bitmap;
                DC keep = *dc;
                *dc = *s;
                dc->vis = vis;
                dc->eff = eff;
                dc->paint = paint;
                dc->eff_valid = FALSE;
                dc->saved = s->saved;
                dc->save_level = level - 1;
                dc->vis_gen = keep.vis_gen;
                dc->origin = keep.origin;
                dc->hwnd = keep.hwnd;
                dc->self = keep.self;
                if (oldclip)
                    InfRgnFree(oldclip);
                if (bm != keep.bitmap && dc->type == DCT_MEMORY)
                    SelectObject(h, bm);
                InfSharedFree(s);
                ok = TRUE;
                break;
            }
            dc->saved = s->saved;
            dc->save_level--;
            if (s->clip)
                InfRgnFree(s->clip);
            InfSharedFree(s);
        }
    }
    UNLOCK();
    return ok;
}

/* ------------------------------------------------------------------ clipping */
static void set_clip(DC *dc, RGN *g)
{
    if (dc->clip)
        InfRgnFree(dc->clip);
    dc->clip = g;
    dc->eff_valid = FALSE;
}

int WINAPI ExtSelectClipRgn(HDC h, HRGN hrgn, int mode)
{
    LOCK();
    DC *dc = dc_get(h);
    int r = ERROR;
    if (dc) {
        RGN *src = hrgn ? InfRgnFromHandle(hrgn) : NULL;
        if (!src) {
            if (mode == RGN_COPY)
                set_clip(dc, NULL);
        } else if (mode == RGN_COPY || !dc->clip) {
            RGN *g = InfRgnNew();
            if (mode == RGN_COPY || mode == RGN_AND || mode == RGN_OR || mode == RGN_XOR)
                InfRgnCopy(g, src);
            else {
                /* DIFF against "everything": the surface minus src */
                InfRgnSetRect(g, -32768, -32768, 32767, 32767);
                InfRgnCombine(g, g, src, RGN_DIFF);
            }
            set_clip(dc, g);
        } else {
            InfRgnCombine(dc->clip, dc->clip, src, mode);
            dc->eff_valid = FALSE;
        }
        dc_update_clip(dc);
        r = InfRgnType(dc->eff);
    }
    UNLOCK();
    return r;
}

int WINAPI SelectClipRgn(HDC h, HRGN r) { return ExtSelectClipRgn(h, r, RGN_COPY); }

static void logical_rect_to_device(DC *dc, int l, int t, int r, int b, RECT *out)
{
    POINT a = { l, t }, c = { r, b };
    lp_to_dp(dc, &a);
    lp_to_dp(dc, &c);
    SetRect(out, imin(a.x, c.x), imin(a.y, c.y), imax(a.x, c.x), imax(a.y, c.y));
}

int WINAPI IntersectClipRect(HDC h, int l, int t, int r, int b)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = ERROR;
    if (dc) {
        RECT d;
        logical_rect_to_device(dc, l, t, r, b, &d);
        if (!dc->clip) {
            dc->clip = InfRgnNewRect(d.left, d.top, d.right, d.bottom);
        } else {
            InfRgnIntersectRect(dc->clip, &d);
        }
        dc->eff_valid = FALSE;
        dc_update_clip(dc);
        res = InfRgnType(dc->eff);
    }
    UNLOCK();
    return res;
}

int WINAPI ExcludeClipRect(HDC h, int l, int t, int r, int b)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = ERROR;
    if (dc) {
        RECT d;
        logical_rect_to_device(dc, l, t, r, b, &d);
        if (!dc->clip)
            dc->clip = InfRgnNewRect(-32768, -32768, 32767, 32767);
        InfRgnSubtractRect(dc->clip, &d);
        dc->eff_valid = FALSE;
        dc_update_clip(dc);
        res = InfRgnType(dc->eff);
    }
    UNLOCK();
    return res;
}

int WINAPI OffsetClipRgn(HDC h, int x, int y)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = ERROR;
    if (dc) {
        if (dc->clip)
            InfRgnOffset(dc->clip, lx_to_dx(dc, x), ly_to_dy(dc, y));
        dc->eff_valid = FALSE;
        dc_update_clip(dc);
        res = InfRgnType(dc->eff);
    }
    UNLOCK();
    return res;
}

int WINAPI GetClipBox(HDC h, LPRECT r)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = ERROR;
    if (dc) {
        dc_update_clip(dc);
        RECT b = dc->eff->box;
        OffsetRect(&b, -dc->origin.x, -dc->origin.y);
        POINT a = { b.left, b.top }, c = { b.right, b.bottom };
        dp_to_lp(dc, &a);
        dp_to_lp(dc, &c);
        SetRect(r, imin(a.x, c.x), imin(a.y, c.y), imax(a.x, c.x), imax(a.y, c.y));
        res = InfRgnType(dc->eff);
    }
    UNLOCK();
    return res;
}

int WINAPI GetClipRgn(HDC h, HRGN out)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = -1;
    if (dc) {
        RGN *g = InfRgnFromHandle(out);
        if (g && dc->clip) {
            InfRgnCopy(g, dc->clip);
            res = 1;
        } else
            res = 0;
    }
    UNLOCK();
    return res;
}

int WINAPI GetRandomRgn(HDC h, HRGN out, INT which)
{
    LOCK();
    DC *dc = dc_get(h);
    int res = -1;
    if (dc) {
        dc_update_clip(dc);
        RGN *g = InfRgnFromHandle(out);
        if (g) {
            InfRgnCopy(g, which == 4 ? dc->vis : dc->eff);
            res = 1;
        }
    }
    UNLOCK();
    return res;
}

BOOL WINAPI PtVisible(HDC h, int x, int y)
{
    LOCK();
    DC *dc = dc_get(h);
    BOOL r = FALSE;
    if (dc) {
        dc_update_clip(dc);
        POINT p = { x, y };
        lp_to_dp(dc, &p);
        r = InfRgnPtIn(dc->eff, p.x + dc->origin.x, p.y + dc->origin.y);
    }
    UNLOCK();
    return r;
}

BOOL WINAPI RectVisible(HDC h, const RECT *rc)
{
    LOCK();
    DC *dc = dc_get(h);
    BOOL r = FALSE;
    if (dc) {
        dc_update_clip(dc);
        RECT d;
        logical_rect_to_device(dc, rc->left, rc->top, rc->right, rc->bottom, &d);
        OffsetRect(&d, dc->origin.x, dc->origin.y);
        r = InfRgnRectIn(dc->eff, &d);
    }
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ capabilities */
int WINAPI GetDeviceCaps(HDC h, int idx)
{
    DC *dc = dc_get(h);
    SURF *s = dc ? dc->surf : screen_surface;
    bool mem = dc && dc->type == DCT_MEMORY;
    int w = mem ? s->w : screen_surface->w, hgt = mem ? s->h : screen_surface->h;
    int bpp = mem ? s->bpp : screen_surface->bpp;
    BOOL paldev = screen_surface->devpal;       /* the device's palette caps, memory DCs included */
    switch (idx) {
    case DRIVERVERSION: return 0x0400;
    case TECHNOLOGY: return DT_RASDISPLAY;
    case HORZSIZE: return screen_surface->w * 254 / 960;
    case VERTSIZE: return screen_surface->h * 254 / 960;
    case HORZRES: return w;
    case VERTRES: return hgt;
    case BITSPIXEL: return bpp;
    case PLANES: return 1;
    case NUMBRUSHES: return -1;
    case NUMPENS: return -1;
    case NUMMARKERS: return 0;
    case NUMFONTS: return 0;
    case NUMCOLORS: return paldev ? 20 : bpp <= 8 ? (1 << bpp) : -1;  /* a palette device: its static colours */
    case PDEVICESIZE: return sizeof(DC);
    case CURVECAPS: return CC_CIRCLES | CC_PIE | CC_CHORD | CC_ELLIPSES | CC_WIDE | CC_STYLED | CC_ROUNDRECT;
    case LINECAPS: return LC_POLYLINE | LC_MARKER | LC_POLYMARKER | LC_WIDE | LC_STYLED;
    case POLYGONALCAPS: return PC_POLYGON | PC_RECTANGLE | PC_WINDPOLYGON | PC_SCANLINE | PC_WIDE | PC_STYLED;
    case TEXTCAPS: return TC_OP_CHARACTER | TC_CP_STROKE | TC_RA_ABLE;
    case CLIPCAPS: return CP_RECTANGLE;
    case RASTERCAPS:
        return RC_BITBLT | RC_BANDING | RC_SCALING | RC_BITMAP64 | RC_DI_BITMAP | RC_DIBTODEV | RC_BIGFONT |
               RC_STRETCHBLT | RC_FLOODFILL | RC_STRETCHDIB | (paldev ? RC_PALETTE : 0);
    case ASPECTX: return 36;
    case ASPECTY: return 36;
    case ASPECTXY: return 51;
    case LOGPIXELSX: return 96;
    case LOGPIXELSY: return 96;
    case SIZEPALETTE: return paldev ? 256 : 0;
    case NUMRESERVED: return paldev ? 20 : 0;
    case COLORRES: return bpp <= 8 ? 18 : 24;
    case PHYSICALWIDTH: return w;
    case PHYSICALHEIGHT: return hgt;
    case VREFRESH: return 60;
    case DESKTOPHORZRES: return screen_surface->w;
    case DESKTOPVERTRES: return screen_surface->h;
    case BLTALIGNMENT: return 0;
    default: return 0;
    }
}

HGDIOBJ WINAPI GetCurrentObject(HDC h, UINT type)
{
    DC *dc = dc_get(h);
    if (!dc)
        return NULL;
    switch (type) {
    case OBJ_PEN: return dc->pen;
    case OBJ_BRUSH: return dc->brush;
    case OBJ_FONT: return dc->font;
    case OBJ_BITMAP: return dc->bitmap;
    case OBJ_PAL: return dc->palette;
    }
    return NULL;
}

HWND WINAPI InfDcWindow(HDC h)
{
    DC *dc = dc_get(h);
    return dc ? dc->hwnd : NULL;
}

int WINAPI Escape(HDC h, int esc, int n, LPCSTR in, LPVOID out) { return 0; }
int WINAPI ExtEscape(HDC h, int esc, int n, LPCSTR in, int no, LPSTR out) { return 0; }
HDC WINAPI ResetDCA(HDC h, const DEVMODEA *d) { return h; }

/* for USER32, which cannot reach GDI's internal functions directly */
DC *WINAPI InfDcGet(HDC h) { return dc_get(h); }
void WINAPI InfDcUpdateClip(DC *dc) { dc_update_clip(dc); }
