/* WININET.DLL: the Internet client API over HTTP/1.1 and HTTPS.
 *
 * Handles are small heap objects (session -> connection -> request) with a
 * reference count, so a request that another thread is blocked in can be
 * closed: InternetCloseHandle shuts the socket down to wake the reader and
 * the memory goes when the last user lets go.
 *
 * A request runs over a transport connection: a WSOCK32 socket, with the
 * TLS client (tls.c) on top for https:// or INTERNET_FLAG_SECURE. Finished
 * connections go back to a per-session pool and are reused (HTTP/1.1
 * keep-alive); a reused connection the server has meanwhile closed is
 * retried once on a fresh one. Response bodies are handed out with chunked
 * transfer coding undone and gzip / deflate content coding inflated
 * (inflate.c), stopping at Content-Length, the last chunk or the end of the
 * connection. GET and HEAD follow up to ten redirects, also between http
 * and https, unless INTERNET_FLAG_NO_AUTO_REDIRECT is given. Cookies go into
 * an in-memory jar shared by the process.
 *
 * Certificates: the server's handshake signature is always verified. The
 * chain is checked against the roots in C:\INFINITY\SYSTEM\CERTS (*.cer,
 * *.crt, *.der or *.pem; none are shipped). A chain that does not reach a
 * root, a name mismatch or an expired certificate does NOT fail the
 * request: it succeeds as though INTERNET_FLAG_IGNORE_CERT_* and
 * SECURITY_FLAG_IGNORE_UNKNOWN_CA had been given, and
 * InternetQueryOption(INTERNET_OPTION_SECURITY_FLAGS) reports the matching
 * SECURITY_FLAG_IGNORE_* bits so the caller can warn. A caller that wants
 * the Windows behaviour (fail with ERROR_INTERNET_INVALID_CA and friends)
 * sets INTERNET_OPTION_INFINITY_STRICT_CERTS on the session. */
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#include <winsock2.h>
#include <windows.h>
/* the build defines _WININET_ for this directory, which is also the header guard */
#undef _WININET_
#include <wininet.h>
#include "sys.h"
#include "crypto.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

/* private options */
#define INTERNET_OPTION_INFINITY_TLS_POLICY   0x7F000010   /* DWORD[5]: min, max version, suites, groups, sigs */
#define INTERNET_OPTION_INFINITY_STRICT_CERTS 0x7F000011   /* DWORD: fail on unverified certificates */
#define INTERNET_OPTION_INFINITY_TLS_TEXT     0x7F000012   /* query: one-line protocol summary */
#define INTERNET_OPTION_INFINITY_REUSED       0x7F000013   /* query DWORD: the request ran on a pooled connection */
#ifndef ERROR_INTERNET_DECODING_FAILED
#define ERROR_INTERNET_DECODING_FAILED 12175
#endif

#define H_MAGIC 0x494E4554u     /* 'INET' */
enum { H_SESSION = 1, H_CONNECT, H_REQUEST };

#define HDR_MAX 32768
#define RBUF 16384
#define URL_MAX 2048
#define POOL_MAX 8
#define IDLE_MS 60000

struct conn {
    SOCKET s;
    struct tls_conn *tls;
    char host[256];
    INTERNET_PORT port;
    int secure;
    DWORD secflags;             /* SECURITY_FLAG_* for the certificate */
    char certtext[900];
    char tlstext[160];
    int keybits;
    DWORD idle_tick;
    struct conn *next;
    int rpos, rlen;
    char rbuf[RBUF];
};

struct hobj {
    u32 magic;
    int type;
    volatile LONG refs;
    volatile LONG closed;
    DWORD_PTR context;
    DWORD flags;
    struct hobj *parent;
    /* session */
    char agent[128];
    struct conn *pool;
    struct tls_policy pol;
    int strict;
    DWORD connect_timeout, recv_timeout, send_timeout;
    int decoding;
    INTERNET_STATUS_CALLBACK callback;
    /* connection */
    char host[256];
    INTERNET_PORT port;
    int secure;
    /* request */
    char verb[16];
    char path[URL_MAX];
    char extra[4096];           /* caller's additional request headers */
    struct conn *cn;
    SOCKET live;                /* the socket in use, for shutdown on close */
    char *hdr;                  /* raw response headers, CRLF separated, final blank line removed */
    int hdrlen;
    int status;
    char status_text[64];
    char version[16];
    s64 content_length;         /* -1 unknown */
    int chunked;
    s64 chunk_left;             /* bytes left in the current chunk, -1 = read a size line */
    int body_done, body_error;
    int keepalive;
    u64 body_read;
    struct inflater *zin;
    int zdone;
    char url[URL_MAX];
    DWORD secflags;
    char certtext[900];
    char tlstext[160];
    int keybits;
    int owns_parent;            /* InternetOpenUrl made the connection object for us */
    int reused;
};

static volatile LONG wsa_ready;
static CRITICAL_SECTION glock;
static volatile LONG glock_state;

static void lock(void)
{
    if (InterlockedCompareExchange((LONG *)&glock_state, 1, 0) == 0) {
        InitializeCriticalSection(&glock);
        glock_state = 2;
    }
    while (glock_state != 2)
        Sleep(0);
    EnterCriticalSection(&glock);
}
static void unlock(void) { LeaveCriticalSection(&glock); }

static void seterr(DWORD e) { SetLastError(e); }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return;
    for (; s[i] && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int strnicmp_(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        int x = lower((u8)a[i]), y = lower((u8)b[i]);
        if (x != y)
            return x - y;
        if (!x)
            return 0;
    }
    return 0;
}
static const char *stristr_(const char *h, const char *n, int hl)
{
    int nl = slen(n);
    for (int i = 0; i + nl <= hl; i++)
        if (!strnicmp_(h + i, n, nl))
            return h + i;
    return NULL;
}

/* ------------------------------------------------------------------ platform hooks for the TLS code */
void *tls_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void tls_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

s64 tls_time(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    u64 v = (u64)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
    return (s64)((v - 116444736000000000ULL) / 10000000ULL);
}

/* a hash DRBG: the kernel's SYS_RANDOM output and the time stamp counter are
 * mixed into a 32-byte state with SHA-256 on every call */
static u8 rng_state[32];
static u64 rng_counter;
static volatile LONG rng_lock;

static u64 rdtsc_(void)
{
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (u64)hi << 32 | lo;
}

void tls_random(void *buf, size_t n)
{
    while (InterlockedCompareExchange((LONG *)&rng_lock, 1, 0))
        Sleep(0);
    u8 fresh[64];
    SYSCALL(SYS_RANDOM, U(fresh), sizeof fresh);
    u64 extra[4] = { rdtsc_(), GetTickCount(), GetCurrentProcessId() ^ ((u64)GetCurrentThreadId() << 32),
                     rng_counter };
    hash_ctx h;
    hash_init(&h, HASH_SHA256);
    hash_update(&h, rng_state, 32);
    hash_update(&h, fresh, sizeof fresh);
    hash_update(&h, extra, sizeof extra);
    hash_final(&h, rng_state);
    u8 *out = buf;
    while (n) {
        u8 block[32];
        rng_counter++;
        u64 t = rdtsc_();
        hash_init(&h, HASH_SHA256);
        hash_update(&h, "out", 3);
        hash_update(&h, rng_state, 32);
        hash_update(&h, &rng_counter, 8);
        hash_update(&h, &t, 8);
        hash_final(&h, block);
        size_t k = n < 32 ? n : 32;
        memcpy(out, block, k);
        out += k;
        n -= k;
    }
    /* move the state on so earlier output cannot be recomputed from it */
    hash_init(&h, HASH_SHA256);
    hash_update(&h, "next", 4);
    hash_update(&h, rng_state, 32);
    hash_final(&h, rng_state);
    wipe(fresh, sizeof fresh);
    rng_lock = 0;
}

/* trusted roots: C:\INFINITY\SYSTEM\CERTS, read once */
#define MAX_ROOTS 256
static struct x509 *roots;
static int nroots;
static volatile LONG roots_state;

static void add_root(const u8 *der, size_t len)
{
    if (nroots >= MAX_ROOTS)
        return;
    u8 *copy = tls_alloc(len);
    if (!copy)
        return;
    memcpy(copy, der, len);
    if (x509_parse(&roots[nroots], copy, len)) {
        tls_free(copy);
        return;
    }
    nroots++;
}

