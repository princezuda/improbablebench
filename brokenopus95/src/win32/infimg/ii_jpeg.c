/* INFIMG: JPEG decoder. Baseline and extended sequential Huffman (SOF0/SOF1)
 * and progressive (SOF2); any sampling factors up to 4x4; restart markers;
 * grayscale, YCbCr, RGB (Adobe transform 0) and CMYK/YCCK; EXIF
 * orientation. Coefficients of the whole image are kept, then transformed
 * with a fixed-point separable inverse DCT, upsampled (triangle filter for
 * the common 2x cases) and colour converted. */
#include "ii.h"

static const ii_u8 zigzag[64 + 16] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    /* overflow guard for corrupt run lengths */
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63 };

typedef struct {
    ii_u8 fast[1 << 9];        /* number of bits (0 = slow) */
    ii_u8 fastsym[1 << 9];
    ii_u16 code[256];
    ii_u8 size[256];
    ii_u8 vals[256];
    int maxcode[18];
    int valptr[17];
    int mincode[17];
    int present;
} jhuff;

typedef struct {
    int id, h, v, tq;
    int bw, bh;                /* blocks allocated (whole MCUs) */
    int cw, ch;                /* component size in pixels */
    ii_s16 *coef;              /* bw*bh*64, natural order */
    ii_u8 *plane;              /* bw*8 x bh*8 samples */
    int dc_tab, ac_tab;
    int pred;
} jcomp;

typedef struct {
    const ii_u8 *d, *end, *p;
    ii_u32 buf;
    int nbits;
    int marker;                /* a marker was hit inside entropy data */
    ii_u16 qt[4][64];          /* natural order */
    jhuff dc[4], ac[4];
    jcomp comp[4];
    int ncomp;
    int w, h, hmax, vmax, mcux, mcuy;
    int progressive;
    int restart;
    int adobe, adobe_transform;
    int jfif;
    int orientation;
    int eobrun;
    int ss, se, ah, al;
    int scomp[4], nscomp;
} jdec;

