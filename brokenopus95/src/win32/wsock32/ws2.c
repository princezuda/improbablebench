/* The Winsock 2 additions: WSASocket and the scatter/gather calls (all
 * completed synchronously; an OVERLAPPED is filled in and its event set, so
 * overlapped-style callers still work), event objects and WSAEventSelect,
 * WSAIoctl, protocol enumeration, address strings, and the protocol
 * independent name calls getaddrinfo / getnameinfo / inet_pton / inet_ntop. */
#include "ws.h"
#include <mswsock.h>

/* ------------------------------------------------------------------ sockets */
SOCKET WINAPI WSASocketA(int af, int type, int protocol, LPWSAPROTOCOL_INFOA info, GROUP g, DWORD flags)
{
    if (info) {
        if (af == FROM_PROTOCOL_INFO)
            af = info->iAddressFamily;
        if (type == FROM_PROTOCOL_INFO)
            type = info->iSocketType;
        if (protocol == FROM_PROTOCOL_INFO)
            protocol = info->iProtocol;
    }
    return socket(af, type, protocol);
}

SOCKET WINAPI WSASocketW(int af, int type, int protocol, LPWSAPROTOCOL_INFOW info, GROUP g, DWORD flags)
{
    if (info) {
        if (af == FROM_PROTOCOL_INFO)
            af = info->iAddressFamily;
        if (type == FROM_PROTOCOL_INFO)
            type = info->iSocketType;
        if (protocol == FROM_PROTOCOL_INFO)
            protocol = info->iProtocol;
    }
    return socket(af, type, protocol);
}

int WINAPI WSAConnect(SOCKET s, const struct sockaddr *name, int namelen, LPWSABUF caller, LPWSABUF callee,
                      LPQOS sqos, LPQOS gqos)
{
    if (callee)
        callee->len = 0;
    return connect(s, name, namelen);
}

SOCKET WINAPI WSAAccept(SOCKET s, struct sockaddr *addr, LPINT addrlen, LPCONDITIONPROC cond, DWORD_PTR data)
{
    for (;;) {
        SOCKET ns = accept(s, addr, addrlen);
        if (ns == INVALID_SOCKET || !cond)
            return ns;
        struct sockaddr_in peer, local;
        int plen = sizeof peer, llen = sizeof local;
        getpeername(ns, (struct sockaddr *)&peer, &plen);
        getsockname(ns, (struct sockaddr *)&local, &llen);
        WSABUF caller = { (u_long)plen, (char *)&peer }, callee = { (u_long)llen, (char *)&local };
        GROUP grp = 0;
        int verdict = cond(&caller, NULL, NULL, NULL, &callee, NULL, &grp, data);
        if (verdict == CF_ACCEPT)
            return ns;
        closesocket(ns);
        if (verdict == CF_REJECT) {
            ws_set_error(WSAECONNREFUSED);
            return INVALID_SOCKET;
        }
        /* CF_DEFER is not supported: treat it as a rejection of this one */
        ws_set_error(WSATRY_AGAIN);
        return INVALID_SOCKET;
    }
}

static void complete(LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr, DWORD bytes, DWORD flags, int err)
{
    if (ov) {
        ov->Internal = (ULONG_PTR)err;
        ov->InternalHigh = bytes;
        if (!cr && ov->hEvent)
            SetEvent(ov->hEvent);
    }
    if (cr && ov)
        cr((DWORD)err, bytes, ov, flags);
}

static u32 total_len(LPWSABUF b, DWORD n)
{
    u32 t = 0;
    for (DWORD i = 0; i < n; i++)
        t += b[i].len;
    return t;
}

