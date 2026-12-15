/* INFIMG: GIF decoder (87a/89a, first frame, interlace, transparency). The
 * first frame is drawn onto a transparent canvas the size of the logical
 * screen. */
#include "ii.h"

static size_t skip_subblocks(const ii_u8 *d, size_t n, size_t p)
{
    while (p < n) {
        ii_u8 len = d[p++];
        if (!len)
            break;
        p += len;
    }
    return p;
}

int ii_decode_gif(const ii_u8 *d, size_t n, ii_image *out)
{
    if (n < 13 || ii_memcmp_local(d, "GIF8", 4) || (d[4] != '7' && d[4] != '9') || d[5] != 'a')
        return II_EFORMAT;
    int sw = (int)ii_rd16le(d + 6), sh = (int)ii_rd16le(d + 8);
    int flags = d[10];
    size_t p = 13;
    ii_u32 gpal[256], lpal[256];
    int ngpal = 0;
    if (flags & 0x80) {
        ngpal = 2 << (flags & 7);
        if (p + ngpal * 3 > n)
            return II_ECORRUPT;
        for (int i = 0; i < ngpal; i++)
            gpal[i] = II_ARGB(255, d[p + i * 3], d[p + i * 3 + 1], d[p + i * 3 + 2]);
        p += ngpal * 3;
    }
    int transparent = -1;
    while (p < n) {
        ii_u8 b = d[p++];
        if (b == 0x3B)
            break;
        if (b == 0x21) {
            if (p >= n)
                break;
            ii_u8 label = d[p++];
            if (label == 0xF9 && p + 5 < n && d[p] >= 4) {
                if (d[p + 1] & 1)
                    transparent = d[p + 4];
            }
            p = skip_subblocks(d, n, p);
            continue;
        }
        if (b != 0x2C)
            return II_ECORRUPT;
        if (p + 9 > n)
            return II_ECORRUPT;
        int fx = (int)ii_rd16le(d + p), fy = (int)ii_rd16le(d + p + 2);
        int fw = (int)ii_rd16le(d + p + 4), fh = (int)ii_rd16le(d + p + 6);
        int ff = d[p + 8];
        p += 9;
        const ii_u32 *pal = gpal;
        int npal = ngpal;
        if (ff & 0x80) {
            npal = 2 << (ff & 7);
            if (p + npal * 3 > n)
                return II_ECORRUPT;
            for (int i = 0; i < npal; i++)
                lpal[i] = II_ARGB(255, d[p + i * 3], d[p + i * 3 + 1], d[p + i * 3 + 2]);
            p += npal * 3;
            pal = lpal;
        }
        if (sw <= 0 || sh <= 0) {
            sw = fx + fw;
            sh = fy + fh;
        }
        if (p >= n)
            return II_ECORRUPT;
        int mincode = d[p++];
        if (mincode < 2 || mincode > 11)
            return II_ECORRUPT;
        /* gather the sub-blocks */
        size_t total = 0, q = p;
        while (q < n && d[q]) {
            total += d[q];
            q += 1 + d[q];
        }
        ii_u8 *lz = (ii_u8 *)ii_alloc(total + 4);
        if (!lz)
            return II_ENOMEM;
        size_t o = 0;
        q = p;
        while (q < n && d[q]) {
            size_t l = d[q];
            if (q + 1 + l > n)
                l = n - q - 1;
            ii_memcpy(lz + o, d + q + 1, l);
            o += l;
            q += 1 + d[q];
        }
        int err = ii_image_new(out, sw, sh);
        if (err) {
            ii_free(lz);
            return err;
        }
        /* LZW */
        ii_u16 *prefix = (ii_u16 *)ii_alloc(4096 * 2);
        ii_u8 *suffix = (ii_u8 *)ii_alloc(4096), *stack = (ii_u8 *)ii_alloc(4097);
        if (!prefix || !suffix || !stack) {
            if (prefix) ii_free(prefix);
            if (suffix) ii_free(suffix);
            if (stack) ii_free(stack);
            ii_free(lz);
            ii_image_free(out);
            return II_ENOMEM;
        }
        ii_bits bits;
        ii_bits_init(&bits, lz, o);
        int clear = 1 << mincode, eoi = clear + 1;
        int size = mincode + 1, next = clear + 2, old = -1;
        ii_u8 first = 0;
        long pix = 0, npix = (long)fw * fh;
        int pass = 0, row = 0, col = 0;
        static const int pstart[4] = { 0, 4, 2, 1 }, pstep[4] = { 8, 8, 4, 2 };
        for (int i = 0; i < clear; i++) {
            prefix[i] = 0xffff;
            suffix[i] = (ii_u8)i;
        }
        while (pix < npix && bits.overrun < 2) {
            int code = (int)ii_bits_get(&bits, size);
            if (code == clear) {
                size = mincode + 1;
                next = clear + 2;
                old = -1;
                continue;
            }
            if (code == eoi)
                break;
            int sp = 0, cur = code;
            if (old < 0) {
                if (code >= clear)
                    break;
                stack[sp++] = (ii_u8)code;
                first = (ii_u8)code;
            } else {
                if (code > next || (code >= clear && code < clear + 2 && code != next))
                    break;
                if (code == next) {
                    stack[sp++] = first;
                    cur = old;
                }
                while (cur >= clear && sp < 4096) {
                    stack[sp++] = suffix[cur];
                    cur = prefix[cur];
                }
                stack[sp++] = (ii_u8)cur;
                first = (ii_u8)cur;
                if (next < 4096) {
                    prefix[next] = (ii_u16)old;
                    suffix[next] = first;
                    next++;
                    if (next == (1 << size) && size < 12)
                        size++;
                }
            }
            old = code;
            while (sp > 0 && pix < npix) {
                int idx = stack[--sp];
                int y = fy + row, x = fx + col;
                if (idx != transparent && x < sw && y < sh && idx < npal)
                    out->px[(size_t)y * sw + x] = pal[idx];
                pix++;
                if (++col >= fw) {
                    col = 0;
                    if (ff & 0x40) {
                        row += pstep[pass];
                        while (row >= fh && pass < 3) {
                            pass++;
                            row = pstart[pass];
                        }
                    } else
                        row++;
                }
            }
        }
        ii_free(prefix);
        ii_free(suffix);
        ii_free(stack);
        ii_free(lz);
        return II_OK;
    }
    return II_ECORRUPT;
}
