/* crypto.h: the cryptography, certificate and TLS code inside WININET.DLL.
 *
 * Everything here is portable C that calls nothing but memcpy, memset and
 * memcmp, plus four platform hooks (random bytes, the time, memory and the
 * trusted roots). The same files build natively on the host for the
 * known-answer tests in win32/wininet/test. Secret-dependent code (AES,
 * GHASH, ChaCha20, Poly1305, X25519, the P-256/P-384 scalar multiplication)
 * has no secret-dependent branches or table lookups. */
#ifndef INF_CRYPTO_H
#define INF_CRYPTO_H
#include <stddef.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef int s32;
typedef long long s64;

void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
void *memmove(void *, const void *, size_t);

/* ------------------------------------------------------------------ platform hooks */
void tls_random(void *buf, size_t n);          /* cryptographic random bytes */
s64 tls_time(void);                            /* seconds since 1970-01-01 UTC */
void *tls_alloc(size_t n);                     /* zeroed */
void tls_free(void *p);
struct x509;
int tls_trusted_roots(const struct x509 **list);   /* -> count */

/* ------------------------------------------------------------------ helpers */
static inline u32 ld32be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static inline u32 ld32le(const u8 *p) { return (u32)p[3] << 24 | (u32)p[2] << 16 | (u32)p[1] << 8 | p[0]; }
static inline void st32be(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static inline void st32le(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static inline u64 ld64be(const u8 *p) { return (u64)ld32be(p) << 32 | ld32be(p + 4); }
static inline void st64be(u8 *p, u64 v) { st32be(p, (u32)(v >> 32)); st32be(p + 4, (u32)v); }
static inline void st16be(u8 *p, u32 v) { p[0] = v >> 8; p[1] = v; }
static inline u32 ld16be(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static inline u32 ld24be(const u8 *p) { return (u32)p[0] << 16 | (u32)p[1] << 8 | p[2]; }
static inline void st24be(u8 *p, u32 v) { p[0] = v >> 16; p[1] = v >> 8; p[2] = v; }
/* constant-time comparison: 0 when equal */
static inline int ct_memcmp(const void *a, const void *b, size_t n)
{
    const u8 *x = a, *y = b;
    u8 d = 0;
    for (size_t i = 0; i < n; i++)
        d |= x[i] ^ y[i];
    return d != 0;
}
static inline void wipe(void *p, size_t n)
{
    volatile u8 *v = p;
    while (n--)
        *v++ = 0;
}

/* ------------------------------------------------------------------ hashes (c_sha.c) */
enum { HASH_NONE = 0, HASH_SHA1, HASH_SHA256, HASH_SHA384, HASH_SHA512 };
#define HASH_MAX 64

typedef struct {
    int alg;
    u64 len;                /* bytes hashed */
    u32 n;                  /* bytes in buf */
    union {
        u32 h32[8];
        u64 h64[8];
    } h;
    u8 buf[128];
} hash_ctx;

int hash_len(int alg);
int hash_block(int alg);
void hash_init(hash_ctx *c, int alg);
void hash_update(hash_ctx *c, const void *p, size_t n);
void hash_final(hash_ctx *c, u8 *out);          /* the context may be reused after hash_init */
void hash_once(int alg, const void *p, size_t n, u8 *out);

typedef struct {
    hash_ctx in, out;
} hmac_ctx;
void hmac_init(hmac_ctx *h, int alg, const u8 *key, size_t klen);
void hmac_update(hmac_ctx *h, const void *p, size_t n);
void hmac_final(hmac_ctx *h, u8 *out);
void hmac(int alg, const u8 *key, size_t klen, const void *msg, size_t mlen, u8 *out);
void hkdf_extract(int alg, const u8 *salt, size_t slen, const u8 *ikm, size_t ilen, u8 *prk);
void hkdf_expand(int alg, const u8 *prk, size_t plen, const u8 *info, size_t ilen, u8 *out, size_t olen);
void tls12_prf(int alg, const u8 *secret, size_t slen, const char *label, const u8 *seed, size_t seedlen,
               u8 *out, size_t olen);

/* ------------------------------------------------------------------ AES and GCM (c_aes.c) */
typedef struct {
    u8 rk[15 * 16];
    int nr;
} aes_key;
void aes_setkey(aes_key *k, const u8 *key, int keylen);    /* 16, 24 or 32 bytes */
void aes_encrypt(const aes_key *k, const u8 in[16], u8 out[16]);
void aes_encrypt2(const aes_key *k, const u8 in[32], u8 out[32]);    /* two blocks at once */
void aes_sbox_test(u8 out[256]);                                      /* for the tests */

typedef struct {
    aes_key k;
    u32 h[4];
} gcm_ctx;
void gcm_init(gcm_ctx *g, const u8 *key, int keylen);
void gcm_seal(const gcm_ctx *g, const u8 *iv, size_t ivlen, const u8 *aad, size_t alen, const u8 *in, size_t n,
              u8 *out, u8 tag[16]);
int gcm_open(const gcm_ctx *g, const u8 *iv, size_t ivlen, const u8 *aad, size_t alen, const u8 *in, size_t n,
             u8 *out, const u8 tag[16]);      /* 0 when the tag is right; out may be in */

/* ------------------------------------------------------------------ ChaCha20-Poly1305 (c_chacha.c) */
void chacha20_block(const u8 key[32], u32 counter, const u8 nonce[12], u8 out[64]);
void chacha20_xor(const u8 key[32], u32 counter, const u8 nonce[12], const u8 *in, u8 *out, size_t n);
typedef struct {
    u32 r[5], h[5], pad[4];
    u8 buf[16];
    u32 n;
} poly1305_ctx;
void poly1305_init(poly1305_ctx *p, const u8 key[32]);
void poly1305_update(poly1305_ctx *p, const u8 *m, size_t n);
void poly1305_final(poly1305_ctx *p, u8 tag[16]);
void chachapoly_seal(const u8 key[32], const u8 nonce[12], const u8 *aad, size_t alen, const u8 *in, size_t n,
                     u8 *out, u8 tag[16]);
int chachapoly_open(const u8 key[32], const u8 nonce[12], const u8 *aad, size_t alen, const u8 *in, size_t n,
                    u8 *out, const u8 tag[16]);

/* ------------------------------------------------------------------ X25519 (c_x25519.c) */
void x25519(u8 out[32], const u8 scalar[32], const u8 point[32]);
void x25519_base(u8 out[32], const u8 scalar[32]);

/* ------------------------------------------------------------------ P-256 / P-384 (c_ec.c) */
enum { CURVE_NONE = 0, CURVE_P256, CURVE_P384 };
int ec_size(int curve);                                         /* field bytes: 32 or 48 */
int ec_keygen(int curve, u8 *priv, u8 *pub);                    /* pub = 04 || X || Y */
int ec_ecdh(int curve, const u8 *priv, const u8 *peer, size_t plen, u8 *shared);   /* 0 ok */
int ec_scalar_base(int curve, const u8 *priv, u8 *pub);         /* pub = priv * G */
int ecdsa_verify(int curve, const u8 *pub, size_t publen, const u8 *hash, size_t hlen, const u8 *r, size_t rlen,
                 const u8 *s, size_t slen);                     /* 0 ok */
int ecdsa_verify_der(int curve, const u8 *pub, size_t publen, const u8 *hash, size_t hlen, const u8 *sig,
                     size_t siglen);

/* ------------------------------------------------------------------ RSA (c_rsa.c) */
int rsa_public(const u8 *n, size_t nlen, const u8 *e, size_t elen, const u8 *in, size_t inlen, u8 *out);
int rsa_verify_pkcs1(const u8 *n, size_t nlen, const u8 *e, size_t elen, int halg, const u8 *hash,
                     const u8 *sig, size_t siglen);            /* 0 ok */
int rsa_verify_pss(const u8 *n, size_t nlen, const u8 *e, size_t elen, int halg, const u8 *hash, int mgfalg,
                   int saltlen, const u8 *sig, size_t siglen);  /* saltlen -1 = any; 0 ok */

/* ------------------------------------------------------------------ ASN.1 and X.509 (c_x509.c) */
enum { KEY_NONE = 0, KEY_RSA, KEY_EC };
enum { SIG_NONE = 0, SIG_RSA_PKCS1, SIG_RSA_PSS, SIG_ECDSA };

struct x509 {
    const u8 *der;
    size_t derlen;
    const u8 *tbs;
    size_t tbslen;
    int sigtype, sighash, pss_mgf, pss_salt;
    const u8 *sig;
    size_t siglen;
    const u8 *issuer, *subject;
    size_t issuerlen, subjectlen;
    const u8 *serial;
    size_t seriallen;
    int keytype, curve;
    const u8 *n, *e, *point;        /* RSA modulus and exponent (no leading zero), EC point */
    size_t nlen, elen, pointlen;
    const u8 *san;                  /* GeneralNames content */
    size_t sanlen;
    int is_ca, pathlen;
    s64 not_before, not_after;
    int version;
};

struct der {
    const u8 *p, *end;
};
int der_next(struct der *d, int *tag, const u8 **val, size_t *len);  /* 0 ok */
int x509_parse(struct x509 *c, const u8 *der, size_t len);          /* 0 ok */
int x509_verify_signed(const struct x509 *issuer, const u8 *data, size_t dlen, int sigtype, int halg, int mgf,
                       int salt, const u8 *sig, size_t siglen);     /* 0 ok */
int x509_verify(const struct x509 *cert, const struct x509 *issuer);/* 0 ok */
int x509_match_host(const struct x509 *c, const char *host);        /* 1 when it matches */
void x509_name_text(const u8 *name, size_t len, char *out, size_t max);
void x509_cn(const u8 *name, size_t len, char *out, size_t max);
size_t pem_decode(const char *text, size_t len, u8 *out, size_t max, const char **next);  /* one block */

/* ------------------------------------------------------------------ TLS client (tls.c) */
#define TLS_V12 0x0303
#define TLS_V13 0x0304

/* verification results (tls_info.verify) */
#define TLSV_UNKNOWN_CA  0x01       /* no chain to a trusted root */
#define TLSV_BAD_NAME    0x02       /* the certificate is for another host */
#define TLSV_DATE        0x04       /* expired or not yet valid */
#define TLSV_BAD_CHAIN   0x08       /* a signature in the chain does not verify / unparsable */

struct tls_io {
    void *ctx;
    int (*send)(void *ctx, const u8 *p, int n);         /* > 0 bytes sent, <= 0 error */
    int (*recv)(void *ctx, u8 *p, int n);               /* > 0 bytes, 0 closed, < 0 error */
};

/* test and policy knobs: 0 means the default */
struct tls_policy {
    int min_version, max_version;       /* TLS_V12 / TLS_V13 */
    u32 suites;                         /* bit mask of TLS_S_* (0 = all) */
    u32 groups;                         /* bit mask of TLS_G_* (0 = x25519, p256, p384) */
    u32 sigs;                           /* bit mask of TLS_SIG_* (0 = all) */
    const char *alpn;                   /* NULL = "http/1.1", "" = none */
};
#define TLS_S_AES128GCM  0x01
#define TLS_S_AES256GCM  0x02
#define TLS_S_CHACHA     0x04
#define TLS_G_X25519     0x01
#define TLS_G_P256       0x02
#define TLS_G_P384       0x04
#define TLS_SIG_PKCS1    0x01
#define TLS_SIG_PSS      0x02
#define TLS_SIG_ECDSA    0x04

struct tls_info {
    int version;                /* TLS_V12 / TLS_V13 */
    int suite;                  /* IANA cipher suite number */
    int group;                  /* IANA named group */
    int sigscheme;              /* IANA signature scheme of the server's handshake signature */
    int keybits;                /* server key size */
    int verify;                 /* TLSV_* bits, 0 = verified */
    int chain_len;
    char subject[256], issuer[256], cn[128];
    char alpn[16];
    s64 not_before, not_after;
    int hrr;                    /* a HelloRetryRequest happened */
};

struct tls_conn;
struct tls_conn *tls_new(void);
void tls_delete(struct tls_conn *t);
/* 0 on success, or a negative TLSE_* code; tls_error() describes it */
int tls_handshake(struct tls_conn *t, const char *host, const struct tls_io *io, const struct tls_policy *pol);
int tls_write(struct tls_conn *t, const void *buf, int n);     /* n or < 0 */
int tls_read(struct tls_conn *t, void *buf, int n);            /* > 0, 0 at the end, < 0 error */
int tls_buffered(struct tls_conn *t);                          /* plaintext bytes ready without I/O */
void tls_shutdown(struct tls_conn *t);                         /* send close_notify */
const struct tls_info *tls_get_info(struct tls_conn *t);
const char *tls_error(struct tls_conn *t);
const char *tls_suite_name(int suite);
const char *tls_group_name(int group);

enum {
    TLSE_IO = -1, TLSE_CLOSED = -2, TLSE_PROTOCOL = -3, TLSE_ALERT = -4, TLSE_CRYPTO = -5,
    TLSE_NOMEM = -6, TLSE_CERT = -7, TLSE_UNSUPPORTED = -8,
};

/* ------------------------------------------------------------------ inflate (inflate.c) */
struct inflater;
/* pull: read up to n compressed bytes, > 0 count, 0 at the end, < 0 error */
typedef int (*infl_pull)(void *ctx, u8 *buf, int n);
enum { INFL_RAW = 0, INFL_ZLIB = 1, INFL_GZIP = 2, INFL_AUTO = 3 };
struct inflater *inflate_new(int format, infl_pull pull, void *ctx);
int inflate_read(struct inflater *z, u8 *out, int n);           /* > 0, 0 at the end, < 0 error */
void inflate_delete(struct inflater *z);
int inflate_buffer(int format, const u8 *in, size_t inlen, u8 **out, size_t *outlen);  /* test helper */
u32 crc32_update(u32 crc, const u8 *p, size_t n);

#endif
