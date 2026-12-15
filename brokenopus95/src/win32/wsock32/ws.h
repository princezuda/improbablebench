/* WSOCK32 internals. The implementation of Winsock 1.1 and Winsock 2 lives
 * in this DLL; WS2_32.DLL forwards its exports here. Sockets are kernel
 * handles, so every call is a thin layer over the SYS_SOCKET.. system calls. */
#ifndef INF_WS_H
#define INF_WS_H

#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

/* a system call result is an error when it is a small negative number */
static inline int ws_failed(u32 r) { return (int)r < 0 && (int)r > -65536; }

/* errors: Winsock's last error is the thread's last error */
static inline void ws_set_error(int e)
{
    TEB_FIELD(TEB_WSAERR) = (u32)e;
    set_last_error((u32)e);
}
/* map a failed system call to SOCKET_ERROR and the thread error */
static inline int ws_fail(u32 r)
{
    ws_set_error(-(int)r);
    return SOCKET_ERROR;
}

extern volatile LONG ws_started;        /* WSAStartup count */
extern WORD ws_version;                 /* negotiated version */
#define WS_NEED_STARTUP(ret)                                                                                         \
    do {                                                                                                             \
        if (ws_started <= 0) {                                                                                       \
            ws_set_error(WSANOTINITIALISED);                                                                         \
            return ret;                                                                                              \
        }                                                                                                            \
    } while (0)

/* per-thread storage for the pointers the database calls return */
struct ws_thread {
    struct hostent host;
    char *host_aliases[4];
    char *host_addrs[9];
    struct in_addr addrs[8];
    char host_name[256];
    char host_alias[256];
    struct servent serv;
    char *serv_aliases[4];
    char serv_name[32];
    char serv_alias[32];
    char serv_proto[8];
    struct protoent proto;
    char *proto_aliases[2];
    char proto_name[16];
    char proto_alias[16];
    char ntoa[16];
};
struct ws_thread *ws_tls(void);

/* small string helpers (no C runtime here) */
static inline int ws_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static inline void ws_strcpyn(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return;
    for (; s[i] && i < n - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}
static inline int ws_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static inline int ws_stricmp(const char *a, const char *b)
{
    while (*a && ws_lower((u8)*a) == ws_lower((u8)*b))
        a++, b++;
    return ws_lower((u8)*a) - ws_lower((u8)*b);
}
static inline int ws_isdigit(int c) { return c >= '0' && c <= '9'; }

/* heap */
void *ws_alloc(DWORD n);
void ws_free(void *p);

/* the service and protocol tables (db.c) */
struct ws_service { const char *name; const char *alias; u16 port; const char *proto; };
struct ws_protocol { const char *name; const char *alias; int number; };
const struct ws_service *ws_find_service(const char *name, u16 port, const char *proto);
const struct ws_protocol *ws_find_protocol(const char *name, int number);
bool ws_parse_ipv4(const char *s, u32 *out, bool strict);     /* out in network order */
void ws_format_ipv4(u32 addr, char *out);                      /* addr in network order */
int ws_resolve(const char *name, u32 *addrs, int max, char *canon);   /* count or -error */

/* hostent packing into caller memory (async calls) */
int ws_pack_hostent(char *buf, int buflen, const char *name, const char *alias, const u32 *addrs, int n);
int ws_pack_servent(char *buf, int buflen, const struct ws_service *s);
int ws_pack_protoent(char *buf, int buflen, const struct ws_protocol *p);

/* WSAAsyncSelect bookkeeping (async.c) */
void ws_async_forget(SOCKET s);
void ws_async_shutdown(void);

/* the sockets this process opened through us (closed by the final WSACleanup) */
void ws_track(SOCKET s);
void ws_untrack(SOCKET s);
void ws_close_all(void);

/* the option-number translation Winsock 1.1 needs */
int ws_sockopt(SOCKET s, bool set, int level, int opt, char *val, int *len, int setlen);

#endif
