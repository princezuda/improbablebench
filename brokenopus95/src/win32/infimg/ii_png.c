/* INFIMG: PNG decoder (every colour type and bit depth, Adam7, tRNS) and
 * encoder (RGB or RGBA, adaptive filters, deflate). */
#include "ii.h"

static const ii_u8 png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc)
        return a;
    return pb <= pc ? b : c;
}

/* undo one row's filter in place; prev is the previous (already unfiltered) row or NULL */
static int unfilter(ii_u8 *row, const ii_u8 *prev, size_t len, int bpp, int type)
{
    size_t i;
    switch (type) {
    case 0:
        break;
    case 1:
        for (i = bpp; i < len; i++)
            row[i] = (ii_u8)(row[i] + row[i - bpp]);
        break;
    case 2:
        if (prev)
            for (i = 0; i < len; i++)
                row[i] = (ii_u8)(row[i] + prev[i]);
        break;
    case 3:
        for (i = 0; i < len; i++) {
            int a = i >= (size_t)bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0;
            row[i] = (ii_u8)(row[i] + ((a + b) >> 1));
        }
        break;
    case 4:
        for (i = 0; i < len; i++) {
            int a = i >= (size_t)bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0;
            int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
            row[i] = (ii_u8)(row[i] + paeth(a, b, c));
        }
        break;
    default:
        return -1;
    }
    return 0;
}

typedef struct {
    int w, h, depth, ctype, interlace;
    int channels;
    ii_u32 pal[256];
    int npal;
    int trns_gray, trns_r, trns_g, trns_b, has_trns;
} png_info;

static int sample(const ii_u8 *row, int x, int depth, int idx_in_pixel, int channels)
{
    if (depth == 8)
        return row[x * channels + idx_in_pixel];
    if (depth == 16) {
        const ii_u8 *p = row + (x * channels + idx_in_pixel) * 2;
        return (p[0] << 8) | p[1];
    }
    /* 1, 2, 4 bits: only single-channel types */
    int per = 8 / depth;
    int byte = row[x / per];
    int shift = 8 - depth * (x % per + 1);
    return (byte >> shift) & ((1 << depth) - 1);
}

static ii_u8 to8(int v, int depth)
{
    switch (depth) {
    case 1: return v ? 255 : 0;
    case 2: return (ii_u8)(v * 85);
    case 4: return (ii_u8)(v * 17);
    case 8: return (ii_u8)v;
    default: return (ii_u8)(v >> 8);
    }
}

static void emit_row(const png_info *pi, const ii_u8 *row, int pw, ii_u32 *out, int xstep)
{
    for (int x = 0; x < pw; x++) {
        ii_u32 px;
        int a = 255;
        switch (pi->ctype) {
        case 0: {
            int g = sample(row, x, pi->depth, 0, 1);
            if (pi->has_trns && g == pi->trns_gray)
                a = 0;
            ii_u8 v = to8(g, pi->depth);
            px = II_ARGB(a, v, v, v);
            break;
        }
        case 2: {
            int r = sample(row, x, pi->depth, 0, 3), g = sample(row, x, pi->depth, 1, 3),
                b = sample(row, x, pi->depth, 2, 3);
            if (pi->has_trns && r == pi->trns_r && g == pi->trns_g && b == pi->trns_b)
                a = 0;
            px = II_ARGB(a, to8(r, pi->depth), to8(g, pi->depth), to8(b, pi->depth));
            break;
        }
        case 3: {
            int i = sample(row, x, pi->depth, 0, 1);
            px = i < pi->npal ? pi->pal[i] : 0xff000000u;
            break;
        }
        case 4: {
            ii_u8 v = to8(sample(row, x, pi->depth, 0, 2), pi->depth);
            a = to8(sample(row, x, pi->depth, 1, 2), pi->depth);
            px = II_ARGB(a, v, v, v);
            break;
        }
        default: {
            int r = sample(row, x, pi->depth, 0, 4), g = sample(row, x, pi->depth, 1, 4),
                b = sample(row, x, pi->depth, 2, 4), al = sample(row, x, pi->depth, 3, 4);
            px = II_ARGB(to8(al, pi->depth), to8(r, pi->depth), to8(g, pi->depth), to8(b, pi->depth));
            break;
        }
        }
        out[x * xstep] = px;
    }
}

