/*
 * Video decoder front end: picks a decoder for a DIB format, keeps the
 * canonical picture and converts it to whatever DIB the caller wants.
 * Also holds the uncompressed, RLE and raw YUV decoders.
 */
#include "vidcore.h"

static vu32 lcase_fcc(vu32 f)
{
    vu32 r = 0;
    for (int i = 0; i < 4; i++) {
        vu32 c = (f >> (i * 8)) & 0xFF;
        if (c >= 'A' && c <= 'Z')
            c += 32;
        r |= c << (i * 8);
    }
    return r;
}

vu32 vc_dib_stride(int w, int bpp) { return ((vu32)(w * bpp + 31) / 32) * 4; }

static int abs_i(int v) { return v < 0 ? -v : v; }

enum { K_NONE, K_RGB, K_RLE, K_MSVC, K_CVID, K_YUV };

static int kind_of(const vc_fmt *in)
{
    vu32 c = in->compression;
    if (c == VC_BI_RGB || c == VC_BI_BITFIELDS)
        return (in->bpp == 1 || in->bpp == 4 || in->bpp == 8 || in->bpp == 16 || in->bpp == 24 || in->bpp == 32)
                   ? K_RGB : K_NONE;
    if (c == VC_BI_RLE8 || c == VC_BI_RLE4)
        return (in->bpp == 8 || in->bpp == 4) ? K_RLE : K_NONE;
    vu32 f = lcase_fcc(c);
    if (f == VC_FCC('d', 'i', 'b', ' ') || f == VC_FCC('r', 'g', 'b', ' ') || f == VC_FCC('r', 'a', 'w', ' '))
        return (in->bpp == 8 || in->bpp == 16 || in->bpp == 24 || in->bpp == 32) ? K_RGB : K_NONE;
    if (f == VC_FCC('m', 'r', 'l', 'e') || f == VC_FCC('r', 'l', 'e', ' ') || f == VC_FCC('r', 'l', 'e', '8') ||
        f == VC_FCC('r', 'l', 'e', '4'))
        return (in->bpp == 8 || in->bpp == 4) ? K_RLE : K_NONE;
    if (f == VC_FCC('c', 'r', 'a', 'm') || f == VC_FCC('m', 's', 'v', 'c') || f == VC_FCC('w', 'h', 'a', 'm'))
        return (in->bpp == 8 || in->bpp == 16) ? K_MSVC : K_NONE;
    if (f == VC_FCC('c', 'v', 'i', 'd'))
        return K_CVID;
    if (f == VC_FCC('y', 'u', 'y', '2') || f == VC_FCC('y', 'u', 'y', 'v') || f == VC_FCC('u', 'y', 'v', 'y') ||
        f == VC_FCC('y', 'v', 'y', 'u') || f == VC_FCC('y', 'v', '1', '2') || f == VC_FCC('i', '4', '2', '0') ||
        f == VC_FCC('i', 'y', 'u', 'v'))
        return K_YUV;
    return K_NONE;
}

int vc_supported(const vc_fmt *in)
{
    if (in->width <= 0 || in->height == 0 || abs_i(in->height) > 8192 || in->width > 8192)
        return 0;
    return kind_of(in) != K_NONE;
}

static void grey_palette(vu32 *pal)
{
    for (int i = 0; i < 256; i++)
        pal[i] = (vu32)i * 0x010101u;
}

