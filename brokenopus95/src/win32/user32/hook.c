/* Hooks and timers. Hook procedures run in the thread whose event they
 * observe; a global hook is only called for threads of the process that
 * installed it (no code is injected into other processes). */
#include "user.h"

HOOK *global_hooks[16];
static TIMER *timers;
static UINT_PTR next_thread_timer = 0x7F00;

/* ------------------------------------------------------------------ hooks */
static int hidx(int id) { return id + 1; }   /* WH_MSGFILTER = -1 .. WH_MOUSE_LL = 14 */

HHOOK WINAPI SetWindowsHookExA(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid)
{
    if (id < WH_MIN || id > WH_MAX || !proc) {
        SetLastError(ERROR_INVALID_HOOK_FILTER);
        return NULL;
    }
    HOOK *h = InfSharedZalloc(sizeof *h);
    if (!h)
        return NULL;
    h->id = id;
    h->proc = proc;
    h->mod = mod;
    h->tid = tid ? tid : 0;
    h->pid = GetCurrentProcessId();
    h->global = tid == 0;
    LOCK();
    if (tid) {
        QUEUE *q = queue_for_thread(tid);
        if (!q && tid == GetCurrentThreadId())
            q = queue_current();
        if (!q) {
            UNLOCK();
            InfSharedFree(h);
            SetLastError(ERROR_INVALID_PARAMETER);
            return NULL;
        }
        h->next = q->hooks[hidx(id)];
        q->hooks[hidx(id)] = h;
    } else {
        h->next = global_hooks[hidx(id)];
        global_hooks[hidx(id)] = h;
    }
    UNLOCK();
    return (HHOOK)h;
}

HHOOK WINAPI SetWindowsHookExW(int id, HOOKPROC proc, HINSTANCE mod, DWORD tid)
{
    HHOOK h = SetWindowsHookExA(id, proc, mod, tid);
    if (h)
        ((HOOK *)h)->unicode = TRUE;
    return h;
}

HHOOK WINAPI SetWindowsHookA(int id, HOOKPROC proc) { return SetWindowsHookExA(id, proc, NULL, GetCurrentThreadId()); }
HHOOK WINAPI SetWindowsHookW(int id, HOOKPROC proc) { return SetWindowsHookExW(id, proc, NULL, GetCurrentThreadId()); }

static BOOL unlink_hook(HOOK **head, HOOK *h)
{
    for (HOOK **pp = head; *pp; pp = &(*pp)->next)
        if (*pp == h) {
            *pp = h->next;
            return TRUE;
        }
    return FALSE;
}

BOOL WINAPI UnhookWindowsHookEx(HHOOK hh)
{
    HOOK *h = (HOOK *)hh;
    if (!h)
        return FALSE;
    LOCK();
    BOOL found = FALSE;
    for (int i = 0; i < 16 && !found; i++)
        found = unlink_hook(&global_hooks[i], h);
    for (QUEUE *q = queues; q && !found; q = q->next)
        for (int i = 0; i < 16 && !found; i++)
            found = unlink_hook(&q->hooks[i], h);
    UNLOCK();
    if (found)
        InfSharedFree(h);
    else
        SetLastError(ERROR_INVALID_HOOK_HANDLE);
    return found;
}

BOOL WINAPI UnhookWindowsHook(int id, HOOKPROC proc)
{
    HOOK *victim = NULL;
    LOCK();
    QUEUE *q = queue_current();
    for (HOOK *h = q ? q->hooks[hidx(id)] : NULL; h && !victim; h = h->next)
        if (h->proc == proc)
            victim = h;
    for (HOOK *h = global_hooks[hidx(id)]; h && !victim; h = h->next)
        if (h->proc == proc && h->pid == GetCurrentProcessId())
            victim = h;
    UNLOCK();
    return victim ? UnhookWindowsHookEx((HHOOK)victim) : FALSE;
}

void hooks_process_cleanup(DWORD pid)
{
    for (int i = 0; i < 16; i++)
        for (HOOK **pp = &global_hooks[i]; *pp;) {
            if ((*pp)->pid == pid) {
                HOOK *d = *pp;
                *pp = d->next;
                InfSharedFree(d);
            } else
                pp = &(*pp)->next;
        }
}

