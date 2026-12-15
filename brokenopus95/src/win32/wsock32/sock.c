/* The BSD-style socket calls. Each is one system call; the kernel does the
 * protocol work, blocking and error selection. */
#include "ws.h"

SOCKET WINAPI socket(int af, int type, int protocol)
{
    WS_NEED_STARTUP(INVALID_SOCKET);
    u32 r = SYSCALL(SYS_SOCKET, (u32)af, (u32)type, (u32)protocol);
    if (ws_failed(r)) {
        ws_fail(r);
        return INVALID_SOCKET;
    }
    ws_track(r);
    return r;
}

int WINAPI closesocket(SOCKET s)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    ws_async_forget(s);
    u32 r = SYSCALL(SYS_SOCK_CLOSE, s);
    if (ws_failed(r))
        return ws_fail(r);
    ws_untrack(s);
    return 0;
}

int WINAPI bind(SOCKET s, const struct sockaddr *name, int namelen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_BIND, s, U(name), (u32)namelen);
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI connect(SOCKET s, const struct sockaddr *name, int namelen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_CONNECT, s, U(name), (u32)namelen);
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI listen(SOCKET s, int backlog)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_LISTEN, s, (u32)backlog);
    return ws_failed(r) ? ws_fail(r) : 0;
}

SOCKET WINAPI accept(SOCKET s, struct sockaddr *addr, int *addrlen)
{
    WS_NEED_STARTUP(INVALID_SOCKET);
    u32 r = SYSCALL(SYS_ACCEPT, s, U(addr), U(addrlen));
    if (ws_failed(r)) {
        ws_fail(r);
        return INVALID_SOCKET;
    }
    ws_track(r);
    return r;
}

int WINAPI send(SOCKET s, const char *buf, int len, int flags)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (len < 0) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    u32 r = SYSCALL(SYS_SEND, s, U(buf), (u32)len, (u32)flags);
    return ws_failed(r) ? ws_fail(r) : (int)r;
}

int WINAPI recv(SOCKET s, char *buf, int len, int flags)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (len < 0) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    u32 r = SYSCALL(SYS_RECV, s, U(buf), (u32)len, (u32)flags);
    return ws_failed(r) ? ws_fail(r) : (int)r;
}

int WINAPI sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (len < 0) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    u32 r = SYSCALL(SYS_SENDTO, s, U(buf), (u32)len, (u32)flags, U(to), (u32)tolen);
    return ws_failed(r) ? ws_fail(r) : (int)r;
}

int WINAPI recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (len < 0) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    u32 r = SYSCALL(SYS_RECVFROM, s, U(buf), (u32)len, (u32)flags, U(from), U(fromlen));
    return ws_failed(r) ? ws_fail(r) : (int)r;
}

int WINAPI shutdown(SOCKET s, int how)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_SHUTDOWN_SOCK, s, (u32)how);
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI ioctlsocket(SOCKET s, __LONG32 cmd, u_long *argp)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_SOCK_IOCTL, s, (u32)cmd, U(argp));
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI getsockname(SOCKET s, struct sockaddr *name, int *namelen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_SOCK_NAME, s, 0, U(name), U(namelen));
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI getpeername(SOCKET s, struct sockaddr *name, int *namelen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_SOCK_NAME, s, 1, U(name), U(namelen));
    return ws_failed(r) ? ws_fail(r) : 0;
}

/* ------------------------------------------------------------------ options */
int ws_sockopt(SOCKET s, bool set, int level, int opt, char *val, int *len, int setlen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = set ? SYSCALL(SYS_SOCK_OPT, s, 1, (u32)level, (u32)opt, U(val), (u32)setlen)
                : SYSCALL(SYS_SOCK_OPT, s, 0, (u32)level, (u32)opt, U(val), U(len));
    return ws_failed(r) ? ws_fail(r) : 0;
}

/* Winsock 1.1 numbered the IPPROTO_IP options differently */
static int ip_option_v1(int level, int opt)
{
    if (level != IPPROTO_IP)
        return opt;
    switch (opt) {
    case 2: return 9;       /* IP_MULTICAST_IF */
    case 3: return 10;      /* IP_MULTICAST_TTL */
    case 4: return 11;      /* IP_MULTICAST_LOOP */
    case 5: return 12;      /* IP_ADD_MEMBERSHIP */
    case 6: return 13;      /* IP_DROP_MEMBERSHIP */
    case 7: return 4;       /* IP_TTL */
    case 8: return 3;       /* IP_TOS */
    case 9: return 14;      /* IP_DONTFRAGMENT */
    default: return opt;
    }
}

