/* PING.EXE: send ICMP echo requests and report the replies.
 *
 *   ping [-t] [-n count] [-w timeout] [-l size] [-i ttl] host
 *
 * Names are resolved through Winsock (WS2_32.DLL); the echo itself goes
 * through the kernel's ICMP (SYS_PING), since sending raw ICMP needs no
 * socket. Every line is written to standard output and also to the debug
 * log, so a run is visible even without a console window. */
#include <winsock2.h>
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

static volatile LONG stop;

static void out(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = rtl_vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        n = 0;
    if (n > (int)sizeof buf - 3)
        n = sizeof buf - 3;
    if (n)
        OutputDebugStringA(buf);
    buf[n++] = '\r';
    buf[n++] = '\n';
    DWORD put;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE)
        WriteFile(h, buf, (DWORD)n, &put, NULL);
}

static BOOL WINAPI on_ctrl(DWORD ev)
{
    stop = 1;
    return TRUE;
}

static void usage(void)
{
    out("");
    out("Usage: ping [-t] [-n count] [-w timeout] [-l size] [-i TTL] destination-host");
    out("");
    out("Options:");
    out("    -t             Ping the specified host until stopped (Ctrl+C).");
    out("    -n count       Number of echo requests to send.");
    out("    -w timeout     Timeout in milliseconds to wait for each reply.");
    out("    -l size        Send buffer size.");
    out("    -i TTL         Time To Live.");
}

static int number(const char *s, int *v)
{
    int x = 0;
    if (!s || !*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        x = x * 10 + (*s - '0');
        if (x > 100000000)
            return 0;
    }
    *v = x;
    return 1;
}

static void fmt_ip(u32 ip, char *buf)
{
    const u8 *b = (const u8 *)&ip;
    rtl_snprintf(buf, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

int main(int argc, char **argv)
{
    int count = 4, timeout = 1000, size = 32, ttl = 128, forever = 0;
    const char *host = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if ((a[0] == '-' || a[0] == '/') && a[1] && !a[2]) {
            char o = a[1] | 0x20;
            if (o == 't') {
                forever = 1;
                continue;
            }
            if (o == '?' || o == 'h') {
                usage();
                return 0;
            }
            int *dst = o == 'n' ? &count : o == 'w' ? &timeout : o == 'l' ? &size : o == 'i' ? &ttl : NULL;
            if (!dst || i + 1 >= argc || !number(argv[i + 1], dst)) {
                out("Bad value for option %s.", a);
                usage();
                return 1;
            }
            i++;
            continue;
        }
        host = a;
    }
    if (!host) {
        usage();
        return 1;
    }
    if (size > 65500) {
        out("Bad value for option -l, valid range is from 0 to 65500.");
        return 1;
    }
    if (ttl < 1 || ttl > 255) {
        out("Bad value for option -i, valid range is from 1 to 255.");
        return 1;
    }
    if (count < 1)
        count = 1;
    SetConsoleCtrlHandler(on_ctrl, TRUE);

    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) {
        out("Unable to start the network (Winsock).");
        return 1;
    }
    u32 ip = inet_addr(host);
    char name[256];
    if (ip == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he || !he->h_addr_list[0]) {
            out("Unknown host %s.", host);
            WSACleanup();
            return 1;
        }
        memcpy(&ip, he->h_addr_list[0], 4);
    }
    char ips[16];
    fmt_ip(ip, ips);
    if (inet_addr(host) == INADDR_NONE)
        rtl_snprintf(name, sizeof name, "%s [%s]", host, ips);
    else
        rtl_snprintf(name, sizeof name, "%s", ips);
    out("");
    out("Pinging %s with %d bytes of data:", name, size);
    out("");

    int sent = 0, received = 0;
    u32 min_ms = 0xFFFFFFFF, max_ms = 0, sum_ms = 0;
    for (int seq = 1; (forever || seq <= count) && !stop; seq++) {
        DWORD start = GetTickCount();
        struct inf_pingreply rep;
        memset(&rep, 0, sizeof rep);
        u32 r = SYSCALL(SYS_PING, ip, (u32)seq, (u32)timeout, U(&rep), (u32)size, (u32)ttl);
        sent++;
        if ((int)r == -1460) {
            out("Request timed out.");
        } else if (SYSERR(r) || (int)r < 0) {
            int e = -(int)r;
            if (e == WSAENETUNREACH || e == WSAENETDOWN)
                out("Destination network unreachable.");
            else if (e == WSAEHOSTUNREACH)
                out("Destination host unreachable.");
            else
                out("Transmit failed, error code %d.", e);
        } else {
            char from[16];
            fmt_ip(rep.from, from);
            if (rep.type == 0) {
                u32 ms = rep.rtt_us / 1000;
                received++;
                if (ms < min_ms)
                    min_ms = ms;
                if (ms > max_ms)
                    max_ms = ms;
                sum_ms += ms;
                if (rep.rtt_us < 1000)
                    out("Reply from %s: bytes=%u time<1ms TTL=%u", from, rep.bytes, rep.ttl);
                else
                    out("Reply from %s: bytes=%u time=%ums TTL=%u", from, rep.bytes, ms, rep.ttl);
            } else if (rep.type == 3) {
                static const char *why[] = { "Destination net unreachable.", "Destination host unreachable.",
                                             "Destination protocol unreachable.", "Destination port unreachable.",
                                             "Packet needs to be fragmented but DF set." };
                out("Reply from %s: %s", from, rep.code < 5 ? why[rep.code] : "Destination unreachable.");
            } else if (rep.type == 11) {
                out("Reply from %s: TTL expired in transit.", from);
            } else {
                out("Reply from %s: ICMP type %u code %u.", from, rep.type, rep.code);
            }
        }
        /* one request per second */
        if ((forever || seq < count) && !stop) {
            DWORD took = GetTickCount() - start;
            if (took < 1000)
                Sleep(1000 - took);
        }
    }
    int lost = sent - received;
    out("");
    out("Ping statistics for %s:", ips);
    out("    Packets: Sent = %d, Received = %d, Lost = %d (%d%% loss),", sent, received, lost,
        sent ? lost * 100 / sent : 0);
    if (received) {
        out("Approximate round trip times in milli-seconds:");
        out("    Minimum = %ums, Maximum = %ums, Average = %ums", min_ms, max_ms, sum_ms / received);
    }
    WSACleanup();
    return received ? 0 : 1;
}
