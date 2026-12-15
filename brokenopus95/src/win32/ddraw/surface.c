/* IDirectDrawSurface (1, 2, 3, 4, 7): creation of primary surfaces, flip
 * chains and off-screen surfaces, Lock/Unlock, GetDC/ReleaseDC, Flip,
 * attachments, colour keys, palettes, clippers and descriptions. The pixels
 * of every surface live in a DIB section, so GDI can draw into them. */
#include "dd.h"

/* ------------------------------------------------------------------ pixel formats */
void surf_pixelformat(int bpp, DDPIXELFORMAT *pf)
{
    memset(pf, 0, sizeof *pf);
    pf->dwSize = sizeof *pf;
    pf->dwRGBBitCount = bpp;
    if (bpp <= 8) {
        pf->dwFlags = DDPF_RGB | (bpp == 8 ? DDPF_PALETTEINDEXED8 : bpp == 4 ? DDPF_PALETTEINDEXED4 : 0);
        return;
    }
    pf->dwFlags = DDPF_RGB;
    if (bpp == 16) {
        pf->dwRBitMask = 0xF800;
        pf->dwGBitMask = 0x07E0;
        pf->dwBBitMask = 0x001F;
    } else {
        pf->dwRBitMask = 0xFF0000;
        pf->dwGBitMask = 0x00FF00;
        pf->dwBBitMask = 0x0000FF;
    }
}

static HRESULT pixelformat_from_desc(const DDPIXELFORMAT *in, DDPIXELFORMAT *pf, int *bpp)
{
    if (in->dwFlags & DDPF_PALETTEINDEXED8) {
        surf_pixelformat(8, pf);
        *bpp = 8;
        return DD_OK;
    }
    if (in->dwFlags & (DDPF_PALETTEINDEXED4 | DDPF_PALETTEINDEXED2 | DDPF_PALETTEINDEXED1 | DDPF_FOURCC |
                       DDPF_YUV))
        return DDERR_INVALIDPIXELFORMAT;
    if (in->dwFlags & DDPF_ZBUFFER) {
        int b = in->dwZBufferBitDepth;
        *bpp = b <= 16 ? 16 : 32;
        memset(pf, 0, sizeof *pf);
        pf->dwSize = sizeof *pf;
        pf->dwFlags = DDPF_ZBUFFER;
        pf->dwZBufferBitDepth = *bpp;
        pf->dwZBitMask = *bpp == 16 ? 0xFFFF : 0xFFFFFFFF;
        return DD_OK;
    }
    int b = in->dwRGBBitCount;
    if (b != 16 && b != 24 && b != 32)
        return DDERR_INVALIDPIXELFORMAT;
    surf_pixelformat(b, pf);
    if (in->dwRBitMask && in->dwGBitMask && in->dwBBitMask) {
        pf->dwRBitMask = in->dwRBitMask;
        pf->dwGBitMask = in->dwGBitMask;
        pf->dwBBitMask = in->dwBBitMask;
    }
    if (in->dwFlags & DDPF_ALPHAPIXELS) {
        pf->dwFlags |= DDPF_ALPHAPIXELS;
        pf->dwRGBAlphaBitMask = in->dwRGBAlphaBitMask;
    }
    *bpp = b;
    return DD_OK;
}

/* the default 8 bit palette (the Windows static colours around a colour cube) */
void dd_default_palette(PALETTEENTRY *e)
{
    static const u32 lo[10] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080,
                                0x800080, 0x008080, 0xC0C0C0, 0xC0DCC0, 0xA6CAF0 };
    static const u32 hi[10] = { 0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000, 0x00FF00,
                                0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
    for (int i = 0; i < 256; i++) {
        u32 c;
        if (i < 10)
            c = lo[i];
        else if (i >= 246)
            c = hi[i - 246];
        else if (i < 226) {
            int k = i - 10;
            c = ((k / 36) * 51) << 16 | (((k / 6) % 6) * 51) << 8 | (k % 6) * 51;
        } else {
            int g = (i - 226) * 255 / 19;
            c = g << 16 | g << 8 | g;
        }
        e[i].peRed = c >> 16;
        e[i].peGreen = (c >> 8) & 0xFF;
        e[i].peBlue = c & 0xFF;
        e[i].peFlags = 0;
    }
}

/* ------------------------------------------------------------------ buffers */
static HRESULT buf_alloc(SURFOBJ *s, BUF *b)
{
    struct {
        BITMAPINFOHEADER h;
        union {
            RGBQUAD pal[256];
            DWORD masks[3];
        } u;
    } bi;
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof bi.h;
    bi.h.biWidth = s->w;
    bi.h.biHeight = -s->h;          /* top-down: row 0 first, positive pitch */
    bi.h.biPlanes = 1;
    bi.h.biBitCount = s->bpp;
    bi.h.biCompression = BI_RGB;
    if (s->bpp == 8) {
        PALETTEENTRY e[256];
        dd_default_palette(e);
        for (int i = 0; i < 256; i++) {
            bi.u.pal[i].rgbRed = e[i].peRed;
            bi.u.pal[i].rgbGreen = e[i].peGreen;
            bi.u.pal[i].rgbBlue = e[i].peBlue;
        }
        bi.h.biClrUsed = 256;
    } else if (s->bpp == 16 || (s->bpp == 32 && s->pf.dwRBitMask && s->pf.dwRBitMask != 0xFF0000)) {
        bi.h.biCompression = BI_BITFIELDS;
        bi.u.masks[0] = s->pf.dwRBitMask ? s->pf.dwRBitMask : (s->bpp == 16 ? 0xF800 : 0xFF0000);
        bi.u.masks[1] = s->pf.dwGBitMask ? s->pf.dwGBitMask : (s->bpp == 16 ? 0x07E0 : 0x00FF00);
        bi.u.masks[2] = s->pf.dwBBitMask ? s->pf.dwBBitMask : (s->bpp == 16 ? 0x001F : 0x0000FF);
    }
    void *bits = NULL;
    memset(b, 0, sizeof *b);
    b->dib = CreateDIBSection(NULL, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b->dib || !bits) {
        dd_log("CreateDIBSection %dx%dx%d failed", s->w, s->h, s->bpp);
        return DDERR_OUTOFMEMORY;
    }
    b->bits = bits;
    b->pitch = ((s->w * s->bpp + 31) / 32) * 4;
    return DD_OK;
}