int WINAPI getsockopt(SOCKET s, int level, int optname, char *optval, int *optlen)
{
    return ws_sockopt(s, false, level, ip_option_v1(level, optname), optval, optlen, 0);
}

int WINAPI setsockopt(SOCKET s, int level, int optname, const char *optval, int optlen)
{
    return ws_sockopt(s, true, level, ip_option_v1(level, optname), (char *)optval, NULL, optlen);
}

/* the Winsock 2 numbering (WS2_32 forwards getsockopt/setsockopt here) */
int WINAPI InfWs2GetSockOpt(SOCKET s, int level, int optname, char *optval, int *optlen)
{
    return ws_sockopt(s, false, level, optname, optval, optlen, 0);
}

int WINAPI InfWs2SetSockOpt(SOCKET s, int level, int optname, const char *optval, int optlen)
{
    return ws_sockopt(s, true, level, optname, (char *)optval, NULL, optlen);
}

/* ------------------------------------------------------------------ select */
int WINAPI __WSAFDIsSet(SOCKET fd, fd_set *set)
{
    if (!set)
        return 0;
    for (u_int i = 0; i < set->fd_count; i++)
        if (set->fd_array[i] == fd)
            return 1;
    return 0;
}

static int add_handle(u32 *hs, u32 *ev, int n, SOCKET s, u32 bit)
{
    for (int i = 0; i < n; i++)
        if (hs[i] == s) {
            ev[i] |= bit;
            return n;
        }
    hs[n] = s;
    ev[n] = bit;
    return n + 1;
}

static void rebuild(fd_set *set, const u32 *hs, const u32 *ev, int n, u32 bit, int *count)
{
    if (!set)
        return;
    u_int k = 0;
    for (u_int i = 0; i < set->fd_count; i++) {
        SOCKET s = set->fd_array[i];
        for (int j = 0; j < n; j++)
            if (hs[j] == s && (ev[j] & bit)) {
                set->fd_array[k++] = s;
                (*count)++;
                break;
            }
    }
    set->fd_count = k;
}

int WINAPI select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, const TIMEVAL *timeout)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 total = (readfds ? readfds->fd_count : 0) + (writefds ? writefds->fd_count : 0) +
                (exceptfds ? exceptfds->fd_count : 0);
    if (!total) {
        ws_set_error(WSAEINVAL);    /* Winsock wants at least one socket */
        return SOCKET_ERROR;
    }
    u32 stack_h[96], stack_e[96];
    u32 *hs = stack_h, *ev = stack_e;
    if (total > 96) {
        hs = ws_alloc(total * 4);
        ev = ws_alloc(total * 4);
        if (!hs || !ev) {
            ws_free(hs == stack_h ? NULL : hs);
            ws_free(ev == stack_e ? NULL : ev);
            ws_set_error(WSAENOBUFS);
            return SOCKET_ERROR;
        }
    }
    int n = 0;
    if (readfds)
        for (u_int i = 0; i < readfds->fd_count; i++)
            n = add_handle(hs, ev, n, readfds->fd_array[i], INF_SEL_READ);
    if (writefds)
        for (u_int i = 0; i < writefds->fd_count; i++)
            n = add_handle(hs, ev, n, writefds->fd_array[i], INF_SEL_WRITE);
    if (exceptfds)
        for (u_int i = 0; i < exceptfds->fd_count; i++)
            n = add_handle(hs, ev, n, exceptfds->fd_array[i], INF_SEL_EXCEPT);
    u32 ms = 0xFFFFFFFFu;
    if (timeout) {
        u64 t = (u64)(u32)timeout->tv_sec * 1000 + ((u32)timeout->tv_usec + 999) / 1000;
        ms = t >= 0xFFFFFFFEull ? 0xFFFFFFFEu : (u32)t;
    }
    u32 r = SYSCALL(SYS_SELECT, (u32)n, U(hs), U(ev), ms);
    int result;
    if (ws_failed(r)) {
        result = ws_fail(r);
    } else {
        result = 0;
        rebuild(readfds, hs, ev, n, INF_SEL_READ, &result);
        rebuild(writefds, hs, ev, n, INF_SEL_WRITE, &result);
        rebuild(exceptfds, hs, ev, n, INF_SEL_EXCEPT, &result);
    }
    if (hs != stack_h)
        ws_free(hs);
    if (ev != stack_e)
        ws_free(ev);
    return result;
}
