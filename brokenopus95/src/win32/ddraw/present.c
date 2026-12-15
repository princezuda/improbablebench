/* Presenting the primary surface. The screen is always 32 bpp: 8 bit
 * surfaces go through their palette, 16/24 bit ones through their masks.
 *
 * Exclusive full-screen mode writes the converted image straight into the
 * shared 32 bpp shadow framebuffer (scaled and centred for emulated low
 * resolutions) and marks the compositor's dirty tiles; the application owns
 * the whole screen there. Windowed mode draws through a DC of the window
 * (SetDIBitsToDevice), so the window manager's visible region clips it and
 * overlapping windows are never painted over.
 *
 * Flip, Unlock, ReleaseDC, palette changes and WaitForVerticalBlank present
 * at once; plain blits to the primary accumulate dirty rectangles that a
 * 5 ms timer thread presents.
 *
 * A windowed primary stands for the screen, but it is a copy of it: only
 * what the application wrote is presented (a list of rectangles, not their
 * bounding box, which would show parts of the copy nobody wrote), and
 * before the application reads or writes it through Lock or GetDC the copy
 * of its window's client area is refreshed from the screen, so pixels it
 * does not touch keep what the window shows. */
#include "dd.h"
#include "dispinfo.h"

static DDOBJ *dd_list;
static HANDLE timer_thread;
static struct dispinfo *disp;

/* ------------------------------------------------------------------ registry of DirectDraw objects */
void present_register(DDOBJ *dd)
{
    DDLOCK();
    dd->next_present = dd_list;
    dd_list = dd;
    DDUNLOCK();
}

void dd_detach(DDOBJ *dd);

/* process exit: every DirectDraw object gives up the screen */
void present_detach_all(void)
{
    for (;;) {
        DDLOCK();
        DDOBJ *dd = dd_list;
        DDUNLOCK();
        if (!dd)
            break;
        dd_detach(dd);          /* removes it from the list */
    }
}

void present_forget(DDOBJ *dd)
{
    DDLOCK();
    for (DDOBJ **pp = &dd_list; *pp; pp = &(*pp)->next_present)
        if (*pp == dd) {
            *pp = dd->next_present;
            break;
        }
    dd->dirty_any = FALSE;
    DDUNLOCK();
}

/* ------------------------------------------------------------------ pixel conversion */
static int mask_shift(u32 m)
{
    int s = 0;
    if (!m)
        return 0;
    while (!(m & 1)) {
        m >>= 1;
        s++;
    }
    return s;
}

static int mask_bits(u32 m)
{
    int b = 0;
    m >>= mask_shift(m);
    while (m & 1) {
        m >>= 1;
        b++;
    }
    return b;
}

static u32 channel8(u32 v, u32 mask)
{
    if (!mask)
        return 0;
    int sh = mask_shift(mask), bits = mask_bits(mask);
    u32 c = (v & mask) >> sh;
    if (bits >= 8)
        return c >> (bits - 8);
    /* replicate the high bits into the low ones: full range 0..255 */
    u32 r = c << (8 - bits);
    for (int k = bits; k < 8; k += bits)
        r |= c << (8 - bits) >> k;
    return r & 0xFF;
}

static u32 masked_to_rgb(u32 v, const DDPIXELFORMAT *pf)
{
    return channel8(v, pf->dwRBitMask) << 16 | channel8(v, pf->dwGBitMask) << 8 | channel8(v, pf->dwBBitMask);
}

static u32 *lut16;
static u32 lut16_masks[3];

