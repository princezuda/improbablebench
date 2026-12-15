/* ChaCha20, Poly1305 and their AEAD combination (RFC 8439). Poly1305 keeps
 * the accumulator in five 26-bit limbs so every product fits a 64-bit
 * integer; the final reduction selects with a mask. */
#include "crypto.h"

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define QR(a, b, c, d)                                                                                               \
    a += b; d ^= a; d = ROL(d, 16);                                                                                  \
    c += d; b ^= c; b = ROL(b, 12);                                                                                  \
    a += b; d ^= a; d = ROL(d, 8);                                                                                   \
    c += d; b ^= c; b = ROL(b, 7)

void chacha20_block(const u8 key[32], u32 counter, const u8 nonce[12], u8 out[64])
{
    u32 s[16], x[16];
    s[0] = 0x61707865;
    s[1] = 0x3320646e;
    s[2] = 0x79622d32;
    s[3] = 0x6b206574;
    for (int i = 0; i < 8; i++)
        s[4 + i] = ld32le(key + 4 * i);
    s[12] = counter;
    s[13] = ld32le(nonce);
    s[14] = ld32le(nonce + 4);
    s[15] = ld32le(nonce + 8);
    for (int i = 0; i < 16; i++)
        x[i] = s[i];
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++)
        st32le(out + 4 * i, x[i] + s[i]);
}

void chacha20_xor(const u8 key[32], u32 counter, const u8 nonce[12], const u8 *in, u8 *out, size_t n)
{
    u8 ks[64];
    while (n) {
        chacha20_block(key, counter++, nonce, ks);
        size_t k = n < 64 ? n : 64;
        for (size_t i = 0; i < k; i++)
            out[i] = in[i] ^ ks[i];
        in += k;
        out += k;
        n -= k;
    }
    wipe(ks, sizeof ks);
}

/* ------------------------------------------------------------------ Poly1305 */
void poly1305_init(poly1305_ctx *p, const u8 key[32])
{
    p->r[0] = ld32le(key + 0) & 0x3ffffff;
    p->r[1] = (ld32le(key + 3) >> 2) & 0x3ffff03;
    p->r[2] = (ld32le(key + 6) >> 4) & 0x3ffc0ff;
    p->r[3] = (ld32le(key + 9) >> 6) & 0x3f03fff;
    p->r[4] = (ld32le(key + 12) >> 8) & 0x00fffff;
    for (int i = 0; i < 5; i++)
        p->h[i] = 0;
    for (int i = 0; i < 4; i++)
        p->pad[i] = ld32le(key + 16 + 4 * i);
    p->n = 0;
}

static void poly_blocks(poly1305_ctx *p, const u8 *m, size_t n, u32 hibit)
{
    u32 r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    u32 s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    u32 h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
    while (n >= 16) {
        h0 += ld32le(m + 0) & 0x3ffffff;
        h1 += (ld32le(m + 3) >> 2) & 0x3ffffff;
        h2 += (ld32le(m + 6) >> 4) & 0x3ffffff;
        h3 += (ld32le(m + 9) >> 6) & 0x3ffffff;
        h4 += (ld32le(m + 12) >> 8) | hibit;
        u64 d0 = (u64)h0 * r0 + (u64)h1 * s4 + (u64)h2 * s3 + (u64)h3 * s2 + (u64)h4 * s1;
        u64 d1 = (u64)h0 * r1 + (u64)h1 * r0 + (u64)h2 * s4 + (u64)h3 * s3 + (u64)h4 * s2;
        u64 d2 = (u64)h0 * r2 + (u64)h1 * r1 + (u64)h2 * r0 + (u64)h3 * s4 + (u64)h4 * s3;
        u64 d3 = (u64)h0 * r3 + (u64)h1 * r2 + (u64)h2 * r1 + (u64)h3 * r0 + (u64)h4 * s4;
        u64 d4 = (u64)h0 * r4 + (u64)h1 * r3 + (u64)h2 * r2 + (u64)h3 * r1 + (u64)h4 * r0;
        u32 c = (u32)(d0 >> 26);
        h0 = (u32)d0 & 0x3ffffff;
        d1 += c;
        c = (u32)(d1 >> 26);
        h1 = (u32)d1 & 0x3ffffff;
        d2 += c;
        c = (u32)(d2 >> 26);
        h2 = (u32)d2 & 0x3ffffff;
        d3 += c;
        c = (u32)(d3 >> 26);
        h3 = (u32)d3 & 0x3ffffff;
        d4 += c;
        c = (u32)(d4 >> 26);
        h4 = (u32)d4 & 0x3ffffff;
        h0 += c * 5;
        c = h0 >> 26;
        h0 &= 0x3ffffff;
        h1 += c;
        m += 16;
        n -= 16;
    }
    p->h[0] = h0;
    p->h[1] = h1;
    p->h[2] = h2;
    p->h[3] = h3;
    p->h[4] = h4;
}