static int send_bufs(SOCKET s, LPWSABUF bufs, DWORD n, DWORD flags, const struct sockaddr *to, int tolen)
{
    if (!bufs || !n) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    if (n == 1)
        return to ? sendto(s, bufs[0].buf, (int)bufs[0].len, (int)flags, to, tolen)
                  : send(s, bufs[0].buf, (int)bufs[0].len, (int)flags);
    /* gather into one buffer so a datagram stays one datagram */
    u32 len = total_len(bufs, n);
    char *tmp = ws_alloc(len ? len : 1);
    if (!tmp) {
        ws_set_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    u32 off = 0;
    for (DWORD i = 0; i < n; i++) {
        memcpy(tmp + off, bufs[i].buf, bufs[i].len);
        off += bufs[i].len;
    }
    int r = to ? sendto(s, tmp, (int)len, (int)flags, to, tolen) : send(s, tmp, (int)len, (int)flags);
    ws_free(tmp);
    return r;
}

static int recv_bufs(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD flags, struct sockaddr *from, LPINT fromlen)
{
    if (!bufs || !n) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    int f = flags ? (int)*flags : 0;
    if (n == 1)
        return from ? recvfrom(s, bufs[0].buf, (int)bufs[0].len, f, from, fromlen)
                    : recv(s, bufs[0].buf, (int)bufs[0].len, f);
    u32 len = total_len(bufs, n);
    char *tmp = ws_alloc(len ? len : 1);
    if (!tmp) {
        ws_set_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    int r = from ? recvfrom(s, tmp, (int)len, f, from, fromlen) : recv(s, tmp, (int)len, f);
    if (r > 0) {
        u32 off = 0;
        for (DWORD i = 0; i < n && off < (u32)r; i++) {
            u32 k = MIN(bufs[i].len, (u32)r - off);
            memcpy(bufs[i].buf, tmp + off, k);
            off += k;
        }
    }
    ws_free(tmp);
    return r;
}

int WINAPI WSASend(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD sent, DWORD flags, LPWSAOVERLAPPED ov,
                   LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int r = send_bufs(s, bufs, n, flags, NULL, 0);
    if (r == SOCKET_ERROR)
        return SOCKET_ERROR;
    if (sent)
        *sent = (DWORD)r;
    complete(ov, cr, (DWORD)r, 0, 0);
    return 0;
}

int WINAPI WSASendTo(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD sent, DWORD flags, const struct sockaddr *to,
                     int tolen, LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int r = send_bufs(s, bufs, n, flags, to, tolen);
    if (r == SOCKET_ERROR)
        return SOCKET_ERROR;
    if (sent)
        *sent = (DWORD)r;
    complete(ov, cr, (DWORD)r, 0, 0);
    return 0;
}

int WINAPI WSARecv(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD got, LPDWORD flags, LPWSAOVERLAPPED ov,
                   LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int r = recv_bufs(s, bufs, n, flags, NULL, NULL);
    if (r == SOCKET_ERROR)
        return SOCKET_ERROR;
    if (got)
        *got = (DWORD)r;
    if (flags)
        *flags = 0;
    complete(ov, cr, (DWORD)r, 0, 0);
    return 0;
}

int WINAPI WSARecvFrom(SOCKET s, LPWSABUF bufs, DWORD n, LPDWORD got, LPDWORD flags, struct sockaddr *from,
                       LPINT fromlen, LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    int r = recv_bufs(s, bufs, n, flags, from, fromlen);
    if (r == SOCKET_ERROR)
        return SOCKET_ERROR;
    if (got)
        *got = (DWORD)r;
    if (flags)
        *flags = 0;
    complete(ov, cr, (DWORD)r, 0, 0);
    return 0;
}

int WINAPI WSASendDisconnect(SOCKET s, LPWSABUF data) { return shutdown(s, SD_SEND); }
int WINAPI WSARecvDisconnect(SOCKET s, LPWSABUF data) { return shutdown(s, SD_RECEIVE); }

BOOL WINAPI WSAGetOverlappedResult(SOCKET s, LPWSAOVERLAPPED ov, LPDWORD transfer, BOOL wait, LPDWORD flags)
{
    if (!ov) {
        ws_set_error(WSAEFAULT);
        return FALSE;
    }
    if (transfer)
        *transfer = (DWORD)ov->InternalHigh;
    if (flags)
        *flags = 0;
    if (ov->Internal) {
        ws_set_error((int)ov->Internal);
        return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ events */
WSAEVENT WINAPI WSACreateEvent(void)
{
    HANDLE h = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!h)
        ws_set_error(WSA_NOT_ENOUGH_MEMORY);
    return h ? h : WSA_INVALID_EVENT;
}

BOOL WINAPI WSACloseEvent(WSAEVENT e)
{
    if (!CloseHandle(e)) {
        ws_set_error(WSA_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI WSASetEvent(WSAEVENT e)
{
    if (!SetEvent(e)) {
        ws_set_error(WSA_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI WSAResetEvent(WSAEVENT e)
{
    if (!ResetEvent(e)) {
        ws_set_error(WSA_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

DWORD WINAPI WSAWaitForMultipleEvents(DWORD n, const WSAEVENT *events, BOOL all, DWORD timeout, BOOL alertable)
{
    if (!n || n > WSA_MAXIMUM_WAIT_EVENTS || !events) {
        ws_set_error(WSA_INVALID_PARAMETER);
        return WSA_WAIT_FAILED;
    }
    DWORD r = WaitForMultipleObjectsEx(n, events, all, timeout, alertable);
    if (r == WAIT_FAILED)
        ws_set_error(WSA_INVALID_HANDLE);
    return r;
}

int WINAPI WSAEventSelect(SOCKET s, WSAEVENT e, __LONG32 mask)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    ws_async_forget(s);
    u32 r = SYSCALL(SYS_SOCK_EVENTSELECT, s, mask ? U(e) : 0, (u32)mask);
    return ws_failed(r) ? ws_fail(r) : 0;
}

int WINAPI WSAEnumNetworkEvents(SOCKET s, WSAEVENT e, LPWSANETWORKEVENTS out)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    u32 r = SYSCALL(SYS_SOCK_ENUM_EVENTS, s, U(e), U(out));
    return ws_failed(r) ? ws_fail(r) : 0;
}

/* ------------------------------------------------------------------ byte order with a socket */
int WINAPI WSAHtonl(SOCKET s, u_long v, u_long *out)
{
    if (!out) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    *out = htonl(v);
    return 0;
}

int WINAPI WSAHtons(SOCKET s, u_short v, u_short *out)
{
    if (!out) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    *out = htons(v);
    return 0;
}

int WINAPI WSANtohl(SOCKET s, u_long v, u_long *out) { return WSAHtonl(s, v, out); }
int WINAPI WSANtohs(SOCKET s, u_short v, u_short *out) { return WSAHtons(s, v, out); }

/* ------------------------------------------------------------------ ioctl */
int WINAPI WSAIoctl(SOCKET s, DWORD code, LPVOID in, DWORD inlen, LPVOID out, DWORD outlen, LPDWORD ret,
                    LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    DWORD produced = 0;
    switch (code) {
    case FIONBIO:
        if (!in || inlen < 4) {
            ws_set_error(WSAEFAULT);
            return SOCKET_ERROR;
        }
        if (ioctlsocket(s, FIONBIO, (u_long *)in))
            return SOCKET_ERROR;
        break;
    case FIONREAD:
    case SIOCATMARK:
        if (!out || outlen < 4) {
            ws_set_error(WSAEFAULT);
            return SOCKET_ERROR;
        }
        if (ioctlsocket(s, (long)code, (u_long *)out))
            return SOCKET_ERROR;
        produced = 4;
        break;
    case SIO_KEEPALIVE_VALS: {
        if (!in || inlen < 4) {
            ws_set_error(WSAEFAULT);
            return SOCKET_ERROR;
        }
        BOOL on = *(u_long *)in != 0;
        if (setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&on, sizeof on))
            return SOCKET_ERROR;
        break;
    }
    case SIO_ADDRESS_LIST_QUERY: {
        struct inf_netinfo ni;
        memset(&ni, 0, sizeof ni);
        SYSCALL(SYS_NET_INFO, U(&ni), sizeof ni);
        DWORD need = sizeof(SOCKET_ADDRESS_LIST) + sizeof(struct sockaddr_in);
        if (ret)
            *ret = need;
        if (!out || outlen < need) {
            ws_set_error(WSAEFAULT);
            return SOCKET_ERROR;
        }
        SOCKET_ADDRESS_LIST *l = out;
        struct sockaddr_in *a = (struct sockaddr_in *)((char *)out + sizeof(SOCKET_ADDRESS_LIST));
        memset(a, 0, sizeof *a);
        a->sin_family = AF_INET;
        a->sin_addr.s_addr = ni.ip;
        l->iAddressCount = ni.ip ? 1 : 0;
        l->Address[0].lpSockaddr = (LPSOCKADDR)a;
        l->Address[0].iSockaddrLength = sizeof *a;
        produced = need;
        break;
    }
    default:
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    if (ret)
        *ret = produced;
    complete(ov, cr, produced, 0, 0);
    return 0;
}

/* ------------------------------------------------------------------ protocols */
static const GUID provider_guid = { 0x49394e46, 0x0095, 0x4e54, { 0x9a, 0x35, 0x49, 0x4e, 0x46, 0x39, 0x35, 0x54 } };

static int want_protocol(const int *list, int proto)
{
    if (!list)
        return 1;
    for (; *list; list++)
        if (*list == proto)
            return 1;
    return 0;
}

static void fill_proto(WSAPROTOCOL_INFOA *p, int type, int proto, DWORD id)
{
    memset(p, 0, sizeof *p);
    if (type == SOCK_STREAM)
        p->dwServiceFlags1 = XP1_GUARANTEED_DELIVERY | XP1_GUARANTEED_ORDER | XP1_GRACEFUL_CLOSE |
                             XP1_EXPEDITED_DATA | XP1_IFS_HANDLES;
    else
        p->dwServiceFlags1 = XP1_CONNECTIONLESS | XP1_MESSAGE_ORIENTED | XP1_SUPPORT_BROADCAST |
                             XP1_SUPPORT_MULTIPOINT | XP1_IFS_HANDLES;
    p->dwProviderFlags = PFL_MATCHES_PROTOCOL_ZERO;
    p->ProviderId = provider_guid;
    p->dwCatalogEntryId = id;
    p->ProtocolChain.ChainLen = BASE_PROTOCOL;
    p->iVersion = 2;
    p->iAddressFamily = AF_INET;
    p->iMaxSockAddr = sizeof(struct sockaddr_in);
    p->iMinSockAddr = sizeof(struct sockaddr_in);
    p->iSocketType = type;
    p->iProtocol = proto;
    p->iNetworkByteOrder = BIGENDIAN;
    p->iSecurityScheme = SECURITY_PROTOCOL_NONE;
    p->dwMessageSize = type == SOCK_STREAM ? 0 : 65467;
    ws_strcpyn(p->szProtocol, type == SOCK_STREAM ? "Infinity TCP/IP [TCP/IP]" : "Infinity TCP/IP [UDP/IP]",
               sizeof p->szProtocol);
}

int WINAPI WSAEnumProtocolsA(LPINT protos, LPWSAPROTOCOL_INFOA buf, LPDWORD buflen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    WSAPROTOCOL_INFOA all[2];
    int n = 0;
    if (want_protocol(protos, IPPROTO_TCP))
        fill_proto(&all[n++], SOCK_STREAM, IPPROTO_TCP, 1001);
    if (want_protocol(protos, IPPROTO_UDP))
        fill_proto(&all[n++], SOCK_DGRAM, IPPROTO_UDP, 1002);
    DWORD need = n * sizeof all[0];
    if (!buflen) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    if (!buf || *buflen < need) {
        *buflen = need;
        ws_set_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    memcpy(buf, all, need);
    return n;
}

int WINAPI WSAEnumProtocolsW(LPINT protos, LPWSAPROTOCOL_INFOW buf, LPDWORD buflen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    WSAPROTOCOL_INFOA a[2];
    DWORD alen = sizeof a;
    int n = WSAEnumProtocolsA(protos, a, &alen);
    if (n == SOCKET_ERROR)
        return SOCKET_ERROR;
    DWORD need = n * sizeof(WSAPROTOCOL_INFOW);
    if (!buflen) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    if (!buf || *buflen < need) {
        *buflen = need;
        ws_set_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    for (int i = 0; i < n; i++) {
        WSAPROTOCOL_INFOW *w = &buf[i];
        memcpy(w, &a[i], offsetof(WSAPROTOCOL_INFOA, szProtocol));
        int k = 0;
        for (; a[i].szProtocol[k] && k < WSAPROTOCOL_LEN; k++)
            w->szProtocol[k] = (WCHAR)(u8)a[i].szProtocol[k];
        w->szProtocol[k] = 0;
    }
    return n;
}

int WINAPI WSADuplicateSocketA(SOCKET s, DWORD pid, LPWSAPROTOCOL_INFOA info)
{
    ws_set_error(WSAEOPNOTSUPP);
    return SOCKET_ERROR;
}

int WINAPI WSADuplicateSocketW(SOCKET s, DWORD pid, LPWSAPROTOCOL_INFOW info)
{
    ws_set_error(WSAEOPNOTSUPP);
    return SOCKET_ERROR;
}

BOOL WINAPI WSAGetQOSByName(SOCKET s, LPWSABUF name, LPQOS qos)
{
    ws_set_error(WSAEOPNOTSUPP);
    return FALSE;
}

/* ------------------------------------------------------------------ address strings */
INT WINAPI WSAAddressToStringA(LPSOCKADDR sa, DWORD salen, LPWSAPROTOCOL_INFOA info, LPSTR out, LPDWORD outlen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (!sa || salen < sizeof(struct sockaddr_in) || !outlen) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    if (sa->sa_family != AF_INET) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    struct sockaddr_in *in = (struct sockaddr_in *)sa;
    char tmp[32];
    ws_format_ipv4(in->sin_addr.s_addr, tmp);
    if (in->sin_port)
        rtl_snprintf(tmp + ws_strlen(tmp), 8, ":%u", ntohs(in->sin_port));
    DWORD need = (DWORD)ws_strlen(tmp) + 1;
    if (!out || *outlen < need) {
        *outlen = need;
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    ws_strcpyn(out, tmp, (int)need);
    *outlen = need;
    return 0;
}

INT WINAPI WSAAddressToStringW(LPSOCKADDR sa, DWORD salen, LPWSAPROTOCOL_INFOW info, LPWSTR out, LPDWORD outlen)
{
    char tmp[32];
    DWORD n = sizeof tmp;
    if (WSAAddressToStringA(sa, salen, NULL, tmp, &n))
        return SOCKET_ERROR;
    if (!out || *outlen < n) {
        *outlen = n;
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    for (DWORD i = 0; i < n; i++)
        out[i] = (WCHAR)(u8)tmp[i];
    *outlen = n;
    return 0;
}

INT WINAPI WSAStringToAddressA(LPSTR str, INT family, LPWSAPROTOCOL_INFOA info, LPSOCKADDR sa, LPINT salen)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    if (!str || !sa || !salen) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    if (family != AF_INET) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    if (*salen < (int)sizeof(struct sockaddr_in)) {
        *salen = sizeof(struct sockaddr_in);
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    char tmp[64];
    ws_strcpyn(tmp, str, sizeof tmp);
    u32 port = 0;
    for (char *c = tmp; *c; c++)
        if (*c == ':') {
            *c = 0;
            for (c++; ws_isdigit((u8)*c); c++)
                port = port * 10 + (u32)(*c - '0');
            if (*c || port > 65535) {
                ws_set_error(WSAEINVAL);
                return SOCKET_ERROR;
            }
            break;
        }
    u32 ip;
    if (!ws_parse_ipv4(tmp, &ip, false)) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    struct sockaddr_in *in = (struct sockaddr_in *)sa;
    memset(in, 0, sizeof *in);
    in->sin_family = AF_INET;
    in->sin_port = htons((u_short)port);
    in->sin_addr.s_addr = ip;
    *salen = sizeof *in;
    return 0;
}

INT WINAPI WSAStringToAddressW(LPWSTR str, INT family, LPWSAPROTOCOL_INFOW info, LPSOCKADDR sa, LPINT salen)
{
    char tmp[64];
    int i = 0;
    if (!str) {
        ws_set_error(WSAEFAULT);
        return SOCKET_ERROR;
    }
    for (; str[i] && i < 63; i++)
        tmp[i] = (char)str[i];
    tmp[i] = 0;
    return WSAStringToAddressA(tmp, family, NULL, sa, salen);
}

/* ------------------------------------------------------------------ inet_pton / inet_ntop */
INT WINAPI inet_pton(INT family, PCSTR src, PVOID dst)
{
    if (family != AF_INET) {
        ws_set_error(WSAEAFNOSUPPORT);
        return -1;
    }
    if (!src || !dst) {
        ws_set_error(WSAEFAULT);
        return -1;
    }
    u32 ip;
    if (!ws_parse_ipv4(src, &ip, true))
        return 0;
    memcpy(dst, &ip, 4);
    return 1;
}

PCSTR WINAPI inet_ntop(INT family, const VOID *src, PSTR dst, size_t size)
{
    if (family != AF_INET) {
        ws_set_error(WSAEAFNOSUPPORT);
        return NULL;
    }
    if (!src || !dst) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    char tmp[16];
    u32 ip;
    memcpy(&ip, src, 4);
    ws_format_ipv4(ip, tmp);
    if (size < (size_t)ws_strlen(tmp) + 1) {
        ws_set_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    ws_strcpyn(dst, tmp, (int)size);
    return dst;
}

/* ------------------------------------------------------------------ getaddrinfo */
static struct addrinfo *new_ai(u32 ip, u16 port, int type, int proto, int flags)
{
    struct addrinfo *ai = ws_alloc(sizeof *ai + sizeof(struct sockaddr_in));
    if (!ai)
        return NULL;
    struct sockaddr_in *sa = (struct sockaddr_in *)(ai + 1);
    sa->sin_family = AF_INET;
    sa->sin_port = htons(port);
    sa->sin_addr.s_addr = ip;
    ai->ai_flags = flags;
    ai->ai_family = AF_INET;
    ai->ai_socktype = type;
    ai->ai_protocol = proto ? proto : type == SOCK_STREAM ? IPPROTO_TCP : type == SOCK_DGRAM ? IPPROTO_UDP : 0;
    ai->ai_addrlen = sizeof *sa;
    ai->ai_addr = (struct sockaddr *)sa;
    return ai;
}

void WINAPI freeaddrinfo(LPADDRINFO ai)
{
    while (ai) {
        struct addrinfo *next = ai->ai_next;
        ws_free(ai->ai_canonname);
        ws_free(ai);
        ai = next;
    }
}

static int parse_port(const char *s, u32 *out)
{
    u32 v = 0;
    if (!*s)
        return 0;
    for (; *s; s++) {
        if (!ws_isdigit((u8)*s))
            return 0;
        v = v * 10 + (u32)(*s - '0');
        if (v > 65535)
            return 0;
    }
    *out = v;
    return 1;
}

int WINAPI getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    if (ws_started <= 0) {
        ws_set_error(WSANOTINITIALISED);
        return WSANOTINITIALISED;
    }
    if (!res) {
        ws_set_error(WSA_INVALID_PARAMETER);
        return WSA_INVALID_PARAMETER;
    }
    *res = NULL;
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int type = hints ? hints->ai_socktype : 0;
    int proto = hints ? hints->ai_protocol : 0;
    int flags = hints ? hints->ai_flags : 0;
    int err = 0;
    if (!node && !service)
        err = EAI_NONAME;
    else if (family != AF_UNSPEC && family != AF_INET)
        err = EAI_FAMILY;
    else if (type && type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_RAW)
        err = EAI_SOCKTYPE;
    else if ((flags & AI_CANONNAME) && !node)
        err = EAI_BADFLAGS;
    if (err) {
        ws_set_error(err);
        return err;
    }
    u32 port = 0;
    if (service && *service && !parse_port(service, &port)) {
        if (flags & AI_NUMERICSERV) {
            ws_set_error(EAI_NONAME);
            return EAI_NONAME;
        }
        const char *p = type == SOCK_DGRAM ? "udp" : type == SOCK_STREAM ? "tcp" : NULL;
        const struct ws_service *sv = ws_find_service(service, 0, p);
        if (!sv) {
            ws_set_error(EAI_SERVICE);
            return EAI_SERVICE;
        }
        port = sv->port;
    }
    u32 addrs[8];
    int n = 0;
    char canon[256] = "";
    if (!node) {
        addrs[0] = (flags & AI_PASSIVE) ? INADDR_ANY : htonl(INADDR_LOOPBACK);
        n = 1;
    } else if (ws_parse_ipv4(node, &addrs[0], false)) {
        n = 1;
    } else if (flags & AI_NUMERICHOST) {
        err = EAI_NONAME;
    } else {
        n = ws_resolve(node, addrs, 8, canon);
        if (n < 0) {
            int e = -n;
            err = e == WSAHOST_NOT_FOUND ? EAI_NONAME : e == WSATRY_AGAIN ? EAI_AGAIN : e == WSANO_DATA ? EAI_NODATA
                                                                                                          : EAI_FAIL;
        } else if (!n) {
            err = EAI_NODATA;
        }
    }
    if (err) {
        ws_set_error(err);
        return err;
    }
    static const int both[] = { SOCK_STREAM, SOCK_DGRAM };
    const int *types = type ? &type : both;
    int ntypes = type ? 1 : 2;
    struct addrinfo *head = NULL, **tail = &head;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < ntypes; k++) {
            struct addrinfo *ai = new_ai(addrs[i], (u16)port, types[k], proto, flags);
            if (!ai) {
                freeaddrinfo(head);
                ws_set_error(EAI_MEMORY);
                return EAI_MEMORY;
            }
            *tail = ai;
            tail = &ai->ai_next;
        }
    if ((flags & AI_CANONNAME) && head) {
        const char *cn = canon[0] ? canon : node;
        head->ai_canonname = ws_alloc(ws_strlen(cn) + 1);
        if (head->ai_canonname)
            ws_strcpyn(head->ai_canonname, cn, ws_strlen(cn) + 1);
    }
    *res = head;
    ws_set_error(0);
    return 0;
}

int WINAPI getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen, char *serv,
                       DWORD servlen, int flags)
{
    if (ws_started <= 0) {
        ws_set_error(WSANOTINITIALISED);
        return WSANOTINITIALISED;
    }
    if (!sa || salen < (int)sizeof(struct sockaddr_in)) {
        ws_set_error(EAI_FAIL);
        return EAI_FAIL;
    }
    if (sa->sa_family != AF_INET) {
        ws_set_error(EAI_FAMILY);
        return EAI_FAMILY;
    }
    if ((!host || !hostlen) && (!serv || !servlen)) {
        ws_set_error(EAI_NONAME);
        return EAI_NONAME;
    }
    const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
    if (host && hostlen) {
        char name[256];
        bool have = false;
        if (!(flags & NI_NUMERICHOST)) {
            u32 r = SYSCALL(SYS_RESOLVE_ADDR, in->sin_addr.s_addr, U(name), sizeof name);
            have = !ws_failed(r);
        }
        if (!have) {
            if (flags & NI_NAMEREQD) {
                ws_set_error(EAI_NONAME);
                return EAI_NONAME;
            }
            ws_format_ipv4(in->sin_addr.s_addr, name);
        } else if (flags & NI_NOFQDN) {
            for (char *c = name; *c; c++)
                if (*c == '.') {
                    *c = 0;
                    break;
                }
        }
        if ((DWORD)ws_strlen(name) + 1 > hostlen) {
            ws_set_error(WSAEFAULT);
            return WSAEFAULT;
        }
        ws_strcpyn(host, name, (int)hostlen);
    }
    if (serv && servlen) {
        char tmp[32];
        const struct ws_service *sv = NULL;
        if (!(flags & NI_NUMERICSERV))
            sv = ws_find_service(NULL, ntohs(in->sin_port), (flags & NI_DGRAM) ? "udp" : "tcp");
        if (sv)
            ws_strcpyn(tmp, sv->name, sizeof tmp);
        else
            rtl_snprintf(tmp, sizeof tmp, "%u", ntohs(in->sin_port));
        if ((DWORD)ws_strlen(tmp) + 1 > servlen) {
            ws_set_error(WSAEFAULT);
            return WSAEFAULT;
        }
        ws_strcpyn(serv, tmp, (int)servlen);
    }
    ws_set_error(0);
    return 0;
}

/* ------------------------------------------------------------------ WSOCK32 extensions */
int PASCAL WSARecvEx(SOCKET s, char *buf, int len, int *flags)
{
    int r = recv(s, buf, len, flags ? *flags : 0);
    if (flags)
        *flags = 0;
    if (r == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE) {
        if (flags)
            *flags = MSG_PARTIAL;   /* a datagram larger than the buffer: the rest is gone */
        return len;
    }
    return r;
}

void WINAPI s_perror(const char *msg)
{
    char buf[160];
    rtl_snprintf(buf, sizeof buf, "%s: Winsock error %d", msg ? msg : "error", WSAGetLastError());
    OutputDebugStringA(buf);
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD put;
    if (h && h != INVALID_HANDLE_VALUE) {
        WriteFile(h, buf, (DWORD)ws_strlen(buf), &put, NULL);
        WriteFile(h, "\r\n", 2, &put, NULL);
    }
}

u_long WINAPI inet_network(const char *cp)
{
    u32 a;
    if (!cp || !ws_parse_ipv4(cp, &a, false))
        return INADDR_NONE;
    return ntohl(a);
}

struct netent *WINAPI getnetbyname(const char *name)
{
    ws_set_error(WSANO_DATA);
    return NULL;
}

BOOL PASCAL TransmitFile(SOCKET s, HANDLE file, DWORD total, DWORD per_send, LPOVERLAPPED ov,
                         LPTRANSMIT_FILE_BUFFERS bufs, DWORD flags)
{
    if (bufs && bufs->Head && bufs->HeadLength && send(s, bufs->Head, (int)bufs->HeadLength, 0) == SOCKET_ERROR)
        return FALSE;
    DWORD chunk = per_send ? MIN(per_send, 16384u) : 4096;
    char *tmp = ws_alloc(chunk);
    if (!tmp) {
        ws_set_error(WSAENOBUFS);
        return FALSE;
    }
    DWORD sent = 0;
    BOOL ok = TRUE;
    while (!total || sent < total) {
        DWORD want = total ? MIN(chunk, total - sent) : chunk, got = 0;
        if (!ReadFile(file, tmp, want, &got, NULL) || !got)
            break;
        if (send(s, tmp, (int)got, 0) == SOCKET_ERROR) {
            ok = FALSE;
            break;
        }
        sent += got;
    }
    ws_free(tmp);
    if (ok && bufs && bufs->Tail && bufs->TailLength && send(s, bufs->Tail, (int)bufs->TailLength, 0) == SOCKET_ERROR)
        ok = FALSE;
    if (ok && (flags & TF_DISCONNECT))
        shutdown(s, SD_SEND);
    if (ov) {
        ov->Internal = 0;
        ov->InternalHigh = sent;
        if (ov->hEvent)
            SetEvent(ov->hEvent);
    }
    return ok;
}
