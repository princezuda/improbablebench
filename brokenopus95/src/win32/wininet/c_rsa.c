/* RSA public-key operations for signature verification (RFC 8017):
 * RSASSA-PKCS1-v1_5 and RSASSA-PSS with MGF1. Only public data goes
 * through here, so the modular exponentiation is a plain left-to-right
 * square-and-multiply over Montgomery products. Moduli up to 8192 bits. */
#include "crypto.h"

#define MAXW 256

typedef struct {
    int n;
    u32 m[MAXW], m0, rr[MAXW];
} mctx;

static u32 neg_inv32(u32 m0)
{
    u32 x = m0;
    for (int i = 0; i < 5; i++)
        x *= 2 - m0 * x;
    return 0u - x;
}

static void mmul(const mctx *c, u32 *r, const u32 *a, const u32 *b)
{
    int n = c->n;
    u32 t[MAXW + 2];
    for (int i = 0; i < n + 2; i++)
        t[i] = 0;
    for (int i = 0; i < n; i++) {
        u64 cy = 0;
        u32 bi = b[i];
        for (int j = 0; j < n; j++) {
            cy += (u64)a[j] * bi + t[j];
            t[j] = (u32)cy;
            cy >>= 32;
        }
        cy += t[n];
        t[n] = (u32)cy;
        t[n + 1] = (u32)(cy >> 32);
        u32 q = t[0] * c->m0;
        cy = ((u64)q * c->m[0] + t[0]) >> 32;
        for (int j = 1; j < n; j++) {
            cy += (u64)q * c->m[j] + t[j];
            t[j - 1] = (u32)cy;
            cy >>= 32;
        }
        cy += t[n];
        t[n - 1] = (u32)cy;
        t[n] = t[n + 1] + (u32)(cy >> 32);
    }
    /* subtract m once if t >= m */
    int ge = t[n] != 0;
    if (!ge) {
        ge = 1;
        for (int i = n - 1; i >= 0; i--)
            if (t[i] != c->m[i]) {
                ge = t[i] > c->m[i];
                break;
            }
    }
    if (ge) {
        u32 bw = 0;
        for (int i = 0; i < n; i++) {
            u64 d = (u64)t[i] - c->m[i] - bw;
            t[i] = (u32)d;
            bw = (u32)(d >> 63);
        }
    }
    for (int i = 0; i < n; i++)
        r[i] = t[i];
}

static void load(u32 *w, int nw, const u8 *b, size_t len)
{
    for (int i = 0; i < nw; i++)
        w[i] = 0;
    for (size_t i = 0; i < len && i < (size_t)nw * 4; i++)
        w[i / 4] |= (u32)b[len - 1 - i] << (8 * (i & 3));
}

static int mctx_init(mctx *c, const u8 *n, size_t nlen)
{
    while (nlen && !*n)
        n++, nlen--;
    if (!nlen || nlen > MAXW * 4 || !(n[nlen - 1] & 1))
        return -1;
    c->n = (int)((nlen + 3) / 4);
    load(c->m, c->n, n, nlen);
    c->m0 = neg_inv32(c->m[0]);
    /* R^2 mod m by doubling 1 */
    u32 *x = c->rr;
    int nw = c->n;
    for (int i = 0; i < nw; i++)
        x[i] = 0;
    x[0] = 1;
    for (int k = 0; k < 64 * nw; k++) {
        u32 carry = 0;
        for (int i = 0; i < nw; i++) {
            u32 v = x[i];
            x[i] = (v << 1) | carry;
            carry = v >> 31;
        }
        int ge = carry != 0;
        if (!ge) {
            ge = 1;
            for (int i = nw - 1; i >= 0; i--)
                if (x[i] != c->m[i]) {
                    ge = x[i] > c->m[i];
                    break;
                }
        }
        if (ge) {
            u32 bw = 0;
            for (int i = 0; i < nw; i++) {
                u64 d = (u64)x[i] - c->m[i] - bw;
                x[i] = (u32)d;
                bw = (u32)(d >> 63);
            }
        }
    }
    return 0;
}

/* out (nlen bytes, leading zeros stripped from n) = in^e mod n */
int rsa_public(const u8 *n, size_t nlen, const u8 *e, size_t elen, const u8 *in, size_t inlen, u8 *out)
{
    while (nlen && !*n)
        n++, nlen--;
    while (elen && !*e)
        e++, elen--;
    if (!elen || elen > 8)
        return -1;
    mctx *c = tls_alloc(sizeof *c);
    if (!c)
        return -1;
    int rc = -1;
    u32 *x = tls_alloc(4 * MAXW * 3);
    if (!x || mctx_init(c, n, nlen))
        goto out;
    u32 *base = x + MAXW, *acc = x + 2 * MAXW;
    int nw = c->n;
    /* the input must be below the modulus */
    while (inlen && !*in)
        in++, inlen--;
    if (inlen > nlen)
        goto out;
    load(x, nw, in, inlen);
    for (int i = nw - 1; i >= 0; i--) {
        if (x[i] != c->m[i]) {
            if (x[i] > c->m[i])
                goto out;
            break;
        }
        if (i == 0)
            goto out;
    }
    mmul(c, base, x, c->rr);
    u64 ev = 0;
    for (size_t i = 0; i < elen; i++)
        ev = ev << 8 | e[i];
    int top = 63;
    while (top > 0 && !((ev >> top) & 1))
        top--;
    for (int i = 0; i < nw; i++)
        acc[i] = base[i];
    for (int b = top - 1; b >= 0; b--) {
        mmul(c, acc, acc, acc);
        if ((ev >> b) & 1)
            mmul(c, acc, acc, base);
    }
    for (int i = 0; i < nw; i++)
        x[i] = 0;
    x[0] = 1;
    mmul(c, acc, acc, x);
    for (size_t i = 0; i < nlen; i++)
        out[nlen - 1 - i] = (u8)(acc[i / 4] >> (8 * (i & 3)));
    rc = 0;
out:
    if (x)
        tls_free(x);
    tls_free(c);
    return rc;
}

