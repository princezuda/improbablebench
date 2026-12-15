/* Palettes and the 256-colour display mode.
 *
 * The hardware framebuffer is always 32 bpp, but ChangeDisplaySettings to 8
 * bits per pixel makes the screen a real palette device: GDI's screen surface
 * becomes a plane of one-byte indices into a 256-entry system palette, and
 * every change to the plane is pushed through the palette into the
 * framebuffer (palette_flush). Changing the system palette re-pushes the
 * whole plane, so palette animation and realisation work exactly as on a
 * VGA: pixels keep their indices and change colour.
 *
 * The system palette has the 20 static colours at 0-9 and 246-255 (all but
 * black and white freed by SetSystemPaletteUse(SYSPAL_NOSTATIC)). A
 * palette realised in the foreground takes the free entries in the order of
 * its own entries (so a logical palette laid out like the system palette is
 * an identity palette); PC_NOCOLLAPSE entries always get their own entry,
 * PC_RESERVED ones too, which nothing else may match and AnimatePalette may
 * change; PC_EXPLICIT entries name a system index. Background palettes map
 * onto what is there and take what is left. Each logical palette remembers
 * its map, which PALETTEINDEX colours, DIB_PAL_COLORS colour tables and
 * DIB_RGB_COLORS blits through a DC with that palette selected go by.
 * Colours not drawn through a palette are matched against the whole system
 * palette. Bitmaps compatible with the screen are 8 bpp too and hold system
 * palette indices (SURF.devpal), so they change colour with the palette as
 * device-dependent bitmaps do.
 *
 * In true-colour modes palettes are plain colour tables (RealizePalette
 * maps nothing) and GetSystemPaletteEntries reports a colour cube. */
#include "gdi.h"
#include "dispinfo.h"

extern HPALETTE default_palette;
SYSPAL *syspal;

static const u32 static20[20] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080,
                                  0xC0C0C0, 0xC0DCC0, 0xA6CAF0, 0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000,
                                  0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };

static BOOL(WINAPI *pal_is_fg)(HWND);          /* USER: is this window's top-level window the active one? */
static void(WINAPI *pal_notify)(HWND);         /* USER: broadcast WM_PALETTECHANGED */

void WINAPI InfSetPaletteCallbacks(BOOL(WINAPI *is_fg)(HWND), void(WINAPI *notify)(HWND))
{
    pal_is_fg = is_fg;
    pal_notify = notify;
}

static inline u32 pe_rgb(const PALETTEENTRY *e) { return ((u32)e->peRed << 16) | (e->peGreen << 8) | e->peBlue; }
static inline void set_pe(PALETTEENTRY *e, u32 c, BYTE f)
{
    e->peRed = (BYTE)(c >> 16);
    e->peGreen = (BYTE)(c >> 8);
    e->peBlue = (BYTE)c;
    e->peFlags = f;
}

static inline int dist(u32 a, u32 b)
{
    int dr = (int)((a >> 16) & 255) - (int)((b >> 16) & 255), dg = (int)((a >> 8) & 255) - (int)((b >> 8) & 255),
        db = (int)(a & 255) - (int)(b & 255);
    return dr * dr * 3 + dg * dg * 4 + db * db * 2;
}

static BOOL static_slot(int i)
{
    if (syspal->use == SYSPAL_NOSTATIC)
        return i == 0 || i == 255;
    return i < 10 || i >= 246;
}

static void load_statics(void)
{
    for (int i = 0; i < 20; i++) {
        int k = i < 10 ? i : 236 + i;
        set_pe(&syspal->e[k], static20[i], 0);
        syspal->owner[k] = 1;
        syspal->resv[k] = 0;
    }
}

void palette_init(void)
{
    syspal = InfSharedZalloc(sizeof *syspal);
    syspal->use = SYSPAL_STATIC;
    load_statics();
    /* the free entries start as a colour cube and a grey ramp, so a desktop
     * nobody realised a palette for still has colours to match */
    for (int i = 0; i < 236; i++) {
        u32 c;
        if (i < 216)
            c = ((i / 36) * 51 << 16) | (((i / 6) % 6) * 51 << 8) | ((i % 6) * 51);
        else {
            int v = 8 + (i - 216) * 12;
            c = (v << 16) | (v << 8) | v;
        }
        set_pe(&syspal->e[10 + i], c, 0);
    }
    for (int i = 0; i < 256; i++)
        syspal->lut[i] = pe_rgb(&syspal->e[i]);
    syspal->gen = syspal->match_gen = 1;
}

