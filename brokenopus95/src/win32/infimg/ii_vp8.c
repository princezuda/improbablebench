/* INFIMG: WebP lossy (VP8 key frame) decoder: boolean entropy decoder,
 * segmentation, token partitions, intra prediction (16x16, 4x4, chroma),
 * inverse WHT/DCT, normal and simple loop filters, YUV 4:2:0 to RGB with
 * triangle-filtered chroma. The frame is reconstructed whole (prediction
 * uses unfiltered pixels), then loop-filtered in macroblock order. */
#include "ii.h"
#include "ii_vp8tab.h"

/* ------------------------------------------------------------ boolean decoder */
typedef struct {
    const ii_u8 *p, *end;
    ii_u32 value;
    int bits;          /* valid bits in value */
    ii_u32 range;
} boold;

static void bd_init(boold *b, const ii_u8 *p, size_t n)
{
    b->p = p;
    b->end = p + n;
    b->value = 0;
    b->bits = 0;
    b->range = 255;
}

static inline void bd_load(boold *b)
{
    while (b->bits <= 24) {
        ii_u32 c = b->p < b->end ? *b->p++ : 0;
        b->value = (b->value << 8) | c;
        b->bits += 8;
    }
}

static inline int bd_bool(boold *b, int prob)
{
    if (b->bits < 16)
        bd_load(b);
    ii_u32 split = 1 + (((b->range - 1) * (ii_u32)prob) >> 8);
    ii_u32 big = split << (b->bits - 8);
    int bit;
    if (b->value >= big) {
        b->range -= split;
        b->value -= big;
        bit = 1;
    } else {
        b->range = split;
        bit = 0;
    }
    while (b->range < 128) {
        b->range <<= 1;
        b->bits--;
    }
    return bit;
}

static inline int bd_lit(boold *b, int n)
{
    int v = 0;
    while (n--)
        v = (v << 1) | bd_bool(b, 128);
    return v;
}

static inline int bd_signed(boold *b, int n)
{
    int v = bd_lit(b, n);
    return bd_bool(b, 128) ? -v : v;
}

/* ------------------------------------------------------------ decoder state */
enum { DC_PRED = 0, TM_PRED = 1, V_PRED = 2, H_PRED = 3, B_PRED = 4 };
enum { B_DC = 0, B_TM, B_VE, B_HE, B_RD, B_VR, B_LD, B_VL, B_HD, B_HU };

typedef struct {
    int y1[2], y2[2], uv[2];
} quant;

typedef struct {
    int w, h, mbw, mbh;
    int seg_enabled, seg_update_map, seg_abs;
    int seg_q[4], seg_lf[4];
    ii_u8 seg_prob[3];
    int filter_type, filter_level, sharpness;
    int lf_delta, ref_delta[4], mode_delta[4];
    int nparts;
    boold parts[8];
    quant q[4];
    ii_u8 coef[4][8][3][11];
    int skip_enabled, skip_prob;
    /* planes with stride */
    ii_u8 *y, *u, *v;
    int ys, uvs;
    /* per macroblock info for the loop filter */
    ii_u8 *mb_seg, *mb_i4, *mb_inner;
    /* contexts */
    ii_u8 *above_modes;        /* 4 per mb column */
    ii_u8 *above_nz;           /* 9 per mb column: 4 y, 2 u, 2 v, 1 dc */
} vp8d;

