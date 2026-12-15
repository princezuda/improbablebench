/* WEBTEST.EXE: the https / WININET / browser self test, started at boot by
 * the kernel when C:\INFINITY\WEBTEST.CFG exists (apps/webtest/run_webtest.sh
 * builds such an image and runs webtest_server.py on the host). Results go
 * to the debug log as "webtest: ...".
 *
 * WEBTEST.CFG holds key=value lines:
 *   host=10.0.2.2   base=9440   external=https://example.com/   browse=http://10.0.2.2:9440/page.html
 * "browse" (optional) starts WEB.EXE on that URL once the tests are done,
 * so the screenshot tool can look at the rendered page. */
#include <windows.h>
#include <wininet.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

#define OPT_TLS_POLICY 0x7F000010
#define OPT_STRICT 0x7F000011
#define OPT_TLS_TEXT 0x7F000012
#define OPT_REUSED 0x7F000013

static int passed, failed;
static char cfg_host[64] = "10.0.2.2", cfg_ext[256] = "", cfg_browse[512] = "";
static int cfg_base = 9440;

static void logf(const char *fmt, ...)
{
    char buf[600] = "webtest: ";
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf + 9, sizeof buf - 9, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static void check(const char *what, int ok)
{
    logf("%-60s %s", what, ok ? "ok" : "FAILED");
    if (ok)
        passed++;
    else
        failed++;
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static const char *sfind(const char *h, int hl, const char *n)
{
    int nl = slen(n);
    for (int i = 0; i + nl <= hl; i++) {
        int k = 0;
        while (k < nl && h[i + k] == n[k])
            k++;
        if (k == nl)
            return h + i;
    }
    return NULL;
}

static void read_cfg(void)
{
    HANDLE h = CreateFileA("C:\\INFINITY\\WEBTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    char buf[2048];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    char *p = buf;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n' && *p != '\r')
            p++;
        if (*p)
            *p++ = 0;
        char *eq = line;
        while (*eq && *eq != '=')
            eq++;
        if (!*eq)
            continue;
        *eq++ = 0;
        if (!lstrcmpA(line, "host"))
            lstrcpynA(cfg_host, eq, sizeof cfg_host);
        else if (!lstrcmpA(line, "external"))
            lstrcpynA(cfg_ext, eq, sizeof cfg_ext);
        else if (!lstrcmpA(line, "browse"))
            lstrcpynA(cfg_browse, eq, sizeof cfg_browse);
        else if (!lstrcmpA(line, "base")) {
            int x = 0;
            for (const char *v = eq; *v >= '0' && *v <= '9'; v++)
                x = x * 10 + (*v - '0');
            cfg_base = x;
        }
    }
}

struct result {
    DWORD err, status, secflags, reused, ms;
    int len;
    char tls[200];
    char *body;
};

static void set_policy(HINTERNET s, DWORD minv, DWORD maxv, DWORD suites, DWORD groups, DWORD sigs)
{
    DWORD p[5] = { minv, maxv, suites, groups, sigs };
    InternetSetOptionA(s, OPT_TLS_POLICY, p, sizeof p);
}

/* GET url through InternetOpenUrl; the body is kept (up to 2 MB) */
static struct result fetch(HINTERNET s, const char *url, DWORD flags)
{
    struct result r;
    memset(&r, 0, sizeof r);
    DWORD t0 = GetTickCount();
    HINTERNET h = InternetOpenUrlA(s, url, NULL, 0, flags, 0);
    if (!h) {
        r.err = GetLastError();
        r.ms = GetTickCount() - t0;
        return r;
    }
    DWORD l = sizeof r.status;
    HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &r.status, &l, NULL);
    l = sizeof r.secflags;
    InternetQueryOptionA(h, INTERNET_OPTION_SECURITY_FLAGS, &r.secflags, &l);
    l = sizeof r.reused;
    InternetQueryOptionA(h, OPT_REUSED, &r.reused, &l);
    l = sizeof r.tls;
    if (!InternetQueryOptionA(h, OPT_TLS_TEXT, r.tls, &l))
        r.tls[0] = 0;
    int cap = 2 * 1024 * 1024;
    r.body = HeapAlloc(GetProcessHeap(), 0, cap + 1);
    for (;;) {
        DWORD got = 0;
        if (!InternetReadFile(h, r.body + r.len, cap - r.len > 65536 ? 65536 : cap - r.len, &got)) {
            r.err = GetLastError();
            break;
        }
        if (!got)
            break;
        r.len += got;
        if (r.len >= cap)
            break;
    }
    r.body[r.len] = 0;
    InternetCloseHandle(h);
    r.ms = GetTickCount() - t0;
    return r;
}

static void done(struct result *r)
{
    if (r->body)
        HeapFree(GetProcessHeap(), 0, r->body);
    r->body = NULL;
}

static int page_ok(const struct result *r)
{
    return r->status == 200 && sfind(r->body ? r->body : "", r->len, "<title>Infinity Web test page</title>") &&
           sfind(r->body, r->len, "End of the test page.");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    read_cfg();
    SYSCALL(SYS_NET_WAIT_READY, 20000);
    logf("starting: host %s, ports %d-%d", cfg_host, cfg_base, cfg_base + 5);
    HINTERNET s = InternetOpenA("Infinity95-WebTest/1.0", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    check("InternetOpen", s != NULL);
    char url[512], what[160];
    const char *H = cfg_host;
    int B = cfg_base;

    /* plain http first, and remember the page for comparisons */
    rtl_snprintf(url, sizeof url, "http://%s:%d/page.html", H, B);
    struct result plain = fetch(s, url, INTERNET_FLAG_RELOAD);
    logf("http %s -> %u, %d bytes, %u ms (error %u)", url, plain.status, plain.len, plain.ms, plain.err);
    check("HTTP GET of the test page", page_ok(&plain));

    /* every cipher suite in both versions, with an RSA and an ECDSA certificate */
    static const struct { DWORD v; const char *vn; } vers[] = { { 0x0304, "TLS 1.3" }, { 0x0303, "TLS 1.2" } };
    static const struct { DWORD mask; const char *name; } suites[] = {
        { 1, "AES_128_GCM" }, { 2, "AES_256_GCM" }, { 4, "CHACHA20_POLY1305" } };
    for (int port = 1; port <= 2; port++) {
        for (int v = 0; v < 2; v++) {
            for (int i = 0; i < 3; i++) {
                set_policy(s, vers[v].v, vers[v].v, suites[i].mask, 0, 0);
                rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + port);
                struct result r = fetch(s, url, INTERNET_FLAG_RELOAD);
                logf("  %s  %u ms  %s", url, r.ms, r.tls[0] ? r.tls : "(no TLS)");
                rtl_snprintf(what, sizeof what, "%s %s %s", port == 1 ? "RSA  " : "ECDSA", vers[v].vn, suites[i].name);
                check(what, page_ok(&r) && sfind(r.tls, slen(r.tls), vers[v].vn) &&
                                sfind(r.tls, slen(r.tls), suites[i].name) && sfind(r.tls, slen(r.tls), "verified") &&
                                !(r.secflags & SECURITY_FLAG_IGNORE_UNKNOWN_CA) && (r.secflags & SECURITY_FLAG_SECURE));
                done(&r);
            }
        }
    }
    /* key exchange groups */
    static const struct { DWORD mask; const char *name; } groups[] = { { 1, "X25519" }, { 2, "P-256" }, { 4, "P-384" } };
    for (int v = 0; v < 2; v++)
        for (int g = 0; g < 3; g++) {
            set_policy(s, vers[v].v, vers[v].v, 0, groups[g].mask, 0);
            rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 1);
            struct result r = fetch(s, url, INTERNET_FLAG_RELOAD);
            rtl_snprintf(what, sizeof what, "%s key exchange %s", vers[v].vn, groups[g].name);
            logf("  %s  %u ms  %s", what, r.ms, r.tls);
            check(what, page_ok(&r) && sfind(r.tls, slen(r.tls), groups[g].name));
            done(&r);
        }
    set_policy(s, 0, 0, 0, 0, 0);
    rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 3);
    struct result hrr = fetch(s, url, INTERNET_FLAG_RELOAD);
    logf("  server wanting P-384 only: %s", hrr.tls);
    check("TLS 1.3 HelloRetryRequest (server insists on P-384)", page_ok(&hrr) && sfind(hrr.tls, slen(hrr.tls), "P-384"));
    done(&hrr);
    /* signature paddings in TLS 1.2 */
    set_policy(s, 0x0303, 0x0303, 0, 0, 1);
    rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 1);
    struct result pk = fetch(s, url, INTERNET_FLAG_RELOAD);
    check("TLS 1.2 with only RSA PKCS#1 v1.5 signatures offered", page_ok(&pk));
    done(&pk);
    set_policy(s, 0x0303, 0x0303, 0, 0, 2);
    struct result ps = fetch(s, url, INTERNET_FLAG_RELOAD);
    check("TLS 1.2 with only RSA-PSS signatures offered", page_ok(&ps));
    done(&ps);
    set_policy(s, 0, 0, 0, 0, 0);

    /* certificate verification */
    rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 4);
    struct result un = fetch(s, url, INTERNET_FLAG_RELOAD);
    logf("  self-signed server: flags %08x, %s", un.secflags, un.tls);
    check("untrusted self-signed certificate: page loads, flagged unverified",
          page_ok(&un) && (un.secflags & SECURITY_FLAG_IGNORE_UNKNOWN_CA) &&
              (un.secflags & SECURITY_FLAG_IGNORE_CERT_CN_INVALID));
    done(&un);
    {
        HINTERNET st = InternetOpenA("strict", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
        DWORD one = 1;
        InternetSetOptionA(st, OPT_STRICT, &one, sizeof one);
        struct result r = fetch(st, url, INTERNET_FLAG_RELOAD);
        logf("  strict session on the self-signed server: error %u", r.err);
        check("strict mode refuses it with ERROR_INTERNET_INVALID_CA", r.err == ERROR_INTERNET_INVALID_CA);
        done(&r);
        rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 1);
        r = fetch(st, url, INTERNET_FLAG_RELOAD);
        check("strict mode accepts the chain to the installed root", page_ok(&r));
        done(&r);
        InternetCloseHandle(st);
    }

    /* content and transfer codings */
    static const char *const codings[] = { "/chunked", "/gzip", "/deflate" };
    for (int i = 0; i < 3; i++) {
        rtl_snprintf(url, sizeof url, "https://%s:%d%s", H, B + 1, codings[i]);
        struct result r = fetch(s, url, INTERNET_FLAG_RELOAD);
        rtl_snprintf(what, sizeof what, "https %s decodes to the same page", codings[i]);
        check(what, r.len == plain.len && !memcmp(r.body, plain.body, r.len));
        done(&r);
        rtl_snprintf(url, sizeof url, "http://%s:%d%s", H, B, codings[i]);
        r = fetch(s, url, INTERNET_FLAG_RELOAD);
        rtl_snprintf(what, sizeof what, "http %s decodes to the same page", codings[i]);
        check(what, r.len == plain.len && !memcmp(r.body, plain.body, r.len));
        done(&r);
    }

    /* redirects between the schemes */
    rtl_snprintf(url, sizeof url, "http://%s:%d/redirect?to=https://%s:%d/page.html", H, B, H, B + 1);
    struct result rd = fetch(s, url, INTERNET_FLAG_RELOAD);
    check("redirect http -> https", page_ok(&rd) && (rd.secflags & SECURITY_FLAG_SECURE));
    done(&rd);
    rtl_snprintf(url, sizeof url, "https://%s:%d/redirect?to=http://%s:%d/page2.html", H, B + 1, H, B);
    rd = fetch(s, url, INTERNET_FLAG_RELOAD);
    check("redirect https -> http", rd.status == 200 && sfind(rd.body, rd.len, "Page two") &&
                                        !(rd.secflags & SECURITY_FLAG_SECURE));
    done(&rd);
    {
        rtl_snprintf(url, sizeof url, "https://%s:%d/redirect?to=/page2.html", H, B + 1);
        HINTERNET h = InternetOpenUrlA(s, url, NULL, 0, 0, 0);
        char final[512];
        DWORD l = sizeof final;
        BOOL ok = h && InternetQueryOptionA(h, INTERNET_OPTION_URL, final, &l);
        logf("  final URL after redirect: %s", ok ? final : "?");
        check("INTERNET_OPTION_URL gives the URL after the redirect", ok && sfind(final, slen(final), "/page2.html"));
        if (h)
            InternetCloseHandle(h);
    }

    /* cookies */
    rtl_snprintf(url, sizeof url, "https://%s:%d/setcookie", H, B + 1);
    struct result ck = fetch(s, url, INTERNET_FLAG_RELOAD);
    done(&ck);
    rtl_snprintf(url, sizeof url, "https://%s:%d/showcookie", H, B + 1);
    ck = fetch(s, url, INTERNET_FLAG_RELOAD);
    logf("  %s", ck.body ? ck.body : "");
    check("cookies set by one response are sent with the next",
          sfind(ck.body, ck.len, "session=abc123") && sfind(ck.body, ck.len, "theme=dark"));
    done(&ck);
    {
        char c[256];
        DWORD l = sizeof c;
        rtl_snprintf(url, sizeof url, "https://%s:%d/", H, B + 1);
        check("InternetGetCookie sees the jar", InternetGetCookieA(url, "session", c, &l) && sfind(c, l, "abc123"));
    }

    /* keep-alive: a second request on the same server reuses the connection */
    rtl_snprintf(url, sizeof url, "https://%s:%d/page2.html", H, B + 1);
    struct result k1 = fetch(s, url, 0);
    struct result k2 = fetch(s, url, 0);
    logf("  keep-alive: first %u ms (reused %u), second %u ms (reused %u)", k1.ms, k1.reused, k2.ms, k2.reused);
    check("keep-alive reuses the TLS connection", k2.status == 200 && k2.reused);
    done(&k1);
    done(&k2);

    /* bulk data */
    rtl_snprintf(url, sizeof url, "https://%s:%d/big?n=1000000", H, B + 1);
    struct result big = fetch(s, url, INTERNET_FLAG_RELOAD);
    logf("  1 MB over TLS in %u ms (%s)", big.ms, big.tls);
    check("1 MB over TLS arrives intact", big.len == 1000000 && big.body[999999] == "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ++++\n"[999999 % 67]);
    done(&big);

    /* wide entry point */
    {
        WCHAR wurl[256];
        rtl_snprintf(url, sizeof url, "https://%s:%d/page.html", H, B + 1);
        MultiByteToWideChar(CP_ACP, 0, url, -1, wurl, 256);
        HINTERNET h = InternetOpenUrlW(s, wurl, NULL, 0, 0, 0);
        WCHAR st[16];
        DWORD l = sizeof st;
        check("InternetOpenUrlW + HttpQueryInfoW", h && HttpQueryInfoW(h, HTTP_QUERY_STATUS_CODE, st, &l, NULL) &&
                                                       st[0] == '2' && st[1] == '0' && st[2] == '0');
        if (h)
            InternetCloseHandle(h);
    }

    /* errors come back quickly and cleanly */
    struct result bad = fetch(s, "https://no-such-host.invalid/", 0);
    check("bad host name -> ERROR_INTERNET_NAME_NOT_RESOLVED", bad.err == ERROR_INTERNET_NAME_NOT_RESOLVED);
    rtl_snprintf(url, sizeof url, "https://%s:%d/", H, B);     /* TLS to the plain HTTP port */
    bad = fetch(s, url, 0);
    logf("  https to a plain http port: error %u in %u ms", bad.err, bad.ms);
    check("TLS to a non-TLS server fails cleanly", bad.err != 0 && !bad.body);
    rtl_snprintf(url, sizeof url, "https://%s:1/", H);
    bad = fetch(s, url, 0);
    check("refused port -> ERROR_INTERNET_CANNOT_CONNECT", bad.err == ERROR_INTERNET_CANNOT_CONNECT);

    /* the real internet, if the sandbox lets us out */
    if (cfg_ext[0]) {
        struct result ex = fetch(s, cfg_ext, 0);
        char first[120];
        int k = 0;
        for (; ex.body && k < ex.len && k < 119 && ex.body[k] != '\n'; k++)
            first[k] = ex.body[k] >= 32 ? ex.body[k] : ' ';
        first[k] = 0;
        logf("external %s -> status %u, %d bytes, %u ms, error %u, flags %08x, %s | %s", cfg_ext, ex.status, ex.len,
             ex.ms, ex.err, ex.secflags, ex.tls, first);
        done(&ex);
    }
    done(&plain);
    InternetCloseHandle(s);
    logf("finished: %d passed, %d failed", passed, failed);
    if (cfg_browse[0]) {
        char cmdline[700];
        rtl_snprintf(cmdline, sizeof cmdline, "C:\\INFINITY\\WEB.EXE %s", cfg_browse);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        BOOL ok = CreateProcessA("C:\\INFINITY\\WEB.EXE", cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        logf("started WEB.EXE %s: %s", cfg_browse, ok ? "ok" : "failed");
    }
    return failed ? 1 : 0;
}