/* ------------------------------------------------------------ huffman */
static int build_jhuff(jhuff *t, const ii_u8 *counts, const ii_u8 *vals, int nvals)
{
    ii_memset(t, 0, sizeof *t);
    int k = 0, code = 0;
    for (int l = 1; l <= 16; l++) {
        t->valptr[l] = k;
        t->mincode[l] = code;
        for (int i = 0; i < counts[l - 1]; i++) {
            if (k >= 256)
                return -1;
            t->size[k] = (ii_u8)l;
            t->code[k] = (ii_u16)code++;
            k++;
        }
        t->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
    t->maxcode[17] = 0x7fffffff;
    if (k > nvals)
        return -1;
    ii_memcpy(t->vals, vals, k);
    for (int i = 0; i < k; i++) {
        if (t->size[i] <= 9) {
            int s = t->size[i];
            int base = t->code[i] << (9 - s);
            for (int j = 0; j < (1 << (9 - s)); j++) {
                t->fast[base + j] = (ii_u8)s;
                t->fastsym[base + j] = t->vals[i];
            }
        }
    }
    t->present = 1;
    return 0;
}

static void jfill(jdec *j)
{
    while (j->nbits <= 24) {
        int c = 0;
        if (!j->marker && j->p < j->end) {
            c = *j->p;
            if (c == 0xFF) {
                int c2 = j->p + 1 < j->end ? j->p[1] : 0xD9;
                if (c2 == 0) {
                    j->p += 2;
                } else if (c2 == 0xFF) {
                    j->p++;             /* fill byte */
                    continue;
                } else {
                    j->marker = c2;     /* stop at the marker, feed zeros */
                    c = 0;
                }
            } else
                j->p++;
        }
        j->buf |= (ii_u32)c << (24 - j->nbits);
        j->nbits += 8;
    }
}

static inline int jbits(jdec *j, int n)
{
    if (!n)
        return 0;
    if (j->nbits < n)
        jfill(j);
    int v = (int)(j->buf >> (32 - n));
    j->buf <<= n;
    j->nbits -= n;
    return v;
}

static inline int jbit(jdec *j) { return jbits(j, 1); }

static int jdecode(jdec *j, jhuff *t)
{
    if (j->nbits < 16)
        jfill(j);
    int look = (int)(j->buf >> 23);
    int s = t->fast[look];
    if (s) {
        j->buf <<= s;
        j->nbits -= s;
        return t->fastsym[look];
    }
    int l = 10;
    int code = (int)(j->buf >> (32 - l));
    while (l <= 16 && code > t->maxcode[l]) {
        l++;
        code = (int)(j->buf >> (32 - l));
    }
    if (l > 16)
        return -1;
    j->buf <<= l;
    j->nbits -= l;
    int idx = t->valptr[l] + code - t->mincode[l];
    if (idx < 0 || idx > 255)
        return -1;
    return t->vals[idx];
}

static inline int extend(int v, int s) { return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v; }

/* ------------------------------------------------------------ block decoding */
static int decode_block_seq(jdec *j, jcomp *c, ii_s16 *blk)
{
    int s = jdecode(j, &j->dc[c->dc_tab]);
    if (s < 0 || s > 16)
        return -1;
    int diff = s ? extend(jbits(j, s), s) : 0;
    c->pred += diff;
    blk[0] = (ii_s16)c->pred;
    for (int k = 1; k < 64;) {
        int rs = jdecode(j, &j->ac[c->ac_tab]);
        if (rs < 0)
            return -1;
        int r = rs >> 4;
        s = rs & 15;
        if (!s) {
            if (r != 15)
                break;
            k += 16;
            continue;
        }
        k += r;
        if (k > 63)
            return -1;
        blk[zigzag[k]] = (ii_s16)extend(jbits(j, s), s);
        k++;
    }
    return 0;
}

static int decode_dc_first(jdec *j, jcomp *c, ii_s16 *blk)
{
    int s = jdecode(j, &j->dc[c->dc_tab]);
    if (s < 0 || s > 16)
        return -1;
    int diff = s ? extend(jbits(j, s), s) : 0;
    c->pred += diff;
    blk[0] = (ii_s16)(c->pred * (1 << j->al));
    return 0;
}

static int decode_dc_refine(jdec *j, ii_s16 *blk)
{
    if (jbit(j))
        blk[0] |= (ii_s16)(1 << j->al);
    return 0;
}

static int decode_ac_first(jdec *j, jcomp *c, ii_s16 *blk)
{
    if (j->eobrun) {
        j->eobrun--;
        return 0;
    }
    for (int k = j->ss; k <= j->se;) {
        int rs = jdecode(j, &j->ac[c->ac_tab]);
        if (rs < 0)
            return -1;
        int r = rs >> 4, s = rs & 15;
        if (!s) {
            if (r < 15) {
                j->eobrun = (1 << r) - 1;
                if (r)
                    j->eobrun += jbits(j, r);
                break;
            }
            k += 16;
            continue;
        }
        k += r;
        if (k > 63)
            return -1;
        blk[zigzag[k]] = (ii_s16)(extend(jbits(j, s), s) * (1 << j->al));
        k++;
    }
    return 0;
}

static void refine_nonzero(jdec *j, ii_s16 *coef, int p1)
{
    if (jbit(j) && !(*coef & p1)) {
        if (*coef >= 0)
            *coef = (ii_s16)(*coef + p1);
        else
            *coef = (ii_s16)(*coef - p1);
    }
}

static int decode_ac_refine(jdec *j, jcomp *c, ii_s16 *blk)
{
    int p1 = 1 << j->al;
    int k = j->ss;
    if (!j->eobrun) {
        for (; k <= j->se;) {
            int rs = jdecode(j, &j->ac[c->ac_tab]);
            if (rs < 0)
                return -1;
            int r = rs >> 4, s = rs & 15;
            int val = 0;
            if (s) {
                val = jbit(j) ? p1 : -p1;
            } else if (r != 15) {
                j->eobrun = 1 << r;
                if (r)
                    j->eobrun += jbits(j, r);
                break;
            }
            /* skip r zero-history coefficients, refining the nonzero ones passed */
            while (k <= j->se) {
                ii_s16 *coef = &blk[zigzag[k]];
                if (*coef) {
                    refine_nonzero(j, coef, p1);
                } else {
                    if (r == 0) {
                        if (val)
                            *coef = (ii_s16)val;
                        k++;
                        break;
                    }
                    r--;
                }
                k++;
            }
        }
    }
    if (j->eobrun) {
        for (; k <= j->se; k++) {
            ii_s16 *coef = &blk[zigzag[k]];
            if (*coef)
                refine_nonzero(j, coef, p1);
        }
        j->eobrun--;
    }
    return 0;
}

static int decode_block(jdec *j, jcomp *c, ii_s16 *blk)
{
    if (!j->progressive)
        return decode_block_seq(j, c, blk);
    if (j->ss == 0)
        return j->ah ? decode_dc_refine(j, blk) : decode_dc_first(j, c, blk);
    return j->ah ? decode_ac_refine(j, c, blk) : decode_ac_first(j, c, blk);
}

/* look for the RSTn marker after a restart interval and reset the state */
static void handle_restart(jdec *j)
{
    j->buf = 0;
    j->nbits = 0;
    if (!j->marker) {
        /* skip to the marker */
        while (j->p + 1 < j->end && !(j->p[0] == 0xFF && j->p[1] >= 0xD0 && j->p[1] <= 0xD7))
            j->p++;
        if (j->p + 1 < j->end)
            j->p += 2;
    } else if (j->marker >= 0xD0 && j->marker <= 0xD7) {
        j->p += 2;
    }
    j->marker = 0;
    for (int i = 0; i < j->ncomp; i++)
        j->comp[i].pred = 0;
    j->eobrun = 0;
}

static int decode_scan(jdec *j)
{
    int mcus = 0;
    j->buf = 0;
    j->nbits = 0;
    j->marker = 0;
    j->eobrun = 0;
    for (int i = 0; i < j->ncomp; i++)
        j->comp[i].pred = 0;
    if (j->nscomp == 1) {
        jcomp *c = &j->comp[j->scomp[0]];
        int bw = (c->cw + 7) / 8, bh = (c->ch + 7) / 8;
        for (int by = 0; by < bh; by++)
            for (int bx = 0; bx < bw; bx++) {
                if (j->restart && mcus && mcus % j->restart == 0)
                    handle_restart(j);
                if (decode_block(j, c, c->coef + ((size_t)by * c->bw + bx) * 64))
                    return -1;
                mcus++;
            }
        return 0;
    }
    for (int my = 0; my < j->mcuy; my++)
        for (int mx = 0; mx < j->mcux; mx++) {
            if (j->restart && mcus && mcus % j->restart == 0)
                handle_restart(j);
            for (int s = 0; s < j->nscomp; s++) {
                jcomp *c = &j->comp[j->scomp[s]];
                for (int v = 0; v < c->v; v++)
                    for (int h = 0; h < c->h; h++) {
                        int bx = mx * c->h + h, by = my * c->v + v;
                        if (decode_block(j, c, c->coef + ((size_t)by * c->bw + bx) * 64))
                            return -1;
                    }
            }
            mcus++;
        }
    return 0;
}

/* ------------------------------------------------------------ inverse DCT */
static int idct_tab[8][8];     /* [u][x] = C(u)/2 * cos((2x+1)u*pi/16) * 4096 */
static int idct_ready;

static void idct_init(void)
{
    /* cos(k*pi/16) for k = 0..8, scaled by 2^20 */
    static const int cos16[9] = { 1048576, 1028428, 968758, 871859, 741455, 582558, 401273, 204567, 0 };
    for (int u = 0; u < 8; u++)
        for (int x = 0; x < 8; x++) {
            int a = ((2 * x + 1) * u) % 32, c;
            if (a <= 8) c = cos16[a];
            else if (a <= 16) c = -cos16[16 - a];
            else if (a <= 24) c = -cos16[a - 16];
            else c = cos16[32 - a];
            /* C(0) = 1/sqrt(2) = 0.70710678 */
            long long v = (long long)c * 2048;           /* /2 * 4096 */
            if (u == 0)
                v = v * 741455 / 1048576;
            idct_tab[u][x] = (int)((v + (v >= 0 ? 524288 : -524288)) / 1048576);
        }
    idct_ready = 1;
}

static void idct_block(const ii_s16 *in, const ii_u16 *q, ii_u8 *out, int stride)
{
    int tmp[64], f[64];
    for (int i = 0; i < 64; i++) {
        int v = in[i] * q[i];
        f[i] = v > 4095 ? 4095 : v < -4096 ? -4096 : v;
    }
    /* rows: for each frequency row v, transform along u -> x */
    for (int v = 0; v < 8; v++) {
        const int *r = f + v * 8;
        int *t = tmp + v * 8;
        if (!(r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7])) {
            int dc = (r[0] * idct_tab[0][0]) >> 10;
            for (int x = 0; x < 8; x++)
                t[x] = dc;
            continue;
        }
        for (int x = 0; x < 8; x++) {
            int s = 0;
            for (int u = 0; u < 8; u++)
                s += r[u] * idct_tab[u][x];
            t[x] = s >> 10;
        }
    }
    /* columns */
    for (int x = 0; x < 8; x++) {
        int col[8];
        for (int v = 0; v < 8; v++)
            col[v] = tmp[v * 8 + x];
        for (int y = 0; y < 8; y++) {
            int s = 0;
            for (int v = 0; v < 8; v++)
                s += col[v] * idct_tab[v][y];
            /* scale: 4096 * 4 (two fractional bits kept from the row pass) */
            int pix = ((s + (1 << 13)) >> 14) + 128;
            out[y * stride + x] = (ii_u8)(pix < 0 ? 0 : pix > 255 ? 255 : pix);
        }
    }
}

