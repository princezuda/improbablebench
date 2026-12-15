/* The TLS client inside WININET: TLS 1.3 (RFC 8446) and TLS 1.2 (RFC 5246)
 * with ECDHE over X25519, P-256 or P-384 and AES-128-GCM, AES-256-GCM or
 * ChaCha20-Poly1305 (RFC 7905 for 1.2), SNI, ALPN, the extended master
 * secret (RFC 7627), secure renegotiation signalling (no renegotiation),
 * HelloRetryRequest and post-handshake KeyUpdate.
 *
 * The server's handshake signature is always checked against its
 * certificate. The certificate chain is then checked up to a trusted root
 * (tls_trusted_roots); a chain that does not reach one, a name mismatch or
 * an expired certificate does not stop the connection but is reported in
 * tls_info.verify, so the caller decides (WININET marks it "unverified").
 *
 * Everything is blocking and single-threaded per connection; the caller
 * supplies send/recv. */
#include "crypto.h"

#define REC_PLAIN 16384
#define REC_MAX (REC_PLAIN + 2048)
#define HS_MAX (256 * 1024)
#define MAX_CHAIN 10

enum { A_NONE = 0, A_GCM, A_CHACHA };

struct suite {
    u16 id;
    u16 version;        /* TLS_V13 or TLS_V12 */
    u8 aead, hash, keylen, auth;   /* auth for 1.2: KEY_RSA / KEY_EC */
    u8 mask;            /* TLS_S_* */
};

static const struct suite suites[] = {
    { 0x1303, TLS_V13, A_CHACHA, HASH_SHA256, 32, 0, TLS_S_CHACHA },
    { 0x1301, TLS_V13, A_GCM, HASH_SHA256, 16, 0, TLS_S_AES128GCM },
    { 0x1302, TLS_V13, A_GCM, HASH_SHA384, 32, 0, TLS_S_AES256GCM },
    { 0xCCA9, TLS_V12, A_CHACHA, HASH_SHA256, 32, KEY_EC, TLS_S_CHACHA },
    { 0xCCA8, TLS_V12, A_CHACHA, HASH_SHA256, 32, KEY_RSA, TLS_S_CHACHA },
    { 0xC02B, TLS_V12, A_GCM, HASH_SHA256, 16, KEY_EC, TLS_S_AES128GCM },
    { 0xC02F, TLS_V12, A_GCM, HASH_SHA256, 16, KEY_RSA, TLS_S_AES128GCM },
    { 0xC02C, TLS_V12, A_GCM, HASH_SHA384, 32, KEY_EC, TLS_S_AES256GCM },
    { 0xC030, TLS_V12, A_GCM, HASH_SHA384, 32, KEY_RSA, TLS_S_AES256GCM },
};
#define NSUITES (int)(sizeof suites / sizeof suites[0])

/* signature schemes offered, most preferred first */
static const struct {
    u16 id;
    u8 type, hash, mask;
} sigschemes[] = {
    { 0x0403, SIG_ECDSA, HASH_SHA256, TLS_SIG_ECDSA },
    { 0x0804, SIG_RSA_PSS, HASH_SHA256, TLS_SIG_PSS },
    { 0x0401, SIG_RSA_PKCS1, HASH_SHA256, TLS_SIG_PKCS1 },
    { 0x0503, SIG_ECDSA, HASH_SHA384, TLS_SIG_ECDSA },
    { 0x0805, SIG_RSA_PSS, HASH_SHA384, TLS_SIG_PSS },
    { 0x0501, SIG_RSA_PKCS1, HASH_SHA384, TLS_SIG_PKCS1 },
    { 0x0806, SIG_RSA_PSS, HASH_SHA512, TLS_SIG_PSS },
    { 0x0601, SIG_RSA_PKCS1, HASH_SHA512, TLS_SIG_PKCS1 },
    { 0x0201, SIG_RSA_PKCS1, HASH_SHA1, TLS_SIG_PKCS1 },
    { 0x0203, SIG_ECDSA, HASH_SHA1, TLS_SIG_ECDSA },
};
#define NSIGS (int)(sizeof sigschemes / sizeof sigschemes[0])

#define G_X25519 0x001d
#define G_P256 0x0017
#define G_P384 0x0018

struct aead_state {
    int type;
    gcm_ctx gcm;
    u8 key[32];
    u8 iv[12];
    u64 seq;
};

struct tls_conn {
    struct tls_io io;
    struct tls_policy pol;
    char host[256];
    const struct suite *cs;
    int version;
    struct aead_state rd, wr;
    u8 secret_c[48], secret_s[48];      /* TLS 1.3 application traffic secrets (for KeyUpdate) */
    /* raw record input */
    u8 *raw;
    int rawlen;
    /* the current record's content */
    u8 *pt;
    int ptpos, ptlen, pttype;
    /* handshake messages not yet consumed */
    u8 *hs;
    int hslen, hscap;
    /* transcript: every handshake message so far */
    u8 *tr;
    int trlen, trcap;
    u8 crandom[32], srandom[32], sessid[32];
    u8 x25519_priv[32], x25519_pub[32];
    u8 p256_priv[32], p256_pub[65];
    u8 p384_priv[48], p384_pub[97];
    int offer_x25519, offer_p256, offer_p384;
    u8 cookie[512];
    int cookielen;
    u8 master[48];
    int ems, reneg_ok, cert_requested;
    /* the server's certificates */
    u8 *certbuf;
    struct x509 chain[MAX_CHAIN];
    int nchain;
    struct tls_info info;
    int closed, failed, handshaken;
    char err[160];
};

/* ------------------------------------------------------------------ small helpers */
static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static void fail_msg(struct tls_conn *t, const char *m)
{
    int i = 0;
    for (; m[i] && i < (int)sizeof t->err - 1; i++)
        t->err[i] = m[i];
    t->err[i] = 0;
}

static int grow(u8 **buf, int *cap, int need)
{
    if (need <= *cap)
        return 0;
    int nc = *cap ? *cap : 4096;
    while (nc < need)
        nc *= 2;
    u8 *nb = tls_alloc(nc);
    if (!nb)
        return -1;
    if (*buf) {
        memcpy(nb, *buf, *cap);
        tls_free(*buf);
    }
    *buf = nb;
    *cap = nc;
    return 0;
}

static int tr_add(struct tls_conn *t, const u8 *p, int n)
{
    if (grow(&t->tr, &t->trcap, t->trlen + n))
        return -1;
    memcpy(t->tr + t->trlen, p, n);
    t->trlen += n;
    return 0;
}

static void tr_hash(struct tls_conn *t, u8 *out)
{
    hash_once(t->cs->hash, t->tr, t->trlen, out);
}

static int hlen(struct tls_conn *t) { return hash_len(t->cs->hash); }

static void expand_label(int alg, const u8 *secret, const char *label, const u8 *ctx, int ctxlen, u8 *out, int outlen)
{
    u8 info[256];
    int ll = slen(label), n = 0;
    info[n++] = (u8)(outlen >> 8);
    info[n++] = (u8)outlen;
    info[n++] = (u8)(6 + ll);
    memcpy(info + n, "tls13 ", 6);
    n += 6;
    memcpy(info + n, label, ll);
    n += ll;
    info[n++] = (u8)ctxlen;
    if (ctxlen)
        memcpy(info + n, ctx, ctxlen);
    n += ctxlen;
    hkdf_expand(alg, secret, hash_len(alg), info, n, out, outlen);
}

