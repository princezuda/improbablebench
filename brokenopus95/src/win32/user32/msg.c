/* Message queues. Every thread that touches USER gets a queue in shared
 * memory; a futex word in it is what the thread sleeps on. Posting appends
 * and wakes; sending to another thread queues a SENT record and waits,
 * serving its own incoming sends while it waits so that two threads sending
 * to each other never deadlock. Pointers carried by system messages are
 * copied into shared memory when the receiver is another process. */
#include "user.h"

QUEUE *queues;
QUEUE *fg_queue;
QUEUE *sys_queue;
HWND shell_hwnd, taskbar_hwnd;

void input_queue_key_state(QUEUE *q, const MSG *m);
BOOL user_timerproc_valid(DWORD tid, TIMERPROC p);

/* ------------------------------------------------------------------ queues */
QUEUE *queue_current(void)
{
    QUEUE *q = (QUEUE *)TEB_FIELD(TEB_USERQ);
    if (q)
        return q;
    LOCK();
    q = InfSharedZalloc(sizeof *q);
    if (q) {
        q->tid = GetCurrentThreadId();
        q->pid = GetCurrentProcessId();
        q->last_get = GetTickCount();
        q->cursor_count = 0;
        q->caret.blink = 530;
        for (int i = 0; i < 256; i++)
            q->keys[i] = async_keys[i] & 0x80;
        q->next = queues;
        queues = q;
        TEB_FIELD(TEB_USERQ) = (u32)q;
    }
    UNLOCK();
    return q;
}

QUEUE *queue_for_thread(DWORD tid)
{
    for (QUEUE *q = queues; q; q = q->next)
        if (q->tid == tid && !q->dead)
            return q;
    return NULL;
}

void queue_wake(QUEUE *q)
{
    if (!q)
        return;
    __sync_add_and_fetch(&q->wake, 1);
    SYSCALL(SYS_WAKE_ADDRESS, (u32)&q->wake, 0x7FFFFFFF);
}

static void set_bits(QUEUE *q, DWORD bits)
{
    q->wake_bits |= bits;
    q->changed_bits |= bits;
}

void queue_post(QUEUE *q, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!q || q->dead)
        return;
    QMSG *m = InfSharedAlloc(sizeof *m);
    if (!m)
        return;
    m->next = NULL;
    m->m.hwnd = hwnd;
    m->m.message = msg;
    m->m.wParam = wp;
    m->m.lParam = lp;
    m->m.time = GetTickCount();
    m->m.pt.x = cursor_x;
    m->m.pt.y = cursor_y;
    m->extra = 0;
    if (q->posted_tail)
        q->posted_tail->next = m;
    else
        q->posted = m;
    q->posted_tail = m;
    set_bits(q, QS_POSTMESSAGE);
    queue_wake(q);
}

static void queue_post_front(QUEUE *q, const MSG *src)
{
    QMSG *m = InfSharedAlloc(sizeof *m);
    if (!m)
        return;
    m->m = *src;
    m->extra = 0;
    m->next = q->posted;
    q->posted = m;
    if (!q->posted_tail)
        q->posted_tail = m;
    set_bits(q, QS_POSTMESSAGE);
}

void queue_post_input(QUEUE *q, const MSG *src, LPARAM extra, BOOL coalesce)
{
    if (!q || q->dead)
        return;
    if (coalesce && q->input_tail && q->input_tail->m.message == src->message && src->message == WM_INF_RAWMOUSE &&
        q->input_tail->m.wParam == WM_MOUSEMOVE && src->wParam == WM_MOUSEMOVE && q->input_tail->m.hwnd == src->hwnd) {
        q->input_tail->m.pt = src->pt;
        q->input_tail->m.time = src->time;
        queue_wake(q);
        return;
    }
    /* never let a stalled thread swallow memory: drop the oldest moves */
    int count = 0;
    for (QMSG *m = q->input; m; m = m->next)
        count++;
    if (count > 400) {
        QMSG *old = q->input;
        q->input = old->next;
        if (!q->input)
            q->input_tail = NULL;
        InfSharedFree(old);
    }
    QMSG *m = InfSharedAlloc(sizeof *m);
    if (!m)
        return;
    m->next = NULL;
    m->m = *src;
    m->extra = extra;
    if (q->input_tail)
        q->input_tail->next = m;
    else
        q->input = m;
    q->input_tail = m;
    if (src->message == WM_INF_RAWKEY)
        set_bits(q, QS_KEY);
    else if (src->message == WM_INF_RAWMOUSE)
        set_bits(q, src->wParam == WM_MOUSEMOVE ? QS_MOUSEMOVE : QS_MOUSEBUTTON);
    else
        set_bits(q, QS_POSTMESSAGE);
    queue_wake(q);
}

static void smsg_finish(SMSG *s, LRESULT r);

void queue_destroy(QUEUE *q)
{
    q->dead = TRUE;
    QUEUE **pp = &queues;
    while (*pp && *pp != q)
        pp = &(*pp)->next;
    if (*pp)
        *pp = q->next;
    for (QMSG *m = q->posted, *n; m; m = n) {
        n = m->next;
        InfSharedFree(m);
    }
    for (QMSG *m = q->input, *n; m; m = n) {
        n = m->next;
        InfSharedFree(m);
    }
    q->posted = q->input = NULL;
    /* senders waiting on us get 0 */
    while (q->sent) {
        SMSG *s = q->sent;
        q->sent = s->next;
        s->flags |= SMF_ABORTED;
        smsg_finish(s, 0);
    }
    while (q->receiving) {
        SMSG *s = q->receiving;
        q->receiving = s->outer;
        if (s->from != q) {
            s->flags |= SMF_ABORTED;
            smsg_finish(s, 0);
        }
    }
    /* replies we would have delivered */
    while (q->replies) {
        SMSG *s = q->replies;
        q->replies = s->next;
        InfSharedFree(s);
    }
    /* senders of messages we queued elsewhere: detach */
    for (QUEUE *o = queues; o; o = o->next)
        for (SMSG *s = o->sent; s; s = s->next)
            if (s->from == q)
                s->from = NULL;
    if (fg_queue == q)
        fg_queue = NULL;
    if (sys_queue == q)
        sys_queue = NULL;
    InfSharedFree(q);
}

BOOL user_is_hung(QUEUE *q)
{
    if (!q || q->dead)
        return TRUE;
    if (q->in_get)
        return FALSE;
    return GetTickCount() - q->last_get > 5000;
}

BOOL WINAPI IsHungAppWindow(HWND h)
{
    LOCK();
    WND *w = wnd_get(h);
    BOOL r = w && w->q && user_is_hung(w->q);
    UNLOCK();
    return r;
}

/* the system thread checks for threads that died without cleaning up */
static BOOL pid_alive(DWORD pid)
{
    u32 ph = SYSCALL(SYS_OPEN_PROCESS, pid);
    BOOL alive = FALSE;
    if (!SYSERR(ph) && ph) {
        u32 code = 0;
        SYSCALL(SYS_GET_EXIT_CODE, ph, (u32)&code);
        alive = code == STILL_ACTIVE;
        SYSCALL(SYS_CLOSE_HANDLE, ph);
    }
    return alive;
}

/* everything process-wide a dead process held in USER and GDI */
static void process_gone_cleanup(DWORD pid)
{
    void class_process_cleanup(DWORD pid);
    void hooks_process_cleanup(DWORD pid);
    void icons_process_cleanup(DWORD pid);
    void clipboard_process_cleanup(DWORD pid);
    void menus_process_cleanup(DWORD pid);
    void input_system_process_gone(DWORD pid);
    void dce_process_cleanup(DWORD pid);
    LOCK();
    input_system_process_gone(pid);
    wnd_destroy_process_windows(pid);
    class_process_cleanup(pid);
    hooks_process_cleanup(pid);
    icons_process_cleanup(pid);
    clipboard_process_cleanup(pid);
    menus_process_cleanup(pid);
    dce_process_cleanup(pid);
    UNLOCK();
    InfGdiProcessCleanup(pid);
}

/* processes that died owning GDI objects or cached DCs but no message
 * queue (they only drew off screen, or were terminated before their first
 * message) are found by owner, not by queue */