static const ii_u8 bands[17] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0 };
static const ii_u8 zz[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const ii_u8 cat3[] = { 173, 148, 140, 0 }, cat4[] = { 176, 155, 140, 135, 0 },
                   cat5[] = { 180, 157, 141, 134, 130, 0 },
                   cat6[] = { 254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0 };
static const ii_u8 *const cats[4] = { cat3, cat4, cat5, cat6 };

/* 4x4 mode tree in the enum order above: pairs of (bit 0, bit 1) children */
static const signed char bmode_tree[18] = {
    -B_DC, 1, -B_TM, 2, -B_VE, 3, 4, 6, -B_HE, 5, -B_RD, -B_VR, -B_LD, 7, -B_VL, 8, -B_HD, -B_HU };

static int large_value(boold *b, const ii_u8 *p)
{
    int v;
    if (!bd_bool(b, p[3])) {
        if (!bd_bool(b, p[4]))
            v = 2;
        else
            v = 3 + bd_bool(b, p[5]);
    } else if (!bd_bool(b, p[6])) {
        if (!bd_bool(b, p[7]))
            v = 5 + bd_bool(b, 159);
        else {
            v = 7 + 2 * bd_bool(b, 165);
            v += bd_bool(b, 145);
        }
    } else {
        int b1 = bd_bool(b, p[8]);
        int b0 = bd_bool(b, p[9 + b1]);
        int cat = 2 * b1 + b0;
        v = 0;
        for (const ii_u8 *t = cats[cat]; *t; t++)
            v += v + bd_bool(b, *t);
        v += 3 + (8 << cat);
    }
    return v;
}

/* returns the index after the last token (16 if the block ran to the end) */
static int get_coeffs(boold *b, ii_u8 prob[8][3][11], int ctx, const int *dq, int n, short *out)
{
    const ii_u8 *p = prob[bands[n]][ctx];
    for (; n < 16; n++) {
        if (!bd_bool(b, p[0]))
            return n;
        while (!bd_bool(b, p[1])) {
            p = prob[bands[++n]][0];
            if (n == 16)
                return 16;
        }
        int v;
        if (!bd_bool(b, p[2])) {
            v = 1;
            p = prob[bands[n + 1]][1];
        } else {
            v = large_value(b, p);
            p = prob[bands[n + 1]][2];
        }
        if (bd_bool(b, 128))
            v = -v;
        out[zz[n]] = (short)(v * dq[n > 0]);
    }
    return 16;
}

/* ------------------------------------------------------------ transforms */
#define MUL1(a) ((((a) * 20091) >> 16) + (a))
#define MUL2(a) (((a) * 35468) >> 16)

static inline ii_u8 clip8(int v) { return (ii_u8)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void idct_add(const short *in, ii_u8 *dst, int stride)
{
    int c[16], *t = c;
    for (int i = 0; i < 4; i++, t += 4) {
        int a = in[i] + in[8 + i], b = in[i] - in[8 + i];
        int cc = MUL2(in[4 + i]) - MUL1(in[12 + i]);
        int d = MUL1(in[4 + i]) + MUL2(in[12 + i]);
        t[0] = a + d;
        t[1] = b + cc;
        t[2] = b - cc;
        t[3] = a - d;
    }
    for (int i = 0; i < 4; i++) {
        int dc = c[i] + 4;
        int a = dc + c[8 + i], b = dc - c[8 + i];
        int cc = MUL2(c[4 + i]) - MUL1(c[12 + i]);
        int d = MUL1(c[4 + i]) + MUL2(c[12 + i]);
        ii_u8 *o = dst + i * stride;
        o[0] = clip8(o[0] + ((a + d) >> 3));
        o[1] = clip8(o[1] + ((b + cc) >> 3));
        o[2] = clip8(o[2] + ((b - cc) >> 3));
        o[3] = clip8(o[3] + ((a - d) >> 3));
    }
}

static void iwht(const short *in, short *out /* 16 blocks x 16 */)
{
    int t[16];
    for (int i = 0; i < 4; i++) {
        int a0 = in[i] + in[12 + i], a1 = in[4 + i] + in[8 + i];
        int a2 = in[4 + i] - in[8 + i], a3 = in[i] - in[12 + i];
        t[i] = a0 + a1;
        t[8 + i] = a0 - a1;
        t[4 + i] = a3 + a2;
        t[12 + i] = a3 - a2;
    }
    for (int i = 0; i < 4; i++) {
        int dc = t[i * 4] + 3;
        int a0 = dc + t[i * 4 + 3], a1 = t[i * 4 + 1] + t[i * 4 + 2];
        int a2 = t[i * 4 + 1] - t[i * 4 + 2], a3 = dc - t[i * 4 + 3];
        out[(i * 4 + 0) * 16] = (short)((a0 + a1) >> 3);
        out[(i * 4 + 1) * 16] = (short)((a3 + a2) >> 3);
        out[(i * 4 + 2) * 16] = (short)((a0 - a1) >> 3);
        out[(i * 4 + 3) * 16] = (short)((a3 - a2) >> 3);
    }
}

/* ------------------------------------------------------------ prediction */
#define AVG2(a, b) (((a) + (b) + 1) >> 1)
#define AVG3(a, b, c) (((a) + 2 * (b) + (c) + 2) >> 2)

/* edge: top[-1..7] (top[-1] = corner), left[0..3] */
static void pred4(ii_u8 *d, int s, int mode, const ii_u8 *top, const ii_u8 *left)
{
    int X = top[-1], A = top[0], B = top[1], C = top[2], D = top[3], E = top[4], F = top[5], G = top[6],
        H = top[7];
    int I = left[0], J = left[1], K = left[2], L = left[3];
#define P(x, y) d[(y) * s + (x)]
    switch (mode) {
    case B_DC: {
        int v = (A + B + C + D + I + J + K + L + 4) >> 3;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                P(x, y) = (ii_u8)v;
        break;
    }
    case B_TM:
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                P(x, y) = clip8(left[y] + top[x] - X);
        break;
    case B_VE: {
        int v[4] = { AVG3(X, A, B), AVG3(A, B, C), AVG3(B, C, D), AVG3(C, D, E) };
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                P(x, y) = (ii_u8)v[x];
        break;
    }
    case B_HE: {
        int v[4] = { AVG3(X, I, J), AVG3(I, J, K), AVG3(J, K, L), AVG3(K, L, L) };
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                P(x, y) = (ii_u8)v[y];
        break;
    }
    case B_RD:
        P(0, 3) = (ii_u8)AVG3(J, K, L);
        P(0, 2) = P(1, 3) = (ii_u8)AVG3(I, J, K);
        P(0, 1) = P(1, 2) = P(2, 3) = (ii_u8)AVG3(X, I, J);
        P(0, 0) = P(1, 1) = P(2, 2) = P(3, 3) = (ii_u8)AVG3(A, X, I);
        P(1, 0) = P(2, 1) = P(3, 2) = (ii_u8)AVG3(B, A, X);
        P(2, 0) = P(3, 1) = (ii_u8)AVG3(C, B, A);
        P(3, 0) = (ii_u8)AVG3(D, C, B);
        break;
    case B_VR:
        P(0, 0) = P(1, 2) = (ii_u8)AVG2(X, A);
        P(1, 0) = P(2, 2) = (ii_u8)AVG2(A, B);
        P(2, 0) = P(3, 2) = (ii_u8)AVG2(B, C);
        P(3, 0) = (ii_u8)AVG2(C, D);
        P(0, 3) = (ii_u8)AVG3(K, J, I);
        P(0, 2) = (ii_u8)AVG3(J, I, X);
        P(0, 1) = P(1, 3) = (ii_u8)AVG3(I, X, A);
        P(1, 1) = P(2, 3) = (ii_u8)AVG3(X, A, B);
        P(2, 1) = P(3, 3) = (ii_u8)AVG3(A, B, C);
        P(3, 1) = (ii_u8)AVG3(B, C, D);
        break;
    case B_LD:
        P(0, 0) = (ii_u8)AVG3(A, B, C);
        P(1, 0) = P(0, 1) = (ii_u8)AVG3(B, C, D);
        P(2, 0) = P(1, 1) = P(0, 2) = (ii_u8)AVG3(C, D, E);
        P(3, 0) = P(2, 1) = P(1, 2) = P(0, 3) = (ii_u8)AVG3(D, E, F);
        P(3, 1) = P(2, 2) = P(1, 3) = (ii_u8)AVG3(E, F, G);
        P(3, 2) = P(2, 3) = (ii_u8)AVG3(F, G, H);
        P(3, 3) = (ii_u8)AVG3(G, H, H);
        break;
    case B_VL:
        P(0, 0) = (ii_u8)AVG2(A, B);
        P(1, 0) = P(0, 2) = (ii_u8)AVG2(B, C);
        P(2, 0) = P(1, 2) = (ii_u8)AVG2(C, D);
        P(3, 0) = P(2, 2) = (ii_u8)AVG2(D, E);
        P(0, 1) = (ii_u8)AVG3(A, B, C);
        P(1, 1) = P(0, 3) = (ii_u8)AVG3(B, C, D);
        P(2, 1) = P(1, 3) = (ii_u8)AVG3(C, D, E);
        P(3, 1) = P(2, 3) = (ii_u8)AVG3(D, E, F);
        P(3, 2) = (ii_u8)AVG3(E, F, G);
        P(3, 3) = (ii_u8)AVG3(F, G, H);
        break;
    case B_HD:
        P(0, 0) = P(2, 1) = (ii_u8)AVG2(I, X);
        P(0, 1) = P(2, 2) = (ii_u8)AVG2(J, I);
        P(0, 2) = P(2, 3) = (ii_u8)AVG2(K, J);
        P(0, 3) = (ii_u8)AVG2(L, K);
        P(3, 0) = (ii_u8)AVG3(A, B, C);
        P(2, 0) = (ii_u8)AVG3(X, A, B);
        P(1, 0) = P(3, 1) = (ii_u8)AVG3(I, X, A);
        P(1, 1) = P(3, 2) = (ii_u8)AVG3(J, I, X);
        P(1, 2) = P(3, 3) = (ii_u8)AVG3(K, J, I);
        P(1, 3) = (ii_u8)AVG3(L, K, J);
        break;
    default: /* B_HU */
        P(0, 0) = (ii_u8)AVG2(I, J);
        P(2, 0) = P(0, 1) = (ii_u8)AVG2(J, K);
        P(2, 1) = P(0, 2) = (ii_u8)AVG2(K, L);
        P(1, 0) = (ii_u8)AVG3(I, J, K);
        P(3, 0) = P(1, 1) = (ii_u8)AVG3(J, K, L);
        P(3, 1) = P(1, 2) = (ii_u8)AVG3(K, L, L);
        P(3, 2) = P(2, 2) = P(0, 3) = P(1, 3) = P(2, 3) = P(3, 3) = (ii_u8)L;
        break;
    }
#undef P
}

/* whole-block prediction for luma (n=16) and chroma (n=8) */
static void pred_block(ii_u8 *d, int s, int n, int mode, const ii_u8 *top, const ii_u8 *left, int corner,
                       int have_top, int have_left)
{
    switch (mode) {
    case DC_PRED: {
        int sum = 0, shift = n == 16 ? 3 : 2, v;
        if (have_top && have_left) {
            for (int i = 0; i < n; i++)
                sum += top[i] + left[i];
            v = (sum + n) >> (shift + 2);
        } else if (have_top) {
            for (int i = 0; i < n; i++)
                sum += top[i];
            v = (sum + n / 2) >> (shift + 1);
        } else if (have_left) {
            for (int i = 0; i < n; i++)
                sum += left[i];
            v = (sum + n / 2) >> (shift + 1);
        } else
            v = 128;
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                d[y * s + x] = (ii_u8)v;
        break;
    }
    case V_PRED:
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                d[y * s + x] = top[x];
        break;
    case H_PRED:
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                d[y * s + x] = left[y];
        break;
    default:
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                d[y * s + x] = clip8(left[y] + top[x] - corner);
        break;
    }
}

/* ------------------------------------------------------------ loop filter */
static inline int iabs(int v) { return v < 0 ? -v : v; }
static inline int sclamp(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }

static void filter2(ii_u8 *p, int st)
{
    int p1 = p[-2 * st], p0 = p[-st], q0 = p[0], q1 = p[st];
    int a = sclamp(sclamp(p1 - q1) + 3 * (q0 - p0));
    int f1 = sclamp(a + 4) >> 3, f2 = sclamp(a + 3) >> 3;
    p[-st] = clip8(p0 + f2);
    p[0] = clip8(q0 - f1);
}

static void filter4(ii_u8 *p, int st)
{
    int p1 = p[-2 * st], p0 = p[-st], q0 = p[0], q1 = p[st];
    int a = sclamp(3 * (q0 - p0));
    int f1 = sclamp(a + 4) >> 3, f2 = sclamp(a + 3) >> 3;
    int a3 = (f1 + 1) >> 1;
    p[-2 * st] = clip8(p1 + a3);
    p[-st] = clip8(p0 + f2);
    p[0] = clip8(q0 - f1);
    p[st] = clip8(q1 - a3);
}

static void filter6(ii_u8 *p, int st)
{
    int p2 = p[-3 * st], p1 = p[-2 * st], p0 = p[-st], q0 = p[0], q1 = p[st], q2 = p[2 * st];
    int a = sclamp(3 * (q0 - p0) + sclamp(p1 - q1));
    int a1 = (27 * a + 63) >> 7, a2 = (18 * a + 63) >> 7, a3 = (9 * a + 63) >> 7;
    p[-3 * st] = clip8(p2 + a3);
    p[-2 * st] = clip8(p1 + a2);
    p[-st] = clip8(p0 + a1);
    p[0] = clip8(q0 - a1);
    p[st] = clip8(q1 - a2);
    p[2 * st] = clip8(q2 - a3);
}

static inline int needs_simple(const ii_u8 *p, int st, int t)
{
    return 4 * iabs(p[-st] - p[0]) + iabs(p[-2 * st] - p[st]) <= 2 * t + 1;
}

static inline int needs_normal(const ii_u8 *p, int st, int t, int it)
{
    int p3 = p[-4 * st], p2 = p[-3 * st], p1 = p[-2 * st], p0 = p[-st];
    int q0 = p[0], q1 = p[st], q2 = p[2 * st], q3 = p[3 * st];
    if (4 * iabs(p0 - q0) + iabs(p1 - q1) > 2 * t + 1)
        return 0;
    return iabs(p3 - p2) <= it && iabs(p2 - p1) <= it && iabs(p1 - p0) <= it && iabs(q3 - q2) <= it &&
           iabs(q2 - q1) <= it && iabs(q1 - q0) <= it;
}

static inline int hev(const ii_u8 *p, int st, int th)
{
    return iabs(p[-2 * st] - p[-st]) > th || iabs(p[st] - p[0]) > th;
}

/* filter `len` pixels along an edge; step moves along the edge, st across it */
static void edge_normal(ii_u8 *p, int step, int st, int len, int t, int it, int th, int mb)
{
    for (int i = 0; i < len; i++, p += step) {
        if (!needs_normal(p, st, t, it))
            continue;
        if (hev(p, st, th))
            filter2(p, st);
        else if (mb)
            filter6(p, st);
        else
            filter4(p, st);
    }
}

static void edge_simple(ii_u8 *p, int step, int st, int len, int t)
{
    for (int i = 0; i < len; i++, p += step)
        if (needs_simple(p, st, t))
            filter2(p, st);
}

static void loop_filter(vp8d *d)
{
    for (int my = 0; my < d->mbh; my++)
        for (int mx = 0; mx < d->mbw; mx++) {
            int idx = my * d->mbw + mx;
            int seg = d->mb_seg[idx], i4 = d->mb_i4[idx];
            int level = d->filter_level;
            if (d->seg_enabled) {
                level = d->seg_lf[seg];
                if (!d->seg_abs)
                    level += d->filter_level;
            }
            if (d->lf_delta) {
                level += d->ref_delta[0];
                if (i4)
                    level += d->mode_delta[0];
            }
            level = level < 0 ? 0 : level > 63 ? 63 : level;
            if (!level)
                continue;
            int il = level;
            if (d->sharpness) {
                il >>= d->sharpness > 4 ? 2 : 1;
                if (il > 9 - d->sharpness)
                    il = 9 - d->sharpness;
            }
            if (il < 1)
                il = 1;
            int limit = 2 * level + il;
            int th = level >= 40 ? 2 : level >= 15 ? 1 : 0;
            int inner = i4 || d->mb_inner[idx];
            ii_u8 *y = d->y + my * 16 * d->ys + mx * 16;
            ii_u8 *u = d->u + my * 8 * d->uvs + mx * 8, *v = d->v + my * 8 * d->uvs + mx * 8;
            if (d->filter_type == 1) {
                if (mx > 0)
                    edge_simple(y, d->ys, 1, 16, limit + 4);
                if (inner)
                    for (int k = 4; k < 16; k += 4)
                        edge_simple(y + k, d->ys, 1, 16, limit);
                if (my > 0)
                    edge_simple(y, 1, d->ys, 16, limit + 4);
                if (inner)
                    for (int k = 4; k < 16; k += 4)
                        edge_simple(y + k * d->ys, 1, d->ys, 16, limit);
            } else {
                if (mx > 0) {
                    edge_normal(y, d->ys, 1, 16, limit + 4, il, th, 1);
                    edge_normal(u, d->uvs, 1, 8, limit + 4, il, th, 1);
                    edge_normal(v, d->uvs, 1, 8, limit + 4, il, th, 1);
                }
                if (inner) {
                    for (int k = 4; k < 16; k += 4)
                        edge_normal(y + k, d->ys, 1, 16, limit, il, th, 0);
                    edge_normal(u + 4, d->uvs, 1, 8, limit, il, th, 0);
                    edge_normal(v + 4, d->uvs, 1, 8, limit, il, th, 0);
                }
                if (my > 0) {
                    edge_normal(y, 1, d->ys, 16, limit + 4, il, th, 1);
                    edge_normal(u, 1, d->uvs, 8, limit + 4, il, th, 1);
                    edge_normal(v, 1, d->uvs, 8, limit + 4, il, th, 1);
                }
                if (inner) {
                    for (int k = 4; k < 16; k += 4)
                        edge_normal(y + k * d->ys, 1, d->ys, 16, limit, il, th, 0);
                    edge_normal(u + 4 * d->uvs, 1, d->uvs, 8, limit, il, th, 0);
                    edge_normal(v + 4 * d->uvs, 1, d->uvs, 8, limit, il, th, 0);
                }
            }
        }
}

/* ------------------------------------------------------------ header */
static int parse_header(vp8d *d, boold *b)
{
    bd_lit(b, 1);               /* colour space */
    bd_lit(b, 1);               /* clamping type */
    d->seg_enabled = bd_lit(b, 1);
    for (int i = 0; i < 3; i++)
        d->seg_prob[i] = 255;
    if (d->seg_enabled) {
        d->seg_update_map = bd_lit(b, 1);
        int update_data = bd_lit(b, 1);
        if (update_data) {
            d->seg_abs = bd_lit(b, 1);
            for (int i = 0; i < 4; i++)
                d->seg_q[i] = bd_lit(b, 1) ? bd_signed(b, 7) : 0;
            for (int i = 0; i < 4; i++)
                d->seg_lf[i] = bd_lit(b, 1) ? bd_signed(b, 6) : 0;
        }
        if (d->seg_update_map)
            for (int i = 0; i < 3; i++)
                d->seg_prob[i] = bd_lit(b, 1) ? (ii_u8)bd_lit(b, 8) : 255;
    }
    d->filter_type = bd_lit(b, 1) ? 1 : 2;
    d->filter_level = bd_lit(b, 6);
    d->sharpness = bd_lit(b, 3);
    d->lf_delta = bd_lit(b, 1);
    if (d->lf_delta && bd_lit(b, 1)) {
        for (int i = 0; i < 4; i++)
            if (bd_lit(b, 1))
                d->ref_delta[i] = bd_signed(b, 6);
        for (int i = 0; i < 4; i++)
            if (bd_lit(b, 1))
                d->mode_delta[i] = bd_signed(b, 6);
    }
    if (d->filter_level == 0)
        d->filter_type = 0;
    return 0;
}

static void parse_quant(vp8d *d, boold *b)
{
    int base = bd_lit(b, 7);
    int dy1dc = bd_lit(b, 1) ? bd_signed(b, 4) : 0;
    int dy2dc = bd_lit(b, 1) ? bd_signed(b, 4) : 0;
    int dy2ac = bd_lit(b, 1) ? bd_signed(b, 4) : 0;
    int duvdc = bd_lit(b, 1) ? bd_signed(b, 4) : 0;
    int duvac = bd_lit(b, 1) ? bd_signed(b, 4) : 0;
    for (int s = 0; s < 4; s++) {
        int q = base;
        if (d->seg_enabled) {
            q = d->seg_q[s];
            if (!d->seg_abs)
                q += base;
        }
#define CL(v, m) ((v) < 0 ? 0 : (v) > (m) ? (m) : (v))
        quant *m = &d->q[s];
        m->y1[0] = vp8_dc_q[CL(q + dy1dc, 127)];
        m->y1[1] = vp8_ac_q[CL(q, 127)];
        m->y2[0] = vp8_dc_q[CL(q + dy2dc, 127)] * 2;
        m->y2[1] = vp8_ac_q[CL(q + dy2ac, 127)] * 155 / 100;
        if (m->y2[1] < 8)
            m->y2[1] = 8;
        m->uv[0] = vp8_dc_q[CL(q + duvdc, 117)];
        m->uv[1] = vp8_ac_q[CL(q + duvac, 127)];
#undef CL
    }
}

/* ------------------------------------------------------------ frame */
int ii_vp8_decode(const ii_u8 *data, size_t n, ii_image *out)
{
    if (n < 10)
        return II_ECORRUPT;
    ii_u32 tag = data[0] | (data[1] << 8) | ((ii_u32)data[2] << 16);
    int key = !(tag & 1);
    ii_u32 part0 = tag >> 5;
    if (!key)
        return II_EUNSUPPORTED;
    if (data[3] != 0x9d || data[4] != 0x01 || data[5] != 0x2a)
        return II_ECORRUPT;
    int w = ii_rd16le(data + 6) & 0x3fff, h = ii_rd16le(data + 8) & 0x3fff;
    if (!w || !h)
        return II_ECORRUPT;
    data += 10;
    n -= 10;
    if (part0 > n)
        return II_ECORRUPT;
    vp8d *d = (vp8d *)ii_alloc(sizeof(vp8d));
    if (!d)
        return II_ENOMEM;
    d->w = w;
    d->h = h;
    d->mbw = (w + 15) / 16;
    d->mbh = (h + 15) / 16;
    int err = II_OK;
    boold b;
    bd_init(&b, data, part0);
    parse_header(d, &b);
    int lg = bd_lit(&b, 2);
    d->nparts = 1 << lg;
    const ii_u8 *pp = data + part0, *pend = data + n;
    const ii_u8 *sizes = pp;
    pp += 3 * (d->nparts - 1);
    if (pp > pend) {
        ii_free(d);
        return II_ECORRUPT;
    }
    for (int i = 0; i < d->nparts; i++) {
        size_t sz = i < d->nparts - 1 ? (sizes[i * 3] | (sizes[i * 3 + 1] << 8) | ((size_t)sizes[i * 3 + 2] << 16))
                                      : (size_t)(pend - pp);
        if (pp + sz > pend)
            sz = (size_t)(pend - pp);
        bd_init(&d->parts[i], pp, sz);
        pp += sz;
    }
    parse_quant(d, &b);
    bd_lit(&b, 1);              /* refresh entropy probs (key frames only) */
    ii_memcpy(d->coef, vp8_coef_default, sizeof d->coef);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++)
            for (int k = 0; k < 3; k++)
                for (int l = 0; l < 11; l++)
                    if (bd_bool(&b, vp8_coef_update[i][j][k][l]))
                        d->coef[i][j][k][l] = (ii_u8)bd_lit(&b, 8);
    d->skip_enabled = bd_lit(&b, 1);
    d->skip_prob = d->skip_enabled ? bd_lit(&b, 8) : 0;

    /* planes with a one-pixel border above/left for prediction context */
    d->ys = d->mbw * 16 + 1;
    d->uvs = d->mbw * 8 + 1;
    size_t ysz = (size_t)d->ys * (d->mbh * 16 + 1), uvsz = (size_t)d->uvs * (d->mbh * 8 + 1);
    ii_u8 *yb = (ii_u8 *)ii_alloc(ysz + 64), *ub = (ii_u8 *)ii_alloc(uvsz + 64), *vb = (ii_u8 *)ii_alloc(uvsz + 64);
    int nmb = d->mbw * d->mbh;
    d->mb_seg = (ii_u8 *)ii_alloc(nmb);
    d->mb_i4 = (ii_u8 *)ii_alloc(nmb);
    d->mb_inner = (ii_u8 *)ii_alloc(nmb);
    d->above_modes = (ii_u8 *)ii_alloc(d->mbw * 4);
    d->above_nz = (ii_u8 *)ii_alloc(d->mbw * 9);
    if (!yb || !ub || !vb || !d->mb_seg || !d->mb_i4 || !d->mb_inner || !d->above_modes || !d->above_nz) {
        err = II_ENOMEM;
        goto done;
    }
    d->y = yb + d->ys + 1;
    d->u = ub + d->uvs + 1;
    d->v = vb + d->uvs + 1;

    for (int my = 0; my < d->mbh && !err; my++) {
        boold *tb = &d->parts[my % d->nparts];
        ii_u8 left_modes[4] = { 0, 0, 0, 0 };
        ii_u8 left_nz[9];
        ii_memset(left_nz, 0, sizeof left_nz);
        for (int mx = 0; mx < d->mbw; mx++) {
            int idx = my * d->mbw + mx;
            int seg = 0;
            if (d->seg_enabled && d->seg_update_map)
                seg = !bd_bool(&b, d->seg_prob[0]) ? bd_bool(&b, d->seg_prob[1])
                                                    : 2 + bd_bool(&b, d->seg_prob[2]);
            d->mb_seg[idx] = (ii_u8)seg;
            int skip = d->skip_enabled ? bd_bool(&b, d->skip_prob) : 0;
            int ymode;
            ii_u8 bmodes[16];
            ii_u8 *am = d->above_modes + mx * 4;
            if (!bd_bool(&b, 145)) {
                ymode = B_PRED;
                for (int y = 0; y < 4; y++) {
                    int lm = left_modes[y];
                    for (int x = 0; x < 4; x++) {
                        const ii_u8 *prob = vp8_bmode_prob[am[x]][lm];
                        int i = bmode_tree[bd_bool(&b, prob[0])];
                        while (i > 0)
                            i = bmode_tree[2 * i + bd_bool(&b, prob[i])];
                        lm = -i;
                        am[x] = (ii_u8)lm;
                        bmodes[y * 4 + x] = (ii_u8)lm;
                    }
                    left_modes[y] = (ii_u8)lm;
                }
            } else {
                ymode = bd_bool(&b, 156) ? (bd_bool(&b, 128) ? TM_PRED : H_PRED)
                                         : (bd_bool(&b, 163) ? V_PRED : DC_PRED);
                for (int i = 0; i < 4; i++)
                    am[i] = left_modes[i] = (ii_u8)ymode;
            }
            int uvmode = !bd_bool(&b, 142) ? DC_PRED : !bd_bool(&b, 114) ? V_PRED : bd_bool(&b, 183) ? TM_PRED : H_PRED;
            d->mb_i4[idx] = ymode == B_PRED;

            /* residuals */
            short coeffs[25 * 16];
            ii_memset(coeffs, 0, sizeof coeffs);
            ii_u8 *anz = d->above_nz + mx * 9;
            quant *q = &d->q[seg];
            int any = 0;
            if (!skip) {
                int first;
                ii_u8 (*prob)[3][11];
                if (ymode != B_PRED) {
                    short dc[16];
                    ii_memset(dc, 0, sizeof dc);
                    int ctx = anz[8] + left_nz[8];
                    int nz = get_coeffs(tb, d->coef[1], ctx, q->y2, 0, dc);
                    anz[8] = left_nz[8] = nz > 0;
                    iwht(dc, coeffs);
                    first = 1;
                    prob = d->coef[0];
                } else {
                    first = 0;
                    prob = d->coef[3];
                }
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        int ctx = anz[x] + left_nz[y];
                        int nz = get_coeffs(tb, prob, ctx, q->y1, first, coeffs + (y * 4 + x) * 16);
                        anz[x] = left_nz[y] = nz > first;
                    }
                for (int c = 0; c < 2; c++)
                    for (int y = 0; y < 2; y++)
                        for (int x = 0; x < 2; x++) {
                            int ai = 4 + c * 2 + x, li = 4 + c * 2 + y;
                            int ctx = anz[ai] + left_nz[li];
                            int nz = get_coeffs(tb, d->coef[2], ctx, q->uv, 0, coeffs + (16 + c * 4 + y * 2 + x) * 16);
                            anz[ai] = left_nz[li] = nz > 0;
                        }
                for (int i = 0; i < 24 * 16; i++)
                    if (coeffs[i]) {
                        any = 1;
                        break;
                    }
            } else {
                for (int i = 0; i < 8; i++)
                    anz[i] = left_nz[i] = 0;
                if (ymode != B_PRED)
                    anz[8] = left_nz[8] = 0;
            }
            d->mb_inner[idx] = (ii_u8)any;

            /* reconstruction */
            int ys = d->ys, uvs = d->uvs;
            ii_u8 *yd = d->y + my * 16 * ys + mx * 16;
            ii_u8 *ud = d->u + my * 8 * uvs + mx * 8, *vd = d->v + my * 8 * uvs + mx * 8;
            /* edge context */
            ii_u8 top[16 + 4 + 1], left[16];
            ii_u8 *tp = top + 1;
            int corner;
            if (my == 0) {
                ii_memset(top, 127, sizeof top);
                corner = 127;
            } else {
                ii_memcpy(tp, yd - ys, 16);
                if (mx < d->mbw - 1)
                    ii_memcpy(tp + 16, yd - ys + 16, 4);
                else
                    ii_memset(tp + 16, yd[-ys + 15], 4);
                corner = mx == 0 ? 129 : yd[-ys - 1];
                top[0] = (ii_u8)corner;
            }
            if (mx == 0)
                ii_memset(left, 129, 16);
            else
                for (int i = 0; i < 16; i++)
                    left[i] = yd[i * ys - 1];
            if (my == 0 && mx > 0)
                top[0] = 127;
            if (ymode != B_PRED) {
                pred_block(yd, ys, 16, ymode, tp, left, top[0], my > 0, mx > 0);
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++)
                        idct_add(coeffs + (y * 4 + x) * 16, yd + y * 4 * ys + x * 4, ys);
            } else {
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        ii_u8 e[9], l[4];
                        ii_u8 *bd = yd + y * 4 * ys + x * 4;
                        /* corner */
                        if (y == 0)
                            e[0] = x == 0 ? top[0] : tp[x * 4 - 1];
                        else
                            e[0] = x == 0 ? left[y * 4 - 1] : bd[-ys - 1];
                        /* above 8 */
                        for (int i = 0; i < 4; i++)
                            e[1 + i] = y == 0 ? tp[x * 4 + i] : bd[-ys + i];
                        for (int i = 0; i < 4; i++) {
                            if (y == 0)
                                e[5 + i] = tp[x * 4 + 4 + i];
                            else if (x == 3)
                                e[5 + i] = tp[16 + i];     /* the macroblock's above-right */
                            else
                                e[5 + i] = bd[-ys + 4 + i];
                        }
                        for (int i = 0; i < 4; i++)
                            l[i] = x == 0 ? left[y * 4 + i] : bd[i * ys - 1];
                        pred4(bd, ys, bmodes[y * 4 + x], e + 1, l);
                        idct_add(coeffs + (y * 4 + x) * 16, bd, ys);
                    }
            }
            /* chroma */
            for (int c = 0; c < 2; c++) {
                ii_u8 *cd = c ? vd : ud;
                ii_u8 ct[8], cl[8];
                int cc;
                if (my == 0) {
                    ii_memset(ct, 127, 8);
                    cc = 127;
                } else {
                    ii_memcpy(ct, cd - uvs, 8);
                    cc = mx == 0 ? 129 : cd[-uvs - 1];
                }
                if (mx == 0)
                    ii_memset(cl, 129, 8);
                else
                    for (int i = 0; i < 8; i++)
                        cl[i] = cd[i * uvs - 1];
                pred_block(cd, uvs, 8, uvmode, ct, cl, cc, my > 0, mx > 0);
                for (int y = 0; y < 2; y++)
                    for (int x = 0; x < 2; x++)
                        idct_add(coeffs + (16 + c * 4 + y * 2 + x) * 16, cd + y * 4 * uvs + x * 4, uvs);
            }
        }
    }
    if (d->filter_type)
        loop_filter(d);
    err = ii_image_new(out, w, h);
    if (!err) {
        /* YUV -> RGB (BT.601, studio range) with triangle-filtered chroma */
        int cw = (w + 1) / 2, chh = (h + 1) / 2;
        for (int y = 0; y < h; y++) {
            int cy0 = y >> 1, cy1 = (y & 1) ? cy0 + 1 : cy0 - 1;
            if (cy1 < 0) cy1 = 0;
            if (cy1 >= chh) cy1 = chh - 1;
            const ii_u8 *u0 = d->u + cy0 * d->uvs, *u1 = d->u + cy1 * d->uvs;
            const ii_u8 *v0 = d->v + cy0 * d->uvs, *v1 = d->v + cy1 * d->uvs;
            const ii_u8 *yr = d->y + y * d->ys;
            ii_u32 *o = out->px + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                int cx0 = x >> 1, cx1 = (x & 1) ? cx0 + 1 : cx0 - 1;
                if (cx1 < 0) cx1 = 0;
                if (cx1 >= cw) cx1 = cw - 1;
                int U = (9 * u0[cx0] + 3 * u0[cx1] + 3 * u1[cx0] + u1[cx1] + 8) >> 4;
                int V = (9 * v0[cx0] + 3 * v0[cx1] + 3 * v1[cx0] + v1[cx1] + 8) >> 4;
                int Y = (yr[x] - 16) * 76309;
                int r = (Y + 104597 * (V - 128) + 32768) >> 16;
                int g = (Y - 25690 * (U - 128) - 53281 * (V - 128) + 32768) >> 16;
                int bb = (Y + 132186 * (U - 128) + 32768) >> 16;
                o[x] = II_ARGB(255, ii_clamp255(r), ii_clamp255(g), ii_clamp255(bb));
            }
        }
    }