int ii_decode_png(const ii_u8 *d, size_t n, ii_image *out)
{
    png_info pi;
    ii_memset(&pi, 0, sizeof pi);
    if (n < 8 + 25 || ii_memcmp_local(d, png_sig, 8))
        return II_EFORMAT;
    size_t pos = 8;
    ii_u8 *idat = 0;
    size_t idat_len = 0, idat_cap = 0;
    int have_hdr = 0, err = II_OK;
    while (pos + 12 <= n) {
        ii_u32 len = ii_rd32be(d + pos);
        const ii_u8 *type = d + pos + 4, *body = d + pos + 8;
        if (len > n - pos - 12) {
            /* truncated chunk: use what is there for IDAT, stop otherwise */
            if (type[0] == 'I' && type[1] == 'D' && type[2] == 'A' && type[3] == 'T')
                len = (ii_u32)(n - pos - 8);
            else
                break;
        }
        if (!ii_memcmp_local(type, "IHDR", 4) && len >= 13) {
            pi.w = (int)ii_rd32be(body);
            pi.h = (int)ii_rd32be(body + 4);
            pi.depth = body[8];
            pi.ctype = body[9];
            pi.interlace = body[12];
            have_hdr = 1;
        } else if (!ii_memcmp_local(type, "PLTE", 4)) {
            pi.npal = (int)(len / 3 > 256 ? 256 : len / 3);
            for (int i = 0; i < pi.npal; i++)
                pi.pal[i] = II_ARGB(255, body[i * 3], body[i * 3 + 1], body[i * 3 + 2]);
        } else if (!ii_memcmp_local(type, "tRNS", 4)) {
            pi.has_trns = 1;
            if (pi.ctype == 3) {
                for (ii_u32 i = 0; i < len && i < 256; i++)
                    pi.pal[i] = (pi.pal[i] & 0xffffff) | ((ii_u32)body[i] << 24);
            } else if (pi.ctype == 0 && len >= 2) {
                pi.trns_gray = (int)ii_rd16be(body);
            } else if (pi.ctype == 2 && len >= 6) {
                pi.trns_r = (int)ii_rd16be(body);
                pi.trns_g = (int)ii_rd16be(body + 2);
                pi.trns_b = (int)ii_rd16be(body + 4);
            } else
                pi.has_trns = 0;
        } else if (!ii_memcmp_local(type, "IDAT", 4)) {
            if (idat_len + len > idat_cap) {
                size_t nc = (idat_cap + len) * 2 + 4096;
                ii_u8 *nb = (ii_u8 *)ii_realloc(idat, nc);
                if (!nb) {
                    err = II_ENOMEM;
                    break;
                }
                idat = nb;
                idat_cap = nc;
            }
            ii_memcpy(idat + idat_len, body, len);
            idat_len += len;
        } else if (!ii_memcmp_local(type, "IEND", 4)) {
            break;
        }
        pos += 12 + (size_t)len;
    }
    if (!err && (!have_hdr || !idat))
        err = II_ECORRUPT;
    if (!err) {
        static const signed char ok_depths[7][6] = {
            { 1, 2, 4, 8, 16, 0 }, { 0 }, { 8, 16, 0 }, { 1, 2, 4, 8, 0 }, { 8, 16, 0 }, { 0 }, { 8, 16, 0 } };
        int ok = 0;
        if (pi.ctype >= 0 && pi.ctype <= 6)
            for (int i = 0; ok_depths[pi.ctype][i]; i++)
                if (ok_depths[pi.ctype][i] == pi.depth)
                    ok = 1;
        if (!ok || pi.interlace > 1)
            err = II_EUNSUPPORTED;
    }
    if (!err) {
        static const int chans[7] = { 1, 0, 3, 1, 2, 0, 4 };
        pi.channels = chans[pi.ctype];
        err = ii_image_new(out, pi.w, pi.h);
    }
    ii_u8 *raw = 0;
    size_t rawcap = 0, rawlen = 0;
    int bits = pi.depth * pi.channels, bpp = (bits + 7) / 8;
    if (!err) {
        /* size of the unfiltered stream */
        static const int ax[7] = { 0, 4, 0, 2, 0, 1, 0 }, ay[7] = { 0, 0, 4, 0, 2, 0, 1 };
        static const int sx[7] = { 8, 8, 4, 4, 2, 2, 1 }, sy[7] = { 8, 8, 8, 4, 4, 2, 2 };
        int passes = pi.interlace ? 7 : 1;
        for (int p = 0; p < passes; p++) {
            int pw = pi.interlace ? (pi.w - ax[p] + sx[p] - 1) / sx[p] : pi.w;
            int ph = pi.interlace ? (pi.h - ay[p] + sy[p] - 1) / sy[p] : pi.h;
            if (pw <= 0 || ph <= 0)
                continue;
            rawcap += (size_t)ph * (1 + ((size_t)pw * bits + 7) / 8);
        }
        raw = (ii_u8 *)ii_alloc(rawcap + 1);
        if (!raw)
            err = II_ENOMEM;
        else {
            int ie = ii_inflate(idat, idat_len, raw, rawcap, &rawlen, 1);
            if (ie && rawlen < rawcap)
                ii_trace("png: inflate stopped early, decoding what arrived");
        }
        if (!err) {
            size_t off = 0;
            for (int p = 0; p < passes && !err; p++) {
                int pw = pi.interlace ? (pi.w - ax[p] + sx[p] - 1) / sx[p] : pi.w;
                int ph = pi.interlace ? (pi.h - ay[p] + sy[p] - 1) / sy[p] : pi.h;
                if (pw <= 0 || ph <= 0)
                    continue;
                size_t rb = ((size_t)pw * bits + 7) / 8;
                ii_u8 *prev = 0;
                for (int y = 0; y < ph; y++) {
                    ii_u8 *row = raw + off;
                    if (off + 1 + rb > rawcap)
                        break;
                    if (unfilter(row + 1, prev ? prev + 1 : 0, rb, bpp, row[0]))
                        ii_memset(row + 1, 0, rb);
                    int oy = pi.interlace ? ay[p] + y * sy[p] : y;
                    int ox = pi.interlace ? ax[p] : 0;
                    emit_row(&pi, row + 1, pw, out->px + (size_t)oy * pi.w + ox, pi.interlace ? sx[p] : 1);
                    prev = row;
                    off += 1 + rb;
                }
            }
        }
    }
    if (raw)
        ii_free(raw);
    if (idat)
        ii_free(idat);
    if (err)
        ii_image_free(out);
    return err;
}

