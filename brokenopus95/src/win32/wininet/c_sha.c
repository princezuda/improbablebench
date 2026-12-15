/* SHA-1, SHA-256, SHA-384, SHA-512 (FIPS 180-4), HMAC (RFC 2104), HKDF
 * (RFC 5869) and the TLS 1.2 PRF (RFC 5246 section 5). */
#include "crypto.h"

static const u32 K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static const u64 K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define ROL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define ROR64(x, n) (((x) >> (n)) | ((x) << (64 - (n))))

static void sha1_block(u32 *h, const u8 *p)
{
    u32 w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ld32be(p + 4 * i);
    for (int i = 16; i < 80; i++)
        w[i] = ROL32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        u32 f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        u32 t = ROL32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = ROL32(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void sha256_block(u32 *h, const u8 *p)
{
    u32 w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ld32be(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        u32 s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        u32 s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        u32 S1 = ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25);
        u32 ch = (e & f) ^ (~e & g);
        u32 t1 = hh + S1 + ch + K256[i] + w[i];
        u32 S0 = ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22);
        u32 mj = (a & b) ^ (a & c) ^ (b & c);
        u32 t2 = S0 + mj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

static void sha512_block(u64 *h, const u8 *p)
{
    u64 w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ld64be(p + 8 * i);
    for (int i = 16; i < 80; i++) {
        u64 s0 = ROR64(w[i - 15], 1) ^ ROR64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        u64 s1 = ROR64(w[i - 2], 19) ^ ROR64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u64 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 80; i++) {
        u64 S1 = ROR64(e, 14) ^ ROR64(e, 18) ^ ROR64(e, 41);
        u64 ch = (e & f) ^ (~e & g);
        u64 t1 = hh + S1 + ch + K512[i] + w[i];
        u64 S0 = ROR64(a, 28) ^ ROR64(a, 34) ^ ROR64(a, 39);
        u64 mj = (a & b) ^ (a & c) ^ (b & c);
        u64 t2 = S0 + mj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}

int hash_len(int alg)
{
    switch (alg) {
    case HASH_SHA1: return 20;
    case HASH_SHA256: return 32;
    case HASH_SHA384: return 48;
    case HASH_SHA512: return 64;
    }
    return 0;
}

int hash_block(int alg) { return alg == HASH_SHA384 || alg == HASH_SHA512 ? 128 : 64; }

void hash_init(hash_ctx *c, int alg)
{
    static const u32 i1[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    static const u32 i256[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    static const u64 i384[8] = { 0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL,
                                 0x152fecd8f70e5939ULL, 0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
                                 0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL };
    static const u64 i512[8] = { 0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
                                 0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
                                 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL };
    memset(c, 0, sizeof *c);
    c->alg = alg;
    switch (alg) {
    case HASH_SHA1: memcpy(c->h.h32, i1, sizeof i1); break;
    case HASH_SHA256: memcpy(c->h.h32, i256, sizeof i256); break;
    case HASH_SHA384: memcpy(c->h.h64, i384, sizeof i384); break;
    case HASH_SHA512: memcpy(c->h.h64, i512, sizeof i512); break;
    }
}

static void compress(hash_ctx *c, const u8 *p)
{
    switch (c->alg) {
    case HASH_SHA1: sha1_block(c->h.h32, p); break;
    case HASH_SHA256: sha256_block(c->h.h32, p); break;
    default: sha512_block(c->h.h64, p); break;
    }
}

void hash_update(hash_ctx *c, const void *data, size_t n)
{
    const u8 *p = data;
    u32 bs = (u32)hash_block(c->alg);
    c->len += n;
    if (c->n) {
        u32 k = bs - c->n;
        if (k > n)
            k = (u32)n;
        memcpy(c->buf + c->n, p, k);
        c->n += k;
        p += k;
        n -= k;
        if (c->n == bs) {
            compress(c, c->buf);
            c->n = 0;
        }
    }
    while (n >= bs) {
        compress(c, p);
        p += bs;
        n -= bs;
    }
    if (n) {
        memcpy(c->buf, p, n);
        c->n = (u32)n;
    }
}

void hash_final(hash_ctx *c, u8 *out)
{
    u32 bs = (u32)hash_block(c->alg);
    u32 lenbytes = bs == 128 ? 16 : 8;
    u64 bits = c->len * 8;
    c->buf[c->n++] = 0x80;
    if (c->n > bs - lenbytes) {
        memset(c->buf + c->n, 0, bs - c->n);
        compress(c, c->buf);
        c->n = 0;
    }
    memset(c->buf + c->n, 0, bs - c->n);
    st64be(c->buf + bs - 8, bits);
    if (bs == 128)
        st64be(c->buf + bs - 16, c->len >> 61);
    compress(c, c->buf);
    int hl = hash_len(c->alg);
    if (bs == 64) {
        for (int i = 0; i < hl / 4; i++)
            st32be(out + 4 * i, c->h.h32[i]);
    } else {
        for (int i = 0; i < hl / 8; i++)
            st64be(out + 8 * i, c->h.h64[i]);
    }
    wipe(c, sizeof *c);
}

void hash_once(int alg, const void *p, size_t n, u8 *out)
{
    hash_ctx c;
    hash_init(&c, alg);
    hash_update(&c, p, n);
    hash_final(&c, out);
}

/* ------------------------------------------------------------------ HMAC */
void hmac_init(hmac_ctx *h, int alg, const u8 *key, size_t klen)
{
    u8 k[128], pad[128];
    int bs = hash_block(alg);
    memset(k, 0, sizeof k);
    if (klen > (size_t)bs)
        hash_once(alg, key, klen, k);
    else if (klen)
        memcpy(k, key, klen);
    for (int i = 0; i < bs; i++)
        pad[i] = k[i] ^ 0x36;
    hash_init(&h->in, alg);
    hash_update(&h->in, pad, bs);
    for (int i = 0; i < bs; i++)
        pad[i] = k[i] ^ 0x5c;
    hash_init(&h->out, alg);
    hash_update(&h->out, pad, bs);
    wipe(k, sizeof k);
    wipe(pad, sizeof pad);
}

void hmac_update(hmac_ctx *h, const void *p, size_t n) { hash_update(&h->in, p, n); }

void hmac_final(hmac_ctx *h, u8 *out)
{
    u8 d[HASH_MAX];
    int hl = hash_len(h->in.alg);
    hash_final(&h->in, d);
    hash_update(&h->out, d, hl);
    hash_final(&h->out, out);
    wipe(d, sizeof d);
}

void hmac(int alg, const u8 *key, size_t klen, const void *msg, size_t mlen, u8 *out)
{
    hmac_ctx h;
    hmac_init(&h, alg, key, klen);
    hmac_update(&h, msg, mlen);
    hmac_final(&h, out);
}

/* ------------------------------------------------------------------ HKDF */
void hkdf_extract(int alg, const u8 *salt, size_t slen, const u8 *ikm, size_t ilen, u8 *prk)
{
    u8 zero[HASH_MAX];
    if (!salt || !slen) {
        memset(zero, 0, sizeof zero);
        salt = zero;
        slen = hash_len(alg);
    }
    hmac(alg, salt, slen, ikm, ilen, prk);
}

void hkdf_expand(int alg, const u8 *prk, size_t plen, const u8 *info, size_t ilen, u8 *out, size_t olen)
{
    u8 t[HASH_MAX];
    size_t tl = 0, hl = hash_len(alg);
    u8 ctr = 1;
    while (olen) {
        hmac_ctx h;
        hmac_init(&h, alg, prk, plen);
        hmac_update(&h, t, tl);
        if (ilen)
            hmac_update(&h, info, ilen);
        hmac_update(&h, &ctr, 1);
        hmac_final(&h, t);
        tl = hl;
        size_t k = olen < hl ? olen : hl;
        memcpy(out, t, k);
        out += k;
        olen -= k;
        ctr++;
    }
    wipe(t, sizeof t);
}

/* ------------------------------------------------------------------ TLS 1.2 PRF: P_hash(secret, label || seed) */
void tls12_prf(int alg, const u8 *secret, size_t slen, const char *label, const u8 *seed, size_t seedlen,
               u8 *out, size_t olen)
{
    u8 a[HASH_MAX], t[HASH_MAX];
    size_t ll = 0, hl = hash_len(alg);
    while (label[ll])
        ll++;
    /* A(1) = HMAC(secret, label || seed) */
    hmac_ctx h;
    hmac_init(&h, alg, secret, slen);
    hmac_update(&h, label, ll);
    hmac_update(&h, seed, seedlen);
    hmac_final(&h, a);
    while (olen) {
        hmac_init(&h, alg, secret, slen);
        hmac_update(&h, a, hl);
        hmac_update(&h, label, ll);
        hmac_update(&h, seed, seedlen);
        hmac_final(&h, t);
        size_t k = olen < hl ? olen : hl;
        memcpy(out, t, k);
        out += k;
        olen -= k;
        hmac(alg, secret, slen, a, hl, a);
    }
    wipe(a, sizeof a);
    wipe(t, sizeof t);
}
