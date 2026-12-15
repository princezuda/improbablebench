/* INFIMG: checksums, canonical prefix codes, inflate and a small deflate
 * encoder (LZ77 with hash chains, fixed Huffman codes). */
#include "ii.h"

int ii_image_new(ii_image *im, int w, int h)
{
    im->w = im->h = 0;
    im->px = 0;
    if (w <= 0 || h <= 0 || w > II_MAX_DIM || h > II_MAX_DIM || (ii_u32)w * (ii_u32)h > II_MAX_PIXELS)
        return II_ETOOBIG;
    im->px = (ii_u32 *)ii_alloc((size_t)w * h * 4);
    if (!im->px)
        return II_ENOMEM;
    im->w = w;
    im->h = h;
    return II_OK;
}

void ii_image_free(ii_image *im)
{
    if (im->px)
        ii_free(im->px);
    im->px = 0;
    im->w = im->h = 0;
}

/* ------------------------------------------------------------ checksums */
static ii_u32 crc_table[256];
static int crc_ready;

ii_u32 ii_crc32(ii_u32 crc, const ii_u8 *p, size_t n)
{
    if (!crc_ready) {
        for (ii_u32 i = 0; i < 256; i++) {
            ii_u32 c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = 1;
    }
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

ii_u32 ii_adler32(ii_u32 a, const ii_u8 *p, size_t n)
{
    ii_u32 s1 = a & 0xffff, s2 = a >> 16;
    while (n) {
        size_t k = n < 5000 ? n : 5000;   /* no overflow before the modulo */
        n -= k;
        while (k--) {
            s1 += *p++;
            s2 += s1;
        }
        s1 %= 65521;
        s2 %= 65521;
    }
    return (s2 << 16) | s1;
}

/* ------------------------------------------------------------ prefix codes */
void ii_bits_init(ii_bits *b, const ii_u8 *p, size_t n)
{
    b->p = p;
    b->end = p + n;
    b->buf = 0;
    b->nbits = 0;
    b->overrun = 0;
}

static ii_u32 reverse_bits(ii_u32 v, int n)
{
    ii_u32 r = 0;
    while (n--) {
        r = (r << 1) | (v & 1);
        v >>= 1;
    }
    return r;
}

int ii_huff_build(ii_huff *h, const ii_u8 *lens, int n, int single_zero_bits)
{
    ii_memset(h->fast, 0, sizeof h->fast);
    ii_memset(h->count, 0, sizeof h->count);
    h->syms = h->syms_small;
    h->nsyms = 0;
    h->single = -1;
    int last = -1;
    for (int i = 0; i < n; i++) {
        if (lens[i] > 15)
            return -1;
        if (lens[i]) {
            h->count[lens[i]]++;
            h->nsyms++;
            last = i;
        }
    }
    if (h->nsyms == 0)
        return 0;               /* empty: decoding it is an error */
    if (h->nsyms == 1 && single_zero_bits) {
        h->single = last;
        return 0;
    }
    int left = 1;
    for (int l = 1; l < 16; l++) {
        left <<= 1;
        left -= h->count[l];
        if (left < 0)
            return -1;          /* over-subscribed */
    }
    if (h->nsyms > (int)(sizeof h->syms_small / sizeof h->syms_small[0])) {
        h->syms = (ii_u16 *)ii_alloc(sizeof(ii_u16) * h->nsyms);
        if (!h->syms) {
            h->syms = h->syms_small;
            return -1;
        }
    }
    ii_u32 code = 0;
    int idx = 0;
    h->count[0] = 0;
    for (int l = 1; l < 16; l++) {
        code = (code + h->count[l - 1]) << 1;
        h->first[l] = (ii_u16)code;
        h->offs[l] = (ii_u16)idx;
        idx += h->count[l];
    }
    ii_u16 fill[16];
    for (int l = 0; l < 16; l++)
        fill[l] = h->offs[l];
    for (int i = 0; i < n; i++)
        if (lens[i])
            h->syms[fill[lens[i]]++] = (ii_u16)i;
    /* fast table for codes up to II_HUFF_FAST bits */
    for (int l = 1; l <= II_HUFF_FAST; l++) {
        for (int k = 0; k < h->count[l]; k++) {
            ii_u32 c = h->first[l] + k;
            ii_u32 r = reverse_bits(c, l);
            ii_u16 e = (ii_u16)((l << 12) | h->syms[h->offs[l] + k]);
            for (ii_u32 j = r; j < (1u << II_HUFF_FAST); j += 1u << l)
                h->fast[j] = e;
        }
    }
    return 0;
}

void ii_huff_free(ii_huff *h)
{
    if (h->syms && h->syms != h->syms_small)
        ii_free(h->syms);
    h->syms = h->syms_small;
}

int ii_huff_decode(ii_huff *h, ii_bits *b)
{
    if (h->single >= 0)
        return h->single;
    if (b->nbits < 16)
        ii_bits_fill(b);
    ii_u16 e = h->fast[b->buf & ((1 << II_HUFF_FAST) - 1)];
    if (e) {
        int l = e >> 12;
        b->buf >>= l;
        b->nbits -= l;
        return e & 0xfff;
    }
    ii_u32 code = 0, bits = b->buf;
    for (int l = 1; l < 16; l++) {
        code = (code << 1) | (bits & 1);
        bits >>= 1;
        ii_u32 d = code - h->first[l];
        if (l > 0 && code >= h->first[l] && d < h->count[l]) {
            b->buf >>= l;
            b->nbits -= l;
            return h->syms[h->offs[l] + d];
        }
    }
    return -1;
}

/* ------------------------------------------------------------ inflate */
static const ii_u16 len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                     35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const ii_u8 len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                     3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const ii_u16 dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
                                      513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const ii_u8 dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
                                      8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
static const ii_u8 clen_order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

static int inflate_block(ii_bits *b, ii_huff *lit, ii_huff *dist, ii_u8 *dst, size_t cap, size_t *pos)
{
    size_t o = *pos;
    for (;;) {
        int s = ii_huff_decode(lit, b);
        if (s < 0 || b->overrun > 4) {
            *pos = o;
            return II_ECORRUPT;
        }
        if (s < 256) {
            if (o >= cap) {
                *pos = o;
                return II_ECORRUPT;
            }
            dst[o++] = (ii_u8)s;
        } else if (s == 256) {
            *pos = o;
            return II_OK;
        } else {
            s -= 257;
            if (s >= 29) {
                *pos = o;
                return II_ECORRUPT;
            }
            ii_u32 len = len_base[s] + ii_bits_get(b, len_extra[s]);
            int ds = ii_huff_decode(dist, b);
            if (ds < 0 || ds >= 30) {
                *pos = o;
                return II_ECORRUPT;
            }
            ii_u32 d = dist_base[ds] + ii_bits_get(b, dist_extra[ds]);
            if (d > o || o + len > cap) {
                *pos = o;
                return II_ECORRUPT;
            }
            ii_u8 *q = dst + o, *r = q - d;
            if (d >= len) {
                ii_memcpy(q, r, len);
            } else {
                for (ii_u32 i = 0; i < len; i++)
                    q[i] = r[i];
            }
            o += len;
        }
    }
}

int ii_inflate(const ii_u8 *src, size_t n, ii_u8 *dst, size_t cap, size_t *outlen, int zlib_hdr)
{
    ii_bits b;
    size_t pos = 0;
    int err = II_OK;
    *outlen = 0;
    if (zlib_hdr) {
        if (n < 2 || (src[0] & 15) != 8 || ((src[0] << 8) | src[1]) % 31 || (src[1] & 0x20))
            return II_ECORRUPT;
        src += 2;
        n -= 2;
    }
    ii_bits_init(&b, src, n);
    ii_huff *lit = (ii_huff *)ii_alloc(sizeof(ii_huff) * 2);
    if (!lit)
        return II_ENOMEM;
    ii_huff *dist = lit + 1;
    int final = 0;
    while (!final && err == II_OK) {
        final = ii_bits_get(&b, 1);
        int type = ii_bits_get(&b, 2);
        if (type == 0) {
            /* stored: drop to a byte boundary; buffered whole bytes are still in b.buf */
            int drop = b.nbits & 7;
            ii_bits_get(&b, drop);
            ii_u32 len = ii_bits_get(&b, 16), nlen = ii_bits_get(&b, 16);
            if ((len ^ 0xffff) != nlen) {
                err = II_ECORRUPT;
                break;
            }
            while (len && b.nbits >= 8) {
                if (pos >= cap) {
                    err = II_ECORRUPT;
                    break;
                }
                dst[pos++] = (ii_u8)ii_bits_get(&b, 8);
                len--;
            }
            if (err)
                break;
            if ((size_t)(b.end - b.p) < len || pos + len > cap) {
                err = II_ECORRUPT;
                break;
            }
            ii_memcpy(dst + pos, b.p, len);
            pos += len;
            b.p += len;
        } else if (type == 1) {
            ii_u8 lens[320];
            int i = 0;
            for (; i < 144; i++) lens[i] = 8;
            for (; i < 256; i++) lens[i] = 9;
            for (; i < 280; i++) lens[i] = 7;
            for (; i < 288; i++) lens[i] = 8;
            ii_huff_build(lit, lens, 288, 0);
            for (i = 0; i < 30; i++) lens[i] = 5;
            ii_huff_build(dist, lens, 30, 0);
            err = inflate_block(&b, lit, dist, dst, cap, &pos);
        } else if (type == 2) {
            int hlit = ii_bits_get(&b, 5) + 257, hdist = ii_bits_get(&b, 5) + 1, hclen = ii_bits_get(&b, 4) + 4;
            ii_u8 cl[19], lens[320];
            ii_memset(cl, 0, sizeof cl);
            for (int i = 0; i < hclen; i++)
                cl[clen_order[i]] = (ii_u8)ii_bits_get(&b, 3);
            ii_huff clh;
            if (ii_huff_build(&clh, cl, 19, 0)) {
                err = II_ECORRUPT;
                break;
            }
            int i = 0;
            while (i < hlit + hdist) {
                int s = ii_huff_decode(&clh, &b);
                if (s < 0) {
                    err = II_ECORRUPT;
                    break;
                }
                if (s < 16) {
                    lens[i++] = (ii_u8)s;
                } else {
                    int rep, val = 0;
                    if (s == 16) {
                        if (!i) {
                            err = II_ECORRUPT;
                            break;
                        }
                        val = lens[i - 1];
                        rep = 3 + ii_bits_get(&b, 2);
                    } else if (s == 17)
                        rep = 3 + ii_bits_get(&b, 3);
                    else
                        rep = 11 + ii_bits_get(&b, 7);
                    if (i + rep > hlit + hdist) {
                        err = II_ECORRUPT;
                        break;
                    }
                    while (rep--)
                        lens[i++] = (ii_u8)val;
                }
            }
            ii_huff_free(&clh);
            if (err)
                break;
            if (ii_huff_build(lit, lens, hlit, 0) || ii_huff_build(dist, lens + hlit, hdist, 0)) {
                err = II_ECORRUPT;
                break;
            }
            err = inflate_block(&b, lit, dist, dst, cap, &pos);
            ii_huff_free(lit);
            ii_huff_free(dist);
        } else {
            err = II_ECORRUPT;
        }
        if (b.overrun > 4)
            err = II_ECORRUPT;
    }
    ii_free(lit);
    *outlen = pos;
    return err;
}

/* ------------------------------------------------------------ deflate (encoder) */
typedef struct {
    ii_u8 *buf;
    size_t len, cap;
    ii_u32 acc;
    int nacc;
    int fail;
} bitw;

static void bw_byte(bitw *w, ii_u8 c)
{
    if (w->len >= w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 4096;
        ii_u8 *nb = (ii_u8 *)ii_realloc(w->buf, nc);
        if (!nb) {
            w->fail = 1;
            return;
        }
        w->buf = nb;
        w->cap = nc;
    }
    w->buf[w->len++] = c;
}

static void bw_put(bitw *w, ii_u32 v, int n)
{
    w->acc |= v << w->nacc;
    w->nacc += n;
    while (w->nacc >= 8) {
        bw_byte(w, (ii_u8)w->acc);
        w->acc >>= 8;
        w->nacc -= 8;
    }
}

/* a Huffman code is sent most significant bit first */
static void bw_code(bitw *w, ii_u32 code, int n) { bw_put(w, reverse_bits(code, n), n); }

static void put_lit(bitw *w, int s)
{
    if (s < 144)
        bw_code(w, 0x30 + s, 8);
    else if (s < 256)
        bw_code(w, 0x190 + (s - 144), 9);
    else if (s < 280)
        bw_code(w, s - 256, 7);
    else
        bw_code(w, 0xC0 + (s - 280), 8);
}

static void put_match(bitw *w, int len, int dist)
{
    int li = 28;
    while (len_base[li] > len)
        li--;
    put_lit(w, 257 + li);
    if (len_extra[li])
        bw_put(w, len - len_base[li], len_extra[li]);
    int di = 29;
    while (dist_base[di] > dist)
        di--;
    bw_code(w, di, 5);
    if (dist_extra[di])
        bw_put(w, dist - dist_base[di], dist_extra[di]);
}

#define HBITS 15
#define WSIZE 32768

int ii_deflate_zlib(const ii_u8 *src, size_t n, ii_u8 **out, size_t *outlen)
{
    bitw w;
    ii_memset(&w, 0, sizeof w);
    int *head = (int *)ii_alloc(sizeof(int) * (1 << HBITS));
    int *prev = (int *)ii_alloc(sizeof(int) * WSIZE);
    if (!head || !prev) {
        if (head) ii_free(head);
        if (prev) ii_free(prev);
        return II_ENOMEM;
    }
    for (int i = 0; i < (1 << HBITS); i++)
        head[i] = -1;
    bw_byte(&w, 0x78);
    bw_byte(&w, 0x01);
    bw_put(&w, 1, 1);       /* final block */
    bw_put(&w, 1, 2);       /* fixed codes */
    size_t i = 0;
    while (i < n) {
        int best = 0, bdist = 0;
        if (i + 3 <= n) {
            ii_u32 hsh = ((src[i] << 10) ^ (src[i + 1] << 5) ^ src[i + 2]) & ((1 << HBITS) - 1);
            int cand = head[hsh];
            int chain = 48;
            size_t maxlen = n - i < 258 ? n - i : 258;
            while (cand >= 0 && i - (size_t)cand <= WSIZE - 1 && chain--) {
                const ii_u8 *a = src + cand, *b2 = src + i;
                if (a[best] == b2[best]) {
                    size_t l = 0;
                    while (l < maxlen && a[l] == b2[l])
                        l++;
                    if ((int)l > best) {
                        best = (int)l;
                        bdist = (int)(i - cand);
                        if (l == maxlen)
                            break;
                    }
                }
                int nx = prev[cand & (WSIZE - 1)];
                if (nx >= cand)
                    break;
                cand = nx;
            }
        }
        size_t adv = best >= 3 ? (size_t)best : 1;
        if (best >= 3)
            put_match(&w, best, bdist);
        else
            put_lit(&w, src[i]);
        /* insert the hashes of every position consumed */
        for (size_t k = 0; k < adv; k++, i++) {
            if (i + 3 <= n) {
                ii_u32 hsh = ((src[i] << 10) ^ (src[i + 1] << 5) ^ src[i + 2]) & ((1 << HBITS) - 1);
                prev[i & (WSIZE - 1)] = head[hsh];
                head[hsh] = (int)i;
            }
        }
    }
    put_lit(&w, 256);
    if (w.nacc)
        bw_put(&w, 0, 8 - w.nacc);
    ii_u32 ad = ii_adler32(1, src, n);
    bw_byte(&w, (ii_u8)(ad >> 24));
    bw_byte(&w, (ii_u8)(ad >> 16));
    bw_byte(&w, (ii_u8)(ad >> 8));
    bw_byte(&w, (ii_u8)ad);
    ii_free(head);
    ii_free(prev);
    if (w.fail) {
        if (w.buf) ii_free(w.buf);
        return II_ENOMEM;
    }
    *out = w.buf;
    *outlen = w.len;
    return II_OK;
}
