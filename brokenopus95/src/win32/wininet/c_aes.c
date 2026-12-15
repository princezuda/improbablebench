/* AES (FIPS 197) encryption and GCM (NIST SP 800-38D).
 *
 * There are no tables indexed by secret data. SubBytes is computed rather
 * than looked up: up to 32 state bytes are transposed into eight bit planes
 * (plane b holds bit b of every byte), the multiplicative inverse in
 * GF(2^8) is taken as x^254 with bitsliced field multiplications, and the
 * affine map is a few plane XORs. ShiftRows is a fixed byte permutation and
 * MixColumns works on whole columns with a masked xtime. GHASH multiplies
 * bit by bit with masks instead of branches. */
#include "crypto.h"

/* 8x8 bit matrix transpose: bit (row r, col c) at 8r+c moves to 8c+r */
static u64 transpose8(u64 x)
{
    u64 t;
    t = (x ^ (x >> 7)) & 0x00AA00AA00AA00AAULL;
    x = x ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCULL;
    x = x ^ t ^ (t << 14);
    t = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ULL;
    x = x ^ t ^ (t << 28);
    return x;
}

static void to_planes(const u8 *in, u32 p[8])
{
    for (int b = 0; b < 8; b++)
        p[b] = 0;
    for (int g = 0; g < 4; g++) {
        u64 x = 0;
        for (int i = 0; i < 8; i++)
            x |= (u64)in[8 * g + i] << (8 * i);
        x = transpose8(x);
        for (int b = 0; b < 8; b++)
            p[b] |= (u32)((x >> (8 * b)) & 0xFF) << (8 * g);
    }
}

static void from_planes(const u32 p[8], u8 *out)
{
    for (int g = 0; g < 4; g++) {
        u64 x = 0;
        for (int b = 0; b < 8; b++)
            x |= (u64)((p[b] >> (8 * g)) & 0xFF) << (8 * b);
        x = transpose8(x);
        for (int i = 0; i < 8; i++)
            out[8 * g + i] = (u8)(x >> (8 * i));
    }
}

/* reduce a 15-plane product modulo x^8 + x^4 + x^3 + x + 1 */
static void gf_reduce(u32 t[15], u32 r[8])
{
    for (int k = 14; k >= 8; k--) {
        t[k - 4] ^= t[k];
        t[k - 5] ^= t[k];
        t[k - 7] ^= t[k];
        t[k - 8] ^= t[k];
    }
    for (int i = 0; i < 8; i++)
        r[i] = t[i];
}

static void gf_mul(const u32 a[8], const u32 b[8], u32 r[8])
{
    u32 t[15];
    for (int i = 0; i < 15; i++)
        t[i] = 0;
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++)
            t[i + j] ^= a[i] & b[j];
    gf_reduce(t, r);
}

static void gf_sq(const u32 a[8], u32 r[8])
{
    u32 t[15];
    for (int i = 0; i < 15; i++)
        t[i] = 0;
    for (int i = 0; i < 8; i++)
        t[2 * i] = a[i];
    gf_reduce(t, r);
}

/* SubBytes on the bit planes of 32 bytes */
static void sbox_planes(u32 x[8])
{
    u32 x2[8], x3[8], x6[8], x12[8], x15[8], t[8], x240[8], x252[8], inv[8];
    gf_sq(x, x2);
    gf_mul(x2, x, x3);
    gf_sq(x3, x6);
    gf_sq(x6, x12);
    gf_mul(x12, x3, x15);
    gf_sq(x15, t);          /* x^30 */
    gf_sq(t, t);            /* x^60 */
    gf_sq(t, t);            /* x^120 */
    gf_sq(t, x240);         /* x^240 */
    gf_mul(x240, x12, x252);
    gf_mul(x252, x2, inv);  /* x^254 = x^-1 (and 0 -> 0) */
    for (int i = 0; i < 8; i++) {
        u32 v = inv[i] ^ inv[(i + 4) & 7] ^ inv[(i + 5) & 7] ^ inv[(i + 6) & 7] ^ inv[(i + 7) & 7];
        if ((0x63 >> i) & 1)        /* public constant */
            v = ~v;
        x[i] = v;
    }
}

