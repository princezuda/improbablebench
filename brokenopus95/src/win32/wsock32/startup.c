/* WSAStartup / WSACleanup, errors, the Winsock 1.1 blocking-hook calls,
 * per-thread database buffers and the list of sockets this process opened. */
#include "ws.h"

volatile LONG ws_started;
WORD ws_version = MAKEWORD(2, 2);
static DWORD tls_index = TLS_OUT_OF_INDEXES;
static CRITICAL_SECTION track_lock;
static SOCKET *tracked;
static int ntracked, captracked;
static FARPROC blocking_hook;
static volatile LONG init_state;       /* 0 not yet, 1 in progress, 2 done */

/* normally DllMain does this; it is also run on first use, because a DLL
 * reached only through forwarders may never have its DllMain called */
static void ws_init(void)
{
    if (init_state == 2)
        return;
    if (InterlockedCompareExchange((LONG *)&init_state, 1, 0) == 0) {
        tls_index = TlsAlloc();
        InitializeCriticalSection(&track_lock);
        init_state = 2;
        return;
    }
    while (init_state != 2)
        Sleep(0);
}

void *ws_alloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
void ws_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

struct ws_thread *ws_tls(void)
{
    ws_init();
    if (tls_index == TLS_OUT_OF_INDEXES)
        return NULL;
    struct ws_thread *t = TlsGetValue(tls_index);
    if (!t) {
        t = ws_alloc(sizeof *t);
        TlsSetValue(tls_index, t);
    }
    return t;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        ws_init();
    } else if (reason == DLL_THREAD_DETACH) {
        if (tls_index != TLS_OUT_OF_INDEXES) {
            ws_free(TlsGetValue(tls_index));
            TlsSetValue(tls_index, NULL);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        ws_async_shutdown();
    }
    return TRUE;
}

/* ------------------------------------------------------------------ startup */
int WINAPI WSAStartup(WORD wVersionRequested, LPWSADATA data)
{
    if (!data)
        return WSAEFAULT;
    BYTE major = LOBYTE(wVersionRequested), minor = HIBYTE(wVersionRequested);
    WORD ver;
    if (major > 2 || (major == 2 && minor > 2))
        ver = MAKEWORD(2, 2);
    else
        ver = wVersionRequested;
    memset(data, 0, sizeof *data);
    data->wVersion = ver;
    data->wHighVersion = MAKEWORD(2, 2);
    ws_strcpyn(data->szDescription, "Infinity 95 Sockets 2.2 (TCP/IP)", sizeof data->szDescription);
    ws_strcpyn(data->szSystemStatus, "Running", sizeof data->szSystemStatus);
    data->iMaxSockets = 256;
    data->iMaxUdpDg = 65467;
    if (major < 1 || (major == 1 && minor < 1))
        return WSAVERNOTSUPPORTED;
    ws_init();
    ws_version = ver;
    InterlockedIncrement((LONG *)&ws_started);
    return 0;
}

int WINAPI WSACleanup(void)
{
    if (ws_started <= 0) {
        ws_set_error(WSANOTINITIALISED);
        return SOCKET_ERROR;
    }
    if (InterlockedDecrement((LONG *)&ws_started) == 0)
        ws_close_all();
    return 0;
}

int WINAPI WSAGetLastError(void) { return (int)TEB_FIELD(TEB_WSAERR); }
void WINAPI WSASetLastError(int e) { ws_set_error(e); }

/* Winsock 1.1 blocking hooks: calls here block in the kernel, so the hook
 * is remembered and handed back but never called */
FARPROC WINAPI WSASetBlockingHook(FARPROC hook)
{
    WS_NEED_STARTUP(NULL);
    if (LOBYTE(ws_version) >= 2) {      /* gone in Winsock 2 */
        ws_set_error(WSAEOPNOTSUPP);
        return NULL;
    }
    FARPROC old = blocking_hook;
    blocking_hook = hook;
    return old;
}

int WINAPI WSAUnhookBlockingHook(void)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    blocking_hook = NULL;
    return 0;
}

BOOL WINAPI WSAIsBlocking(void) { return FALSE; }

int WINAPI WSACancelBlockingCall(void)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    ws_set_error(WSAEINVAL);    /* no blocking call is in progress on this thread */
    return SOCKET_ERROR;
}

int WINAPI WEP(int reason) { return 1; }

/* ------------------------------------------------------------------ socket tracking */
void ws_track(SOCKET s)
{
    ws_init();
    EnterCriticalSection(&track_lock);
    if (ntracked == captracked) {
        int nc = captracked ? captracked * 2 : 32;
        SOCKET *n = ws_alloc(nc * sizeof *n);
        if (n) {
            if (tracked)
                memcpy(n, tracked, ntracked * sizeof *n);
            ws_free(tracked);
            tracked = n;
            captracked = nc;
        }
    }
    if (ntracked < captracked)
        tracked[ntracked++] = s;
    LeaveCriticalSection(&track_lock);
}

void ws_untrack(SOCKET s)
{
    ws_init();
    EnterCriticalSection(&track_lock);
    for (int i = 0; i < ntracked; i++)
        if (tracked[i] == s) {
            tracked[i] = tracked[--ntracked];
            break;
        }
    LeaveCriticalSection(&track_lock);
}

void ws_close_all(void)
{
    ws_init();
    EnterCriticalSection(&track_lock);
    SOCKET *list = tracked;
    int n = ntracked;
    tracked = NULL;
    ntracked = captracked = 0;
    LeaveCriticalSection(&track_lock);
    for (int i = 0; i < n; i++) {
        ws_async_forget(list[i]);
        SYSCALL(SYS_SOCK_CLOSE, list[i]);
    }
    ws_free(list);
}
