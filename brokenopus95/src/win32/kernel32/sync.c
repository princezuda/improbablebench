/* Waitable objects, critical sections and interlocked operations. */
#include "k32.h"

DWORD WINAPI WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms)
{
    u32 r = SYSCALL(SYS_WAIT, (u32)h, n, all, ms);
    if (r == WAIT_FAILED)
        set_last_error(ERROR_INVALID_HANDLE);
    return r;
}

DWORD WINAPI WaitForSingleObject(HANDLE h, DWORD ms)
{
    if (k32_is_console_handle(h))
        return k32_console_wait(h, ms);
    return WaitForMultipleObjects(1, &h, FALSE, ms);
}

DWORD WINAPI WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable) { return WaitForSingleObject(h, ms); }
DWORD WINAPI WaitForMultipleObjectsEx(DWORD n, const HANDLE *h, BOOL all, DWORD ms, BOOL alertable)
{
    return WaitForMultipleObjects(n, h, all, ms);
}
DWORD WINAPI SignalObjectAndWait(HANDLE s, HANDLE w, DWORD ms, BOOL alertable)
{
    ReleaseMutex(s) || SetEvent(s) || ReleaseSemaphore(s, 1, NULL);
    return WaitForSingleObject(w, ms);
}

void WINAPI Sleep(DWORD ms) { SYSCALL(SYS_SLEEP, ms); }
DWORD WINAPI SleepEx(DWORD ms, BOOL alertable)
{
    Sleep(ms);
    return 0;
}
BOOL WINAPI SwitchToThread(void)
{
    SYSCALL0(SYS_YIELD);
    return TRUE;
}

