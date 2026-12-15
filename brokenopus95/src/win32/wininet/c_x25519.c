/* X25519 (RFC 7748): the Montgomery ladder over GF(2^255 - 19).
 *
 * A field element is sixteen signed 64-bit limbs of 16 bits each (limb i
 * weighs 2^(16 i)); products are carried back to about 16 bits a limb, and
 * 2^256 = 38 folds the high half down. The ladder swaps with masks, so the
 * sequence of operations does not depend on the scalar. */
#include "crypto.h"

typedef s64 fe[16];

static void fe_carry(fe t)
{
    for (int i = 0; i < 16; i++) {
        s64 c = t[i] >> 16;     /* arithmetic shift: floor division */
        t[i] -= c * 65536;
        if (i < 15)
            t[i + 1] += c;
        else
            t[0] += 38 * c;
    }
}

static void fe_add(fe o, const fe a, const fe b)
{
    for (int i = 0; i < 16; i++)
        o[i] = a[i] + b[i];
}

static void fe_sub(fe o, const fe a, const fe b)
{
    for (int i = 0; i < 16; i++)
        o[i] = a[i] - b[i];
}

static void fe_mul(fe o, const fe a, const fe b)
{
    s64 t[31];
    for (int i = 0; i < 31; i++)
        t[i] = 0;
    /* limbs stay within 32 bits between operations, so each product is one 32x32->64 multiply */
    for (int i = 0; i < 16; i++) {
        s32 ai = (s32)a[i];
        for (int j = 0; j < 16; j++)
            t[i + j] += (s64)ai * (s32)b[j];
    }
    for (int i = 0; i < 15; i++)
        t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++)
        o[i] = t[i];
    fe_carry(o);
    fe_carry(o);
}

static void fe_sq(fe o, const fe a) { fe_mul(o, a, a); }

static void fe_cswap(fe p, fe q, u32 bit)
{
    s64 m = -(s64)bit;
    for (int i = 0; i < 16; i++) {
        s64 t = m & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void fe_unpack(fe o, const u8 *s)
{
    for (int i = 0; i < 16; i++)
        o[i] = s[2 * i] + ((s64)s[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

/* fully reduce modulo p and store little-endian */
static void fe_pack(u8 *out, const fe n)
{
    fe t, m;
    for (int i = 0; i < 16; i++)
        t[i] = n[i];
    fe_carry(t);
    fe_carry(t);
    fe_carry(t);
    for (int pass = 0; pass < 2; pass++) {
        /* m = t - p, with borrows; keep m when no borrow came out of the top */
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        s64 b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        fe_cswap(t, m, (u32)(1 - b));
    }
    for (int i = 0; i < 16; i++) {
        out[2 * i] = (u8)t[i];
        out[2 * i + 1] = (u8)(t[i] >> 8);
    }
}

static void fe_inv(fe o, const fe a)
{
    fe c;
    for (int i = 0; i < 16; i++)
        c[i] = a[i];
    /* a^(p-2), p-2 = 2^255 - 21: every bit set except bits 2 and 4 */
    for (int bit = 253; bit >= 0; bit--) {
        fe_sq(c, c);
        if (bit != 2 && bit != 4)
            fe_mul(c, c, a);
    }
    for (int i = 0; i < 16; i++)
        o[i] = c[i];
}

void x25519(u8 out[32], const u8 scalar[32], const u8 point[32])
{
    u8 k[32];
    memcpy(k, scalar, 32);
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    fe x1, x2, z2, x3, z3, a, aa, b, bb, e, c, d, da, cb, t;
    static const fe a24 = { 0xdb41, 1 };    /* 121665 */
    fe_unpack(x1, point);
    for (int i = 0; i < 16; i++) {
        x2[i] = z3[i] = z2[i] = 0;
        x3[i] = x1[i];
    }
    x2[0] = 1;
    z3[0] = 1;
    u32 swap = 0;
    for (int pos = 254; pos >= 0; pos--) {
        u32 bit = (k[pos >> 3] >> (pos & 7)) & 1;
        swap ^= bit;
        fe_cswap(x2, x3, swap);
        fe_cswap(z2, z3, swap);
        swap = bit;
        fe_add(a, x2, z2);
        fe_sq(aa, a);
        fe_sub(b, x2, z2);
        fe_sq(bb, b);
        fe_sub(e, aa, bb);
        fe_add(c, x3, z3);
        fe_sub(d, x3, z3);
        fe_mul(da, d, a);
        fe_mul(cb, c, b);
        fe_add(t, da, cb);
        fe_sq(x3, t);
        fe_sub(t, da, cb);
        fe_sq(t, t);
        fe_mul(z3, x1, t);
        fe_mul(x2, aa, bb);
        fe_mul(t, a24, e);
        fe_add(t, aa, t);
        fe_mul(z2, e, t);
    }
    fe_cswap(x2, x3, swap);
    fe_cswap(z2, z3, swap);
    fe_inv(z2, z2);
    fe_mul(x2, x2, z2);
    fe_pack(out, x2);
    wipe(k, sizeof k);
}

void x25519_base(u8 out[32], const u8 scalar[32])
{
    static const u8 nine[32] = { 9 };
    x25519(out, scalar, nine);
}