void poly1305_update(poly1305_ctx *p, const u8 *m, size_t n)
{
    if (p->n) {
        size_t k = 16 - p->n;
        if (k > n)
            k = n;
        memcpy(p->buf + p->n, m, k);
        p->n += (u32)k;
        m += k;
        n -= k;
        if (p->n < 16)
            return;
        poly_blocks(p, p->buf, 16, 1u << 24);
        p->n = 0;
    }
    size_t whole = n & ~(size_t)15;
    if (whole)
        poly_blocks(p, m, whole, 1u << 24);
    m += whole;
    n -= whole;
    if (n) {
        memcpy(p->buf, m, n);
        p->n = (u32)n;
    }
}

void poly1305_final(poly1305_ctx *p, u8 tag[16])
{
    if (p->n) {
        p->buf[p->n] = 1;
        for (u32 i = p->n + 1; i < 16; i++)
            p->buf[i] = 0;
        poly_blocks(p, p->buf, 16, 0);
    }
    u32 h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
    c = h1 >> 26; h1 &= 0x3ffffff;
    h2 += c; c = h2 >> 26; h2 &= 0x3ffffff;
    h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
    h1 += c;
    /* g = h + 5 - 2^130; keep g when it did not go negative */
    u32 g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    u32 g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    u32 g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    u32 g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    u32 g4 = h4 + c - (1u << 26);
    u32 mask = (g4 >> 31) - 1;      /* all ones when g4 >= 0 */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);
    /* to 4 x 32 bits, then add the pad modulo 2^128 */
    u32 w0 = h0 | (h1 << 26);
    u32 w1 = (h1 >> 6) | (h2 << 20);
    u32 w2 = (h2 >> 12) | (h3 << 14);
    u32 w3 = (h3 >> 18) | (h4 << 8);
    u64 f = (u64)w0 + p->pad[0];
    st32le(tag, (u32)f);
    f = (u64)w1 + p->pad[1] + (f >> 32);
    st32le(tag + 4, (u32)f);
    f = (u64)w2 + p->pad[2] + (f >> 32);
    st32le(tag + 8, (u32)f);
    f = (u64)w3 + p->pad[3] + (f >> 32);
    st32le(tag + 12, (u32)f);
    wipe(p, sizeof *p);
}

/* ------------------------------------------------------------------ AEAD */
static void aead_mac(const u8 key[32], const u8 nonce[12], const u8 *aad, size_t alen, const u8 *ct, size_t n,
                     u8 tag[16])
{
    u8 block[64], zero[16], lens[16];
    chacha20_block(key, 0, nonce, block);
    poly1305_ctx p;
    poly1305_init(&p, block);
    wipe(block, sizeof block);
    memset(zero, 0, 16);
    poly1305_update(&p, aad, alen);
    if (alen & 15)
        poly1305_update(&p, zero, 16 - (alen & 15));
    poly1305_update(&p, ct, n);
    if (n & 15)
        poly1305_update(&p, zero, 16 - (n & 15));
    st32le(lens, (u32)alen);
    st32le(lens + 4, (u32)((u64)alen >> 32));
    st32le(lens + 8, (u32)n);
    st32le(lens + 12, (u32)((u64)n >> 32));
    poly1305_update(&p, lens, 16);
    poly1305_final(&p, tag);
}

void chachapoly_seal(const u8 key[32], const u8 nonce[12], const u8 *aad, size_t alen, const u8 *in, size_t n,
                     u8 *out, u8 tag[16])
{
    chacha20_xor(key, 1, nonce, in, out, n);
    aead_mac(key, nonce, aad, alen, out, n, tag);
}

int chachapoly_open(const u8 key[32], const u8 nonce[12], const u8 *aad, size_t alen, const u8 *in, size_t n,
                    u8 *out, const u8 tag[16])
{
    u8 t[16];
    aead_mac(key, nonce, aad, alen, in, n, t);
    if (ct_memcmp(t, tag, 16))
        return -1;
    chacha20_xor(key, 1, nonce, in, out, n);
    return 0;
}