static void sub_bytes32(u8 s[32])
{
    u32 p[8];
    to_planes(s, p);
    sbox_planes(p);
    from_planes(p, s);
}

void aes_sbox_test(u8 out[256])
{
    u8 b[32];
    for (int k = 0; k < 256; k += 32) {
        for (int i = 0; i < 32; i++)
            b[i] = (u8)(k + i);
        sub_bytes32(b);
        memcpy(out + k, b, 32);
    }
}

static void shift_rows(u8 *s)
{
    u8 t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            t[r + 4 * c] = s[r + 4 * ((c + r) & 3)];
    memcpy(s, t, 16);
}

static u32 xt4(u32 w) { return ((w & 0x7f7f7f7fu) << 1) ^ (((w >> 7) & 0x01010101u) * 0x1b); }

static void mix_columns(u8 *s)
{
    for (int c = 0; c < 4; c++) {
        u32 a = ld32le(s + 4 * c);
        u32 r8 = (a >> 8) | (a << 24);
        u32 t = a ^ r8 ^ ((a >> 16) | (a << 16)) ^ ((a >> 24) | (a << 8));
        st32le(s + 4 * c, a ^ t ^ xt4(a ^ r8));
    }
}

static void add_key(u8 *s, const u8 *k)
{
    for (int i = 0; i < 16; i++)
        s[i] ^= k[i];
}

void aes_setkey(aes_key *k, const u8 *key, int keylen)
{
    int nk = keylen / 4;
    k->nr = nk + 6;
    int words = 4 * (k->nr + 1);
    u8 *w = k->rk;
    memcpy(w, key, keylen);
    u8 rcon = 1;
    for (int i = nk; i < words; i++) {
        u8 t[32];
        memset(t, 0, sizeof t);
        memcpy(t, w + 4 * (i - 1), 4);
        if (i % nk == 0) {
            u8 a = t[0];
            t[0] = t[1];
            t[1] = t[2];
            t[2] = t[3];
            t[3] = a;
            sub_bytes32(t);
            t[0] ^= rcon;
            rcon = (u8)((rcon << 1) ^ ((rcon >> 7) * 0x1b));
        } else if (nk > 6 && i % nk == 4) {
            sub_bytes32(t);
        }
        for (int j = 0; j < 4; j++)
            w[4 * i + j] = w[4 * (i - nk) + j] ^ t[j];
    }
}

void aes_encrypt2(const aes_key *k, const u8 in[32], u8 out[32])
{
    u8 s[32];
    memcpy(s, in, 32);
    add_key(s, k->rk);
    add_key(s + 16, k->rk);
    for (int r = 1; r <= k->nr; r++) {
        sub_bytes32(s);
        shift_rows(s);
        shift_rows(s + 16);
        if (r != k->nr) {
            mix_columns(s);
            mix_columns(s + 16);
        }
        add_key(s, k->rk + 16 * r);
        add_key(s + 16, k->rk + 16 * r);
    }
    memcpy(out, s, 32);
    wipe(s, sizeof s);
}

void aes_encrypt(const aes_key *k, const u8 in[16], u8 out[16])
{
    u8 b[32];
    memcpy(b, in, 16);
    memset(b + 16, 0, 16);
    aes_encrypt2(k, b, b);
    memcpy(out, b, 16);
    wipe(b, sizeof b);
}

/* ------------------------------------------------------------------ GCM */
static void gmul(u32 x[4], const u32 h[4])
{
    u32 z0 = 0, z1 = 0, z2 = 0, z3 = 0, v0 = h[0], v1 = h[1], v2 = h[2], v3 = h[3];
    for (int i = 0; i < 128; i++) {
        u32 m = 0u - ((x[i >> 5] >> (31 - (i & 31))) & 1);
        z0 ^= v0 & m;
        z1 ^= v1 & m;
        z2 ^= v2 & m;
        z3 ^= v3 & m;
        u32 lsb = 0u - (v3 & 1);
        v3 = (v3 >> 1) | (v2 << 31);
        v2 = (v2 >> 1) | (v1 << 31);
        v1 = (v1 >> 1) | (v0 << 31);
        v0 = (v0 >> 1) ^ (0xE1000000u & lsb);
    }
    x[0] = z0;
    x[1] = z1;
    x[2] = z2;
    x[3] = z3;
}

