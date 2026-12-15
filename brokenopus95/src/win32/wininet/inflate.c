/* inflate (RFC 1951) with the zlib (RFC 1950) and gzip (RFC 1952) wrappers,
 * as a pull decoder: the caller asks for output, the decoder pulls
 * compressed bytes from a callback as it needs them and stops as soon as
 * the caller's buffer is full, keeping the 32 KB history window and any
 * half-finished length/distance copy for the next call. Huffman codes are
 * decoded canonically from per-length counts, with a 9-bit lookup table in
 * front for the common short codes. */
#include "crypto.h"

#define WSIZE 32768
#define LOOKBITS 9

struct huff {
    u16 count[16];
    u16 sym[320];
    u16 fast[1 << LOOKBITS];    /* (length << 12) | symbol, 0 = use the slow path */
};

enum { S_STREAM, S_BLOCK, S_STORED, S_HUFF, S_TRAILER, S_DONE, S_ERROR };

struct inflater {
    int format;
    infl_pull pull;
    void *ctx;
    u8 in[4096];
    int ipos, ilen, ieof;
    u32 bitbuf;
    int bitcnt;
    int state, final;
    u32 stored_left;
    int copy_len, copy_dist;
    u32 wpos;
    u32 crc, adler_a, adler_b, total;
    struct huff lit, dist;
    u8 win[WSIZE];
};

static u32 crc_table[256];
static volatile int crc_ready;

u32 crc32_update(u32 crc, const u8 *p, size_t n)
{
    if (!crc_ready) {
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = 1;
    }
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static int refill(struct inflater *z)
{
    if (z->ipos < z->ilen)
        return 1;
    if (z->ieof)
        return 0;
    int k = z->pull(z->ctx, z->in, sizeof z->in);
    if (k <= 0) {
        z->ieof = 1;
        return 0;
    }
    z->ipos = 0;
    z->ilen = k;
    return 1;
}

static int getbyte(struct inflater *z)
{
    if (!refill(z))
        return -1;
    return z->in[z->ipos++];
}

/* n <= 24 bits, LSB first; -1 when the input ended */
static int need(struct inflater *z, int n)
{
    while (z->bitcnt < n) {
        int b = getbyte(z);
        if (b < 0)
            return -1;
        z->bitbuf |= (u32)b << z->bitcnt;
        z->bitcnt += 8;
    }
    return 0;
}

static int bits(struct inflater *z, int n)
{
    if (!n)
        return 0;
    if (need(z, n))
        return -1;
    int v = (int)(z->bitbuf & ((1u << n) - 1));
    z->bitbuf >>= n;
    z->bitcnt -= n;
    return v;
}

static int build(struct huff *h, const u8 *len, int n)
{
    u16 offs[16];
    for (int i = 0; i < 16; i++)
        h->count[i] = 0;
    for (int i = 0; i < n; i++)
        h->count[len[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; i++) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0)
            return -1;      /* over-subscribed */
    }
    offs[1] = 0;
    for (int i = 1; i < 15; i++)
        offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++)
        if (len[i])
            h->sym[offs[len[i]]++] = (u16)i;
    /* fast table: walk the canonical codes of length <= LOOKBITS */
    for (int i = 0; i < (1 << LOOKBITS); i++)
        h->fast[i] = 0;
    int code = 0, index = 0;
    for (int l = 1; l <= LOOKBITS; l++) {
        for (int k = 0; k < h->count[l]; k++) {
            /* bit-reverse the code (deflate sends Huffman codes MSB first) */
            int rev = 0;
            for (int b = 0; b < l; b++)
                if (code & (1 << b))
                    rev |= 1 << (l - 1 - b);
            for (int fill = rev; fill < (1 << LOOKBITS); fill += 1 << l)
                h->fast[fill] = (u16)(l << 12 | h->sym[index]);
            code++;
            index++;
        }
        code <<= 1;
    }
    return 0;
}

