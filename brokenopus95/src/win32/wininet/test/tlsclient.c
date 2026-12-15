/* Host-side TLS client built from the WININET sources, for the handshake
 * tests in run_tls.py:  tlsclient host port [options] [path]
 *   -v12 / -v13         only that version
 *   -s aes128|aes256|chacha
 *   -g x25519|p256|p384
 *   -sig pkcs1|pss|ecdsa
 *   -root file.der      trust this root (repeatable)
 *   -sni name           the name sent and checked (default: host)
 * Prints one line "OK version suite group sigscheme verify=N alpn=... bytes=N"
 * followed by the first line of the HTTP response, or "ERR message". */
#include <arpa/inet.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../crypto.h"

int host_add_root(const u8 *der, size_t len);

static int s_send(void *ctx, const u8 *p, int n) { return (int)send(*(int *)ctx, p, n, 0); }
static int s_recv(void *ctx, u8 *p, int n) { return (int)recv(*(int *)ctx, p, n, 0); }

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: tlsclient host port [options] [path]\n");
        return 2;
    }
    const char *host = argv[1], *sni = argv[1], *path = "/";
    int port = atoi(argv[2]);
    struct tls_policy pol;
    memset(&pol, 0, sizeof pol);
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-v12"))
            pol.min_version = pol.max_version = TLS_V12;
        else if (!strcmp(argv[i], "-v13"))
            pol.min_version = pol.max_version = TLS_V13;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
            i++;
            pol.suites |= !strcmp(argv[i], "aes128") ? TLS_S_AES128GCM : !strcmp(argv[i], "aes256") ? TLS_S_AES256GCM : TLS_S_CHACHA;
        } else if (!strcmp(argv[i], "-g") && i + 1 < argc) {
            i++;
            pol.groups |= !strcmp(argv[i], "x25519") ? TLS_G_X25519 : !strcmp(argv[i], "p256") ? TLS_G_P256 : TLS_G_P384;
        } else if (!strcmp(argv[i], "-sig") && i + 1 < argc) {
            i++;
            pol.sigs |= !strcmp(argv[i], "pkcs1") ? TLS_SIG_PKCS1 : !strcmp(argv[i], "pss") ? TLS_SIG_PSS : TLS_SIG_ECDSA;
        } else if (!strcmp(argv[i], "-root") && i + 1 < argc) {
            FILE *f = fopen(argv[++i], "rb");
            static u8 buf[65536];
            size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
            if (f)
                fclose(f);
            if (!n || host_add_root(buf, n)) {
                printf("ERR bad root %s\n", argv[i]);
                return 1;
            }
        } else if (!strcmp(argv[i], "-pem") && i + 1 < argc) {
            /* a PEM bundle of roots, through the same decoder WININET uses for CERTS\*.cer */
            FILE *f = fopen(argv[++i], "rb");
            static char txt[1 << 20];
            size_t n = f ? fread(txt, 1, sizeof txt, f) : 0;
            if (f)
                fclose(f);
            const char *p = txt, *end = txt + n;
            int count = 0;
            while (p < end) {
                static u8 der[65536];
                const char *next;
                size_t dl = pem_decode(p, (size_t)(end - p), der, sizeof der, &next);
                if (dl && !host_add_root(der, dl))
                    count++;
                if (next <= p)
                    break;
                p = next;
            }
            fprintf(stderr, "%d roots loaded\n", count);
        } else if (!strcmp(argv[i], "-sni") && i + 1 < argc)
            sni = argv[++i];
        else
            path = argv[i];
    }
    struct addrinfo hints, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ports[16];
    snprintf(ports, sizeof ports, "%d", port);
    if (getaddrinfo(host, ports, &hints, &ai)) {
        printf("ERR resolve\n");
        return 1;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(s, ai->ai_addr, ai->ai_addrlen)) {
        printf("ERR connect\n");
        return 1;
    }
    struct tls_io io = { &s, s_send, s_recv };
    struct tls_conn *t = tls_new();
    int rc = tls_handshake(t, sni, &io, &pol);
    if (rc) {
        printf("ERR %s\n", tls_error(t));
        return 1;
    }
    char req[512];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, sni);
    if (tls_write(t, req, n) != n) {
        printf("ERR write %s\n", tls_error(t));
        return 1;
    }
    static char resp[1 << 20];
    int total = 0;
    for (;;) {
        int k = tls_read(t, resp + total, (int)sizeof resp - 1 - total);
        if (k < 0) {
            printf("ERR read %s\n", tls_error(t));
            return 1;
        }
        if (!k)
            break;
        total += k;
    }
    resp[total] = 0;
    const struct tls_info *in = tls_get_info(t);
    char *eol = strchr(resp, '\r');
    if (eol)
        *eol = 0;
    printf("OK %s %s %s sig=%04x verify=%d alpn=%s hrr=%d bits=%d bytes=%d cn=%s issuer=[%s] | %s\n",
           in->version == TLS_V13 ? "TLS1.3" : "TLS1.2", tls_suite_name(in->suite), tls_group_name(in->group),
           in->sigscheme, in->verify, in->alpn, in->hrr, in->keybits, total, in->cn, in->issuer, resp);
    tls_shutdown(t);
    tls_delete(t);
    close(s);
    return 0;
}