/* ------------------------------------------------------------ markers */
static int read_markers(jdec *j, int *sos)
{
    *sos = 0;
    while (j->p + 4 <= j->end) {
        if (j->p[0] != 0xFF) {
            j->p++;
            continue;
        }
        int m = j->p[1];
        if (m == 0xFF) {
            j->p++;
            continue;
        }
        j->p += 2;
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01)
            continue;
        if (m == 0xD9)
            return 1;
        if (j->p + 2 > j->end)
            return -1;
        int len = (int)ii_rd16be(j->p);
        const ii_u8 *s = j->p + 2, *e = j->p + len;
        if (len < 2 || e > j->end)
            return -1;
        switch (m) {
        case 0xDB:
            while (s < e) {
                int pq = s[0] >> 4, tq = s[0] & 3;
                s++;
                for (int i = 0; i < 64; i++) {
                    int v;
                    if (pq) {
                        v = (int)ii_rd16be(s);
                        s += 2;
                    } else
                        v = *s++;
                    j->qt[tq][zigzag[i]] = (ii_u16)v;
                }
            }
            break;
        case 0xC4:
            while (s + 17 <= e) {
                int tc = s[0] >> 4, th = s[0] & 3;
                const ii_u8 *counts = s + 1;
                int total = 0;
                for (int i = 0; i < 16; i++)
                    total += counts[i];
                if (s + 17 + total > e)
                    return -1;
                if (build_jhuff(tc ? &j->ac[th] : &j->dc[th], counts, s + 17, total))
                    return -1;
                s += 17 + total;
            }
            break;
        case 0xC0: case 0xC1: case 0xC2: {
            if (len < 8)
                return -1;
            j->progressive = m == 0xC2;
            if (s[0] != 8)
                return -2;
            j->h = (int)ii_rd16be(s + 1);
            j->w = (int)ii_rd16be(s + 3);
            j->ncomp = s[5];
            if (j->ncomp < 1 || j->ncomp > 4 || len < 8 + 3 * j->ncomp)
                return -1;
            for (int i = 0; i < j->ncomp; i++) {
                j->comp[i].id = s[6 + i * 3];
                j->comp[i].h = s[7 + i * 3] >> 4;
                j->comp[i].v = s[7 + i * 3] & 15;
                j->comp[i].tq = s[8 + i * 3] & 3;
                if (!j->comp[i].h || !j->comp[i].v || j->comp[i].h > 4 || j->comp[i].v > 4)
                    return -1;
            }
            break;
        }
        case 0xC3: case 0xC5: case 0xC6: case 0xC7: case 0xC9: case 0xCA: case 0xCB:
        case 0xCD: case 0xCE: case 0xCF:
            return -2;          /* lossless, hierarchical and arithmetic coding */
        case 0xDD:
            j->restart = (int)ii_rd16be(s);
            break;
        case 0xE0:
            if (len >= 7 && !ii_memcmp_local(s, "JFIF", 5))
                j->jfif = 1;
            break;
        case 0xEE:
            if (len >= 14 && !ii_memcmp_local(s, "Adobe", 5)) {
                j->adobe = 1;
                j->adobe_transform = s[11];
            }
            break;
        case 0xE1:
            if (len >= 16 && !ii_memcmp_local(s, "Exif\0\0", 6)) {
                const ii_u8 *t = s + 6;
                size_t tl = (size_t)(e - t);
                int le = t[0] == 'I';
#define R16(o) (le ? ii_rd16le(t + (o)) : ii_rd16be(t + (o)))
#define R32(o) (le ? ii_rd32le(t + (o)) : ii_rd32be(t + (o)))
                if (tl >= 8) {
                    ii_u32 ifd = R32(4);
                    if (ifd + 2 <= tl) {
                        int cnt = (int)R16(ifd);
                        for (int i = 0; i < cnt; i++) {
                            ii_u32 ent = ifd + 2 + i * 12;
                            if (ent + 12 > tl)
                                break;
                            if (R16(ent) == 0x0112)
                                j->orientation = (int)R16(ent + 8);
                        }
                    }
                }
#undef R16
#undef R32
            }
            break;
        case 0xDA: {
            j->nscomp = s[0];
            if (j->nscomp < 1 || j->nscomp > 4)
                return -1;
            for (int i = 0; i < j->nscomp; i++) {
                int id = s[1 + i * 2], k;
                for (k = 0; k < j->ncomp; k++)
                    if (j->comp[k].id == id)
                        break;
                if (k == j->ncomp)
                    return -1;
                j->scomp[i] = k;
                j->comp[k].dc_tab = s[2 + i * 2] >> 4 & 3;
                j->comp[k].ac_tab = s[2 + i * 2] & 3;
            }
            const ii_u8 *t = s + 1 + j->nscomp * 2;
            j->ss = t[0];
            j->se = t[1];
            j->ah = t[2] >> 4;
            j->al = t[2] & 15;
            if (!j->progressive) {
                j->ss = 0;
                j->se = 63;
                j->ah = j->al = 0;
            }
            if (j->ss > 63 || j->se > 63 || j->ss > j->se)
                return -1;
            j->p = e;
            *sos = 1;
            return 0;
        }
        default:
            break;
        }
        j->p = e;
    }
    return 1;
}