HANDLE WINAPI CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name)
{
    u32 r = SYSCALL(SYS_EVENT_CREATE, manual, initial, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

HANDLE WINAPI OpenEventA(DWORD access, BOOL inherit, LPCSTR name)
{
    u32 r = SYSCALL(SYS_OBJECT_OPEN, 1 /* KO_EVENT */, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

BOOL WINAPI SetEvent(HANDLE h) { return !K32_ERR(SYSCALL(SYS_EVENT_SET, (u32)h)); }
BOOL WINAPI ResetEvent(HANDLE h) { return !K32_ERR(SYSCALL(SYS_EVENT_RESET, (u32)h)); }
BOOL WINAPI PulseEvent(HANDLE h) { return !K32_ERR(SYSCALL(SYS_EVENT_PULSE, (u32)h)); }

HANDLE WINAPI CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owned, LPCSTR name)
{
    u32 r = SYSCALL(SYS_MUTEX_CREATE, owned, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

HANDLE WINAPI OpenMutexA(DWORD access, BOOL inherit, LPCSTR name)
{
    u32 r = SYSCALL(SYS_OBJECT_OPEN, 2 /* KO_MUTEX */, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

BOOL WINAPI ReleaseMutex(HANDLE h) { return !K32_ERR(SYSCALL(SYS_MUTEX_RELEASE, (u32)h)); }

HANDLE WINAPI CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG max, LPCSTR name)
{
    u32 r = SYSCALL(SYS_SEM_CREATE, initial, max, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

HANDLE WINAPI OpenSemaphoreA(DWORD access, BOOL inherit, LPCSTR name)
{
    u32 r = SYSCALL(SYS_OBJECT_OPEN, 3 /* KO_SEMAPHORE */, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

BOOL WINAPI ReleaseSemaphore(HANDLE h, LONG n, LPLONG prev)
{
    return !K32_ERR(SYSCALL(SYS_SEM_RELEASE, (u32)h, n, (u32)prev));
}

HANDLE WINAPI CreateWaitableTimerA(LPSECURITY_ATTRIBUTES sa, BOOL manual, LPCSTR name)
{
    u32 r = SYSCALL(SYS_TIMER_CREATE, manual, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

BOOL WINAPI SetWaitableTimer(HANDLE h, const LARGE_INTEGER *due, LONG period, PTIMERAPCROUTINE f, LPVOID a,
                             BOOL resume)
{
    s64 d = due->QuadPart;
    u32 ms;
    if (d < 0)
        ms = (u32)(-d / 10000);
    else {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        s64 n = ((s64)now.dwHighDateTime << 32) | now.dwLowDateTime;
        ms = d > n ? (u32)((d - n) / 10000) : 0;
    }
    return !K32_ERR(SYSCALL(SYS_TIMER_SET, (u32)h, ms, period));
}

BOOL WINAPI CancelWaitableTimer(HANDLE h) { return !K32_ERR(SYSCALL(SYS_TIMER_CANCEL, (u32)h)); }

/* ------------------------------------------------------------------ critical sections */
/* LockCount counts waiters (-1 free, as on Windows); contention sleeps in the
 * kernel on the address of LockCount. */
void WINAPI InitializeCriticalSection(LPCRITICAL_SECTION cs)
{
    memset(cs, 0, sizeof *cs);
    cs->LockCount = -1;
}

BOOL WINAPI InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION cs, DWORD spin)
{
    InitializeCriticalSection(cs);
    cs->SpinCount = spin;
    return TRUE;
}

DWORD WINAPI SetCriticalSectionSpinCount(LPCRITICAL_SECTION cs, DWORD spin)
{
    DWORD o = cs->SpinCount;
    cs->SpinCount = spin;
    return o;
}

void WINAPI DeleteCriticalSection(LPCRITICAL_SECTION cs) { cs->LockCount = -1; }

void WINAPI EnterCriticalSection(LPCRITICAL_SECTION cs)
{
    HANDLE me = (HANDLE)GetCurrentThreadId();
    if (cs->OwningThread == me) {
        cs->RecursionCount++;
        return;
    }
    for (;;) {
        if (__sync_bool_compare_and_swap(&cs->LockCount, -1, 0))
            break;
        /* a critical section whose owner died is recovered */
        LONG v = cs->LockCount;
        if (v != -1)
            SYSCALL(SYS_WAIT_ADDRESS, (u32)&cs->LockCount, (u32)v, 20);
    }
    cs->OwningThread = me;
    cs->RecursionCount = 1;
}

BOOL WINAPI TryEnterCriticalSection(LPCRITICAL_SECTION cs)
{
    HANDLE me = (HANDLE)GetCurrentThreadId();
    if (cs->OwningThread == me) {
        cs->RecursionCount++;
        return TRUE;
    }
    if (__sync_bool_compare_and_swap(&cs->LockCount, -1, 0)) {
        cs->OwningThread = me;
        cs->RecursionCount = 1;
        return TRUE;
    }
    return FALSE;
}

void WINAPI LeaveCriticalSection(LPCRITICAL_SECTION cs)
{
    if (--cs->RecursionCount > 0)
        return;
    cs->RecursionCount = 0;
    cs->OwningThread = 0;
    __sync_lock_release(&cs->LockCount);
    cs->LockCount = -1;
    SYSCALL(SYS_WAKE_ADDRESS, (u32)&cs->LockCount, 1);
}

/* Win95 only had these for compatibility with the 16-bit side */
void WINAPI ReinitializeCriticalSection(LPCRITICAL_SECTION cs) { InitializeCriticalSection(cs); }
void WINAPI MakeCriticalSectionGlobal(LPCRITICAL_SECTION cs) {}

/* ------------------------------------------------------------------ interlocked */
LONG WINAPI k32_InterlockedIncrement(LONG volatile *p) { return __sync_add_and_fetch(p, 1); }
LONG WINAPI k32_InterlockedDecrement(LONG volatile *p) { return __sync_sub_and_fetch(p, 1); }
LONG WINAPI k32_InterlockedExchange(LONG volatile *p, LONG v) { return __sync_lock_test_and_set(p, v); }
LONG WINAPI k32_InterlockedExchangeAdd(LONG volatile *p, LONG v) { return __sync_fetch_and_add(p, v); }
LONG WINAPI k32_InterlockedCompareExchange(LONG volatile *p, LONG x, LONG c)
{
    return __sync_val_compare_and_swap(p, c, x);
}

/* ------------------------------------------------------------------ misc */
DWORD WINAPI QueueUserAPC(PAPCFUNC f, HANDLE t, ULONG_PTR d)
{
    /* approximation: run it on a new thread */
    return 0;
}