BOOL hook_present(int id)
{
    if (id < WH_MIN || id > WH_MAX)
        return FALSE;
    QUEUE *q = (QUEUE *)TEB_FIELD(TEB_USERQ);
    if (q && q->hooks[hidx(id)])
        return TRUE;
    DWORD pid = GetCurrentProcessId();
    for (HOOK *h = global_hooks[hidx(id)]; h; h = h->next)
        if (h->pid == pid)
            return TRUE;
    return FALSE;
}

/* the chain position is kept per thread so CallNextHookEx knows where it is */
static HOOK *next_in_chain(int id, HOOK *after)
{
    QUEUE *q = (QUEUE *)TEB_FIELD(TEB_USERQ);
    DWORD pid = GetCurrentProcessId();
    BOOL passed = after == NULL;
    for (HOOK *h = q ? q->hooks[hidx(id)] : NULL; h; h = h->next) {
        if (passed)
            return h;
        if (h == after)
            passed = TRUE;
    }
    for (HOOK *h = global_hooks[hidx(id)]; h; h = h->next) {
        if (h->pid != pid)
            continue;
        if (passed)
            return h;
        if (h == after)
            passed = TRUE;
    }
    return NULL;
}

static LRESULT run_hook(HOOK *h, int code, WPARAM wp, LPARAM lp)
{
    if (!h)
        return 0;
    HOOKPROC p = h->proc;
    u32 saved = TEB_FIELD(TEB_HOOK);
    TEB_FIELD(TEB_HOOK) = (u32)h;
    LRESULT r;
    LOCKED_CALLV(r = p(code, wp, lp));
    TEB_FIELD(TEB_HOOK) = saved;
    return r;
}

LRESULT hook_call(int id, int code, WPARAM wp, LPARAM lp)
{
    LOCK();
    HOOK *h = next_in_chain(id, NULL);
    UNLOCK();
    return run_hook(h, code, wp, lp);
}

LRESULT WINAPI CallNextHookEx(HHOOK hh, int code, WPARAM wp, LPARAM lp)
{
    HOOK *cur = (HOOK *)TEB_FIELD(TEB_HOOK);
    if (!cur)
        cur = (HOOK *)hh;
    if (!cur)
        return 0;
    LOCK();
    HOOK *n = next_in_chain(cur->id, cur);
    UNLOCK();
    return run_hook(n, code, wp, lp);
}


BOOL WINAPI CallMsgFilterA(LPMSG m, int code)
{
    if (hook_present(WH_SYSMSGFILTER) && hook_call(WH_SYSMSGFILTER, code, 0, (LPARAM)m))
        return TRUE;
    if (hook_present(WH_MSGFILTER) && hook_call(WH_MSGFILTER, code, 0, (LPARAM)m))
        return TRUE;
    return FALSE;
}
BOOL WINAPI CallMsgFilterW(LPMSG m, int code) { return CallMsgFilterA(m, code); }

/* WinEvents (accessibility): accepted and never fired */
HWINEVENTHOOK WINAPI SetWinEventHook(DWORD a, DWORD b, HMODULE m, WINEVENTPROC p, DWORD pid, DWORD tid, DWORD f)
{
    return (HWINEVENTHOOK)1;
}
BOOL WINAPI UnhookWinEvent(HWINEVENTHOOK h) { return TRUE; }
void WINAPI NotifyWinEvent(DWORD e, HWND h, LONG o, LONG c) {}

/* ------------------------------------------------------------------ timers */
static UINT_PTR set_timer(HWND hwnd, UINT_PTR id, UINT ms, TIMERPROC proc, BOOL system)
{
    LOCK();
    DWORD tid = GetCurrentThreadId();
    if (hwnd) {
        WND *w = wnd_get(hwnd);
        if (!w) {
            UNLOCK();
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
            return 0;
        }
        tid = w->tid;
    } else {
        /* thread timer: a fresh id unless the given one names one of ours */
        BOOL found = FALSE;
        for (TIMER *t = timers; t; t = t->next)
            if (!t->hwnd && t->id == id && t->tid == tid)
                found = TRUE;
        if (!found) {
            id = next_thread_timer++;
            if (next_thread_timer > 0x7FFF)
                next_thread_timer = 0x7F00;
        }
    }
    if (ms < 10)
        ms = 10;
    if (ms > 0x7FFFFFFF)
        ms = 0x7FFFFFFF;
    TIMER *t;
    for (t = timers; t; t = t->next)
        if (t->hwnd == hwnd && t->id == id && t->system == system && (hwnd || t->tid == tid))
            break;
    if (!t) {
        t = InfSharedZalloc(sizeof *t);
        if (!t) {
            UNLOCK();
            return 0;
        }
        t->next = timers;
        timers = t;
    }
    t->hwnd = hwnd;
    t->id = id;
    t->tid = tid;
    t->period = ms;
    t->due = GetTickCount() + ms;
    t->proc = proc;
    t->system = system;
    QUEUE *q = queue_for_thread(tid);
    if (q)
        queue_wake(q);
    UNLOCK();
    return id ? id : 1;
}