static void buf_free(BUF *b)
{
    if (b->dc) {
        SelectObject(b->dc, b->olddib);
        DeleteDC(b->dc);
    }
    if (b->dib)
        DeleteObject(b->dib);
    memset(b, 0, sizeof *b);
}

/* ------------------------------------------------------------------ objects */
void *surf_face(SURFOBJ *s, int ver) { return &s->f[ver]; }

static SURFOBJ *surf_new(DDOBJ *dd, int w, int h, int bpp, const DDPIXELFORMAT *pf, DWORD caps, DWORD caps2)
{
    SURFOBJ *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *s);
    if (!s)
        return NULL;
    for (int i = 0; i < SVN; i++) {
        s->f[i].vtbl = surf_vtbl;
        s->f[i].obj = s;
        s->f[i].ver = i;
    }
    s->dd = dd;
    s->w = w;
    s->h = h;
    s->bpp = bpp;
    if (pf)
        s->pf = *pf;
    else
        surf_pixelformat(bpp, &s->pf);
    s->caps.dwCaps = caps;
    s->caps.dwCaps2 = caps2;
    s->mode_seq = dd->mode_seq;
    s->unique = 1;
    if (buf_alloc(s, &s->b) != DD_OK) {
        HeapFree(GetProcessHeap(), 0, s);
        return NULL;
    }
    s->next_all = dd->surfaces;
    dd->surfaces = s;
    return s;
}

static void surf_unlink(SURFOBJ *s)
{
    DDOBJ *dd = s->dd;
    for (SURFOBJ **pp = &dd->surfaces; *pp; pp = &(*pp)->next_all)
        if (*pp == s) {
            *pp = s->next_all;
            break;
        }
    if (dd->primary == s) {
        dd->primary = NULL;
        dd->dirty_any = FALSE;
    }
}

static void surf_destroy_one(SURFOBJ *s)
{
    surf_unlink(s);
    /* nobody may keep pointing at a surface that is gone */
    for (SURFOBJ *o = s->dd->surfaces; o; o = o->next_all) {
        for (int i = 0; i < o->nattached; i++)
            if (o->attached[i] == s) {
                o->attached[i] = o->attached[--o->nattached];
                i--;
            }
    }
    for (int i = 0; i < s->nattached; i++) {
        SURFOBJ *a = s->attached[i];
        if (a && InterlockedDecrement(&a->ref) <= 0 && !a->is_complex_child)
            surf_free_chain(a);
    }
    s->nattached = 0;
    if (s->pal)
        pal_release(s->pal);
    if (s->clip)
        clip_release(s->clip);
    buf_free(&s->b);
    while (s->priv) {
        PRIVDATA *p = s->priv;
        s->priv = p->next;
        if (p->flags & DDSPD_IUNKNOWNPOINTER) {
            IUnknown *u = *(IUnknown **)p->data;
            if (u)
                u->lpVtbl->Release(u);
        }
        HeapFree(GetProcessHeap(), 0, p);
    }
    DDOBJ *dd = s->dd;
    HeapFree(GetProcessHeap(), 0, s);
    dd_maybe_free(dd);
}

/* free a surface and, if it is the root of a flip chain, the whole chain */
void surf_free_chain(SURFOBJ *s)
{
    if (s->chain_front == s) {
        SURFOBJ *n = s->chain_next;
        while (n) {
            SURFOBJ *next = n->chain_next;
            surf_destroy_one(n);
            n = next;
        }
    }
    surf_destroy_one(s);
}