/* ------------------------------------------------------------------ colour matching */
static void hash_build(void)
{
    memset(syspal->hash, 0, sizeof syspal->hash);
    for (int i = 0; i < 256; i++) {
        if (syspal->resv[i])
            continue;
        u32 c = syspal->lut[i];
        u32 h = ((c * 2654435761u) >> 22) & 1023;
        while (syspal->hash[h] && syspal->hash_key[h] != c)
            h = (h + 1) & 1023;
        if (!syspal->hash[h]) {         /* the lowest index of a colour wins */
            syspal->hash[h] = (u16)(i + 1);
            syspal->hash_key[h] = c;
        }
    }
    syspal->hash_gen = syspal->match_gen;
}

static int nearest_sys(u32 c)
{
    int best = 0, bd = 0x7FFFFFFF;
    for (int i = 0; i < 256; i++) {
        if (syspal->resv[i])
            continue;
        int d = dist(syspal->lut[i], c);
        if (d < bd) {
            bd = d;
            best = i;
            if (!d)
                break;
        }
    }
    return best;
}

u8 pal_rgb_to_index(u32 c)
{
    c &= 0xFFFFFF;
    if (syspal->hash_gen != syspal->match_gen)
        hash_build();
    u32 h = ((c * 2654435761u) >> 22) & 1023;
    while (syspal->hash[h]) {
        if (syspal->hash_key[h] == c)
            return (u8)(syspal->hash[h] - 1);
        h = (h + 1) & 1023;
    }
    /* not in the palette: the nearest entry to its 5:5:5 bucket, cached per palette generation */
    u32 q = ((c >> 9) & 0x7C00) | ((c >> 6) & 0x3E0) | ((c >> 3) & 0x1F);
    u16 tag = (u16)((syspal->match_gen % 255) + 1);
    u16 v = syspal->inv[q];
    if ((v >> 8) != tag) {
        u32 centre = ((q >> 10) << 19) | (((q >> 5) & 31) << 11) | ((q & 31) << 3) | 0x040404;
        v = (u16)(nearest_sys(centre) | (tag << 8));
        syspal->inv[q] = v;
    }
    return (u8)(v & 0xFF);
}

static PALETTE_OBJ *dc_pal(DC *dc)
{
    GOBJ *o = dc ? gdi_get(dc->palette, GT_PALETTE) : NULL;
    return o ? o->u.pal : NULL;
}

/* the logical entry nearest a colour (an exact match first, entry `prefer` before others) */
static int nearest_logical(PALETTE_OBJ *p, u32 c, int prefer)
{
    if (prefer >= 0 && prefer < p->n && pe_rgb(&p->e[prefer]) == c)
        return prefer;
    int best = 0, bd = 0x7FFFFFFF;
    for (int i = 0; i < p->n; i++) {
        int d = dist(pe_rgb(&p->e[i]), c);
        if (d < bd) {
            bd = d;
            best = i;
            if (!d)
                break;
        }
    }
    return best;
}

static u8 logical_to_sys(PALETTE_OBJ *p, int i)
{
    if (p->mapped)
        return p->map[i];
    return pal_rgb_to_index(pe_rgb(&p->e[i]));
}

u8 pal_color_to_index(DC *dc, COLORREF c)
{
    PALETTE_OBJ *p = dc_pal(dc);
    if ((c >> 24) == 1) {                       /* PALETTEINDEX */
        int i = c & 0xFFFF;
        return p && i < p->n ? logical_to_sys(p, i) : 0;
    }
    if ((c >> 24) == 2 && p && dc->palette != default_palette && p->n)     /* PALETTERGB */
        return logical_to_sys(p, nearest_logical(p, c & 0xFFFFFF, -1));
    u32 rgb = ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
    return pal_rgb_to_index(rgb);
}

const RGBQUAD *surf_palette(const SURF *s)
{
    return s->devpal && screen_surface && screen_surface->devpal ? screen_surface->pal : s->pal;
}

