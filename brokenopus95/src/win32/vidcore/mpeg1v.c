/*
 * MPEG-1 video (ISO/IEC 11172-2) decoder: sequence / GOP / picture / slice /
 * macroblock layers, I, P, B and D pictures, half-pel motion compensation,
 * skipped macroblocks, and display-order reordering. The inverse DCT is an
 * integer separable Loeffler-Ligtenberg-Moschytz transform (13-bit
 * constants, two passes), exact enough for IEEE 1180 and reproduced bit for
 * bit by tools/mkvideo.py so the host check can compare exactly.
 */
#include "vidcore.h"

/* ------------------------------------------------------------------ tables */
const int mpv_rates[16][2] = { { 0, 1 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 }, { 30, 1 },
                               { 50, 1 }, { 60000, 1001 }, { 60, 1 }, { 30, 1 }, { 30, 1 }, { 30, 1 },
                               { 30, 1 }, { 30, 1 }, { 30, 1 }, { 30, 1 } };

static const vu8 zigzag[64] = { 0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

static const vu8 default_intra_q[64] = { 8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37,
                                         19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
                                         22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
                                         26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83 };

typedef struct {
    const char *code;
    int value;
} vlc_def;

/* macroblock_address_increment; 34 = escape, 35 = stuffing */
static const vlc_def mba_defs[] = {
    { "1", 1 },           { "011", 2 },          { "010", 3 },          { "0011", 4 },         { "0010", 5 },
    { "00011", 6 },       { "00010", 7 },        { "0000111", 8 },      { "0000110", 9 },      { "00001011", 10 },
    { "00001010", 11 },   { "00001001", 12 },    { "00001000", 13 },    { "00000111", 14 },    { "00000110", 15 },
    { "0000010111", 16 }, { "0000010110", 17 },  { "0000010101", 18 },  { "0000010100", 19 },  { "0000010011", 20 },
    { "0000010010", 21 }, { "00000100011", 22 }, { "00000100010", 23 }, { "00000100001", 24 }, { "00000100000", 25 },
    { "00000011111", 26 }, { "00000011110", 27 }, { "00000011101", 28 }, { "00000011100", 29 }, { "00000011011", 30 },
    { "00000011010", 31 }, { "00000011001", 32 }, { "00000011000", 33 }, { "00000001000", 34 }, { "00000001111", 35 },
    { 0, 0 }
};

/* macroblock_type flags */
#define MB_QUANT 1
#define MB_FWD 2
#define MB_BWD 4
#define MB_PAT 8
#define MB_INTRA 16

static const vlc_def mbtype_i[] = { { "1", MB_INTRA }, { "01", MB_INTRA | MB_QUANT }, { 0, 0 } };
static const vlc_def mbtype_p[] = {
    { "1", MB_FWD | MB_PAT },  { "01", MB_PAT },         { "001", MB_FWD },
    { "00011", MB_INTRA },     { "00010", MB_QUANT | MB_FWD | MB_PAT }, { "00001", MB_QUANT | MB_PAT },
    { "000001", MB_QUANT | MB_INTRA }, { 0, 0 }
};
static const vlc_def mbtype_b[] = {
    { "10", MB_FWD | MB_BWD },           { "11", MB_FWD | MB_BWD | MB_PAT },
    { "010", MB_BWD },                   { "011", MB_BWD | MB_PAT },
    { "0010", MB_FWD },                  { "0011", MB_FWD | MB_PAT },
    { "00011", MB_INTRA },               { "00010", MB_QUANT | MB_FWD | MB_BWD | MB_PAT },
    { "000011", MB_QUANT | MB_FWD | MB_PAT }, { "000010", MB_QUANT | MB_BWD | MB_PAT },
    { "000001", MB_QUANT | MB_INTRA },   { 0, 0 }
};

static const vlc_def cbp_defs[] = {
    { "111", 60 },      { "1101", 4 },      { "1100", 8 },      { "1011", 16 },     { "1010", 32 },
    { "10011", 12 },    { "10010", 48 },    { "10001", 20 },    { "10000", 40 },    { "01111", 28 },
    { "01110", 44 },    { "01101", 52 },    { "01100", 56 },    { "01011", 1 },     { "01010", 61 },
    { "01001", 2 },     { "01000", 62 },    { "001111", 24 },   { "001110", 36 },   { "001101", 3 },
    { "001100", 63 },   { "0010111", 5 },   { "0010110", 9 },   { "0010101", 17 },  { "0010100", 33 },
    { "0010011", 6 },   { "0010010", 10 },  { "0010001", 18 },  { "0010000", 34 },  { "00011111", 7 },
    { "00011110", 11 }, { "00011101", 19 }, { "00011100", 35 }, { "00011011", 13 }, { "00011010", 49 },
    { "00011001", 21 }, { "00011000", 41 }, { "00010111", 14 }, { "00010110", 50 }, { "00010101", 22 },
    { "00010100", 42 }, { "00010011", 15 }, { "00010010", 51 }, { "00010001", 23 }, { "00010000", 43 },
    { "00001111", 25 }, { "00001110", 37 }, { "00001101", 26 }, { "00001100", 38 }, { "00001011", 29 },
    { "00001010", 45 }, { "00001001", 53 }, { "00001000", 57 }, { "00000111", 30 }, { "00000110", 46 },
    { "00000101", 54 }, { "00000100", 58 }, { "000000111", 31 }, { "000000110", 47 }, { "000000101", 55 },
    { "000000100", 59 }, { "000000011", 27 }, { "000000010", 39 }, { "000000001", 0 }, { 0, 0 }
};

/* motion_code magnitude (the sign bit follows every nonzero code) */
static const vlc_def mv_defs[] = {
    { "1", 0 },          { "01", 1 },         { "001", 2 },        { "0001", 3 },       { "000011", 4 },
    { "0000101", 5 },    { "0000100", 6 },    { "0000011", 7 },    { "000001011", 8 },  { "000001010", 9 },
    { "000001001", 10 }, { "0000010001", 11 }, { "0000010000", 12 }, { "0000001111", 13 }, { "0000001110", 14 },
    { "0000001101", 15 }, { "0000001100", 16 }, { 0, 0 }
};

static const vlc_def dcl_defs[] = { { "100", 0 },   { "00", 1 },      { "01", 2 },       { "101", 3 },       { "110", 4 },
                                    { "1110", 5 },  { "11110", 6 },   { "111110", 7 },   { "1111110", 8 },   { 0, 0 } };
static const vlc_def dcc_defs[] = { { "00", 0 },    { "01", 1 },      { "10", 2 },       { "110", 3 },       { "1110", 4 },
                                    { "11110", 5 }, { "111110", 6 },  { "1111110", 7 },  { "11111110", 8 },  { 0, 0 } };

/* DCT coefficients: value = run << 8 | level (sign bit follows); 0xFFFF escape, 0xFFFE end of block */
#define RL(r, l) (((r) << 8) | (l))
#define DCT_ESC 0xFFFF
#define DCT_EOB 0xFFFE
static const vlc_def dct_defs[] = {
    { "10", DCT_EOB },        { "11", RL(0, 1) },       { "011", RL(1, 1) },      { "0100", RL(0, 2) },
    { "0101", RL(2, 1) },     { "00101", RL(0, 3) },    { "00111", RL(3, 1) },    { "00110", RL(4, 1) },
    { "000110", RL(1, 2) },   { "000111", RL(5, 1) },   { "000101", RL(6, 1) },   { "000100", RL(7, 1) },
    { "0000110", RL(0, 4) },  { "0000100", RL(2, 2) },  { "0000111", RL(8, 1) },  { "0000101", RL(9, 1) },
    { "000001", DCT_ESC },
    { "00100110", RL(0, 5) }, { "00100001", RL(0, 6) }, { "00100101", RL(1, 3) }, { "00100100", RL(3, 2) },
    { "00100111", RL(10, 1) }, { "00100011", RL(11, 1) }, { "00100010", RL(12, 1) }, { "00100000", RL(13, 1) },
    { "0000001010", RL(0, 7) }, { "0000001100", RL(1, 4) }, { "0000001011", RL(2, 3) }, { "0000001111", RL(4, 2) },
    { "0000001001", RL(5, 2) }, { "0000001110", RL(14, 1) }, { "0000001101", RL(15, 1) }, { "0000001000", RL(16, 1) },
    { "000000011101", RL(0, 8) }, { "000000011000", RL(0, 9) }, { "000000010011", RL(0, 10) },
    { "000000010000", RL(0, 11) }, { "000000011011", RL(1, 5) }, { "000000010100", RL(2, 4) },
    { "000000011100", RL(3, 3) }, { "000000010010", RL(4, 3) }, { "000000011110", RL(6, 2) },
    { "000000010101", RL(7, 2) }, { "000000010001", RL(8, 2) }, { "000000011111", RL(17, 1) },
    { "000000011010", RL(18, 1) }, { "000000011001", RL(19, 1) }, { "000000010111", RL(20, 1) },
    { "000000010110", RL(21, 1) },
    { "0000000011010", RL(0, 12) }, { "0000000011001", RL(0, 13) }, { "0000000011000", RL(0, 14) },
    { "0000000010111", RL(0, 15) }, { "0000000010110", RL(1, 6) }, { "0000000010101", RL(1, 7) },
    { "0000000010100", RL(2, 5) }, { "0000000010011", RL(3, 4) }, { "0000000010010", RL(5, 3) },
    { "0000000010001", RL(9, 2) }, { "0000000010000", RL(10, 2) }, { "0000000011111", RL(22, 1) },
    { "0000000011110", RL(23, 1) }, { "0000000011101", RL(24, 1) }, { "0000000011100", RL(25, 1) },
    { "0000000011011", RL(26, 1) },
    { "00000000011111", RL(0, 16) }, { "00000000011110", RL(0, 17) }, { "00000000011101", RL(0, 18) },
    { "00000000011100", RL(0, 19) }, { "00000000011011", RL(0, 20) }, { "00000000011010", RL(0, 21) },
    { "00000000011001", RL(0, 22) }, { "00000000011000", RL(0, 23) }, { "00000000010111", RL(0, 24) },
    { "00000000010110", RL(0, 25) }, { "00000000010101", RL(0, 26) }, { "00000000010100", RL(0, 27) },
    { "00000000010011", RL(0, 28) }, { "00000000010010", RL(0, 29) }, { "00000000010001", RL(0, 30) },
    { "00000000010000", RL(0, 31) },
    { "000000000011000", RL(0, 32) }, { "000000000010111", RL(0, 33) }, { "000000000010110", RL(0, 34) },
    { "000000000010101", RL(0, 35) }, { "000000000010100", RL(0, 36) }, { "000000000010011", RL(0, 37) },
    { "000000000010010", RL(0, 38) }, { "000000000010001", RL(0, 39) }, { "000000000010000", RL(0, 40) },
    { "000000000011111", RL(1, 8) }, { "000000000011110", RL(1, 9) }, { "000000000011101", RL(1, 10) },
    { "000000000011100", RL(1, 11) }, { "000000000011011", RL(1, 12) }, { "000000000011010", RL(1, 13) },
    { "000000000011001", RL(1, 14) },
    { "0000000000010011", RL(1, 15) }, { "0000000000010010", RL(1, 16) }, { "0000000000010001", RL(1, 17) },
    { "0000000000010000", RL(1, 18) }, { "0000000000010100", RL(6, 3) }, { "0000000000011010", RL(11, 2) },
    { "0000000000011001", RL(12, 2) }, { "0000000000011000", RL(13, 2) }, { "0000000000010111", RL(14, 2) },
    { "0000000000010110", RL(15, 2) }, { "0000000000010101", RL(16, 2) }, { "0000000000011111", RL(27, 1) },
    { "0000000000011110", RL(28, 1) }, { "0000000000011101", RL(29, 1) }, { "0000000000011100", RL(30, 1) },
    { "0000000000011011", RL(31, 1) },
    { 0, 0 }
};

/* lookup tables indexed by the next `bits` bits: value << 5 | length (0 length = invalid) */
typedef struct {
    int bits;
    vu32 *t;
} vlc_table;

static vlc_table t_mba, t_mbi, t_mbp, t_mbb, t_cbp, t_mv, t_dcl, t_dcc, t_dct;
static volatile int tables_built;

static int build(vlc_table *vt, const vlc_def *defs, int bits)
{
    vt->bits = bits;
    vt->t = vc_malloc(sizeof(vu32) << bits);
    if (!vt->t)
        return 0;
    for (const vlc_def *d = defs; d->code; d++) {
        int len = 0;
        vu32 code = 0;
        for (const char *c = d->code; *c; c++, len++)
            code = (code << 1) | (*c == '1');
        int fill = bits - len;
        vu32 base = code << fill;
        for (vu32 i = 0; i < (1u << fill); i++)
            vt->t[base + i] = ((vu32)d->value << 5) | len;
    }
    return 1;
}

static int build_tables(void)
{
    if (tables_built)
        return 1;
    if (!build(&t_mba, mba_defs, 11) || !build(&t_mbi, mbtype_i, 2) || !build(&t_mbp, mbtype_p, 6) ||
        !build(&t_mbb, mbtype_b, 6) || !build(&t_cbp, cbp_defs, 9) || !build(&t_mv, mv_defs, 10) ||
        !build(&t_dcl, dcl_defs, 7) || !build(&t_dcc, dcc_defs, 8) || !build(&t_dct, dct_defs, 16))
        return 0;
    tables_built = 1;
    return 1;
}

/* ------------------------------------------------------------------ bit reader */
typedef struct {
    const vu8 *buf;
    vu32 pos, end;              /* in bits */
} bitrd;

static inline vu32 br_peek(bitrd *b, int n)
{
    const vu8 *p = b->buf + (b->pos >> 3);
    vu32 v = VC_RB32(p);
    return (v << (b->pos & 7)) >> (32 - n);
}
static inline void br_skip(bitrd *b, int n) { b->pos += n; }
static inline vu32 br_get(bitrd *b, int n)
{
    vu32 v = br_peek(b, n);
    b->pos += n;
    return v;
}
static inline vu32 br_get_long(bitrd *b, int n)
{
    if (n <= 24)
        return br_get(b, n);
    vu32 hi = br_get(b, n - 16);
    return (hi << 16) | br_get(b, 16);
}
static inline int br_vlc(bitrd *b, const vlc_table *t)
{
    vu32 e = t->t[br_peek(b, t->bits)];
    int len = e & 31;
    if (!len)
        return -1;
    b->pos += len;
    return (int)(e >> 5);
}
static inline int br_left(bitrd *b) { return (int)b->end - (int)b->pos; }

/* ------------------------------------------------------------------ IDCT */
#define CONST_BITS 13
#define PASS1_BITS 2
#define DESCALE(x, n) (((x) + (1 << ((n)-1))) >> (n))

static void idct_int(vs32 *blk)
{
    vs32 *ws = blk;
    /* columns */
    for (int c = 0; c < 8; c++) {
        vs32 *in = blk + c;
        if (!in[8] && !in[16] && !in[24] && !in[32] && !in[40] && !in[48] && !in[56]) {
            vs32 dc = in[0] << PASS1_BITS;
            for (int r = 0; r < 8; r++)
                in[r * 8] = dc;
            continue;
        }
        vs32 z1, z2, z3, z4, z5, tmp0, tmp1, tmp2, tmp3, tmp10, tmp11, tmp12, tmp13;
        z2 = in[16];
        z3 = in[48];
        z1 = (z2 + z3) * 4433;
        tmp2 = z1 + z3 * -15137;
        tmp3 = z1 + z2 * 6270;
        z2 = in[0];
        z3 = in[32];
        tmp0 = (z2 + z3) << CONST_BITS;
        tmp1 = (z2 - z3) << CONST_BITS;
        tmp10 = tmp0 + tmp3;
        tmp13 = tmp0 - tmp3;
        tmp11 = tmp1 + tmp2;
        tmp12 = tmp1 - tmp2;
        tmp0 = in[56];
        tmp1 = in[40];
        tmp2 = in[24];
        tmp3 = in[8];
        z1 = tmp0 + tmp3;
        z2 = tmp1 + tmp2;
        z3 = tmp0 + tmp2;
        z4 = tmp1 + tmp3;
        z5 = (z3 + z4) * 9633;
        tmp0 *= 2446;
        tmp1 *= 16819;
        tmp2 *= 25172;
        tmp3 *= 12299;
        z1 *= -7373;
        z2 *= -20995;
        z3 *= -16069;
        z4 *= -3196;
        z3 += z5;
        z4 += z5;
        tmp0 += z1 + z3;
        tmp1 += z2 + z4;
        tmp2 += z2 + z3;
        tmp3 += z1 + z4;
        in[0] = DESCALE(tmp10 + tmp3, CONST_BITS - PASS1_BITS);
        in[56] = DESCALE(tmp10 - tmp3, CONST_BITS - PASS1_BITS);
        in[8] = DESCALE(tmp11 + tmp2, CONST_BITS - PASS1_BITS);
        in[48] = DESCALE(tmp11 - tmp2, CONST_BITS - PASS1_BITS);
        in[16] = DESCALE(tmp12 + tmp1, CONST_BITS - PASS1_BITS);
        in[40] = DESCALE(tmp12 - tmp1, CONST_BITS - PASS1_BITS);
        in[24] = DESCALE(tmp13 + tmp0, CONST_BITS - PASS1_BITS);
        in[32] = DESCALE(tmp13 - tmp0, CONST_BITS - PASS1_BITS);
    }
    /* rows */
    for (int r = 0; r < 8; r++) {
        vs32 *in = ws + r * 8;
        if (!in[1] && !in[2] && !in[3] && !in[4] && !in[5] && !in[6] && !in[7]) {
            vs32 dc = DESCALE(in[0], PASS1_BITS + 3);
            for (int c = 0; c < 8; c++)
                in[c] = dc;
            continue;
        }
        vs32 z1, z2, z3, z4, z5, tmp0, tmp1, tmp2, tmp3, tmp10, tmp11, tmp12, tmp13;
        z2 = in[2];
        z3 = in[6];
        z1 = (z2 + z3) * 4433;
        tmp2 = z1 + z3 * -15137;
        tmp3 = z1 + z2 * 6270;
        tmp0 = (in[0] + in[4]) << CONST_BITS;
        tmp1 = (in[0] - in[4]) << CONST_BITS;
        tmp10 = tmp0 + tmp3;
        tmp13 = tmp0 - tmp3;
        tmp11 = tmp1 + tmp2;
        tmp12 = tmp1 - tmp2;
        tmp0 = in[7];
        tmp1 = in[5];
        tmp2 = in[3];
        tmp3 = in[1];
        z1 = tmp0 + tmp3;
        z2 = tmp1 + tmp2;
        z3 = tmp0 + tmp2;
        z4 = tmp1 + tmp3;
        z5 = (z3 + z4) * 9633;
        tmp0 *= 2446;
        tmp1 *= 16819;
        tmp2 *= 25172;
        tmp3 *= 12299;
        z1 *= -7373;
        z2 *= -20995;
        z3 *= -16069;
        z4 *= -3196;
        z3 += z5;
        z4 += z5;
        tmp0 += z1 + z3;
        tmp1 += z2 + z4;
        tmp2 += z2 + z3;
        tmp3 += z1 + z4;
        const int S = CONST_BITS + PASS1_BITS + 3;
        in[0] = DESCALE(tmp10 + tmp3, S);
        in[7] = DESCALE(tmp10 - tmp3, S);
        in[1] = DESCALE(tmp11 + tmp2, S);
        in[6] = DESCALE(tmp11 - tmp2, S);
        in[2] = DESCALE(tmp12 + tmp1, S);
        in[5] = DESCALE(tmp12 - tmp1, S);
        in[3] = DESCALE(tmp13 + tmp0, S);
        in[4] = DESCALE(tmp13 - tmp0, S);
    }
}

/* ------------------------------------------------------------------ decoder state */
typedef struct {
    vu8 *y, *u, *v;
    int type, tref;
    int has_pts;
    vu64 pts;
} frame;

#define PTSQ 64

struct mpv_dec {
    /* stream buffer */
    vu8 *buf;
    vu32 len, cap, pos;
    int flushed;
    struct {
        vu32 off;
        vu64 pts;
    } ptsq[PTSQ];
    int nptsq;
    /* sequence */
    int have_seq;
    int w, h, mbw, mbh, ys, cs;
    int aspect, rate_code;
    vu8 intra_q[64], nonintra_q[64];    /* natural order */
    /* frames: two references and a B picture */
    frame fr[3];
    frame *fwd, *bwd, *cur;
    int nrefs;
    frame *pending;             /* decoded reference not yet output */
    int broken;                 /* B pictures before the first two references are dropped */
    int closed;                 /* current GOP is closed: its leading B pictures only look backward */
    /* picture being decoded */
    int ptype, fpel_f, fcode_f, fpel_b, fcode_b;
    int qscale;
    int dc_pred[3];
    int mv_f[2], mv_b[2];       /* predictors */
    int last_mb_type, last_mvf[2], last_mvb[2];
    int past_intra;
    vs32 blk[64];
    mpv_picture out;
    int eos;
};

mpv_dec *mpv_open(void)
{
    if (!build_tables())
        return NULL;
    mpv_dec *d = vc_malloc(sizeof *d);
    if (!d)
        return NULL;
    memcpy(d->intra_q, default_intra_q, 64);
    memset(d->nonintra_q, 16, 64);
    return d;
}

static void free_frames(mpv_dec *d)
{
    for (int i = 0; i < 3; i++) {
        vc_free(d->fr[i].y);
        d->fr[i].y = d->fr[i].u = d->fr[i].v = NULL;
    }
}

void mpv_close(mpv_dec *d)
{
    if (!d)
        return;
    free_frames(d);
    vc_free(d->buf);
    vc_free(d);
}

void mpv_reset(mpv_dec *d)
{
    d->len = d->pos = 0;
    d->nptsq = 0;
    d->nrefs = 0;
    d->fwd = d->bwd = NULL;
    d->pending = NULL;
    d->broken = 1;
    d->flushed = 0;
    d->eos = 0;
}

void mpv_feed(mpv_dec *d, const vu8 *data, vu32 len, int has_pts, vu64 pts)
{
    if (d->pos > 0 && (d->pos > d->len / 2 || d->len + len + 8 > d->cap)) {
        memmove(d->buf, d->buf + d->pos, d->len - d->pos);
        for (int i = 0; i < d->nptsq; i++)
            d->ptsq[i].off = d->ptsq[i].off >= d->pos ? d->ptsq[i].off - d->pos : 0;
        d->len -= d->pos;
        d->pos = 0;
    }
    if (d->len + len + 8 > d->cap) {
        vu32 nc = d->cap ? d->cap : 65536;
        while (nc < d->len + len + 8)
            nc *= 2;
        vu8 *nb = vc_malloc(nc);
        if (!nb)
            return;
        if (d->buf) {
            memcpy(nb, d->buf, d->len);
            vc_free(d->buf);
        }
        d->buf = nb;
        d->cap = nc;
    }
    if (has_pts) {
        if (d->nptsq == PTSQ) {
            memmove(d->ptsq, d->ptsq + 1, sizeof(d->ptsq[0]) * (PTSQ - 1));
            d->nptsq--;
        }
        d->ptsq[d->nptsq].off = d->len;
        d->ptsq[d->nptsq].pts = pts;
        d->nptsq++;
    }
    memcpy(d->buf + d->len, data, len);
    d->len += len;
    memset(d->buf + d->len, 0, 8);
    d->eos = 0;
}

void mpv_flush(mpv_dec *d) { d->flushed = 1; }

int mpv_info(mpv_dec *d, int *w, int *h, int *rn, int *rd, int *aspect)
{
    if (!d->have_seq)
        return 0;
    if (w) *w = d->w;
    if (h) *h = d->h;
    if (rn) *rn = mpv_rates[d->rate_code][0];
    if (rd) *rd = mpv_rates[d->rate_code][1];
    if (aspect) *aspect = d->aspect;
    return 1;
}

/* next start code at or after `from`: offset of the 00 00 01, or -1 */
static int find_sc(const vu8 *b, vu32 from, vu32 len)
{
    for (vu32 i = from; i + 3 < len + 0; i++) {
        if (b[i + 2] > 1)
            i += 2;
        else if (!b[i] && !b[i + 1] && b[i + 2] == 1)
            return (int)i;
    }
    return -1;
}

static int alloc_frames(mpv_dec *d)
{
    free_frames(d);
    int ysz = d->ys * d->mbh * 16, csz = d->cs * d->mbh * 8;
    for (int i = 0; i < 3; i++) {
        vu8 *m = vc_malloc(ysz + 2 * csz + 64);
        if (!m)
            return 0;
        memset(m, 16, ysz);
        memset(m + ysz, 128, 2 * csz);
        d->fr[i].y = m;
        d->fr[i].u = m + ysz;
        d->fr[i].v = m + ysz + csz;
    }
    d->nrefs = 0;
    d->fwd = d->bwd = NULL;
    d->pending = NULL;
    d->broken = 1;
    return 1;
}

static void parse_seq(mpv_dec *d, bitrd *b)
{
    int w = br_get(b, 12), h = br_get(b, 12);
    d->aspect = br_get(b, 4);
    d->rate_code = br_get(b, 4);
    br_get_long(b, 18);
    br_skip(b, 1);
    br_get(b, 10);
    br_skip(b, 1);
    if (br_get(b, 1)) {
        for (int i = 0; i < 64; i++)
            d->intra_q[zigzag[i]] = (vu8)br_get(b, 8);
    } else {
        memcpy(d->intra_q, default_intra_q, 64);
    }
    if (br_get(b, 1)) {
        for (int i = 0; i < 64; i++)
            d->nonintra_q[zigzag[i]] = (vu8)br_get(b, 8);
    } else {
        memset(d->nonintra_q, 16, 64);
    }
    if (!w || !h || w > 4096 || h > 4096)
        return;
    if (!d->have_seq || w != d->w || h != d->h) {
        d->w = w;
        d->h = h;
        d->mbw = (w + 15) / 16;
        d->mbh = (h + 15) / 16;
        d->ys = d->mbw * 16;
        d->cs = d->mbw * 8;
        if (!alloc_frames(d))
            return;
        d->have_seq = 1;
    }
}

/* ------------------------------------------------------------------ motion compensation */
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* predict a size x size block at plane position (x,y) from ref with half-pel vector (mx,my) */
static void predict(vu8 *dst, int ds, const vu8 *ref, int rs, int pw, int ph, int x, int y, int size, int mx, int my,
                    int avg)
{
    int sx = x + (mx >> 1), sy = y + (my >> 1), hx = mx & 1, hy = my & 1;
    vu8 tmp[16 * 16];
    vu8 *o = avg ? tmp : dst;
    int os = avg ? 16 : ds;
    if (sx < 0 || sy < 0 || sx + size + hx > pw || sy + size + hy > ph) {
        /* out of the picture (not allowed by the standard, but survive it) */
        for (int j = 0; j < size; j++)
            for (int i = 0; i < size; i++) {
                int x0 = clampi(sx + i, 0, pw - 1), x1 = clampi(sx + i + hx, 0, pw - 1);
                int y0 = clampi(sy + j, 0, ph - 1), y1 = clampi(sy + j + hy, 0, ph - 1);
                int v = ref[y0 * rs + x0] + ref[y0 * rs + x1] + ref[y1 * rs + x0] + ref[y1 * rs + x1];
                if (!hx && !hy)
                    v = ref[y0 * rs + x0];
                else if (hx && hy)
                    v = (v + 2) >> 2;
                else
                    v = (ref[y0 * rs + x0] + ref[y1 * rs + x1] + 1) >> 1;
                o[j * os + i] = (vu8)v;
            }
    } else {
        const vu8 *s = ref + sy * rs + sx;
        if (!hx && !hy) {
            for (int j = 0; j < size; j++, s += rs)
                memcpy(o + j * os, s, size);
        } else if (hx && !hy) {
            for (int j = 0; j < size; j++, s += rs)
                for (int i = 0; i < size; i++)
                    o[j * os + i] = (vu8)((s[i] + s[i + 1] + 1) >> 1);
        } else if (!hx && hy) {
            for (int j = 0; j < size; j++, s += rs)
                for (int i = 0; i < size; i++)
                    o[j * os + i] = (vu8)((s[i] + s[i + rs] + 1) >> 1);
        } else {
            for (int j = 0; j < size; j++, s += rs)
                for (int i = 0; i < size; i++)
                    o[j * os + i] = (vu8)((s[i] + s[i + 1] + s[i + rs] + s[i + rs + 1] + 2) >> 2);
        }
    }
    if (avg)
        for (int j = 0; j < size; j++)
            for (int i = 0; i < size; i++)
                dst[j * ds + i] = (vu8)((dst[j * ds + i] + tmp[j * 16 + i] + 1) >> 1);
}

static void predict_mb(mpv_dec *d, frame *ref, int mbx, int mby, int mx, int my, int avg)
{
    frame *c = d->cur;
    int pw = d->mbw * 16, ph = d->mbh * 16;
    predict(c->y + mby * 16 * d->ys + mbx * 16, d->ys, ref->y, d->ys, pw, ph, mbx * 16, mby * 16, 16, mx, my, avg);
    /* chroma vector: half the luma vector, truncated toward zero */
    int cmx = mx / 2, cmy = my / 2;
    predict(c->u + mby * 8 * d->cs + mbx * 8, d->cs, ref->u, d->cs, pw / 2, ph / 2, mbx * 8, mby * 8, 8, cmx, cmy, avg);
    predict(c->v + mby * 8 * d->cs + mbx * 8, d->cs, ref->v, d->cs, pw / 2, ph / 2, mbx * 8, mby * 8, 8, cmx, cmy, avg);
}

/* ------------------------------------------------------------------ blocks */
static inline vu8 *block_dst(mpv_dec *d, int mbx, int mby, int i, int *stride)
{
    frame *c = d->cur;
    if (i < 4) {
        *stride = d->ys;
        return c->y + (mby * 16 + (i >> 1) * 8) * d->ys + mbx * 16 + (i & 1) * 8;
    }
    *stride = d->cs;
    return (i == 4 ? c->u : c->v) + mby * 8 * d->cs + mbx * 8;
}

/* read one block's coefficients into d->blk (natural order, dequantised). returns 0 on error */
static int read_block(mpv_dec *d, bitrd *b, int i, int intra)
{
    vs32 *blk = d->blk;
    memset(blk, 0, sizeof d->blk);
    int pos;
    if (intra) {
        int size = br_vlc(b, i < 4 ? &t_dcl : &t_dcc);
        if (size < 0)
            return 0;
        int diff = 0;
        if (size) {
            diff = br_get(b, size);
            if (diff < (1 << (size - 1)))
                diff = diff - (1 << size) + 1;
        }
        int comp = i < 4 ? 0 : i - 3;
        d->dc_pred[comp] += diff;
        blk[0] = d->dc_pred[comp] * 8;
        pos = 0;
        if (d->ptype == 4)
            return 1;
    } else {
        pos = -1;
        /* the first coefficient of a non-intra block: '1s' is run 0 level 1 */
        if (br_peek(b, 1)) {
            int s = br_get(b, 2) & 1;
            pos = 0;
            int q = d->nonintra_q[0];
            int v = ((2 * 1 + 1) * d->qscale * q) / 16;
            if (!(v & 1) && v)
                v -= 1;
            if (v > 2047)
                v = 2047;
            blk[0] = s ? -v : v;
        }
    }
    const vu8 *qm = intra ? d->intra_q : d->nonintra_q;
    for (;;) {
        vu32 e = t_dct.t[br_peek(b, 16)];
        int len = e & 31;
        if (!len)
            return 0;
        int val = e >> 5;
        b->pos += len;
        if (val == DCT_EOB)
            break;
        int run, level;
        if (val == DCT_ESC) {
            run = br_get(b, 6);
            level = br_get(b, 8);
            if (level == 0)
                level = br_get(b, 8);
            else if (level == 128)
                level = (int)br_get(b, 8) - 256;
            else if (level > 128)
                level -= 256;
        } else {
            run = val >> 8;
            level = val & 0xFF;
            if (br_get(b, 1))
                level = -level;
        }
        pos += run + 1;
        if (pos > 63)
            return 0;
        int n = zigzag[pos];
        int a = level < 0 ? -level : level;
        int v = intra ? (2 * a * d->qscale * qm[n]) / 16 : ((2 * a + 1) * d->qscale * qm[n]) / 16;
        if (!(v & 1) && v)
            v -= 1;
        if (v > 2047)
            v = 2047;
        blk[n] = level < 0 ? -v : v;
        if (br_left(b) < 0)
            return 0;
    }
    return 1;
}

static void put_block(vs32 *blk, vu8 *dst, int ds)
{
    idct_int(blk);
    for (int j = 0; j < 8; j++, dst += ds)
        for (int i = 0; i < 8; i++)
            dst[i] = (vu8)vc_clamp255(blk[j * 8 + i]);
}

static void add_block(vs32 *blk, vu8 *dst, int ds)
{
    idct_int(blk);
    for (int j = 0; j < 8; j++, dst += ds)
        for (int i = 0; i < 8; i++)
            dst[i] = (vu8)vc_clamp255(dst[i] + blk[j * 8 + i]);
}

static int decode_mv(bitrd *b, int fcode, int *pred)
{
    int rsize = fcode - 1, f = 1 << rsize;
    int code = br_vlc(b, &t_mv);
    if (code < 0)
        return 0;
    if (code) {
        if (br_get(b, 1))
            code = -code;
    }
    int delta;
    if (f == 1 || code == 0) {
        delta = code;
    } else {
        int r = br_get(b, rsize);
        int a = code < 0 ? -code : code;
        delta = ((a - 1) << rsize) + r + 1;
        if (code < 0)
            delta = -delta;
    }
    int v = *pred + delta;
    if (v < -16 * f)
        v += 32 * f;
    else if (v > 16 * f - 1)
        v -= 32 * f;
    *pred = v;
    return 1;
}

static void skip_mb(mpv_dec *d, int addr)
{
    int mbx = addr % d->mbw, mby = addr / d->mbw;
    if (mby >= d->mbh)
        return;
    if (d->ptype == 2) {
        predict_mb(d, d->fwd, mbx, mby, 0, 0, 0);
    } else if (d->ptype == 3) {
        int t = d->last_mb_type;
        int fx = d->fpel_f ? d->last_mvf[0] << 1 : d->last_mvf[0], fy = d->fpel_f ? d->last_mvf[1] << 1 : d->last_mvf[1];
        int bx = d->fpel_b ? d->last_mvb[0] << 1 : d->last_mvb[0], by = d->fpel_b ? d->last_mvb[1] << 1 : d->last_mvb[1];
        if (t & MB_FWD) {
            predict_mb(d, d->fwd, mbx, mby, fx, fy, 0);
            if (t & MB_BWD)
                predict_mb(d, d->bwd, mbx, mby, bx, by, 1);
        } else {
            predict_mb(d, d->bwd, mbx, mby, bx, by, 0);
        }
    }
}

static int decode_slice(mpv_dec *d, bitrd *b, int row)
{
    d->qscale = br_get(b, 5);
    while (br_get(b, 1))
        br_skip(b, 8);
    int addr = (row - 1) * d->mbw - 1;
    d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 128;
    d->mv_f[0] = d->mv_f[1] = d->mv_b[0] = d->mv_b[1] = 0;
    d->past_intra = -2;
    d->last_mb_type = MB_FWD;
    d->last_mvf[0] = d->last_mvf[1] = d->last_mvb[0] = d->last_mvb[1] = 0;
    int first = 1;
    const vlc_table *mbt = d->ptype == 1 || d->ptype == 4 ? &t_mbi : d->ptype == 2 ? &t_mbp : &t_mbb;
    while (br_left(b) > 0) {
        if (!first && br_peek(b, 23) == 0)
            break;          /* next start code */
        int inc = 0;
        for (;;) {
            int v = br_vlc(b, &t_mba);
            if (v < 0)
                return 0;
            if (v == 35)
                continue;
            if (v == 34) {
                inc += 33;
                continue;
            }
            inc += v;
            break;
        }
        if (first) {
            addr += inc;
            first = 0;
        } else {
            /* skipped macroblocks */
            if (inc > 1 && (d->ptype == 1 || d->ptype == 4))
                return 0;       /* no skipping in intra pictures */
            for (int k = 1; k < inc; k++)
                skip_mb(d, addr + k);
            if (inc > 1) {
                d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 128;
                if (d->ptype == 2)
                    d->mv_f[0] = d->mv_f[1] = 0;
            }
            addr += inc;
        }
        int mbx = addr % d->mbw, mby = addr / d->mbw;
        if (mby >= d->mbh)
            return 0;
        int t = d->ptype == 4 ? MB_INTRA : br_vlc(b, mbt);
        if (t < 0)
            return 0;
        if (d->ptype == 4) {
            if (!br_get(b, 1))
                return 0;
        }
        if (t & MB_QUANT)
            d->qscale = br_get(b, 5);
        if (t & MB_INTRA) {
            if (addr - d->past_intra > 1)
                d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 128;
            d->past_intra = addr;
            d->mv_f[0] = d->mv_f[1] = 0;
            if (d->ptype == 3)
                d->mv_b[0] = d->mv_b[1] = 0;
            for (int i = 0; i < 6; i++) {
                if (!read_block(d, b, i, 1))
                    return 0;
                int ds;
                vu8 *dst = block_dst(d, mbx, mby, i, &ds);
                put_block(d->blk, dst, ds);
            }
            if (d->ptype == 4) {
                if (!br_get(b, 1))  /* end_of_macroblock */
                    return 0;
            }
            d->last_mb_type = t;
            continue;
        }
        d->dc_pred[0] = d->dc_pred[1] = d->dc_pred[2] = 128;
        if (t & MB_FWD) {
            if (!decode_mv(b, d->fcode_f, &d->mv_f[0]) || !decode_mv(b, d->fcode_f, &d->mv_f[1]))
                return 0;
        } else if (d->ptype == 2) {
            d->mv_f[0] = d->mv_f[1] = 0;
        }
        if (t & MB_BWD) {
            if (!decode_mv(b, d->fcode_b, &d->mv_b[0]) || !decode_mv(b, d->fcode_b, &d->mv_b[1]))
                return 0;
        }
        /* prediction */
        if (d->ptype == 2) {
            int mx = d->fpel_f ? d->mv_f[0] << 1 : d->mv_f[0], my = d->fpel_f ? d->mv_f[1] << 1 : d->mv_f[1];
            predict_mb(d, d->fwd, mbx, mby, mx, my, 0);
        } else {
            int fx = d->fpel_f ? d->mv_f[0] << 1 : d->mv_f[0], fy = d->fpel_f ? d->mv_f[1] << 1 : d->mv_f[1];
            int bx = d->fpel_b ? d->mv_b[0] << 1 : d->mv_b[0], by = d->fpel_b ? d->mv_b[1] << 1 : d->mv_b[1];
            if (t & MB_FWD) {
                predict_mb(d, d->fwd, mbx, mby, fx, fy, 0);
                if (t & MB_BWD)
                    predict_mb(d, d->bwd, mbx, mby, bx, by, 1);
            } else {
                predict_mb(d, d->bwd, mbx, mby, bx, by, 0);
            }
            d->last_mb_type = t;
            d->last_mvf[0] = d->mv_f[0];
            d->last_mvf[1] = d->mv_f[1];
            d->last_mvb[0] = d->mv_b[0];
            d->last_mvb[1] = d->mv_b[1];
        }
        int cbp = 0;
        if (t & MB_PAT) {
            cbp = br_vlc(b, &t_cbp);
            if (cbp < 0)
                return 0;
        }
        for (int i = 0; i < 6; i++) {
            if (!(cbp & (32 >> i)))
                continue;
            if (!read_block(d, b, i, 0))
                return 0;
            int ds;
            vu8 *dst = block_dst(d, mbx, mby, i, &ds);
            add_block(d->blk, dst, ds);
        }
    }
    return 1;
}

/* decode the picture whose header is at d->buf[start] (after the 00 00 01 00), up to `end` */
static int decode_picture(mpv_dec *d, vu32 start, vu32 end, int skip_b, int *skipped)
{
    bitrd b = { d->buf, (start + 4) * 8, end * 8 };
    int tref = br_get(&b, 10);
    int type = br_get(&b, 3);
    br_get(&b, 16);
    *skipped = 0;
    if (type < 1 || type > 4)
        return 0;
    d->ptype = type;
    if (type == 2 || type == 3) {
        d->fpel_f = br_get(&b, 1);
        d->fcode_f = br_get(&b, 3);
        if (!d->fcode_f)
            return 0;
    }
    if (type == 3) {
        d->fpel_b = br_get(&b, 1);
        d->fcode_b = br_get(&b, 3);
        if (!d->fcode_b)
            return 0;
    }
    /* references present? */
    if (type == 2 && d->nrefs < 1)
        return 0;
    if (type == 3 && (d->nrefs < 2 || d->broken)) {
        if (d->nrefs < 1 || !d->closed) {
            *skipped = 1;
            return 0;
        }
        if (!d->fwd)
            d->fwd = d->bwd;
    }
    if (type == 3 && skip_b) {
        *skipped = 1;
        return 1;
    }
    /* choose the target frame */
    if (type == 3) {
        for (int i = 0; i < 3; i++)
            if (&d->fr[i] != d->fwd && &d->fr[i] != d->bwd) {
                d->cur = &d->fr[i];
                break;
            }
    } else {
        /* the new reference replaces the older one */
        frame *t = NULL;
        for (int i = 0; i < 3; i++)
            if (&d->fr[i] != d->bwd && &d->fr[i] != d->pending) {
                t = &d->fr[i];
                if (&d->fr[i] != d->fwd)
                    break;
            }
        if (!t)
            return 0;
        d->cur = t;
        /* in a P picture the forward reference is the most recent reference */
        if (type == 2)
            d->fwd = d->bwd;
    }
    d->cur->type = type;
    d->cur->tref = tref;
    /* slices */
    vu32 p = start + 4;
    for (;;) {
        int sc = find_sc(d->buf, p, end);
        if (sc < 0)
            break;
        int code = d->buf[sc + 3];
        if (code >= 1 && code <= 0xAF) {
            bitrd sb = { d->buf, (sc + 4) * 8, end * 8 };
            decode_slice(d, &sb, code);
            p = (sb.pos >> 3) > (vu32)sc + 4 ? (sb.pos >> 3) : (vu32)sc + 4;
            if (p > end)
                p = end;
        } else {
            p = sc + 4;
        }
    }
    return 1;
}

/* the PTS that belongs to a picture starting at `off` */
static int take_pts(mpv_dec *d, vu32 off, vu64 *pts)
{
    int found = -1;
    int n = 0;
    while (n < d->nptsq && d->ptsq[n].off <= off)
        found = n++;
    if (found < 0)
        return 0;
    *pts = d->ptsq[found].pts;
    memmove(d->ptsq, d->ptsq + n, sizeof(d->ptsq[0]) * (d->nptsq - n));
    d->nptsq -= n;
    return 1;
}

static mpv_picture *emit(mpv_dec *d, frame *f)
{
    mpv_picture *o = &d->out;
    o->y = f->y;
    o->u = f->u;
    o->v = f->v;
    o->ys = d->ys;
    o->cs = d->cs;
    o->w = d->w;
    o->h = d->h;
    o->type = f->type;
    o->temporal_ref = f->tref;
    o->pts_valid = f->has_pts;
    o->pts = f->pts;
    return o;
}

mpv_picture *mpv_next(mpv_dec *d, int skip_b)
{
    for (;;) {
        int sc = find_sc(d->buf, d->pos, d->len);
        if (sc < 0) {
            if (d->flushed) {
                d->pos = d->len;
                if (d->pending) {
                    frame *f = d->pending;
                    d->pending = NULL;
                    return emit(d, f);
                }
                return NULL;
            }
            if (d->len > 3)
                d->pos = d->len - 3;
            return NULL;
        }
        d->pos = sc;
        int code = d->buf[sc + 3];
        if (code == 0xB3) {         /* sequence header */
            if (d->len - sc < 12 + 128 + 8 && !d->flushed) {
                /* make sure the matrices are here */
                int nx = find_sc(d->buf, sc + 4, d->len);
                if (nx < 0)
                    return NULL;
            }
            bitrd b = { d->buf, (sc + 4) * 8, d->len * 8 };
            parse_seq(d, &b);
            d->pos = sc + 4;
            continue;
        }
        if (code == 0xB8) {         /* GOP */
            bitrd b = { d->buf, (sc + 4) * 8, d->len * 8 };
            br_get_long(&b, 25);
            int closed = br_get(&b, 1), broken = br_get(&b, 1);
            if (broken)
                d->broken = 1;
            d->closed = closed && !broken;
            d->pos = sc + 4;
            continue;
        }
        if (code == 0xB7) {         /* sequence end */
            d->pos = sc + 4;
            if (d->pending) {
                frame *f = d->pending;
                d->pending = NULL;
                return emit(d, f);
            }
            continue;
        }
        if (code != 0x00 || !d->have_seq) {
            d->pos = sc + 4;
            continue;
        }
        /* a picture: find its end (the next picture / GOP / sequence start code) */
        int end = -1;
        vu32 q = sc + 4;
        for (;;) {
            int n = find_sc(d->buf, q, d->len);
            if (n < 0)
                break;
            int c = d->buf[n + 3];
            if (c == 0x00 || c == 0xB3 || c == 0xB7 || c == 0xB8 || c > 0xB9) {
                end = n;
                break;
            }
            q = n + 4;
        }
        if (end < 0) {
            if (!d->flushed)
                return NULL;
            end = d->len;
        }
        vu64 pts = 0;
        int has_pts = take_pts(d, sc, &pts);
        int skipped = 0;
        int type = (d->buf[sc + 5] >> 3) & 7;
        int ok = decode_picture(d, sc, end, skip_b, &skipped);
        d->pos = end;
        if (skipped) {
            if (type == 3 && skip_b && d->nrefs >= 1 && (!d->broken || d->closed)) {
                d->out.y = d->out.u = d->out.v = NULL;
                d->out.type = 3;
                d->out.pts_valid = has_pts;
                d->out.pts = pts;
                d->out.w = d->w;
                d->out.h = d->h;
                return &d->out;
            }
            continue;
        }
        if (!ok)
            continue;
        d->cur->has_pts = has_pts;
        d->cur->pts = pts;
        if (d->cur->type == 3)
            return emit(d, d->cur);
        /* a new reference: the previous one is now due for display */
        frame *prev = d->pending;
        if (d->nrefs == 0 || d->cur->type == 1 || d->cur->type == 4) {
            d->fwd = d->bwd;
        }
        d->bwd = d->cur;
        if (d->nrefs < 2)
            d->nrefs++;
        if (d->nrefs >= 2)
            d->broken = 0;
        d->pending = d->cur;
        if (prev)
            return emit(d, prev);
    }
}
