/* INFIMG: BMP decoder (OS/2 core and Windows INFO/V2-V5 headers; 1/2/4/8/16/
 * 24/32 bpp; BI_RGB, RLE8, RLE4, BITFIELDS, ALPHABITFIELDS; top-down or
 * bottom-up) and encoder (24-bit, or 32-bit V4 with alpha when needed). */
#include "ii.h"

static int mask_shift(ii_u32 m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int mask_bits(ii_u32 m) { int b = 0; while (m) { b += m & 1; m >>= 1; } return b; }

static ii_u8 mask_val(ii_u32 px, ii_u32 m)
{
    if (!m)
        return 0;
    int s = mask_shift(m), b = mask_bits(m);
    ii_u32 v = (px & m) >> s;
    if (b >= 8)
        return (ii_u8)(v >> (b - 8));
    ii_u32 maxv = (1u << b) - 1;
    return (ii_u8)(v * 255 / maxv);
}

int ii_decode_bmp(const ii_u8 *d, size_t n, ii_image *out)
{
    if (n < 26 || d[0] != 'B' || d[1] != 'M')
        return II_EFORMAT;
    ii_u32 bits_off = ii_rd32le(d + 10);
    ii_u32 hsize = ii_rd32le(d + 14);
    int w, h, bpp, comp = 0, ncolors = 0, palsize = 4;
    ii_u32 rm = 0, gm = 0, bm = 0, am = 0;
    const ii_u8 *hd = d + 14;
    if (hsize == 12) {
        w = (int)ii_rd16le(hd + 4);
        h = (short)ii_rd16le(hd + 6);
        bpp = (int)ii_rd16le(hd + 10);
        palsize = 3;
    } else if (hsize >= 16 && 14 + hsize <= n) {
        w = (int)ii_rd32le(hd + 4);
        h = (int)ii_rd32le(hd + 8);
        bpp = (int)ii_rd16le(hd + 14);
        if (hsize >= 20)
            comp = (int)ii_rd32le(hd + 16);
        if (hsize >= 36)
            ncolors = (int)ii_rd32le(hd + 32);
        if (hsize == 64 && comp == 3) /* OS/2 v2 "Huffman" collides with BITFIELDS: unsupported */
            return II_EUNSUPPORTED;
        if (hsize >= 52) {
            rm = ii_rd32le(hd + 40);
            gm = ii_rd32le(hd + 44);
            bm = ii_rd32le(hd + 48);
        }
        if (hsize >= 56)
            am = ii_rd32le(hd + 52);
    } else
        return II_ECORRUPT;
    const ii_u8 *after = d + 14 + hsize;
    if (hsize == 40 && (comp == 3 || comp == 6)) {
        /* the masks follow the header */
        if (after + 12 > d + n)
            return II_ECORRUPT;
        rm = ii_rd32le(after);
        gm = ii_rd32le(after + 4);
        bm = ii_rd32le(after + 8);
        after += 12;
        if (comp == 6) {
            if (after + 4 > d + n)
                return II_ECORRUPT;
            am = ii_rd32le(after);
            after += 4;
        }
    }
    int topdown = h < 0;
    if (h < 0)
        h = -h;
    if (w <= 0 || h <= 0)
        return II_ECORRUPT;
    if (comp == 6)
        comp = 3;
    if (comp != 0 && comp != 1 && comp != 2 && comp != 3)
        return II_EUNSUPPORTED;
    ii_u32 pal[256];
    int npal = 0;
    if (bpp <= 8) {
        npal = ncolors > 0 && ncolors <= 256 ? ncolors : 1 << bpp;
        for (int i = 0; i < npal; i++) {
            const ii_u8 *p = after + i * palsize;
            if (p + 3 > d + n) {
                npal = i;
                break;
            }
            pal[i] = II_ARGB(255, p[2], p[1], p[0]);
        }
        for (int i = npal; i < 256; i++)
            pal[i] = 0xff000000u;
    }
    if (comp == 0 && bpp == 16) {
        rm = 0x7c00;
        gm = 0x03e0;
        bm = 0x001f;
    }
    if (comp == 3 && !rm && !gm && !bm)
        return II_ECORRUPT;
    int err = ii_image_new(out, w, h);
    if (err)
        return err;
    if (bits_off >= n) {
        ii_image_free(out);
        return II_ECORRUPT;
    }
    const ii_u8 *bits = d + bits_off, *end = d + n;
#define ROWPTR(y) (out->px + (size_t)(topdown ? (y) : h - 1 - (y)) * w)
    if (comp == 1 || comp == 2) {
        /* run-length: pixels that are never written stay at colour 0 */
        for (size_t i = 0; i < (size_t)w * h; i++)
            out->px[i] = pal[0];
        int x = 0, y = 0;
        const ii_u8 *p = bits;
        while (p + 1 < end && y < h) {
            int c = p[0], v = p[1];
            p += 2;
            if (c) {
                ii_u32 *row = ROWPTR(y);
                for (int i = 0; i < c && x < w; i++, x++) {
                    int idx = comp == 1 ? v : ((i & 1) ? v & 15 : v >> 4);
                    row[x] = pal[idx];
                }
            } else if (v == 0) {
                x = 0;
                y++;
            } else if (v == 1) {
                break;
            } else if (v == 2) {
                if (p + 1 >= end)
                    break;
                x += p[0];
                y += p[1];
                p += 2;
            } else {
                ii_u32 *row = ROWPTR(y < h ? y : h - 1);
                int bytes = comp == 1 ? v : (v + 1) / 2;
                if (p + bytes > end)
                    break;
                for (int i = 0; i < v; i++, x++) {
                    int idx = comp == 1 ? p[i] : ((i & 1) ? p[i / 2] & 15 : p[i / 2] >> 4);
                    if (x < w)
                        row[x] = pal[idx];
                }
                p += (bytes + 1) & ~1;
            }
        }
        return II_OK;
    }
    size_t stride = (((size_t)w * bpp + 31) / 32) * 4;
    int any_alpha = 0;
    for (int y = 0; y < h; y++) {
        const ii_u8 *s = bits + (size_t)y * stride;
        ii_u32 *row = ROWPTR(y);
        if (s + stride > end) {
            if (s >= end)
                break;
        }
        for (int x = 0; x < w; x++) {
            ii_u32 px;
            switch (bpp) {
            case 1: case 2: case 4: case 8: {
                size_t bit = (size_t)x * bpp;
                if (s + bit / 8 >= end) { px = 0; break; }
                int idx = (s[bit / 8] >> (8 - bpp - (int)(bit % 8))) & ((1 << bpp) - 1);
                px = pal[idx];
                break;
            }
            case 16: {
                if (s + x * 2 + 1 >= end) { px = 0; break; }
                ii_u32 v = ii_rd16le(s + x * 2);
                px = II_ARGB(am ? mask_val(v, am) : 255, mask_val(v, rm), mask_val(v, gm), mask_val(v, bm));
                break;
            }
            case 24: {
                const ii_u8 *q = s + x * 3;
                if (q + 2 >= end) { px = 0; break; }
                px = II_ARGB(255, q[2], q[1], q[0]);
                break;
            }
            case 32: {
                if (s + x * 4 + 3 >= end) { px = 0; break; }
                ii_u32 v = ii_rd32le(s + x * 4);
                if (comp == 3)
                    px = II_ARGB(am ? mask_val(v, am) : 255, mask_val(v, rm), mask_val(v, gm), mask_val(v, bm));
                else {
                    px = v;
                    if (v >> 24)
                        any_alpha = 1;
                }
                break;
            }
            default:
                ii_image_free(out);
                return II_EUNSUPPORTED;
            }
            row[x] = px;
        }
    }
    /* 32-bit BI_RGB: the fourth byte is usually unused; treat all-zero as opaque */
    if (bpp == 32 && comp == 0 && !any_alpha)
        for (size_t i = 0; i < (size_t)w * h; i++)
            out->px[i] |= 0xff000000u;
#undef ROWPTR
    return II_OK;
}

static void p16(ii_u8 *p, ii_u32 v) { p[0] = (ii_u8)v; p[1] = (ii_u8)(v >> 8); }
static void p32(ii_u8 *p, ii_u32 v) { p[0] = (ii_u8)v; p[1] = (ii_u8)(v >> 8); p[2] = (ii_u8)(v >> 16); p[3] = (ii_u8)(v >> 24); }

int ii_encode_bmp(const ii_image *im, ii_u8 **out, size_t *outlen)
{
    int alpha = 0;
    size_t np = (size_t)im->w * im->h;
    for (size_t i = 0; i < np; i++)
        if ((im->px[i] >> 24) != 255) {
            alpha = 1;
            break;
        }
    int bpp = alpha ? 32 : 24;
    ii_u32 hsize = alpha ? 108 : 40;
    size_t stride = (((size_t)im->w * bpp + 31) / 32) * 4;
    size_t off = 14 + hsize, total = off + stride * im->h;
    ii_u8 *f = (ii_u8 *)ii_alloc(total);
    if (!f)
        return II_ENOMEM;
    f[0] = 'B';
    f[1] = 'M';
    p32(f + 2, (ii_u32)total);
    p32(f + 10, (ii_u32)off);
    ii_u8 *h = f + 14;
    p32(h, hsize);
    p32(h + 4, (ii_u32)im->w);
    p32(h + 8, (ii_u32)im->h);
    p16(h + 12, 1);
    p16(h + 14, (ii_u32)bpp);
    p32(h + 16, alpha ? 3 : 0);
    p32(h + 20, (ii_u32)(stride * im->h));
    p32(h + 24, 2835);
    p32(h + 28, 2835);
    if (alpha) {
        p32(h + 40, 0x00ff0000);
        p32(h + 44, 0x0000ff00);
        p32(h + 48, 0x000000ff);
        p32(h + 52, 0xff000000);
        p32(h + 56, 0x73524742);   /* 'sRGB' */
    }
    for (int y = 0; y < im->h; y++) {
        ii_u8 *d = f + off + (size_t)(im->h - 1 - y) * stride;
        const ii_u32 *s = im->px + (size_t)y * im->w;
        for (int x = 0; x < im->w; x++) {
            ii_u32 p = s[x];
            if (alpha) {
                p32(d + x * 4, p);
            } else {
                d[x * 3] = (ii_u8)p;
                d[x * 3 + 1] = (ii_u8)(p >> 8);
                d[x * 3 + 2] = (ii_u8)(p >> 16);
            }
        }
    }
    *out = f;
    *outlen = total;
    return II_OK;
}
