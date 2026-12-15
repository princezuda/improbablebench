/* NIST P-256 and P-384: ECDH and ECDSA verification.
 *
 * Field and scalar arithmetic are Montgomery multiplications over 8 or 12
 * 32-bit words with masked final subtractions. Points use homogeneous
 * projective coordinates and the complete addition law of Renes, Costello
 * and Batina (2016, algorithm 4 for a = -3), which has no exceptional cases:
 * doubling, the point at infinity and P + (-P) all go through the same
 * formula. Scalar multiplication is a fixed 4-bit window with a table
 * lookup that reads every entry, so its timing does not depend on the
 * scalar. */
#include "crypto.h"

#define W 12        /* words in the largest field */

typedef struct {
    int nw, bytes;
    u32 p[W], p0, rr[W], one[W];        /* the field: modulus, -p^-1 mod 2^32, R^2, R (mod p) */
    u32 n[W], n0, nrr[W];               /* the group order */
    u32 b[W], gx[W], gy[W];             /* curve b and the generator, Montgomery form */
    volatile int ready;
} curve;

static curve curves[2];

static const char *const params[2][5] = {
    { "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff",
      "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551",
      "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b",
      "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296",
      "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5" },
    { "fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffeffffffff0000000000000000ffffffff",
      "ffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973",
      "b3312fa7e23ee7e4988e056be3f82d19181d9c6efe8141120314088f5013875ac656398d8a2ed19d2a85c8edd3ec2aef",
      "aa87ca22be8b05378eb1c71ef320ad746e1d3b628ba79b9859f741e082542a385502f25dbf55296c3a545e3872760ab7",
      "3617de4a96262c6f5d9e98bf9292dc29f8f41dbd289a147ce9da3113b5f0b8c00a60b1ce1d7e819d7a431d7c90ea0e5f" },
};

/* ------------------------------------------------------------------ multi-word arithmetic */
static void from_hex(u32 *w, int nw, const char *h)
{
    for (int i = 0; i < nw; i++)
        w[i] = 0;
    int len = 0;
    while (h[len])
        len++;
    for (int i = 0; i < len; i++) {
        int c = h[len - 1 - i];
        int v = c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
        w[i / 8] |= (u32)v << (4 * (i & 7));
    }
}

static void from_bytes(u32 *w, int nw, const u8 *b, int len)
{
    for (int i = 0; i < nw; i++)
        w[i] = 0;
    for (int i = 0; i < len && i < nw * 4; i++)
        w[i / 4] |= (u32)b[len - 1 - i] << (8 * (i & 3));
}

static void to_bytes(u8 *b, int len, const u32 *w)
{
    for (int i = 0; i < len; i++)
        b[len - 1 - i] = (u8)(w[i / 4] >> (8 * (i & 3)));
}

static u32 add_n(u32 *r, const u32 *a, const u32 *b, int n)
{
    u64 c = 0;
    for (int i = 0; i < n; i++) {
        c += (u64)a[i] + b[i];
        r[i] = (u32)c;
        c >>= 32;
    }
    return (u32)c;
}

static u32 sub_n(u32 *r, const u32 *a, const u32 *b, int n)
{
    u32 bw = 0;
    for (int i = 0; i < n; i++) {
        u64 d = (u64)a[i] - b[i] - bw;
        r[i] = (u32)d;
        bw = (u32)(d >> 63);
    }
    return bw;
}

/* r = mask ? a : b */
static void sel_n(u32 *r, u32 mask, const u32 *a, const u32 *b, int n)
{
    for (int i = 0; i < n; i++)
        r[i] = (a[i] & mask) | (b[i] & ~mask);
}

static int is_zero_n(const u32 *a, int n)
{
    u32 z = 0;
    for (int i = 0; i < n; i++)
        z |= a[i];
    return z == 0;
}

static int cmp_n(const u32 *a, const u32 *b, int n)   /* public data only */
{
    for (int i = n - 1; i >= 0; i--)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static void mod_add(u32 *r, const u32 *a, const u32 *b, const u32 *m, int n)
{
    u32 s[W], d[W];
    u32 c = add_n(s, a, b, n);
    u32 bw = sub_n(d, s, m, n);
    /* keep s when c - bw < 0 */
    u32 keep = 0u - ((c - bw) >> 31);
    sel_n(r, keep, s, d, n);
}

static void mod_sub(u32 *r, const u32 *a, const u32 *b, const u32 *m, int n)
{
    u32 d[W], s[W];
    u32 bw = sub_n(d, a, b, n);
    add_n(s, d, m, n);
    sel_n(r, 0u - bw, s, d, n);
}

static void mont_mul(u32 *r, const u32 *a, const u32 *b, const u32 *m, u32 m0, int n)
{
    u32 t[W + 2];
    for (int i = 0; i < n + 2; i++)
        t[i] = 0;
    for (int i = 0; i < n; i++) {
        u64 c = 0;
        u32 bi = b[i];
        for (int j = 0; j < n; j++) {
            c += (u64)a[j] * bi + t[j];
            t[j] = (u32)c;
            c >>= 32;
        }
        c += t[n];
        t[n] = (u32)c;
        t[n + 1] = (u32)(c >> 32);
        u32 q = t[0] * m0;
        c = ((u64)q * m[0] + t[0]) >> 32;
        for (int j = 1; j < n; j++) {
            c += (u64)q * m[j] + t[j];
            t[j - 1] = (u32)c;
            c >>= 32;
        }
        c += t[n];
        t[n - 1] = (u32)c;
        t[n] = t[n + 1] + (u32)(c >> 32);
    }
    u32 d[W];
    u32 bw = sub_n(d, t, m, n);
    u32 keep = 0u - ((t[n] - bw) >> 31);
    sel_n(r, keep, t, d, n);
}

static u32 neg_inv32(u32 m0)
{
    u32 x = m0;     /* correct to 3 bits for odd m0; each step doubles that */
    for (int i = 0; i < 5; i++)
        x *= 2 - m0 * x;
    return 0u - x;
}

static void calc_rr(u32 *rr, const u32 *m, int n)
{
    u32 x[W];
    for (int i = 0; i < n; i++)
        x[i] = 0;
    x[0] = 1;
    for (int i = 0; i < 64 * n; i++)
        mod_add(x, x, x, m, n);
    for (int i = 0; i < n; i++)
        rr[i] = x[i];
}

/* r = a^e in the Montgomery domain; e is public (a modulus minus two) */
static void mont_pow(u32 *r, const u32 *a, const u32 *e, const u32 *m, u32 m0, const u32 *one, int n)
{
    u32 x[W];
    for (int i = 0; i < n; i++)
        x[i] = one[i];
    for (int bit = n * 32 - 1; bit >= 0; bit--) {
        mont_mul(x, x, x, m, m0, n);
        if ((e[bit / 32] >> (bit & 31)) & 1)
            mont_mul(x, x, a, m, m0, n);
    }
    for (int i = 0; i < n; i++)
        r[i] = x[i];
}

static curve *get_curve(int id)
{
    if (id != CURVE_P256 && id != CURVE_P384)
        return NULL;
    curve *c = &curves[id - 1];
    if (c->ready)
        return c;
    /* initialisation is idempotent, so two threads racing here compute the same values */
    curve t;
    memset(&t, 0, sizeof t);
    const char *const *hp = params[id - 1];
    t.nw = id == CURVE_P256 ? 8 : 12;
    t.bytes = t.nw * 4;
    int n = t.nw;
    from_hex(t.p, n, hp[0]);
    from_hex(t.n, n, hp[1]);
    t.p0 = neg_inv32(t.p[0]);
    t.n0 = neg_inv32(t.n[0]);
    calc_rr(t.rr, t.p, n);
    calc_rr(t.nrr, t.n, n);
    u32 one[W], v[W];
    for (int i = 0; i < n; i++)
        one[i] = 0;
    one[0] = 1;
    mont_mul(t.one, one, t.rr, t.p, t.p0, n);
    from_hex(v, n, hp[2]);
    mont_mul(t.b, v, t.rr, t.p, t.p0, n);
    from_hex(v, n, hp[3]);
    mont_mul(t.gx, v, t.rr, t.p, t.p0, n);
    from_hex(v, n, hp[4]);
    mont_mul(t.gy, v, t.rr, t.p, t.p0, n);
    t.ready = 0;
    *c = t;
    c->ready = 1;
    return c;
}

/* ------------------------------------------------------------------ field shorthands */
#define FM(r, a, b) mont_mul(r, a, b, C->p, C->p0, C->nw)
#define FA(r, a, b) mod_add(r, a, b, C->p, C->nw)
#define FS(r, a, b) mod_sub(r, a, b, C->p, C->nw)

typedef struct {
    u32 x[W], y[W], z[W];
} pt;

/* complete projective addition for a = -3 (RCB16 algorithm 4) */
static void pt_add(const curve *C, pt *out, const pt *P, const pt *Q)
{
    u32 t0[W], t1[W], t2[W], t3[W], t4[W], X3[W], Y3[W], Z3[W];
    const u32 *X1 = P->x, *Y1 = P->y, *Z1 = P->z, *X2 = Q->x, *Y2 = Q->y, *Z2 = Q->z;
    FM(t0, X1, X2);
    FM(t1, Y1, Y2);
    FM(t2, Z1, Z2);
    FA(t3, X1, Y1);
    FA(t4, X2, Y2);
    FM(t3, t3, t4);
    FA(t4, t0, t1);
    FS(t3, t3, t4);
    FA(t4, Y1, Z1);
    FA(X3, Y2, Z2);
    FM(t4, t4, X3);
    FA(X3, t1, t2);
    FS(t4, t4, X3);
    FA(X3, X1, Z1);
    FA(Y3, X2, Z2);
    FM(X3, X3, Y3);
    FA(Y3, t0, t2);
    FS(Y3, X3, Y3);
    FM(Z3, C->b, t2);
    FS(X3, Y3, Z3);
    FA(Z3, X3, X3);
    FA(X3, X3, Z3);
    FS(Z3, t1, X3);
    FA(X3, t1, X3);
    FM(Y3, C->b, Y3);
    FA(t1, t2, t2);
    FA(t2, t1, t2);
    FS(Y3, Y3, t2);
    FS(Y3, Y3, t0);
    FA(t1, Y3, Y3);
    FA(Y3, t1, Y3);
    FA(t1, t0, t0);
    FA(t0, t1, t0);
    FS(t0, t0, t2);
    FM(t1, t4, Y3);
    FM(t2, t0, Y3);
    FM(Y3, X3, Z3);
    FA(Y3, Y3, t2);
    FM(X3, X3, t3);
    FS(X3, X3, t1);
    FM(Z3, t4, Z3);
    FM(t1, t3, t0);
    FA(Z3, Z3, t1);
    int n = C->nw;
    for (int i = 0; i < n; i++) {
        out->x[i] = X3[i];
        out->y[i] = Y3[i];
        out->z[i] = Z3[i];
    }
}

static void pt_infinity(const curve *C, pt *r)
{
    for (int i = 0; i < C->nw; i++) {
        r->x[i] = 0;
        r->y[i] = C->one[i];
        r->z[i] = 0;
    }
}

/* r = k P, k big-endian of C->bytes bytes */
static void pt_mul(const curve *C, pt *r, const pt *P, const u8 *k)
{
    pt tab[16], acc, sel;
    int n = C->nw;
    pt_infinity(C, &tab[0]);
    tab[1] = *P;
    for (int i = 2; i < 16; i++)
        pt_add(C, &tab[i], &tab[i - 1], P);
    pt_infinity(C, &acc);
    for (int i = 0; i < C->bytes * 2; i++) {
        u32 w = (k[i / 2] >> ((i & 1) ? 0 : 4)) & 15;
        for (int d = 0; d < 4; d++)
            pt_add(C, &acc, &acc, &acc);
        for (int j = 0; j < n; j++)
            sel.x[j] = sel.y[j] = sel.z[j] = 0;
        for (u32 e = 0; e < 16; e++) {
            u32 m = 0u - (u32)(((e ^ w) - 1) >> 31);    /* all ones when e == w */
            for (int j = 0; j < n; j++) {
                sel.x[j] |= tab[e].x[j] & m;
                sel.y[j] |= tab[e].y[j] & m;
                sel.z[j] |= tab[e].z[j] & m;
            }
        }
        pt_add(C, &acc, &acc, &sel);
    }
    *r = acc;
    wipe(tab, sizeof tab);
    wipe(&sel, sizeof sel);
}

/* affine coordinates in normal form; -1 for the point at infinity */
static int pt_affine(const curve *C, const pt *P, u32 *x, u32 *y)
{
    int n = C->nw;
    if (is_zero_n(P->z, n))
        return -1;
    u32 e[W], two[W], zi[W], one[W];
    for (int i = 0; i < n; i++)
        two[i] = one[i] = 0;
    two[0] = 2;
    one[0] = 1;
    sub_n(e, C->p, two, n);
    mont_pow(zi, P->z, e, C->p, C->p0, C->one, n);
    FM(x, P->x, zi);
    FM(y, P->y, zi);
    FM(x, x, one);
    FM(y, y, one);
    return 0;
}

/* decode 04 || X || Y into a point, checking it lies on the curve */
static int pt_decode(const curve *C, pt *P, const u8 *in, size_t len)
{
    int n = C->nw, nb = C->bytes;
    if (len != (size_t)(1 + 2 * nb) || in[0] != 4)
        return -1;
    u32 x[W], y[W];
    from_bytes(x, n, in + 1, nb);
    from_bytes(y, n, in + 1 + nb, nb);
    if (cmp_n(x, C->p, n) >= 0 || cmp_n(y, C->p, n) >= 0)
        return -1;
    FM(P->x, x, C->rr);
    FM(P->y, y, C->rr);
    for (int i = 0; i < n; i++)
        P->z[i] = C->one[i];
    /* y^2 = x^3 - 3x + b */
    u32 l[W], r[W], t[W];
    FM(l, P->y, P->y);
    FM(t, P->x, P->x);
    FM(r, t, P->x);
    FS(r, r, P->x);
    FS(r, r, P->x);
    FS(r, r, P->x);
    FA(r, r, C->b);
    return cmp_n(l, r, n) ? -1 : 0;
}

static void pt_encode(const curve *C, u8 *out, const u32 *x, const u32 *y)
{
    out[0] = 4;
    to_bytes(out + 1, C->bytes, x);
    to_bytes(out + 1 + C->bytes, C->bytes, y);
}

static void generator(const curve *C, pt *G)
{
    for (int i = 0; i < C->nw; i++) {
        G->x[i] = C->gx[i];
        G->y[i] = C->gy[i];
        G->z[i] = C->one[i];
    }
}

/* ------------------------------------------------------------------ API */
int ec_size(int curve_id)
{
    const curve *C = get_curve(curve_id);
    return C ? C->bytes : 0;
}

int ec_scalar_base(int curve_id, const u8 *priv, u8 *pub)
{
    const curve *C = get_curve(curve_id);
    if (!C)
        return -1;
    pt G, R;
    u32 x[W], y[W];
    generator(C, &G);
    pt_mul(C, &R, &G, priv);
    if (pt_affine(C, &R, x, y))
        return -1;
    pt_encode(C, pub, x, y);
    return 0;
}

int ec_keygen(int curve_id, u8 *priv, u8 *pub)
{
    const curve *C = get_curve(curve_id);
    if (!C)
        return -1;
    int n = C->nw;
    for (;;) {
        u32 k[W];
        tls_random(priv, C->bytes);
        from_bytes(k, n, priv, C->bytes);
        if (!is_zero_n(k, n) && cmp_n(k, C->n, n) < 0)
            break;
    }
    return ec_scalar_base(curve_id, priv, pub);
}

int ec_ecdh(int curve_id, const u8 *priv, const u8 *peer, size_t plen, u8 *shared)
{
    const curve *C = get_curve(curve_id);
    if (!C)
        return -1;
    pt P, R;
    u32 x[W], y[W];
    if (pt_decode(C, &P, peer, plen))
        return -1;
    pt_mul(C, &R, &P, priv);
    if (pt_affine(C, &R, x, y))
        return -1;
    to_bytes(shared, C->bytes, x);
    wipe(&R, sizeof R);
    return 0;
}

int ecdsa_verify(int curve_id, const u8 *pub, size_t publen, const u8 *hash, size_t hlen, const u8 *rb, size_t rlen,
                 const u8 *sb, size_t slen)
{
    const curve *C = get_curve(curve_id);
    if (!C)
        return -1;
    int n = C->nw, nb = C->bytes;
    while (rlen && !*rb)
        rb++, rlen--;
    while (slen && !*sb)
        sb++, slen--;
    if (!rlen || !slen || rlen > (size_t)nb || slen > (size_t)nb)
        return -1;
    u32 r[W], s[W], e[W];
    from_bytes(r, n, rb, (int)rlen);
    from_bytes(s, n, sb, (int)slen);
    if (cmp_n(r, C->n, n) >= 0 || cmp_n(s, C->n, n) >= 0)
        return -1;
    /* the leftmost field-size bytes of the hash */
    u8 eb[48];
    memset(eb, 0, sizeof eb);
    if (hlen >= (size_t)nb)
        memcpy(eb, hash, nb);
    else
        memcpy(eb + nb - hlen, hash, hlen);
    from_bytes(e, n, eb, nb);
    if (cmp_n(e, C->n, n) >= 0)
        sub_n(e, e, C->n, n);
    pt Q, G, A, B, R;
    if (pt_decode(C, &Q, pub, publen))
        return -1;
    u32 sm[W], w[W], ex[W], two[W], nm[W];
    for (int i = 0; i < n; i++)
        two[i] = nm[i] = 0;
    two[0] = 2;
    sub_n(ex, C->n, two, n);
    u32 none[W], one[W];
    for (int i = 0; i < n; i++)
        one[i] = 0;
    one[0] = 1;
    mont_mul(none, one, C->nrr, C->n, C->n0, n);       /* R mod n */
    mont_mul(sm, s, C->nrr, C->n, C->n0, n);
    mont_pow(w, sm, ex, C->n, C->n0, none, n);         /* s^-1, Montgomery form */
    u32 u1[W], u2[W];
    mont_mul(u1, e, w, C->n, C->n0, n);
    mont_mul(u2, r, w, C->n, C->n0, n);
    u8 u1b[48], u2b[48];
    to_bytes(u1b, nb, u1);
    to_bytes(u2b, nb, u2);
    generator(C, &G);
    pt_mul(C, &A, &G, u1b);
    pt_mul(C, &B, &Q, u2b);
    pt_add(C, &R, &A, &B);
    u32 x[W], y[W];
    if (pt_affine(C, &R, x, y))
        return -1;
    if (cmp_n(x, C->n, n) >= 0)
        sub_n(x, x, C->n, n);
    return cmp_n(x, r, n) ? -1 : 0;
}

/* signature as DER SEQUENCE { INTEGER r, INTEGER s } */
int ecdsa_verify_der(int curve_id, const u8 *pub, size_t publen, const u8 *hash, size_t hlen, const u8 *sig,
                     size_t siglen)
{
    struct der d = { sig, sig + siglen }, q;
    int tag;
    const u8 *v, *r, *s;
    size_t l, rl, sl;
    if (der_next(&d, &tag, &v, &l) || tag != 0x30)
        return -1;
    q.p = v;
    q.end = v + l;
    if (der_next(&q, &tag, &r, &rl) || tag != 0x02 || der_next(&q, &tag, &s, &sl) || tag != 0x02)
        return -1;
    return ecdsa_verify(curve_id, pub, publen, hash, hlen, r, rl, s, sl);
}
