/* NETTEST.EXE: end-to-end network self test, started at boot by the kernel
 * when C:\INFINITY\NETTEST.CFG exists. Every result goes to the debug log
 * (APP.LOG and the serial port) as "nettest: ...".
 *
 * NETTEST.CFG holds optional key=value lines:
 *   ping_host=10.0.2.2       dns_name=example.com     bad_name=no-such-host.invalid
 *   http_host=10.0.2.2       http_port=8000           http_path=/
 *
 * "NETTEST.EXE child" is the helper for the cleanup test: it opens sockets
 * and exits without closing them. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wininet.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

static int passed, failed;
static char cfg_ping[64] = "10.0.2.2", cfg_dns[128] = "example.com", cfg_bad[128] = "no-such-host.invalid";
static char cfg_http[128] = "10.0.2.2", cfg_path[128] = "/";
static int cfg_port = 8000;

static void logf(const char *fmt, ...)
{
    char buf[400] = "nettest: ";
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf + 9, sizeof buf - 9, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static void check(const char *what, int ok)
{
    logf("%-52s %s", what, ok ? "ok" : "FAILED");
    if (ok)
        passed++;
    else
        failed++;
}

static void fmt_ip(u32 ip, char *buf)
{
    const u8 *b = (const u8 *)&ip;
    rtl_snprintf(buf, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s, int n)
{
    int i = 0;
    for (; s[i] && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}
static int sncmp(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i])
            return (u8)a[i] - (u8)b[i];
        if (!a[i])
            return 0;
    }
    return 0;
}

static void read_cfg(void)
{
    HANDLE h = CreateFileA("C:\\INFINITY\\NETTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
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
        *eq = 0;
        const char *v = eq + 1;
        if (!sncmp(line, "ping_host", 10))
            scpy(cfg_ping, v, sizeof cfg_ping);
        else if (!sncmp(line, "dns_name", 9))
            scpy(cfg_dns, v, sizeof cfg_dns);
        else if (!sncmp(line, "bad_name", 9))
            scpy(cfg_bad, v, sizeof cfg_bad);
        else if (!sncmp(line, "http_host", 10))
            scpy(cfg_http, v, sizeof cfg_http);
        else if (!sncmp(line, "http_path", 10))
            scpy(cfg_path, v, sizeof cfg_path);
        else if (!sncmp(line, "http_port", 10)) {
            int x = 0;
            for (; *v >= '0' && *v <= '9'; v++)
                x = x * 10 + (*v - '0');
            cfg_port = x;
        }
    }
}

static int net_info(struct inf_netinfo *ni)
{
    memset(ni, 0, sizeof *ni);
    return (int)SYSCALL(SYS_NET_INFO, U(ni), sizeof *ni);
}

static u32 resolve(const char *host)
{
    u32 ip = inet_addr(host);
    if (ip != INADDR_NONE)
        return ip;
    struct hostent *he = gethostbyname(host);
    if (!he || !he->h_addr_list[0])
        return INADDR_NONE;
    memcpy(&ip, he->h_addr_list[0], 4);
    return ip;
}

static struct sockaddr_in addr_of(u32 ip, int port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = ip;
    return a;
}

/* ------------------------------------------------------------------ tests */
static void test_info(void)
{
    u32 r = SYSCALL(SYS_NET_WAIT_READY, 15000);
    check("adapter configured (SYS_NET_WAIT_READY)", r == 0);
    struct inf_netinfo ni;
    net_info(&ni);
    char ip[16], mask[16], gw[16], dns[16];
    fmt_ip(ni.ip, ip);
    fmt_ip(ni.mask, mask);
    fmt_ip(ni.gateway, gw);
    fmt_ip(ni.dns, dns);
    logf("adapter: %s [%s] MAC %02x:%02x:%02x:%02x:%02x:%02x", ni.driver, ni.drvname, ni.mac[0], ni.mac[1], ni.mac[2],
         ni.mac[3], ni.mac[4], ni.mac[5]);
    logf("address %s mask %s gateway %s dns %s (%s, lease %u s)", ip, mask, gw, dns, ni.dhcp ? "DHCP" : "static",
         ni.lease_secs);
    check("adapter has an address", ni.up && ni.ip);
    char name[64];
    check("gethostname", gethostname(name, sizeof name) == 0);
    logf("host name %s", name);
}

