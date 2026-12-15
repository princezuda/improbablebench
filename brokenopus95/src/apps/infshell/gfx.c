/* Off-screen canvases and the drawing the shell needs beyond plain GDI:
 * Win95 3-D edges, text with the ∞ mark (UTF-8 E2 88 9E in our strings is
 * drawn as an anti-aliased lemniscate), gradients, alpha blending, vertical
 * text and image loading (INFIMG.DLL when present, our own BMP reader when
 * not). */
#include "shell.h"

static double fsq(double x)
{
    double r;
    __asm__("fsqrt" : "=t"(r) : "0"(x));
    return r;
}

BOOL cv_ensure(CANVAS *c, int w, int h)
{
    if (w < 1)
        w = 1;
    if (h < 1)
        h = 1;
    if (c->bmp && c->w == w && c->h == h)
        return TRUE;
    cv_free(c);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    c->dc = CreateCompatibleDC(NULL);
    c->bmp = CreateDIBSection(c->dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!c->bmp || !bits) {
        if (c->dc)
            DeleteDC(c->dc);
        memset(c, 0, sizeof *c);
        slog("canvas %dx%d: out of memory", w, h);
        return FALSE;
    }
    c->old = SelectObject(c->dc, c->bmp);
    c->px = bits;
    c->w = w;
    c->h = h;
    SetBkMode(c->dc, TRANSPARENT);
    SelectObject(c->dc, g_font);
    return TRUE;
}

void cv_free(CANVAS *c)
{
    if (c->dc) {
        SelectObject(c->dc, c->old);
        DeleteDC(c->dc);
    }
    if (c->bmp)
        DeleteObject(c->bmp);
    memset(c, 0, sizeof *c);
}

COLORREF sysc(int idx) { return GetSysColor(idx); }

COLORREF mix(COLORREF a, COLORREF b, int t)
{
    int r = (GetRValue(a) * (256 - t) + GetRValue(b) * t) >> 8;
    int g = (GetGValue(a) * (256 - t) + GetGValue(b) * t) >> 8;
    int bl = (GetBValue(a) * (256 - t) + GetBValue(b) * t) >> 8;
    return RGB(r, g, bl);
}

void fill(HDC dc, const RECT *r, COLORREF c)
{
    COLORREF o = SetBkColor(dc, c);
    ExtTextOutA(dc, 0, 0, ETO_OPAQUE, r, NULL, 0, NULL);
    SetBkColor(dc, o);
}

void fillr(HDC dc, int x, int y, int w, int h, COLORREF c)
{
    RECT r = { x, y, x + w, y + h };
    fill(dc, &r, c);
}

void hline(HDC dc, int x0, int x1, int y, COLORREF c) { fillr(dc, x0, y, x1 - x0, 1, c); }
void vline(HDC dc, int x, int y0, int y1, COLORREF c) { fillr(dc, x, y0, 1, y1 - y0, c); }

static void edge4(HDC dc, const RECT *r, COLORREF tl_out, COLORREF tl_in, COLORREF br_out, COLORREF br_in)
{
    int l = r->left, t = r->top, rr = r->right - 1, b = r->bottom - 1;
    hline(dc, l, rr, t, tl_out);
    vline(dc, l, t, b, tl_out);
    hline(dc, l, rr + 1, b, br_out);
    vline(dc, rr, t, b + 1, br_out);
    hline(dc, l + 1, rr - 1, t + 1, tl_in);
    vline(dc, l + 1, t + 1, b - 1, tl_in);
    hline(dc, l + 1, rr, b - 1, br_in);
    vline(dc, rr - 1, t + 1, b, br_in);
}