static int decode(struct inflater *z, const struct huff *h)
{
    /* try the table with whatever bits can be had */
    if (z->bitcnt < LOOKBITS)
        need(z, LOOKBITS);      /* may fail near the end; fall through to the slow path */
    if (z->bitcnt >= LOOKBITS) {
        u16 f = h->fast[z->bitbuf & ((1 << LOOKBITS) - 1)];
        if (f) {
            int l = f >> 12;
            z->bitbuf >>= l;
            z->bitcnt -= l;
            return f & 0xfff;
        }
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        int b = bits(z, 1);
        if (b < 0)
            return -1;
        code |= b;
        int count = h->count[l];
        if (code - count < first)
            return h->sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static void fixed_tables(struct inflater *z)
{
    u8 len[320];
    int i = 0;
    for (; i < 144; i++)
        len[i] = 8;
    for (; i < 256; i++)
        len[i] = 9;
    for (; i < 280; i++)
        len[i] = 7;
    for (; i < 288; i++)
        len[i] = 8;
    build(&z->lit, len, 288);
    for (i = 0; i < 30; i++)
        len[i] = 5;
    build(&z->dist, len, 30);
}

static int dynamic_tables(struct inflater *z)
{
    static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    u8 len[320];
    int nlen = bits(z, 5), ndist = bits(z, 5), ncode = bits(z, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0)
        return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30)
        return -1;
    for (int i = 0; i < 19; i++)
        len[order[i]] = 0;
    for (int i = 0; i < ncode; i++) {
        int v = bits(z, 3);
        if (v < 0)
            return -1;
        len[order[i]] = (u8)v;
    }
    struct huff lencode;
    if (build(&lencode, len, 19))
        return -1;
    int i = 0;
    while (i < nlen + ndist) {
        int s = decode(z, &lencode);
        if (s < 0)
            return -1;
        if (s < 16) {
            len[i++] = (u8)s;
            continue;
        }
        int rep, v = 0;
        if (s == 16) {
            if (!i)
                return -1;
            v = len[i - 1];
            rep = bits(z, 2);
            if (rep < 0)
                return -1;
            rep += 3;
        } else if (s == 17) {
            rep = bits(z, 3);
            if (rep < 0)
                return -1;
            rep += 3;
        } else {
            rep = bits(z, 7);
            if (rep < 0)
                return -1;
            rep += 11;
        }
        if (i + rep > nlen + ndist)
            return -1;
        while (rep--)
            len[i++] = (u8)v;
    }
    if (!len[256])
        return -1;
    if (build(&z->lit, len, nlen))
        return -1;
    /* an incomplete distance code is allowed (a single code, or none) */
    build(&z->dist, len + nlen, ndist);
    return 0;
}

static int stream_header(struct inflater *z)
{
    int fmt = z->format;
    if (fmt == INFL_AUTO) {
        /* look at the first two bytes without consuming them */
        u8 b0, b1;
        if (!refill(z))
            return -1;
        b0 = z->in[z->ipos];
        if (z->ilen - z->ipos >= 2)
            b1 = z->in[z->ipos + 1];
        else {
            /* move the one byte to the front and pull more */
            z->in[0] = b0;
            int k = z->pull(z->ctx, z->in + 1, sizeof z->in - 1);
            if (k <= 0)
                return -1;
            z->ipos = 0;
            z->ilen = 1 + k;
            b1 = z->in[1];
        }
        if (b0 == 0x1f && b1 == 0x8b)
            fmt = INFL_GZIP;
        else if ((b0 & 0x0f) == 8 && (b0 >> 4) <= 7 && ((b0 << 8) | b1) % 31 == 0)
            fmt = INFL_ZLIB;
        else
            fmt = INFL_RAW;
        z->format = fmt;
    }
    if (fmt == INFL_GZIP) {
        int id1 = getbyte(z), id2 = getbyte(z), cm = getbyte(z), flg = getbyte(z);
        if (id1 != 0x1f || id2 != 0x8b || cm != 8 || flg < 0)
            return -1;
        for (int i = 0; i < 6; i++)
            if (getbyte(z) < 0)
                return -1;
        if (flg & 4) {
            int lo = getbyte(z), hi = getbyte(z);
            if (lo < 0 || hi < 0)
                return -1;
            for (int n = lo | hi << 8; n > 0; n--)
                if (getbyte(z) < 0)
                    return -1;
        }
        for (int f = 8; f <= 16; f <<= 1)
            if (flg & f) {
                int c;
                do
                    c = getbyte(z);
                while (c > 0);
                if (c < 0)
                    return -1;
            }
        if (flg & 2)
            if (getbyte(z) < 0 || getbyte(z) < 0)
                return -1;
    } else if (fmt == INFL_ZLIB) {
        int cmf = getbyte(z), flg = getbyte(z);
        if (cmf < 0 || flg < 0 || (cmf & 15) != 8 || ((cmf << 8) | flg) % 31)
            return -1;
        if (flg & 0x20)
            return -1;      /* preset dictionaries are not used on the web */
    }
    z->crc = 0;
    z->adler_a = 1;
    z->adler_b = 0;
    return 0;
}

static void track(struct inflater *z, const u8 *p, int n)
{
    if (z->format == INFL_GZIP)
        z->crc = crc32_update(z->crc, p, n);
    else if (z->format == INFL_ZLIB) {
        u32 a = z->adler_a, b = z->adler_b;
        for (int i = 0; i < n; i++) {
            a += p[i];
            if (a >= 65521)
                a -= 65521;
            b += a;
            if (b >= 65521)
                b -= 65521;
        }
        z->adler_a = a;
        z->adler_b = b;
    }
    z->total += (u32)n;
}

static int trailer(struct inflater *z)
{
    /* drop to a byte boundary; whole bytes still in the bit buffer are data */
    z->bitbuf >>= z->bitcnt & 7;
    z->bitcnt &= ~7;
    u8 t[8];
    int n = z->format == INFL_GZIP ? 8 : z->format == INFL_ZLIB ? 4 : 0;
    for (int i = 0; i < n; i++) {
        int b;
        if (z->bitcnt) {
            b = z->bitbuf & 0xff;
            z->bitbuf >>= 8;
            z->bitcnt -= 8;
        } else
            b = getbyte(z);
        if (b < 0)
            return 0;       /* a missing trailer is tolerated: many servers cut it */
        t[i] = (u8)b;
    }
    if (z->format == INFL_GZIP) {
        if (ld32le(t) != z->crc || ld32le(t + 4) != z->total)
            return -1;
    } else if (z->format == INFL_ZLIB) {
        if (ld32be(t) != (z->adler_b << 16 | z->adler_a))
            return -1;
    }
    return 0;
}

static const u16 lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99,
                               115, 131, 163, 195, 227, 258 };