static int setup_components(jdec *j)
{
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->ncomp; i++) {
        if (j->comp[i].h > j->hmax) j->hmax = j->comp[i].h;
        if (j->comp[i].v > j->vmax) j->vmax = j->comp[i].v;
    }
    j->mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
    j->mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    for (int i = 0; i < j->ncomp; i++) {
        jcomp *c = &j->comp[i];
        c->bw = j->mcux * c->h;
        c->bh = j->mcuy * c->v;
        c->cw = (j->w * c->h + j->hmax - 1) / j->hmax;
        c->ch = (j->h * c->v + j->vmax - 1) / j->vmax;
        c->coef = (ii_s16 *)ii_alloc((size_t)c->bw * c->bh * 64 * 2);
        if (!c->coef)
            return II_ENOMEM;
    }
    return II_OK;
}

/* upsample a component plane to full size into dst (w*h bytes) */
static void upsample(jdec *j, jcomp *c, ii_u8 *dst)
{
    int sx = j->hmax / c->h, sy = j->vmax / c->v;
    int pw = c->bw * 8;
    const ii_u8 *src = c->plane;
    int w = j->w, h = j->h;
    if (sx == 1 && sy == 1) {
        for (int y = 0; y < h; y++)
            ii_memcpy(dst + (size_t)y * w, src + (size_t)y * pw, w);
        return;
    }
    if ((sx == 2 || sx == 1) && (sy == 2 || sy == 1) && j->hmax % c->h == 0 && j->vmax % c->v == 0) {
        /* triangle filter: each output sample weights its nearer source 3:1 */
        int cw = c->cw, ch = c->ch;
        for (int y = 0; y < h; y++) {
            int y0, y1, wy0, wy1;
            if (sy == 2) {
                int cy = y >> 1;
                y0 = cy;
                y1 = (y & 1) ? cy + 1 : cy - 1;
                if (y1 < 0) y1 = 0;
                if (y1 >= ch) y1 = ch - 1;
                if (y0 >= ch) y0 = ch - 1;
                wy0 = 3;
                wy1 = 1;
            } else {
                y0 = y1 = y;
                wy0 = 4;
                wy1 = 0;
            }
            const ii_u8 *r0 = src + (size_t)y0 * pw, *r1 = src + (size_t)y1 * pw;
            ii_u8 *o = dst + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                int x0, x1, wx0, wx1;
                if (sx == 2) {
                    int cx = x >> 1;
                    x0 = cx;
                    x1 = (x & 1) ? cx + 1 : cx - 1;
                    if (x1 < 0) x1 = 0;
                    if (x1 >= cw) x1 = cw - 1;
                    if (x0 >= cw) x0 = cw - 1;
                    wx0 = 3;
                    wx1 = 1;
                } else {
                    x0 = x1 = x;
                    wx0 = 4;
                    wx1 = 0;
                }
                int v = wy0 * (wx0 * r0[x0] + wx1 * r0[x1]) + wy1 * (wx0 * r1[x0] + wx1 * r1[x1]);
                o[x] = (ii_u8)((v + 8) >> 4);
            }
        }
        return;
    }
    for (int y = 0; y < h; y++) {
        const ii_u8 *r = src + (size_t)(y / sy) * pw;
        ii_u8 *o = dst + (size_t)y * w;
        for (int x = 0; x < w; x++)
            o[x] = r[x / sx];
    }
}