static void load_roots(void)
{
    roots = tls_alloc(MAX_ROOTS * sizeof *roots);
    if (!roots)
        return;
    static const char *const pats[] = { "*.cer", "*.crt", "*.der", "*.pem" };
    for (int p = 0; p < 4; p++) {
        char pat[MAX_PATH];
        rtl_snprintf(pat, sizeof pat, "C:\\INFINITY\\SYSTEM\\CERTS\\%s", pats[p]);
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(pat, &fd);
        if (f == INVALID_HANDLE_VALUE)
            continue;
        do {
            char path[MAX_PATH];
            rtl_snprintf(path, sizeof path, "C:\\INFINITY\\SYSTEM\\CERTS\\%s", fd.cFileName);
            HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            DWORD size = GetFileSize(h, NULL), got = 0;
            u8 *data = size && size < 4 * 1024 * 1024 ? tls_alloc(size + 1) : NULL;
            if (data && ReadFile(h, data, size, &got, NULL) && got == size) {
                if (size > 11 && stristr_((const char *)data, "-----BEGIN", (int)size)) {
                    const char *pp = (const char *)data, *end = pp + size;
                    u8 *der = tls_alloc(65536);
                    while (der && pp < end) {
                        const char *next;
                        size_t dl = pem_decode(pp, (size_t)(end - pp), der, 65536, &next);
                        if (dl)
                            add_root(der, dl);
                        if (next <= pp)
                            break;
                        pp = next;
                    }
                    tls_free(der);
                } else
                    add_root(data, size);
            }
            tls_free(data);
            CloseHandle(h);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
}

int tls_trusted_roots(const struct x509 **list)
{
    if (InterlockedCompareExchange((LONG *)&roots_state, 1, 0) == 0) {
        load_roots();
        roots_state = 2;
    }
    while (roots_state != 2)
        Sleep(1);
    *list = roots;
    return nroots;
}

/* ------------------------------------------------------------------ handles */
static struct hobj *new_obj(int type, struct hobj *parent)
{
    struct hobj *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *h);
    if (!h) {
        seterr(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    h->magic = H_MAGIC;
    h->type = type;
    h->refs = 1;
    h->parent = parent;
    h->live = INVALID_SOCKET;
    h->content_length = -1;
    if (parent)
        InterlockedIncrement((LONG *)&parent->refs);
    return h;
}

static void conn_free(struct conn *c);
static void free_obj(struct hobj *h);

static void put_obj(struct hobj *h)
{
    if (h && InterlockedDecrement((LONG *)&h->refs) == 0)
        free_obj(h);
}

/* a reference for the duration of an API call */
static struct hobj *get_obj(HINTERNET hi, int type)
{
    struct hobj *h = (struct hobj *)hi;
    if (!h || h->magic != H_MAGIC || h->closed) {
        seterr(ERROR_INVALID_HANDLE);
        return NULL;
    }
    if (type && h->type != type) {
        seterr(ERROR_INTERNET_INCORRECT_HANDLE_TYPE);
        return NULL;
    }
    InterlockedIncrement((LONG *)&h->refs);
    return h;
}

static struct hobj *session_of(struct hobj *h)
{
    while (h && h->type != H_SESSION)
        h = h->parent;
    return h;
}

/* ------------------------------------------------------------------ transport connections */
static int sock_send(void *ctx, const u8 *p, int n)
{
    struct conn *c = ctx;
    return send(c->s, (const char *)p, n, 0);
}

static int sock_recv(void *ctx, u8 *p, int n)
{
    struct conn *c = ctx;
    int k = recv(c->s, (char *)p, n, 0);
    return k < 0 ? -1 : k;
}

static void conn_free(struct conn *c)
{
    if (!c)
        return;
    if (c->tls) {
        tls_shutdown(c->tls);
        tls_delete(c->tls);
    }
    if (c->s != INVALID_SOCKET)
        closesocket(c->s);
    HeapFree(GetProcessHeap(), 0, c);
}

static const char *verify_words(DWORD f, char *buf, int n)
{
    buf[0] = 0;
    if (!(f & (SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
               SECURITY_FLAG_IGNORE_CERT_DATE_INVALID)))
        return "verified";
    rtl_snprintf(buf, n, "NOT verified:%s%s%s", f & SECURITY_FLAG_IGNORE_UNKNOWN_CA ? " no trusted root" : "",
                 f & SECURITY_FLAG_IGNORE_CERT_CN_INVALID ? " name mismatch" : "",
                 f & SECURITY_FLAG_IGNORE_CERT_DATE_INVALID ? " expired" : "");
    return buf;
}

static void fmt_date(s64 t, char *out, int n)
{
    s64 days = t / 86400;
    /* civil from days (Howard Hinnant) */
    s64 z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    s64 doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    s64 y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    s64 d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    rtl_snprintf(out, n, "%04d-%02d-%02d", (int)(y + (m <= 2)), (int)m, (int)d);
}

/* connect, and for a secure connection run the TLS handshake */
static struct conn *conn_open(struct hobj *sess, const char *host, INTERNET_PORT port, int secure, DWORD *err)
{
    struct conn *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c);
    if (!c) {
        *err = ERROR_NOT_ENOUGH_MEMORY;
        return NULL;
    }
    c->s = INVALID_SOCKET;
    scpy(c->host, host, sizeof c->host);
    c->port = port;
    c->secure = secure;
    u32 ip = inet_addr(host);
    if (ip == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he) {
            conn_free(c);
            *err = ERROR_INTERNET_NAME_NOT_RESOLVED;
            return NULL;
        }
        memcpy(&ip, he->h_addr_list[0], 4);
    }
    c->s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->s == INVALID_SOCKET) {
        conn_free(c);
        *err = ERROR_INTERNET_CANNOT_CONNECT;
        return NULL;
    }
    DWORD tmo = sess && sess->recv_timeout ? sess->recv_timeout : 30000;
    setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    tmo = sess && sess->send_timeout ? sess->send_timeout : 30000;
    setsockopt(c->s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tmo, sizeof tmo);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = ip;
    if (connect(c->s, (struct sockaddr *)&a, sizeof a)) {
        int e = WSAGetLastError();
        conn_free(c);
        *err = e == WSAETIMEDOUT ? ERROR_INTERNET_TIMEOUT : ERROR_INTERNET_CANNOT_CONNECT;
        return NULL;
    }
    if (secure) {
        c->tls = tls_new();
        if (!c->tls) {
            conn_free(c);
            *err = ERROR_NOT_ENOUGH_MEMORY;
            return NULL;
        }
        struct tls_io io = { c, sock_send, sock_recv };
        DWORD t0 = GetTickCount();
        int rc = tls_handshake(c->tls, host, &io, sess ? &sess->pol : NULL);
        if (rc) {
            inf_log("wininet: TLS to %s:%u failed: %s", host, port, tls_error(c->tls));
            *err = rc == TLSE_IO || rc == TLSE_CLOSED ? ERROR_INTERNET_CONNECTION_RESET
                 : rc == TLSE_CERT ? ERROR_INTERNET_SEC_INVALID_CERT : ERROR_INTERNET_SECURITY_CHANNEL_ERROR;
            conn_free(c);
            return NULL;
        }
        const struct tls_info *in = tls_get_info(c->tls);
        int wide = in->suite == 0x1302 || in->suite == 0xC02C || in->suite == 0xC030 || in->suite == 0x1303 ||
                   in->suite == 0xCCA8 || in->suite == 0xCCA9;
        DWORD f = SECURITY_FLAG_SECURE | SECURITY_FLAG_STRENGTH_STRONG;
        if (in->verify & (TLSV_UNKNOWN_CA | TLSV_BAD_CHAIN))
            f |= SECURITY_FLAG_IGNORE_UNKNOWN_CA;
        if (in->verify & TLSV_BAD_NAME)
            f |= SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
        if (in->verify & TLSV_DATE)
            f |= SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        c->secflags = f;
        c->keybits = wide ? 256 : 128;
        char vw[96], nb[16], na[16];
        fmt_date(in->not_before, nb, sizeof nb);
        fmt_date(in->not_after, na, sizeof na);
        rtl_snprintf(c->tlstext, sizeof c->tlstext, "%s, %s, %s, %s", in->version == TLS_V13 ? "TLS 1.3" : "TLS 1.2",
                     tls_suite_name(in->suite), tls_group_name(in->group), verify_words(f, vw, sizeof vw));
        rtl_snprintf(c->certtext, sizeof c->certtext,
                     "Subject:\r\n%s\r\nIssuer:\r\n%s\r\nEffective Date:\t%s\r\nExpiration Date:\t%s\r\n"
                     "Protocol:\t%s\r\nCipher:\t%s\r\nKey exchange:\t%s\r\nServer key:\t%d bits\r\n"
                     "Chain:\t%d certificate(s)\r\nStatus:\t%s\r\n",
                     in->subject, in->issuer, nb, na, in->version == TLS_V13 ? "TLS 1.3" : "TLS 1.2",
                     tls_suite_name(in->suite), tls_group_name(in->group), in->keybits, in->chain_len,
                     verify_words(f, vw, sizeof vw));
        inf_log("wininet: TLS to %s:%u in %u ms: %s", host, port, GetTickCount() - t0, c->tlstext);
    }
    return c;
}

/* an idle pooled connection to the same place, or a new one */
static struct conn *conn_get(struct hobj *sess, const char *host, INTERNET_PORT port, int secure, int *reused,
                             DWORD *err)
{
    *reused = 0;
    if (sess) {
        lock();
        struct conn **pp = &sess->pool;
        DWORD now = GetTickCount();
        while (*pp) {
            struct conn *c = *pp;
            if (now - c->idle_tick > IDLE_MS) {
                *pp = c->next;
                unlock();
                conn_free(c);
                lock();
                pp = &sess->pool;
                continue;
            }
            if (c->port == port && c->secure == secure && !lstrcmpiA(c->host, host)) {
                *pp = c->next;
                c->next = NULL;
                unlock();
                *reused = 1;
                return c;
            }
            pp = &c->next;
        }
        unlock();
    }
    return conn_open(sess, host, port, secure, err);
}

static void conn_release(struct hobj *sess, struct conn *c)
{
    if (!sess || sess->closed) {
        conn_free(c);
        return;
    }
    c->idle_tick = GetTickCount();
    lock();
    int n = 0;
    for (struct conn *p = sess->pool; p; p = p->next)
        n++;
    if (n < POOL_MAX) {
        c->next = sess->pool;
        sess->pool = c;
        c = NULL;
    }
    unlock();
    if (c)
        conn_free(c);
}

/* drop every idle pooled connection: they were negotiated under the old TLS settings */
static void pool_flush(struct hobj *sess)
{
    lock();
    struct conn *c = sess->pool;
    sess->pool = NULL;
    unlock();
    while (c) {
        struct conn *n = c->next;
        conn_free(c);
        c = n;
    }
}

static int conn_fill(struct conn *c)
{
    if (c->rpos < c->rlen)
        return c->rlen - c->rpos;
    c->rpos = 0;
    int k = c->tls ? tls_read(c->tls, (u8 *)c->rbuf, RBUF) : recv(c->s, c->rbuf, RBUF, 0);
    if (k < 0) {
        c->rlen = 0;
        return -1;
    }
    c->rlen = k;
    return k;
}

static int conn_send(struct conn *c, const char *p, int n)
{
    if (c->tls)
        return tls_write(c->tls, p, n) == n;
    while (n > 0) {
        int k = send(c->s, p, n, 0);
        if (k <= 0)
            return 0;
        p += k;
        n -= k;
    }
    return 1;
}

/* ------------------------------------------------------------------ cookies */
struct cookie {
    struct cookie *next;
    char name[128], value[1024], domain[256], path[256];
    int secure, hostonly;
    s64 expires;            /* 0 = session */
};
static struct cookie *jar;

static int domain_match(const char *host, const char *dom, int hostonly)
{
    int hl = slen(host), dl = slen(dom);
    if (hl == dl)
        return !lstrcmpiA(host, dom);
    if (hostonly || hl < dl + 1)
        return 0;
    return host[hl - dl - 1] == '.' && !lstrcmpiA(host + hl - dl, dom);
}

static int path_match(const char *path, const char *cp)
{
    int cl = slen(cp);
    if (strnicmp_(path, cp, cl) && memcmp(path, cp, cl))
        return 0;
    return path[cl] == 0 || path[cl] == '/' || path[cl] == '?' || (cl && cp[cl - 1] == '/');
}