/* ------------------------------------------------------------------ records */
static int io_send(struct tls_conn *t, const u8 *p, int n)
{
    while (n > 0) {
        int k = t->io.send(t->io.ctx, p, n);
        if (k <= 0) {
            fail_msg(t, "connection lost while sending");
            return TLSE_IO;
        }
        p += k;
        n -= k;
    }
    return 0;
}

static void set_keys(struct aead_state *s, int aead, const u8 *key, int keylen, const u8 *iv)
{
    memset(s, 0, sizeof *s);
    s->type = aead;
    memcpy(s->key, key, keylen);
    memcpy(s->iv, iv, 12);
    if (aead == A_GCM)
        gcm_init(&s->gcm, key, keylen);
}

static void nonce_for(const struct aead_state *s, u8 nonce[12])
{
    memcpy(nonce, s->iv, 12);
    for (int i = 0; i < 8; i++)
        nonce[4 + i] ^= (u8)(s->seq >> (56 - 8 * i));
}

static int write_record(struct tls_conn *t, int type, const u8 *data, int n)
{
    u8 *rec = tls_alloc(REC_PLAIN + 64);
    if (!rec)
        return TLSE_NOMEM;
    int rc = 0;
    do {
        int k = n > REC_PLAIN ? REC_PLAIN : n;
        struct aead_state *w = &t->wr;
        int len;
        if (!w->type) {
            rec[0] = (u8)type;
            rec[1] = 3;
            rec[2] = t->handshaken || t->version ? 3 : 1;
            memcpy(rec + 5, data, k);
            len = k;
        } else if (t->version == TLS_V13) {
            u8 nonce[12], aad[5];
            memcpy(rec + 5, data, k);
            rec[5 + k] = (u8)type;
            int inner = k + 1;
            len = inner + 16;
            rec[0] = 23;
            rec[1] = 3;
            rec[2] = 3;
            st16be(rec + 3, len);
            memcpy(aad, rec, 5);
            nonce_for(w, nonce);
            if (w->type == A_GCM)
                gcm_seal(&w->gcm, nonce, 12, aad, 5, rec + 5, inner, rec + 5, rec + 5 + inner);
            else
                chachapoly_seal(w->key, nonce, aad, 5, rec + 5, inner, rec + 5, rec + 5 + inner);
        } else {
            u8 nonce[12], aad[13];
            st64be(aad, w->seq);
            aad[8] = (u8)type;
            aad[9] = 3;
            aad[10] = 3;
            st16be(aad + 11, k);
            rec[0] = (u8)type;
            rec[1] = 3;
            rec[2] = 3;
            if (w->type == A_GCM) {
                memcpy(nonce, w->iv, 4);
                st64be(nonce + 4, w->seq);
                memcpy(rec + 5, nonce + 4, 8);
                gcm_seal(&w->gcm, nonce, 12, aad, 13, data, k, rec + 13, rec + 13 + k);
                len = 8 + k + 16;
            } else {
                nonce_for(w, nonce);
                chachapoly_seal(w->key, nonce, aad, 13, data, k, rec + 5, rec + 5 + k);
                len = k + 16;
            }
        }
        st16be(rec + 3, len);
        if (w->type)
            w->seq++;
        rc = io_send(t, rec, 5 + len);
        data += k;
        n -= k;
    } while (!rc && n > 0);
    tls_free(rec);
    return rc;
}

static void send_alert(struct tls_conn *t, int desc)
{
    u8 a[2] = { desc == 0 ? 1 : 2, (u8)desc };
    if (!t->failed)
        write_record(t, 21, a, 2);
}

static int fatal(struct tls_conn *t, int alert, int code, const char *msg)
{
    if (!t->err[0])
        fail_msg(t, msg);
    if (alert >= 0)
        send_alert(t, alert);
    t->failed = 1;
    return code;
}

/* read exactly n raw bytes into t->raw + t->rawlen */
static int io_fill(struct tls_conn *t, int n)
{
    while (t->rawlen < n) {
        int k = t->io.recv(t->io.ctx, t->raw + t->rawlen, n - t->rawlen);
        if (k == 0)
            return TLSE_CLOSED;
        if (k < 0)
            return TLSE_IO;
        t->rawlen += k;
    }
    return 0;
}

/* read one record into t->pt (decrypted); returns its content type or < 0 */
static int read_record(struct tls_conn *t)
{
    t->rawlen = 0;
    int rc = io_fill(t, 5);
    if (rc) {
        if (rc == TLSE_CLOSED && t->handshaken)
            return rc;
        return fatal(t, -1, rc, rc == TLSE_CLOSED ? "the server closed the connection" : "connection lost");
    }
    int type = t->raw[0], len = (int)ld16be(t->raw + 3);
    if (t->raw[1] != 3 || len > REC_MAX)
        return fatal(t, 22, TLSE_PROTOCOL, "the server did not answer with TLS");
    rc = io_fill(t, 5 + len);
    if (rc)
        return fatal(t, -1, rc, "connection lost in a record");
    u8 *body = t->raw + 5;
    struct aead_state *r = &t->rd;
    t->ptpos = 0;
    if (type == 20 && (t->version == TLS_V13 || !r->type)) {
        /* ChangeCipherSpec: meaningful only in TLS 1.2 before encryption starts */
        t->pt = body;
        t->ptlen = len;
        t->pttype = 20;
        return 20;
    }
    if (!r->type) {
        t->pt = body;
        t->ptlen = len;
        t->pttype = type;
        return type;
    }
    u8 nonce[12];
    if (t->version == TLS_V13) {
        if (type != 23 || len < 17)
            return fatal(t, 10, TLSE_PROTOCOL, "unexpected record");
        nonce_for(r, nonce);
        int n = len - 16;
        int bad = r->type == A_GCM ? gcm_open(&r->gcm, nonce, 12, t->raw, 5, body, n, body, body + n)
                                   : chachapoly_open(r->key, nonce, t->raw, 5, body, n, body, body + n);
        if (bad)
            return fatal(t, 20, TLSE_CRYPTO, "a record failed to decrypt (bad_record_mac)");
        r->seq++;
        while (n > 0 && !body[n - 1])
            n--;
        if (!n)
            return fatal(t, 10, TLSE_PROTOCOL, "empty inner record");
        t->pttype = body[n - 1];
        t->pt = body;
        t->ptlen = n - 1;
        return t->pttype;
    }
    /* TLS 1.2 AEAD */
    u8 aad[13];
    int n;
    u8 *ct;
    if (r->type == A_GCM) {
        if (len < 24)
            return fatal(t, 20, TLSE_CRYPTO, "short record");
        memcpy(nonce, r->iv, 4);
        memcpy(nonce + 4, body, 8);
        ct = body + 8;
        n = len - 24;
    } else {
        if (len < 16)
            return fatal(t, 20, TLSE_CRYPTO, "short record");
        nonce_for(r, nonce);
        ct = body;
        n = len - 16;
    }
    st64be(aad, r->seq);
    aad[8] = (u8)type;
    aad[9] = 3;
    aad[10] = 3;
    st16be(aad + 11, n);
    int bad = r->type == A_GCM ? gcm_open(&r->gcm, nonce, 12, aad, 13, ct, n, ct, ct + n)
                               : chachapoly_open(r->key, nonce, aad, 13, ct, n, ct, ct + n);
    if (bad)
        return fatal(t, 20, TLSE_CRYPTO, "a record failed to decrypt (bad_record_mac)");
    r->seq++;
    t->pt = ct;
    t->ptlen = n;
    t->pttype = type;
    return type;
}