vcodec *vc_open(const vc_fmt *in)
{
    if (!vc_supported(in))
        return NULL;
    vcodec *c = vc_malloc(sizeof *c);
    if (!c)
        return NULL;
    c->in = *in;
    c->w = in->width;
    c->h = abs_i(in->height);
    c->fourcc = (in->compression > 3) ? lcase_fcc(in->compression) : 0;
    if (in->bpp <= 8) {
        int n = in->ncolors ? (int)in->ncolors : (1 << in->bpp);
        if (n > 256)
            n = 256;
        if (in->ncolors)
            memcpy(c->pal, in->pal, n * 4);
        else if (in->bpp == 8)
            grey_palette(c->pal);
        else if (in->bpp == 1) {
            c->pal[0] = 0;
            c->pal[1] = 0xFFFFFF;
        }
        c->npal = n;
    }
    int ok = 0;
    switch (kind_of(in)) {
    case K_RGB: ok = vc_init_rgb(c); break;
    case K_RLE: ok = vc_init_rle(c); break;
    case K_MSVC: ok = vc_init_msvc(c); break;
    case K_CVID: ok = vc_init_cvid(c); break;
    case K_YUV: ok = vc_init_yuv(c); break;
    }
    if (!ok) {
        vc_close(c);
        return NULL;
    }
    c->cstride = c->canon8 ? ((c->w + 3) & ~3) : c->w * 4;
    c->canon = vc_malloc((size_t)c->cstride * c->h + 64);
    if (!c->canon) {
        vc_close(c);
        return NULL;
    }
    return c;
}

void vc_close(vcodec *c)
{
    if (!c)
        return;
    if (c->destroy)
        c->destroy(c);
    vc_free(c->canon);
    vc_free(c->inv);
    vc_free(c);
}

int vc_decode(vcodec *c, const vu8 *data, vu32 len, int keyframe)
{
    if (!len || !data)
        return c->have_frame;       /* a dropped frame: keep the picture */
    int r = c->decode(c, data, len, keyframe);
    if (r)
        c->have_frame = 1;
    return r;
}

void vc_set_palette(vcodec *c, const vu32 *pal, int n)
{
    if (n > 256)
        n = 256;
    memcpy(c->pal, pal, n * 4);
    if (n > c->npal)
        c->npal = n;
}

/* ------------------------------------------------------------------ output conversion */
int vc_output_ok(const vcodec *c, const vc_fmt *of)
{
    if (of->width != c->w || abs_i(of->height) != c->h)
        return 0;
    if (of->compression != VC_BI_RGB && of->compression != VC_BI_BITFIELDS)
        return 0;
    if (of->compression == VC_BI_BITFIELDS && of->bpp != 16 && of->bpp != 32)
        return 0;
    return of->bpp == 8 || of->bpp == 16 || of->bpp == 24 || of->bpp == 32;
}

static int nearest(const vu32 *pal, int n, int r, int g, int b)
{
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < n; i++) {
        int dr = ((pal[i] >> 16) & 255) - r, dg = ((pal[i] >> 8) & 255) - g, db = (pal[i] & 255) - b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) {
            bd = d;
            best = i;
            if (!d)
                break;
        }
    }
    return best;
}

/* RGB555 -> index for an output palette, rebuilt when the palette changes */
static const vu8 *inverse_table(vcodec *c, const vc_fmt *of)
{
    int n = of->ncolors ? (int)of->ncolors : 256;
    if (n > 256)
        n = 256;
    if (c->inv && c->inv_n == n && !memcmp(c->inv_pal, of->pal, n * 4))
        return c->inv;
    if (!c->inv)
        c->inv = vc_malloc(32768);
    if (!c->inv)
        return NULL;
    memcpy(c->inv_pal, of->pal, n * 4);
    c->inv_n = n;
    for (int r = 0; r < 32; r++)
        for (int g = 0; g < 32; g++)
            for (int b = 0; b < 32; b++)
                c->inv[(r << 10) | (g << 5) | b] = (vu8)nearest(of->pal, n, (r << 3) | 4, (g << 3) | 4, (b << 3) | 4);
    return c->inv;
}

void vc_to_rgb32(vcodec *c, vu32 *out, int stride)
{
    for (int y = 0; y < c->h; y++) {
        vu32 *o = (vu32 *)((vu8 *)out + (size_t)y * stride);
        if (c->canon8) {
            const vu8 *s = c->canon + (size_t)y * c->cstride;
            for (int x = 0; x < c->w; x++)
                o[x] = c->pal[s[x]] & 0xFFFFFF;
        } else {
            memcpy(o, c->canon + (size_t)y * c->cstride, c->w * 4);
        }
    }
}