static void test_ping(const char *host, int n)
{
    u32 ip = resolve(host);
    int replies = 0;
    for (int seq = 1; seq <= n; seq++) {
        struct inf_pingreply rep;
        memset(&rep, 0, sizeof rep);
        u32 r = SYSCALL(SYS_PING, ip, (u32)seq, 2000, U(&rep), 32, 0);
        char from[16];
        fmt_ip(rep.from, from);
        if (r == 0 && rep.type == 0) {
            replies++;
            logf("ping %s: reply from %s bytes=%u time=%u.%03ums TTL=%u", host, from, rep.bytes, rep.rtt_us / 1000,
                 rep.rtt_us % 1000, rep.ttl);
        } else {
            logf("ping %s: seq %d no reply (result %d, type %u)", host, seq, (int)r, rep.type);
        }
    }
    char what[96];
    rtl_snprintf(what, sizeof what, "ping %s (%d/%d replies)", host, replies, n);
    check(what, replies > 0);
}

/* payloads bigger than the MTU: fragmented on the way out, reassembled on the way in */
static void test_big_ping(const char *host, u32 size)
{
    u32 ip = resolve(host);
    struct inf_pingreply rep;
    memset(&rep, 0, sizeof rep);
    u32 r = SYSCALL(SYS_PING, ip, 77, 3000, U(&rep), size, 0);
    logf("ping %s with %u bytes: result %d, type %u, %u bytes echoed, %u us", host, size, (int)r, rep.type, rep.bytes,
         rep.rtt_us);
    char what[96];
    rtl_snprintf(what, sizeof what, "fragmented %u-byte ping to %s", size, host);
    check(what, r == 0 && rep.type == 0 && rep.bytes == size);
}

static void irq_report(void)
{
    u32 counts[16];
    char names[16 * 32];
    memset(names, 0, sizeof names);
    SYSCALL(SYS_IRQ_STATS, U(counts), U(names));
    for (int i = 0; i < 16; i++) {
        const char *n = names + i * 32;
        for (int k = 0; n[k]; k++)
            if (!sncmp(n + k, "Ethernet", 8)) {
                logf("IRQ %d (%s): %u interrupts", i, n, counts[i]);
                check("network adapter is interrupt driven", counts[i] > 0);
                return;
            }
    }
    check("network adapter is interrupt driven", 0);
}

static void test_dns(void)
{
    DWORD t0 = GetTickCount();
    struct hostent *he = gethostbyname(cfg_dns);
    DWORD took = GetTickCount() - t0;
    if (he) {
        for (int i = 0; he->h_addr_list[i]; i++) {
            char ip[16];
            fmt_ip(*(u32 *)he->h_addr_list[i], ip);
            logf("dns: %s (canonical %s) -> %s  [%u ms]", cfg_dns, he->h_name, ip, took);
        }
    } else {
        logf("dns: %s failed with error %d after %u ms", cfg_dns, WSAGetLastError(), took);
    }
    char what[160];
    rtl_snprintf(what, sizeof what, "resolve %s", cfg_dns);
    check(what, he != NULL);
    t0 = GetTickCount();
    he = gethostbyname(cfg_dns);
    took = GetTickCount() - t0;
    logf("dns: second lookup of %s took %u ms (cache)", cfg_dns, took);

    t0 = GetTickCount();
    he = gethostbyname(cfg_bad);
    took = GetTickCount() - t0;
    int err = WSAGetLastError();
    logf("dns: %s -> %s, error %d, %u ms", cfg_bad, he ? "resolved?!" : "not found", err, took);
    check("bad host name fails cleanly within 10 s", !he && took < 10000 &&
                                                         (err == WSAHOST_NOT_FOUND || err == WSANO_DATA ||
                                                          err == WSATRY_AGAIN));
    he = gethostbyname("localhost");
    check("resolve localhost -> 127.0.0.1", he && *(u32 *)he->h_addr_list[0] == htonl(INADDR_LOOPBACK));

    /* getaddrinfo through WS2_32.DLL, whose exports forward into WSOCK32 */
    HMODULE ws2 = LoadLibraryA("WS2_32.DLL");
    typedef int(WINAPI * gai_t)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
    typedef void(WINAPI * fai_t)(struct addrinfo *);
    gai_t gai = ws2 ? (gai_t)GetProcAddress(ws2, "getaddrinfo") : NULL;
    fai_t fai = ws2 ? (fai_t)GetProcAddress(ws2, "freeaddrinfo") : NULL;
    FARPROC by_ord = ws2 ? GetProcAddress(ws2, (LPCSTR)10) : NULL;     /* ioctlsocket in Winsock 2 numbering */
    FARPROC real = GetProcAddress(GetModuleHandleA("WSOCK32.DLL"), "ioctlsocket");
    check("WS2_32 forwarders (getaddrinfo, ordinal 10)", gai && fai && by_ord && by_ord == real);
    if (gai) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_CANONNAME;
        int r = gai(cfg_dns, "http", &hints, &res);
        if (r == 0 && res) {
            char ip[16];
            struct sockaddr_in *sa = (struct sockaddr_in *)res->ai_addr;
            fmt_ip(sa->sin_addr.s_addr, ip);
            logf("getaddrinfo %s:http -> %s port %u canon %s", cfg_dns, ip, ntohs(sa->sin_port),
                 res->ai_canonname ? res->ai_canonname : "-");
        }
        check("getaddrinfo(name, \"http\")", r == 0 && res && ntohs(((struct sockaddr_in *)res->ai_addr)->sin_port) == 80);
        if (res)
            fai(res);
        res = NULL;
        r = gai(cfg_bad, NULL, &hints, &res);
        check("getaddrinfo(bad name) fails", r != 0 && !res);
    }
}