void edge_raised(HDC dc, const RECT *r)
{
    edge4(dc, r, sysc(COLOR_3DHILIGHT), sysc(COLOR_3DLIGHT), sysc(COLOR_3DDKSHADOW), sysc(COLOR_3DSHADOW));
}
void edge_pressed(HDC dc, const RECT *r)
{
    edge4(dc, r, sysc(COLOR_3DDKSHADOW), sysc(COLOR_3DSHADOW), sysc(COLOR_3DHILIGHT), sysc(COLOR_3DLIGHT));
}
void edge_sunken(HDC dc, const RECT *r)
{
    edge4(dc, r, sysc(COLOR_3DSHADOW), sysc(COLOR_3DDKSHADOW), sysc(COLOR_3DHILIGHT), sysc(COLOR_3DLIGHT));
}
void edge_thin_sunken(HDC dc, const RECT *r)
{
    hline(dc, r->left, r->right - 1, r->top, sysc(COLOR_3DSHADOW));
    vline(dc, r->left, r->top, r->bottom - 1, sysc(COLOR_3DSHADOW));
    hline(dc, r->left, r->right, r->bottom - 1, sysc(COLOR_3DHILIGHT));
    vline(dc, r->right - 1, r->top, r->bottom, sysc(COLOR_3DHILIGHT));
}
void edge_thin_raised(HDC dc, const RECT *r)
{
    hline(dc, r->left, r->right - 1, r->top, sysc(COLOR_3DHILIGHT));
    vline(dc, r->left, r->top, r->bottom - 1, sysc(COLOR_3DHILIGHT));
    hline(dc, r->left, r->right, r->bottom - 1, sysc(COLOR_3DSHADOW));
    vline(dc, r->right - 1, r->top, r->bottom, sysc(COLOR_3DSHADOW));
}

void focus_rect(HDC dc, const RECT *r)
{
    for (int x = r->left; x < r->right; x += 2) {
        SetPixelV(dc, x, r->top, RGB(0, 0, 0));
        SetPixelV(dc, x, r->bottom - 1, RGB(0, 0, 0));
    }
    for (int y = r->top; y < r->bottom; y += 2) {
        SetPixelV(dc, r->left, y, RGB(0, 0, 0));
        SetPixelV(dc, r->right - 1, y, RGB(0, 0, 0));
    }
}

/* ------------------------------------------------------------------ pixel work */
static void clip_rect(CANVAS *c, RECT *r)
{
    if (r->left < 0)
        r->left = 0;
    if (r->top < 0)
        r->top = 0;
    if (r->right > c->w)
        r->right = c->w;
    if (r->bottom > c->h)
        r->bottom = c->h;
}

static inline u32 blend_px(u32 d, u32 s, int a)
{
    if (a >= 255)
        return s & 0xFFFFFF;
    if (a <= 0)
        return d;
    u32 rb = ((s & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a)) / 255;
    u32 g = ((s & 0xFF00) * a + (d & 0xFF00) * (255 - a)) / 255;
    return (rb & 0xFF00FF) | (g & 0xFF00);
}

void grad_v(CANVAS *c, const RECT *rr, COLORREF top, COLORREF bottom)
{
    RECT r = *rr;
    clip_rect(c, &r);
    GdiFlush();
    int h = rr->bottom - rr->top;
    for (int y = r.top; y < r.bottom; y++) {
        int t = h > 1 ? (y - rr->top) * 256 / (h - 1) : 0;
        u32 p = px_rgb(mix(top, bottom, t > 256 ? 256 : t));
        u32 *row = c->px + y * c->w;
        for (int x = r.left; x < r.right; x++)
            row[x] = p;
    }
}

void grad_h(CANVAS *c, const RECT *rr, COLORREF left, COLORREF right)
{
    RECT r = *rr;
    clip_rect(c, &r);
    GdiFlush();
    int w = rr->right - rr->left;
    for (int x = r.left; x < r.right; x++) {
        int t = w > 1 ? (x - rr->left) * 256 / (w - 1) : 0;
        u32 p = px_rgb(mix(left, right, t > 256 ? 256 : t));
        for (int y = r.top; y < r.bottom; y++)
            c->px[y * c->w + x] = p;
    }
}

void shade_rect(CANVAS *c, const RECT *rr, COLORREF col, int alpha)
{
    RECT r = *rr;
    clip_rect(c, &r);
    GdiFlush();
    u32 s = px_rgb(col);
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++)
            c->px[y * c->w + x] = blend_px(c->px[y * c->w + x], s, alpha);
}

void dither_highlight(CANVAS *c, const RECT *rr, const u32 *bg, int bgw, COLORREF col)
{
    RECT r = *rr;
    clip_rect(c, &r);
    GdiFlush();
    u32 s = px_rgb(col), key = px_rgb(sysc(COLOR_WINDOW));
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++) {
            u32 *d = &c->px[y * c->w + x];
            if (bg && ((*d ^ bg[y * bgw + x]) & 0xFFFFFF) == 0)
                continue;
            if (!bg && ((*d ^ key) & 0xFFFFFF) == 0)
                continue;
            *d = blend_px(*d, s, 128);
        }
}

void blend_argb(CANVAS *c, int dx, int dy, const u32 *src, int sw, int sh)
{
    if (!src)
        return;
    GdiFlush();
    for (int j = 0; j < sh; j++) {
        int y = dy + j;
        if (y < 0 || y >= c->h)
            continue;
        for (int i = 0; i < sw; i++) {
            int x = dx + i;
            if (x < 0 || x >= c->w)
                continue;
            u32 s = src[j * sw + i];
            int a = s >> 24;
            if (a)
                c->px[y * c->w + x] = blend_px(c->px[y * c->w + x], s, a);
        }
    }
}

/* the ∞ mark: a lemniscate of Bernoulli stretched to the box, anti-aliased
 * by 4x4 supersampling of the distance to the curve */
void draw_inf(CANVAS *c, int x, int y, int w, int h, COLORREF col, int thick16)
{
    if (w < 4 || h < 2)
        return;
    GdiFlush();
    double t = thick16 / 16.0, half = t / 2;
    double a = (w - t) / 2.0, b = ((h - t) / 2.0) / 0.3536;
    if (a < 1)
        a = 1;
    if (b < 1)
        b = 1;
    double cx = x + w / 2.0, cy = y + h / 2.0;
    u32 s = px_rgb(col);
    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= c->h)
            continue;
        for (int px = x; px < x + w; px++) {
            if (px < 0 || px >= c->w)
                continue;
            int hits = 0;
            for (int sj = 0; sj < 4; sj++)
                for (int si = 0; si < 4; si++) {
                    double X = px + (si + 0.5) / 4 - cx, Y = py + (sj + 0.5) / 4 - cy;
                    double u = X / a, v = Y / b;
                    double q = u * u + v * v;
                    double f = q * q - (u * u - v * v);
                    double fu = (4 * u * q - 2 * u) / a, fv = (4 * v * q + 2 * v) / b;
                    double g = fu * fu + fv * fv;
                    double d;
                    if (g < 1e-12)
                        d = 0;
                    else
                        d = (f < 0 ? -f : f) / fsq(g);
                    if (d <= half)
                        hits++;
                }
            if (hits)
                c->px[py * c->w + px] = blend_px(c->px[py * c->w + px], s, hits * 255 / 16);
        }
    }
}

/* ------------------------------------------------------------------ text with the ∞ mark */
static int is_inf(const char *s, int i, int n)
{
    return i + 2 < n && (u8)s[i] == 0xE2 && (u8)s[i + 1] == 0x88 && (u8)s[i + 2] == 0x9E;
}

static int inf_width(HDC dc)
{
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    return tm.tmHeight * 3 / 4 + 3;
}

int tx_height(HDC dc)
{
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    return tm.tmHeight;
}

int tx_width(HDC dc, const char *s, int n)
{
    if (n < 0)
        n = lstrlenA(s);
    int w = 0, start = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || is_inf(s, i, n)) {
            if (i > start) {
                SIZE sz;
                GetTextExtentPoint32A(dc, s + start, i - start, &sz);
                w += sz.cx;
            }
            if (i == n)
                break;
            w += inf_width(dc);
            i += 2;
            start = i + 1;
        }
    }
    return w;
}