static void reap_ownerless(void)
{
    int WINAPI InfGdiOwnerPids(DWORD *out, int max);
    int dce_owner_pids(DWORD *out, int max);
    DWORD pids[96];
    LOCK();
    int n = InfGdiOwnerPids(pids, 64);
    DWORD more[32];
    int m = dce_owner_pids(more, 32);
    UNLOCK();
    for (int i = 0; i < m && n < 96; i++) {
        int k;
        for (k = 0; k < n && pids[k] != more[i]; k++)
            ;
        if (k == n)
            pids[n++] = more[i];
    }
    DWORD me = GetCurrentProcessId();
    for (int i = 0; i < n; i++) {
        if (!pids[i] || pids[i] == me || pid_alive(pids[i]))
            continue;
        BOOL hasq = FALSE;
        LOCK();
        for (QUEUE *o = queues; o; o = o->next)
            if (o->pid == pids[i])
                hasq = TRUE;
        UNLOCK();
        if (hasq)
            continue;           /* its queues go through the path below first */
        user_log("USER: process %u died owning GDI objects; cleaning up", (unsigned)pids[i]);
        process_gone_cleanup(pids[i]);
    }
}

void queue_reap_dead(void)
{
    static DWORD last_sweep;
    if (GetTickCount() - last_sweep >= 2000) {
        last_sweep = GetTickCount();
        reap_ownerless();
    }
    DWORD dead[64];
    int n = 0;
    LOCK();
    for (QUEUE *q = queues; q && n < 64; q = q->next) {
        if (q->tid == GetCurrentThreadId())
            continue;
        u32 h = SYSCALL(SYS_OPEN_THREAD, q->tid);
        BOOL alive = FALSE;
        if (!SYSERR(h) && h) {
            u32 code = 0;
            SYSCALL(SYS_GET_EXIT_CODE, h, (u32)&code);
            alive = code == STILL_ACTIVE;
            SYSCALL(SYS_CLOSE_HANDLE, h);
        }
        if (!alive)
            dead[n++] = q->tid;
    }
    UNLOCK();
    for (int i = 0; i < n; i++) {
        QUEUE *q;
        DWORD pid = 0;
        user_log("USER: thread %u died without destroying its windows; cleaning up", dead[i]);
        wnd_destroy_thread_windows(dead[i]);
        LOCK();
        void dce_thread_cleanup(DWORD tid);
        dce_thread_cleanup(dead[i]);
        timer_kill_thread(dead[i]);
        q = queue_for_thread(dead[i]);
        if (q) {
            pid = q->pid;
            queue_destroy(q);
        }
        /* last thread of the process: process-wide state as well */
        BOOL others = FALSE;
        for (QUEUE *o = queues; o; o = o->next)
            if (o->pid == pid)
                others = TRUE;
        UNLOCK();
        if (pid && !others && !pid_alive(pid))
            process_gone_cleanup(pid);
    }
}

/* ------------------------------------------------------------------ calling window procedures */
static BOOL lb_has_strings(WND *w)
{
    DWORD s = w->style;
    return !(s & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) || (s & LBS_HASSTRINGS);
}
static BOOL cb_has_strings(WND *w)
{
    DWORD s = w->style;
    return !(s & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) || (s & CBS_HASSTRINGS);
}

enum { CV_NONE, CV_STR_LP, CV_GETTEXT, CV_CHAR, CV_CREATE, CV_LBGETTEXT, CV_CBGETTEXT, CV_GETLINE, CV_MDICREATE };

static int convert_kind(WND *w, UINT msg)
{
    switch (msg) {
    case WM_SETTEXT:
    case WM_WININICHANGE:
    case WM_DEVMODECHANGE:
    case EM_REPLACESEL:
        return CV_STR_LP;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        return CV_GETTEXT;
    case WM_CHAR:
    case WM_DEADCHAR:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
    case WM_MENUCHAR:
        return CV_CHAR;
    case WM_CREATE:
    case WM_NCCREATE:
        return CV_CREATE;
    case WM_MDICREATE:
        return CV_MDICREATE;
    case EM_GETLINE:
        return CV_GETLINE;
    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
        return w && lb_has_strings(w) ? CV_STR_LP : CV_NONE;
    case LB_DIR:
    case CB_DIR:
        return CV_STR_LP;
    case LB_GETTEXT:
        return w && lb_has_strings(w) ? CV_LBGETTEXT : CV_NONE;
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
        return w && cb_has_strings(w) ? CV_STR_LP : CV_NONE;
    case CB_GETLBTEXT:
        return w && cb_has_strings(w) ? CV_CBGETTEXT : CV_NONE;
    }
    return CV_NONE;
}

typedef LRESULT(WINAPI *WPROC)(HWND, UINT, WPARAM, LPARAM);

/* call 'proc' (ANSI when !proc_unicode) with a message expressed in
 * 'caller_unicode' form, converting strings as needed */