HRESULT surf_create(DDOBJ *dd, const DDSURFACEDESC2 *d, SURFOBJ **out, int ver)
{
    DWORD caps = (d->dwFlags & DDSD_CAPS) ? d->ddsCaps.dwCaps : 0;
    DWORD caps2 = (d->dwFlags & DDSD_CAPS) ? d->ddsCaps.dwCaps2 : 0;
    *out = NULL;
    if (caps & (DDSCAPS_OVERLAY))
        return DDERR_NOOVERLAYHW;
    if ((caps & DDSCAPS_SYSTEMMEMORY) && (caps & DDSCAPS_VIDEOMEMORY))
        return DDERR_INVALIDCAPS;
    if (!(caps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_VIDEOMEMORY)))
        caps |= DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM;
    if (caps & DDSCAPS_VIDEOMEMORY)
        caps |= DDSCAPS_LOCALVIDMEM;
    int w, h, bpp;
    DDPIXELFORMAT pf;
    int nback = 0;
    BOOL primary = (caps & DDSCAPS_PRIMARYSURFACE) != 0;
    if ((caps & DDSCAPS_FLIP) || (d->dwFlags & DDSD_BACKBUFFERCOUNT)) {
        if (!(caps & DDSCAPS_FLIP) || !(caps & DDSCAPS_COMPLEX) || !(d->dwFlags & DDSD_BACKBUFFERCOUNT) ||
            d->dwBackBufferCount < 1 || d->dwBackBufferCount > 6)
            return DDERR_INVALIDCAPS;
        if (primary && !dd->exclusive)
            return DDERR_NOEXCLUSIVEMODE;
        nback = d->dwBackBufferCount;
    }
    DDLOCK();
    if (primary) {
        if (dd->primary) {
            DDUNLOCK();
            return DDERR_PRIMARYSURFACEALREADYEXISTS;
        }
        if (dd->mode_set) {
            w = dd->mode_w;
            h = dd->mode_h;
            bpp = dd->mode_bpp;
        } else {
            dd_screen_size(&w, &h);
            bpp = dd_desktop_bpp();
        }
        surf_pixelformat(bpp, &pf);
        caps |= DDSCAPS_VISIBLE | (nback ? DDSCAPS_FRONTBUFFER : 0);
        if (bpp == 8)
            caps |= DDSCAPS_PALETTE;
    } else {
        if (!(d->dwFlags & DDSD_WIDTH) || !(d->dwFlags & DDSD_HEIGHT) || !d->dwWidth || !d->dwHeight ||
            d->dwWidth > 8192 || d->dwHeight > 8192) {
            DDUNLOCK();
            return DDERR_INVALIDPARAMS;
        }
        w = d->dwWidth;
        h = d->dwHeight;
        if (caps & DDSCAPS_ZBUFFER) {
            int zb = (d->dwFlags & DDSD_ZBUFFERBITDEPTH) ? (int)d->dwMipMapCount /* dwZBufferBitDepth alias */ : 16;
            DDPIXELFORMAT z;
            memset(&z, 0, sizeof z);
            if (d->dwFlags & DDSD_PIXELFORMAT)
                z = d->ddpfPixelFormat;
            else {
                z.dwFlags = DDPF_ZBUFFER;
                z.dwZBufferBitDepth = zb;
            }
            z.dwFlags |= DDPF_ZBUFFER;
            if (!z.dwZBufferBitDepth)
                z.dwZBufferBitDepth = 16;
            pixelformat_from_desc(&z, &pf, &bpp);
        } else if (d->dwFlags & DDSD_PIXELFORMAT) {
            HRESULT hr = pixelformat_from_desc(&d->ddpfPixelFormat, &pf, &bpp);
            if (hr != DD_OK) {
                DDUNLOCK();
                return hr;
            }
        } else {
            /* no format given: the display mode's (a 256-colour desktop's is 8 bpp) */
            bpp = dd->mode_set ? dd->mode_bpp : dd_desktop_bpp();
            surf_pixelformat(bpp, &pf);
        }
        if (!(caps & (DDSCAPS_OFFSCREENPLAIN | DDSCAPS_TEXTURE | DDSCAPS_ZBUFFER | DDSCAPS_3DDEVICE)) && !nback)
            caps |= DDSCAPS_OFFSCREENPLAIN;
    }
    if (nback)
        caps |= DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_FRONTBUFFER;
    DWORD front_caps = caps;
    if (!primary && nback)
        front_caps |= DDSCAPS_FRONTBUFFER;
    SURFOBJ *s = surf_new(dd, w, h, bpp, &pf, front_caps, caps2);
    if (!s) {
        DDUNLOCK();
        return DDERR_OUTOFVIDEOMEMORY;
    }
    s->ref = 1;
    s->is_primary = primary;
    if (d->dwFlags & DDSD_CKSRCBLT) {
        s->ck_src = d->ddckCKSrcBlt;
        s->ckflags |= DDCKEY_SRCBLT;
    }
    if (d->dwFlags & DDSD_CKDESTBLT) {
        s->ck_dst = d->ddckCKDestBlt;
        s->ckflags |= DDCKEY_DESTBLT;
    }
    if (nback) {
        s->chain_front = s;
        SURFOBJ *prev = s;
        DWORD bcaps = (caps & ~(DDSCAPS_PRIMARYSURFACE | DDSCAPS_FRONTBUFFER | DDSCAPS_VISIBLE)) | DDSCAPS_FLIP |
                      DDSCAPS_COMPLEX;
        for (int i = 0; i < nback; i++) {
            SURFOBJ *b = surf_new(dd, w, h, bpp, &pf, bcaps | (i == 0 ? DDSCAPS_BACKBUFFER : 0), caps2);
            if (!b) {
                surf_free_chain(s);
                DDUNLOCK();
                return DDERR_OUTOFVIDEOMEMORY;
            }
            b->ref = 0;
            b->is_complex_child = TRUE;
            b->chain_front = s;
            b->ckflags = s->ckflags;
            b->ck_src = s->ck_src;
            b->ck_dst = s->ck_dst;
            prev->chain_next = b;
            prev = b;
        }
    }
    if (primary)
        dd->primary = s;
    DDUNLOCK();
    dd_log("CreateSurface %dx%dx%d caps %x back %d%s", w, h, bpp, (unsigned)front_caps, nback,
           primary ? " (primary)" : "");
    *out = s;
    return DD_OK;
}