static void ghash(const gcm_ctx *g, u32 x[4], const u8 *p, size_t n)
{
    while (n) {
        u8 b[16];
        size_t k = n < 16 ? n : 16;
        memset(b, 0, 16);
        memcpy(b, p, k);
        for (int i = 0; i < 4; i++)
            x[i] ^= ld32be(b + 4 * i);
        gmul(x, g->h);
        p += k;
        n -= k;
    }
}

void gcm_init(gcm_ctx *g, const u8 *key, int keylen)
{
    u8 z[16];
    aes_setkey(&g->k, key, keylen);
    memset(z, 0, 16);
    aes_encrypt(&g->k, z, z);
    for (int i = 0; i < 4; i++)
        g->h[i] = ld32be(z + 4 * i);
}

static void make_j0(const gcm_ctx *g, const u8 *iv, size_t ivlen, u8 j0[16])
{
    if (ivlen == 12) {
        memcpy(j0, iv, 12);
        j0[12] = j0[13] = j0[14] = 0;
        j0[15] = 1;
        return;
    }
    u32 x[4] = { 0, 0, 0, 0 };
    ghash(g, x, iv, ivlen);
    u8 lb[16];
    memset(lb, 0, 16);
    st64be(lb + 8, (u64)ivlen * 8);
    ghash(g, x, lb, 16);
    for (int i = 0; i < 4; i++)
        st32be(j0 + 4 * i, x[i]);
}

static void inc32(u8 *c) { st32be(c + 12, ld32be(c + 12) + 1); }

static void gctr(const gcm_ctx *g, const u8 j0[16], const u8 *in, size_t n, u8 *out)
{
    u8 ctr[32], ks[32];
    memcpy(ctr, j0, 16);
    inc32(ctr);
    while (n) {
        memcpy(ctr + 16, ctr, 16);
        inc32(ctr + 16);
        aes_encrypt2(&g->k, ctr, ks);
        size_t k = n < 32 ? n : 32;
        for (size_t i = 0; i < k; i++)
            out[i] = in[i] ^ ks[i];
        in += k;
        out += k;
        n -= k;
        memcpy(ctr, ctr + 16, 16);
        inc32(ctr);
    }
    wipe(ks, sizeof ks);
}

static void gcm_tag(const gcm_ctx *g, const u8 j0[16], const u8 *aad, size_t alen, const u8 *ct, size_t n,
                    u8 tag[16])
{
    u32 x[4] = { 0, 0, 0, 0 };
    ghash(g, x, aad, alen);
    ghash(g, x, ct, n);
    u8 lb[16];
    st64be(lb, (u64)alen * 8);
    st64be(lb + 8, (u64)n * 8);
    ghash(g, x, lb, 16);
    u8 e[16];
    aes_encrypt(&g->k, j0, e);
    for (int i = 0; i < 4; i++)
        st32be(tag + 4 * i, x[i] ^ ld32be(e + 4 * i));
}

void gcm_seal(const gcm_ctx *g, const u8 *iv, size_t ivlen, const u8 *aad, size_t alen, const u8 *in, size_t n,
              u8 *out, u8 tag[16])
{
    u8 j0[16];
    make_j0(g, iv, ivlen, j0);
    gctr(g, j0, in, n, out);
    gcm_tag(g, j0, aad, alen, out, n, tag);
}

int gcm_open(const gcm_ctx *g, const u8 *iv, size_t ivlen, const u8 *aad, size_t alen, const u8 *in, size_t n,
             u8 *out, const u8 tag[16])
{
    u8 j0[16], t[16];
    make_j0(g, iv, ivlen, j0);
    gcm_tag(g, j0, aad, alen, in, n, t);
    if (ct_memcmp(t, tag, 16))
        return -1;
    gctr(g, j0, in, n, out);
    return 0;
}