static LRESULT call_converted(WNDPROC proc, BOOL proc_unicode, WND *w, HWND h, UINT msg, WPARAM wp, LPARAM lp,
                              BOOL caller_unicode)
{
    if (proc_unicode == caller_unicode)
        return ((WPROC)proc)(h, msg, wp, lp);
    int kind = convert_kind(w, msg);
    HANDLE heap = GetProcessHeap();
    switch (kind) {
    case CV_NONE:
        return ((WPROC)proc)(h, msg, wp, lp);
    case CV_STR_LP: {
        if (!lp || is_intresource((LPCSTR)lp))
            return ((WPROC)proc)(h, msg, wp, lp);
        LRESULT r;
        if (caller_unicode) {
            int n = lstrlenW((LPCWSTR)lp);
            char *a = HeapAlloc(heap, 0, n * 2 + 1);
            if (!a)
                return 0;
            user_w2a_buf((LPCWSTR)lp, n, a, n * 2 + 1);
            r = ((WPROC)proc)(h, msg, wp, (LPARAM)a);
            HeapFree(heap, 0, a);
        } else {
            int n = lstrlenA((LPCSTR)lp);
            WCHAR *u = HeapAlloc(heap, 0, (n + 1) * 2);
            if (!u)
                return 0;
            user_a2w((LPCSTR)lp, u, n + 1);
            r = ((WPROC)proc)(h, msg, wp, (LPARAM)u);
            HeapFree(heap, 0, u);
        }
        return r;
    }
    case CV_GETTEXT:
    case CV_GETLINE: {
        int n = (int)wp;
        if (kind == CV_GETLINE)
            n = lp ? *(WORD *)lp : 0;
        if (n <= 0 || !lp)
            return ((WPROC)proc)(h, msg, wp, lp);
        LRESULT r;
        if (caller_unicode) {
            char *a = HeapAlloc(heap, 0, n * 2 + 2);
            if (!a)
                return 0;
            if (kind == CV_GETLINE)
                *(WORD *)a = (WORD)(n * 2);
            r = ((WPROC)proc)(h, msg, kind == CV_GETLINE ? wp : (WPARAM)(n * 2), (LPARAM)a);
            if (r > n * 2)
                r = n * 2;
            a[r] = 0;
            int k = MultiByteToWideChar(CP_ACP, 0, a, (int)r, (LPWSTR)lp, n);
            if (kind == CV_GETTEXT) {
                if (k >= n)
                    k = n - 1;
                ((LPWSTR)lp)[k] = 0;
            }
            r = k;
            HeapFree(heap, 0, a);
        } else {
            WCHAR *u = HeapAlloc(heap, 0, (n + 1) * 2);
            if (!u)
                return 0;
            if (kind == CV_GETLINE)
                *(WORD *)u = (WORD)n;
            r = ((WPROC)proc)(h, msg, wp, (LPARAM)u);
            if (r > n)
                r = n;
            u[r] = 0;
            int k = WideCharToMultiByte(CP_ACP, 0, u, (int)r, (LPSTR)lp, n, NULL, NULL);
            if (kind == CV_GETTEXT) {
                if (k >= n)
                    k = n - 1;
                ((LPSTR)lp)[k] = 0;
            }
            r = k;
            HeapFree(heap, 0, u);
        }
        return r;
    }
    case CV_LBGETTEXT:
    case CV_CBGETTEXT: {
        UINT lenmsg = kind == CV_LBGETTEXT ? LB_GETTEXTLEN : CB_GETLBTEXTLEN;
        LRESULT len = ((WPROC)proc)(h, lenmsg, wp, 0);
        if (len < 0 || !lp)
            return len;
        LRESULT r;
        if (caller_unicode) {
            char *a = HeapAlloc(heap, 0, len * 2 + 2);
            if (!a)
                return -1;
            r = ((WPROC)proc)(h, msg, wp, (LPARAM)a);
            if (r >= 0) {
                a[r] = 0;
                user_a2w(a, (LPWSTR)lp, (int)r + 1);
                r = lstrlenW((LPWSTR)lp);
            }
            HeapFree(heap, 0, a);
        } else {
            WCHAR *u = HeapAlloc(heap, 0, (len + 1) * 2);
            if (!u)
                return -1;
            r = ((WPROC)proc)(h, msg, wp, (LPARAM)u);
            if (r >= 0) {
                u[r] = 0;
                r = WideCharToMultiByte(CP_ACP, 0, u, -1, (LPSTR)lp, (int)len * 2 + 1, NULL, NULL) - 1;
            }
            HeapFree(heap, 0, u);
        }
        return r;
    }
    case CV_CHAR: {
        if (caller_unicode) {
            char a[4];
            WCHAR c = (WCHAR)wp;
            int k = WideCharToMultiByte(CP_ACP, 0, &c, 1, a, sizeof a, NULL, NULL);
            return ((WPROC)proc)(h, msg, k > 0 ? (BYTE)a[0] : '?', lp);
        } else {
            char c = (char)wp;
            WCHAR u = 0;
            MultiByteToWideChar(CP_ACP, 0, &c, 1, &u, 1);
            return ((WPROC)proc)(h, msg, (msg == WM_MENUCHAR ? (wp & 0xFFFF0000) : 0) | u, lp);
        }
    }
    case CV_CREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (!cs)
            return ((WPROC)proc)(h, msg, wp, lp);
        if (caller_unicode) {
            CREATESTRUCTA a = *cs;
            CREATESTRUCTW *wc = (CREATESTRUCTW *)lp;
            char name[512], cls[256];
            if (wc->lpszName && !is_intresource((LPCSTR)wc->lpszName)) {
                user_w2a_buf(wc->lpszName, -1, name, sizeof name);
                a.lpszName = name;
            }
            if (wc->lpszClass && !is_intresource((LPCSTR)wc->lpszClass)) {
                user_w2a_buf(wc->lpszClass, -1, cls, sizeof cls);
                a.lpszClass = cls;
            }
            return ((WPROC)proc)(h, msg, wp, (LPARAM)&a);
        } else {
            CREATESTRUCTW u;
            memcpy(&u, cs, sizeof u);
            WCHAR name[512], cls[256];
            if (cs->lpszName && !is_intresource(cs->lpszName)) {
                user_a2w(cs->lpszName, name, 512);
                u.lpszName = name;
            }
            if (cs->lpszClass && !is_intresource(cs->lpszClass)) {
                user_a2w(cs->lpszClass, cls, 256);
                u.lpszClass = cls;
            }
            return ((WPROC)proc)(h, msg, wp, (LPARAM)&u);
        }
    }
    case CV_MDICREATE: {
        if (caller_unicode) {
            MDICREATESTRUCTA a;
            MDICREATESTRUCTW *m = (MDICREATESTRUCTW *)lp;
            memcpy(&a, m, sizeof a);
            char t[512], c[256];
            if (m->szTitle && !is_intresource((LPCSTR)m->szTitle)) {
                user_w2a_buf(m->szTitle, -1, t, sizeof t);
                a.szTitle = t;
            }
            if (m->szClass && !is_intresource((LPCSTR)m->szClass)) {
                user_w2a_buf(m->szClass, -1, c, sizeof c);
                a.szClass = c;
            }
            return ((WPROC)proc)(h, msg, wp, (LPARAM)&a);
        } else {
            MDICREATESTRUCTW u;
            MDICREATESTRUCTA *m = (MDICREATESTRUCTA *)lp;
            memcpy(&u, m, sizeof u);
            WCHAR t[512], c[256];
            if (m->szTitle && !is_intresource(m->szTitle)) {
                user_a2w(m->szTitle, t, 512);
                u.szTitle = t;
            }
            if (m->szClass && !is_intresource(m->szClass)) {
                user_a2w(m->szClass, c, 256);
                u.szClass = c;
            }
            return ((WPROC)proc)(h, msg, wp, (LPARAM)&u);
        }
    }
    }
    return ((WPROC)proc)(h, msg, wp, lp);
}