static int handle_alert(struct tls_conn *t)
{
    if (t->ptlen < 2)
        return fatal(t, 50, TLSE_PROTOCOL, "malformed alert");
    int level = t->pt[0], desc = t->pt[1];
    if (desc == 0) {
        t->closed = 1;
        return TLSE_CLOSED;
    }
    if (level == 1 && desc != 0)
        return 0;       /* warning: ignore (e.g. no_renegotiation) */
    static const char hex[] = "0123456789";
    char m[64] = "the server sent alert ";
    int p = slen(m);
    if (desc >= 100)
        m[p++] = hex[desc / 100];
    if (desc >= 10)
        m[p++] = hex[desc / 10 % 10];
    m[p++] = hex[desc % 10];
    const char *name = desc == 40 ? " (handshake_failure)" : desc == 70 ? " (protocol_version)"
                     : desc == 42 ? " (bad_certificate)" : desc == 47 ? " (illegal_parameter)"
                     : desc == 80 ? " (internal_error)" : desc == 112 ? " (unrecognized_name)"
                     : desc == 120 ? " (no_application_protocol)" : desc == 20 ? " (bad_record_mac)" : "";
    for (int i = 0; name[i] && p < 63; i++)
        m[p++] = name[i];
    m[p] = 0;
    fail_msg(t, m);
    t->failed = 1;
    return TLSE_ALERT;
}

/* next handshake message: type and body; the whole message (with header) is added to the transcript
 * unless notr is set */
static int next_hs(struct tls_conn *t, int *type, u8 **body, int *len, int add_tr)
{
    for (;;) {
        if (t->hslen >= 4) {
            int l = (int)ld24be(t->hs + 1);
            if (l > HS_MAX)
                return fatal(t, 50, TLSE_PROTOCOL, "handshake message too large");
            if (t->hslen >= 4 + l) {
                /* hand out a copy so the buffer can shift */
                u8 *m = tls_alloc(4 + l);
                if (!m)
                    return fatal(t, 80, TLSE_NOMEM, "out of memory");
                memcpy(m, t->hs, 4 + l);
                memmove(t->hs, t->hs + 4 + l, t->hslen - 4 - l);
                t->hslen -= 4 + l;
                if (add_tr && tr_add(t, m, 4 + l)) {
                    tls_free(m);
                    return fatal(t, 80, TLSE_NOMEM, "out of memory");
                }
                *type = m[0];
                *body = m;          /* caller frees; body starts at m + 4 */
                *len = l;
                return 0;
            }
        }
        int rt = read_record(t);
        if (rt < 0)
            return rt;
        if (rt == 20)
            continue;       /* compatibility ChangeCipherSpec (1.3) */
        if (rt == 21) {
            int rc = handle_alert(t);
            if (rc)
                return rc == TLSE_CLOSED ? fatal(t, -1, TLSE_CLOSED, "the server closed the connection") : rc;
            continue;
        }
        if (rt != 22)
            return fatal(t, 10, TLSE_PROTOCOL, "unexpected record during the handshake");
        if (grow(&t->hs, &t->hscap, t->hslen + t->ptlen))
            return fatal(t, 80, TLSE_NOMEM, "out of memory");
        memcpy(t->hs + t->hslen, t->pt, t->ptlen);
        t->hslen += t->ptlen;
    }
}

static int send_hs(struct tls_conn *t, int type, const u8 *body, int len)
{
    u8 *m = tls_alloc(4 + len);
    if (!m)
        return TLSE_NOMEM;
    m[0] = (u8)type;
    st24be(m + 1, len);
    memcpy(m + 4, body, len);
    int rc = tr_add(t, m, 4 + len) ? TLSE_NOMEM : write_record(t, 22, m, 4 + len);
    tls_free(m);
    return rc;
}

/* ------------------------------------------------------------------ ClientHello */
static int is_ip(const char *h)
{
    for (; *h; h++)
        if (!((*h >= '0' && *h <= '9') || *h == '.' || *h == ':'))
            return 0;
    return 1;
}

static int build_client_hello(struct tls_conn *t, u8 *out, int hrr_group)
{
    int n = 0, min = t->pol.min_version ? t->pol.min_version : TLS_V12;
    int max = t->pol.max_version ? t->pol.max_version : TLS_V13;
    u32 smask = t->pol.suites ? t->pol.suites : 7, gmask = t->pol.groups ? t->pol.groups : 7;
    u32 sigmask = t->pol.sigs ? t->pol.sigs : 7;
    out[n++] = 3;
    out[n++] = 3;
    memcpy(out + n, t->crandom, 32);
    n += 32;
    out[n++] = 32;
    memcpy(out + n, t->sessid, 32);
    n += 32;
    int cl = n;
    n += 2;
    for (int i = 0; i < NSUITES; i++) {
        const struct suite *s = &suites[i];
        if (!(s->mask & smask) || s->version < min || s->version > max)
            continue;
        st16be(out + n, s->id);
        n += 2;
    }
    if (max >= TLS_V12 && min <= TLS_V12) {
        st16be(out + n, 0x00ff);    /* TLS_EMPTY_RENEGOTIATION_INFO_SCSV */
        n += 2;
    }
    st16be(out + cl, n - cl - 2);
    out[n++] = 1;
    out[n++] = 0;
    int el = n;
    n += 2;
    /* server_name */
    if (t->host[0] && !is_ip(t->host)) {
        int hl = slen(t->host);
        st16be(out + n, 0);
        st16be(out + n + 2, hl + 5);
        st16be(out + n + 4, hl + 3);
        out[n + 6] = 0;
        st16be(out + n + 7, hl);
        memcpy(out + n + 9, t->host, hl);
        n += 9 + hl;
    }
    /* supported_groups */
    {
        int start = n;
        n += 6;
        if (gmask & TLS_G_X25519) { st16be(out + n, G_X25519); n += 2; }
        if (gmask & TLS_G_P256) { st16be(out + n, G_P256); n += 2; }
        if (gmask & TLS_G_P384) { st16be(out + n, G_P384); n += 2; }
        st16be(out + start, 10);
        st16be(out + start + 2, n - start - 4);
        st16be(out + start + 4, n - start - 6);
    }
    /* ec_point_formats: uncompressed */
    memcpy(out + n, "\x00\x0b\x00\x02\x01\x00", 6);
    n += 6;
    /* signature_algorithms */
    {
        int start = n;
        n += 6;
        for (int i = 0; i < NSIGS; i++)
            if (sigschemes[i].mask & sigmask) {
                st16be(out + n, sigschemes[i].id);
                n += 2;
            }
        st16be(out + start, 13);
        st16be(out + start + 2, n - start - 4);
        st16be(out + start + 4, n - start - 6);
    }
    /* ALPN */
    const char *alpn = t->pol.alpn ? t->pol.alpn : "http/1.1";
    if (alpn[0]) {
        int al = slen(alpn);
        st16be(out + n, 16);
        st16be(out + n + 2, al + 3);
        st16be(out + n + 4, al + 1);
        out[n + 6] = (u8)al;
        memcpy(out + n + 7, alpn, al);
        n += 7 + al;
    }
    if (min <= TLS_V12) {
        memcpy(out + n, "\x00\x17\x00\x00", 4);         /* extended_master_secret */
        n += 4;
        memcpy(out + n, "\xff\x01\x00\x01\x00", 5);     /* renegotiation_info */
        n += 5;
    }
    if (max >= TLS_V13) {
        /* supported_versions */
        int start = n;
        n += 5;
        st16be(out + n, TLS_V13);
        n += 2;
        if (min <= TLS_V12) {
            st16be(out + n, TLS_V12);
            n += 2;
        }
        st16be(out + start, 43);
        st16be(out + start + 2, n - start - 4);
        out[start + 4] = (u8)(n - start - 5);
        memcpy(out + n, "\x00\x2d\x00\x02\x01\x01", 6);   /* psk_key_exchange_modes: psk_dhe_ke */
        n += 6;
        /* key_share */
        start = n;
        n += 6;
        if (t->offer_x25519) {
            st16be(out + n, G_X25519);
            st16be(out + n + 2, 32);
            memcpy(out + n + 4, t->x25519_pub, 32);
            n += 36;
        }
        if (t->offer_p256) {
            st16be(out + n, G_P256);
            st16be(out + n + 2, 65);
            memcpy(out + n + 4, t->p256_pub, 65);
            n += 69;
        }
        if (t->offer_p384) {
            st16be(out + n, G_P384);
            st16be(out + n + 2, 97);
            memcpy(out + n + 4, t->p384_pub, 97);
            n += 101;
        }
        st16be(out + start, 51);
        st16be(out + start + 2, n - start - 4);
        st16be(out + start + 4, n - start - 6);
        if (t->cookielen) {
            st16be(out + n, 44);
            st16be(out + n + 2, t->cookielen + 2);
            st16be(out + n + 4, t->cookielen);
            memcpy(out + n + 6, t->cookie, t->cookielen);
            n += 6 + t->cookielen;
        }
    }
    (void)hrr_group;
    st16be(out + el, n - el - 2);
    return n;
}