static int month_num(const char *m)
{
    static const char *const mons = "janfebmaraprmayjunjulaugsepoctnovdec";
    for (int i = 0; i < 12; i++)
        if (!strnicmp_(m, mons + 3 * i, 3))
            return i + 1;
    return 0;
}

/* "Wdy, DD Mon YYYY HH:MM:SS GMT" and the dash / asctime variants, roughly */
static s64 parse_http_date(const char *s, int n)
{
    int nums[6], k = 0, mon = 0;
    for (int i = 0; i < n && k < 6;) {
        if (s[i] >= '0' && s[i] <= '9') {
            int v = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9')
                v = v * 10 + (s[i++] - '0');
            nums[k++] = v;
        } else if ((s[i] | 32) >= 'a' && (s[i] | 32) <= 'z') {
            if (!mon && i + 3 <= n)
                mon = month_num(s + i);
            while (i < n && (s[i] | 32) >= 'a' && (s[i] | 32) <= 'z')
                i++;
        } else
            i++;
    }
    if (k < 5 || !mon)
        return 0;
    int day = nums[0], year = nums[1], h = nums[2], mi = nums[3], sec = nums[4];
    if (year < 100)
        year += year < 70 ? 2000 : 1900;
    int y = year - (mon <= 2);
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return ((s64)era * 146097 + doe - 719468) * 86400 + h * 3600 + mi * 60 + sec;
}

static void cookie_store(const char *host, const char *reqpath, const char *v, int n, int from_http)
{
    struct cookie c;
    memset(&c, 0, sizeof c);
    int i = 0;
    while (i < n && (v[i] == ' ' || v[i] == '\t'))
        i++;
    int ns = i;
    while (i < n && v[i] != '=' && v[i] != ';')
        i++;
    if (i >= n || v[i] != '=' || i == ns)
        return;
    int nl = MIN(i - ns, (int)sizeof c.name - 1);
    memcpy(c.name, v + ns, nl);
    while (nl && c.name[nl - 1] == ' ')
        nl--;
    c.name[nl] = 0;
    i++;
    int vs = i;
    while (i < n && v[i] != ';')
        i++;
    int vl = MIN(i - vs, (int)sizeof c.value - 1);
    memcpy(c.value, v + vs, vl);
    c.value[vl] = 0;
    scpy(c.domain, host, sizeof c.domain);
    c.hostonly = 1;
    /* default path: the request path up to its last '/' */
    int pl = 0;
    for (int k = 0; reqpath[k] && reqpath[k] != '?'; k++)
        if (reqpath[k] == '/')
            pl = k;
    if (pl == 0)
        scpy(c.path, "/", sizeof c.path);
    else {
        memcpy(c.path, reqpath, MIN(pl, (int)sizeof c.path - 1));
        c.path[MIN(pl, (int)sizeof c.path - 1)] = 0;
    }
    int del = 0;
    while (i < n) {
        i++;        /* ';' */
        while (i < n && v[i] == ' ')
            i++;
        int as = i;
        while (i < n && v[i] != ';')
            i++;
        const char *a = v + as;
        int al = i - as;
        const char *eq = a;
        while (eq < a + al && *eq != '=')
            eq++;
        int kl = (int)(eq - a);
        const char *av = eq < a + al ? eq + 1 : eq;
        int avl = (int)(a + al - av);
        if (kl == 6 && !strnicmp_(a, "domain", 6) && avl > 0) {
            if (*av == '.')
                av++, avl--;
            char d[256];
            memcpy(d, av, MIN(avl, 255));
            d[MIN(avl, 255)] = 0;
            if (!domain_match(host, d, 0))
                return;     /* a cookie for someone else */
            scpy(c.domain, d, sizeof c.domain);
            c.hostonly = 0;
        } else if (kl == 4 && !strnicmp_(a, "path", 4) && avl > 0 && av[0] == '/') {
            memcpy(c.path, av, MIN(avl, 255));
            c.path[MIN(avl, 255)] = 0;
        } else if (kl == 6 && !strnicmp_(a, "secure", 6))
            c.secure = 1;
        else if (kl == 7 && !strnicmp_(a, "max-age", 7)) {
            int neg = avl && av[0] == '-';
            s64 sec = 0;
            for (int k = neg; k < avl && av[k] >= '0' && av[k] <= '9'; k++)
                sec = sec * 10 + (av[k] - '0');
            if (neg || !sec)
                del = 1;
            else
                c.expires = tls_time() + sec;
        } else if (kl == 7 && !strnicmp_(a, "expires", 7) && !c.expires) {
            s64 t = parse_http_date(av, avl);
            if (t && t <= tls_time())
                del = 1;
            else if (t)
                c.expires = t;
        }
    }
    (void)from_http;
    lock();
    struct cookie **pp = &jar;
    while (*pp) {
        struct cookie *o = *pp;
        if (!lstrcmpiA(o->domain, c.domain) && !lstrcmpA(o->path, c.path) && !lstrcmpA(o->name, c.name)) {
            *pp = o->next;
            HeapFree(GetProcessHeap(), 0, o);
            continue;
        }
        pp = &o->next;
    }
    if (!del) {
        struct cookie *nc = HeapAlloc(GetProcessHeap(), 0, sizeof *nc);
        if (nc) {
            *nc = c;
            nc->next = jar;
            jar = nc;
        }
    }
    unlock();
}

/* "a=b; c=d" for a request, into out */
static int cookie_header(const char *host, const char *path, int secure, char *out, int max)
{
    int n = 0;
    s64 now = tls_time();
    lock();
    for (struct cookie *c = jar; c; c = c->next) {
        if (c->expires && c->expires <= now)
            continue;
        if (c->secure && !secure)
            continue;
        if (!domain_match(host, c->domain, c->hostonly) || !path_match(path, c->path))
            continue;
        int need = slen(c->name) + slen(c->value) + 3;
        if (n + need >= max)
            break;
        n += rtl_snprintf(out + n, max - n, "%s%s=%s", n ? "; " : "", c->name, c->value);
    }
    unlock();
    out[n] = 0;
    return n;
}

/* ------------------------------------------------------------------ response bookkeeping */
static void drop_conn(struct hobj *r, int reuse)
{
    struct conn *c = r->cn;
    if (!c)
        return;
    r->cn = NULL;
    r->live = INVALID_SOCKET;
    if (reuse)
        conn_release(session_of(r), c);
    else
        conn_free(c);
}

static void reset_response(struct hobj *r)
{
    if (r->zin)
        inflate_delete(r->zin);
    r->zin = NULL;
    r->zdone = 0;
    if (r->hdr)
        HeapFree(GetProcessHeap(), 0, r->hdr);
    r->hdr = NULL;
    r->hdrlen = 0;
    r->status = 0;
    r->content_length = -1;
    r->chunked = 0;
    r->chunk_left = -1;
    r->body_done = 0;
    r->body_error = 0;
    r->body_read = 0;
    r->keepalive = 0;
}

static void free_obj(struct hobj *h)
{
    struct hobj *parent = h->parent;
    if (h->type == H_REQUEST) {
        /* a connection whose body was read to the end goes back to the pool */
        drop_conn(h, h->body_done && !h->body_error && h->keepalive && (!h->zin || h->zdone));
        reset_response(h);
    }
    if (h->type == H_SESSION) {
        struct conn *c = h->pool;
        while (c) {
            struct conn *n = c->next;
            conn_free(c);
            c = n;
        }
    }
    h->magic = 0;
    HeapFree(GetProcessHeap(), 0, h);
    if (parent)
        put_obj(parent);
}

/* ------------------------------------------------------------------ session and connection */
HINTERNET WINAPI InternetOpenA(LPCSTR agent, DWORD access, LPCSTR proxy, LPCSTR bypass, DWORD flags)
{
    if (InterlockedCompareExchange((LONG *)&wsa_ready, 1, 0) == 0) {
        WSADATA wd;
        WSAStartup(MAKEWORD(2, 2), &wd);
    }
    struct hobj *h = new_obj(H_SESSION, NULL);
    if (!h)
        return NULL;
    scpy(h->agent, agent && *agent ? agent : "Infinity95-WinInet/1.0", sizeof h->agent);
    h->flags = flags;
    h->decoding = 1;
    return (HINTERNET)h;
}

HINTERNET WINAPI InternetConnectA(HINTERNET session, LPCSTR server, INTERNET_PORT port, LPCSTR user, LPCSTR pass,
                                  DWORD service, DWORD flags, DWORD_PTR context)
{
    struct hobj *s = get_obj(session, H_SESSION);
    if (!s)
        return NULL;
    struct hobj *c = NULL;
    if (service != INTERNET_SERVICE_HTTP)
        seterr(ERROR_INTERNET_UNRECOGNIZED_SCHEME);
    else if (!server || !*server)
        seterr(ERROR_INVALID_PARAMETER);
    else if ((c = new_obj(H_CONNECT, s))) {
        scpy(c->host, server, sizeof c->host);
        c->secure = (flags & INTERNET_FLAG_SECURE) != 0;
        c->port = port ? port : c->secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
        c->flags = flags;
        c->context = context;
    }
    put_obj(s);
    return (HINTERNET)c;
}

static void make_url(struct hobj *r)
{
    struct hobj *c = r->parent;
    int secure = c->secure;
    int defport = secure ? 443 : 80;
    if (c->port == defport)
        rtl_snprintf(r->url, sizeof r->url, "%s://%s%s", secure ? "https" : "http", c->host, r->path);
    else
        rtl_snprintf(r->url, sizeof r->url, "%s://%s:%u%s", secure ? "https" : "http", c->host, c->port, r->path);
}

HINTERNET WINAPI HttpOpenRequestA(HINTERNET conn, LPCSTR verb, LPCSTR object, LPCSTR version, LPCSTR referrer,
                                  LPCSTR *accept, DWORD flags, DWORD_PTR context)
{
    struct hobj *c = get_obj(conn, H_CONNECT);
    if (!c)
        return NULL;
    struct hobj *r = new_obj(H_REQUEST, c);
    put_obj(c);
    if (!r)
        return NULL;
    scpy(r->verb, verb && *verb ? verb : "GET", sizeof r->verb);
    if (!object || !*object)
        object = "/";
    if (object[0] != '/') {
        r->path[0] = '/';
        scpy(r->path + 1, object, sizeof r->path - 1);
    } else {
        scpy(r->path, object, sizeof r->path);
    }
    r->flags = flags;
    r->context = context;
    if (flags & INTERNET_FLAG_SECURE)
        c->secure = 1;
    if (referrer && *referrer)
        rtl_snprintf(r->extra, sizeof r->extra, "Referer: %s\r\n", referrer);
    make_url(r);
    return (HINTERNET)r;
}

