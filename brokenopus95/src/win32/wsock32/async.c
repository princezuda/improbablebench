/* Window-message notifications: WSAAsyncSelect and the WSAAsyncGetXByY
 * lookups. This DLL does not import USER32; PostMessageA is looked up the
 * first time it is needed, and without it these calls fail with
 * WSASYSNOTREADY instead of posting into the void.
 *
 * WSAAsyncSelect rides on the kernel's event selection: every registered
 * socket signals one auto-reset event, and a helper thread collects the
 * recorded network events (SYS_SOCK_ENUM_EVENTS) and posts one message per
 * event, in the order FD_CONNECT, FD_ACCEPT, FD_READ, FD_OOB, FD_WRITE,
 * FD_CLOSE. Each lookup runs on its own short-lived thread and posts its
 * completion with the task handle it returned. */
#include "ws.h"

typedef BOOL(WINAPI *post_fn_t)(HWND, UINT, WPARAM, LPARAM);
static post_fn_t post_fn;
static volatile LONG post_state;        /* 0 not tried, 1 found, 2 unavailable */
static CRITICAL_SECTION lock;
static volatile LONG lock_ready;

static void init_lock(void)
{
    if (InterlockedCompareExchange((LONG *)&lock_ready, 1, 0) == 0) {
        InitializeCriticalSection(&lock);
        lock_ready = 2;
    }
    while (lock_ready != 2)
        Sleep(0);
}

static post_fn_t poster(void)
{
    if (post_state == 0) {
        HMODULE u = LoadLibraryA("USER32.DLL");
        post_fn = u ? (post_fn_t)GetProcAddress(u, "PostMessageA") : NULL;
        post_state = post_fn ? 1 : 2;
        if (!post_fn)
            inf_log("WSOCK32: PostMessageA is not available, asynchronous notifications disabled");
    }
    return post_fn;
}

/* ------------------------------------------------------------------ WSAAsyncSelect */
struct areg {
    SOCKET s;
    HWND hwnd;
    UINT msg;
    LONG mask;
};

static struct areg *regs;
static int nregs, capregs;
static HANDLE notify_event;
static HANDLE helper;
static volatile LONG stopping;

static DWORD WINAPI helper_main(LPVOID arg)
{
    static const int order[] = { FD_CONNECT_BIT, FD_ACCEPT_BIT, FD_READ_BIT, FD_OOB_BIT, FD_WRITE_BIT, FD_CLOSE_BIT };
    struct areg snap[64];
    while (!stopping) {
        WaitForSingleObject(notify_event, 500);
        int start = 0;
        for (;;) {
            /* take a snapshot in chunks so posting happens without the lock */
            EnterCriticalSection(&lock);
            int n = 0;
            for (int i = start; i < nregs && n < 64; i++)
                snap[n++] = regs[i];
            int more = start + n < nregs;
            LeaveCriticalSection(&lock);
            for (int i = 0; i < n; i++) {
                struct inf_netevents ne;
                u32 r = SYSCALL(SYS_SOCK_ENUM_EVENTS, snap[i].s, 0, U(&ne));
                if (ws_failed(r) || !ne.events)
                    continue;
                for (int k = 0; k < 6; k++) {
                    int bit = order[k];
                    if (ne.events & (1u << bit) & (u32)snap[i].mask)
                        post_fn(snap[i].hwnd, snap[i].msg, (WPARAM)snap[i].s,
                                WSAMAKESELECTREPLY(1u << bit, ne.errors[bit]));
                }
            }
            if (!more)
                break;
            start += n;
        }
    }
    return 0;
}

static bool start_helper(void)
{
    if (helper)
        return true;
    notify_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!notify_event)
        return false;
    helper = CreateThread(NULL, 0, helper_main, NULL, 0, NULL);
    return helper != NULL;
}

static void forget_locked(SOCKET s)
{
    for (int i = 0; i < nregs; i++)
        if (regs[i].s == s) {
            regs[i] = regs[--nregs];
            return;
        }
}

void ws_async_forget(SOCKET s)
{
    if (!lock_ready)
        return;
    init_lock();
    EnterCriticalSection(&lock);
    forget_locked(s);
    LeaveCriticalSection(&lock);
}

void ws_async_shutdown(void) { stopping = 1; }

