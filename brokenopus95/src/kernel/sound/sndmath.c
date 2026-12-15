/*
 * Fixed-point helpers for the sound subsystem: a sine table, exponential
 * gain tables and base-2 logarithm/exponential. Tables are computed at boot
 * from series expansions in 64-bit integer arithmetic.
 */
#include "snd_int.h"

s16 snd_sine[1024];
u16 snd_atten_gain[256];
static u32 exp2_tab[257];           /* 2^(i/256) in Q30, i = 0..256 */

#define ONE_Q30         (1LL << 30)
#define ROOT256_2_Q30   1076653033ll    /* 2^(1/256) scaled by 2^30 */
#define PI_Q30          3373259426ll    /* pi scaled by 2^30 */

/* sin(k * pi / 512) for k = 0..256 (first quadrant), Q30, by a Horner-form
 * Taylor series up to x^11 (error < 1e-7 over the quadrant) */
static s64 quarter_sine_q30(u32 k)
{
    s64 x = PI_Q30 * (s64)k / 512;
    s64 x2 = (x * x) >> 30;
    static const int den[5] = { 110, 72, 42, 20, 6 };   /* (2n)(2n+1) from n = 5 down to 1 */
    s64 t = ONE_Q30;
    for (int i = 0; i < 5; i++)
        t = ONE_Q30 - ((x2 * t) >> 30) / den[i];
    return (x * t) >> 30;
}

void sndmath_init(void)
{
    s64 q[257];
    for (u32 k = 0; k <= 256; k++)
        q[k] = quarter_sine_q30(k);
    for (u32 i = 0; i < 1024; i++) {
        u32 j = i & 255;
        s64 v;
        switch (i >> 8) {
        case 0: v = q[j]; break;
        case 1: v = q[256 - j]; break;
        case 2: v = -q[j]; break;
        default: v = -q[256 - j]; break;
        }
        s64 s = (v * 32767 + (v >= 0 ? (1LL << 29) : -(1LL << 29))) >> 30;
        snd_sine[i] = (s16)s;
    }
    s64 v = ONE_Q30;
    for (int i = 0; i <= 256; i++) {
        exp2_tab[i] = (u32)v;
        v = (v * ROOT256_2_Q30 + (1LL << 29)) >> 30;
    }
    exp2_tab[256] = 0x80000000u;        /* exactly 2.0 */
    for (int i = 0; i < 256; i++)
        snd_atten_gain[i] = (u16)((exp2_tab[256 - i] + 0x8000) >> 16);
}

/* 2^(x / 65536), result in Q16 (so snd_exp2_q16(0) == 65536) */
u32 snd_exp2_q16(s32 x)
{
    s32 n = x >> 16;                    /* arithmetic shift: floor */
    u32 f = (u32)x & 0xFFFF;
    u32 i = f >> 8, r = f & 255;
    u64 m = exp2_tab[i] + (((u64)(exp2_tab[i + 1] - exp2_tab[i]) * r) >> 8);   /* Q30 in [1, 2) */
    s32 sh = 14 - n;                    /* Q30 -> Q16 is >> 14, times 2^n */
    if (sh >= 63)
        return 0;
    if (sh >= 0)
        return (u32)(m >> sh);
    if (-sh > 1)
        return 0xFFFFFFFFu;             /* saturate (>= 2^16 in value) */
    u64 r2 = m << (-sh);
    return r2 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)r2;
}

/* log2(v) in Q16 for v >= 1 */
s32 snd_log2_q16(u32 v)
{
    if (!v)
        return -(32 << 16);
    int msb = 31;
    while (!(v & (1u << msb)))
        msb--;
    u64 x = (u64)v << (31 - msb);       /* Q31 mantissa in [1, 2) */
    s32 r = msb << 16;
    for (int b = 15; b >= 0; b--) {
        x = (x * x) >> 31;              /* square: still Q31, now in [1, 4) */
        if (x >= (2ull << 31)) {
            x >>= 1;
            r |= 1 << b;
        }
    }
    return r;
}