/* ------------------------------------------------------------------ key exchange */
static int make_share(struct tls_conn *t, int group)
{
    if (group == G_X25519) {
        tls_random(t->x25519_priv, 32);
        x25519_base(t->x25519_pub, t->x25519_priv);
        t->offer_x25519 = 1;
        return 0;
    }
    if (group == G_P256) {
        t->offer_p256 = 1;
        return ec_keygen(CURVE_P256, t->p256_priv, t->p256_pub);
    }
    if (group == G_P384) {
        t->offer_p384 = 1;
        return ec_keygen(CURVE_P384, t->p384_priv, t->p384_pub);
    }
    return -1;
}

/* the ECDHE shared secret for the server's share; returns its length or < 0 */
static int shared_secret(struct tls_conn *t, int group, const u8 *peer, int plen, u8 *out)
{
    if (group == G_X25519 && t->offer_x25519) {
        if (plen != 32)
            return -1;
        x25519(out, t->x25519_priv, peer);
        u8 z = 0;
        for (int i = 0; i < 32; i++)
            z |= out[i];
        return z ? 32 : -1;
    }
    if (group == G_P256 && t->offer_p256)
        return ec_ecdh(CURVE_P256, t->p256_priv, peer, plen, out) ? -1 : 32;
    if (group == G_P384 && t->offer_p384)
        return ec_ecdh(CURVE_P384, t->p384_priv, peer, plen, out) ? -1 : 48;
    return -1;
}

/* ------------------------------------------------------------------ certificates */
static int parse_chain(struct tls_conn *t, const u8 *p, int len, int v13)
{
    int pos = 0;
    t->nchain = 0;
    if (t->certbuf)
        tls_free(t->certbuf);
    t->certbuf = tls_alloc(len ? len : 1);
    if (!t->certbuf)
        return -1;
    memcpy(t->certbuf, p, len);
    p = t->certbuf;
    if (v13) {
        if (len < 1 || 1 + p[0] > len)
            return -1;
        pos = 1 + p[0];     /* certificate_request_context */
    }
    if (pos + 3 > len)
        return -1;
    int total = (int)ld24be(p + pos);
    pos += 3;
    if (pos + total != len)
        return -1;
    while (pos < len) {
        if (pos + 3 > len)
            return -1;
        int cl = (int)ld24be(p + pos);
        pos += 3;
        if (pos + cl > len)
            return -1;
        if (t->nchain < MAX_CHAIN) {
            if (x509_parse(&t->chain[t->nchain], p + pos, cl)) {
                if (!t->nchain)
                    return -1;      /* the leaf must parse */
            } else
                t->nchain++;
        }
        pos += cl;
        if (v13) {
            if (pos + 2 > len)
                return -1;
            pos += 2 + (int)ld16be(p + pos);
        }
    }
    return t->nchain ? 0 : -1;
}

static int same_der(const struct x509 *a, const struct x509 *b)
{
    return a->derlen == b->derlen && !memcmp(a->der, b->der, a->derlen);
}

static void verify_chain(struct tls_conn *t)
{
    const struct x509 *roots;
    int nroots = tls_trusted_roots(&roots);
    const struct x509 *cur = &t->chain[0];
    int flags = TLSV_UNKNOWN_CA, used[MAX_CHAIN] = { 0 };
    used[0] = 1;
    for (int depth = 0; depth < MAX_CHAIN + 1; depth++) {
        int done = 0;
        for (int r = 0; r < nroots && !done; r++) {
            if (same_der(cur, &roots[r])) {
                flags &= ~TLSV_UNKNOWN_CA;
                done = 1;
            } else if (cur->issuerlen == roots[r].subjectlen &&
                       !memcmp(cur->issuer, roots[r].subject, cur->issuerlen) && !x509_verify(cur, &roots[r])) {
                flags &= ~TLSV_UNKNOWN_CA;
                done = 1;
            }
        }
        if (done)
            break;
        int next = -1;
        for (int i = 1; i < t->nchain; i++)
            if (!used[i] && cur->issuerlen == t->chain[i].subjectlen &&
                !memcmp(cur->issuer, t->chain[i].subject, cur->issuerlen)) {
                next = i;
                break;
            }
        if (next < 0)
            break;
        if (x509_verify(cur, &t->chain[next])) {
            flags |= TLSV_BAD_CHAIN;
            break;
        }
        used[next] = 1;
        cur = &t->chain[next];
    }
    const struct x509 *leaf = &t->chain[0];
    if (!x509_match_host(leaf, t->host))
        flags |= TLSV_BAD_NAME;
    s64 now = tls_time();
    if (now < leaf->not_before || now > leaf->not_after)
        flags |= TLSV_DATE;
    t->info.verify = flags;
    t->info.chain_len = t->nchain;
    t->info.not_before = leaf->not_before;
    t->info.not_after = leaf->not_after;
    x509_name_text(leaf->subject, leaf->subjectlen, t->info.subject, sizeof t->info.subject);
    x509_name_text(leaf->issuer, leaf->issuerlen, t->info.issuer, sizeof t->info.issuer);
    x509_cn(leaf->subject, leaf->subjectlen, t->info.cn, sizeof t->info.cn);
    if (leaf->keytype == KEY_RSA) {
        size_t nl = leaf->nlen;
        int top = 7;
        while (top > 0 && !((leaf->n[0] >> top) & 1))
            top--;
        t->info.keybits = (int)((nl - 1) * 8 + top + 1);
    } else if (leaf->keytype == KEY_EC)
        t->info.keybits = leaf->curve == CURVE_P384 ? 384 : 256;
}