static void test_udp_loopback(void)
{
    SOCKET a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in la = addr_of(htonl(INADDR_LOOPBACK), 0);
    int ok = a != INVALID_SOCKET && b != INVALID_SOCKET && bind(a, (struct sockaddr *)&la, sizeof la) == 0;
    int len = sizeof la;
    ok = ok && getsockname(a, (struct sockaddr *)&la, &len) == 0 && la.sin_port;
    ok = ok && sendto(b, "hello udp", 9, 0, (struct sockaddr *)&la, sizeof la) == 9;
    char buf[32];
    struct sockaddr_in from;
    int flen = sizeof from;
    DWORD tmo = 2000;
    setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    int n = ok ? recvfrom(a, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen) : -1;
    check("UDP datagram over loopback", n == 9 && !memcmp(buf, "hello udp", 9));
    /* sending to a closed local port: the ICMP port unreachable reaches a connected socket */
    struct sockaddr_in dead = addr_of(htonl(INADDR_LOOPBACK), 9);
    connect(b, (struct sockaddr *)&dead, sizeof dead);
    send(b, "x", 1, 0);
    setsockopt(b, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    n = recv(b, buf, sizeof buf, 0);
    check("UDP to closed port -> WSAECONNRESET", n == SOCKET_ERROR && WSAGetLastError() == WSAECONNRESET);
    closesocket(a);
    closesocket(b);
}

static char big[100000], got[100000];
static volatile int sender_result = -2;

/* the blocking sender runs on its own thread: 100 KB does not fit in the
 * two socket buffers, so it can only finish while the other side reads */
static DWORD WINAPI sender(LPVOID arg)
{
    sender_result = send((SOCKET)arg, big, sizeof big, 0);
    return 0;
}

static void test_tcp_loopback(void)
{
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in la = addr_of(htonl(INADDR_LOOPBACK), 0);
    int len = sizeof la;
    int ok = bind(l, (struct sockaddr *)&la, sizeof la) == 0 && listen(l, 5) == 0 &&
             getsockname(l, (struct sockaddr *)&la, &len) == 0;
    check("TCP listen on loopback", ok);
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    u_long nb = 1;
    ioctlsocket(c, FIONBIO, &nb);
    int r = connect(c, (struct sockaddr *)&la, sizeof la);
    check("non-blocking connect -> WSAEWOULDBLOCK", r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK);
    fd_set wr, rd;
    FD_ZERO(&wr);
    FD_SET(c, &wr);
    struct timeval tv = { 3, 0 };
    r = select(0, NULL, &wr, NULL, &tv);
    check("select reports the connect as writable", r == 1 && FD_ISSET(c, &wr));
    FD_ZERO(&rd);
    FD_SET(l, &rd);
    r = select(0, &rd, NULL, NULL, &tv);
    struct sockaddr_in peer;
    int plen = sizeof peer;
    SOCKET s = r == 1 ? accept(l, (struct sockaddr *)&peer, &plen) : INVALID_SOCKET;
    check("accept", s != INVALID_SOCKET && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    nb = 0;
    ioctlsocket(c, FIONBIO, &nb);

    /* WSAEventSelect on the server side */
    WSAEVENT ev = WSACreateEvent();
    WSAEventSelect(s, ev, FD_READ | FD_CLOSE);
    for (int i = 0; i < (int)sizeof big; i++)
        big[i] = (char)(i * 7 + 3);
    HANDLE th = CreateThread(NULL, 0, sender, (LPVOID)c, 0, NULL);
    DWORD w = WSAWaitForMultipleEvents(1, &ev, FALSE, 3000, FALSE);
    WSANETWORKEVENTS ne;
    memset(&ne, 0, sizeof ne);
    WSAEnumNetworkEvents(s, ev, &ne);
    check("WSAEventSelect signals FD_READ", w == WSA_WAIT_EVENT_0 && (ne.lNetworkEvents & FD_READ));
    WSAEventSelect(s, NULL, 0);
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    int total = 0;
    DWORD tmo = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    while (total < (int)sizeof got) {
        int n = recv(s, got + total, sizeof got - total, 0);
        if (n <= 0)
            break;
        total += n;
    }
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
    check("blocking send of 100000 bytes (sender thread)", sender_result == (int)sizeof big);
    check("TCP stream intact over loopback (100000 bytes)", total == (int)sizeof big && !memcmp(big, got, total));
    shutdown(c, SD_SEND);
    char b1[8];
    int n = recv(s, b1, sizeof b1, 0);
    check("orderly close: recv returns 0", n == 0);
    send(s, "bye", 3, 0);
    n = recv(c, b1, sizeof b1, 0);
    check("half-close: data still flows the other way", n == 3 && !memcmp(b1, "bye", 3));
    WSACloseEvent(ev);
    closesocket(s);
    closesocket(c);
    closesocket(l);

    /* refused connection */
    SOCKET x = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in dead = addr_of(htonl(INADDR_LOOPBACK), 1);
    DWORD t0 = GetTickCount();
    r = connect(x, (struct sockaddr *)&dead, sizeof dead);
    int e = WSAGetLastError();
    logf("connect to 127.0.0.1:1 -> error %d in %u ms", e, GetTickCount() - t0);
    check("connect to a closed port -> WSAECONNREFUSED", r == SOCKET_ERROR && e == WSAECONNREFUSED);
    closesocket(x);
}

static void test_http(void)
{
    u32 ip = resolve(cfg_http);
    char ips[16];
    fmt_ip(ip, ips);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = addr_of(ip, cfg_port);
    DWORD t0 = GetTickCount();
    int r = connect(s, (struct sockaddr *)&a, sizeof a);
    if (r) {
        logf("http: connect to %s (%s):%d failed, error %d after %u ms", cfg_http, ips, cfg_port, WSAGetLastError(),
             GetTickCount() - t0);
        check("HTTP GET", 0);
        closesocket(s);
        return;
    }
    logf("http: connected to %s:%d in %u ms", ips, cfg_port, GetTickCount() - t0);
    char req[512];
    int n = rtl_snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: Infinity95-nettest\r\n\r\n",
                         cfg_path, cfg_http);
    send(s, req, n, 0);
    DWORD tmo = 10000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    static char resp[65536];
    int total = 0;
    for (;;) {
        int k = recv(s, resp + total, sizeof resp - 1 - total, 0);
        if (k <= 0)
            break;
        total += k;
        if (total >= (int)sizeof resp - 1)
            break;
    }
    resp[total] = 0;
    char status[128];
    int i = 0;
    for (; i < total && resp[i] != '\r' && resp[i] != '\n' && i < (int)sizeof status - 1; i++)
        status[i] = resp[i];
    status[i] = 0;
    logf("http: GET http://%s:%d%s -> \"%s\" (%d bytes)", cfg_http, cfg_port, cfg_path, status, total);
    check("HTTP GET returns a status line", !sncmp(status, "HTTP/1.", 7));
    closesocket(s);
}

/* WININET: InternetOpenUrl with Content-Length, chunked coding and a redirect */
static void test_wininet(void)
{
    HINTERNET inet = InternetOpenA("nettest", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    check("InternetOpen", inet != NULL);
    static const char *paths[] = { "/", "/chunked", "/redirect" };
    for (int i = 0; i < 3; i++) {
        char url[256];
        rtl_snprintf(url, sizeof url, "http://%s:%d%s", cfg_http, cfg_port, paths[i]);
        HINTERNET h = InternetOpenUrlA(inet, url, NULL, 0, 0, 0);
        DWORD status = 0, len = sizeof status;
        char body[512];
        DWORD total = 0, got;
        if (h) {
            HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &len, NULL);
            while (InternetReadFile(h, body + total, sizeof body - 1 - total, &got) && got)
                total += got;
            InternetCloseHandle(h);
        }
        body[total] = 0;
        int found = 0;
        for (DWORD k = 0; k + 12 <= total && !found; k++)
            found = !sncmp(body + k, "Infinity 95 ", 12);
        logf("wininet: %s -> status %u, %u body bytes (error %u)", url, status, total, h ? 0 : GetLastError());
        char what[96];
        rtl_snprintf(what, sizeof what, "WININET GET %s", paths[i]);
        check(what, h && status == 200 && found);
    }
    HINTERNET bad = InternetOpenUrlA(inet, "http://no-such-host.invalid/", NULL, 0, 0, 0);
    check("WININET bad host -> ERROR_INTERNET_NAME_NOT_RESOLVED",
          !bad && GetLastError() == ERROR_INTERNET_NAME_NOT_RESOLVED);
    InternetCloseHandle(inet);
}

/* the child opens sockets and exits without closing them */
static int child(void)
{
    WSADATA wd;
    WSAStartup(MAKEWORD(1, 1), &wd);
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = addr_of(INADDR_ANY, 7777);
    bind(l, (struct sockaddr *)&a, sizeof a);
    listen(l, 2);
    SOCKET c = socket(AF_INET, SOCK_STREAM, 0);
    a = addr_of(htonl(INADDR_LOOPBACK), 7777);
    int r = connect(c, (struct sockaddr *)&a, sizeof a);
    SOCKET s = accept(l, NULL, NULL);
    send(c, "unread", 6, 0);
    SOCKET u = socket(AF_INET, SOCK_DGRAM, 0);
    struct inf_netinfo ni;
    net_info(&ni);
    logf("child: listener, connected pair and a UDP socket open (connect %d, accept %s); %u sockets system wide, "
         "exiting without closing them", r, s != INVALID_SOCKET ? "ok" : "failed", ni.sockets);
    (void)u;
    ExitProcess(0);
    return 0;
}

static void test_cleanup(void)
{
    struct inf_netinfo before, after;
    net_info(&before);
    char path[MAX_PATH];
    GetModuleFileNameA(NULL, path, sizeof path);
    char cmd[MAX_PATH + 16];
    rtl_snprintf(cmd, sizeof cmd, "\"%s\" child", path);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        check("start the socket-leaking child", 0);
        return;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 15000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    /* the reaper destroys the process shortly after its last thread ends */
    int ok = 0;
    for (int i = 0; i < 40 && !ok; i++) {
        Sleep(100);
        net_info(&after);
        ok = after.sockets == before.sockets;
    }
    logf("sockets before child %u, after child exit %u; tcp blocks %u (listening %u, time-wait %u)", before.sockets,
         after.sockets, after.tcp_conns, after.tcp_listen, after.tcp_timewait);
    check("child exited", w == WAIT_OBJECT_0);
    check("sockets of an exited process are closed", ok);
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = addr_of(INADDR_ANY, 7777);
    int r = bind(l, (struct sockaddr *)&a, sizeof a);
    r = r == 0 ? listen(l, 1) : r;
    check("its listening port 7777 can be bound again", r == 0);
    closesocket(l);
}

static int run(const char *cmdline, DWORD timeout, DWORD *code)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    char cmd[256];
    scpy(cmd, cmdline, sizeof cmd);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return 0;
    DWORD w = WaitForSingleObject(pi.hProcess, timeout);
    GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return w == WAIT_OBJECT_0;
}