/* ------------------------------------------------------------------ descriptions */
void surf_fill_desc(SURFOBJ *s, DDSURFACEDESC2 *d, DWORD size)
{
    DDSURFACEDESC2 t;
    memset(&t, 0, sizeof t);
    t.dwSize = size;
    t.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT;
    t.dwWidth = s->w;
    t.dwHeight = s->h;
    t.lPitch = s->b.pitch;
    t.ddpfPixelFormat = s->pf;
    if (s->chain_front == s) {
        int n = 0;
        for (SURFOBJ *b = s->chain_next; b; b = b->chain_next)
            n++;
        t.dwFlags |= DDSD_BACKBUFFERCOUNT;
        t.dwBackBufferCount = n;
    }
    if (s->ckflags & DDCKEY_SRCBLT) {
        t.dwFlags |= DDSD_CKSRCBLT;
        t.ddckCKSrcBlt = s->ck_src;
    }
    if (s->ckflags & DDCKEY_DESTBLT) {
        t.dwFlags |= DDSD_CKDESTBLT;
        t.ddckCKDestBlt = s->ck_dst;
    }
    if (s->is_primary && s->dd->mode_set) {
        t.dwFlags |= DDSD_REFRESHRATE;
        t.dwRefreshRate = s->dd->mode_refresh;
    }
    if (size >= sizeof(DDSURFACEDESC2)) {
        t.ddsCaps = s->caps;
        memcpy(d, &t, sizeof t);
    } else {
        memcpy(d, &t, sizeof(DDSURFACEDESC) - sizeof(DDSCAPS));
        ((DDSURFACEDESC *)d)->ddsCaps.dwCaps = s->caps.dwCaps;
    }
}

static BOOL desc_size_ok(const void *d)
{
    DWORD n = ((const DDSURFACEDESC *)d)->dwSize;
    return n == sizeof(DDSURFACEDESC) || n == sizeof(DDSURFACEDESC2);
}

/* the surface whose pixels are on screen */
static BOOL is_visible_front(SURFOBJ *s) { return s->dd && s->dd->primary == s; }

/* ------------------------------------------------------------------ IUnknown */
static HRESULT WINAPI s_QueryInterface(void *this, REFIID iid, void **out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!out)
        return E_POINTER;
    int v = -1;
    if (dd_guid_eq(iid, &dd_IID_IUnknown) || dd_guid_eq(iid, &dd_IID_IDirectDrawSurface))
        v = SV1;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDrawSurface2))
        v = SV2;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDrawSurface3))
        v = SV3;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDrawSurface4))
        v = SV4;
    else if (dd_guid_eq(iid, &dd_IID_IDirectDrawSurface7))
        v = SV7;
    if (v < 0) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&s->ref);
    *out = &s->f[v];
    return S_OK;
}

static ULONG WINAPI s_AddRef(void *this) { return InterlockedIncrement(&OBJ(SURFOBJ, this)->ref); }

static ULONG WINAPI s_Release(void *this)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    LONG r = InterlockedDecrement(&s->ref);
    if (r > 0)
        return r;
    if (r < 0)
        s->ref = 0;
    /* back buffers of a complex surface live as long as their front buffer */
    if (s->is_complex_child)
        return 0;
    DDLOCK();
    surf_free_chain(s);
    DDUNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ attachments */
static HRESULT WINAPI s_AddAttachedSurface(void *this, void *other)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!other)
        return DDERR_INVALIDPARAMS;
    SURFOBJ *a = OBJ(SURFOBJ, other);
    if (a == s || a->dd != s->dd)
        return DDERR_CANNOTATTACHSURFACE;
    DDLOCK();
    for (int i = 0; i < s->nattached; i++)
        if (s->attached[i] == a) {
            DDUNLOCK();
            return DDERR_SURFACEALREADYATTACHED;
        }
    if (s->nattached >= 8) {
        DDUNLOCK();
        return DDERR_CANNOTATTACHSURFACE;
    }
    s->attached[s->nattached++] = a;
    InterlockedIncrement(&a->ref);
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI s_DeleteAttachedSurface(void *this, DWORD flags, void *other)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    DDLOCK();
    for (int i = 0; i < s->nattached; i++)
        if (!other || s->attached[i] == OBJ(SURFOBJ, other)) {
            SURFOBJ *a = s->attached[i];
            s->attached[i] = s->attached[--s->nattached];
            DDUNLOCK();
            s_Release(&a->f[SV1]);
            return DD_OK;
        }
    DDUNLOCK();
    return DDERR_SURFACENOTATTACHED;
}

/* the surfaces attached to s: the next buffer of its flip chain (the last
 * back buffer leads back to the front) and explicitly attached ones */
static int attached_list(SURFOBJ *s, SURFOBJ **out)
{
    int n = 0;
    if (s->chain_front) {
        if (s->chain_next)
            out[n++] = s->chain_next;
        else if (s != s->chain_front)
            out[n++] = s->chain_front;
    }
    for (int i = 0; i < s->nattached; i++)
        out[n++] = s->attached[i];
    return n;
}

static HRESULT WINAPI s_GetAttachedSurface(void *this, DDSCAPS2 *caps, void **out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!caps || !out)
        return DDERR_INVALIDPARAMS;
    *out = NULL;
    DWORD want = caps->dwCaps & ~(DDSCAPS_VIDEOMEMORY | DDSCAPS_SYSTEMMEMORY | DDSCAPS_LOCALVIDMEM);
    SURFOBJ *list[16];
    DDLOCK();
    int n = attached_list(s, list);
    SURFOBJ *found = NULL;
    for (int i = 0; i < n && !found; i++)
        if ((list[i]->caps.dwCaps & want) == want)
            found = list[i];
    if (found)
        InterlockedIncrement(&found->ref);
    DDUNLOCK();
    if (!found)
        return DDERR_NOTFOUND;
    *out = &found->f[VER(this)];
    return DD_OK;
}

typedef HRESULT(WINAPI *ENUMSURFCB)(void *surf, void *desc, void *ctx);