UINT_PTR WINAPI SetTimer(HWND hwnd, UINT_PTR id, UINT ms, TIMERPROC proc) { return set_timer(hwnd, id, ms, proc, FALSE); }
UINT_PTR WINAPI SetSystemTimer(HWND hwnd, UINT_PTR id, UINT ms, TIMERPROC proc) { return set_timer(hwnd, id, ms, proc, TRUE); }

static BOOL kill_timer(HWND hwnd, UINT_PTR id, BOOL system)
{
    LOCK();
    DWORD tid = GetCurrentThreadId();
    for (TIMER **pp = &timers; *pp; pp = &(*pp)->next) {
        TIMER *t = *pp;
        if (t->hwnd == hwnd && t->id == id && t->system == system && (hwnd || t->tid == tid)) {
            *pp = t->next;
            InfSharedFree(t);
            UNLOCK();
            return TRUE;
        }
    }
    UNLOCK();
    return FALSE;
}

BOOL WINAPI KillTimer(HWND hwnd, UINT_PTR id) { return kill_timer(hwnd, id, FALSE); }
BOOL WINAPI KillSystemTimer(HWND hwnd, UINT_PTR id) { return kill_timer(hwnd, id, TRUE); }

void timer_kill_window(HWND h)
{
    for (TIMER **pp = &timers; *pp;) {
        if ((*pp)->hwnd == h) {
            TIMER *d = *pp;
            *pp = d->next;
            InfSharedFree(d);
        } else
            pp = &(*pp)->next;
    }
}

void timer_kill_thread(DWORD tid)
{
    for (TIMER **pp = &timers; *pp;) {
        if ((*pp)->tid == tid) {
            TIMER *d = *pp;
            *pp = d->next;
            InfSharedFree(d);
        } else
            pp = &(*pp)->next;
    }
}

BOOL user_timerproc_valid(DWORD tid, TIMERPROC p)
{
    for (TIMER *t = timers; t; t = t->next)
        if (t->tid == tid && t->proc == p)
            return TRUE;
    return FALSE;
}

DWORD timer_next_due(QUEUE *q)
{
    DWORD best = INFINITE;
    DWORD now = GetTickCount();
    for (TIMER *t = timers; t; t = t->next)
        if (t->tid == q->tid) {
            DWORD d = (int)(t->due - now) < 0 ? now : t->due;
            if (best == INFINITE || (int)(d - best) < 0)
                best = d;
        }
    return best;
}

/* the most overdue matching timer becomes a WM_TIMER */
BOOL timer_check(QUEUE *q, MSG *m, HWND hwnd, UINT lo, UINT hi, BOOL remove)
{
    DWORD now = GetTickCount();
    TIMER *best = NULL;
    for (TIMER *t = timers; t; t = t->next) {
        if (t->tid != q->tid || (int)(now - t->due) < 0)
            continue;
        UINT msg = t->system ? WM_SYSTIMER : WM_TIMER;
        if (lo || hi) {
            if (lo <= hi ? (msg < lo || msg > hi) : (msg < lo && msg > hi))
                continue;
        }
        if (hwnd && hwnd != (HWND)-1 && t->hwnd != hwnd) {
            WND *f = wnd_get(hwnd), *tw = wnd_get(t->hwnd);
            if (!f || !tw || !wnd_is_child(f, tw))
                continue;
        }
        if (hwnd == (HWND)-1 && t->hwnd)
            continue;
        if (!best || (int)(t->due - best->due) < 0)
            best = t;
    }
    if (!best)
        return FALSE;
    memset(m, 0, sizeof *m);
    m->hwnd = best->hwnd;
    m->message = best->system ? WM_SYSTIMER : WM_TIMER;
    m->wParam = best->id;
    m->lParam = (LPARAM)best->proc;
    m->time = now;
    m->pt.x = cursor_x;
    m->pt.y = cursor_y;
    if (remove) {
        /* coalesce: at most one pending WM_TIMER per timer */
        best->due = now + best->period;
    }
    return TRUE;
}