static void apply_orientation(ii_image *im, int o)
{
    if (o < 2 || o > 8)
        return;
    int w = im->w, h = im->h;
    int nw = o >= 5 ? h : w, nh = o >= 5 ? w : h;
    ii_u32 *np = (ii_u32 *)ii_alloc((size_t)w * h * 4);
    if (!np)
        return;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int dx, dy;
            switch (o) {
            case 2: dx = w - 1 - x; dy = y; break;
            case 3: dx = w - 1 - x; dy = h - 1 - y; break;
            case 4: dx = x; dy = h - 1 - y; break;
            case 5: dx = y; dy = x; break;
            case 6: dx = h - 1 - y; dy = x; break;
            case 7: dx = h - 1 - y; dy = w - 1 - x; break;
            default: dx = y; dy = w - 1 - x; break;
            }
            np[(size_t)dy * nw + dx] = im->px[(size_t)y * w + x];
        }
    ii_free(im->px);
    im->px = np;
    im->w = nw;
    im->h = nh;
}

int ii_decode_jpeg(const ii_u8 *d, size_t n, ii_image *out)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return II_EFORMAT;
    if (!idct_ready)
        idct_init();
    jdec *j = (jdec *)ii_alloc(sizeof(jdec));
    if (!j)
        return II_ENOMEM;
    j->d = d;
    j->p = d;
    j->end = d + n;
    int err = II_OK, scans = 0, setup = 0;
    for (;;) {
        int sos;
        int r = read_markers(j, &sos);
        if (r == -2) {
            err = II_EUNSUPPORTED;
            break;
        }
        if (r < 0) {
            err = scans ? II_OK : II_ECORRUPT;
            break;
        }
        if (!sos)
            break;
        if (!setup) {
            if (!j->w || !j->h || !j->ncomp) {
                err = II_ECORRUPT;
                break;
            }
            if (j->w > II_MAX_DIM || j->h > II_MAX_DIM || (ii_u32)j->w * j->h > II_MAX_PIXELS) {
                err = II_ETOOBIG;
                break;
            }
            err = setup_components(j);
            if (err)
                break;
            setup = 1;
        }
        int bad = 0;
        for (int i = 0; i < j->nscomp; i++) {
            jcomp *c = &j->comp[j->scomp[i]];
            if ((j->ss == 0 && !j->ah && !j->dc[c->dc_tab].present) || (j->se > 0 && !j->ac[c->ac_tab].present))
                bad = 1;
        }
        if (bad || decode_scan(j)) {
            ii_trace("jpeg: scan data damaged; showing what was decoded");
        }
        scans++;
        /* resume at the marker that ended the entropy data */
        if (j->marker) {
            while (j->p + 1 < j->end && !(j->p[0] == 0xFF && j->p[1] == j->marker))
                j->p++;
        }
    }
    if (!err && !scans)
        err = II_ECORRUPT;
    if (!err) {
        /* inverse DCT every block into its component plane */
        for (int i = 0; i < j->ncomp && !err; i++) {
            jcomp *c = &j->comp[i];
            c->plane = (ii_u8 *)ii_alloc((size_t)c->bw * 8 * c->bh * 8);
            if (!c->plane) {
                err = II_ENOMEM;
                break;
            }
            for (int by = 0; by < c->bh; by++)
                for (int bx = 0; bx < c->bw; bx++)
                    idct_block(c->coef + ((size_t)by * c->bw + bx) * 64, j->qt[c->tq],
                               c->plane + (size_t)by * 8 * c->bw * 8 + bx * 8, c->bw * 8);
            ii_free(c->coef);
            c->coef = 0;
        }
    }
    if (!err)
        err = ii_image_new(out, j->w, j->h);
    if (!err) {
        ii_u8 *up[4] = { 0 };
        size_t np = (size_t)j->w * j->h;
        for (int i = 0; i < j->ncomp; i++) {
            up[i] = (ii_u8 *)ii_alloc(np);
            if (!up[i]) {
                err = II_ENOMEM;
                break;
            }
            upsample(j, &j->comp[i], up[i]);
        }
        if (!err) {
            int transform;
            if (j->ncomp == 3) {
                transform = 1;
                if (j->adobe)
                    transform = j->adobe_transform != 0;
                else if (j->comp[0].id == 'R' && j->comp[1].id == 'G' && j->comp[2].id == 'B')
                    transform = 0;
            } else
                transform = j->adobe_transform == 2;
            for (size_t i = 0; i < np; i++) {
                int r, g, b;
                if (j->ncomp == 1 || j->ncomp == 2) {
                    r = g = b = up[0][i];
                } else {
                    int y = up[0][i], cb = up[1][i] - 128, cr = up[2][i] - 128;
                    if (transform) {
                        /* fixed point, 16 fractional bits */
                        r = y + ((91881 * cr + 32768) >> 16);
                        g = y - ((22554 * cb + 46802 * cr - 32768) >> 16);
                        b = y + ((116130 * cb + 32768) >> 16);
                        r = ii_clamp255(r);
                        g = ii_clamp255(g);
                        b = ii_clamp255(b);
                    } else {
                        r = up[0][i];
                        g = up[1][i];
                        b = up[2][i];
                    }
                    if (j->ncomp == 4) {
                        /* Adobe CMYK is stored inverted */
                        int k = up[3][i];
                        r = r * k / 255;
                        g = g * k / 255;
                        b = b * k / 255;
                    }
                }
                out->px[i] = II_ARGB(255, r, g, b);
            }
            apply_orientation(out, j->orientation);
        }
        for (int i = 0; i < 4; i++)
            if (up[i])
                ii_free(up[i]);
        if (err)
            ii_image_free(out);
    }
    for (int i = 0; i < 4; i++) {
        if (j->comp[i].coef)
            ii_free(j->comp[i].coef);
        if (j->comp[i].plane)
            ii_free(j->comp[i].plane);
    }
    ii_free(j);
    return err;
}