void pal_xlat(DC *ddc, SURF *src, u8 *lut)
{
    int n = 1 << (src->bpp <= 8 ? src->bpp : 8);
    PALETTE_OBJ *p = dc_pal(ddc);
    BOOL logical = p && ddc->palette != default_palette && p->n && p->mapped;
    for (int i = 0; i < n; i++) {
        if (src->devpal) {
            lut[i] = (u8)i;
            continue;
        }
        if (src->xmap) {
            lut[i] = src->xmap[i];
            continue;
        }
        if (src->bpp == 1 && src->ncolors < 2) {
            lut[i] = ddc ? pal_color_to_index(ddc, i ? ddc->bk : ddc->text) : pal_rgb_to_index(i ? 0xFFFFFF : 0);
            continue;
        }
        const RGBQUAD *q = &src->pal[i < src->ncolors ? i : 0];
        u32 c = ((u32)q->rgbRed << 16) | (q->rgbGreen << 8) | q->rgbBlue;
        if (logical)
            lut[i] = p->map[nearest_logical(p, c, i)];
        else if (syspal->lut[i] == c && !syspal->resv[i])
            lut[i] = (u8)i;                     /* already laid out like the system palette */
        else
            lut[i] = pal_rgb_to_index(c);
    }
}

/* ------------------------------------------------------------------ the screen plane */
BOOL palette_screen_setup(SURF *s, int w, int h)
{
    if (!syspal || !syspal->on)
        return FALSE;
    if (!syspal->plane || syspal->plane_w != w || syspal->plane_h != h) {
        u8 *p = InfSharedZalloc(w * h + 16);
        if (!p)
            return FALSE;
        if (syspal->plane)
            InfSharedFree(syspal->plane);
        syspal->plane = p;
        syspal->plane_w = w;
        syspal->plane_h = h;
    }
    s->w = w;
    s->h = h;
    s->bpp = 8;
    s->stride = w;
    s->bits = syspal->plane;
    s->ncolors = 256;
    for (int i = 0; i < 256; i++) {
        s->pal[i].rgbRed = syspal->e[i].peRed;
        s->pal[i].rgbGreen = syspal->e[i].peGreen;
        s->pal[i].rgbBlue = syspal->e[i].peBlue;
        s->pal[i].rgbReserved = 0;
    }
    s->devpal = TRUE;
    return TRUE;
}

void palette_flush(int l, int t, int r, int b)
{
    if (!syspal->on || !syspal->plane || !disp_info)
        return;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > syspal->plane_w) r = syspal->plane_w;
    if (b > syspal->plane_h) b = syspal->plane_h;
    if (r > (int)disp_info->width) r = disp_info->width;
    if (b > (int)disp_info->height) b = disp_info->height;
    u32 *fb = (u32 *)SHADOW_VA;
    const u32 *lut = syspal->lut;
    for (int y = t; y < b; y++) {
        const u8 *src = syspal->plane + y * syspal->plane_w;
        u32 *dst = fb + y * disp_info->stride;
        for (int x = l; x < r; x++)
            dst[x] = lut[src[x]];
    }
}

/* the system palette changed: new colours everywhere */
static void syspal_changed(BOOL matchable)
{
    syspal->gen++;
    if (matchable)
        syspal->match_gen++;
    for (int i = 0; i < 256; i++)
        syspal->lut[i] = pe_rgb(&syspal->e[i]);
    if (syspal->on && screen_surface && screen_surface->devpal) {
        for (int i = 0; i < 256; i++) {
            screen_surface->pal[i].rgbRed = syspal->e[i].peRed;
            screen_surface->pal[i].rgbGreen = syspal->e[i].peGreen;
            screen_surface->pal[i].rgbBlue = syspal->e[i].peBlue;
        }
        surf_mark_dirty(screen_surface, 0, 0, screen_surface->w, screen_surface->h);
    }
}

void WINAPI InfScreenRefresh(void)
{
    LOCK();
    if (syspal->on && screen_surface && screen_surface->devpal)
        surf_mark_dirty(screen_surface, 0, 0, screen_surface->w, screen_surface->h);
    UNLOCK();
}

/* USER: switch the display between 256 colours and true colour (then InfDisplayChanged) */
void WINAPI InfSetScreenDepth(int bpp)
{
    LOCK();
    syspal->on = bpp == 8;
    UNLOCK();
}

int WINAPI InfScreenDepth(void) { return syspal && syspal->on ? 8 : 32; }

/* DirectDraw: a palette set on the primary surface of a windowed application
 * becomes the hardware palette (the static colours stay unless all 256 are
 * asked for) */
void WINAPI InfSetSystemPaletteEntries(int start, int n, const PALETTEENTRY *e, BOOL all256)
{
    LOCK();
    BOOL ch = FALSE;
    for (int i = 0; i < n && start + i < 256; i++) {
        int k = start + i;
        if (!all256 && static_slot(k))
            continue;
        u32 c = pe_rgb(&e[i]);
        if (pe_rgb(&syspal->e[k]) != c || syspal->resv[k]) {
            set_pe(&syspal->e[k], c, 0);
            syspal->resv[k] = 0;
            ch = TRUE;
        }
        if (syspal->owner[k] != 1)
            syspal->owner[k] = 0xFFFF;
    }
    if (ch)
        syspal_changed(TRUE);
    UNLOCK();
}

/* ------------------------------------------------------------------ realising */
static int me_of(HPALETTE h) { return H2I(h) + 2; }

static u8 resv_before[256];     /* the reserved flags before a foreground realisation freed the entries */

static int take_slot(PALETTE_OBJ *p, int i, int me, int *next, int *changed)
{
    int lo = syspal->use == SYSPAL_NOSTATIC ? 1 : 10, hi = syspal->use == SYSPAL_NOSTATIC ? 254 : 245;
    while (*next <= hi && syspal->owner[*next])
        (*next)++;
    if (*next > hi)
        return -1;
    (void)lo;
    int s = (*next)++;
    u32 c = pe_rgb(&p->e[i]);
    BYTE resv = (p->e[i].peFlags & PC_RESERVED) ? 1 : 0;
    if (pe_rgb(&syspal->e[s]) != c || resv_before[s] != resv)
        (*changed)++;
    set_pe(&syspal->e[s], c, 0);
    syspal->owner[s] = (u16)me;
    syspal->resv[s] = resv;
    return s;
}

/* exact colour among the entries in use (static, or already taken), not
 * reserved by another palette */
static int exact_in_use(u32 c, int me)
{
    for (int k = 0; k < 256; k++)
        if (syspal->owner[k] && (!syspal->resv[k] || syspal->owner[k] == me) && pe_rgb(&syspal->e[k]) == c)
            return k;
    return -1;
}

static UINT realize(PALETTE_OBJ *p, int me, BOOL fg, BOOL allocate)
{
    int lo = syspal->use == SYSPAL_NOSTATIC ? 1 : 10;
    int changed = 0, next = lo;
    memcpy(resv_before, syspal->resv, sizeof resv_before);
    if (fg) {
        /* the foreground palette gets every free entry, in its own order */
        for (int k = 0; k < 256; k++)
            if (!static_slot(k)) {
                syspal->owner[k] = 0;
                syspal->resv[k] = 0;
            }
    }
    for (int i = 0; i < p->n; i++) {
        PALETTEENTRY *e = &p->e[i];
        u32 c = pe_rgb(e);
        if (e->peFlags & PC_EXPLICIT) {
            p->map[i] = (u8)(e->peRed | (e->peGreen << 8));
            continue;
        }
        if (!(e->peFlags & (PC_NOCOLLAPSE | PC_RESERVED)) || !allocate) {
            int k = exact_in_use(c, allocate ? -1 : me);
            if (k >= 0) {
                p->map[i] = (u8)k;
                continue;
            }
        }
        int s = allocate ? take_slot(p, i, me, &next, &changed) : -1;
        p->map[i] = (u8)(s >= 0 ? s : nearest_sys(c));
    }
    p->mapped = TRUE;
    return (UINT)changed;
}

/* ------------------------------------------------------------------ the API */
HPALETTE WINAPI CreatePalette(const LOGPALETTE *lp)
{
    if (!lp)
        return NULL;
    LOCK();
    HPALETTE h = gdi_alloc(GT_PALETTE);
    if (h) {
        PALETTE_OBJ *p = InfSharedZalloc(sizeof *p);
        p->n = lp->palNumEntries > 256 ? 256 : lp->palNumEntries;
        memcpy(p->e, lp->palPalEntry, p->n * sizeof(PALETTEENTRY));
        gdi_objects[H2I(h)].u.pal = p;
    }
    UNLOCK();
    return h;
}

HPALETTE WINAPI CreateHalftonePalette(HDC h)
{
    LOGPALETTE *lp = HeapAlloc(GetProcessHeap(), 0, sizeof(LOGPALETTE) + 256 * sizeof(PALETTEENTRY));
    lp->palVersion = 0x300;
    lp->palNumEntries = 216;
    for (int i = 0; i < 216; i++) {
        lp->palPalEntry[i].peRed = (i / 36) * 51;
        lp->palPalEntry[i].peGreen = ((i / 6) % 6) * 51;
        lp->palPalEntry[i].peBlue = (i % 6) * 51;
        lp->palPalEntry[i].peFlags = 0;
    }
    HPALETTE p = CreatePalette(lp);
    HeapFree(GetProcessHeap(), 0, lp);
    return p;
}

HPALETTE WINAPI SelectPalette(HDC hdc, HPALETTE pal, BOOL bg)
{
    LOCK();
    DC *dc = dc_get(hdc);
    HPALETTE old = NULL;
    if (dc && gdi_get(pal, GT_PALETTE)) {
        old = dc->palette;
        dc->palette = pal;
        dc->pal_bg = bg;
    }
    UNLOCK();
    return old;
}

UINT WINAPI RealizePalette(HDC h)
{
    LOCK();
    DC *dc = dc_get(h);
    GOBJ *o = dc ? gdi_get(dc->palette, GT_PALETTE) : NULL;
    if (!o) {
        UNLOCK();
        return GDI_ERROR;
    }
    if (!syspal->on || dc->palette == default_palette) {
        UNLOCK();
        return 0;
    }
    PALETTE_OBJ *p = o->u.pal;
    BOOL screen = dc->surf && dc->surf->is_screen;
    HWND who = dc->hwnd;
    UINT changed;
    if (!screen) {
        /* a memory DC only maps, and a palette already realised on the screen keeps its map */
        changed = p->mapped ? 0 : realize(p, me_of(dc->palette), FALSE, FALSE);
    } else {
        BOOL fg = !dc->pal_bg && (!pal_is_fg || pal_is_fg(who));
        changed = realize(p, me_of(dc->palette), fg, TRUE);
    }
    if (changed)
        syspal_changed(TRUE);
    UNLOCK();
    if (changed && screen && pal_notify)
        pal_notify(who);
    return changed;
}

BOOL WINAPI UnrealizeObject(HGDIOBJ h)
{
    LOCK();
    GOBJ *o = gdi_get(h, -1);
    if (o && o->type == GT_PALETTE)
        o->u.pal->mapped = FALSE;
    UNLOCK();
    return o != NULL;
}

UINT WINAPI GetPaletteEntries(HPALETTE h, UINT start, UINT n, LPPALETTEENTRY out)
{
    LOCK();
    GOBJ *o = gdi_get(h, GT_PALETTE);
    UINT r = 0;
    if (o) {
        PALETTE_OBJ *p = o->u.pal;
        if (!out)
            r = p->n;
        else {
            for (UINT i = 0; i < n && start + i < (UINT)p->n; i++, r++)
                out[i] = p->e[start + i];
        }
    }
    UNLOCK();
    return r;
}

UINT WINAPI SetPaletteEntries(HPALETTE h, UINT start, UINT n, const PALETTEENTRY *in)
{
    LOCK();
    GOBJ *o = gdi_get(h, GT_PALETTE);
    UINT r = 0;
    if (o && in) {
        PALETTE_OBJ *p = o->u.pal;
        for (UINT i = 0; i < n && start + i < 256; i++, r++) {
            p->e[start + i] = in[i];
            if ((int)(start + i) >= p->n)
                p->n = start + i + 1;
        }
    }
    UNLOCK();
    return r;
}

/* PC_RESERVED entries of a realised palette change the hardware palette at
 * once: everything drawn with them changes colour, nothing is redrawn */
BOOL WINAPI AnimatePalette(HPALETTE h, UINT start, UINT n, const PALETTEENTRY *in)
{
    LOCK();
    GOBJ *o = gdi_get(h, GT_PALETTE);
    if (!o || !in) {
        UNLOCK();
        return FALSE;
    }
    PALETTE_OBJ *p = o->u.pal;
    int me = me_of(h);
    BOOL ch = FALSE;
    for (UINT i = 0; i < n && start + i < (UINT)p->n; i++) {
        PALETTEENTRY *e = &p->e[start + i];
        if (!(e->peFlags & PC_RESERVED))
            continue;
        e->peRed = in[i].peRed;
        e->peGreen = in[i].peGreen;
        e->peBlue = in[i].peBlue;
        if (syspal->on && p->mapped) {
            int s = p->map[start + i];
            if (syspal->owner[s] == me && syspal->resv[s] && pe_rgb(&syspal->e[s]) != pe_rgb(e)) {
                set_pe(&syspal->e[s], pe_rgb(e), 0);
                ch = TRUE;
            }
        }
    }
    if (ch)
        syspal_changed(FALSE);          /* reserved entries are matched by nobody */
    UNLOCK();
    return TRUE;
}

BOOL WINAPI ResizePalette(HPALETTE h, UINT n)
{
    LOCK();
    GOBJ *o = gdi_get(h, GT_PALETTE);
    if (o) {
        PALETTE_OBJ *p = o->u.pal;
        n = n > 256 ? 256 : n;
        for (UINT i = p->n; i < n; i++)
            memset(&p->e[i], 0, sizeof p->e[i]);
        p->n = n;
        p->mapped = FALSE;
    }
    UNLOCK();
    return o != NULL;
}

UINT WINAPI GetNearestPaletteIndex(HPALETTE h, COLORREF c)
{
    LOCK();
    GOBJ *o = gdi_get(h, GT_PALETTE);
    UINT r = CLR_INVALID;
    if (o && o->u.pal->n) {
        u32 rgb = ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
        r = nearest_logical(o->u.pal, rgb, -1);
    }
    UNLOCK();
    return r;
}

COLORREF WINAPI GetNearestColor(HDC h, COLORREF c)
{
    LOCK();
    DC *dc = dc_get(h);
    COLORREF r = c & 0xFFFFFF;
    if (dc && dc->surf && dc->surf->devpal && dc->surf->bpp == 8) {
        /* an exact search, not the drawing code's cached 5:5:5 estimate */
        u32 rgb = ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
        u32 v = syspal->lut[(c >> 24) ? pal_color_to_index(dc, c) : (u8)nearest_sys(rgb)];
        r = RGB(v >> 16, (v >> 8) & 255, v & 255);
    } else if ((c >> 24) == 1) {
        PALETTE_OBJ *p = dc_pal(dc);
        int i = c & 0xFFFF;
        r = p && i < p->n ? RGB(p->e[i].peRed, p->e[i].peGreen, p->e[i].peBlue) : 0;
    }
    UNLOCK();
    return r;
}

UINT WINAPI GetSystemPaletteEntries(HDC h, UINT start, UINT n, LPPALETTEENTRY out)
{
    if (!out)
        return 256;
    LOCK();
    for (UINT i = 0; i < n && start + i < 256; i++) {
        UINT k = start + i;
        if (syspal->on) {
            out[i] = syspal->e[k];
            out[i].peFlags = 0;
            continue;
        }
        out[i].peRed = (k / 36) * 51 % 256;
        out[i].peGreen = ((k / 6) % 6) * 51;
        out[i].peBlue = (k % 6) * 51;
        out[i].peFlags = 0;
    }
    UNLOCK();
    return n;
}

UINT WINAPI GetSystemPaletteUse(HDC h) { return syspal->use; }

UINT WINAPI SetSystemPaletteUse(HDC h, UINT u)
{
    if (u != SYSPAL_STATIC && u != SYSPAL_NOSTATIC && u != 3 /* SYSPAL_NOSTATIC256 */)
        return SYSPAL_ERROR;
    if (u == 3)
        u = SYSPAL_NOSTATIC;
    LOCK();
    if (!syspal->on) {
        UNLOCK();
        return SYSPAL_STATIC;
    }
    UINT old = syspal->use;
    if (old != u) {
        syspal->use = u;
        if (u == SYSPAL_NOSTATIC) {
            /* the static colours stay until a palette is realised over them */
            for (int k = 1; k < 255; k++)
                if (syspal->owner[k] == 1)
                    syspal->owner[k] = 0;
        } else {
            load_statics();
            syspal_changed(TRUE);
        }
    }
    UNLOCK();
    return old;
}

BOOL WINAPI UpdateColors(HDC h) { return TRUE; }
int WINAPI GetColorAdjustment(HDC h, LPCOLORADJUSTMENT c) { return 0; }
BOOL WINAPI SetColorAdjustment(HDC h, const COLORADJUSTMENT *c) { return TRUE; }