void vc_convert(vcodec *c, vu8 *out, const vc_fmt *of)
{
    int bpp = of->bpp;
    vu32 stride = vc_dib_stride(c->w, bpp);
    int topdown = of->height < 0;
    int g6 = bpp == 16 && of->compression == VC_BI_BITFIELDS && of->masks[1] == 0x07E0;
    const vu8 *inv = NULL;
    vu8 remap[256];
    int direct8 = 0;
    if (bpp == 8) {
        if (c->canon8) {
            int n = of->ncolors ? (int)of->ncolors : 256;
            if (n > 256)
                n = 256;
            if (!of->ncolors || (n >= c->npal && !memcmp(of->pal, c->pal, c->npal * 4)))
                direct8 = 1;
            else
                for (int i = 0; i < 256; i++)
                    remap[i] = (vu8)nearest(of->pal, n, (c->pal[i] >> 16) & 255, (c->pal[i] >> 8) & 255, c->pal[i] & 255);
        } else {
            inv = inverse_table(c, of);
            if (!inv)
                return;
        }
    }
    for (int y = 0; y < c->h; y++) {
        vu8 *o = out + (size_t)(topdown ? y : c->h - 1 - y) * stride;
        const vu8 *s8 = c->canon + (size_t)y * c->cstride;
        const vu32 *s32 = (const vu32 *)s8;
        int w = c->w;
        switch (bpp) {
        case 8:
            if (c->canon8) {
                if (direct8)
                    memcpy(o, s8, w);
                else
                    for (int x = 0; x < w; x++)
                        o[x] = remap[s8[x]];
            } else {
                for (int x = 0; x < w; x++) {
                    vu32 p = s32[x];
                    o[x] = inv[((p >> 9) & 0x7C00) | ((p >> 6) & 0x3E0) | ((p >> 3) & 0x1F)];
                }
            }
            break;
        case 16: {
            vu16 *o16 = (vu16 *)o;
            for (int x = 0; x < w; x++) {
                vu32 p = c->canon8 ? c->pal[s8[x]] : s32[x];
                if (g6)
                    o16[x] = (vu16)(((p >> 8) & 0xF800) | ((p >> 5) & 0x7E0) | ((p >> 3) & 0x1F));
                else
                    o16[x] = (vu16)(((p >> 9) & 0x7C00) | ((p >> 6) & 0x3E0) | ((p >> 3) & 0x1F));
            }
            break;
        }
        case 24:
            for (int x = 0; x < w; x++) {
                vu32 p = c->canon8 ? c->pal[s8[x]] : s32[x];
                o[x * 3] = (vu8)p;
                o[x * 3 + 1] = (vu8)(p >> 8);
                o[x * 3 + 2] = (vu8)(p >> 16);
            }
            break;
        case 32:
            if (c->canon8) {
                vu32 *o32 = (vu32 *)o;
                for (int x = 0; x < w; x++)
                    o32[x] = c->pal[s8[x]] & 0xFFFFFF;
            } else {
                memcpy(o, s32, w * 4);
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------ uncompressed */
static int rgb_decode(vcodec *c, const vu8 *d, vu32 len, int key)
{
    int bpp = c->in.bpp;
    vu32 stride = vc_dib_stride(c->w, bpp);
    int topdown = c->in.height < 0;
    int g6 = bpp == 16 && c->in.compression == VC_BI_BITFIELDS && c->in.masks[1] == 0x07E0;
    int rows = len / stride;
    if (rows > c->h)
        rows = c->h;
    for (int r = 0; r < rows; r++) {
        const vu8 *s = d + (size_t)r * stride;
        int y = topdown ? r : c->h - 1 - r;
        vu8 *o8 = c->canon + (size_t)y * c->cstride;
        vu32 *o = (vu32 *)o8;
        int w = c->w;
        switch (bpp) {
        case 1:
            for (int x = 0; x < w; x++)
                o8[x] = (s[x >> 3] >> (7 - (x & 7))) & 1;
            break;
        case 4:
            for (int x = 0; x < w; x++)
                o8[x] = (x & 1) ? (s[x >> 1] & 15) : (s[x >> 1] >> 4);
            break;
        case 8:
            memcpy(o8, s, w);
            break;
        case 16:
            for (int x = 0; x < w; x++) {
                vu32 p = VC_RL16(s + x * 2), r5, g, b5;
                if (g6) {
                    r5 = (p >> 11) & 31;
                    g = (p >> 5) & 63;
                    b5 = p & 31;
                    o[x] = (((r5 << 3) | (r5 >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b5 << 3) | (b5 >> 2));
                } else {
                    r5 = (p >> 10) & 31;
                    g = (p >> 5) & 31;
                    b5 = p & 31;
                    o[x] = (((r5 << 3) | (r5 >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) | ((b5 << 3) | (b5 >> 2));
                }
            }
            break;
        case 24:
            for (int x = 0; x < w; x++)
                o[x] = s[x * 3] | (s[x * 3 + 1] << 8) | ((vu32)s[x * 3 + 2] << 16);
            break;
        case 32:
            for (int x = 0; x < w; x++)
                o[x] = VC_RL32(s + x * 4) & 0xFFFFFF;
            break;
        }
    }
    return 1;
}

int vc_init_rgb(vcodec *c)
{
    c->canon8 = c->in.bpp <= 8;
    c->decode = rgb_decode;
    return 1;
}

/* ------------------------------------------------------------------ RLE8 / RLE4 */
static int rle_decode(vcodec *c, const vu8 *d, vu32 len, int key)
{
    int rle4 = c->in.bpp == 4;
    int x = 0, y = 0;           /* y counts from the bottom, as the DIB does */
    const vu8 *p = d, *end = d + len;
    int w = c->w, h = c->h;
#define PUT(v)                                                                                                         \
    do {                                                                                                               \
        if (x < w && y < h)                                                                                            \
            c->canon[(size_t)(h - 1 - y) * c->cstride + x] = (v);                                                      \
        x++;                                                                                                           \
    } while (0)
    while (p + 1 < end) {
        int n = p[0], v = p[1];
        p += 2;
        if (n) {
            if (rle4) {
                for (int i = 0; i < n; i++)
                    PUT((i & 1) ? (v & 15) : (v >> 4));
            } else {
                for (int i = 0; i < n; i++)
                    PUT(v);
            }
            continue;
        }
        if (v == 0) {           /* end of line */
            x = 0;
            y++;
        } else if (v == 1) {    /* end of bitmap */
            break;
        } else if (v == 2) {    /* delta */
            if (p + 1 >= end)
                break;
            x += p[0];
            y += p[1];
            p += 2;
        } else {                /* absolute run */
            if (rle4) {
                int bytes = (v + 1) / 2;
                if (p + bytes > end)
                    break;
                for (int i = 0; i < v; i++)
                    PUT((i & 1) ? (p[i >> 1] & 15) : (p[i >> 1] >> 4));
                p += (bytes + 1) & ~1;
            } else {
                if (p + v > end)
                    break;
                for (int i = 0; i < v; i++)
                    PUT(p[i]);
                p += (v + 1) & ~1;
            }
        }
        if (y >= h)
            break;
    }
#undef PUT
    return 1;
}

int vc_init_rle(vcodec *c)
{
    c->canon8 = 1;
    c->decode = rle_decode;
    return 1;
}

/* ------------------------------------------------------------------ YCbCr tables */
int vc_crv[256], vc_cbu[256], vc_cgu[256], vc_cgv[256], vc_yy[256];
int vc_tables_ready;

void vc_yuv_tables(void)
{
    if (vc_tables_ready)
        return;
    for (int i = 0; i < 256; i++) {
        vc_yy[i] = (i - 16) * 76309 + 32768;
        vc_crv[i] = (i - 128) * 104597;
        vc_cgv[i] = (i - 128) * 53279;
        vc_cgu[i] = (i - 128) * 25675;
        vc_cbu[i] = (i - 128) * 132201;
    }
    vc_tables_ready = 1;
}

static inline vu32 yuv_px(int y, int u, int v)
{
    int l = vc_yy[y];
    int r = (l + vc_crv[v]) >> 16, g = (l - vc_cgv[v] - vc_cgu[u]) >> 16, b = (l + vc_cbu[u]) >> 16;
    return ((vu32)vc_clamp255(r) << 16) | ((vu32)vc_clamp255(g) << 8) | (vu32)vc_clamp255(b);
}

void vc_yuv420_to_rgb32(const vu8 *y, int ys, const vu8 *u, const vu8 *v, int cs, int w, int h, vu32 *out,
                        int ostride)
{
    vc_yuv_tables();
    for (int j = 0; j < h; j++) {
        const vu8 *yr = y + (size_t)j * ys, *ur = u + (size_t)(j >> 1) * cs, *vr = v + (size_t)(j >> 1) * cs;
        vu32 *o = (vu32 *)((vu8 *)out + (size_t)j * ostride);
        int i = 0;
        for (; i + 1 < w; i += 2) {
            int uu = ur[i >> 1], vv = vr[i >> 1];
            int rv = vc_crv[vv], gv = vc_cgv[vv] + vc_cgu[uu], bu = vc_cbu[uu];
            int l = vc_yy[yr[i]];
            o[i] = ((vu32)vc_clamp255((l + rv) >> 16) << 16) | ((vu32)vc_clamp255((l - gv) >> 16) << 8) |
                   (vu32)vc_clamp255((l + bu) >> 16);
            l = vc_yy[yr[i + 1]];
            o[i + 1] = ((vu32)vc_clamp255((l + rv) >> 16) << 16) | ((vu32)vc_clamp255((l - gv) >> 16) << 8) |
                       (vu32)vc_clamp255((l + bu) >> 16);
        }
        if (i < w)
            o[i] = yuv_px(yr[i], ur[i >> 1], vr[i >> 1]);
    }
}

/* ------------------------------------------------------------------ raw YUV */
static int yuv_decode(vcodec *c, const vu8 *d, vu32 len, int key)
{
    vu32 f = c->fourcc;
    int w = c->w, h = c->h;
    vc_yuv_tables();
    if (f == VC_FCC('y', 'v', '1', '2') || f == VC_FCC('i', '4', '2', '0') || f == VC_FCC('i', 'y', 'u', 'v')) {
        int cw = (w + 1) / 2, ch = (h + 1) / 2;
        if (len < (vu32)(w * h + 2 * cw * ch))
            return 0;
        const vu8 *yp = d, *p1 = d + w * h, *p2 = p1 + cw * ch;
        const vu8 *up = f == VC_FCC('y', 'v', '1', '2') ? p2 : p1, *vp = f == VC_FCC('y', 'v', '1', '2') ? p1 : p2;
        vc_yuv420_to_rgb32(yp, w, up, vp, cw, w, h, (vu32 *)c->canon, c->cstride);
        return 1;
    }
    /* packed 4:2:2 */
    int stride = ((w + 1) & ~1) * 2;
    if (len < (vu32)(stride * h))
        return 0;
    int oy, ou, oy2, ov;
    if (f == VC_FCC('u', 'y', 'v', 'y')) {
        ou = 0; oy = 1; ov = 2; oy2 = 3;
    } else if (f == VC_FCC('y', 'v', 'y', 'u')) {
        oy = 0; ov = 1; oy2 = 2; ou = 3;
    } else {
        oy = 0; ou = 1; oy2 = 2; ov = 3;
    }
    for (int j = 0; j < h; j++) {
        const vu8 *s = d + (size_t)j * stride;
        vu32 *o = (vu32 *)(c->canon + (size_t)j * c->cstride);
        for (int i = 0; i < w; i += 2, s += 4) {
            o[i] = yuv_px(s[oy], s[ou], s[ov]);
            if (i + 1 < w)
                o[i + 1] = yuv_px(s[oy2], s[ou], s[ov]);
        }
    }
    return 1;
}

int vc_init_yuv(vcodec *c)
{
    c->canon8 = 0;
    c->decode = yuv_decode;
    return 1;
}
