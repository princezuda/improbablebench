/*
 * Multimedia timers. The system clock ticks every millisecond, so the
 * period calls only validate their argument. timeSetEvent timers are run
 * by one high-priority thread per process that sleeps until the earliest
 * due time; periodic timers keep a fixed schedule (no drift) and skip
 * ahead if a callback overran by more than one period.
 */
#include "winmm.h"

#define MAX_TIMERS 64

typedef struct {
    UINT id;                    /* 0 = free slot */
    UINT delay;
    DWORD due;
    UINT flags;
    LPTIMECALLBACK proc;
    DWORD_PTR user;
} MMTIMER;

static MMTIMER timers[MAX_TIMERS];
static CRITICAL_SECTION tlock;
static volatile LONG tinit;
static HANDLE twake, tthread, tdone;
static DWORD ttid;
static UINT next_id = 1;
static volatile UINT running_id;
static volatile LONG kill_waiters;      /* timeKillEvent calls waiting for a callback to end */

DWORD WINAPI timeGetTime(void) { return SYSCALL(SYS_TICKS, 0); }

MMRESULT WINAPI timeGetSystemTime(LPMMTIME t, UINT size)
{
    if (!t || size < sizeof(MMTIME))
        return MMSYSERR_INVALPARAM;
    t->wType = TIME_MS;
    t->u.ms = timeGetTime();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI timeGetDevCaps(LPTIMECAPS tc, UINT size)
{
    if (!tc || size < sizeof(TIMECAPS))
        return TIMERR_NOCANDO;
    tc->wPeriodMin = 1;
    tc->wPeriodMax = 1000000;
    return TIMERR_NOERROR;
}

MMRESULT WINAPI timeBeginPeriod(UINT p) { return p < 1 || p > 1000000 ? TIMERR_NOCANDO : TIMERR_NOERROR; }
MMRESULT WINAPI timeEndPeriod(UINT p) { return p < 1 || p > 1000000 ? TIMERR_NOCANDO : TIMERR_NOERROR; }

static DWORD WINAPI timer_thread(LPVOID arg)
{
    for (;;) {
        EnterCriticalSection(&tlock);
        DWORD now = timeGetTime();
        MMTIMER *t = NULL;
        for (int i = 0; i < MAX_TIMERS; i++)
            if (timers[i].id && (!t || (LONG)(timers[i].due - t->due) < 0))
                t = &timers[i];
        if (!t) {
            LeaveCriticalSection(&tlock);
            WaitForSingleObject(twake, INFINITE);
            continue;
        }
        LONG wait = (LONG)(t->due - now);
        if (wait > 0) {
            DWORD due = t->due;
            LeaveCriticalSection(&tlock);
            /* sleep until the clock reads `due`, not "at least wait ms": a relative
             * wait rounds up and would make every 1 ms period a 2 ms one */
            HANDLE h = twake;
            SYSCALL(SYS_WAIT, (u32)&h, 1, 0, due, 0, 0, 1);
            continue;
        }
        MMTIMER fire = *t;
        if (t->flags & TIME_PERIODIC) {
            /* a fixed schedule: a late callback is followed by the ones it delayed
             * (a game counting callbacks keeps time), unless the process was stalled
             * for long, when the missed ones are dropped rather than burst */
            t->due += t->delay;
            if ((LONG)(now - t->due) > (LONG)MAX(100, 10 * t->delay))
                t->due = now + t->delay;
        } else {
            t->id = 0;
        }
        /* nothing here costs a system call unless someone waits for the
         * callback to end: after a stall the timers late meanwhile are all
         * run back to back, and each one's lateness is what the loop costs */
        running_id = fire.id;
        LeaveCriticalSection(&tlock);
        if (fire.flags & TIME_CALLBACK_EVENT_SET)
            SetEvent((HANDLE)fire.proc);
        else if (fire.flags & TIME_CALLBACK_EVENT_PULSE)
            PulseEvent((HANDLE)fire.proc);
        else if (fire.proc)
            fire.proc(fire.id, 0, fire.user, 0, 0);
        EnterCriticalSection(&tlock);
        running_id = 0;
        if (kill_waiters)
            SetEvent(tdone);
        LeaveCriticalSection(&tlock);
    }
    return 0;
}

static BOOL timer_init(void)
{
    if (tinit == 2)
        return TRUE;
    if (InterlockedCompareExchange(&tinit, 1, 0) == 0) {
        InitializeCriticalSection(&tlock);
        twake = CreateEventA(NULL, FALSE, FALSE, NULL);
        tdone = CreateEventA(NULL, TRUE, TRUE, NULL);
        tthread = CreateThread(NULL, 0, timer_thread, NULL, 0, &ttid);
        if (tthread)
            SetThreadPriority(tthread, THREAD_PRIORITY_TIME_CRITICAL);
        tinit = 2;
    } else {
        while (tinit != 2)
            Sleep(0);
    }
    return tthread != NULL;
}

MMRESULT WINAPI timeSetEvent(UINT delay, UINT res, LPTIMECALLBACK proc, DWORD_PTR user, UINT flags)
{
    if (delay < 1 || delay > 1000000)
        return 0;
    if (!proc)
        return 0;
    if (!timer_init())
        return 0;
    EnterCriticalSection(&tlock);
    MMTIMER *t = NULL;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (!timers[i].id) {
            t = &timers[i];
            break;
        }
    UINT id = 0;
    if (t) {
        id = next_id++;
        if (!next_id)
            next_id = 1;
        t->id = id;
        t->delay = delay;
        t->due = timeGetTime() + delay;
        t->flags = flags;
        t->proc = proc;
        t->user = user;
    }
    LeaveCriticalSection(&tlock);
    SetEvent(twake);
    return id;
}

MMRESULT WINAPI timeKillEvent(UINT id)
{
    if (!id || tinit != 2)
        return MMSYSERR_INVALPARAM;
    EnterCriticalSection(&tlock);
    MMTIMER *t = NULL;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timers[i].id == id) {
            t = &timers[i];
            break;
        }
    UINT flags = t ? t->flags : 0;
    if (t)
        t->id = 0;
    BOOL running = running_id == id;
    /* the timer thread clears running_id and signals under the lock, so a
     * waiter counted here is always woken */
    BOOL wait = running && GetCurrentThreadId() != ttid && (flags & TIME_KILL_SYNCHRONOUS);
    if (wait) {
        ResetEvent(tdone);
        InterlockedIncrement(&kill_waiters);
    }
    LeaveCriticalSection(&tlock);
    if (!t && !running)
        return MMSYSERR_INVALPARAM;
    if (wait) {
        WaitForSingleObject(tdone, 5000);
        InterlockedDecrement(&kill_waiters);
    }
    SetEvent(twake);
    return TIMERR_NOERROR;
}