void tx_out(CANVAS *c, int x, int y, const char *s, int n, COLORREF col)
{
    if (n < 0)
        n = lstrlenA(s);
    SetTextColor(c->dc, col);
    SetBkMode(c->dc, TRANSPARENT);
    int start = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || is_inf(s, i, n)) {
            if (i > start) {
                SIZE sz;
                TextOutA(c->dc, x, y, s + start, i - start);
                GetTextExtentPoint32A(c->dc, s + start, i - start, &sz);
                x += sz.cx;
            }
            if (i == n)
                break;
            TEXTMETRICA tm;
            GetTextMetricsA(c->dc, &tm);
            int iw = tm.tmHeight * 3 / 4 + 3;
            int gh = tm.tmHeight * 2 / 5 + 1;
            int mid = y + tm.tmAscent - (tm.tmAscent * 2) / 5;
            BOOL bold = tm.tmWeight >= 600;
            draw_inf(c, x + 1, mid - gh / 2, iw - 2, gh, col, bold ? 30 : 22);
            x += iw;
            i += 2;
            start = i + 1;
        }
    }
}

/* one line in a rectangle, "..." when it does not fit */
void tx_rect(CANVAS *c, const RECT *r, const char *s, COLORREF col, UINT fmt)
{
    int n = lstrlenA(s);
    int maxw = r->right - r->left;
    char buf[300];
    int w = tx_width(c->dc, s, n);
    const char *out = s;
    if (w > maxw) {
        int dots = tx_width(c->dc, "...", 3);
        int k = n;
        while (k > 0 && tx_width(c->dc, s, k) + dots > maxw)
            k--;
        /* do not cut an ∞ sequence in half */
        while (k > 0 && ((u8)s[k - 1] == 0xE2 || (u8)s[k - 1] == 0x88))
            k--;
        if (k > 290)
            k = 290;
        memcpy(buf, s, k);
        lstrcpyA(buf + k, "...");
        out = buf;
        n = k + 3;
        w = tx_width(c->dc, out, n);
    }
    int th = tx_height(c->dc);
    int x = r->left;
    if (fmt & DT_CENTER)
        x = r->left + (maxw - w) / 2;
    else if (fmt & DT_RIGHT)
        x = r->right - w;
    int y = r->top + (r->bottom - r->top - th) / 2;
    if (fmt & DT_TOP)
        y = r->top;
    HRGN clip = CreateRectRgn(r->left, r->top, r->right, r->bottom);
    SelectClipRgn(c->dc, clip);
    tx_out(c, x, y, out, n, col);
    SelectClipRgn(c->dc, NULL);
    DeleteObject(clip);
}

/* word wrap; returns the number of lines */
int tx_wrap(HDC dc, const char *s, int maxw, int *starts, int *lens, int maxlines)
{
    int n = lstrlenA(s), lines = 0, pos = 0;
    while (pos < n && lines < maxlines) {
        if (s[pos] == '\n') {
            starts[lines] = pos;
            lens[lines++] = 0;
            pos++;
            continue;
        }
        int best = -1, k = pos;
        while (k < n && s[k] != '\n') {
            int e = k;
            while (e < n && s[e] != ' ' && s[e] != '\n')
                e++;
            if (tx_width(dc, s + pos, e - pos) <= maxw)
                best = e;
            else
                break;
            k = e;
            while (k < n && s[k] == ' ')
                k++;
            if (k < n && s[k] == '\n')
                break;
        }
        if (best < 0) {
            /* one word longer than the line: break it by characters */
            best = pos + 1;
            while (best < n && s[best] != '\n' && tx_width(dc, s + pos, best + 1 - pos) <= maxw)
                best++;
        }
        starts[lines] = pos;
        lens[lines++] = best - pos;
        pos = best;
        while (pos < n && s[pos] == ' ')
            pos++;
        if (pos < n && s[pos] == '\n')
            pos++;
    }
    return lines;
}

void tx_paragraph(CANVAS *c, const RECT *r, const char *s, COLORREF col)
{
    int st[40], ln[40];
    int n = tx_wrap(c->dc, s, r->right - r->left, st, ln, 40);
    int th = tx_height(c->dc);
    for (int i = 0; i < n; i++) {
        if (r->top + (i + 1) * th > r->bottom + 2)
            break;
        tx_out(c, r->left, r->top + i * th, s + st[i], ln[i], col);
    }
}