static HRESULT WINAPI s_EnumAttachedSurfaces(void *this, void *ctx, ENUMSURFCB cb)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!cb)
        return DDERR_INVALIDPARAMS;
    SURFOBJ *list[16];
    DDLOCK();
    int n = attached_list(s, list);
    /* the chain link back to the front is not enumerated */
    if (s->chain_front && !s->chain_next && n && list[0] == s->chain_front) {
        memmove(list, list + 1, (n - 1) * sizeof list[0]);
        n--;
    }
    for (int i = 0; i < n; i++)
        InterlockedIncrement(&list[i]->ref);
    DDUNLOCK();
    DWORD size = VER(this) >= SV4 ? sizeof(DDSURFACEDESC2) : sizeof(DDSURFACEDESC);
    for (int i = 0; i < n; i++) {
        DDSURFACEDESC2 d;
        surf_fill_desc(list[i], &d, size);
        if (cb(&list[i]->f[VER(this)], &d, ctx) == DDENUMRET_CANCEL)
            break;
    }
    return DD_OK;
}

/* ------------------------------------------------------------------ blits */
static HRESULT WINAPI s_Blt(void *this, RECT *dr, void *src, RECT *sr, DWORD flags, DDBLTFX *fx)
{
    return blt_do(OBJ(SURFOBJ, this), dr, src ? OBJ(SURFOBJ, src) : NULL, sr, flags, fx);
}

static HRESULT WINAPI s_BltBatch(void *this, DDBLTBATCH *b, DWORD n, DWORD flags)
{
    if (!b && n)
        return DDERR_INVALIDPARAMS;
    for (DWORD i = 0; i < n; i++) {
        HRESULT hr = s_Blt(this, b[i].lprDest, b[i].lpDDSSrc, b[i].lprSrc, b[i].dwFlags, b[i].lpDDBltFx);
        if (hr != DD_OK)
            return hr;
    }
    return DD_OK;
}

static HRESULT WINAPI s_BltFast(void *this, DWORD x, DWORD y, void *src, RECT *sr, DWORD trans)
{
    if (!src)
        return DDERR_INVALIDPARAMS;
    return blt_fast(OBJ(SURFOBJ, this), x, y, OBJ(SURFOBJ, src), sr, trans);
}

static HRESULT WINAPI s_AddOverlayDirtyRect(void *this, RECT *r) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI s_EnumOverlayZOrders(void *this, DWORD f, void *ctx, void *cb) { return DDERR_NOTAOVERLAYSURFACE; }

/* ------------------------------------------------------------------ flipping */
static void buf_swap(SURFOBJ *a, SURFOBJ *b)
{
    BUF t = a->b;
    a->b = b->b;
    b->b = t;
    a->pal_serial = b->pal_serial = 0;
    a->unique++;
    b->unique++;
}

static HRESULT WINAPI s_Flip(void *this, void *target, DWORD flags)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (s->chain_front != s || !s->chain_next)
        return DDERR_NOTFLIPPABLE;
    if (s->lost)
        return DDERR_SURFACELOST;
    DDLOCK();
    for (SURFOBJ *b = s; b; b = b->chain_next)
        if (b->lock_count || b->dc_out) {
            DDUNLOCK();
            return DDERR_SURFACEBUSY;
        }
    if (target) {
        SURFOBJ *t = OBJ(SURFOBJ, target);
        SURFOBJ *b = s->chain_next;
        while (b && b != t)
            b = b->chain_next;
        if (!b) {
            DDUNLOCK();
            return DDERR_INVALIDPARAMS;
        }
        buf_swap(s, t);
    } else {
        /* front takes back1's buffer, back1 back2's ... the last back the old front's */
        for (SURFOBJ *b = s; b->chain_next; b = b->chain_next)
            buf_swap(b, b->chain_next);
    }
    DDUNLOCK();
    if (!(flags & DDFLIP_NOVSYNC) && s->dd->exclusive)
        dd_vblank_wait();
    if (is_visible_front(s))
        present_all(s->dd);
    return DD_OK;
}

static HRESULT WINAPI s_GetBltStatus(void *this, DWORD flags) { return DD_OK; }

static HRESULT WINAPI s_GetFlipStatus(void *this, DWORD flags)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!s->chain_front)
        return DDERR_INVALIDSURFACETYPE;
    return DD_OK;
}

/* ------------------------------------------------------------------ properties */
static HRESULT WINAPI s_GetCaps(void *this, DDSCAPS2 *caps)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!caps)
        return DDERR_INVALIDPARAMS;
    if (VER(this) >= SV4)
        *caps = s->caps;
    else
        ((DDSCAPS *)caps)->dwCaps = s->caps.dwCaps;
    return DD_OK;
}

static HRESULT WINAPI s_GetClipper(void *this, void **out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (!s->clip) {
        *out = NULL;
        return DDERR_NOCLIPPERATTACHED;
    }
    clip_addref(s->clip);
    *out = &s->clip->f;
    return DD_OK;
}

static HRESULT WINAPI s_SetClipper(void *this, void *clip)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    CLIPOBJ *c = clip ? OBJ(CLIPOBJ, clip) : NULL;
    DDLOCK();
    if (c)
        clip_addref(c);
    if (s->clip)
        clip_release(s->clip);
    s->clip = c;
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI s_GetColorKey(void *this, DWORD flags, DDCOLORKEY *key)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!key)
        return DDERR_INVALIDPARAMS;
    if (flags & DDCKEY_SRCBLT) {
        if (!(s->ckflags & DDCKEY_SRCBLT))
            return DDERR_NOCOLORKEY;
        *key = s->ck_src;
        return DD_OK;
    }
    if (flags & DDCKEY_DESTBLT) {
        if (!(s->ckflags & DDCKEY_DESTBLT))
            return DDERR_NOCOLORKEY;
        *key = s->ck_dst;
        return DD_OK;
    }
    if (flags & (DDCKEY_SRCOVERLAY | DDCKEY_DESTOVERLAY))
        return DDERR_NOCOLORKEY;
    return DDERR_INVALIDPARAMS;
}

