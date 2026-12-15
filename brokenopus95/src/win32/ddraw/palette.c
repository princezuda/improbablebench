/* IDirectDrawPalette and IDirectDrawClipper. Changing the entries of the
 * primary surface's palette re-presents the primary (palette animation);
 * a clipper with a window clips to that window's visible client area. */
#include "dd.h"

/* ------------------------------------------------------------------ palette */
void pal_addref(PALOBJ *p) { InterlockedIncrement(&p->ref); }

void pal_release(PALOBJ *p)
{
    if (InterlockedDecrement(&p->ref) == 0)
        HeapFree(GetProcessHeap(), 0, p);
}

static HRESULT WINAPI p_QueryInterface(void *this, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (dd_guid_eq(iid, &dd_IID_IUnknown) || dd_guid_eq(iid, &dd_IID_IDirectDrawPalette)) {
        pal_addref(OBJ(PALOBJ, this));
        *out = this;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI p_AddRef(void *this) { return InterlockedIncrement(&OBJ(PALOBJ, this)->ref); }

static ULONG WINAPI p_Release(void *this)
{
    PALOBJ *p = OBJ(PALOBJ, this);
    LONG r = InterlockedDecrement(&p->ref);
    if (r == 0)
        HeapFree(GetProcessHeap(), 0, p);
    return r < 0 ? 0 : r;
}

static HRESULT WINAPI p_GetCaps(void *this, DWORD *caps)
{
    if (!caps)
        return DDERR_INVALIDPARAMS;
    *caps = OBJ(PALOBJ, this)->caps;
    return DD_OK;
}

static HRESULT WINAPI p_GetEntries(void *this, DWORD flags, DWORD base, DWORD n, PALETTEENTRY *out)
{
    PALOBJ *p = OBJ(PALOBJ, this);
    if (!out || base >= (DWORD)p->n || base + n > (DWORD)p->n)
        return DDERR_INVALIDPARAMS;
    if (p->caps & DDPCAPS_8BITENTRIES) {
        BYTE *b = (BYTE *)out;
        for (DWORD i = 0; i < n; i++)
            b[i] = p->e[base + i].peRed;
        return DD_OK;
    }
    memcpy(out, p->e + base, n * sizeof *out);
    return DD_OK;
}

static HRESULT WINAPI p_Initialize(void *this, void *dd, DWORD flags, PALETTEENTRY *e)
{
    return DDERR_ALREADYINITIALIZED;
}

static HRESULT WINAPI p_SetEntries(void *this, DWORD flags, DWORD start, DWORD n, PALETTEENTRY *in)
{
    PALOBJ *p = OBJ(PALOBJ, this);
    if (!in || start >= (DWORD)p->n || start + n > (DWORD)p->n)
        return DDERR_INVALIDPARAMS;
    DDLOCK();
    if (p->caps & DDPCAPS_8BITENTRIES) {
        const BYTE *b = (const BYTE *)in;
        for (DWORD i = 0; i < n; i++)
            p->e[start + i].peRed = b[i];
    } else {
        memcpy(p->e + start, in, n * sizeof *in);
    }
    p->serial++;
    DDUNLOCK();
    present_palette_changed(p);
    return DD_OK;
}

static void *pal_vtbl[] = { (void *)p_QueryInterface, (void *)p_AddRef, (void *)p_Release, (void *)p_GetCaps,
                            (void *)p_GetEntries, (void *)p_Initialize, (void *)p_SetEntries };

HRESULT pal_create(DDOBJ *dd, DWORD flags, const PALETTEENTRY *e, PALOBJ **out)
{
    int n;
    *out = NULL;
    if (flags & DDPCAPS_8BIT)
        n = 256;
    else if (flags & DDPCAPS_4BIT)
        n = 16;
    else if (flags & DDPCAPS_2BIT)
        n = 4;
    else if (flags & DDPCAPS_1BIT)
        n = 2;
    else
        return DDERR_INVALIDPARAMS;
    if (!e)
        return DDERR_INVALIDPARAMS;
    if ((flags & DDPCAPS_ALLOW256) && n != 256)
        return DDERR_INVALIDPARAMS;
    PALOBJ *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *p);
    if (!p)
        return DDERR_OUTOFMEMORY;
    p->f.vtbl = pal_vtbl;
    p->f.obj = p;
    p->ref = 1;
    p->dd = dd;
    p->caps = flags;
    p->n = n;
    if (flags & DDPCAPS_8BITENTRIES) {
        const BYTE *b = (const BYTE *)e;
        for (int i = 0; i < n; i++)
            p->e[i].peRed = b[i];
    } else
        memcpy(p->e, e, n * sizeof *e);
    p->serial = 1;
    *out = p;
    return DD_OK;
}

/* ------------------------------------------------------------------ clipper */
void clip_addref(CLIPOBJ *c) { InterlockedIncrement(&c->ref); }

void clip_release(CLIPOBJ *c)
{
    if (InterlockedDecrement(&c->ref) == 0) {
        if (c->list)
            HeapFree(GetProcessHeap(), 0, c->list);
        HeapFree(GetProcessHeap(), 0, c);
    }
}

/* the visible part of a window's client area, in screen coordinates */
int clip_window_rects(HWND hwnd, RECT *out, int max)
{
    if (!hwnd || !IsWindow(hwnd))
        return 0;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd))
        return 0;
    HDC dc = GetDC(hwnd);
    if (!dc)
        return 0;
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    int n = 0;
    if (GetRandomRgn(dc, rgn, SYSRGN) == 1) {
        DWORD size = GetRegionData(rgn, 0, NULL);
        RGNDATA *rd = size ? HeapAlloc(GetProcessHeap(), 0, size) : NULL;
        if (rd && GetRegionData(rgn, size, rd)) {
            RECT *r = (RECT *)rd->Buffer;
            for (DWORD i = 0; i < rd->rdh.nCount && n < max; i++)
                out[n++] = r[i];
        }
        if (rd)
            HeapFree(GetProcessHeap(), 0, rd);
    } else {
        /* no visible region support: the client rectangle */
        RECT cr;
        POINT o = { 0, 0 };
        GetClientRect(hwnd, &cr);
        ClientToScreen(hwnd, &o);
        OffsetRect(&cr, o.x, o.y);
        out[n++] = cr;
    }
    DeleteObject(rgn);
    ReleaseDC(hwnd, dc);
    return n;
}