static void test_ping_exe(void)
{
    DWORD code = 99, t0 = GetTickCount();
    char cmd[160];
    rtl_snprintf(cmd, sizeof cmd, "C:\\INFINITY\\SYSTEM\\PING.EXE -n 2 %s", cfg_ping);
    int done = run(cmd, 20000, &code);
    logf("PING.EXE -n 2 %s: exit code %u in %u ms", cfg_ping, code, GetTickCount() - t0);
    check("PING.EXE gets replies", done && code == 0);
    t0 = GetTickCount();
    rtl_snprintf(cmd, sizeof cmd, "C:\\INFINITY\\SYSTEM\\PING.EXE %s", cfg_bad);
    done = run(cmd, 20000, &code);
    DWORD took = GetTickCount() - t0;
    logf("PING.EXE %s: exit code %u in %u ms", cfg_bad, code, took);
    check("PING.EXE on a bad name exits quickly with an error", done && code == 1 && took < 12000);
}

/* WSAAsyncSelect and WSAAsyncGetHostByName deliver window messages */
#define WM_NETSOCK (WM_USER + 1)
#define WM_NETHOST (WM_USER + 2)
static int ev_accept, ev_read, ev_close, host_done, host_err;
static LRESULT CALLBACK async_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NETSOCK) {
        switch (WSAGETSELECTEVENT(l)) {
        case FD_ACCEPT: ev_accept++; break;
        case FD_READ: ev_read++; break;
        case FD_CLOSE: ev_close++; break;
        }
        return 0;
    }
    if (m == WM_NETHOST) {
        host_done = 1;
        host_err = WSAGETASYNCERROR(l);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static void pump_until(volatile int *flag, DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG m;
    while (!*flag && (int)(end - GetTickCount()) > 0) {
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE))
            DispatchMessageA(&m);
        Sleep(10);
    }
}