BOOL WINAPI HttpAddRequestHeadersA(HINTERNET req, LPCSTR headers, DWORD len, DWORD modifiers)
{
    struct hobj *r = get_obj(req, H_REQUEST);
    if (!r)
        return FALSE;
    if (!headers) {
        put_obj(r);
        return FALSE;
    }
    int have = slen(r->extra);
    int n = len == (DWORD)-1 ? slen(headers) : (int)len;
    BOOL ok = FALSE;
    if (have + n + 3 >= (int)sizeof r->extra)
        seterr(ERROR_INSUFFICIENT_BUFFER);
    else {
        memcpy(r->extra + have, headers, n);
        have += n;
        if (have < 2 || r->extra[have - 2] != '\r' || r->extra[have - 1] != '\n') {
            r->extra[have++] = '\r';
            r->extra[have++] = '\n';
        }
        r->extra[have] = 0;
        ok = TRUE;
    }
    put_obj(r);
    return ok;
}

/* ------------------------------------------------------------------ transport for a request */
static int fill(struct hobj *r)
{
    if (!r->cn)
        return -1;
    return conn_fill(r->cn);
}

static int read_line(struct hobj *r, char *out, int max)
{
    int n = 0;
    for (;;) {
        int k = fill(r);
        if (k <= 0)
            return n ? n : -1;
        char ch = r->cn->rbuf[r->cn->rpos++];
        if (ch == '\n')
            break;
        if (ch != '\r' && n < max - 1)
            out[n++] = ch;
    }
    out[n] = 0;
    return n;
}

static const char *find_header(struct hobj *r, const char *name, int index, int *len)
{
    int nl = slen(name);
    const char *p = r->hdr;
    if (!p)
        return NULL;
    /* skip the status line */
    while (*p && *p != '\n')
        p++;
    if (*p)
        p++;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\r' && *e != '\n')
            e++;
        if (e - p > nl && !strnicmp_(p, name, nl) && p[nl] == ':' && index-- == 0) {
            const char *v = p + nl + 1;
            while (v < e && (*v == ' ' || *v == '\t'))
                v++;
            *len = (int)(e - v);
            return v;
        }
        p = e;
        while (*p == '\r' || *p == '\n')
            p++;
    }
    return NULL;
}

static s64 parse_dec(const char *p, int n)
{
    s64 v = 0;
    int i = 0;
    for (; i < n && p[i] >= '0' && p[i] <= '9'; i++)
        v = v * 10 + (p[i] - '0');
    return i ? v : -1;
}

static int has_header(const char *extra, const char *name)
{
    int nl = slen(name);
    const char *p = extra;
    while (*p) {
        if (!strnicmp_(p, name, nl) && p[nl] == ':')
            return 1;
        while (*p && *p != '\n')
            p++;
        if (*p)
            p++;
    }
    return 0;
}

/* send the request and read the response head over r->cn; 1 ok, 0 failed (error set), -1 the reused
 * connection turned out dead before any response byte (retry on a fresh one) */
