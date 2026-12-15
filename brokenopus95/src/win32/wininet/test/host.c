/* Host-side driver for the WININET crypto known-answer tests.
 * Reads one operation per line on stdin ("op hexarg hexarg ..."), prints the
 * result in hex (or OK / FAIL). run_kat.py feeds it vectors and compares the
 * answers with published values and with Python's cryptography module. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../crypto.h"

void tls_random(void *buf, size_t n)
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(buf, 1, n, f) != n)
        abort();
    fclose(f);
}
s64 tls_time(void) { return (s64)time(NULL); }
void *tls_alloc(size_t n) { return calloc(1, n ? n : 1); }
void tls_free(void *p) { free(p); }
static struct x509 roots[400];
static int nroots;
int tls_trusted_roots(const struct x509 **list) { *list = roots; return nroots; }
int host_add_root(const u8 *der, size_t len)
{
    u8 *copy = malloc(len);
    memcpy(copy, der, len);
    if (nroots >= 400 || x509_parse(&roots[nroots], copy, len))
        return -1;
    nroots++;
    return 0;
}

#ifndef NO_KAT_MAIN
static int unhex(const char *s, u8 *out)
{
    int n = 0;
    if (!strcmp(s, "-"))
        return 0;
    while (s[0] && s[1]) {
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (u8)v;
        s += 2;
    }
    return n;
}
static void hex(const u8 *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
    printf("\n");
}
static int halg(const char *s)
{
    if (!strcmp(s, "sha1")) return HASH_SHA1;
    if (!strcmp(s, "sha256")) return HASH_SHA256;
    if (!strcmp(s, "sha384")) return HASH_SHA384;
    if (!strcmp(s, "sha512")) return HASH_SHA512;
    return 0;
}

#define BIG (1 << 22)
static char line[BIG * 2 + 1000];
static u8 a[BIG], b[BIG], c[BIG], d[BIG], e[BIG], out[BIG];

int main(void)
{
    while (fgets(line, sizeof line, stdin)) {
        char *tok[10];
        int nt = 0;
        for (char *p = strtok(line, " \n"); p && nt < 10; p = strtok(NULL, " \n"))
            tok[nt++] = p;
        if (!nt)
            continue;
        const char *op = tok[0];
        if (!strcmp(op, "hash")) {
            int al = halg(tok[1]);
            int n = unhex(tok[2], a);
            hash_once(al, a, n, out);
            hex(out, hash_len(al));
        } else if (!strcmp(op, "hashsplit")) {     /* incremental update in odd pieces */
            int al = halg(tok[1]);
            int n = unhex(tok[2], a);
            hash_ctx h;
            hash_init(&h, al);
            int pos = 0, step = 1;
            while (pos < n) {
                int k = step < n - pos ? step : n - pos;
                hash_update(&h, a + pos, k);
                pos += k;
                step = step * 3 + 1;
            }
            hash_final(&h, out);
            hex(out, hash_len(al));
        } else if (!strcmp(op, "hmac")) {
            int al = halg(tok[1]);
            int kl = unhex(tok[2], a), ml = unhex(tok[3], b);
            hmac(al, a, kl, b, ml, out);
            hex(out, hash_len(al));
        } else if (!strcmp(op, "hkdf")) {
            int al = halg(tok[1]);
            int sl = unhex(tok[2], a), il = unhex(tok[3], b), fl = unhex(tok[4], c), len = atoi(tok[5]);
            u8 prk[64];
            hkdf_extract(al, a, sl, b, il, prk);
            hkdf_expand(al, prk, hash_len(al), c, fl, out, len);
            hex(out, len);
        } else if (!strcmp(op, "prf")) {
            int al = halg(tok[1]);
            int sl = unhex(tok[2], a), seedl = unhex(tok[4], c), len = atoi(tok[5]);
            tls12_prf(al, a, sl, tok[3], c, seedl, out, len);
            hex(out, len);
        } else if (!strcmp(op, "aes")) {
            int kl = unhex(tok[1], a);
            unhex(tok[2], b);
            aes_key k;
            aes_setkey(&k, a, kl);
            aes_encrypt(&k, b, out);
            hex(out, 16);
        } else if (!strcmp(op, "sbox")) {
            aes_sbox_test(out);
            hex(out, 256);
        } else if (!strcmp(op, "gcm_seal")) {
            int kl = unhex(tok[1], a), ivl = unhex(tok[2], b), al = unhex(tok[3], c), pl = unhex(tok[4], d);
            gcm_ctx g;
            gcm_init(&g, a, kl);
            gcm_seal(&g, b, ivl, c, al, d, pl, out, out + pl);
            hex(out, pl + 16);
        } else if (!strcmp(op, "gcm_open")) {
            int kl = unhex(tok[1], a), ivl = unhex(tok[2], b), al = unhex(tok[3], c), cl = unhex(tok[4], d);
            unhex(tok[5], e);
            gcm_ctx g;
            gcm_init(&g, a, kl);
            if (gcm_open(&g, b, ivl, c, al, d, cl, out, e))
                printf("FAIL\n");
            else
                hex(out, cl);
        } else if (!strcmp(op, "cp_seal")) {
            unhex(tok[1], a);
            unhex(tok[2], b);
            int al = unhex(tok[3], c), pl = unhex(tok[4], d);
            chachapoly_seal(a, b, c, al, d, pl, out, out + pl);
            hex(out, pl + 16);
        } else if (!strcmp(op, "cp_open")) {
            unhex(tok[1], a);
            unhex(tok[2], b);
            int al = unhex(tok[3], c), cl = unhex(tok[4], d);
            unhex(tok[5], e);
            if (chachapoly_open(a, b, c, al, d, cl, out, e))
                printf("FAIL\n");
            else
                hex(out, cl);
        } else if (!strcmp(op, "chacha")) {
            unhex(tok[1], a);
            unhex(tok[2], b);
            int ctr = atoi(tok[3]), pl = unhex(tok[4], d);
            chacha20_xor(a, ctr, b, d, out, pl);
            hex(out, pl);
        } else if (!strcmp(op, "poly")) {
            unhex(tok[1], a);
            int ml = unhex(tok[2], b);
            poly1305_ctx p;
            poly1305_init(&p, a);
            poly1305_update(&p, b, ml);
            poly1305_final(&p, out);
            hex(out, 16);
        } else if (!strcmp(op, "x25519")) {
            unhex(tok[1], a);
            unhex(tok[2], b);
            x25519(out, a, b);
            hex(out, 32);
        } else if (!strcmp(op, "ecpub")) {
            int cv = atoi(tok[1]);
            unhex(tok[2], a);
            if (ec_scalar_base(cv, a, out))
                printf("FAIL\n");
            else
                hex(out, 1 + 2 * ec_size(cv));
        } else if (!strcmp(op, "ecdh")) {
            int cv = atoi(tok[1]);
            unhex(tok[2], a);
            int pl = unhex(tok[3], b);
            if (ec_ecdh(cv, a, b, pl, out))
                printf("FAIL\n");
            else
                hex(out, ec_size(cv));
        } else if (!strcmp(op, "ecdsa")) {
            int cv = atoi(tok[1]);
            int pl = unhex(tok[2], a), hl = unhex(tok[3], b), sl = unhex(tok[4], c);
            printf("%s\n", ecdsa_verify_der(cv, a, pl, b, hl, c, sl) ? "FAIL" : "OK");
        } else if (!strcmp(op, "pkcs1")) {
            int nl = unhex(tok[1], a), el = unhex(tok[2], b), al = halg(tok[3]);
            unhex(tok[4], c);
            int sl = unhex(tok[5], d);
            printf("%s\n", rsa_verify_pkcs1(a, nl, b, el, al, c, d, sl) ? "FAIL" : "OK");
        } else if (!strcmp(op, "pss")) {
            int nl = unhex(tok[1], a), el = unhex(tok[2], b), al = halg(tok[3]);
            unhex(tok[4], c);
            int salt = atoi(tok[5]);
            int sl = unhex(tok[6], d);
            printf("%s\n", rsa_verify_pss(a, nl, b, el, al, c, al, salt, d, sl) ? "FAIL" : "OK");
        } else if (!strcmp(op, "inflate")) {
            int fmt = atoi(tok[1]);
            int il = unhex(tok[2], a);
            u8 *o;
            size_t ol;
            if (inflate_buffer(fmt, a, il, &o, &ol))
                printf("FAIL\n");
            else {
                hex(o, ol);
                tls_free(o);
            }
        } else if (!strcmp(op, "x509")) {
            int l = unhex(tok[1], a);
            struct x509 x;
            if (x509_parse(&x, a, l)) {
                printf("FAIL\n");
                continue;
            }
            char sub[256], iss[256];
            x509_name_text(x.subject, x.subjectlen, sub, sizeof sub);
            x509_name_text(x.issuer, x.issuerlen, iss, sizeof iss);
            int self = x509_verify(&x, &x);
            printf("v%d key=%d curve=%d sig=%d/%d nb=%lld na=%lld ca=%d self=%s host=%d|%s|%s\n", x.version,
                   x.keytype, x.curve, x.sigtype, x.sighash, (long long)x.not_before, (long long)x.not_after,
                   x.is_ca, self ? "no" : "yes", nt > 2 ? x509_match_host(&x, tok[2]) : -1, sub, iss);
        } else if (!strcmp(op, "verify")) {     /* cert issuer */
            int l1 = unhex(tok[1], a), l2 = unhex(tok[2], b);
            struct x509 x, y;
            if (x509_parse(&x, a, l1) || x509_parse(&y, b, l2))
                printf("FAIL parse\n");
            else
                printf("%s\n", x509_verify(&x, &y) ? "FAIL" : "OK");
        } else {
            printf("?\n");
        }
        fflush(stdout);
    }
    return 0;
}
#endif