/* text reading bottom to top (the Start menu banner) */
void tx_vertical(CANVAS *c, int x, int ybottom, const char *s, HFONT f, COLORREF col)
{
    CANVAS t;
    memset(&t, 0, sizeof t);
    HDC probe = CreateCompatibleDC(NULL);
    HGDIOBJ of = SelectObject(probe, f);
    int w = tx_width(probe, s, -1) + 4, h = tx_height(probe);
    SelectObject(probe, of);
    DeleteDC(probe);
    if (!cv_ensure(&t, w, h))
        return;
    SelectObject(t.dc, f);
    fillr(t.dc, 0, 0, w, h, RGB(0, 0, 0));
    tx_out(&t, 2, 0, s, -1, RGB(255, 255, 255));
    GdiFlush();
    u32 sc = px_rgb(col);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int a = (t.px[j * w + i] >> 8) & 255;
            if (!a)
                continue;
            int X = x + j, Y = ybottom - i;
            if (X < 0 || Y < 0 || X >= c->w || Y >= c->h)
                continue;
            c->px[Y * c->w + X] = blend_px(c->px[Y * c->w + X], sc, a);
        }
    cv_free(&t);
}

void draw_icon(CANVAS *c, HICON ic, int x, int y, int size)
{
    if (ic)
        DrawIconEx(c->dc, x, y, ic, size, size, 0, NULL, DI_NORMAL);
}

void draw_arrow_right(HDC dc, int x, int y, COLORREF col)
{
    for (int i = 0; i < 4; i++)
        vline(dc, x + i, y + i, y + 7 - i, col);
}
void draw_arrow_down(HDC dc, int x, int y, COLORREF col)
{
    for (int i = 0; i < 4; i++)
        hline(dc, x + i, x + 7 - i, y + i, col);
}
void draw_arrow_up(HDC dc, int x, int y, COLORREF col)
{
    for (int i = 0; i < 4; i++)
        hline(dc, x + 3 - i, x + 4 + i, y + i, col);
}

/* ------------------------------------------------------------------ images */
typedef HBITMAP(WINAPI *InfImageLoadA_t)(LPCSTR, int *, int *);
static InfImageLoadA_t p_imgload;
static int img_state;