static int exchange_on(struct hobj *r, const void *body, DWORD bodylen, int reused)
{
    struct hobj *c = r->parent;
    struct hobj *sess = session_of(r);
    char *req = HeapAlloc(GetProcessHeap(), 0, 8192 + sizeof r->extra);
    if (!req) {
        seterr(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    char hostport[300];
    int defport = c->secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (c->port == defport)
        scpy(hostport, c->host, sizeof hostport);
    else
        rtl_snprintf(hostport, sizeof hostport, "%s:%u", c->host, c->port);
    int n = rtl_snprintf(req, 4096, "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\n", r->verb, r->path, hostport,
                         sess ? sess->agent : "");
    if (!has_header(r->extra, "Accept"))
        n += rtl_snprintf(req + n, 64, "Accept: */*\r\n");
    if (sess && sess->decoding && !has_header(r->extra, "Accept-Encoding"))
        n += rtl_snprintf(req + n, 64, "Accept-Encoding: gzip, deflate\r\n");
    if (!(r->flags & INTERNET_FLAG_NO_COOKIES) && !has_header(r->extra, "Cookie")) {
        char ck[2048];
        if (cookie_header(c->host, r->path, c->secure, ck, sizeof ck))
            n += rtl_snprintf(req + n, 2100, "Cookie: %s\r\n", ck);
    }
    if (r->flags & INTERNET_FLAG_KEEP_CONNECTION || !has_header(r->extra, "Connection"))
        n += rtl_snprintf(req + n, 64, "Connection: keep-alive\r\n");
    if (r->flags & (INTERNET_FLAG_RELOAD | INTERNET_FLAG_PRAGMA_NOCACHE))
        n += rtl_snprintf(req + n, 64, "Cache-Control: no-cache\r\n");
    if ((body && bodylen) || !lstrcmpiA(r->verb, "POST") || !lstrcmpiA(r->verb, "PUT"))
        n += rtl_snprintf(req + n, 128, "Content-Length: %u\r\n", body ? bodylen : 0);
    int el = slen(r->extra);
    memcpy(req + n, r->extra, el);
    n += el;
    req[n++] = '\r';
    req[n++] = '\n';
    int ok = conn_send(r->cn, req, n) && (!body || !bodylen || conn_send(r->cn, body, (int)bodylen));
    HeapFree(GetProcessHeap(), 0, req);
    if (!ok) {
        drop_conn(r, 0);
        if (reused)
            return -1;
        seterr(ERROR_INTERNET_CONNECTION_RESET);
        return 0;
    }
    /* response head */
    r->hdr = HeapAlloc(GetProcessHeap(), 0, HDR_MAX);
    if (!r->hdr) {
        seterr(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    char line[4096];
    int first = 1;
    for (;;) {
        int l = read_line(r, line, sizeof line);
        if (l < 0) {
            if (first) {
                drop_conn(r, 0);
                if (reused)
                    return -1;
                seterr(r->closed ? ERROR_INTERNET_OPERATION_CANCELLED : ERROR_HTTP_INVALID_SERVER_RESPONSE);
                return 0;
            }
            break;
        }
        if (first && !l)
            continue;   /* tolerate stray blank lines before the status */
        if (!l) {
            /* skip 1xx interim responses */
            if (r->hdrlen > 12 && r->hdr[9] == '1') {
                r->hdrlen = 0;
                first = 1;
                continue;
            }
            break;
        }
        if (first) {
            if (strnicmp_(line, "HTTP/", 5)) {
                drop_conn(r, 0);
                seterr(ERROR_HTTP_INVALID_SERVER_RESPONSE);
                return 0;
            }
            first = 0;
        }
        if (r->hdrlen + l + 3 < HDR_MAX) {
            memcpy(r->hdr + r->hdrlen, line, l);
            r->hdrlen += l;
            r->hdr[r->hdrlen++] = '\r';
            r->hdr[r->hdrlen++] = '\n';
        }
    }
    r->hdr[r->hdrlen] = 0;
    /* status line: HTTP/1.x NNN text */
    const char *p = r->hdr;
    int i = 0;
    while (p[i] && p[i] != ' ' && i < (int)sizeof r->version - 1) {
        r->version[i] = p[i];
        i++;
    }
    r->version[i] = 0;
    while (p[i] == ' ')
        i++;
    r->status = (int)parse_dec(p + i, 3);
    while (p[i] >= '0' && p[i] <= '9')
        i++;
    while (p[i] == ' ')
        i++;
    int k = 0;
    while (p[i] && p[i] != '\r' && k < (int)sizeof r->status_text - 1)
        r->status_text[k++] = p[i++];
    r->status_text[k] = 0;
    int vl;
    const char *v = find_header(r, "Transfer-Encoding", 0, &vl);
    r->chunked = v && stristr_(v, "chunked", vl);
    v = find_header(r, "Content-Length", 0, &vl);
    r->content_length = v && !r->chunked ? parse_dec(v, vl) : -1;
    r->chunk_left = -1;
    if (!lstrcmpiA(r->verb, "HEAD") || r->status == 204 || r->status == 304 || (r->status >= 100 && r->status < 200))
        r->body_done = 1;
    /* can the connection be reused after this response? */
    int http11 = !lstrcmpiA(r->version, "HTTP/1.1");
    v = find_header(r, "Connection", 0, &vl);
    int close = v && stristr_(v, "close", vl);
    int ka = v && stristr_(v, "keep-alive", vl);
    r->keepalive = (http11 ? !close : ka) && (r->chunked || r->content_length >= 0 || r->body_done);
    /* cookies */
    if (!(r->flags & INTERNET_FLAG_NO_COOKIES))
        for (int idx = 0; (v = find_header(r, "Set-Cookie", idx, &vl)); idx++)
            cookie_store(c->host, r->path, v, vl, 1);
    /* content coding */
    if (sess && sess->decoding && !r->body_done) {
        v = find_header(r, "Content-Encoding", 0, &vl);
        if (v && (stristr_(v, "gzip", vl) || stristr_(v, "deflate", vl))) {
            extern int wininet_body_pull(void *ctx, u8 *buf, int n);
            r->zin = inflate_new(stristr_(v, "gzip", vl) ? INFL_GZIP : INFL_AUTO, wininet_body_pull, r);
        }
    }
    /* security details of the connection */
    r->secflags = r->cn->secflags;
    r->keybits = r->cn->keybits;
    scpy(r->certtext, r->cn->certtext, sizeof r->certtext);
    scpy(r->tlstext, r->cn->tlstext, sizeof r->tlstext);
    return 1;
}

static int exchange(struct hobj *r, const void *body, DWORD bodylen)
{
    struct hobj *c = r->parent;
    struct hobj *sess = session_of(r);
    drop_conn(r, r->body_done && !r->body_error && r->keepalive && (!r->zin || r->zdone));
    reset_response(r);
    for (int attempt = 0; attempt < 2; attempt++) {
        int reused;
        DWORD err = 0;
        if (r->closed) {
            seterr(ERROR_INTERNET_OPERATION_CANCELLED);
            return 0;
        }
        r->cn = conn_get(sess, c->host, c->port, c->secure, &reused, &err);
        if (!r->cn) {
            seterr(err);
            return 0;
        }
        r->live = r->cn->s;
        if (sess && sess->strict && (r->cn->secflags & (SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                                                       SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                                                       SECURITY_FLAG_IGNORE_CERT_DATE_INVALID))) {
            DWORD f = r->cn->secflags;
            DWORD allowed = 0;
            if (r->flags & INTERNET_FLAG_IGNORE_CERT_CN_INVALID)
                allowed |= SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
            if (r->flags & INTERNET_FLAG_IGNORE_CERT_DATE_INVALID)
                allowed |= SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
            DWORD bad = f & ~allowed & (SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                                        SECURITY_FLAG_IGNORE_CERT_DATE_INVALID);
            if (bad) {
                drop_conn(r, 0);
                seterr(bad & SECURITY_FLAG_IGNORE_UNKNOWN_CA ? ERROR_INTERNET_INVALID_CA
                       : bad & SECURITY_FLAG_IGNORE_CERT_CN_INVALID ? ERROR_INTERNET_SEC_CERT_CN_INVALID
                                                                    : ERROR_INTERNET_SEC_CERT_DATE_INVALID);
                return 0;
            }
        }
        int rc = exchange_on(r, body, bodylen, reused);
        r->reused = reused;
        if (rc >= 0)
            return rc;
        reset_response(r);
    }
    seterr(ERROR_INTERNET_CONNECTION_RESET);
    return 0;
}

/* resolve a redirect target against the current URL; updates host, port, scheme and path */
static int apply_location(struct hobj *r, const char *loc, int n)
{
    struct hobj *c = r->parent;
    char url[URL_MAX];
    if (n >= (int)sizeof url || n <= 0)
        return 0;
    memcpy(url, loc, n);
    url[n] = 0;
    int secure = c->secure;
    const char *rest;
    if (!strnicmp_(url, "http://", 7)) {
        secure = 0;
        rest = url + 7;
    } else if (!strnicmp_(url, "https://", 8)) {
        secure = 1;
        rest = url + 8;
    } else if (url[0] == '/' && url[1] == '/') {
        rest = url + 2;
    } else if (url[0] == '/') {
        scpy(r->path, url, sizeof r->path);
        make_url(r);
        return 1;
    } else {
        /* relative to the current path's directory */
        char np[URL_MAX];
        int dir = 0;
        for (int i = 0; r->path[i] && r->path[i] != '?'; i++)
            if (r->path[i] == '/')
                dir = i + 1;
        if (dir + n >= (int)sizeof np)
            return 0;
        memcpy(np, r->path, dir);
        memcpy(np + dir, url, n + 1);
        scpy(r->path, np, sizeof r->path);
        make_url(r);
        return 1;
    }
    const char *h = rest, *e = h;
    while (*e && *e != '/' && *e != ':' && *e != '?' && *e != '#')
        e++;
    int hl = (int)(e - h);
    if (hl <= 0 || hl >= (int)sizeof c->host)
        return 0;
    memcpy(c->host, h, hl);
    c->host[hl] = 0;
    c->secure = secure;
    c->port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (*e == ':') {
        s64 port = parse_dec(e + 1, 6);
        if (port <= 0 || port > 65535)
            return 0;
        c->port = (INTERNET_PORT)port;
        e++;
        while (*e >= '0' && *e <= '9')
            e++;
    }
    if (*e == '/')
        scpy(r->path, e, sizeof r->path);
    else {
        r->path[0] = '/';
        scpy(r->path + 1, *e == '#' ? "" : e, sizeof r->path - 1);
    }
    /* never send a fragment */
    for (int i = 0; r->path[i]; i++)
        if (r->path[i] == '#') {
            r->path[i] = 0;
            break;
        }
    make_url(r);
    return 1;
}

static int body_read(struct hobj *r, char *buf, int n);

/* throw away a small redirect body so the connection can be reused */
static void drain(struct hobj *r)
{
    if (r->body_done)
        return;
    if (r->content_length > 65536 || (!r->chunked && r->content_length < 0)) {
        r->keepalive = 0;
        return;
    }
    char tmp[1024];
    struct inflater *z = r->zin;
    r->zin = NULL;
    while (body_read(r, tmp, sizeof tmp) > 0)
        ;
    r->zin = z;
    r->zdone = 1;
}

BOOL WINAPI HttpSendRequestA(HINTERNET req, LPCSTR headers, DWORD hlen, LPVOID body, DWORD bodylen)
{
    struct hobj *r = get_obj(req, H_REQUEST);
    if (!r)
        return FALSE;
    BOOL ret = FALSE;
    if (headers && *headers && !HttpAddRequestHeadersA(req, headers, hlen, 0))
        goto out;
    for (int hops = 0;; hops++) {
        if (!exchange(r, body, bodylen))
            goto out;
        int st = r->status;
        int redirect = st == 301 || st == 302 || st == 303 || st == 307 || st == 308;
        if (!redirect || (r->flags & INTERNET_FLAG_NO_AUTO_REDIRECT) || hops >= 10)
            break;
        int get = !lstrcmpiA(r->verb, "GET") || !lstrcmpiA(r->verb, "HEAD");
        if (!get && !(st == 303 || ((st == 301 || st == 302) && !lstrcmpiA(r->verb, "POST"))))
            break;
        int ll;
        const char *loc = find_header(r, "Location", 0, &ll);
        char saved_host[256], saved_path[URL_MAX];
        scpy(saved_host, r->parent->host, sizeof saved_host);
        scpy(saved_path, r->path, sizeof saved_path);
        INTERNET_PORT saved_port = r->parent->port;
        int saved_secure = r->parent->secure;
        if (!loc)
            break;
        char locbuf[URL_MAX];
        scpy(locbuf, loc, MIN(ll + 1, (int)sizeof locbuf));
        if (!apply_location(r, locbuf, slen(locbuf))) {
            scpy(r->parent->host, saved_host, sizeof r->parent->host);
            scpy(r->path, saved_path, sizeof r->path);
            r->parent->port = saved_port;
            r->parent->secure = saved_secure;
            make_url(r);
            break;
        }
        if (saved_secure && !r->parent->secure)
            inf_log("wininet: redirect from https to http (%s)", r->url);
        if (!get) {
            scpy(r->verb, "GET", sizeof r->verb);
            body = NULL;
            bodylen = 0;
        }
        drain(r);
    }
    ret = TRUE;
out:
    put_obj(r);
    return ret;
}

/* ------------------------------------------------------------------ body */
static int raw_read(struct hobj *r, char *buf, int n)
{
    int k = fill(r);
    if (k <= 0)
        return k;
    if (n > k)
        n = k;
    memcpy(buf, r->cn->rbuf + r->cn->rpos, n);
    r->cn->rpos += n;
    return n;
}

/* the entity body with transfer coding removed: > 0 bytes, 0 at the end, < 0 error */
static int body_read(struct hobj *r, char *buf, int n)
{
    if (r->body_done || !r->cn)
        return 0;
    if (r->chunked) {
        if (r->chunk_left <= 0) {
            char line[128];
            if (r->chunk_left == 0 && read_line(r, line, sizeof line) < 0)    /* CRLF after the data */
                goto err;
            if (read_line(r, line, sizeof line) < 0)
                goto err;
            s64 size = 0;
            int digits = 0;
            for (const char *p = line; *p; p++, digits++) {
                int ch = lower((u8)*p), d;
                if (ch >= '0' && ch <= '9')
                    d = ch - '0';
                else if (ch >= 'a' && ch <= 'f')
                    d = ch - 'a' + 10;
                else
                    break;
                size = size * 16 + d;
            }
            if (!digits)
                goto err;
            if (!size) {
                /* trailer section up to the blank line */
                while (read_line(r, line, sizeof line) > 0)
                    ;
                r->body_done = 1;
                return 0;
            }
            r->chunk_left = size;
        }
        if (n > r->chunk_left)
            n = (int)r->chunk_left;
        int k = raw_read(r, buf, n);
        if (k <= 0)
            goto err;
        r->chunk_left -= k;
        return k;
    }
    if (r->content_length >= 0) {
        s64 left = r->content_length - (s64)r->body_read;
        if (left <= 0) {
            r->body_done = 1;
            return 0;
        }
        if (n > left)
            n = (int)left;
        int k = raw_read(r, buf, n);
        if (k <= 0)
            goto err;
        r->body_read += (u64)k;
        return k;
    }
    int k = raw_read(r, buf, n);
    if (k == 0) {
        r->body_done = 1;
        r->keepalive = 0;
    }
    if (k < 0)
        goto err;
    return k;
err:
    r->body_error = 1;
    r->body_done = 1;
    r->keepalive = 0;
    return -1;
}

int wininet_body_pull(void *ctx, u8 *buf, int n)
{
    return body_read((struct hobj *)ctx, (char *)buf, n);
}

/* decoded bytes */
static int entity_read(struct hobj *r, char *buf, int n)
{
    if (!r->zin)
        return body_read(r, buf, n);
    if (r->zdone)
        return 0;
    int k = inflate_read(r->zin, (u8 *)buf, n);
    if (k == 0) {
        r->zdone = 1;
        /* let the transport see the end of the body (last chunk / length) */
        char tmp[256];
        while (!r->body_done && body_read(r, tmp, sizeof tmp) > 0)
            ;
    }
    if (k < 0)
        r->keepalive = 0;
    return k;
}

BOOL WINAPI InternetReadFile(HINTERNET file, LPVOID buffer, DWORD want, LPDWORD got)
{
    struct hobj *r = get_obj(file, H_REQUEST);
    if (!r)
        return FALSE;
    if (!got) {
        put_obj(r);
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *got = 0;
    char *p = buffer;
    BOOL ok = TRUE;
    while (*got < want) {
        int k = entity_read(r, p + *got, (int)MIN(want - *got, 0x7FFFFFFFu));
        if (k < 0) {
            if (!*got) {
                seterr(r->closed ? ERROR_INTERNET_OPERATION_CANCELLED : r->zin ? ERROR_INTERNET_DECODING_FAILED
                                                                             : ERROR_INTERNET_CONNECTION_RESET);
                ok = FALSE;
            }
            break;
        }
        if (!k)
            break;
        *got += (DWORD)k;
        if (r->cn && r->cn->rpos >= r->cn->rlen && (!r->cn->tls || !tls_buffered(r->cn->tls)) && *got)
            break;      /* return what we have rather than wait for more */
    }
    put_obj(r);
    return ok;
}

BOOL WINAPI InternetQueryDataAvailable(HINTERNET file, LPDWORD avail, DWORD flags, DWORD_PTR context)
{
    struct hobj *r = get_obj(file, H_REQUEST);
    if (!r)
        return FALSE;
    if (!avail) {
        put_obj(r);
        return FALSE;
    }
    if (r->body_done && (!r->zin || r->zdone))
        *avail = 0;
    else if (r->zin)
        *avail = 4096;      /* the decoded size is not known ahead */
    else {
        int k = fill(r);
        *avail = k > 0 ? (DWORD)k : 0;
        if (r->chunked && r->chunk_left > 0 && *avail > r->chunk_left)
            *avail = (DWORD)r->chunk_left;
        if (!*avail && !r->body_done)
            *avail = 1;     /* there is more: let the caller call InternetReadFile */
    }
    put_obj(r);
    return TRUE;
}

/* ------------------------------------------------------------------ queries */
static BOOL give(LPVOID buf, LPDWORD len, const char *s, int n, int number)
{
    if (!len) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (number) {
        if (*len < 4 || !buf) {
            *len = 4;
            seterr(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        DWORD v = (DWORD)parse_dec(s, n);
        memcpy(buf, &v, 4);
        *len = 4;
        return TRUE;
    }
    if (!buf || *len < (DWORD)n + 1) {
        *len = (DWORD)n + 1;
        seterr(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, s, n);
    ((char *)buf)[n] = 0;
    *len = (DWORD)n;
    return TRUE;
}

static BOOL query_info(struct hobj *r, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index)
{
    if (!r->hdr) {
        seterr(ERROR_HTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    int number = (level & HTTP_QUERY_FLAG_NUMBER) != 0;
    DWORD what = level & 0xFFFF;
    int idx = index ? (int)*index : 0;
    const char *name = NULL;
    char tmp[16];
    switch (what) {
    case HTTP_QUERY_STATUS_CODE:
        rtl_snprintf(tmp, sizeof tmp, "%d", r->status);
        return give(buf, len, tmp, slen(tmp), number);
    case HTTP_QUERY_STATUS_TEXT:
        return give(buf, len, r->status_text, slen(r->status_text), number);
    case HTTP_QUERY_VERSION:
        return give(buf, len, r->version, slen(r->version), number);
    case HTTP_QUERY_REQUEST_METHOD:
        return give(buf, len, r->verb, slen(r->verb), 0);
    case HTTP_QUERY_RAW_HEADERS_CRLF:
        return give(buf, len, r->hdr, r->hdrlen, 0);
    case HTTP_QUERY_RAW_HEADERS: {
        /* NUL-separated lines, double NUL at the end */
        DWORD need = (DWORD)r->hdrlen + 2;
        if (!len || !buf || *len < need) {
            if (len)
                *len = need;
            seterr(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        char *o = buf;
        DWORD k = 0;
        for (int i = 0; i < r->hdrlen; i++) {
            if (r->hdr[i] == '\r')
                continue;
            o[k++] = r->hdr[i] == '\n' ? 0 : r->hdr[i];
        }
        o[k++] = 0;
        *len = k;
        return TRUE;
    }
    case HTTP_QUERY_CONTENT_LENGTH: name = "Content-Length"; break;
    case HTTP_QUERY_CONTENT_TYPE: name = "Content-Type"; break;
    case HTTP_QUERY_LOCATION: name = "Location"; break;
    case HTTP_QUERY_DATE: name = "Date"; break;
    case HTTP_QUERY_SERVER: name = "Server"; break;
    case HTTP_QUERY_LAST_MODIFIED: name = "Last-Modified"; break;
    case HTTP_QUERY_CONTENT_ENCODING: name = "Content-Encoding"; break;
    case HTTP_QUERY_TRANSFER_ENCODING: name = "Transfer-Encoding"; break;
    case HTTP_QUERY_SET_COOKIE: name = "Set-Cookie"; break;
    case HTTP_QUERY_CONNECTION: name = "Connection"; break;
    case HTTP_QUERY_EXPIRES: name = "Expires"; break;
    case HTTP_QUERY_CACHE_CONTROL: name = "Cache-Control"; break;
    case HTTP_QUERY_REFRESH: name = "Refresh"; break;
    case HTTP_QUERY_CONTENT_DISPOSITION: name = "Content-Disposition"; break;
    case HTTP_QUERY_ETAG: name = "ETag"; break;
    case HTTP_QUERY_CUSTOM:
        name = buf;     /* the caller put the header name in the buffer */
        break;
    default:
        seterr(ERROR_HTTP_INVALID_QUERY_REQUEST);
        return FALSE;
    }
    char want[128];
    scpy(want, name ? name : "", sizeof want);
    int vl;
    const char *v = find_header(r, want, idx, &vl);
    if (!v) {
        seterr(ERROR_HTTP_HEADER_NOT_FOUND);
        return FALSE;
    }
    if (!give(buf, len, v, vl, number))
        return FALSE;
    if (index)
        (*index)++;
    return TRUE;
}

BOOL WINAPI HttpQueryInfoA(HINTERNET req, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index)
{
    struct hobj *r = get_obj(req, H_REQUEST);
    if (!r)
        return FALSE;
    BOOL ok = query_info(r, level, buf, len, index);
    put_obj(r);
    return ok;
}

/* ------------------------------------------------------------------ URLs */
BOOL WINAPI InternetCrackUrlA(LPCSTR url, DWORD urllen, DWORD flags, LPURL_COMPONENTSA uc)
{
    if (!url || !uc || uc->dwStructSize < sizeof *uc) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int n = urllen ? (int)urllen : slen(url);
    const char *end = url + n, *p = url;
    while (p < end && *p != ':')
        p++;
    if (p + 2 >= end || p[1] != '/' || p[2] != '/') {
        seterr(ERROR_INTERNET_UNRECOGNIZED_SCHEME);
        return FALSE;
    }
    const char *scheme = url;
    int scheme_len = (int)(p - url);
    const char *host = p + 3, *h = host;
    const char *user = NULL, *pass = NULL;
    int user_len = 0, pass_len = 0;
    /* user:pass@ */
    for (const char *q = host; q < end && *q != '/'; q++)
        if (*q == '@') {
            user = host;
            const char *colon = host;
            while (colon < q && *colon != ':')
                colon++;
            user_len = (int)(colon - host);
            if (colon < q) {
                pass = colon + 1;
                pass_len = (int)(q - pass);
            }
            host = h = q + 1;
            break;
        }
    while (h < end && *h != '/' && *h != ':' && *h != '?' && *h != '#')
        h++;
    int host_len = (int)(h - host);
    INTERNET_PORT port = 0;
    if (h < end && *h == ':') {
        s64 v = parse_dec(h + 1, (int)(end - h - 1));
        if (v < 0 || v > 65535) {
            seterr(ERROR_INTERNET_INVALID_URL);
            return FALSE;
        }
        port = (INTERNET_PORT)v;
        h++;
        while (h < end && *h >= '0' && *h <= '9')
            h++;
    }
    const char *path = h;
    const char *extra = path;
    while (extra < end && *extra != '?' && *extra != '#')
        extra++;
    int path_len = (int)(extra - path), extra_len = (int)(end - extra);
    INTERNET_SCHEME sch = INTERNET_SCHEME_UNKNOWN;
    if (scheme_len == 4 && !strnicmp_(scheme, "http", 4))
        sch = INTERNET_SCHEME_HTTP;
    else if (scheme_len == 5 && !strnicmp_(scheme, "https", 5))
        sch = INTERNET_SCHEME_HTTPS;
    else if (scheme_len == 3 && !strnicmp_(scheme, "ftp", 3))
        sch = INTERNET_SCHEME_FTP;
    else if (scheme_len == 4 && !strnicmp_(scheme, "file", 4))
        sch = INTERNET_SCHEME_FILE;
    if (!port)
        port = sch == INTERNET_SCHEME_HTTPS ? INTERNET_DEFAULT_HTTPS_PORT
             : sch == INTERNET_SCHEME_FTP ? INTERNET_DEFAULT_FTP_PORT : INTERNET_DEFAULT_HTTP_PORT;
    uc->nScheme = sch;
    uc->nPort = port;
    struct { LPSTR *ptr; DWORD *len; const char *src; int n; } parts[] = {
        { &uc->lpszScheme, &uc->dwSchemeLength, scheme, scheme_len },
        { &uc->lpszHostName, &uc->dwHostNameLength, host, host_len },
        { &uc->lpszUserName, &uc->dwUserNameLength, user, user_len },
        { &uc->lpszPassword, &uc->dwPasswordLength, pass, pass_len },
        { &uc->lpszUrlPath, &uc->dwUrlPathLength, path, path_len },
        { &uc->lpszExtraInfo, &uc->dwExtraInfoLength, extra, extra_len },
    };
    for (u32 i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (*parts[i].ptr) {
            /* the caller's buffer: copy */
            if (*parts[i].len <= (DWORD)parts[i].n) {
                *parts[i].len = (DWORD)parts[i].n + 1;
                seterr(ERROR_INSUFFICIENT_BUFFER);
                return FALSE;
            }
            if (parts[i].n)
                memcpy(*parts[i].ptr, parts[i].src, parts[i].n);
            (*parts[i].ptr)[parts[i].n] = 0;
            *parts[i].len = (DWORD)parts[i].n;
        } else if (*parts[i].len) {
            /* pointers into the URL */
            *parts[i].ptr = parts[i].n ? (LPSTR)parts[i].src : NULL;
            *parts[i].len = (DWORD)parts[i].n;
        }
    }
    return TRUE;
}

HINTERNET WINAPI InternetOpenUrlA(HINTERNET session, LPCSTR url, LPCSTR headers, DWORD hlen, DWORD flags,
                                  DWORD_PTR context)
{
    struct hobj *s = get_obj(session, H_SESSION);
    if (!s)
        return NULL;
    char host[256], path[URL_MAX], extra[URL_MAX];
    URL_COMPONENTSA uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;
    uc.dwHostNameLength = sizeof host;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = sizeof path;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = sizeof extra;
    HINTERNET ret = NULL;
    if (!url || !InternetCrackUrlA(url, 0, 0, &uc))
        goto out;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        seterr(ERROR_INTERNET_UNRECOGNIZED_SCHEME);
        goto out;
    }
    if (!host[0]) {
        seterr(ERROR_INTERNET_INVALID_URL);
        goto out;
    }
    /* drop the fragment */
    for (int i = 0; extra[i]; i++)
        if (extra[i] == '#') {
            extra[i] = 0;
            break;
        }
    char object[URL_MAX * 2];
    rtl_snprintf(object, sizeof object, "%s%s", path[0] ? path : "/", extra);
    if (uc.nScheme == INTERNET_SCHEME_HTTPS)
        flags |= INTERNET_FLAG_SECURE;
    HINTERNET c = InternetConnectA(session, host, uc.nPort, NULL, NULL, INTERNET_SERVICE_HTTP,
                                   flags & INTERNET_FLAG_SECURE, context);
    if (!c)
        goto out;
    HINTERNET r = HttpOpenRequestA(c, "GET", object, NULL, NULL, NULL, flags, context);
    if (!r) {
        InternetCloseHandle(c);
        goto out;
    }
    ((struct hobj *)r)->owns_parent = 1;
    /* the request holds a reference to the connection object; drop the handle's own */
    InternetCloseHandle(c);
    if (!HttpSendRequestA(r, headers, headers ? hlen : 0, NULL, 0)) {
        DWORD e = GetLastError();
        InternetCloseHandle(r);
        SetLastError(e);
        goto out;
    }
    ret = r;
out:
    put_obj(s);
    return ret;
}

/* ------------------------------------------------------------------ options, cookies, misc */
BOOL WINAPI InternetCloseHandle(HINTERNET hi)
{
    struct hobj *h = (struct hobj *)hi;
    if (!h || h->magic != H_MAGIC) {
        seterr(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (InterlockedExchange((LONG *)&h->closed, 1))
        return TRUE;
    /* wake a thread blocked on this request */
    if (h->type == H_REQUEST && h->live != INVALID_SOCKET && !(h->body_done && (!h->zin || h->zdone)))
        shutdown(h->live, SD_BOTH);
    put_obj(h);
    return TRUE;
}

INTERNET_STATUS_CALLBACK WINAPI InternetSetStatusCallbackA(HINTERNET hi, INTERNET_STATUS_CALLBACK cb)
{
    struct hobj *h = get_obj(hi, 0);
    if (!h)
        return INTERNET_INVALID_STATUS_CALLBACK;
    INTERNET_STATUS_CALLBACK old = h->callback;
    h->callback = cb;
    put_obj(h);
    return old;
}

INTERNET_STATUS_CALLBACK WINAPI InternetSetStatusCallbackW(HINTERNET hi, INTERNET_STATUS_CALLBACK cb)
{
    return InternetSetStatusCallbackA(hi, cb);
}

BOOL WINAPI InternetSetOptionA(HINTERNET hi, DWORD option, LPVOID buf, DWORD len)
{
    struct hobj *h = hi ? get_obj(hi, 0) : NULL;
    if (hi && !h)
        return FALSE;
    struct hobj *s = session_of(h);
    DWORD v = buf && len >= 4 ? *(DWORD *)buf : 0;
    BOOL ok = TRUE;
    switch (option) {
    case INTERNET_OPTION_CONNECT_TIMEOUT:
        if (s)
            s->connect_timeout = v;
        break;
    case INTERNET_OPTION_RECEIVE_TIMEOUT:
    case INTERNET_OPTION_DATA_RECEIVE_TIMEOUT:
        if (s)
            s->recv_timeout = v;
        break;
    case INTERNET_OPTION_SEND_TIMEOUT:
    case INTERNET_OPTION_DATA_SEND_TIMEOUT:
        if (s)
            s->send_timeout = v;
        break;
    case INTERNET_OPTION_HTTP_DECODING:
        if (s)
            s->decoding = v != 0;
        break;
    case INTERNET_OPTION_INFINITY_STRICT_CERTS:
        if (s) {
            s->strict = v != 0;
            pool_flush(s);
        }
        break;
    case INTERNET_OPTION_INFINITY_TLS_POLICY:
        if (s && buf && len >= 20) {
            const DWORD *d = buf;
            s->pol.min_version = (int)d[0];
            s->pol.max_version = (int)d[1];
            s->pol.suites = d[2];
            s->pol.groups = d[3];
            s->pol.sigs = d[4];
            pool_flush(s);
        } else
            ok = FALSE;
        break;
    default:
        break;      /* accepted and ignored */
    }
    if (h)
        put_obj(h);
    if (!ok)
        seterr(ERROR_INVALID_PARAMETER);
    return ok;
}

BOOL WINAPI InternetQueryOptionA(HINTERNET hi, DWORD option, LPVOID buf, LPDWORD len)
{
    struct hobj *h = hi ? get_obj(hi, 0) : NULL;
    if (hi && !h)
        return FALSE;
    BOOL ok = FALSE;
    if (!len) {
        seterr(ERROR_INVALID_PARAMETER);
        goto out;
    }
    struct hobj *s = session_of(h);
    DWORD num;
    switch (option) {
    case INTERNET_OPTION_URL:
        if (h && h->type == H_REQUEST) {
            ok = give(buf, len, h->url, slen(h->url), 0);
            goto out;
        }
        break;
    case INTERNET_OPTION_SECURITY_FLAGS:
        if (h && h->type == H_REQUEST) {
            num = h->secflags;
            goto number;
        }
        break;
    case INTERNET_OPTION_SECURITY_KEY_BITNESS:
        if (h && h->type == H_REQUEST) {
            num = h->keybits;
            goto number;
        }
        break;
    case INTERNET_OPTION_SECURITY_CERTIFICATE:
        if (h && h->type == H_REQUEST && h->certtext[0]) {
            ok = give(buf, len, h->certtext, slen(h->certtext), 0);
            goto out;
        }
        break;
    case INTERNET_OPTION_INFINITY_TLS_TEXT:
        if (h && h->type == H_REQUEST && h->tlstext[0]) {
            ok = give(buf, len, h->tlstext, slen(h->tlstext), 0);
            goto out;
        }
        break;
    case INTERNET_OPTION_INFINITY_REUSED:
        if (h && h->type == H_REQUEST) {
            num = h->reused;
            goto number;
        }
        break;
    case INTERNET_OPTION_HANDLE_TYPE:
        if (h) {
            num = h->type == H_SESSION ? INTERNET_HANDLE_TYPE_INTERNET
                : h->type == H_CONNECT ? INTERNET_HANDLE_TYPE_CONNECT_HTTP : INTERNET_HANDLE_TYPE_HTTP_REQUEST;
            goto number;
        }
        break;
    case INTERNET_OPTION_CONNECT_TIMEOUT:
        num = s && s->connect_timeout ? s->connect_timeout : 60000;
        goto number;
    case INTERNET_OPTION_RECEIVE_TIMEOUT:
        num = s && s->recv_timeout ? s->recv_timeout : 30000;
        goto number;
    case INTERNET_OPTION_SEND_TIMEOUT:
        num = s && s->send_timeout ? s->send_timeout : 30000;
        goto number;
    case INTERNET_OPTION_HTTP_DECODING:
        num = s ? s->decoding : 1;
        goto number;
    case INTERNET_OPTION_USER_AGENT:
        if (s) {
            ok = give(buf, len, s->agent, slen(s->agent), 0);
            goto out;
        }
        break;
    }
    seterr(ERROR_INTERNET_INVALID_OPTION);
    goto out;
number:
    if (*len < 4 || !buf) {
        *len = 4;
        seterr(ERROR_INSUFFICIENT_BUFFER);
        goto out;
    }
    *(DWORD *)buf = num;
    *len = 4;
    ok = TRUE;
out:
    if (h)
        put_obj(h);
    return ok;
}

static int url_host_path(LPCSTR url, char *host, int hmax, char *path, int pmax, int *secure)
{
    URL_COMPONENTSA uc;
    char extra[URL_MAX];
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;
    uc.dwHostNameLength = hmax;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = pmax;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = sizeof extra;
    if (!url || !InternetCrackUrlA(url, 0, 0, &uc) || !host[0])
        return 0;
    if (!path[0])
        scpy(path, "/", pmax);
    *secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    return 1;
}

BOOL WINAPI InternetSetCookieA(LPCSTR url, LPCSTR name, LPCSTR data)
{
    char host[256], path[URL_MAX];
    int secure;
    if (!data || !url_host_path(url, host, sizeof host, path, sizeof path, &secure)) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char line[2048];
    int n = name && *name ? rtl_snprintf(line, sizeof line, "%s=%s", name, data)
                          : rtl_snprintf(line, sizeof line, "%s", data);
    cookie_store(host, path, line, MIN(n, (int)sizeof line - 1), 0);
    return TRUE;
}

BOOL WINAPI InternetGetCookieA(LPCSTR url, LPCSTR name, LPSTR data, LPDWORD len)
{
    char host[256], path[URL_MAX], all[4096];
    int secure;
    if (!len || !url_host_path(url, host, sizeof host, path, sizeof path, &secure)) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int n = cookie_header(host, path, secure, all, sizeof all);
    if (name && *name) {
        /* just that cookie */
        int nl = slen(name);
        const char *p = all, *found = NULL;
        while (*p) {
            if (!memcmp(p, name, nl) && p[nl] == '=') {
                found = p;
                break;
            }
            while (*p && *p != ';')
                p++;
            while (*p == ';' || *p == ' ')
                p++;
        }
        if (!found) {
            seterr(ERROR_NO_MORE_ITEMS);
            return FALSE;
        }
        const char *e = found;
        while (*e && *e != ';')
            e++;
        memmove(all, found, e - found);
        n = (int)(e - found);
        all[n] = 0;
    }
    if (!n) {
        seterr(ERROR_NO_MORE_ITEMS);
        return FALSE;
    }
    if (!data || *len < (DWORD)n + 1) {
        *len = (DWORD)n + 1;
        if (data) {
            seterr(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        return TRUE;
    }
    memcpy(data, all, n + 1);
    *len = (DWORD)n;
    return TRUE;
}

BOOL WINAPI InternetGetConnectedState(LPDWORD flags, DWORD reserved)
{
    struct inf_netinfo ni;
    memset(&ni, 0, sizeof ni);
    SYSCALL(SYS_NET_INFO, U(&ni), sizeof ni);
    if (flags)
        *flags = ni.up ? INTERNET_CONNECTION_LAN : 0;
    return ni.up != 0;
}

DWORD WINAPI InternetAttemptConnect(DWORD reserved) { return ERROR_SUCCESS; }

BOOL WINAPI InternetCheckConnectionA(LPCSTR url, DWORD flags, DWORD reserved) { return InternetGetConnectedState(NULL, 0); }

BOOL WINAPI InternetGetLastResponseInfoA(LPDWORD err, LPSTR buf, LPDWORD len)
{
    if (err)
        *err = 0;
    if (len && buf && *len)
        buf[0] = 0;
    if (len)
        *len = 0;
    return TRUE;
}

/* ------------------------------------------------------------------ wide-character entry points */
static char *a_from_w(LPCWSTR w, int wlen)
{
    if (!w)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, w, wlen, NULL, 0, NULL, NULL);
    char *a = HeapAlloc(GetProcessHeap(), 0, n + 1);
    if (!a)
        return NULL;
    WideCharToMultiByte(CP_ACP, 0, w, wlen, a, n, NULL, NULL);
    a[n] = 0;
    return a;
}
static void afree(char *a)
{
    if (a)
        HeapFree(GetProcessHeap(), 0, a);
}

HINTERNET WINAPI InternetOpenW(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags)
{
    char *a = a_from_w(agent, -1);
    HINTERNET h = InternetOpenA(a, access, NULL, NULL, flags);
    afree(a);
    return h;
}

HINTERNET WINAPI InternetConnectW(HINTERNET session, LPCWSTR server, INTERNET_PORT port, LPCWSTR user, LPCWSTR pass,
                                  DWORD service, DWORD flags, DWORD_PTR context)
{
    char *a = a_from_w(server, -1);
    HINTERNET h = InternetConnectA(session, a, port, NULL, NULL, service, flags, context);
    afree(a);
    return h;
}

HINTERNET WINAPI HttpOpenRequestW(HINTERNET conn, LPCWSTR verb, LPCWSTR object, LPCWSTR version, LPCWSTR referrer,
                                  LPCWSTR *accept, DWORD flags, DWORD_PTR context)
{
    char *v = a_from_w(verb, -1), *o = a_from_w(object, -1), *r = a_from_w(referrer, -1);
    HINTERNET h = HttpOpenRequestA(conn, v, o, NULL, r, NULL, flags, context);
    afree(v);
    afree(o);
    afree(r);
    return h;
}

BOOL WINAPI HttpAddRequestHeadersW(HINTERNET req, LPCWSTR headers, DWORD len, DWORD modifiers)
{
    char *a = a_from_w(headers, len == (DWORD)-1 ? -1 : (int)len);
    BOOL ok = HttpAddRequestHeadersA(req, a, (DWORD)-1, modifiers);
    afree(a);
    return ok;
}

BOOL WINAPI HttpSendRequestW(HINTERNET req, LPCWSTR headers, DWORD hlen, LPVOID body, DWORD bodylen)
{
    char *a = headers ? a_from_w(headers, hlen == (DWORD)-1 || !hlen ? -1 : (int)hlen) : NULL;
    BOOL ok = HttpSendRequestA(req, a, (DWORD)-1, body, bodylen);
    afree(a);
    return ok;
}

HINTERNET WINAPI InternetOpenUrlW(HINTERNET session, LPCWSTR url, LPCWSTR headers, DWORD hlen, DWORD flags,
                                  DWORD_PTR context)
{
    char *u = a_from_w(url, -1), *h = headers ? a_from_w(headers, hlen == (DWORD)-1 || !hlen ? -1 : (int)hlen) : NULL;
    HINTERNET r = InternetOpenUrlA(session, u, h, (DWORD)-1, flags, context);
    afree(u);
    afree(h);
    return r;
}

/* string results come back as wide characters */
static BOOL widen(LPVOID buf, LPDWORD len, const char *a, int n)
{
    int need = MultiByteToWideChar(CP_ACP, 0, a, n, NULL, 0);
    if (!buf || *len < (DWORD)(need + 1) * 2) {
        *len = (DWORD)(need + 1) * 2;
        seterr(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    MultiByteToWideChar(CP_ACP, 0, a, n, buf, need);
    ((WCHAR *)buf)[need] = 0;
    *len = (DWORD)need * 2;
    return TRUE;
}

BOOL WINAPI HttpQueryInfoW(HINTERNET req, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index)
{
    if (!len) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (level & HTTP_QUERY_FLAG_NUMBER)
        return HttpQueryInfoA(req, level, buf, len, index);
    char tmp[HDR_MAX];
    DWORD tl = sizeof tmp;
    if ((level & 0xFFFF) == HTTP_QUERY_CUSTOM && buf) {
        char *name = a_from_w(buf, -1);
        scpy(tmp, name ? name : "", sizeof tmp);
        afree(name);
    }
    DWORD saved = index ? *index : 0;
    if (!HttpQueryInfoA(req, level, tmp, &tl, index))
        return FALSE;
    if ((level & 0xFFFF) == HTTP_QUERY_RAW_HEADERS)
        tl = tl ? tl : 1;
    if (!widen(buf, len, tmp, (int)tl)) {
        if (index)
            *index = saved;
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI InternetQueryOptionW(HINTERNET hi, DWORD option, LPVOID buf, LPDWORD len)
{
    if (!len) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (option == INTERNET_OPTION_URL || option == INTERNET_OPTION_SECURITY_CERTIFICATE ||
        option == INTERNET_OPTION_USER_AGENT || option == INTERNET_OPTION_INFINITY_TLS_TEXT) {
        char tmp[URL_MAX + 1024];
        DWORD tl = sizeof tmp;
        if (!InternetQueryOptionA(hi, option, tmp, &tl))
            return FALSE;
        return widen(buf, len, tmp, (int)tl);
    }
    return InternetQueryOptionA(hi, option, buf, len);
}

BOOL WINAPI InternetSetOptionW(HINTERNET hi, DWORD option, LPVOID buf, DWORD len)
{
    return InternetSetOptionA(hi, option, buf, len);
}

BOOL WINAPI InternetCrackUrlW(LPCWSTR url, DWORD urllen, DWORD flags, LPURL_COMPONENTSW uc)
{
    if (!url || !uc || uc->dwStructSize < sizeof *uc) {
        seterr(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int wn = urllen ? (int)urllen : lstrlenW(url);
    char *a = HeapAlloc(GetProcessHeap(), 0, wn + 1);
    if (!a)
        return FALSE;
    /* one byte per character so offsets carry over (non-Latin-1 becomes '?') */
    for (int i = 0; i < wn; i++)
        a[i] = url[i] < 256 ? (char)url[i] : '?';
    a[wn] = 0;
    URL_COMPONENTSA ua;
    memset(&ua, 0, sizeof ua);
    ua.dwStructSize = sizeof ua;
    ua.dwSchemeLength = ua.dwHostNameLength = ua.dwUserNameLength = ua.dwPasswordLength = ua.dwUrlPathLength =
        ua.dwExtraInfoLength = 1;
    BOOL ok = InternetCrackUrlA(a, wn, flags, &ua);
    if (ok) {
        uc->nScheme = ua.nScheme;
        uc->nPort = ua.nPort;
        struct { LPWSTR *ptr; DWORD *len; LPSTR src; DWORD n; } parts[] = {
            { &uc->lpszScheme, &uc->dwSchemeLength, ua.lpszScheme, ua.dwSchemeLength },
            { &uc->lpszHostName, &uc->dwHostNameLength, ua.lpszHostName, ua.dwHostNameLength },
            { &uc->lpszUserName, &uc->dwUserNameLength, ua.lpszUserName, ua.dwUserNameLength },
            { &uc->lpszPassword, &uc->dwPasswordLength, ua.lpszPassword, ua.dwPasswordLength },
            { &uc->lpszUrlPath, &uc->dwUrlPathLength, ua.lpszUrlPath, ua.dwUrlPathLength },
            { &uc->lpszExtraInfo, &uc->dwExtraInfoLength, ua.lpszExtraInfo, ua.dwExtraInfoLength },
        };
        for (u32 i = 0; i < sizeof parts / sizeof parts[0] && ok; i++) {
            const WCHAR *src = parts[i].src ? url + (parts[i].src - a) : NULL;
            DWORD n = parts[i].src ? parts[i].n : 0;
            if (*parts[i].ptr) {
                if (*parts[i].len <= n) {
                    *parts[i].len = n + 1;
                    seterr(ERROR_INSUFFICIENT_BUFFER);
                    ok = FALSE;
                    break;
                }
                for (DWORD k = 0; k < n; k++)
                    (*parts[i].ptr)[k] = src[k];
                (*parts[i].ptr)[n] = 0;
                *parts[i].len = n;
            } else if (*parts[i].len) {
                *parts[i].ptr = n ? (LPWSTR)src : NULL;
                *parts[i].len = n;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, a);
    return ok;
}

BOOL WINAPI InternetSetCookieW(LPCWSTR url, LPCWSTR name, LPCWSTR data)
{
    char *u = a_from_w(url, -1), *n = a_from_w(name, -1), *d = a_from_w(data, -1);
    BOOL ok = InternetSetCookieA(u, n, d);
    afree(u);
    afree(n);
    afree(d);
    return ok;
}

BOOL WINAPI InternetGetCookieW(LPCWSTR url, LPCWSTR name, LPWSTR data, LPDWORD len)
{
    char *u = a_from_w(url, -1), *n = a_from_w(name, -1), tmp[4096];
    DWORD tl = sizeof tmp;
    BOOL ok = InternetGetCookieA(u, n, tmp, &tl);
    afree(u);
    afree(n);
    if (!ok || !len)
        return FALSE;
    DWORD chars = *len;
    int need = MultiByteToWideChar(CP_ACP, 0, tmp, (int)tl, NULL, 0);
    if (!data || chars < (DWORD)need + 1) {
        *len = (DWORD)need + 1;
        if (data) {
            seterr(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        return TRUE;
    }
    MultiByteToWideChar(CP_ACP, 0, tmp, (int)tl, data, need);
    data[need] = 0;
    *len = (DWORD)need;
    return TRUE;
}

BOOL WINAPI InternetCheckConnectionW(LPCWSTR url, DWORD flags, DWORD reserved) { return InternetGetConnectedState(NULL, 0); }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }
