/* ASN.1 DER reading, X.509 v3 certificate parsing (RFC 5280), signature
 * checks between certificates, host name matching (RFC 6125) and PEM. */
#include "crypto.h"

int der_next(struct der *d, int *tag, const u8 **val, size_t *len)
{
    const u8 *p = d->p;
    if (p >= d->end || d->end - p < 2)
        return -1;
    *tag = *p++;
    if ((*tag & 0x1f) == 0x1f)
        return -1;      /* high tag numbers never occur in certificates */
    size_t l = *p++;
    if (l & 0x80) {
        int k = l & 0x7f;
        if (k < 1 || k > 4 || d->end - p < k)
            return -1;
        l = 0;
        while (k--)
            l = l << 8 | *p++;
    }
    if ((size_t)(d->end - p) < l)
        return -1;
    *val = p;
    *len = l;
    d->p = p + l;
    return 0;
}

static int oid_is(const u8 *v, size_t l, const u8 *oid, size_t ol) { return l == ol && !memcmp(v, oid, ol); }
#define OID(v, l, o) oid_is(v, l, o, sizeof o)

static const u8 o_rsa[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const u8 o_sha1rsa[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x05 };
static const u8 o_pss[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0a };
static const u8 o_sha256rsa[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b };
static const u8 o_sha384rsa[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0c };
static const u8 o_sha512rsa[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0d };
static const u8 o_mgf1[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x08 };
static const u8 o_ecpub[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01 };
static const u8 o_p256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 };
static const u8 o_p384[] = { 0x2b, 0x81, 0x04, 0x00, 0x22 };
static const u8 o_ecsha1[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x01 };
static const u8 o_ecsha256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02 };
static const u8 o_ecsha384[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x03 };
static const u8 o_ecsha512[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x04 };
static const u8 o_sha1[] = { 0x2b, 0x0e, 0x03, 0x02, 0x1a };
static const u8 o_sha256[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01 };
static const u8 o_sha384[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02 };
static const u8 o_sha512[] = { 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03 };
static const u8 o_san[] = { 0x55, 0x1d, 0x11 };
static const u8 o_bc[] = { 0x55, 0x1d, 0x13 };
static const u8 o_cn[] = { 0x55, 0x04, 0x03 };

static int hash_oid(const u8 *v, size_t l)
{
    if (OID(v, l, o_sha1))
        return HASH_SHA1;
    if (OID(v, l, o_sha256))
        return HASH_SHA256;
    if (OID(v, l, o_sha384))
        return HASH_SHA384;
    if (OID(v, l, o_sha512))
        return HASH_SHA512;
    return HASH_NONE;
}

/* AlgorithmIdentifier of a hash inside PSS parameters */
static int hash_algid(const u8 *v, size_t l)
{
    struct der d = { v, v + l };
    int tag;
    const u8 *o;
    size_t ol;
    if (der_next(&d, &tag, &o, &ol) || tag != 0x06)
        return HASH_NONE;
    return hash_oid(o, ol);
}

static int parse_sigalg(const u8 *v, size_t l, int *type, int *halg, int *mgf, int *salt)
{
    struct der d = { v, v + l };
    int tag;
    const u8 *o;
    size_t ol;
    if (der_next(&d, &tag, &o, &ol) || tag != 0x06)
        return -1;
    *mgf = HASH_NONE;
    *salt = -1;
    if (OID(o, ol, o_sha1rsa)) { *type = SIG_RSA_PKCS1; *halg = HASH_SHA1; }
    else if (OID(o, ol, o_sha256rsa)) { *type = SIG_RSA_PKCS1; *halg = HASH_SHA256; }
    else if (OID(o, ol, o_sha384rsa)) { *type = SIG_RSA_PKCS1; *halg = HASH_SHA384; }
    else if (OID(o, ol, o_sha512rsa)) { *type = SIG_RSA_PKCS1; *halg = HASH_SHA512; }
    else if (OID(o, ol, o_ecsha1)) { *type = SIG_ECDSA; *halg = HASH_SHA1; }
    else if (OID(o, ol, o_ecsha256)) { *type = SIG_ECDSA; *halg = HASH_SHA256; }
    else if (OID(o, ol, o_ecsha384)) { *type = SIG_ECDSA; *halg = HASH_SHA384; }
    else if (OID(o, ol, o_ecsha512)) { *type = SIG_ECDSA; *halg = HASH_SHA512; }
    else if (OID(o, ol, o_pss)) {
        /* RSASSA-PSS-params: [0] hash, [1] mask gen, [2] salt length; defaults SHA-1, MGF1-SHA-1, 20 */
        *type = SIG_RSA_PSS;
        *halg = HASH_SHA1;
        *mgf = HASH_SHA1;
        *salt = 20;
        const u8 *pv;
        size_t pl;
        if (!der_next(&d, &tag, &pv, &pl) && tag == 0x30) {
            struct der q = { pv, pv + pl };
            const u8 *f;
            size_t fl;
            int t2;
            while (!der_next(&q, &t2, &f, &fl)) {
                struct der r = { f, f + fl };
                const u8 *g;
                size_t gl;
                int t3;
                if (der_next(&r, &t3, &g, &gl))
                    continue;
                if (t2 == 0xa0 && t3 == 0x30)
                    *halg = hash_algid(g, gl);
                else if (t2 == 0xa1 && t3 == 0x30) {
                    struct der s = { g, g + gl };
                    const u8 *mo, *mp;
                    size_t mol, mpl;
                    int t4, t5;
                    if (!der_next(&s, &t4, &mo, &mol) && t4 == 0x06 && OID(mo, mol, o_mgf1) &&
                        !der_next(&s, &t5, &mp, &mpl) && t5 == 0x30)
                        *mgf = hash_algid(mp, mpl);
                } else if (t2 == 0xa2 && t3 == 0x02) {
                    int sv = 0;
                    for (size_t i = 0; i < gl && i < 4; i++)
                        sv = sv << 8 | g[i];
                    *salt = sv;
                }
            }
        }
        if (!*halg || !*mgf)
            return -1;
    } else {
        *type = SIG_NONE;
        *halg = HASH_NONE;
    }
    return 0;
}

/* days from 1970-01-01 to y-m-d (proleptic Gregorian) */
static s64 days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (s64)era * 146097 + doe - 719468;
}

static int digits(const u8 *p, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9')
            return -1;
        v = v * 10 + p[i] - '0';
    }
    return v;
}

static int parse_time(int tag, const u8 *v, size_t l, s64 *out)
{
    int y, i;
    if (tag == 0x17 && l >= 13) {
        y = digits(v, 2);
        y += y < 50 ? 2000 : 1900;
        i = 2;
    } else if (tag == 0x18 && l >= 15) {
        y = digits(v, 4);
        i = 4;
    } else
        return -1;
    int mo = digits(v + i, 2), d = digits(v + i + 2, 2), h = digits(v + i + 4, 2), mi = digits(v + i + 6, 2),
        s = digits(v + i + 8, 2);
    if (y < 0 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || mi < 0 || s < 0)
        return -1;
    *out = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
    return 0;
}

static int parse_spki(struct x509 *c, const u8 *v, size_t l)
{
    struct der d = { v, v + l }, a;
    int tag;
    const u8 *alg, *bits, *o;
    size_t al, bl, ol;
    if (der_next(&d, &tag, &alg, &al) || tag != 0x30 || der_next(&d, &tag, &bits, &bl) || tag != 0x03 || !bl)
        return -1;
    a.p = alg;
    a.end = alg + al;
    if (der_next(&a, &tag, &o, &ol) || tag != 0x06)
        return -1;
    bits++;         /* unused-bits octet */
    bl--;
    if (OID(o, ol, o_rsa)) {
        struct der k = { bits, bits + bl }, s;
        const u8 *seq, *n, *e;
        size_t sl, nl, el;
        if (der_next(&k, &tag, &seq, &sl) || tag != 0x30)
            return -1;
        s.p = seq;
        s.end = seq + sl;
        if (der_next(&s, &tag, &n, &nl) || tag != 0x02 || der_next(&s, &tag, &e, &el) || tag != 0x02)
            return -1;
        while (nl && !*n)
            n++, nl--;
        while (el && !*e)
            e++, el--;
        c->keytype = KEY_RSA;
        c->n = n;
        c->nlen = nl;
        c->e = e;
        c->elen = el;
        return 0;
    }
    if (OID(o, ol, o_ecpub)) {
        const u8 *cv;
        size_t cl;
        if (der_next(&a, &tag, &cv, &cl) || tag != 0x06)
            return -1;
        if (OID(cv, cl, o_p256))
            c->curve = CURVE_P256;
        else if (OID(cv, cl, o_p384))
            c->curve = CURVE_P384;
        else
            c->curve = CURVE_NONE;
        c->keytype = KEY_EC;
        c->point = bits;
        c->pointlen = bl;
        return 0;
    }
    c->keytype = KEY_NONE;
    return 0;
}

static void parse_extensions(struct x509 *c, const u8 *v, size_t l)
{
    struct der d = { v, v + l }, seq;
    int tag;
    const u8 *s;
    size_t sl;
    if (der_next(&d, &tag, &s, &sl) || tag != 0x30)
        return;
    seq.p = s;
    seq.end = s + sl;
    const u8 *ext;
    size_t el;
    while (!der_next(&seq, &tag, &ext, &el)) {
        struct der e = { ext, ext + el };
        const u8 *oid, *val;
        size_t oidl, vl;
        if (der_next(&e, &tag, &oid, &oidl) || tag != 0x06)
            continue;
        if (der_next(&e, &tag, &val, &vl))
            continue;
        if (tag == 0x01 && der_next(&e, &tag, &val, &vl))    /* critical flag */
            continue;
        if (tag != 0x04)
            continue;
        struct der in = { val, val + vl };
        const u8 *iv;
        size_t il;
        if (der_next(&in, &tag, &iv, &il) || tag != 0x30)
            continue;
        if (OID(oid, oidl, o_san)) {
            c->san = iv;
            c->sanlen = il;
        } else if (OID(oid, oidl, o_bc)) {
            struct der b = { iv, iv + il };
            const u8 *bv;
            size_t bvl;
            c->pathlen = -1;
            if (!der_next(&b, &tag, &bv, &bvl) && tag == 0x01) {
                c->is_ca = bvl == 1 && bv[0] != 0;
                if (!der_next(&b, &tag, &bv, &bvl) && tag == 0x02 && bvl <= 2) {
                    c->pathlen = 0;
                    for (size_t i = 0; i < bvl; i++)
                        c->pathlen = c->pathlen << 8 | bv[i];
                }
            }
        }
    }
}

int x509_parse(struct x509 *c, const u8 *der, size_t len)
{
    memset(c, 0, sizeof *c);
    c->pathlen = -1;
    struct der d = { der, der + len }, cs, t;
    int tag;
    const u8 *v, *cert, *alg, *sig;
    size_t l, cl, al, sl;
    if (der_next(&d, &tag, &cert, &cl) || tag != 0x30)
        return -1;
    c->der = der;
    c->derlen = (size_t)(d.p - der);
    cs.p = cert;
    cs.end = cert + cl;
    const u8 *tbs_start = cs.p;
    if (der_next(&cs, &tag, &v, &l) || tag != 0x30)
        return -1;
    c->tbs = tbs_start;
    c->tbslen = (size_t)(cs.p - tbs_start);
    if (der_next(&cs, &tag, &alg, &al) || tag != 0x30 || der_next(&cs, &tag, &sig, &sl) || tag != 0x03 || !sl)
        return -1;
    if (parse_sigalg(alg, al, &c->sigtype, &c->sighash, &c->pss_mgf, &c->pss_salt))
        return -1;
    c->sig = sig + 1;
    c->siglen = sl - 1;
    /* TBSCertificate */
    t.p = v;
    t.end = v + l;
    const u8 *f;
    size_t fl;
    if (der_next(&t, &tag, &f, &fl))
        return -1;
    c->version = 1;
    if (tag == 0xa0) {
        struct der vv = { f, f + fl };
        const u8 *vn;
        size_t vnl;
        if (!der_next(&vv, &tag, &vn, &vnl) && tag == 0x02 && vnl == 1)
            c->version = vn[0] + 1;
        if (der_next(&t, &tag, &f, &fl))
            return -1;
    }
    if (tag != 0x02)
        return -1;
    c->serial = f;
    c->seriallen = fl;
    if (der_next(&t, &tag, &f, &fl) || tag != 0x30)        /* signature algorithm (repeated) */
        return -1;
    const u8 *nstart = t.p;
    if (der_next(&t, &tag, &f, &fl) || tag != 0x30)
        return -1;
    c->issuer = nstart;
    c->issuerlen = (size_t)(t.p - nstart);
    if (der_next(&t, &tag, &f, &fl) || tag != 0x30)
        return -1;
    {
        struct der vd = { f, f + fl };
        const u8 *tv;
        size_t tl;
        int tt;
        if (der_next(&vd, &tt, &tv, &tl) || parse_time(tt, tv, tl, &c->not_before))
            return -1;
        if (der_next(&vd, &tt, &tv, &tl) || parse_time(tt, tv, tl, &c->not_after))
            return -1;
    }
    nstart = t.p;
    if (der_next(&t, &tag, &f, &fl) || tag != 0x30)
        return -1;
    c->subject = nstart;
    c->subjectlen = (size_t)(t.p - nstart);
    if (der_next(&t, &tag, &f, &fl) || tag != 0x30 || parse_spki(c, f, fl))
        return -1;
    while (!der_next(&t, &tag, &f, &fl))
        if (tag == 0xa3)
            parse_extensions(c, f, fl);
    return 0;
}