done:
    if (yb) ii_free(yb);
    if (ub) ii_free(ub);
    if (vb) ii_free(vb);
    if (d->mb_seg) ii_free(d->mb_seg);
    if (d->mb_i4) ii_free(d->mb_i4);
    if (d->mb_inner) ii_free(d->mb_inner);
    if (d->above_modes) ii_free(d->above_modes);
    if (d->above_nz) ii_free(d->above_nz);
    ii_free(d);
    return err;
}

/* ------------------------------------------------------------ container */
static void unfilter_alpha(ii_u8 *a, int w, int h, int method)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int pred;
            ii_u8 *p = a + y * w + x;
            if (x == 0 && y == 0)
                pred = 0;
            else if (y == 0)
                pred = p[-1];
            else if (x == 0)
                pred = p[-w];
            else if (method == 1)
                pred = p[-1];
            else if (method == 2)
                pred = p[-w];
            else
                pred = ii_clamp255(p[-1] + p[-w] - p[-w - 1]);
            *p = (ii_u8)(*p + pred);
        }
}

int ii_decode_webp(const ii_u8 *d, size_t n, ii_image *out)
{
    if (n < 16 || ii_memcmp_local(d, "RIFF", 4) || ii_memcmp_local(d + 8, "WEBP", 4))
        return II_EFORMAT;
    size_t riff = ii_rd32le(d + 4) + 8;
    if (riff < n)
        n = riff;
    size_t p = 12;
    const ii_u8 *alph = 0;
    size_t alph_len = 0;
    int err = II_ECORRUPT;
    while (p + 8 <= n) {
        const ii_u8 *ck = d + p;
        size_t len = ii_rd32le(ck + 4);
        const ii_u8 *body = ck + 8;
        if (len > n - p - 8)
            len = n - p - 8;
        if (!ii_memcmp_local(ck, "ALPH", 4)) {
            alph = body;
            alph_len = len;
        } else if (!ii_memcmp_local(ck, "VP8L", 4)) {
            return ii_vp8l_decode(body, len, out);
        } else if (!ii_memcmp_local(ck, "ANMF", 4) && len > 16) {
            /* first animation frame: its sub-chunks follow a 16-byte header;
             * decode it as a stand-alone image (offset ignored) */
            size_t q = 16;
            while (q + 8 <= len) {
                const ii_u8 *sc = body + q;
                size_t sl = ii_rd32le(sc + 4);
                if (sl > len - q - 8)
                    sl = len - q - 8;
                if (!ii_memcmp_local(sc, "ALPH", 4)) {
                    alph = sc + 8;
                    alph_len = sl;
                } else if (!ii_memcmp_local(sc, "VP8L", 4))
                    return ii_vp8l_decode(sc + 8, sl, out);
                else if (!ii_memcmp_local(sc, "VP8 ", 4)) {
                    body = sc + 8;
                    len = sl;
                    goto lossy;
                }
                q += 8 + sl + (sl & 1);
            }
        } else if (!ii_memcmp_local(ck, "VP8 ", 4)) {
        lossy:
            err = ii_vp8_decode(body, len, out);
            if (err || !alph || alph_len < 1)
                return err;
            {
                int hdr = alph[0], comp = hdr & 3, filt = (hdr >> 2) & 3;
                ii_u8 *a = (ii_u8 *)ii_alloc((size_t)out->w * out->h);
                if (!a)
                    return II_OK;   /* opaque rather than nothing */
                int ae = II_OK;
                if (comp == 0) {
                    size_t need = (size_t)out->w * out->h;
                    ii_memcpy(a, alph + 1, alph_len - 1 < need ? alph_len - 1 : need);
                } else if (comp == 1)
                    ae = ii_vp8l_decode_alpha(alph + 1, alph_len - 1, out->w, out->h, a);
                else
                    ae = II_EUNSUPPORTED;
                if (!ae) {
                    if (filt)
                        unfilter_alpha(a, out->w, out->h, filt);
                    for (size_t i = 0; i < (size_t)out->w * out->h; i++)
                        out->px[i] = (out->px[i] & 0xffffff) | ((ii_u32)a[i] << 24);
                } else
                    ii_trace("webp: alpha plane unreadable, image left opaque");
                ii_free(a);
            }
            return II_OK;
        }
        p += 8 + len + (len & 1);
    }
    return err;
}