int WINAPI WSAAsyncSelect(SOCKET s, HWND hWnd, u_int wMsg, __LONG32 lEvent)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    init_lock();
    if (!lEvent) {
        u32 r = SYSCALL(SYS_SOCK_EVENTSELECT, s, 0, 0);
        ws_async_forget(s);
        return ws_failed(r) ? ws_fail(r) : 0;
    }
    if (!hWnd) {
        ws_set_error(WSAEINVAL);
        return SOCKET_ERROR;
    }
    if (!poster()) {
        ws_set_error(WSASYSNOTREADY);
        return SOCKET_ERROR;
    }
    EnterCriticalSection(&lock);
    bool ok = start_helper();
    LeaveCriticalSection(&lock);
    if (!ok) {
        ws_set_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    u32 r = SYSCALL(SYS_SOCK_EVENTSELECT, s, U(notify_event), (u32)lEvent);
    if (ws_failed(r))
        return ws_fail(r);
    EnterCriticalSection(&lock);
    forget_locked(s);
    if (nregs == capregs) {
        int nc = capregs ? capregs * 2 : 16;
        struct areg *n = ws_alloc(nc * sizeof *n);
        if (n) {
            if (regs)
                memcpy(n, regs, nregs * sizeof *n);
            ws_free(regs);
            regs = n;
            capregs = nc;
        }
    }
    if (nregs < capregs) {
        regs[nregs].s = s;
        regs[nregs].hwnd = hWnd;
        regs[nregs].msg = wMsg;
        regs[nregs].mask = lEvent;
        nregs++;
    }
    LeaveCriticalSection(&lock);
    SetEvent(notify_event);
    return 0;
}

/* ------------------------------------------------------------------ asynchronous lookups */
enum { T_HOST_NAME, T_HOST_ADDR, T_SERV_NAME, T_SERV_PORT, T_PROTO_NAME, T_PROTO_NUMBER };

struct task {
    struct task *next;
    u32 id;
    int kind;
    HWND hwnd;
    UINT msg;
    char *buf;
    int buflen;
    char name[256];
    char proto[16];
    int number;
    u32 addr;
    volatile LONG cancelled;
};

static struct task *tasks;
static u32 next_task = 0x100;