/* clip rectangles in surface coordinates for a blit to s; -1: no clip list */
int clip_rects(CLIPOBJ *c, SURFOBJ *s, RECT *out, int max)
{
    if (c->hwnd) {
        if (s->dd && s->dd->primary == s && !s->dd->exclusive) {
            /* a windowed primary is the screen: clip to the client area (the
             * window DC used for presenting honours overlapping windows) */
            RECT cr;
            POINT o = { 0, 0 };
            if (!IsWindow(c->hwnd))
                return 0;
            GetClientRect(c->hwnd, &cr);
            ClientToScreen(c->hwnd, &o);
            OffsetRect(&cr, o.x, o.y);
            out[0] = cr;
            return 1;
        }
        out[0].left = out[0].top = 0;
        out[0].right = s->w;
        out[0].bottom = s->h;
        return 1;
    }
    if (c->list) {
        RECT *r = (RECT *)c->list->Buffer;
        int n = 0;
        for (DWORD i = 0; i < c->list->rdh.nCount && n < max; i++)
            out[n++] = r[i];
        return n;
    }
    return -1;
}

static HRESULT WINAPI c_QueryInterface(void *this, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (dd_guid_eq(iid, &dd_IID_IUnknown) || dd_guid_eq(iid, &dd_IID_IDirectDrawClipper)) {
        clip_addref(OBJ(CLIPOBJ, this));
        *out = this;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI c_AddRef(void *this) { return InterlockedIncrement(&OBJ(CLIPOBJ, this)->ref); }

static ULONG WINAPI c_Release(void *this)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    LONG r = InterlockedDecrement(&c->ref);
    if (r == 0) {
        if (c->list)
            HeapFree(GetProcessHeap(), 0, c->list);
        HeapFree(GetProcessHeap(), 0, c);
    }
    return r < 0 ? 0 : r;
}

static HRESULT WINAPI c_GetClipList(void *this, RECT *area, RGNDATA *data, DWORD *size)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    if (!size)
        return DDERR_INVALIDPARAMS;
    RECT rects[256];
    int n = 0;
    if (c->hwnd)
        n = clip_window_rects(c->hwnd, rects, 256);
    else if (c->list) {
        RECT *r = (RECT *)c->list->Buffer;
        for (DWORD i = 0; i < c->list->rdh.nCount && n < 256; i++)
            rects[n++] = r[i];
    } else
        return DDERR_NOCLIPLIST;
    int k = 0;
    RECT bound = { 0, 0, 0, 0 };
    for (int i = 0; i < n; i++) {
        RECT t = rects[i];
        if (area && !rect_clip(&t, &rects[i], area))
            continue;
        if (!k)
            bound = t;
        else
            rect_union(&bound, &t);
        rects[k++] = t;
    }
    DWORD need = sizeof(RGNDATAHEADER) + k * sizeof(RECT);
    if (!data) {
        *size = need;
        return DD_OK;
    }
    if (*size < need) {
        *size = need;
        return DDERR_REGIONTOOSMALL;
    }
    data->rdh.dwSize = sizeof(RGNDATAHEADER);
    data->rdh.iType = RDH_RECTANGLES;
    data->rdh.nCount = k;
    data->rdh.nRgnSize = k * sizeof(RECT);
    data->rdh.rcBound = bound;
    memcpy(data->Buffer, rects, k * sizeof(RECT));
    *size = need;
    return DD_OK;
}