LRESULT call_wndproc(WND *w, HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode_caller)
{
    WNDPROC proc;
    BOOL uni;
    LOCK();
    w = wnd_get(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    proc = w->proc;
    uni = w->unicode;
    UNLOCK();
    if (!proc)
        return 0;
    LRESULT r;
    LOCKED_CALLV(r = call_converted(proc, uni, w, h, msg, wp, lp, unicode_caller));
    return r;
}

/* WH_CALLWNDPROC and friends around a direct call */
static LRESULT deliver(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode)
{
    if (hook_present(WH_CALLWNDPROC)) {
        CWPSTRUCT cwp = { lp, wp, msg, h };
        hook_call(WH_CALLWNDPROC, HC_ACTION, 0, (LPARAM)&cwp);
        h = cwp.hwnd;
        msg = cwp.message;
        wp = cwp.wParam;
        lp = cwp.lParam;
    }
    LRESULT r = call_wndproc(NULL, h, msg, wp, lp, unicode);
    if (hook_present(WH_CALLWNDPROCRET)) {
        CWPRETSTRUCT cr = { r, lp, wp, msg, h };
        hook_call(WH_CALLWNDPROCRET, HC_ACTION, 0, (LPARAM)&cr);
    }
    return r;
}

/* ------------------------------------------------------------------ marshalling */
enum { MK_NONE, MK_STR, MK_GETTEXT, MK_FIXED, MK_COPYDATA, MK_NCCALC };

static int marshal_kind(UINT msg, WPARAM wp, int *size)
{
    switch (msg) {
    case WM_SETTEXT:
    case WM_WININICHANGE:
    case WM_DEVMODECHANGE:
    case EM_REPLACESEL:
    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
        return MK_STR;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        *size = (int)wp;
        return MK_GETTEXT;
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
        *size = sizeof(WINDOWPOS);
        return MK_FIXED;
    case WM_GETMINMAXINFO:
        *size = sizeof(MINMAXINFO);
        return MK_FIXED;
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
        *size = sizeof(STYLESTRUCT);
        return MK_FIXED;
    case WM_SIZING:
    case WM_MOVING:
    case EM_GETRECT:
    case EM_SETRECT:
    case EM_SETRECTNP:
        *size = sizeof(RECT);
        return MK_FIXED;
    case WM_MEASUREITEM:
        *size = sizeof(MEASUREITEMSTRUCT);
        return MK_FIXED;
    case WM_DRAWITEM:
        *size = sizeof(DRAWITEMSTRUCT);
        return MK_FIXED;
    case WM_COMPAREITEM:
        *size = sizeof(COMPAREITEMSTRUCT);
        return MK_FIXED;
    case WM_DELETEITEM:
        *size = sizeof(DELETEITEMSTRUCT);
        return MK_FIXED;
    case WM_HELP:
        *size = sizeof(HELPINFO);
        return MK_FIXED;
    case WM_NCCALCSIZE:
        return MK_NCCALC;
    case WM_COPYDATA:
        return MK_COPYDATA;
    case EM_GETSEL:
        return MK_NONE;
    }
    return MK_NONE;
}

static BOOL private_ptr(LPARAM lp) { return lp && (u32)lp >= 0x10000 && (u32)lp < 0x80000000u; }

/* copy into shared memory before sending to another process */
static void marshal_in(SMSG *s)
{
    int size = 0;
    int k = marshal_kind(s->msg, s->wp, &size);
    if (k == MK_NONE || !private_ptr(s->lp))
        return;
    void *buf = NULL;
    switch (k) {
    case MK_STR: {
        int n = lstrlenA((LPCSTR)s->lp) + 1;
        if (s->flags & SMF_UNICODE)
            n = (lstrlenW((LPCWSTR)s->lp) + 1) * 2;
        buf = InfSharedAlloc(n);
        if (buf)
            memcpy(buf, (void *)s->lp, n);
        break;
    }
    case MK_GETTEXT:
        if (size <= 0)
            return;
        buf = InfSharedZalloc(size * ((s->flags & SMF_UNICODE) ? 2 : 1) + 2);
        break;
    case MK_FIXED:
        buf = InfSharedAlloc(size);
        if (buf)
            memcpy(buf, (void *)s->lp, size);
        break;
    case MK_NCCALC:
        if (s->wp) {
            NCCALCSIZE_PARAMS *src = (NCCALCSIZE_PARAMS *)s->lp;
            NCCALCSIZE_PARAMS *d = InfSharedAlloc(sizeof *d + sizeof(WINDOWPOS));
            if (d) {
                *d = *src;
                WINDOWPOS *wp = (WINDOWPOS *)(d + 1);
                if (src->lppos)
                    *wp = *src->lppos;
                d->lppos = wp;
            }
            buf = d;
        } else {
            buf = InfSharedAlloc(sizeof(RECT));
            if (buf)
                memcpy(buf, (void *)s->lp, sizeof(RECT));
        }
        break;
    case MK_COPYDATA: {
        COPYDATASTRUCT *src = (COPYDATASTRUCT *)s->lp;
        COPYDATASTRUCT *d = InfSharedAlloc(sizeof *d + src->cbData);
        if (d) {
            d->dwData = src->dwData;
            d->cbData = src->cbData;
            d->lpData = src->cbData ? (void *)(d + 1) : NULL;
            if (src->cbData && src->lpData)
                memcpy(d + 1, src->lpData, src->cbData);
        }
        buf = d;
        break;
    }
    }
    if (buf) {
        s->marshal = buf;
        s->marshal_kind = k;
        s->orig_lp = s->lp;
        s->lp = (LPARAM)buf;
    }
}

/* copy results back to the sender's memory, in the sender's thread */
static void marshal_out(SMSG *s)
{
    if (!s->marshal)
        return;
    int size = 0;
    marshal_kind(s->msg, s->wp, &size);
    switch (s->marshal_kind) {
    case MK_GETTEXT: {
        int bytes = size * ((s->flags & SMF_UNICODE) ? 2 : 1);
        memcpy((void *)s->orig_lp, s->marshal, bytes);
        break;
    }
    case MK_FIXED:
        memcpy((void *)s->orig_lp, s->marshal, size);
        break;
    case MK_NCCALC:
        if (s->wp) {
            NCCALCSIZE_PARAMS *d = (NCCALCSIZE_PARAMS *)s->orig_lp;
            NCCALCSIZE_PARAMS *m = s->marshal;
            WINDOWPOS *keep = d->lppos;
            memcpy(d->rgrc, m->rgrc, sizeof d->rgrc);
            if (keep)
                *keep = *(WINDOWPOS *)(m + 1);
        } else {
            memcpy((void *)s->orig_lp, s->marshal, sizeof(RECT));
        }
        break;
    }
    InfSharedFree(s->marshal);
    s->marshal = NULL;
}

/* ------------------------------------------------------------------ sent messages */
/* receiver done (or queue gone): hand the result back. Lock held. */
static void smsg_finish(SMSG *s, LRESULT r)
{
    s->result = r;
    s->flags |= SMF_REPLIED;
    if (s->flags & SMF_NOTIFY) {
        if (s->marshal)
            InfSharedFree(s->marshal);
        InfSharedFree(s);
        return;
    }
    if (s->flags & SMF_CALLBACK) {
        QUEUE *from = s->from;
        if (from && !from->dead && !(s->flags & SMF_ABORTED)) {
            s->next = from->replies;
            from->replies = s;
            set_bits(from, QS_SENDMESSAGE);
            queue_wake(from);
        } else {
            if (s->marshal)
                InfSharedFree(s->marshal);
            InfSharedFree(s);
        }
        return;
    }
    if (s->flags & SMF_TIMEOUT) {
        /* the sender gave up waiting: nobody will read this */
        if (s->marshal)
            InfSharedFree(s->marshal);
        InfSharedFree(s);
        return;
    }
    s->done = 1;
    if (s->from)
        queue_wake(s->from);
}

/* serve every pending incoming SendMessage. Lock held on entry and exit. */
void msg_process_sent(QUEUE *q)
{
    while (q->sent) {
        SMSG *s = q->sent;
        q->sent = s->next;
        if (!q->sent)
            q->sent_tail = NULL;
        s->next = NULL;
        s->outer = q->receiving;
        q->receiving = s;
        HWND h = s->hwnd;
        UINT msg = s->msg;
        WPARAM wp = s->wp;
        LPARAM lp = s->lp;
        BOOL uni = (s->flags & SMF_UNICODE) != 0;
        LRESULT r = 0;
        WND *w = wnd_get(h);
        if (w && w->tid == q->tid) {
            UNLOCK();
            r = deliver(h, msg, wp, lp, uni);
            LOCK();
        }
        /* pop, unless a ReplyMessage already did */
        if (q->receiving == s)
            q->receiving = s->outer;
        else {
            SMSG **pp = &q->receiving;
            while (*pp && *pp != s)
                pp = &(*pp)->outer;
            if (*pp)
                *pp = s->outer;
        }
        if (!(s->flags & SMF_REPLIED))
            smsg_finish(s, r);
    }
    q->wake_bits &= ~QS_SENDMESSAGE;
}

static void deliver_replies(QUEUE *q)
{
    while (q->replies) {
        SMSG *s = q->replies;
        q->replies = s->next;
        SENDASYNCPROC cb = s->cb;
        HWND h = s->hwnd;
        UINT msg = s->msg;
        ULONG_PTR data = s->cbdata;
        LRESULT r = s->result;
        if (s->marshal)
            InfSharedFree(s->marshal);
        InfSharedFree(s);
        if (cb) {
            UNLOCK();
            cb(h, msg, data, r);
            LOCK();
        }
    }
}

BOOL WINAPI InSendMessage(void)
{
    QUEUE *q = queue_current();
    return q && q->receiving && q->receiving->from != q;
}

DWORD WINAPI InSendMessageEx(LPVOID reserved)
{
    QUEUE *q = queue_current();
    if (!q || !q->receiving)
        return ISMEX_NOSEND;
    SMSG *s = q->receiving;
    DWORD r = ISMEX_SEND;
    if (s->flags & SMF_NOTIFY)
        r = ISMEX_NOTIFY;
    else if (s->flags & SMF_CALLBACK)
        r = ISMEX_CALLBACK;
    if (s->flags & SMF_REPLIED)
        r |= ISMEX_REPLIED;
    return r;
}

BOOL WINAPI ReplyMessage(LRESULT r)
{
    QUEUE *q = queue_current();
    LOCK();
    SMSG *s = q ? q->receiving : NULL;
    if (!s || (s->flags & SMF_REPLIED)) {
        UNLOCK();
        return FALSE;
    }
    q->receiving = s->outer;
    smsg_finish(s, r);
    UNLOCK();
    return TRUE;
}

/* the core of SendMessage and friends. Returns FALSE on timeout/failure. */
LRESULT msg_send(WND *wlook, UINT msg, WPARAM wp, LPARAM lp, UINT flags, UINT timeout, DWORD_PTR *res)
{
    HWND h = wlook->self;
    QUEUE *me = queue_current();
    LOCK();
    WND *w = wnd_get(h);
    if (!w) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    BOOL unicode = (flags & SMF_UNICODE) != 0;
    if (w->tid == GetCurrentThreadId()) {
        UNLOCK();
        if (flags & SMF_CALLBACK) {
            /* same thread: call now, callback now */
            LRESULT r = deliver(h, msg, wp, lp, unicode);
            if (res)
                *res = r;
            return TRUE;
        }
        LRESULT r = deliver(h, msg, wp, lp, unicode);
        if (res)
            *res = r;
        return TRUE;
    }
    QUEUE *tq = w->q;
    if (!tq || tq->dead) {
        UNLOCK();
        if (res)
            *res = 0;
        return FALSE;
    }
    if ((flags & SMF_TIMEOUT) && (timeout & 0x80000000u) && user_is_hung(tq)) {
        /* SMTO_ABORTIFHUNG encoded in the top bit */
        UNLOCK();
        SetLastError(ERROR_TIMEOUT);
        return FALSE;
    }
    timeout &= 0x7FFFFFFFu;
    SMSG *s = InfSharedZalloc(sizeof *s);
    if (!s) {
        UNLOCK();
        return FALSE;
    }
    s->from = me;
    s->to = tq;
    s->hwnd = h;
    s->msg = msg;
    s->wp = wp;
    s->lp = lp;
    s->flags = flags & (SMF_NOTIFY | SMF_CALLBACK | SMF_UNICODE);
    if (w->pid != GetCurrentProcessId())
        marshal_in(s);
    if (flags & SMF_CALLBACK) {
        /* cb and data are passed through res: [0] proc, [1] data */
        s->cb = (SENDASYNCPROC)res[0];
        s->cbdata = res[1];
    }
    if (tq->sent_tail)
        tq->sent_tail->next = s;
    else
        tq->sent = s;
    tq->sent_tail = s;
    set_bits(tq, QS_SENDMESSAGE);
    queue_wake(tq);
    if (flags & (SMF_NOTIFY | SMF_CALLBACK)) {
        UNLOCK();
        return TRUE;
    }
    /* wait for the reply, serving our own incoming sends meanwhile */
    DWORD start = GetTickCount();
    BOOL ok = TRUE;
    for (;;) {
        if (s->done)
            break;
        msg_process_sent(me);
        if (s->done)
            break;
        if (!(w = wnd_get(h)) || tq->dead || !queue_for_thread(tq->tid)) {
            /* the receiver died with our message */
            if (!s->done) {
                ok = FALSE;
                break;
            }
        }
        DWORD waited = GetTickCount() - start;
        if ((flags & SMF_TIMEOUT) && waited >= timeout) {
            ok = FALSE;
            break;
        }
        LONG seq = me->wake;
        UNLOCK();
        DWORD slice = 250;
        if (flags & SMF_TIMEOUT)
            slice = imin(slice, timeout - waited);
        me->waiting++;
        SYSCALL(SYS_WAIT_ADDRESS, (u32)&me->wake, (u32)seq, slice);
        me->waiting--;
        LOCK();
    }
    LRESULT r = 0;
    if (ok) {
        r = s->result;
        marshal_out(s);
        InfSharedFree(s);
    } else {
        /* withdraw it, or leave it for the receiver to free */
        SMSG **pp = &tq->sent;
        SMSG *prev = NULL;
        BOOL found = FALSE;
        if (!tq->dead && queue_for_thread(tq->tid) == tq) {
            for (SMSG *x = tq->sent; x; prev = x, x = x->next)
                if (x == s) {
                    if (prev)
                        prev->next = x->next;
                    else
                        tq->sent = x->next;
                    if (tq->sent_tail == x)
                        tq->sent_tail = prev;
                    found = TRUE;
                    break;
                }
            (void)pp;
        }
        if (found || s->done || (s->flags & SMF_REPLIED)) {
            if (s->marshal)
                InfSharedFree(s->marshal);
            InfSharedFree(s);
        } else if (!tq->dead && queue_for_thread(tq->tid) == tq) {
            s->flags |= SMF_TIMEOUT;
            s->from = NULL;
        } else {
            if (s->marshal)
                InfSharedFree(s->marshal);
            InfSharedFree(s);
        }
        SetLastError(ERROR_TIMEOUT);
    }
    UNLOCK();
    if (res)
        *res = r;
    return ok;
}

/* ------------------------------------------------------------------ Send* API */
static BOOL broadcast_targets(HWND *out, int *n, int max)
{
    LOCK();
    *n = 0;
    for (WND *w = desktop_wnd->child; w && *n < max; w = w->next)
        out[(*n)++] = w->self;
    UNLOCK();
    return TRUE;
}

static LRESULT send_common(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT flags, UINT timeout, DWORD_PTR *res)
{
    if (h == HWND_BROADCAST || h == (HWND)0xFFFFFFFF) {
        HWND list[512];
        int n;
        broadcast_targets(list, &n, 512);
        for (int i = 0; i < n; i++) {
            WND *w;
            LOCK();
            w = wnd_get(list[i]);
            UNLOCK();
            if (!w)
                continue;
            WND tmp = { 0 };
            tmp.self = list[i];
            DWORD_PTR r;
            /* broadcasts never wait on a hung window */
            UINT f = flags;
            UINT t = timeout;
            if (!(f & (SMF_NOTIFY | SMF_CALLBACK))) {
                f |= SMF_TIMEOUT;
                if (!(flags & SMF_TIMEOUT))
                    t = 0x80000000u | 5000;
            }
            msg_send(&tmp, msg, wp, lp, f, t, &r);
        }
        if (res)
            *res = 1;
        return TRUE;
    }
    LOCK();
    WND *w = wnd_get(h);
    UNLOCK();
    if (!w) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        if (res)
            *res = 0;
        return FALSE;
    }
    WND tmp = { 0 };
    tmp.self = h;
    return msg_send(&tmp, msg, wp, lp, flags, timeout, res);
}