static void test_async(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = async_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "NetAsync";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "NetAsync", "", WS_POPUP, 0, 0, 1, 1, NULL, NULL, wc.hInstance, NULL);
    check("async: notification window", h != NULL);
    if (!h)
        return;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = addr_of(0x0100007F, 7788);
    bind(ls, (struct sockaddr *)&a, sizeof a);
    listen(ls, 2);
    check("async: WSAAsyncSelect(FD_ACCEPT)", WSAAsyncSelect(ls, h, WM_NETSOCK, FD_ACCEPT) == 0);
    SOCKET cs = socket(AF_INET, SOCK_STREAM, 0);
    connect(cs, (struct sockaddr *)&a, sizeof a);
    pump_until(&ev_accept, 3000);
    check("async: FD_ACCEPT message", ev_accept > 0);
    SOCKET as = accept(ls, NULL, NULL);
    check("async: accept after FD_ACCEPT", as != INVALID_SOCKET);
    WSAAsyncSelect(as, h, WM_NETSOCK, FD_READ | FD_CLOSE);
    send(cs, "hello", 5, 0);
    pump_until(&ev_read, 3000);
    char buf[16];
    int n = recv(as, buf, sizeof buf, 0);
    check("async: FD_READ message and the data", ev_read > 0 && n == 5 && !sncmp(buf, "hello", 5));
    closesocket(cs);
    pump_until(&ev_close, 3000);
    check("async: FD_CLOSE message", ev_close > 0);
    closesocket(as);
    closesocket(ls);
    static char hostbuf[MAXGETHOSTSTRUCT];
    HANDLE t = WSAAsyncGetHostByName(h, WM_NETHOST, cfg_dns, hostbuf, sizeof hostbuf);
    pump_until(&host_done, 5000);
    struct hostent *he = (struct hostent *)hostbuf;
    check("async: WSAAsyncGetHostByName completes", t && host_done && !host_err && he->h_addr_list &&
                                                        he->h_addr_list[0]);
    if (host_done && !host_err && he->h_addr_list && he->h_addr_list[0]) {
        char ip[20];
        fmt_ip(*(u32 *)he->h_addr_list[0], ip);
        logf("async: %s -> %s", cfg_dns, ip);
    }
    DestroyWindow(h);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    const char *c = GetCommandLineA();
    int l = slen(c);
    if (l >= 5 && !sncmp(c + l - 5, "child", 5))
        return child();
    read_cfg();
    logf("starting (ping %s, dns %s, bad name %s, http %s:%d%s)", cfg_ping, cfg_dns, cfg_bad, cfg_http, cfg_port,
         cfg_path);
    WSADATA wd;
    int r = WSAStartup(MAKEWORD(2, 2), &wd);
    check("WSAStartup 2.2", r == 0 && wd.wVersion == MAKEWORD(2, 2));
    logf("%s, status %s", wd.szDescription, wd.szSystemStatus);
    test_info();
    test_ping(cfg_ping, 4);
    test_ping("127.0.0.1", 2);
    test_big_ping("127.0.0.1", 4000);
    test_big_ping(cfg_ping, 3000);
    test_dns();
    test_udp_loopback();
    test_tcp_loopback();
    test_http();
    test_wininet();
    test_async();
    test_cleanup();
    test_ping_exe();
    irq_report();
    struct inf_netinfo ni;
    net_info(&ni);
    logf("adapter counters: rx %u packets / %u bytes, tx %u packets / %u bytes, errors rx %u tx %u", ni.rx_packets,
         ni.rx_bytes, ni.tx_packets, ni.tx_bytes, ni.rx_errors, ni.tx_errors);
    logf("finished: %d passed, %d failed", passed, failed);
    WSACleanup();
    return failed;
}