const u32 *convert_lut(SURFOBJ *s, u32 *lut256)
{
    if (s->bpp == 8) {
        PALOBJ *p = s->pal;
        if (!p && s->chain_front)
            p = s->chain_front->pal;
        PALETTEENTRY def[256];
        const PALETTEENTRY *e = p ? p->e : def;
        if (!p) {
            extern void dd_default_palette(PALETTEENTRY * e);
            dd_default_palette(def);
        }
        for (int i = 0; i < 256; i++)
            lut256[i] = (e[i].peRed << 16) | (e[i].peGreen << 8) | e[i].peBlue;
        return lut256;
    }
    if (s->bpp == 16) {
        u32 m[3] = { s->pf.dwRBitMask, s->pf.dwGBitMask, s->pf.dwBBitMask };
        if (!lut16)
            lut16 = HeapAlloc(GetProcessHeap(), 0, 65536 * sizeof(u32));
        if (!lut16)
            return NULL;
        if (memcmp(m, lut16_masks, sizeof m)) {
            for (u32 v = 0; v < 65536; v++)
                lut16[v] = masked_to_rgb(v, &s->pf);
            memcpy(lut16_masks, m, sizeof m);
        }
        return lut16;
    }
    return NULL;
}

void convert_row32(SURFOBJ *s, const BYTE *src, u32 *dst, int n, const u32 *lut)
{
    switch (s->bpp) {
    case 8:
        for (int i = 0; i < n; i++)
            dst[i] = lut[src[i]];
        break;
    case 16: {
        const u16 *p = (const u16 *)src;
        if (lut) {
            for (int i = 0; i < n; i++)
                dst[i] = lut[p[i]];
        } else {
            for (int i = 0; i < n; i++)
                dst[i] = masked_to_rgb(p[i], &s->pf);
        }
        break;
    }
    case 24:
        if (s->pf.dwRBitMask == 0xFF0000 || !s->pf.dwRBitMask) {
            for (int i = 0; i < n; i++)
                dst[i] = src[i * 3] | (src[i * 3 + 1] << 8) | (src[i * 3 + 2] << 16);
        } else {
            for (int i = 0; i < n; i++)
                dst[i] = masked_to_rgb(src[i * 3] | (src[i * 3 + 1] << 8) | (src[i * 3 + 2] << 16), &s->pf);
        }
        break;
    default: {
        const u32 *p = (const u32 *)src;
        if (s->pf.dwRBitMask == 0xFF0000 && s->pf.dwGBitMask == 0xFF00 && s->pf.dwBBitMask == 0xFF) {
            for (int i = 0; i < n; i++)
                dst[i] = p[i] & 0xFFFFFF;
        } else {
            for (int i = 0; i < n; i++)
                dst[i] = masked_to_rgb(p[i], &s->pf);
        }
        break;
    }
    }
}

/* ------------------------------------------------------------------ targets */
static BOOL app_in_foreground(DDOBJ *dd)
{
    HWND fg = GetForegroundWindow();
    if (!fg)
        return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static struct dispinfo *display(void)
{
    if (!disp) {
        u32 r = SYSCALL0(SYS_DISPLAY_INFO);
        if (r && !SYSERR(r))
            disp = (struct dispinfo *)r;
    }
    return disp;
}

static u32 line_buf[2048];

/* exclusive mode: straight into the shadow framebuffer */
static void present_exclusive(DDOBJ *dd, SURFOBJ *f, const RECT *r)
{
    struct dispinfo *in = display();
    if (!in || in->magic != 0x44495350)
        return;
    if (!app_in_foreground(dd))
        return;
    int k = 1, ox = 0, oy = 0;
    if (dd->mode_set) {
        k = dd->scale;
        ox = dd->off_x;
        oy = dd->off_y;
    }
    int sw = in->width, sh = in->height, stride = in->stride;
    if (ox + f->w * k > sw || oy + f->h * k > sh)
        return;                         /* the screen is not (yet) in our mode */
    u32 lut256[256];
    const u32 *lut = convert_lut(f, lut256);
    int B = (f->bpp + 7) / 8;
    int w = rect_w(r);
    if (w > 2048)
        return;
    u32 *shadow = (u32 *)SHADOW_VA;
    for (int y = r->top; y < r->bottom; y++) {
        convert_row32(f, f->b.bits + y * f->b.pitch + r->left * B, line_buf, w, lut);
        u32 *d0 = shadow + (oy + y * k) * stride + ox + r->left * k;
        if (k == 1) {
            memcpy(d0, line_buf, w * 4);
            continue;
        }
        for (int i = 0; i < w; i++)
            for (int kx = 0; kx < k; kx++)
                d0[i * k + kx] = line_buf[i];
        for (int ky = 1; ky < k; ky++)
            memcpy(d0 + ky * stride, d0, w * k * 4);
    }
    int l = ox + r->left * k, t = oy + r->top * k, rr = ox + r->right * k, b = oy + r->bottom * k;
    for (int ty = t >> TILE_SHIFT; ty <= (b - 1) >> TILE_SHIFT; ty++)
        for (int tx = l >> TILE_SHIFT; tx <= (rr - 1) >> TILE_SHIFT; tx++)
            in->dirty[ty * in->tiles_x + tx] = 1;
    in->dirty_any = 1;
}

static u32 *stage;
static int stage_px;

void WINAPI InfSetSystemPaletteEntries(int start, int n, const PALETTEENTRY *e, BOOL all256);

/* A windowed 8 bit primary on the 256-colour desktop: the primary's palette
 * is the hardware palette while the application is in front (all 256
 * entries with DDPCAPS_ALLOW256, else the static colours stay), and the
 * pixels go to the screen as indices through an 8 bit DIB whose colour
 * table is that palette: identity, no colour matching. */
static PALOBJ *synced_pal;
static DWORD synced_serial;

static void present_windowed8(DDOBJ *dd, SURFOBJ *f, HWND h, const RECT *rr, const RECT *cs)
{
    PALOBJ *p = f->pal;
    PALETTEENTRY def[256];
    const PALETTEENTRY *e = p ? p->e : def;
    if (!p)
        dd_default_palette(def);
    if (p && app_in_foreground(dd) && (synced_pal != p || synced_serial != p->serial)) {
        InfSetSystemPaletteEntries(0, 256, p->e, (p->caps & DDPCAPS_ALLOW256) != 0);
        synced_pal = p;
        synced_serial = p->serial;
    }
    int w = rect_w(rr), hh = rect_h(rr), rb = (w + 3) & ~3;
    if (rb * hh > stage_px * 4) {
        u32 *n = stage ? HeapReAlloc(GetProcessHeap(), 0, stage, rb * hh) : HeapAlloc(GetProcessHeap(), 0, rb * hh);
        if (!n)
            return;
        stage = n;
        stage_px = (rb * hh + 3) / 4;
    }
    BYTE *st = (BYTE *)stage;
    for (int y = 0; y < hh; y++)
        memcpy(st + y * rb, f->b.bits + (rr->top + y) * f->b.pitch + rr->left, w);
    struct { BITMAPINFOHEADER h; RGBQUAD c[256]; } bi;
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof bi.h;
    bi.h.biWidth = w;
    bi.h.biHeight = -hh;
    bi.h.biPlanes = 1;
    bi.h.biBitCount = 8;
    bi.h.biClrUsed = 256;
    for (int i = 0; i < 256; i++) {
        bi.c[i].rgbRed = e[i].peRed;
        bi.c[i].rgbGreen = e[i].peGreen;
        bi.c[i].rgbBlue = e[i].peBlue;
    }
    HDC dc = GetDC(h);
    if (!dc)
        return;
    SetDIBitsToDevice(dc, rr->left - cs->left, rr->top - cs->top, w, hh, 0, 0, 0, hh, st, (BITMAPINFO *)&bi,
                      DIB_RGB_COLORS);
    ReleaseDC(h, dc);
}

/* windowed mode: through the window's DC, which clips to its visible region */
static void present_windowed(DDOBJ *dd, SURFOBJ *f, const RECT *r)
{
    HWND h = (f->clip && f->clip->hwnd) ? f->clip->hwnd : dd->hwnd;
    RECT cs = { 0, 0, f->w, f->h };
    RECT rr;
    if (h) {
        if (!IsWindow(h) || !IsWindowVisible(h) || IsIconic(h))
            return;
        POINT o = { 0, 0 };
        GetClientRect(h, &cs);
        ClientToScreen(h, &o);
        OffsetRect(&cs, o.x, o.y);
    }
    if (!rect_clip(&rr, r, &cs))
        return;
    int w = rect_w(&rr), hh = rect_h(&rr);
    if (f->bpp == 8 && dd_desktop_bpp() == 8) {
        present_windowed8(dd, f, h, &rr, &cs);
        return;
    }
    if (w * hh > stage_px) {
        u32 *n = stage ? HeapReAlloc(GetProcessHeap(), 0, stage, w * hh * 4) : HeapAlloc(GetProcessHeap(), 0, w * hh * 4);
        if (!n)
            return;
        stage = n;
        stage_px = w * hh;
    }
    u32 lut256[256];
    const u32 *lut = convert_lut(f, lut256);
    int B = (f->bpp + 7) / 8;
    for (int y = 0; y < hh; y++)
        convert_row32(f, f->b.bits + (rr.top + y) * f->b.pitch + rr.left * B, stage + y * w, w, lut);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -hh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(h);
    if (!dc)
        return;
    SetDIBitsToDevice(dc, rr.left - cs.left, rr.top - cs.top, w, hh, 0, 0, 0, hh, stage, &bi, DIB_RGB_COLORS);
    ReleaseDC(h, dc);
}

/* a windowed primary is about to be read or written by the application
 * (Lock, GetDC): refresh the part of the copy under its window's client
 * area from the screen. Only for formats GDI converts both ways (16 bpp and
 * up); an 8 bit primary is the application's own palette image. */
void present_pull(SURFOBJ *f, const RECT *r)
{
    DDOBJ *dd = f->dd;
    if (!dd || dd->primary != f || dd->exclusive || f->bpp < 16 || f->lost || !f->b.dib || f->dc_out ||
        f->lock_count)
        return;
    HWND h = (f->clip && f->clip->hwnd) ? f->clip->hwnd : dd->hwnd;
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h))
        return;
    RECT cs, rr, whole = { 0, 0, f->w, f->h };
    POINT o = { 0, 0 };
    GetClientRect(h, &cs);
    ClientToScreen(h, &o);
    OffsetRect(&cs, o.x, o.y);
    RECT want = r ? *r : whole;
    if (!rect_clip(&rr, &want, &cs) || !rect_clip(&rr, &rr, &whole))
        return;
    if (!f->b.dc) {
        f->b.dc = CreateCompatibleDC(NULL);
        if (!f->b.dc)
            return;
        f->b.olddib = SelectObject(f->b.dc, f->b.dib);
        f->pal_serial = 0;
    }
    HDC scr = GetDC(NULL);
    if (scr) {
        BitBlt(f->b.dc, rr.left, rr.top, rect_w(&rr), rect_h(&rr), scr, rr.left, rr.top, SRCCOPY);
        ReleaseDC(NULL, scr);
    }
}

/* called with the DirectDraw lock held */
static void do_present(DDOBJ *dd, RECT r)
{
    SURFOBJ *f = dd->primary;
    if (!f || f->lost || !f->b.bits || dd->dead || dd->suspended)
        return;
    RECT whole = { 0, 0, f->w, f->h };
    if (!rect_clip(&r, &r, &whole))
        return;
    if (dd->exclusive)
        present_exclusive(dd, f, &r);
    else
        present_windowed(dd, f, &r);
}

/* ------------------------------------------------------------------ dirty rectangles */
static int rect_area(const RECT *r) { return (r->right - r->left) * (r->bottom - r->top); }

/* called with the DirectDraw lock held */
static void dirty_add(DDOBJ *dd, const RECT *r)
{
    if (r->left >= r->right || r->top >= r->bottom)
        return;
    for (int i = 0; i < dd->ndirty; i++) {
        RECT *d = &dd->dirty[i];
        if (r->left >= d->left && r->top >= d->top && r->right <= d->right && r->bottom <= d->bottom)
            return;     /* already covered */
    }
    int n = sizeof dd->dirty / sizeof dd->dirty[0];
    if (dd->ndirty < n) {
        dd->dirty[dd->ndirty++] = *r;
        return;
    }
    /* full: grow the rectangle that grows least */
    int best = 0, cost = 0x7FFFFFFF;
    for (int i = 0; i < n; i++) {
        RECT u = dd->dirty[i];
        rect_union(&u, r);
        int c = rect_area(&u) - rect_area(&dd->dirty[i]);
        if (c < cost) {
            cost = c;
            best = i;
        }
    }
    rect_union(&dd->dirty[best], r);
}