LRESULT WINAPI SendMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD_PTR r = 0;
    send_common(h, msg, wp, lp, 0, INFINITE, &r);
    return r;
}

LRESULT WINAPI SendMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD_PTR r = 0;
    send_common(h, msg, wp, lp, SMF_UNICODE, INFINITE, &r);
    return r;
}

LRESULT WINAPI SendMessageTimeoutA(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT fl, UINT timeout, PDWORD_PTR res)
{
    DWORD_PTR r = 0;
    UINT t = (timeout & 0x7FFFFFFF) | ((fl & SMTO_ABORTIFHUNG) ? 0x80000000u : 0);
    LRESULT ok = send_common(h, msg, wp, lp, SMF_TIMEOUT, t, &r);
    if (res)
        *res = r;
    return ok;
}

LRESULT WINAPI SendMessageTimeoutW(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT fl, UINT timeout, PDWORD_PTR res)
{
    DWORD_PTR r = 0;
    UINT t = (timeout & 0x7FFFFFFF) | ((fl & SMTO_ABORTIFHUNG) ? 0x80000000u : 0);
    LRESULT ok = send_common(h, msg, wp, lp, SMF_TIMEOUT | SMF_UNICODE, t, &r);
    if (res)
        *res = r;
    return ok;
}

BOOL WINAPI SendNotifyMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    return (BOOL)send_common(h, msg, wp, lp, SMF_NOTIFY, 0, NULL);
}

BOOL WINAPI SendNotifyMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    return (BOOL)send_common(h, msg, wp, lp, SMF_NOTIFY | SMF_UNICODE, 0, NULL);
}

BOOL WINAPI SendMessageCallbackA(HWND h, UINT msg, WPARAM wp, LPARAM lp, SENDASYNCPROC cb, ULONG_PTR data)
{
    DWORD_PTR pass[2] = { (DWORD_PTR)cb, data };
    LOCK();
    WND *w = wnd_get(h);
    BOOL same = w && w->tid == GetCurrentThreadId();
    UNLOCK();
    if (same) {
        LRESULT r = SendMessageA(h, msg, wp, lp);
        if (cb)
            cb(h, msg, data, r);
        return TRUE;
    }
    return (BOOL)send_common(h, msg, wp, lp, SMF_CALLBACK, 0, pass);
}

BOOL WINAPI SendMessageCallbackW(HWND h, UINT msg, WPARAM wp, LPARAM lp, SENDASYNCPROC cb, ULONG_PTR data)
{
    return SendMessageCallbackA(h, msg, wp, lp, cb, data);
}

/* SendMessage with the lock released for the call; used inside USER */
LRESULT wnd_send(WND *w, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND h = w->self;
    int held = 0;
    while (InfUserLockHeld()) {
        InfUserUnlock();
        held++;
    }
    LRESULT r = SendMessageA(h, msg, wp, lp);
    while (held--)
        InfUserLock();
    return r;
}