static HRESULT WINAPI s_SetColorKey(void *this, DWORD flags, DDCOLORKEY *key)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    DWORD which = flags & (DDCKEY_SRCBLT | DDCKEY_DESTBLT | DDCKEY_SRCOVERLAY | DDCKEY_DESTOVERLAY);
    if (!which)
        return DDERR_INVALIDPARAMS;
    if (which & (DDCKEY_SRCOVERLAY | DDCKEY_DESTOVERLAY))
        return DDERR_NOOVERLAYHW;
    DDCOLORKEY k;
    if (key) {
        k = *key;
        if (!(flags & DDCKEY_COLORSPACE))
            k.dwColorSpaceHighValue = k.dwColorSpaceLowValue;
        if (k.dwColorSpaceHighValue < k.dwColorSpaceLowValue)
            k.dwColorSpaceHighValue = k.dwColorSpaceLowValue;
    }
    if (which & DDCKEY_SRCBLT) {
        if (key) {
            s->ck_src = k;
            s->ckflags |= DDCKEY_SRCBLT;
        } else
            s->ckflags &= ~DDCKEY_SRCBLT;
    }
    if (which & DDCKEY_DESTBLT) {
        if (key) {
            s->ck_dst = k;
            s->ckflags |= DDCKEY_DESTBLT;
        } else
            s->ckflags &= ~DDCKEY_DESTBLT;
    }
    return DD_OK;
}

static HRESULT WINAPI s_GetPalette(void *this, void **out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    PALOBJ *p = s->pal;
    if (!p && s->chain_front && s->chain_front != s)
        p = s->chain_front->pal;
    if (!p) {
        *out = NULL;
        return DDERR_NOPALETTEATTACHED;
    }
    pal_addref(p);
    *out = &p->f;
    return DD_OK;
}

static HRESULT WINAPI s_SetPalette(void *this, void *pal)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (s->bpp != 8)
        return DDERR_NOTPALETTIZED;
    if (s->lost)
        return DDERR_SURFACELOST;
    PALOBJ *p = pal ? OBJ(PALOBJ, pal) : NULL;
    DDLOCK();
    if (p)
        pal_addref(p);
    if (s->pal)
        pal_release(s->pal);
    s->pal = p;
    s->pal_serial = 0;
    DDUNLOCK();
    if (is_visible_front(s))
        present_all(s->dd);
    return DD_OK;
}

static HRESULT WINAPI s_GetPixelFormat(void *this, DDPIXELFORMAT *pf)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!pf)
        return DDERR_INVALIDPARAMS;
    *pf = s->pf;
    return DD_OK;
}

static HRESULT WINAPI s_GetSurfaceDesc(void *this, void *desc)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!desc || !desc_size_ok(desc))
        return DDERR_INVALIDPARAMS;
    surf_fill_desc(s, desc, ((DDSURFACEDESC *)desc)->dwSize);
    return DD_OK;
}

static HRESULT WINAPI s_Initialize(void *this, void *dd, void *desc) { return DDERR_ALREADYINITIALIZED; }

static HRESULT WINAPI s_IsLost(void *this)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    return s->lost ? DDERR_SURFACELOST : DD_OK;
}

static HRESULT WINAPI s_Restore(void *this)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!s->lost)
        return DD_OK;
    DDOBJ *dd = s->dd;
    if (dd->suspended)
        return DDERR_WRONGMODE;     /* not until the application is active again */
    DDLOCK();
    SURFOBJ *root = s->chain_front ? s->chain_front : s;
    if (root->is_primary) {
        int w, h, bpp;
        if (dd->mode_set) {
            w = dd->mode_w;
            h = dd->mode_h;
            bpp = dd->mode_bpp;
        } else {
            dd_screen_size(&w, &h);
            bpp = dd_desktop_bpp();
        }
        /* the primary follows the display mode */
        for (SURFOBJ *b = root; b; b = b->chain_next) {
            if (b->w != w || b->h != h || b->bpp != bpp) {
                BUF nb;
                int ow = b->w, oh = b->h, ob = b->bpp;
                DDPIXELFORMAT opf = b->pf;
                b->w = w;
                b->h = h;
                b->bpp = bpp;
                surf_pixelformat(bpp, &b->pf);
                if (buf_alloc(b, &nb) != DD_OK) {
                    b->w = ow;
                    b->h = oh;
                    b->bpp = ob;
                    b->pf = opf;
                    DDUNLOCK();
                    return DDERR_OUTOFMEMORY;
                }
                buf_free(&b->b);
                b->b = nb;
                b->pal_serial = 0;
            }
            b->lost = FALSE;
            b->mode_seq = dd->mode_seq;
        }
    }
    s->lost = FALSE;
    s->mode_seq = dd->mode_seq;
    DDUNLOCK();
    return DD_OK;
}