/* verify the server's handshake signature with the leaf key */
static int verify_hs_sig(struct tls_conn *t, int scheme, const u8 *data, int dlen, const u8 *sig, int slen_)
{
    const struct x509 *leaf = &t->chain[0];
    int idx = -1;
    for (int i = 0; i < NSIGS; i++)
        if (sigschemes[i].id == scheme)
            idx = i;
    if (idx < 0)
        return -1;
    u32 sigmask = t->pol.sigs ? t->pol.sigs : 7;
    if (!(sigschemes[idx].mask & sigmask))
        return -1;
    int type = sigschemes[idx].type, h = sigschemes[idx].hash;
    if (t->version == TLS_V13 && (type == SIG_RSA_PKCS1 || h == HASH_SHA1))
        return -1;
    t->info.sigscheme = scheme;
    return x509_verify_signed(leaf, data, dlen, type, h, h, type == SIG_RSA_PSS ? hash_len(h) : -1, sig, slen_);
}

/* ------------------------------------------------------------------ extension scanning */
struct ext {
    const u8 *p;
    int len;
};

static int find_ext(const u8 *exts, int elen, int id, struct ext *out)
{
    int pos = 0;
    while (pos + 4 <= elen) {
        int t = (int)ld16be(exts + pos), l = (int)ld16be(exts + pos + 2);
        if (pos + 4 + l > elen)
            return -1;
        if (t == id) {
            out->p = exts + pos + 4;
            out->len = l;
            return 1;
        }
        pos += 4 + l;
    }
    return 0;
}

static void take_alpn(struct tls_conn *t, const u8 *exts, int elen)
{
    struct ext e;
    if (find_ext(exts, elen, 16, &e) == 1 && e.len >= 3) {
        int l = e.p[2];
        if (l > 15)
            l = 15;
        if (3 + l <= e.len) {
            memcpy(t->info.alpn, e.p + 3, l);
            t->info.alpn[l] = 0;
        }
    }
}

static const u8 hrr_random[32] = { 0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
                                   0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c };

/* ------------------------------------------------------------------ TLS 1.3 */
static int hs13(struct tls_conn *t, int group, const u8 *share, int sharelen)
{
    int alg = t->cs->hash, hl = hlen(t);
    u8 ecdhe[48], zero[48], early[48], derived[48], hsec[48], chs[48], shs[48], th[48], emp[48], key[32], iv[12];
    int el = shared_secret(t, group, share, sharelen, ecdhe);
    if (el < 0)
        return fatal(t, 47, TLSE_CRYPTO, "the server's key share is invalid");
    t->info.group = group;
    memset(zero, 0, sizeof zero);
    hkdf_extract(alg, NULL, 0, zero, hl, early);
    hash_once(alg, "", 0, emp);
    expand_label(alg, early, "derived", emp, hl, derived, hl);
    hkdf_extract(alg, derived, hl, ecdhe, el, hsec);
    tr_hash(t, th);
    expand_label(alg, hsec, "c hs traffic", th, hl, chs, hl);
    expand_label(alg, hsec, "s hs traffic", th, hl, shs, hl);
    expand_label(alg, shs, "key", NULL, 0, key, t->cs->keylen);
    expand_label(alg, shs, "iv", NULL, 0, iv, 12);
    set_keys(&t->rd, t->cs->aead, key, t->cs->keylen, iv);
    int type, len, rc;
    u8 *m;
    /* EncryptedExtensions */
    if ((rc = next_hs(t, &type, &m, &len, 1)))
        return rc;
    if (type != 8) {
        tls_free(m);
        return fatal(t, 10, TLSE_PROTOCOL, "expected EncryptedExtensions");
    }
    if (len >= 2 && 2 + (int)ld16be(m + 4) <= len)
        take_alpn(t, m + 6, (int)ld16be(m + 4));
    tls_free(m);
    /* CertificateRequest? Certificate */
    if ((rc = next_hs(t, &type, &m, &len, 1)))
        return rc;
    if (type == 13) {
        t->cert_requested = 1;
        tls_free(m);
        if ((rc = next_hs(t, &type, &m, &len, 1)))
            return rc;
    }
    if (type != 11) {
        tls_free(m);
        return fatal(t, 10, TLSE_PROTOCOL, "expected Certificate (PSK resumption is not offered)");
    }
    if (parse_chain(t, m + 4, len, 1)) {
        tls_free(m);
        return fatal(t, 42, TLSE_CERT, "the server's certificate could not be parsed");
    }
    tls_free(m);
    verify_chain(t);
    /* CertificateVerify over the transcript so far */
    u8 thc[48];
    tr_hash(t, thc);
    if ((rc = next_hs(t, &type, &m, &len, 0)))
        return rc;
    if (type != 15 || len < 4 || 4 + (int)ld16be(m + 6) > len) {
        tls_free(m);
        return fatal(t, 10, TLSE_PROTOCOL, "expected CertificateVerify");
    }
    {
        u8 content[64 + 34 + 48];
        memset(content, 0x20, 64);
        memcpy(content + 64, "TLS 1.3, server CertificateVerify", 34);   /* includes the 0 separator */
        memcpy(content + 98, thc, hl);
        if (verify_hs_sig(t, (int)ld16be(m + 4), content, 98 + hl, m + 8, (int)ld16be(m + 6))) {
            tls_free(m);
            return fatal(t, 51, TLSE_CRYPTO, "the server's CertificateVerify signature is wrong");
        }
    }
    tr_add(t, m, 4 + len);
    tls_free(m);
    /* server Finished */
    u8 fk[48], want[48];
    tr_hash(t, th);
    expand_label(alg, shs, "finished", NULL, 0, fk, hl);
    hmac(alg, fk, hl, th, hl, want);
    if ((rc = next_hs(t, &type, &m, &len, 0)))
        return rc;
    if (type != 20 || len != hl || ct_memcmp(m + 4, want, hl)) {
        tls_free(m);
        return fatal(t, 51, TLSE_CRYPTO, "the server's Finished does not verify");
    }
    tr_add(t, m, 4 + len);
    tls_free(m);
    /* application secrets from the transcript through the server's Finished */
    u8 master[48];
    tr_hash(t, th);
    expand_label(alg, hsec, "derived", emp, hl, derived, hl);
    hkdf_extract(alg, derived, hl, zero, hl, master);
    expand_label(alg, master, "c ap traffic", th, hl, t->secret_c, hl);
    expand_label(alg, master, "s ap traffic", th, hl, t->secret_s, hl);
    /* our flight: (compatibility CCS), [empty Certificate], Finished, under the handshake keys */
    static const u8 ccs = 1;
    if ((rc = write_record(t, 20, &ccs, 1)))
        return rc;
    expand_label(alg, chs, "key", NULL, 0, key, t->cs->keylen);
    expand_label(alg, chs, "iv", NULL, 0, iv, 12);
    set_keys(&t->wr, t->cs->aead, key, t->cs->keylen, iv);
    if (t->cert_requested) {
        static const u8 empty[4] = { 0, 0, 0, 0 };
        if ((rc = send_hs(t, 11, empty, 4)))
            return rc;
    }
    tr_hash(t, th);
    expand_label(alg, chs, "finished", NULL, 0, fk, hl);
    hmac(alg, fk, hl, th, hl, want);
    if ((rc = send_hs(t, 20, want, hl)))
        return rc;
    expand_label(alg, t->secret_c, "key", NULL, 0, key, t->cs->keylen);
    expand_label(alg, t->secret_c, "iv", NULL, 0, iv, 12);
    set_keys(&t->wr, t->cs->aead, key, t->cs->keylen, iv);
    expand_label(alg, t->secret_s, "key", NULL, 0, key, t->cs->keylen);
    expand_label(alg, t->secret_s, "iv", NULL, 0, iv, 12);
    set_keys(&t->rd, t->cs->aead, key, t->cs->keylen, iv);
    wipe(ecdhe, sizeof ecdhe);
    wipe(hsec, sizeof hsec);
    wipe(master, sizeof master);
    wipe(chs, sizeof chs);
    wipe(shs, sizeof shs);
    wipe(key, sizeof key);
    return 0;
}

/* ------------------------------------------------------------------ TLS 1.2 */
static int hs12(struct tls_conn *t)
{
    int alg = t->cs->hash, type, len, rc;
    u8 *m;
    /* Certificate */
    if ((rc = next_hs(t, &type, &m, &len, 1)))
        return rc;
    if (type != 11) {
        tls_free(m);
        return fatal(t, 10, TLSE_PROTOCOL, "expected Certificate");
    }
    if (parse_chain(t, m + 4, len, 0)) {
        tls_free(m);
        return fatal(t, 42, TLSE_CERT, "the server's certificate could not be parsed");
    }
    tls_free(m);
    verify_chain(t);
    if (t->chain[0].keytype != t->cs->auth)
        return fatal(t, 43, TLSE_CERT, "the certificate's key does not match the cipher suite");
    /* ServerKeyExchange: ECDHE params + signature */
    if ((rc = next_hs(t, &type, &m, &len, 1)))
        return rc;
    if (type == 22) {       /* CertificateStatus (not requested, but tolerated) */
        tls_free(m);
        if ((rc = next_hs(t, &type, &m, &len, 1)))
            return rc;
    }
    if (type != 12 || len < 4 || m[4] != 3) {
        tls_free(m);
        return fatal(t, 10, TLSE_PROTOCOL, "expected an ECDHE ServerKeyExchange");
    }
    u8 *b = m + 4;
    int group = (int)ld16be(b + 1), pl = b[3];
    int plen = 4 + pl;
    if (plen + 4 > len) {
        tls_free(m);
        return fatal(t, 50, TLSE_PROTOCOL, "malformed ServerKeyExchange");
    }
    int scheme = (int)ld16be(b + plen), siglen = (int)ld16be(b + plen + 2);
    if (plen + 4 + siglen > len) {
        tls_free(m);
        return fatal(t, 50, TLSE_PROTOCOL, "malformed ServerKeyExchange");
    }
    {
        u8 *signed_data = tls_alloc(64 + plen);
        memcpy(signed_data, t->crandom, 32);
        memcpy(signed_data + 32, t->srandom, 32);
        memcpy(signed_data + 64, b, plen);
        int bad = verify_hs_sig(t, scheme, signed_data, 64 + plen, b + plen + 4, siglen);
        tls_free(signed_data);
        if (bad) {
            tls_free(m);
            return fatal(t, 51, TLSE_CRYPTO, "the server's key exchange signature is wrong");
        }
    }
    /* our share on the server's group */
    if (group == G_X25519 && !t->offer_x25519)
        make_share(t, G_X25519);
    else if (group == G_P256 && !t->offer_p256)
        make_share(t, G_P256);
    else if (group == G_P384 && !t->offer_p384)
        make_share(t, G_P384);
    u8 pms[48];
    int pmslen = shared_secret(t, group, b + 4, pl, pms);
    tls_free(m);
    if (pmslen < 0)
        return fatal(t, 47, TLSE_CRYPTO, "the server's ECDHE parameters are invalid or unsupported");
    t->info.group = group;
    /* CertificateRequest? then ServerHelloDone */
    for (;;) {
        if ((rc = next_hs(t, &type, &m, &len, 1)))
            return rc;
        tls_free(m);
        if (type == 13) {
            t->cert_requested = 1;
            continue;
        }
        if (type == 14)
            break;
        return fatal(t, 10, TLSE_PROTOCOL, "expected ServerHelloDone");
    }
    if (t->cert_requested) {
        static const u8 empty[3] = { 0, 0, 0 };
        if ((rc = send_hs(t, 11, empty, 3)))
            return rc;
    }
    /* ClientKeyExchange */
    u8 cke[100];
    const u8 *pub = group == G_X25519 ? t->x25519_pub : group == G_P256 ? t->p256_pub : t->p384_pub;
    int publen = group == G_X25519 ? 32 : group == G_P256 ? 65 : 97;
    cke[0] = (u8)publen;
    memcpy(cke + 1, pub, publen);
    if ((rc = send_hs(t, 16, cke, 1 + publen)))
        return rc;
    /* master secret */
    if (t->ems) {
        u8 sh[48];
        tr_hash(t, sh);
        tls12_prf(alg, pms, pmslen, "extended master secret", sh, hlen(t), t->master, 48);
    } else {
        u8 seed[64];
        memcpy(seed, t->crandom, 32);
        memcpy(seed + 32, t->srandom, 32);
        tls12_prf(alg, pms, pmslen, "master secret", seed, 64, t->master, 48);
    }
    wipe(pms, sizeof pms);
    /* key block */
    u8 seed[64], kb[2 * 32 + 2 * 12];
    memcpy(seed, t->srandom, 32);
    memcpy(seed + 32, t->crandom, 32);
    int kl = t->cs->keylen, ivl = t->cs->aead == A_GCM ? 4 : 12;
    tls12_prf(alg, t->master, 48, "key expansion", seed, 64, kb, 2 * kl + 2 * ivl);
    u8 civ[12], siv[12];
    memset(civ, 0, 12);
    memset(siv, 0, 12);
    memcpy(civ, kb + 2 * kl, ivl);
    memcpy(siv, kb + 2 * kl + ivl, ivl);
    static const u8 ccs = 1;
    if ((rc = write_record(t, 20, &ccs, 1)))
        return rc;
    set_keys(&t->wr, t->cs->aead, kb, kl, civ);
    u8 th[48], vd[12];
    tr_hash(t, th);
    tls12_prf(alg, t->master, 48, "client finished", th, hlen(t), vd, 12);
    if ((rc = send_hs(t, 20, vd, 12)))
        return rc;
    /* the server's ChangeCipherSpec and Finished */
    for (;;) {
        int rt = read_record(t);
        if (rt < 0)
            return rt;
        if (rt == 21) {
            rc = handle_alert(t);
            if (rc)
                return rc == TLSE_CLOSED ? fatal(t, -1, TLSE_CLOSED, "the server closed the connection") : rc;
            continue;
        }
        if (rt == 22) {     /* e.g. NewSessionTicket: keep for the transcript */
            if (grow(&t->hs, &t->hscap, t->hslen + t->ptlen))
                return fatal(t, 80, TLSE_NOMEM, "out of memory");
            memcpy(t->hs + t->hslen, t->pt, t->ptlen);
            t->hslen += t->ptlen;
            continue;
        }
        if (rt != 20 || t->ptlen != 1 || t->pt[0] != 1)
            return fatal(t, 10, TLSE_PROTOCOL, "expected ChangeCipherSpec");
        break;
    }
    /* anything before the CCS is a complete plaintext handshake message (NewSessionTicket) */
    while (t->hslen >= 4) {
        int l = (int)ld24be(t->hs + 1);
        if (t->hslen < 4 + l)
            return fatal(t, 10, TLSE_PROTOCOL, "handshake message split across ChangeCipherSpec");
        tr_add(t, t->hs, 4 + l);
        memmove(t->hs, t->hs + 4 + l, t->hslen - 4 - l);
        t->hslen -= 4 + l;
    }
    set_keys(&t->rd, t->cs->aead, kb + kl, kl, siv);
    wipe(kb, sizeof kb);
    tr_hash(t, th);
    tls12_prf(alg, t->master, 48, "server finished", th, hlen(t), vd, 12);
    if ((rc = next_hs(t, &type, &m, &len, 0)))
        return rc;
    int ok = type == 20 && len == 12 && !ct_memcmp(m + 4, vd, 12);
    tls_free(m);
    if (!ok)
        return fatal(t, 51, TLSE_CRYPTO, "the server's Finished does not verify");
    return 0;
}