static u32 *bmp_decode(const u8 *d, int len, int *W, int *H)
{
    if (len < 54 || d[0] != 'B' || d[1] != 'M')
        return NULL;
    DWORD off = *(const DWORD *)(d + 10);
    const BITMAPINFOHEADER *bh = (const BITMAPINFOHEADER *)(d + 14);
    if (bh->biSize < 40)
        return NULL;
    int w = bh->biWidth, h = bh->biHeight, bpp = bh->biBitCount;
    BOOL topdown = h < 0;
    if (h < 0)
        h = -h;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        return NULL;
    if (bh->biCompression != BI_RGB && bh->biCompression != BI_BITFIELDS)
        return NULL;
    const RGBQUAD *pal = (const RGBQUAD *)((const u8 *)bh + bh->biSize);
    int stride = ((w * bpp + 31) / 32) * 4;
    if ((int)off + stride * h > len)
        return NULL;
    DWORD rm = 0xFF0000, gm = 0xFF00, bm = 0xFF, am = 0xFF000000;
    if (bh->biCompression == BI_BITFIELDS) {
        const DWORD *m = (const DWORD *)((const u8 *)bh + 40);
        rm = m[0];
        gm = m[1];
        bm = m[2];
        am = bh->biSize >= 56 ? m[3] : 0;
    }
    u32 *out = xalloc(w * h * 4);
    if (!out)
        return NULL;
    BOOL any_alpha = FALSE;
    for (int y = 0; y < h; y++) {
        const u8 *row = d + off + (topdown ? y : h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            u32 c = 0xFF000000;
            switch (bpp) {
            case 1: {
                int i = (row[x >> 3] >> (7 - (x & 7))) & 1;
                c |= (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 4: {
                int i = (row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15;
                c |= (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 8: {
                int i = row[x];
                c |= (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 24:
                c |= (row[x * 3 + 2] << 16) | (row[x * 3 + 1] << 8) | row[x * 3];
                break;
            case 32: {
                DWORD v = ((const DWORD *)row)[x];
                if (bh->biCompression == BI_BITFIELDS && rm == 0xFF0000 && gm == 0xFF00 && bm == 0xFF)
                    c = am ? v : (v | 0xFF000000);
                else
                    c = v;
                if (c >> 24)
                    any_alpha = TRUE;
                break;
            }
            default:
                xfree(out);
                return NULL;
            }
            out[y * w + x] = c;
        }
    }
    if (bpp == 32 && !any_alpha)
        for (int i = 0; i < w * h; i++)
            out[i] |= 0xFF000000;
    *W = w;
    *H = h;
    return out;
}

u32 *img_load(const char *path, int *W, int *H)
{
    if (!path || !path[0] || !file_exists(path))
        return NULL;
    if (!img_state) {
        img_state = -1;
        if (file_exists("C:\\INFINITY\\SYSTEM\\INFIMG.DLL")) {
            HMODULE m = LoadLibraryA("INFIMG.DLL");
            if (m && (p_imgload = (InfImageLoadA_t)GetProcAddress(m, "InfImageLoadA")))
                img_state = 1;
        }
        slog("image decoder INFIMG.DLL %s", img_state > 0 ? "loaded" : "absent: BMP only");
    }
    if (img_state > 0) {
        int w = 0, h = 0;
        HBITMAP hb = p_imgload(path, &w, &h);
        if (hb) {
            DIBSECTION ds;
            u32 *out = NULL;
            if (GetObjectA(hb, sizeof ds, &ds) && ds.dsBm.bmBits && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                out = xalloc(w * h * 4);
                if (out)
                    memcpy(out, ds.dsBm.bmBits, w * h * 4);
            }
            DeleteObject(hb);
            if (out) {
                *W = w;
                *H = h;
                return out;
            }
        }
    }
    if (!str_ieq(path_ext(path), ".BMP"))
        return NULL;
    int len = 0;
    u8 *d = (u8 *)read_file(path, 24 * 1024 * 1024, &len);
    if (!d)
        return NULL;
    u32 *r = bmp_decode(d, len, W, H);
    xfree(d);
    if (!r)
        slog("cannot decode %s", path);
    return r;
}

/* bilinear, straight alpha */
u32 *img_scale(const u32 *src, int sw, int sh, int dw, int dh)
{
    if (dw <= 0 || dh <= 0)
        return NULL;
    u32 *out = xalloc(dw * dh * 4);
    if (!out)
        return NULL;
    for (int y = 0; y < dh; y++) {
        int fy = sh > 1 ? (int)(((long long)y * (sh - 1) << 8) / (dh > 1 ? dh - 1 : 1)) : 0;
        int y0 = fy >> 8, ty = fy & 255, y1 = y0 + 1 < sh ? y0 + 1 : y0;
        for (int x = 0; x < dw; x++) {
            int fx = sw > 1 ? (int)(((long long)x * (sw - 1) << 8) / (dw > 1 ? dw - 1 : 1)) : 0;
            int x0 = fx >> 8, tx = fx & 255, x1 = x0 + 1 < sw ? x0 + 1 : x0;
            u32 p00 = src[y0 * sw + x0], p01 = src[y0 * sw + x1], p10 = src[y1 * sw + x0], p11 = src[y1 * sw + x1];
            u32 o = 0;
            for (int sh8 = 0; sh8 < 32; sh8 += 8) {
                int a = (p00 >> sh8) & 255, b = (p01 >> sh8) & 255, c = (p10 >> sh8) & 255, d = (p11 >> sh8) & 255;
                int top = a * (256 - tx) + b * tx, bot = c * (256 - tx) + d * tx;
                int v = (top * (256 - ty) + bot * ty) >> 16;
                o |= (u32)(v & 255) << sh8;
            }
            out[y * dw + x] = o;
        }
    }
    return out;
}

void gfx_init(void) {}