/* ------------------------------------------------------------------ lock / DC */
static HRESULT WINAPI s_Lock(void *this, RECT *r, void *desc, DWORD flags, HANDLE ev)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!desc || !desc_size_ok(desc))
        return DDERR_INVALIDPARAMS;
    if (s->lost)
        return DDERR_SURFACELOST;
    RECT lr = { 0, 0, s->w, s->h };
    if (r) {
        if (r->left < 0 || r->top < 0 || r->right > s->w || r->bottom > s->h || r->left >= r->right ||
            r->top >= r->bottom)
            return DDERR_INVALIDPARAMS;
        lr = *r;
    }
    DDLOCK();
    if (s->lock_count == 0 && is_visible_front(s))
        present_pull(s, &lr);   /* a windowed primary: what the screen shows now */
    if (s->lock_count == 0) {
        s->lock_rect = lr;
    } else
        rect_union(&s->lock_rect, &lr);
    if (!(flags & DDLOCK_READONLY))
        s->lock_whole = TRUE;
    s->lock_count++;
    DWORD size = ((DDSURFACEDESC *)desc)->dwSize;
    surf_fill_desc(s, desc, size);
    ((DDSURFACEDESC2 *)desc)->dwFlags |= DDSD_LPSURFACE;
    ((DDSURFACEDESC2 *)desc)->lpSurface = s->b.bits + lr.top * s->b.pitch + lr.left * ((s->bpp + 7) / 8);
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI s_Unlock(void *this, void *p)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    DDLOCK();
    if (!s->lock_count) {
        DDUNLOCK();
        return DDERR_NOTLOCKED;
    }
    RECT r = s->lock_rect;
    BOOL written = s->lock_whole;
    if (--s->lock_count == 0)
        s->lock_whole = FALSE;
    s->unique++;
    DDUNLOCK();
    if (written && is_visible_front(s))
        present_mark(s, &r, TRUE);
    return DD_OK;
}

/* an 8 bit surface draws with its palette, or the primary's if it has none */
static void sync_colour_table(SURFOBJ *s)
{
    if (s->bpp != 8)
        return;
    PALOBJ *p = s->pal;
    if (!p && s->chain_front)
        p = s->chain_front->pal;
    if (!p && s->dd->primary)
        p = s->dd->primary->pal;
    DWORD serial = p ? p->serial | 0x80000000u : 1;
    if (s->pal_serial == serial)
        return;
    s->pal_serial = serial;
    PALETTEENTRY e[256];
    if (p)
        memcpy(e, p->e, sizeof e);
    else
        dd_default_palette(e);
    RGBQUAD q[256];
    for (int i = 0; i < 256; i++) {
        q[i].rgbRed = e[i].peRed;
        q[i].rgbGreen = e[i].peGreen;
        q[i].rgbBlue = e[i].peBlue;
        q[i].rgbReserved = 0;
    }
    SetDIBColorTable(s->b.dc, 0, 256, q);
}

static HRESULT WINAPI s_GetDC(void *this, HDC *out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    if (s->lost)
        return DDERR_SURFACELOST;
    DDLOCK();
    if (s->dc_out) {
        DDUNLOCK();
        return DDERR_DCALREADYCREATED;
    }
    if (is_visible_front(s))
        present_pull(s, NULL);
    if (!s->b.dc) {
        s->b.dc = CreateCompatibleDC(NULL);
        if (!s->b.dc) {
            DDUNLOCK();
            return DDERR_CANTCREATEDC;
        }
        s->b.olddib = SelectObject(s->b.dc, s->b.dib);
        s->pal_serial = 0;
    }
    sync_colour_table(s);
    s->dc_out = TRUE;
    *out = s->b.dc;
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI s_ReleaseDC(void *this, HDC dc)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    DDLOCK();
    if (!s->dc_out || dc != s->b.dc) {
        DDUNLOCK();
        return DDERR_INVALIDPARAMS;
    }
    s->dc_out = FALSE;
    s->unique++;
    DDUNLOCK();
    GdiFlush();
    if (is_visible_front(s))
        present_all(s->dd);
    return DD_OK;
}

/* ------------------------------------------------------------------ overlays (no overlay hardware) */
static HRESULT WINAPI s_GetOverlayPosition(void *this, LONG *x, LONG *y) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI s_SetOverlayPosition(void *this, LONG x, LONG y) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI s_UpdateOverlay(void *this, RECT *sr, void *dst, RECT *dr, DWORD f, void *fx)
{
    return DDERR_UNSUPPORTED;
}
static HRESULT WINAPI s_UpdateOverlayDisplay(void *this, DWORD f) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI s_UpdateOverlayZOrder(void *this, DWORD f, void *ref) { return DDERR_NOTAOVERLAYSURFACE; }

/* ------------------------------------------------------------------ Surface2/3 */
static HRESULT WINAPI s_GetDDInterface(void *this, void **out)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!out)
        return DDERR_INVALIDPARAMS;
    DDOBJ *dd = s->dd;
    FACE *f = VER(this) == SV7 ? &dd->f7 : VER(this) == SV4 ? &dd->f4 : &dd->f1;
    InterlockedIncrement(&dd->ref);
    *out = f;
    return DD_OK;
}

static HRESULT WINAPI s_PageLock(void *this, DWORD f) { return DD_OK; }
static HRESULT WINAPI s_PageUnlock(void *this, DWORD f) { return DD_OK; }

static HRESULT WINAPI s_SetSurfaceDesc(void *this, void *desc, DWORD flags)
{
    /* applications handing their own memory to a surface: not supported
     * (the pixels must stay in a DIB section for GetDC) */
    return DDERR_UNSUPPORTED;
}