/* ------------------------------------------------------------------ handshake driver */
int tls_handshake(struct tls_conn *t, const char *host, const struct tls_io *io, const struct tls_policy *pol)
{
    t->io = *io;
    if (pol)
        t->pol = *pol;
    int i = 0;
    for (; host && host[i] && i < (int)sizeof t->host - 1; i++)
        t->host[i] = host[i];
    t->host[i] = 0;
    tls_random(t->crandom, 32);
    tls_random(t->sessid, 32);
    int max = t->pol.max_version ? t->pol.max_version : TLS_V13;
    int min = t->pol.min_version ? t->pol.min_version : TLS_V12;
    u32 gmask = t->pol.groups ? t->pol.groups : 7;
    if (max >= TLS_V13) {
        /* key shares for X25519 and P-256; P-384 only on request (HelloRetryRequest) or when it is all we may use */
        if (gmask & TLS_G_X25519)
            make_share(t, G_X25519);
        if (gmask & TLS_G_P256)
            make_share(t, G_P256);
        if (!(gmask & (TLS_G_X25519 | TLS_G_P256)) && (gmask & TLS_G_P384))
            make_share(t, G_P384);
    }
    u8 *ch = tls_alloc(2048);
    if (!ch)
        return fatal(t, -1, TLSE_NOMEM, "out of memory");
    int chl = build_client_hello(t, ch, 0);
    int rc = send_hs(t, 1, ch, chl);
    if (rc) {
        tls_free(ch);
        t->failed = 1;
        return rc;
    }
    int type, len;
    u8 *m;
    for (int round = 0;; round++) {
        if ((rc = next_hs(t, &type, &m, &len, 1))) {
            tls_free(ch);
            return rc;
        }
        u8 *b = m + 4;
        if (type != 2 || len < 38) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 10, TLSE_PROTOCOL, "expected ServerHello");
        }
        int pos = 2;
        memcpy(t->srandom, b + pos, 32);
        pos += 32;
        int sidl = b[pos++];
        pos += sidl;
        if (pos + 3 > len) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 50, TLSE_PROTOCOL, "malformed ServerHello");
        }
        int suite = (int)ld16be(b + pos);
        pos += 3;       /* suite + compression */
        const u8 *exts = b + pos + 2;
        int elen = pos + 2 <= len ? (int)ld16be(b + pos) : 0;
        if (pos + 2 + elen > len)
            elen = 0;
        struct ext e;
        int version = TLS_V12;
        if (find_ext(exts, elen, 43, &e) == 1 && e.len == 2)
            version = (int)ld16be(e.p);
        else if (ld16be(b) != TLS_V12) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 70, TLSE_UNSUPPORTED, "the server does not speak TLS 1.2 or 1.3");
        }
        if (version < min || version > max) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 70, TLSE_UNSUPPORTED, "the server chose a TLS version that was not offered");
        }
        const struct suite *cs = NULL;
        for (int s = 0; s < NSUITES; s++)
            if (suites[s].id == suite && suites[s].version == version)
                cs = &suites[s];
        u32 smask = t->pol.suites ? t->pol.suites : 7;
        if (!cs || !(cs->mask & smask)) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 47, TLSE_UNSUPPORTED, "the server chose a cipher suite that was not offered");
        }
        t->cs = cs;
        t->version = version;
        t->info.version = version;
        t->info.suite = suite;
        if (version == TLS_V13 && !memcmp(t->srandom, hrr_random, 32)) {
            /* HelloRetryRequest: replace ClientHello1 in the transcript by its hash */
            if (round) {
                tls_free(m);
                tls_free(ch);
                return fatal(t, 10, TLSE_PROTOCOL, "a second HelloRetryRequest");
            }
            t->info.hrr = 1;
            int hl = hash_len(cs->hash);
            u8 mh[4 + 48];
            mh[0] = 254;
            mh[1] = mh[2] = 0;
            mh[3] = (u8)hl;
            int ch1len = t->trlen - (4 + len);
            hash_once(cs->hash, t->tr, ch1len, mh + 4);
            u8 *hrr = tls_alloc(4 + len);
            memcpy(hrr, m, 4 + len);
            t->trlen = 0;
            tr_add(t, mh, 4 + hl);
            tr_add(t, hrr, 4 + len);
            tls_free(hrr);
            int want = 0;
            if (find_ext(exts, elen, 51, &e) == 1 && e.len == 2)
                want = (int)ld16be(e.p);
            if (find_ext(exts, elen, 44, &e) == 1 && e.len >= 2 && (int)ld16be(e.p) + 2 <= e.len &&
                (int)ld16be(e.p) <= (int)sizeof t->cookie) {
                t->cookielen = (int)ld16be(e.p);
                memcpy(t->cookie, e.p + 2, t->cookielen);
            }
            tls_free(m);
            int allowed = (want == G_X25519 && (gmask & TLS_G_X25519)) || (want == G_P256 && (gmask & TLS_G_P256)) ||
                          (want == G_P384 && (gmask & TLS_G_P384));
            if (!allowed) {
                tls_free(ch);
                return fatal(t, 47, TLSE_UNSUPPORTED, "the server asked for a key share group that was not offered");
            }
            t->offer_x25519 = t->offer_p256 = t->offer_p384 = 0;
            make_share(t, want);
            chl = build_client_hello(t, ch, want);
            static const u8 ccs = 1;
            write_record(t, 20, &ccs, 1);
            if ((rc = send_hs(t, 1, ch, chl))) {
                tls_free(ch);
                t->failed = 1;
                return rc;
            }
            continue;
        }
        if (version == TLS_V12 && max >= TLS_V13 && !memcmp(t->srandom + 24, "DOWNGRD\x01", 8)) {
            tls_free(m);
            tls_free(ch);
            return fatal(t, 47, TLSE_PROTOCOL, "downgrade to TLS 1.2 detected");
        }
        if (version == TLS_V13) {
            if (find_ext(exts, elen, 51, &e) != 1 || e.len < 4 || 4 + (int)ld16be(e.p + 2) > e.len) {
                tls_free(m);
                tls_free(ch);
                return fatal(t, 109, TLSE_PROTOCOL, "the server sent no key share");
            }
            int group = (int)ld16be(e.p);
            u8 share[97];
            int shl = (int)ld16be(e.p + 2);
            if (shl > 97) {
                tls_free(m);
                tls_free(ch);
                return fatal(t, 47, TLSE_PROTOCOL, "bad key share");
            }
            memcpy(share, e.p + 4, shl);
            tls_free(m);
            tls_free(ch);
            rc = hs13(t, group, share, shl);
        } else {
            t->ems = find_ext(exts, elen, 23, &e) == 1;
            if (find_ext(exts, elen, 0xff01, &e) == 1 && (e.len != 1 || e.p[0] != 0)) {
                tls_free(m);
                tls_free(ch);
                return fatal(t, 40, TLSE_PROTOCOL, "bad renegotiation_info");
            }
            take_alpn(t, exts, elen);
            tls_free(m);
            tls_free(ch);
            rc = hs12(t);
        }
        break;
    }
    if (rc)
        return rc;
    t->handshaken = 1;
    tls_free(t->tr);
    t->tr = NULL;
    t->trlen = t->trcap = 0;
    return 0;
}