static HRESULT WINAPI c_GetHWnd(void *this, HWND *out)
{
    if (!out)
        return DDERR_INVALIDPARAMS;
    *out = OBJ(CLIPOBJ, this)->hwnd;
    return DD_OK;
}

static HRESULT WINAPI c_Initialize(void *this, void *dd, DWORD flags)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    if (c->dd)
        return DDERR_ALREADYINITIALIZED;
    c->dd = dd ? OBJ(DDOBJ, dd) : NULL;
    return DD_OK;
}

static HRESULT WINAPI c_IsClipListChanged(void *this, BOOL *changed)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    if (!changed)
        return DDERR_INVALIDPARAMS;
    *changed = FALSE;
    if (c->hwnd) {
        RECT r[64];
        int n = clip_window_rects(c->hwnd, r, 64);
        RECT b = { 0, 0, 0, 0 };
        for (int i = 0; i < n; i++) {
            if (!i)
                b = r[i];
            else
                rect_union(&b, &r[i]);
        }
        if (n != c->last_vis_n || memcmp(&b, &c->last_vis, sizeof b)) {
            *changed = TRUE;
            c->last_vis_n = n;
            c->last_vis = b;
        }
    }
    return DD_OK;
}

static HRESULT WINAPI c_SetClipList(void *this, RGNDATA *data, DWORD flags)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    if (c->hwnd)
        return DDERR_CLIPPERISUSINGHWND;
    DDLOCK();
    if (c->list) {
        HeapFree(GetProcessHeap(), 0, c->list);
        c->list = NULL;
    }
    if (data) {
        DWORD n = data->rdh.nCount;
        c->list = HeapAlloc(GetProcessHeap(), 0, sizeof(RGNDATAHEADER) + n * sizeof(RECT) + 4);
        if (!c->list) {
            DDUNLOCK();
            return DDERR_OUTOFMEMORY;
        }
        c->list->rdh = data->rdh;
        memcpy(c->list->Buffer, data->Buffer, n * sizeof(RECT));
    }
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI c_SetHWnd(void *this, DWORD flags, HWND hwnd)
{
    CLIPOBJ *c = OBJ(CLIPOBJ, this);
    if (hwnd && !IsWindow(hwnd))
        return DDERR_INVALIDPARAMS;
    c->hwnd = hwnd;
    c->last_vis_n = -1;
    return DD_OK;
}

static void *clip_vtbl[] = { (void *)c_QueryInterface, (void *)c_AddRef, (void *)c_Release,
                             (void *)c_GetClipList, (void *)c_GetHWnd, (void *)c_Initialize,
                             (void *)c_IsClipListChanged, (void *)c_SetClipList, (void *)c_SetHWnd };

HRESULT clip_create(DDOBJ *dd, CLIPOBJ **out)
{
    CLIPOBJ *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c);
    if (!c)
        return DDERR_OUTOFMEMORY;
    c->f.vtbl = clip_vtbl;
    c->f.obj = c;
    c->ref = 1;
    c->dd = dd;
    c->last_vis_n = -1;
    *out = c;
    return DD_OK;
}