/* ------------------------------------------------------------ encoder */
static void put32be(ii_u8 *p, ii_u32 v)
{
    p[0] = (ii_u8)(v >> 24);
    p[1] = (ii_u8)(v >> 16);
    p[2] = (ii_u8)(v >> 8);
    p[3] = (ii_u8)v;
}

static ii_u8 *chunk(ii_u8 *o, const char *type, const ii_u8 *body, ii_u32 len)
{
    put32be(o, len);
    ii_memcpy(o + 4, type, 4);
    if (len)
        ii_memcpy(o + 8, body, len);
    put32be(o + 8 + len, ii_crc32(0, o + 4, len + 4));
    return o + 12 + len;
}

int ii_encode_png(const ii_image *im, ii_u8 **out, size_t *outlen)
{
    int alpha = 0;
    size_t np = (size_t)im->w * im->h;
    for (size_t i = 0; i < np; i++)
        if ((im->px[i] >> 24) != 255) {
            alpha = 1;
            break;
        }
    int bpp = alpha ? 4 : 3;
    size_t rb = (size_t)im->w * bpp;
    ii_u8 *filt = (ii_u8 *)ii_alloc((rb + 1) * im->h);
    ii_u8 *cur = (ii_u8 *)ii_alloc(rb), *prev = (ii_u8 *)ii_alloc(rb), *trial = (ii_u8 *)ii_alloc(rb);
    if (!filt || !cur || !prev || !trial) {
        if (filt) ii_free(filt);
        if (cur) ii_free(cur);
        if (prev) ii_free(prev);
        if (trial) ii_free(trial);
        return II_ENOMEM;
    }
    for (int y = 0; y < im->h; y++) {
        const ii_u32 *src = im->px + (size_t)y * im->w;
        for (int x = 0; x < im->w; x++) {
            ii_u32 p = src[x];
            ii_u8 *q = cur + x * bpp;
            q[0] = (ii_u8)(p >> 16);
            q[1] = (ii_u8)(p >> 8);
            q[2] = (ii_u8)p;
            if (alpha)
                q[3] = (ii_u8)(p >> 24);
        }
        /* choose the filter with the smallest sum of absolute (signed) residuals */
        ii_u8 *dst = filt + (size_t)y * (rb + 1);
        unsigned long best = ~0ul;
        for (int f = 0; f < 5; f++) {
            unsigned long sum = 0;
            for (size_t i = 0; i < rb; i++) {
                int a = i >= (size_t)bpp ? cur[i - bpp] : 0, b = y ? prev[i] : 0;
                int c = (y && i >= (size_t)bpp) ? prev[i - bpp] : 0;
                int pr = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) >> 1 : paeth(a, b, c);
                ii_u8 v = (ii_u8)(cur[i] - pr);
                trial[i] = v;
                sum += v < 128 ? v : 256 - v;
            }
            if (sum < best) {
                best = sum;
                dst[0] = (ii_u8)f;
                ii_memcpy(dst + 1, trial, rb);
            }
        }
        ii_u8 *t = prev;
        prev = cur;
        cur = t;
    }
    ii_free(cur);
    ii_free(prev);
    ii_free(trial);
    ii_u8 *z = 0;
    size_t zlen = 0;
    int err = ii_deflate_zlib(filt, (rb + 1) * im->h, &z, &zlen);
    ii_free(filt);
    if (err)
        return err;
    size_t total = 8 + 25 + 12 + zlen + 12 + 64;
    ii_u8 *f = (ii_u8 *)ii_alloc(total);
    if (!f) {
        ii_free(z);
        return II_ENOMEM;
    }
    ii_u8 *o = f;
    ii_memcpy(o, png_sig, 8);
    o += 8;
    ii_u8 hdr[13];
    put32be(hdr, (ii_u32)im->w);
    put32be(hdr + 4, (ii_u32)im->h);
    hdr[8] = 8;
    hdr[9] = alpha ? 6 : 2;
    hdr[10] = hdr[11] = hdr[12] = 0;
    o = chunk(o, "IHDR", hdr, 13);
    o = chunk(o, "IDAT", z, (ii_u32)zlen);
    o = chunk(o, "IEND", 0, 0);
    ii_free(z);
    *out = f;
    *outlen = (size_t)(o - f);
    return II_OK;
}