long WINAPI BroadcastSystemMessageA(DWORD flags, LPDWORD recipients, UINT msg, WPARAM wp, LPARAM lp)
{
    if (flags & BSF_POSTMESSAGE)
        PostMessageA(HWND_BROADCAST, msg, wp, lp);
    else
        SendNotifyMessageA(HWND_BROADCAST, msg, wp, lp);
    return 1;
}
long WINAPI BroadcastSystemMessageW(DWORD f, LPDWORD r, UINT m, WPARAM w, LPARAM l)
{
    return BroadcastSystemMessageA(f, r, m, w, l);
}

/* ------------------------------------------------------------------ Post* API */
BOOL WINAPI PostThreadMessageA(DWORD tid, UINT msg, WPARAM wp, LPARAM lp)
{
    LOCK();
    QUEUE *q = queue_for_thread(tid);
    if (!q) {
        UNLOCK();
        SetLastError(ERROR_INVALID_THREAD_ID);
        return FALSE;
    }
    queue_post(q, NULL, msg, wp, lp);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI PostThreadMessageW(DWORD tid, UINT msg, WPARAM wp, LPARAM lp) { return PostThreadMessageA(tid, msg, wp, lp); }

BOOL WINAPI PostMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!h)
        return PostThreadMessageA(GetCurrentThreadId(), msg, wp, lp);
    LOCK();
    if (h == HWND_BROADCAST || h == (HWND)0xFFFFFFFF) {
        for (WND *w = desktop_wnd->child; w; w = w->next)
            if (w->q)
                queue_post(w->q, w->self, msg, wp, lp);
        UNLOCK();
        return TRUE;
    }
    WND *w = wnd_get(h);
    if (!w || !w->q) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    queue_post(w->q, h, msg, wp, lp);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI PostMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_DEADCHAR) {
        LOCK();
        WND *w = wnd_get(h);
        BOOL uni = w && w->unicode;
        UNLOCK();
        if (!uni && wp > 0x7F) {
            WCHAR c = (WCHAR)wp;
            char a[4];
            if (WideCharToMultiByte(CP_ACP, 0, &c, 1, a, 4, NULL, NULL) > 0)
                wp = (BYTE)a[0];
        }
    }
    return PostMessageA(h, msg, wp, lp);
}

void WINAPI PostQuitMessage(int code)
{
    QUEUE *q = queue_current();
    if (!q)
        return;
    LOCK();
    q->quit = TRUE;
    q->quit_code = code;
    set_bits(q, QS_POSTMESSAGE);
    queue_wake(q);
    UNLOCK();
}

/* ------------------------------------------------------------------ retrieval */
static BOOL filter_hwnd(HWND filter, HWND h)
{
    if (!filter)
        return TRUE;
    if (filter == (HWND)-1)
        return h == NULL;
    if (filter == h)
        return TRUE;
    WND *f = wnd_get(filter), *w = wnd_get(h);
    return f && w && wnd_is_child(f, w);
}

static BOOL filter_msg(UINT lo, UINT hi, UINT msg)
{
    if (!lo && !hi)
        return TRUE;
    if (lo <= hi)
        return msg >= lo && msg <= hi;
    /* inverted range: everything outside */
    return msg >= lo || msg <= hi;
}

static BOOL qs_allows(UINT remove, UINT msg)
{
    UINT qs = remove >> 16;
    if (!qs)
        return TRUE;
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST)
        return (qs & (QS_KEY >> 0)) != 0 || (qs & QS_INPUT) != 0;
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
        return (qs & (QS_MOUSEMOVE | QS_MOUSEBUTTON)) != 0;
    if (msg == WM_PAINT)
        return (qs & QS_PAINT) != 0;
    if (msg == WM_TIMER || msg == WM_SYSTIMER)
        return (qs & QS_TIMER) != 0;
    return (qs & QS_POSTMESSAGE) != 0;
}

/* turn the raw keyboard record into the WM_KEY* message it becomes */
static BOOL translate_key(QUEUE *q, MSG *m)
{
    UINT vk = (UINT)m->wParam;
    BOOL up = (m->lParam & 0x80000000) != 0;
    BOOL alt = (m->lParam & 0x20000000) != 0;
    HWND target = q->focus ? q->focus : q->active;
    if (!target)
        return FALSE;
    if (!wnd_get(target))
        return FALSE;
    UINT msg;
    if (alt || (!q->focus && q->active) || vk == VK_F10 || vk == VK_MENU)
        msg = up ? WM_SYSKEYUP : WM_SYSKEYDOWN;
    else
        msg = up ? WM_KEYUP : WM_KEYDOWN;
    if ((GetKeyState(VK_CONTROL) & 0x8000) && vk != VK_MENU && !alt && msg == WM_SYSKEYDOWN && q->focus)
        msg = WM_KEYDOWN;
    m->hwnd = target;
    m->message = msg;
    return TRUE;
}

/* examine the input queue; returns TRUE with *out filled when a message
 * matches. Lock held; released around hit testing. */
static BOOL get_input(QUEUE *q, MSG *out, HWND hwnd, UINT lo, UINT hi, UINT remove)
{
    QMSG *prev = NULL;
    for (QMSG *qm = q->input; qm;) {
        MSG m = qm->m;
        BOOL raw_mouse = m.message == WM_INF_RAWMOUSE;
        BOOL raw_key = m.message == WM_INF_RAWKEY;
        if (raw_key) {
            if (!translate_key(q, &m)) {
                /* nobody to receive it: drop, but keep key state */
                input_queue_key_state(q, &qm->m);
                QMSG *dead = qm;
                qm = qm->next;
                if (prev)
                    prev->next = qm;
                else
                    q->input = qm;
                if (q->input_tail == dead)
                    q->input_tail = prev;
                InfSharedFree(dead);
                continue;
            }
        } else if (raw_mouse) {
            /* mouse messages are translated in order; only the head can be translated */
            if (qm != q->input && prev)
                ;
            UNLOCK();
            BOOL keep = translate_mouse(q, &m, TRUE);
            LOCK();
            /* the queue may have changed while unlocked: find qm again */
            QMSG *chk = q->input, *cp = NULL;
            while (chk && chk != qm) {
                cp = chk;
                chk = chk->next;
            }
            if (!chk)
                return FALSE;
            prev = cp;
            if (!keep) {
                QMSG *dead = qm;
                qm = qm->next;
                if (prev)
                    prev->next = qm;
                else
                    q->input = qm;
                if (q->input_tail == dead)
                    q->input_tail = prev;
                InfSharedFree(dead);
                continue;
            }
            /* cooked now: store it so a PM_NOREMOVE peek sees a stable message */
            qm->m = m;
        }
        if (filter_hwnd(hwnd, m.hwnd) && filter_msg(lo, hi, m.message) && qs_allows(remove, m.message)) {
            /* keyboard and mouse hooks can eat it */
            if ((remove & PM_REMOVE) || !(remove & PM_NOREMOVE)) {
                ;
            }
            *out = m;
            if (remove & PM_REMOVE) {
                if (raw_key || (m.message >= WM_KEYFIRST && m.message <= WM_KEYLAST))
                    input_queue_key_state(q, &m);
                if (prev)
                    prev->next = qm->next;
                else
                    q->input = qm->next;
                if (q->input_tail == qm)
                    q->input_tail = prev;
                InfSharedFree(qm);
            } else if (raw_key) {
                /* peeked but not removed: keep the raw record so focus is decided at removal */
            }
            return TRUE;
        }
        /* a cooked mouse message that does not match the filter stays queued */
        prev = qm;
        qm = qm->next;
    }
    if (!q->input) {
        q->wake_bits &= ~(QS_KEY | QS_MOUSEMOVE | QS_MOUSEBUTTON);
        q->input_tail = NULL;
    }
    return FALSE;
}

BOOL msg_peek(MSG *out, HWND hwnd, UINT lo, UINT hi, UINT remove, BOOL wait, BOOL unicode)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    if (hwnd && hwnd != (HWND)-1 && !IsWindow(hwnd)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    LOCK();
    q->changed_bits = 0;
    for (;;) {
        q->last_get = GetTickCount();
        msg_process_sent(q);
        deliver_replies(q);
        caret_blink(q);

        /* posted */
        QMSG *prev = NULL;
        for (QMSG *m = q->posted; m; prev = m, m = m->next) {
            if (filter_hwnd(hwnd, m->m.hwnd) && filter_msg(lo, hi, m->m.message) && qs_allows(remove, m->m.message)) {
                *out = m->m;
                q->msgextra = m->extra;
                if (remove & PM_REMOVE) {
                    if (prev)
                        prev->next = m->next;
                    else
                        q->posted = m->next;
                    if (q->posted_tail == m)
                        q->posted_tail = prev;
                    InfSharedFree(m);
                }
                if (!q->posted)
                    q->wake_bits &= ~QS_POSTMESSAGE;
                goto got;
            }
        }
        /* input */
        if (get_input(q, out, hwnd, lo, hi, remove)) {
            q->msgextra = 0;
            goto got;
        }
        /* quit */
        if (q->quit && (filter_msg(lo, hi, WM_QUIT) || (!lo && !hi))) {
            memset(out, 0, sizeof *out);
            out->message = WM_QUIT;
            out->wParam = q->quit_code;
            out->time = GetTickCount();
            if (remove & PM_REMOVE)
                q->quit = FALSE;
            goto got;
        }
        /* paint */
        if (filter_msg(lo, hi, WM_PAINT) && qs_allows(remove, WM_PAINT)) {
            WND *pw = win_find_paint(q, hwnd == (HWND)-1 ? NULL : hwnd);
            if (pw && hwnd != (HWND)-1) {
                memset(out, 0, sizeof *out);
                out->hwnd = pw->self;
                out->message = WM_PAINT;
                out->time = GetTickCount();
                out->pt.x = cursor_x;
                out->pt.y = cursor_y;
                goto got;
            }
        }
        /* timers */
        if (timer_check(q, out, hwnd, lo, hi, (remove & PM_REMOVE) != 0))
            goto got;
        if (!wait) {
            UNLOCK();
            return FALSE;
        }
        /* sleep until something arrives or the next timer is due */
        DWORD now = GetTickCount();
        DWORD due = timer_next_due(q);
        DWORD slice = 1000;
        if (due != INFINITE)
            slice = due > now ? imin(due - now, 1000) : 0;
        if (q->caret.hwnd && !q->caret.hidden) {
            DWORD t = q->caret.next_toggle > now ? q->caret.next_toggle - now : 0;
            slice = imin(slice, t);
        }
        LONG seq = q->wake;
        q->in_get = TRUE;
        UNLOCK();
        if (slice)
            SYSCALL(SYS_WAIT_ADDRESS, (u32)&q->wake, (u32)seq, slice);
        LOCK();
        q->in_get = FALSE;
    }
got:
    q->in_get = FALSE;
    q->msgtime = out->time;
    q->msgpos = out->pt;
    UNLOCK();
    if (hook_present(WH_GETMESSAGE) && (remove & PM_REMOVE))
        hook_call(WH_GETMESSAGE, PM_REMOVE, (WPARAM)(remove & PM_REMOVE), (LPARAM)out);
    if (unicode && (out->message == WM_CHAR || out->message == WM_SYSCHAR || out->message == WM_DEADCHAR) &&
        out->wParam > 0x7F) {
        char c = (char)out->wParam;
        WCHAR u = 0;
        MultiByteToWideChar(CP_ACP, 0, &c, 1, &u, 1);
        out->wParam = u;
    }
    return TRUE;
}

BOOL WINAPI GetMessageA(LPMSG m, HWND h, UINT lo, UINT hi)
{
    if (!m) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    if (!msg_peek(m, h, lo, hi, PM_REMOVE, TRUE, FALSE))
        return -1;
    return m->message != WM_QUIT;
}

BOOL WINAPI GetMessageW(LPMSG m, HWND h, UINT lo, UINT hi)
{
    if (!m) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    if (!msg_peek(m, h, lo, hi, PM_REMOVE, TRUE, TRUE))
        return -1;
    return m->message != WM_QUIT;
}

BOOL WINAPI PeekMessageA(LPMSG m, HWND h, UINT lo, UINT hi, UINT rm)
{
    MSG tmp;
    if (!m)
        m = &tmp;
    return msg_peek(m, h, lo, hi, rm, FALSE, FALSE);
}

BOOL WINAPI PeekMessageW(LPMSG m, HWND h, UINT lo, UINT hi, UINT rm)
{
    MSG tmp;
    if (!m)
        m = &tmp;
    return msg_peek(m, h, lo, hi, rm, FALSE, TRUE);
}

BOOL WINAPI WaitMessage(void)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    for (;;) {
        msg_process_sent(q);
        if (q->changed_bits & (QS_ALLINPUT & ~QS_SENDMESSAGE))
            break;
        if (q->posted || q->input || q->quit || win_find_paint(q, NULL))
            break;
        DWORD due = timer_next_due(q), now = GetTickCount();
        if (due != INFINITE && due <= now)
            break;
        DWORD slice = due == INFINITE ? 1000 : imin(due - now, 1000);
        LONG seq = q->wake;
        q->in_get = TRUE;
        UNLOCK();
        SYSCALL(SYS_WAIT_ADDRESS, (u32)&q->wake, (u32)seq, slice);
        LOCK();
        q->in_get = FALSE;
    }
    q->changed_bits = 0;
    UNLOCK();
    return TRUE;
}

DWORD WINAPI GetQueueStatus(UINT flags)
{
    QUEUE *q = queue_current();
    if (!q)
        return 0;
    LOCK();
    DWORD bits = 0;
    if (q->posted || q->quit)
        bits |= QS_POSTMESSAGE;
    if (q->sent)
        bits |= QS_SENDMESSAGE;
    for (QMSG *m = q->input; m; m = m->next) {
        if (m->m.message == WM_INF_RAWKEY || (m->m.message >= WM_KEYFIRST && m->m.message <= WM_KEYLAST))
            bits |= QS_KEY;
        else if (m->m.wParam == WM_MOUSEMOVE || m->m.message == WM_MOUSEMOVE || m->m.message == WM_NCMOUSEMOVE)
            bits |= QS_MOUSEMOVE;
        else
            bits |= QS_MOUSEBUTTON;
    }
    if (win_find_paint(q, NULL))
        bits |= QS_PAINT;
    DWORD due = timer_next_due(q);
    if (due != INFINITE && due <= GetTickCount())
        bits |= QS_TIMER;
    DWORD changed = q->changed_bits;
    q->changed_bits &= ~flags;
    UNLOCK();
    return MAKELONG(changed & flags, bits & flags);
}

BOOL WINAPI GetInputState(void)
{
    DWORD s = GetQueueStatus(QS_KEY | QS_MOUSEBUTTON);
    return HIWORD(s) != 0;
}

DWORD WINAPI MsgWaitForMultipleObjectsEx(DWORD n, const HANDLE *hs, DWORD timeout, DWORD mask, DWORD flags)
{
    QUEUE *q = queue_current();
    if (!q)
        return WaitForMultipleObjectsEx(n, hs, (flags & MWMO_WAITALL) != 0, timeout, (flags & MWMO_ALERTABLE) != 0);
    DWORD start = GetTickCount();
    for (;;) {
        LOCK();
        DWORD have = 0;
        if (q->sent)
            have |= QS_SENDMESSAGE;
        if (flags & MWMO_INPUTAVAILABLE) {
            if (q->posted || q->quit)
                have |= QS_POSTMESSAGE;
            if (q->input)
                have |= QS_INPUT;
            if (win_find_paint(q, NULL))
                have |= QS_PAINT;
        } else {
            have |= q->changed_bits;
        }
        DWORD due = timer_next_due(q), now = GetTickCount();
        if (due != INFINITE && due <= now)
            have |= QS_TIMER;
        LONG seq = q->wake;
        UNLOCK();
        if (have & mask)
            return WAIT_OBJECT_0 + n;
        DWORD elapsed = GetTickCount() - start;
        if (timeout != INFINITE && elapsed >= timeout)
            return WAIT_TIMEOUT;
        DWORD slice = timeout == INFINITE ? 1000 : timeout - elapsed;
        if ((mask & QS_TIMER) && due != INFINITE)
            slice = imin(slice, due > now ? due - now : 0);
        if (slice > 1000)
            slice = 1000;
        u32 r;
        if (n == 0) {
            q->in_get = TRUE;
            r = SYSCALL(SYS_WAIT_ADDRESS, (u32)&q->wake, (u32)seq, slice);
            q->in_get = FALSE;
            continue;
        }
        u32 hv[64];
        for (DWORD i = 0; i < n && i < 64; i++)
            hv[i] = (u32)hs[i];
        q->in_get = TRUE;
        r = SYSCALL(SYS_WAIT, (u32)hv, n, (flags & MWMO_WAITALL) ? 1 : 0, slice, (u32)&q->wake, (u32)seq);
        q->in_get = FALSE;
        if (r == WAIT_TIMEOUT || r == n)
            continue;
        return r;
    }
}

DWORD WINAPI MsgWaitForMultipleObjects(DWORD n, const HANDLE *hs, BOOL all, DWORD timeout, DWORD mask)
{
    return MsgWaitForMultipleObjectsEx(n, hs, timeout, mask, all ? MWMO_WAITALL : 0);
}

DWORD WINAPI WaitForInputIdle(HANDLE proc, DWORD timeout)
{
    /* idle = one of its threads is waiting in GetMessage */
    DWORD pid = 0;
    DWORD start = GetTickCount();
    for (;;) {
        u32 code = 0;
        if (!SYSERR(SYSCALL(SYS_GET_EXIT_CODE, (u32)proc, (u32)&code)) && code != STILL_ACTIVE)
            return WAIT_FAILED;
        LOCK();
        BOOL idle = FALSE;
        for (QUEUE *q = queues; q; q = q->next)
            if (q->in_get && q->pid != GetCurrentProcessId() && GetTickCount() - q->last_get < 60000) {
                idle = TRUE;
            }
        UNLOCK();
        (void)pid;
        if (idle)
            return 0;
        if (timeout != INFINITE && GetTickCount() - start >= timeout)
            return WAIT_TIMEOUT;
        Sleep(20);
    }
}

LONG WINAPI GetMessageTime(void)
{
    QUEUE *q = queue_current();
    return q ? (LONG)q->msgtime : 0;
}

DWORD WINAPI GetMessagePos(void)
{
    QUEUE *q = queue_current();
    return q ? MAKELONG(q->msgpos.x, q->msgpos.y) : 0;
}

LPARAM WINAPI GetMessageExtraInfo(void)
{
    QUEUE *q = queue_current();
    return q ? q->msgextra : 0;
}

LPARAM WINAPI SetMessageExtraInfo(LPARAM lp)
{
    QUEUE *q = queue_current();
    if (!q)
        return 0;
    LPARAM o = q->msgextra;
    q->msgextra = lp;
    return o;
}

BOOL WINAPI SetMessageQueue(int size) { return TRUE; }

/* ------------------------------------------------------------------ dispatch */
static LRESULT dispatch(const MSG *m, BOOL unicode)
{
    if ((m->message == WM_TIMER || m->message == WM_SYSTIMER) && m->lParam) {
        TIMERPROC p = (TIMERPROC)m->lParam;
        LOCK();
        BOOL ok = user_timerproc_valid(GetCurrentThreadId(), p);
        UNLOCK();
        if (ok) {
            p(m->hwnd, m->message, m->wParam, GetTickCount());
            return 0;
        }
    }
    if (!m->hwnd)
        return 0;
    LOCK();
    WND *w = wnd_get(m->hwnd);
    if (!w) {
        UNLOCK();
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    if (w->tid != GetCurrentThreadId()) {
        UNLOCK();
        SetLastError(ERROR_MESSAGE_SYNC_ONLY);
        return 0;
    }
    RGN *before = NULL;
    if (m->message == WM_PAINT) {
        w->flags &= ~WF_INPAINT;
        if (w->update) {
            before = InfRgnNew();
            InfRgnCopy(before, w->update);
        }
    }
    UNLOCK();
    LRESULT r = call_wndproc(NULL, m->hwnd, m->message, m->wParam, m->lParam, unicode);
    if (m->message == WM_PAINT) {
        LOCK();
        w = wnd_get(m->hwnd);
        QUEUE *q = queue_current();
        if (w && before && w->update && !(w->flags & WF_INPAINT)) {
            /* the application did not validate: guard against a WM_PAINT livelock */
            RGN *x = InfRgnNew();
            InfRgnCombine(x, w->update, before, RGN_XOR);
            BOOL same = rgn_empty(x);
            InfRgnFree(x);
            if (same) {
                if (q->unvalidated == m->hwnd)
                    q->unvalidated_count++;
                else {
                    q->unvalidated = m->hwnd;
                    q->unvalidated_count = 1;
                }
                if (q->unvalidated_count > 30) {
                    user_log("USER: window %p never validates its update region; validating for it", m->hwnd);
                    win_validate(w, NULL, FALSE);
                    q->unvalidated_count = 0;
                }
            }
        } else if (q) {
            q->unvalidated = NULL;
            q->unvalidated_count = 0;
        }
        /* frame or background still pending: do them now */
        UNLOCK();
        if (w)
            RedrawWindow(m->hwnd, NULL, NULL, RDW_NOINTERNALPAINT | RDW_ERASENOW | RDW_NOCHILDREN);
    }
    if (before)
        InfRgnFree(before);
    return r;
}

LRESULT WINAPI DispatchMessageA(const MSG *m) { return m ? dispatch(m, FALSE) : 0; }
LRESULT WINAPI DispatchMessageW(const MSG *m) { return m ? dispatch(m, TRUE) : 0; }

BOOL WINAPI TranslateMessage(const MSG *m)
{
    if (!m)
        return FALSE;
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN)
        return FALSE;
    BYTE ks[256];
    GetKeyboardState(ks);
    WORD out[2];
    int n = ToAscii((UINT)m->wParam, (m->lParam >> 16) & 0xFF, ks, out, 0);
    if (n == 0)
        return FALSE;
    QUEUE *q = queue_current();
    MSG c = *m;
    if (n < 0) {
        c.message = m->message == WM_KEYDOWN ? WM_DEADCHAR : WM_SYSDEADCHAR;
        c.wParam = out[0] & 0xFF;
    } else {
        c.message = m->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR;
        c.wParam = out[0] & 0xFF;
    }
    LOCK();
    queue_post_front(q, &c);
    if (n == 2) {
        c.wParam = out[1] & 0xFF;
        /* the second character goes after the first */
        QMSG *first = q->posted;
        QMSG *m2 = InfSharedAlloc(sizeof *m2);
        if (m2 && first) {
            m2->m = c;
            m2->extra = 0;
            m2->next = first->next;
            first->next = m2;
            if (q->posted_tail == first)
                q->posted_tail = m2;
        }
    }
    UNLOCK();
    return TRUE;
}

/* ------------------------------------------------------------------ CallWindowProc */
LRESULT WINAPI CallWindowProcA(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!p)
        return 0;
    return ((WPROC)p)(h, msg, wp, lp);
}

LRESULT WINAPI CallWindowProcW(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!p)
        return 0;
    /* USER's own class procedures are ANSI */
    if ((u32)p >= (u32)user_inst && (u32)p < (u32)user_inst + 0x400000u) {
        LOCK();
        WND *w = wnd_get(h);
        UNLOCK();
        return call_converted(p, FALSE, w, h, msg, wp, lp, TRUE);
    }
    return ((WPROC)p)(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ PeekMessage helpers for modal loops */
/* pump one message (modal loops: dialogs, menus, move/size) */
BOOL user_pump_one(HWND filter_hwnd, BOOL wait, MSG *out)
{
    MSG m;
    if (!msg_peek(&m, NULL, 0, 0, PM_REMOVE, wait, FALSE))
        return FALSE;
    if (out)
        *out = m;
    if (m.message == WM_QUIT) {
        PostQuitMessage((int)m.wParam);
        return FALSE;
    }
    TranslateMessage(&m);
    DispatchMessageA(&m);
    return TRUE;
}

/* call an ANSI window procedure with a message in Unicode form (DefWindowProcW
 * and the other ...W default procedures are built on their ANSI twins) */
LRESULT user_call_ansi(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LOCK();
    WND *w = wnd_get(h);
    UNLOCK();
    return call_converted(p, FALSE, w, h, msg, wp, lp, TRUE);
}