static const u8 lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const u16 dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025,
                               1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const u8 dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12,
                             13, 13 };

int inflate_read(struct inflater *z, u8 *out, int n)
{
    int k = 0;
    while (k < n) {
        switch (z->state) {
        case S_STREAM:
            if (stream_header(z)) {
                z->state = S_ERROR;
                break;
            }
            z->state = S_BLOCK;
            break;
        case S_BLOCK: {
            if (z->final) {
                z->state = trailer(z) ? S_ERROR : S_DONE;
                break;
            }
            int f = bits(z, 1), t = bits(z, 2);
            if (f < 0 || t < 0) {
                z->state = S_ERROR;
                break;
            }
            z->final = f;
            if (t == 0) {
                z->bitbuf >>= z->bitcnt & 7;
                z->bitcnt &= ~7;
                int len = bits(z, 16), nlen = bits(z, 16);
                if (len < 0 || nlen < 0 || (len ^ 0xffff) != nlen) {
                    z->state = S_ERROR;
                    break;
                }
                z->stored_left = (u32)len;
                z->state = S_STORED;
            } else if (t == 1) {
                fixed_tables(z);
                z->state = S_HUFF;
            } else if (t == 2) {
                z->state = dynamic_tables(z) ? S_ERROR : S_HUFF;
            } else
                z->state = S_ERROR;
            break;
        }
        case S_STORED:
            if (!z->stored_left) {
                z->state = S_BLOCK;
                break;
            }
            {
                int b;
                if (z->bitcnt) {
                    b = z->bitbuf & 0xff;
                    z->bitbuf >>= 8;
                    z->bitcnt -= 8;
                } else
                    b = getbyte(z);
                if (b < 0) {
                    z->state = S_ERROR;
                    break;
                }
                out[k] = (u8)b;
                z->win[z->wpos++ & (WSIZE - 1)] = (u8)b;
                track(z, out + k, 1);
                k++;
                z->stored_left--;
            }
            break;
        case S_HUFF: {
            if (z->copy_len) {
                int start = k;
                while (z->copy_len && k < n) {
                    u8 b = z->win[(z->wpos - (u32)z->copy_dist) & (WSIZE - 1)];
                    z->win[z->wpos++ & (WSIZE - 1)] = b;
                    out[k++] = b;
                    z->copy_len--;
                }
                track(z, out + start, k - start);
                break;
            }
            int s = decode(z, &z->lit);
            if (s < 0) {
                z->state = S_ERROR;
                break;
            }
            if (s < 256) {
                out[k] = (u8)s;
                z->win[z->wpos++ & (WSIZE - 1)] = (u8)s;
                track(z, out + k, 1);
                k++;
            } else if (s == 256) {
                z->state = S_BLOCK;
            } else {
                s -= 257;
                if (s >= 29) {
                    z->state = S_ERROR;
                    break;
                }
                int e = bits(z, lext[s]);
                int ds = decode(z, &z->dist);
                if (e < 0 || ds < 0 || ds >= 30) {
                    z->state = S_ERROR;
                    break;
                }
                int de = bits(z, dext[ds]);
                if (de < 0) {
                    z->state = S_ERROR;
                    break;
                }
                z->copy_len = lbase[s] + e;
                z->copy_dist = dbase[ds] + de;
                if ((u32)z->copy_dist > z->wpos) {
                    z->state = S_ERROR;
                    break;
                }
            }
            break;
        }
        case S_DONE:
            return k;
        default:
            return k ? k : -1;
        }
    }
    return k;
}