int x509_verify_signed(const struct x509 *issuer, const u8 *data, size_t dlen, int sigtype, int halg, int mgf,
                       int salt, const u8 *sig, size_t siglen)
{
    u8 h[HASH_MAX];
    if (!hash_len(halg))
        return -1;
    hash_once(halg, data, dlen, h);
    switch (sigtype) {
    case SIG_RSA_PKCS1:
        if (issuer->keytype != KEY_RSA)
            return -1;
        return rsa_verify_pkcs1(issuer->n, issuer->nlen, issuer->e, issuer->elen, halg, h, sig, siglen);
    case SIG_RSA_PSS:
        if (issuer->keytype != KEY_RSA)
            return -1;
        return rsa_verify_pss(issuer->n, issuer->nlen, issuer->e, issuer->elen, halg, h, mgf ? mgf : halg, salt,
                              sig, siglen);
    case SIG_ECDSA:
        if (issuer->keytype != KEY_EC || !issuer->curve)
            return -1;
        return ecdsa_verify_der(issuer->curve, issuer->point, issuer->pointlen, h, hash_len(halg), sig, siglen);
    }
    return -1;
}

int x509_verify(const struct x509 *cert, const struct x509 *issuer)
{
    if (cert->issuerlen != issuer->subjectlen || memcmp(cert->issuer, issuer->subject, cert->issuerlen))
        return -1;
    return x509_verify_signed(issuer, cert->tbs, cert->tbslen, cert->sigtype, cert->sighash, cert->pss_mgf,
                              cert->pss_salt, cert->sig, cert->siglen);
}

/* ------------------------------------------------------------------ names */
static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int name_eq(const u8 *a, size_t al, const char *b, size_t bl)
{
    if (al != bl)
        return 0;
    for (size_t i = 0; i < al; i++)
        if (lc(a[i]) != lc((u8)b[i]))
            return 0;
    return 1;
}

/* pattern may start with "*." matching exactly one leftmost label */
static int dns_match(const u8 *pat, size_t pl, const char *host)
{
    size_t hl = 0;
    while (host[hl])
        hl++;
    if (hl && host[hl - 1] == '.')
        hl--;
    if (pl && pat[pl - 1] == '.')
        pl--;
    if (pl >= 2 && pat[0] == '*' && pat[1] == '.') {
        const char *dot = host;
        while (dot < host + hl && *dot != '.')
            dot++;
        if (dot == host || dot >= host + hl)
            return 0;
        /* the wildcard must not stand for a public suffix: need two labels after it */
        int dots = 0;
        for (size_t i = 2; i < pl; i++)
            dots += pat[i] == '.';
        if (!dots)
            return 0;
        return name_eq(pat + 1, pl - 1, dot, (size_t)(host + hl - dot));
    }
    return name_eq(pat, pl, host, hl);
}

static int parse_ipv4(const char *s, u8 out[4])
{
    int part = 0, val = -1;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            val = (val < 0 ? 0 : val) * 10 + (*s - '0');
            if (val > 255)
                return -1;
        } else if (*s == '.' || !*s) {
            if (val < 0 || part > 3)
                return -1;
            out[part++] = (u8)val;
            val = -1;
            if (!*s)
                break;
        } else
            return -1;
    }
    return part == 4 ? 0 : -1;
}