/* called with the DirectDraw lock held */
static void present_dirty(DDOBJ *dd)
{
    RECT d[8];
    int n = dd->ndirty;
    memcpy(d, dd->dirty, n * sizeof *d);
    dd->ndirty = 0;
    dd->dirty_any = FALSE;
    for (int i = 0; i < n; i++)
        do_present(dd, d[i]);
}

/* ------------------------------------------------------------------ scheduling */
static DWORD WINAPI timer_main(LPVOID p)
{
    for (;;) {
        Sleep(5);
        DDLOCK();
        for (DDOBJ *dd = dd_list; dd; dd = dd->next_present)
            if (dd->dirty_any)
                present_dirty(dd);
        DDUNLOCK();
    }
    return 0;
}

void present_mark(SURFOBJ *s, const RECT *r, BOOL now)
{
    DDOBJ *dd = s->dd;
    DDLOCK();
    if (dd->primary != s) {
        DDUNLOCK();
        return;
    }
    if (!dd->dirty_any) {
        dd->ndirty = 0;
        dd->dirty_any = TRUE;
        dd->dirty_since = GetTickCount();
    }
    dirty_add(dd, r);
    if (now) {
        present_dirty(dd);
    } else if (!timer_thread) {
        timer_thread = CreateThread(NULL, 0, timer_main, NULL, 0, NULL);
    }
    DDUNLOCK();
}

void present_now(DDOBJ *dd)
{
    DDLOCK();
    if (dd->dirty_any)
        present_dirty(dd);
    DDUNLOCK();
}

void present_all(DDOBJ *dd)
{
    DDLOCK();
    if (dd->primary) {
        RECT r = { 0, 0, dd->primary->w, dd->primary->h };
        dd->dirty_any = FALSE;
        do_present(dd, r);
    }
    DDUNLOCK();
}

void present_palette_changed(PALOBJ *p)
{
    DDLOCK();
    for (DDOBJ *dd = dd_list; dd; dd = dd->next_present)
        if (dd->primary && dd->primary->pal == p) {
            RECT r = { 0, 0, dd->primary->w, dd->primary->h };
            dd->dirty_any = FALSE;
            do_present(dd, r);
        }
    DDUNLOCK();
}

/* ------------------------------------------------------------------ vertical blank simulation */
#define LINES_TOTAL 525
#define LINES_VISIBLE 480

static void vb_clock(u64 *now, u64 *period)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    u64 freq = f.QuadPart ? (u64)f.QuadPart : 1000;
    *now = (u64)c.QuadPart;
    *period = freq / 60;
    if (!*period)
        *period = 1;
}

BOOL dd_in_vblank(DWORD *scanline)
{
    u64 now, period;
    vb_clock(&now, &period);
    u64 phase = now % period;
    DWORD line = (DWORD)(phase * LINES_TOTAL / period);
    *scanline = line;
    return line >= LINES_VISIBLE;
}

/* sleep until the next simulated vertical blank begins */
void dd_vblank_wait(void)
{
    u64 now, period;
    vb_clock(&now, &period);
    u64 vis = period * LINES_VISIBLE / LINES_TOTAL;
    u64 frame = now / period, phase = now % period;
    u64 target = frame * period + vis;
    if (phase >= vis)
        target += period;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    u64 freq = f.QuadPart ? (u64)f.QuadPart : 1000;
    for (int guard = 0; guard < 100; guard++) {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        u64 t = (u64)c.QuadPart;
        if (t >= target)
            break;
        DWORD ms = (DWORD)((target - t) * 1000 / freq);
        Sleep(ms > 1 ? ms - 1 : 0);
        if (!ms)
            Sleep(1);
    }
}