struct inflater *inflate_new(int format, infl_pull pull, void *ctx)
{
    struct inflater *z = tls_alloc(sizeof *z);
    if (!z)
        return NULL;
    z->format = format;
    z->pull = pull;
    z->ctx = ctx;
    z->state = S_STREAM;
    return z;
}

void inflate_delete(struct inflater *z)
{
    if (z)
        tls_free(z);
}

struct membuf {
    const u8 *p;
    size_t left;
};

static int mem_pull(void *ctx, u8 *buf, int n)
{
    struct membuf *m = ctx;
    if ((size_t)n > m->left)
        n = (int)m->left;
    memcpy(buf, m->p, n);
    m->p += n;
    m->left -= n;
    return n;
}

int inflate_buffer(int format, const u8 *in, size_t inlen, u8 **out, size_t *outlen)
{
    struct membuf m = { in, inlen };
    struct inflater *z = inflate_new(format, mem_pull, &m);
    if (!z)
        return -1;
    size_t cap = 4096, len = 0;
    u8 *buf = tls_alloc(cap);
    for (;;) {
        if (len == cap) {
            u8 *nb = tls_alloc(cap * 2);
            memcpy(nb, buf, len);
            tls_free(buf);
            buf = nb;
            cap *= 2;
        }
        int k = inflate_read(z, buf + len, (int)(cap - len));
        if (k < 0) {
            tls_free(buf);
            inflate_delete(z);
            return -1;
        }
        if (!k)
            break;
        len += k;
    }
    inflate_delete(z);
    *out = buf;
    *outlen = len;
    return 0;
}