void x509_cn(const u8 *name, size_t len, char *out, size_t max)
{
    out[0] = 0;
    struct der d = { name, name + len }, rdns;
    int tag;
    const u8 *v;
    size_t l;
    if (der_next(&d, &tag, &v, &l) || tag != 0x30)
        return;
    rdns.p = v;
    rdns.end = v + l;
    const u8 *set;
    size_t setl;
    while (!der_next(&rdns, &tag, &set, &setl)) {
        struct der s = { set, set + setl };
        const u8 *atv;
        size_t atvl;
        while (!der_next(&s, &tag, &atv, &atvl)) {
            struct der a = { atv, atv + atvl };
            const u8 *o, *val;
            size_t ol, vl;
            if (der_next(&a, &tag, &o, &ol) || der_next(&a, &tag, &val, &vl))
                continue;
            if (OID(o, ol, o_cn)) {
                size_t k = vl < max - 1 ? vl : max - 1;
                memcpy(out, val, k);
                out[k] = 0;
            }
        }
    }
}

int x509_match_host(const struct x509 *c, const char *host)
{
    u8 ip[4];
    int is_ip = parse_ipv4(host, ip) == 0;
    if (c->san) {
        struct der d = { c->san, c->san + c->sanlen };
        int tag;
        const u8 *v;
        size_t l;
        while (!der_next(&d, &tag, &v, &l)) {
            if (tag == 0x82 && !is_ip && dns_match(v, l, host))
                return 1;
            if (tag == 0x87 && is_ip && l == 4 && !memcmp(v, ip, 4))
                return 1;
        }
        return 0;
    }
    char cn[256];
    x509_cn(c->subject, c->subjectlen, cn, sizeof cn);
    size_t cl = 0;
    while (cn[cl])
        cl++;
    return cl && dns_match((const u8 *)cn, cl, host);
}

/* "CN=x, O=y" for display */
void x509_name_text(const u8 *name, size_t len, char *out, size_t max)
{
    static const struct { u8 last; const char *key; } keys[] = {
        { 3, "CN" }, { 6, "C" }, { 7, "L" }, { 8, "ST" }, { 10, "O" }, { 11, "OU" },
    };
    size_t pos = 0;
    out[0] = 0;
    struct der d = { name, name + len }, rdns;
    int tag;
    const u8 *v;
    size_t l;
    if (der_next(&d, &tag, &v, &l) || tag != 0x30)
        return;
    rdns.p = v;
    rdns.end = v + l;
    const u8 *set;
    size_t setl;
    while (!der_next(&rdns, &tag, &set, &setl)) {
        struct der s = { set, set + setl };
        const u8 *atv;
        size_t atvl;
        while (!der_next(&s, &tag, &atv, &atvl)) {
            struct der a = { atv, atv + atvl };
            const u8 *o, *val;
            size_t ol, vl;
            if (der_next(&a, &tag, &o, &ol) || der_next(&a, &tag, &val, &vl))
                continue;
            const char *key = NULL;
            if (ol == 3 && o[0] == 0x55 && o[1] == 0x04)
                for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++)
                    if (keys[i].last == o[2])
                        key = keys[i].key;
            if (!key)
                continue;
            const char *sep = pos ? ", " : "";
            for (const char *q = sep; *q && pos + 1 < max; q++)
                out[pos++] = *q;
            for (const char *q = key; *q && pos + 1 < max; q++)
                out[pos++] = *q;
            if (pos + 1 < max)
                out[pos++] = '=';
            for (size_t i = 0; i < vl && pos + 1 < max; i++)
                out[pos++] = val[i] >= 32 && val[i] < 127 ? (char)val[i] : '?';
            out[pos] = 0;
        }
    }
}

/* ------------------------------------------------------------------ PEM */
static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

size_t pem_decode(const char *text, size_t len, u8 *out, size_t max, const char **next)
{
    const char *p = text, *end = text + len;
    static const char begin[] = "-----BEGIN ";
    /* find the BEGIN line */
    for (;; p++) {
        if (end - p < 11) {
            if (next)
                *next = end;
            return 0;
        }
        if (!memcmp(p, begin, 11))
            break;
    }
    while (p < end && *p != '\n')
        p++;
    u32 acc = 0;
    int bits = 0;
    size_t n = 0;
    for (; p < end; p++) {
        if (*p == '-')
            break;
        int v = b64v((u8)*p);
        if (v < 0)
            continue;
        acc = acc << 6 | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n < max)
                out[n] = (u8)(acc >> bits);
            n++;
        }
    }
    /* past the END line */
    while (p < end && *p == '-')
        p++;
    while (p < end && *p != '\n')
        p++;
    if (next)
        *next = p;
    return n <= max ? n : 0;
}