/* ------------------------------------------------------------------ application data */
static int key_update(struct tls_conn *t, u8 *secret, struct aead_state *s)
{
    int alg = t->cs->hash, hl = hash_len(alg);
    u8 ns[48], key[32], iv[12];
    expand_label(alg, secret, "traffic upd", NULL, 0, ns, hl);
    memcpy(secret, ns, hl);
    expand_label(alg, secret, "key", NULL, 0, key, t->cs->keylen);
    expand_label(alg, secret, "iv", NULL, 0, iv, 12);
    set_keys(s, t->cs->aead, key, t->cs->keylen, iv);
    return 0;
}

static int post_handshake(struct tls_conn *t)
{
    if (grow(&t->hs, &t->hscap, t->hslen + t->ptlen))
        return fatal(t, 80, TLSE_NOMEM, "out of memory");
    memcpy(t->hs + t->hslen, t->pt, t->ptlen);
    t->hslen += t->ptlen;
    t->ptlen = 0;
    while (t->hslen >= 4) {
        int l = (int)ld24be(t->hs + 1);
        if (t->hslen < 4 + l)
            break;
        int type = t->hs[0];
        if (t->version == TLS_V13 && type == 24 && l == 1) {
            int requested = t->hs[4];
            key_update(t, t->secret_s, &t->rd);
            if (requested) {
                u8 ku[5] = { 24, 0, 0, 1, 0 };
                int rc = write_record(t, 22, ku, 5);
                if (rc)
                    return rc;
                key_update(t, t->secret_c, &t->wr);
            }
        } else if (t->version == TLS_V12 && type == 0) {
            /* HelloRequest: renegotiation is not supported, say so */
            u8 a[2] = { 1, 100 };
            write_record(t, 21, a, 2);
        }
        /* NewSessionTicket and anything else: ignored */
        memmove(t->hs, t->hs + 4 + l, t->hslen - 4 - l);
        t->hslen -= 4 + l;
    }
    return 0;
}

int tls_read(struct tls_conn *t, void *buf, int n)
{
    if (t->failed)
        return TLSE_IO;
    for (;;) {
        if (t->pttype == 23 && t->ptpos < t->ptlen) {
            int k = t->ptlen - t->ptpos;
            if (k > n)
                k = n;
            memcpy(buf, t->pt + t->ptpos, k);
            t->ptpos += k;
            return k;
        }
        if (t->closed)
            return 0;
        int rt = read_record(t);
        if (rt == TLSE_CLOSED) {
            t->closed = 1;
            return 0;       /* the server closed without close_notify: treat as the end */
        }
        if (rt < 0)
            return rt;
        if (rt == 21) {
            int rc = handle_alert(t);
            if (rc == TLSE_CLOSED)
                return 0;
            if (rc)
                return rc;
            t->ptlen = 0;
        } else if (rt == 22) {
            int rc = post_handshake(t);
            if (rc)
                return rc;
        } else if (rt != 23) {
            t->ptlen = 0;
            if (rt != 20)
                return fatal(t, 10, TLSE_PROTOCOL, "unexpected record");
        }
    }
}

int tls_buffered(struct tls_conn *t) { return t->pttype == 23 ? t->ptlen - t->ptpos : 0; }

int tls_write(struct tls_conn *t, const void *buf, int n)
{
    if (t->failed || !t->handshaken)
        return TLSE_IO;
    int rc = write_record(t, 23, buf, n);
    if (rc) {
        t->failed = 1;
        return rc;
    }
    return n;
}

void tls_shutdown(struct tls_conn *t)
{
    if (t->handshaken && !t->failed)
        send_alert(t, 0);
}

struct tls_conn *tls_new(void)
{
    struct tls_conn *t = tls_alloc(sizeof *t);
    if (!t)
        return NULL;
    t->raw = tls_alloc(REC_MAX + 16);
    if (!t->raw) {
        tls_free(t);
        return NULL;
    }
    return t;
}

void tls_delete(struct tls_conn *t)
{
    if (!t)
        return;
    if (t->raw)
        tls_free(t->raw);
    if (t->hs)
        tls_free(t->hs);
    if (t->tr)
        tls_free(t->tr);
    if (t->certbuf)
        tls_free(t->certbuf);
    wipe(t, sizeof *t);
    tls_free(t);
}

const struct tls_info *tls_get_info(struct tls_conn *t) { return &t->info; }
const char *tls_error(struct tls_conn *t) { return t->err[0] ? t->err : "TLS error"; }

const char *tls_suite_name(int s)
{
    switch (s) {
    case 0x1301: return "TLS_AES_128_GCM_SHA256";
    case 0x1302: return "TLS_AES_256_GCM_SHA384";
    case 0x1303: return "TLS_CHACHA20_POLY1305_SHA256";
    case 0xC02B: return "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256";
    case 0xC02F: return "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256";
    case 0xC02C: return "TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384";
    case 0xC030: return "TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384";
    case 0xCCA9: return "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256";
    case 0xCCA8: return "TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256";
    }
    return "unknown";
}

const char *tls_group_name(int g)
{
    return g == G_X25519 ? "X25519" : g == G_P256 ? "P-256" : g == G_P384 ? "P-384" : "unknown";
}