static void task_done(struct task *t)
{
    EnterCriticalSection(&lock);
    for (struct task **pp = &tasks; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    LeaveCriticalSection(&lock);
    ws_free(t);
}

static DWORD WINAPI task_main(LPVOID arg)
{
    struct task *t = arg;
    int err = 0, size = 0;
    const struct ws_service *sv;
    const struct ws_protocol *pr;
    switch (t->kind) {
    case T_HOST_NAME: {
        u32 addrs[8];
        char canon[256];
        int n;
        if (ws_parse_ipv4(t->name, &addrs[0], false)) {
            n = 1;
            canon[0] = 0;
        } else {
            n = ws_resolve(t->name, addrs, 8, canon);
        }
        if (n <= 0) {
            err = n < 0 ? -n : WSANO_DATA;
        } else {
            bool renamed = canon[0] && ws_stricmp(canon, t->name);
            size = ws_pack_hostent(t->buf, t->buflen, renamed ? canon : t->name, renamed ? t->name : NULL, addrs, n);
        }
        break;
    }
    case T_HOST_ADDR: {
        char name[256];
        u32 r = SYSCALL(SYS_RESOLVE_ADDR, t->addr, U(name), sizeof name);
        if (ws_failed(r))
            err = -(int)r;
        else
            size = ws_pack_hostent(t->buf, t->buflen, name, NULL, &t->addr, 1);
        break;
    }
    case T_SERV_NAME:
    case T_SERV_PORT:
        sv = t->kind == T_SERV_NAME ? ws_find_service(t->name, 0, t->proto)
                                    : ws_find_service(NULL, ntohs((u_short)t->number), t->proto);
        if (!sv)
            err = WSANO_DATA;
        else
            size = ws_pack_servent(t->buf, t->buflen, sv);
        break;
    case T_PROTO_NAME:
    case T_PROTO_NUMBER:
        pr = t->kind == T_PROTO_NAME ? ws_find_protocol(t->name, 0) : ws_find_protocol(NULL, t->number);
        if (!pr)
            err = WSANO_DATA;
        else
            size = ws_pack_protoent(t->buf, t->buflen, pr);
        break;
    }
    if (size < 0) {
        err = WSAENOBUFS;
        size = -size;       /* the reply carries the size that would have fitted */
    }
    if (!t->cancelled)
        post_fn(t->hwnd, t->msg, (WPARAM)t->id, WSAMAKEASYNCREPLY(size, err));
    task_done(t);
    return 0;
}

static HANDLE start_task(struct task *t)
{
    if (!poster()) {
        ws_free(t);
        ws_set_error(WSASYSNOTREADY);
        return NULL;
    }
    init_lock();
    EnterCriticalSection(&lock);
    t->id = next_task++;
    t->next = tasks;
    tasks = t;
    LeaveCriticalSection(&lock);
    u32 id = t->id;
    HANDLE th = CreateThread(NULL, 0, task_main, t, 0, NULL);
    if (!th) {
        task_done(t);
        ws_set_error(WSAENOBUFS);
        return NULL;
    }
    CloseHandle(th);
    return (HANDLE)id;
}

static struct task *new_task(int kind, HWND hwnd, UINT msg, char *buf, int buflen)
{
    struct task *t = ws_alloc(sizeof *t);
    if (!t) {
        ws_set_error(WSAENOBUFS);
        return NULL;
    }
    t->kind = kind;
    t->hwnd = hwnd;
    t->msg = msg;
    t->buf = buf;
    t->buflen = buflen;
    return t;
}

HANDLE WINAPI WSAAsyncGetHostByName(HWND hWnd, u_int wMsg, const char *name, char *buf, int buflen)
{
    WS_NEED_STARTUP(NULL);
    if (!name) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    struct task *t = new_task(T_HOST_NAME, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    ws_strcpyn(t->name, name, sizeof t->name);
    return start_task(t);
}

HANDLE WINAPI WSAAsyncGetHostByAddr(HWND hWnd, u_int wMsg, const char *addr, int len, int type, char *buf,
                                    int buflen)
{
    WS_NEED_STARTUP(NULL);
    if (type != AF_INET) {
        ws_set_error(WSAEAFNOSUPPORT);
        return NULL;
    }
    if (!addr || len < 4) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    struct task *t = new_task(T_HOST_ADDR, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    memcpy(&t->addr, addr, 4);
    return start_task(t);
}

HANDLE WINAPI WSAAsyncGetServByName(HWND hWnd, u_int wMsg, const char *name, const char *proto, char *buf,
                                    int buflen)
{
    WS_NEED_STARTUP(NULL);
    if (!name) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    struct task *t = new_task(T_SERV_NAME, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    ws_strcpyn(t->name, name, sizeof t->name);
    if (proto)
        ws_strcpyn(t->proto, proto, sizeof t->proto);
    return start_task(t);
}

HANDLE WINAPI WSAAsyncGetServByPort(HWND hWnd, u_int wMsg, int port, const char *proto, char *buf, int buflen)
{
    WS_NEED_STARTUP(NULL);
    struct task *t = new_task(T_SERV_PORT, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    t->number = port;
    if (proto)
        ws_strcpyn(t->proto, proto, sizeof t->proto);
    return start_task(t);
}

HANDLE WINAPI WSAAsyncGetProtoByName(HWND hWnd, u_int wMsg, const char *name, char *buf, int buflen)
{
    WS_NEED_STARTUP(NULL);
    if (!name) {
        ws_set_error(WSAEFAULT);
        return NULL;
    }
    struct task *t = new_task(T_PROTO_NAME, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    ws_strcpyn(t->name, name, sizeof t->name);
    return start_task(t);
}

HANDLE WINAPI WSAAsyncGetProtoByNumber(HWND hWnd, u_int wMsg, int number, char *buf, int buflen)
{
    WS_NEED_STARTUP(NULL);
    struct task *t = new_task(T_PROTO_NUMBER, hWnd, wMsg, buf, buflen);
    if (!t)
        return NULL;
    t->number = number;
    return start_task(t);
}

int WINAPI WSACancelAsyncRequest(HANDLE hAsyncTaskHandle)
{
    WS_NEED_STARTUP(SOCKET_ERROR);
    init_lock();
    u32 id = (u32)hAsyncTaskHandle;
    int result = SOCKET_ERROR;
    EnterCriticalSection(&lock);
    for (struct task *t = tasks; t; t = t->next)
        if (t->id == id) {
            t->cancelled = 1;
            result = 0;
            break;
        }
    LeaveCriticalSection(&lock);
    if (result)
        ws_set_error(WSAEINVAL);    /* unknown, or already completed */
    return result;
}