/* ------------------------------------------------------------------ Surface4 */
static HRESULT WINAPI s_SetPrivateData(void *this, REFGUID tag, void *data, DWORD size, DWORD flags)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!tag || (!data && size))
        return DDERR_INVALIDPARAMS;
    if ((flags & DDSPD_IUNKNOWNPOINTER) && size != sizeof(IUnknown *))
        return DDERR_INVALIDPARAMS;
    PRIVDATA *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *p + size);
    if (!p)
        return DDERR_OUTOFMEMORY;
    p->tag = *tag;
    p->size = size;
    p->flags = flags;
    memcpy(p->data, data, size);
    if (flags & DDSPD_IUNKNOWNPOINTER) {
        IUnknown *u = *(IUnknown **)data;
        if (u)
            u->lpVtbl->AddRef(u);
    }
    DDLOCK();
    for (PRIVDATA **pp = &s->priv; *pp; pp = &(*pp)->next)
        if (dd_guid_eq(&(*pp)->tag, tag)) {
            PRIVDATA *o = *pp;
            *pp = o->next;
            if (o->flags & DDSPD_IUNKNOWNPOINTER) {
                IUnknown *u = *(IUnknown **)o->data;
                if (u)
                    u->lpVtbl->Release(u);
            }
            HeapFree(GetProcessHeap(), 0, o);
            break;
        }
    p->next = s->priv;
    s->priv = p;
    DDUNLOCK();
    return DD_OK;
}

static HRESULT WINAPI s_GetPrivateData(void *this, REFGUID tag, void *data, DWORD *size)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    if (!tag || !size)
        return DDERR_INVALIDPARAMS;
    for (PRIVDATA *p = s->priv; p; p = p->next)
        if (dd_guid_eq(&p->tag, tag)) {
            if (!data || *size < p->size) {
                *size = p->size;
                return DDERR_MOREDATA;
            }
            memcpy(data, p->data, p->size);
            *size = p->size;
            return DD_OK;
        }
    return DDERR_NOTFOUND;
}

static HRESULT WINAPI s_FreePrivateData(void *this, REFGUID tag)
{
    SURFOBJ *s = OBJ(SURFOBJ, this);
    for (PRIVDATA **pp = &s->priv; *pp; pp = &(*pp)->next)
        if (dd_guid_eq(&(*pp)->tag, tag)) {
            PRIVDATA *o = *pp;
            *pp = o->next;
            if (o->flags & DDSPD_IUNKNOWNPOINTER) {
                IUnknown *u = *(IUnknown **)o->data;
                if (u)
                    u->lpVtbl->Release(u);
            }
            HeapFree(GetProcessHeap(), 0, o);
            return DD_OK;
        }
    return DDERR_NOTFOUND;
}

static HRESULT WINAPI s_GetUniquenessValue(void *this, DWORD *v)
{
    if (!v)
        return DDERR_INVALIDPARAMS;
    *v = OBJ(SURFOBJ, this)->unique;
    return DD_OK;
}

static HRESULT WINAPI s_ChangeUniquenessValue(void *this)
{
    OBJ(SURFOBJ, this)->unique++;
    return DD_OK;
}

/* ------------------------------------------------------------------ Surface7 */
static HRESULT WINAPI s_SetPriority(void *this, DWORD p)
{
    OBJ(SURFOBJ, this)->priority = p;
    return DD_OK;
}
static HRESULT WINAPI s_GetPriority(void *this, DWORD *p)
{
    if (!p)
        return DDERR_INVALIDPARAMS;
    *p = OBJ(SURFOBJ, this)->priority;
    return DD_OK;
}
static HRESULT WINAPI s_SetLOD(void *this, DWORD l)
{
    OBJ(SURFOBJ, this)->lod = l;
    return DD_OK;
}
static HRESULT WINAPI s_GetLOD(void *this, DWORD *l)
{
    if (!l)
        return DDERR_INVALIDPARAMS;
    *l = OBJ(SURFOBJ, this)->lod;
    return DD_OK;
}

/* one slot order for every version: earlier interfaces are prefixes of IDirectDrawSurface7 */
void *surf_vtbl[] = {
    (void *)s_QueryInterface, (void *)s_AddRef, (void *)s_Release, (void *)s_AddAttachedSurface,
    (void *)s_AddOverlayDirtyRect, (void *)s_Blt, (void *)s_BltBatch, (void *)s_BltFast,
    (void *)s_DeleteAttachedSurface, (void *)s_EnumAttachedSurfaces, (void *)s_EnumOverlayZOrders, (void *)s_Flip,
    (void *)s_GetAttachedSurface, (void *)s_GetBltStatus, (void *)s_GetCaps, (void *)s_GetClipper,
    (void *)s_GetColorKey, (void *)s_GetDC, (void *)s_GetFlipStatus, (void *)s_GetOverlayPosition,
    (void *)s_GetPalette, (void *)s_GetPixelFormat, (void *)s_GetSurfaceDesc, (void *)s_Initialize,
    (void *)s_IsLost, (void *)s_Lock, (void *)s_ReleaseDC, (void *)s_Restore, (void *)s_SetClipper,
    (void *)s_SetColorKey, (void *)s_SetOverlayPosition, (void *)s_SetPalette, (void *)s_Unlock,
    (void *)s_UpdateOverlay, (void *)s_UpdateOverlayDisplay, (void *)s_UpdateOverlayZOrder,
    /* IDirectDrawSurface2 */
    (void *)s_GetDDInterface, (void *)s_PageLock, (void *)s_PageUnlock,
    /* IDirectDrawSurface3 */
    (void *)s_SetSurfaceDesc,
    /* IDirectDrawSurface4 */
    (void *)s_SetPrivateData, (void *)s_GetPrivateData, (void *)s_FreePrivateData, (void *)s_GetUniquenessValue,
    (void *)s_ChangeUniquenessValue,
    /* IDirectDrawSurface7 */
    (void *)s_SetPriority, (void *)s_GetPriority, (void *)s_SetLOD, (void *)s_GetLOD,
};