static const u8 di_sha1[] = { 0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14 };
static const u8 di_sha256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01,
                                0x05, 0x00, 0x04, 0x20 };
static const u8 di_sha384[] = { 0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02,
                                0x05, 0x00, 0x04, 0x30 };
static const u8 di_sha512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03,
                                0x05, 0x00, 0x04, 0x40 };

int rsa_verify_pkcs1(const u8 *n, size_t nlen, const u8 *e, size_t elen, int halg, const u8 *hash,
                     const u8 *sig, size_t siglen)
{
    while (nlen && !*n)
        n++, nlen--;
    const u8 *di;
    size_t dl;
    switch (halg) {
    case HASH_SHA1: di = di_sha1; dl = sizeof di_sha1; break;
    case HASH_SHA256: di = di_sha256; dl = sizeof di_sha256; break;
    case HASH_SHA384: di = di_sha384; dl = sizeof di_sha384; break;
    case HASH_SHA512: di = di_sha512; dl = sizeof di_sha512; break;
    default: return -1;
    }
    size_t hl = hash_len(halg);
    if (siglen != nlen || nlen < dl + hl + 11 || nlen > MAXW * 4)
        return -1;
    u8 *m = tls_alloc(2 * nlen);
    if (!m)
        return -1;
    int rc = -1;
    if (!rsa_public(n, nlen, e, elen, sig, siglen, m)) {
        u8 *em = m + nlen;
        size_t ps = nlen - 3 - dl - hl;
        em[0] = 0;
        em[1] = 1;
        memset(em + 2, 0xff, ps);
        em[2 + ps] = 0;
        memcpy(em + 3 + ps, di, dl);
        memcpy(em + 3 + ps + dl, hash, hl);
        rc = memcmp(m, em, nlen) ? -1 : 0;
    }
    tls_free(m);
    return rc;
}

static void mgf1(int alg, const u8 *seed, size_t slen, u8 *mask, size_t len)
{
    u8 d[HASH_MAX], ctr[4];
    size_t hl = hash_len(alg);
    for (u32 c = 0; len; c++) {
        hash_ctx h;
        hash_init(&h, alg);
        hash_update(&h, seed, slen);
        st32be(ctr, c);
        hash_update(&h, ctr, 4);
        hash_final(&h, d);
        size_t k = len < hl ? len : hl;
        for (size_t i = 0; i < k; i++)
            mask[i] ^= d[i];
        mask += k;
        len -= k;
    }
}

int rsa_verify_pss(const u8 *n, size_t nlen, const u8 *e, size_t elen, int halg, const u8 *hash, int mgfalg,
                   int saltlen, const u8 *sig, size_t siglen)
{
    while (nlen && !*n)
        n++, nlen--;
    if (!nlen || siglen != nlen || nlen > MAXW * 4)
        return -1;
    size_t hl = hash_len(halg);
    if (!hl || !hash_len(mgfalg))
        return -1;
    int top = 7;
    while (top >= 0 && !((n[0] >> top) & 1))
        top--;
    size_t modbits = (nlen - 1) * 8 + top + 1;
    size_t embits = modbits - 1, emlen = (embits + 7) / 8;
    u8 *m = tls_alloc(nlen + 8 + HASH_MAX * 2);
    if (!m)
        return -1;
    int rc = -1;
    if (rsa_public(n, nlen, e, elen, sig, siglen, m))
        goto out;
    u8 *em = m;
    if (emlen < nlen) {
        if (m[0])
            goto out;
        em = m + 1;
    }
    if (emlen < hl + 2 || em[emlen - 1] != 0xbc)
        goto out;
    size_t dblen = emlen - hl - 1;
    u8 *db = em, *h = em + dblen;
    u8 topmask = (u8)(0xff >> (8 * emlen - embits));
    if (db[0] & ~topmask)
        goto out;
    mgf1(mgfalg, h, hl, db, dblen);
    db[0] &= topmask;
    size_t i = 0;
    while (i < dblen && !db[i])
        i++;
    if (i >= dblen || db[i] != 1)
        goto out;
    i++;
    size_t sl = dblen - i;
    if (saltlen >= 0 && sl != (size_t)saltlen)
        goto out;
    {
        u8 zero[8], hp[HASH_MAX];
        memset(zero, 0, 8);
        hash_ctx hc;
        hash_init(&hc, halg);
        hash_update(&hc, zero, 8);
        hash_update(&hc, hash, hl);
        hash_update(&hc, db + i, sl);
        hash_final(&hc, hp);
        rc = memcmp(hp, h, hl) ? -1 : 0;
    }
out:
    tls_free(m);
    return rc;
}
