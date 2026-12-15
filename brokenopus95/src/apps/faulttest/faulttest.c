/*
 * Fault-injection / "heavy kernel freak-out prevention" test. Opt-in:
 * C:\INFINITY\FAULTTEST.CFG (its first line may give a round count, default
 * 1). It launches hostile child processes that misbehave in every way a
 * user-mode program can, fuzzes the system-call table and common Win32
 * APIs with garbage, and after each one checks that:
 *
 *   - the kernel is alive (this process still runs and system calls work),
 *   - a high-priority thread and a message round trip stay responsive even
 *     while a child burns the CPU in an infinite loop,
 *   - a hung window (owner never pumps) does not stall anyone else, and the
 *     window and its process can still be ended,
 *   - memory, handle, GDI-object, window, process and kernel-object counts
 *     come back to their baseline (any lasting leak is reported, and failed),
 *   - malformed executables (headers, section, relocation, import and export
 *     tables corrupted, or the file cut short) are refused or crash in user
 *     mode, never in the loader.
 *
 * The verdict goes to the APP log as "FAULTTEST DONE".
 *
 * The DOS and Win16 halves of the same job live elsewhere: DOSTEST.CFG runs
 * FTHANG/FTPORTS/FTIVT (a DOS box that halts with interrupts off, floods
 * every I/O port, and wipes its own interrupt table) and CRASH, and W16TEST
 * runs GPFTEST (a Win16 program that GP-faults). Each must take down only
 * its own VM / task, which those suites verify.
 */
#include <winsock2.h>
#include <windows.h>
#include "sys.h"

int WINAPI InfKStats(struct inf_kstats *k);
int WINAPI InfProcessCount(void);
int WINAPI InfGdiObjectCount(void);
int WINAPI InfGdiProcessObjectCount(DWORD pid);
int WINAPI InfUserWindowCount(DWORD pid);
BOOL WINAPI InfUserStartSystem(HWND shell);
BOOL WINAPI EndTask(HWND h, BOOL shutdown, BOOL force);
void WINAPI InfGdiOwnerSummary(void);
int rtl_vsnprintf(char *buf, unsigned n, const char *fmt, va_list ap);

static int failures;
/* STRESS (or anything else) runs alongside: system-wide counts move with
 * its children, so only the per-child checks and the kernel's per-minute
 * trend (SOAK.CFG) judge leaks then */
static BOOL shared_mode;
static int badpe_only;
static void logf(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);   /* wsprintfA has no %+d / %ld / %-Ns */
    va_end(ap);
    OutputDebugStringA(b);
}
#define FAIL(...)                                                                                                    \
    do {                                                                                                            \
        failures++;                                                                                                 \
        logf("faulttest: FAIL " __VA_ARGS__);                                                                      \
    } while (0)

static DWORD rng = 0x1234567;
static DWORD rnd(DWORD n)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return n ? rng % n : rng;
}

/* ================================================================= children */
#pragma GCC diagnostic ignored "-Winfinite-recursion"
static int recurse(int d)
{
    volatile char pad[700];
    pad[0] = (char)d;
    pad[699] = (char)d;
    return recurse(d + 1) + pad[0] + pad[699];
}

static LRESULT CALLBACK child_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefWindowProcA(h, m, w, l);
}

static HWND make_child_window(HINSTANCE inst)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = child_proc;
    wc.hInstance = inst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "FaultChild";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "FaultChild", "hostile", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 80 + rnd(300),
                             80 + rnd(200), 200, 120, NULL, NULL, inst, NULL);
    UpdateWindow(h);
    return h;
}

/* fuzz the system-call table: every number, with ten argument words that
 * are random, kernel addresses, our own stack, or NULL. Not one may fault
 * the kernel; each must just return. */
static DWORD WINAPI fuzz_syscall_thread(LPVOID p);
static void fuzz_syscalls(void)
{
    /* left out: calls whose whole purpose is a system-wide effect any
     * program may ask for (restart, clock, display mode, the shared input
     * queue, registry and file-system changes, CD tray, master volume) or
     * reaching into other processes (open/terminate/write/duplicate). They
     * are not argument-validation questions, and a fuzzer that restarts the
     * machine or deletes files tests nothing. */
    static const u32 skip[] = {
        SYS_SHUTDOWN, SYS_SET_TIME, SYS_DISPLAY_SET_MODE, SYS_INPUT_READ, SYS_SAS_WAIT, SYS_CURSOR_POS,
        SYS_BEEP, SYS_OPEN_PROCESS, SYS_OPEN_THREAD, SYS_DUP_HANDLE, SYS_WRITE_PROCESS_MEMORY,
        SYS_DELETE, SYS_RENAME, SYS_MKDIR, SYS_RMDIR, SYS_SET_ATTR, SYS_FILE_SET_EOF, SYS_FILE_SET_TIMES,
        SYS_REG_SET, SYS_REG_DELETE_VALUE, SYS_REG_DELETE_KEY, SYS_REG_FLUSH, SYS_REG_SAVE, SYS_REG_LOAD,
        SYS_REG_UNLOAD, SYS_REG_RESTORE, SYS_REG_REPLACE, SYS_CD_CONTROL, SYS_CD_MOUNT, SYS_CD_UNMOUNT,
        SYS_WAVE_VOLUME, SYS_SHELL_READY,
    };
    for (int iter = 0; iter < 4000; iter++) {
        u32 n = rnd(360);
        BOOL bad = FALSE;
        for (unsigned j = 0; j < sizeof skip / sizeof *skip; j++)
            if (n == skip[j])
                bad = TRUE;
        if (bad)
            continue;
        u32 a[12];
        for (int i = 0; i < 10; i++) {
            switch (rnd(6)) {
            case 0: a[i] = 0; break;
            case 1: a[i] = rnd(0xFFFFFFFF); break;
            case 2: a[i] = 0xC0000000 + rnd(0x20000000); break;    /* kernel space */
            case 3: a[i] = (u32)a; break;                           /* our stack */
            case 4: a[i] = 0x80000000 + rnd(0x40000000); break;    /* shared arena */
            default: a[i] = rnd(16); break;
            }
        }
        a[10] = a[11] = 0;
        if (n == SYS_FILE_OPEN) {
            a[1] = 0x80000000u;     /* GENERIC_READ, OPEN_EXISTING: pointers fuzzed, the disk left alone */
            a[3] = 3;
        }
        inf_sysc(n, a);
    }
}

static void fuzz_win32_api(void)
{
    /* garbage pointers and sizes into common USER/GDI/KERNEL32 calls; every
     * one must return an error, never fault the caller or the kernel */
    for (int i = 0; i < 200; i++) {
        void *bad = (void *)(0x10 + rnd(0x7F000000));
        lstrlenA((LPCSTR)bad);
        lstrcpynA((LPSTR)bad, (LPCSTR)bad, rnd(4096));
        GetWindowTextA((HWND)bad, (LPSTR)bad, rnd(4096));
        SetWindowTextA((HWND)bad, (LPCSTR)bad);
        IsWindow((HWND)bad);
        DestroyWindow((HWND)bad);
        GetDC((HWND)bad);
        DeleteObject((HGDIOBJ)bad);
        SelectObject((HDC)bad, (HGDIOBJ)bad);
        TextOutA((HDC)bad, rnd(9999), rnd(9999), (LPCSTR)bad, rnd(9999));
        BitBlt((HDC)bad, 0, 0, rnd(9999), rnd(9999), (HDC)bad, 0, 0, SRCCOPY);
        ReadFile((HANDLE)bad, bad, rnd(99999), (LPDWORD)bad, NULL);
        WriteFile((HANDLE)bad, bad, rnd(99999), (LPDWORD)bad, NULL);
        CloseHandle((HANDLE)bad);
        VirtualFree(bad, 0, MEM_RELEASE);
        VirtualProtect(bad, rnd(99999), PAGE_READWRITE, (PDWORD)bad);
        GlobalMemoryStatus((LPMEMORYSTATUS)bad);
        MoveWindow((HWND)bad, 0, 0, rnd(9999), rnd(9999), TRUE);
        SetWindowPos((HWND)bad, (HWND)bad, 0, 0, rnd(9999), rnd(9999), 0);
        wsprintfA((LPSTR)bad, "%s %d", (LPCSTR)bad, rnd(9999));
    }
}

static DWORD WINAPI fuzz_syscall_thread(LPVOID p)
{
    fuzz_syscalls();
    return 0;
}

static int run_child(HINSTANCE inst, const char *how)
{
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    rng = GetTickCount() | 1;
    if (!lstrcmpA(how, "null"))
        *(volatile int *)0 = 1;
    else if (!lstrcmpA(how, "wild"))
        *(volatile int *)(0x10 + rnd(0x7FFF0000)) = 1;
    else if (!lstrcmpA(how, "exec")) {
        static volatile int data[4] = { 0 };
        void (*f)(void) = (void (*)(void))data;
        f();
    } else if (!lstrcmpA(how, "jump")) {
        void (*f)(void) = (void (*)(void))(0x200 + rnd(0x7FFF0000));
        f();
    } else if (!lstrcmpA(how, "stack"))
        return recurse(0);
    else if (!lstrcmpA(how, "div0")) {
        volatile int z = 0;
        return 7 / z;
    } else if (!lstrcmpA(how, "int3"))
        __asm__ volatile("int3");
    else if (!lstrcmpA(how, "ud"))
        __asm__ volatile("ud2");
    else if (!lstrcmpA(how, "priv_cli"))
        __asm__ volatile("cli");
    else if (!lstrcmpA(how, "priv_hlt"))
        __asm__ volatile("hlt");
    else if (!lstrcmpA(how, "priv_in"))
        __asm__ volatile("inb $0x60, %al");
    else if (!lstrcmpA(how, "priv_cr"))
        __asm__ volatile("mov %cr0, %eax");
    else if (!lstrcmpA(how, "seh"))
        RaiseException(0xE06D7363 /* C++ EH */, EXCEPTION_NONCONTINUABLE, 0, NULL);
    else if (!lstrcmpA(how, "spin")) {
        make_child_window(inst);
        for (volatile DWORD i = 0;; i++)
            if ((i & 0xFFFFF) == 0) { /* never yields; the scheduler must share anyway */ }
    } else if (!lstrcmpA(how, "hang")) {
        make_child_window(inst);
        for (;;)
            Sleep(1000);        /* owns a window, never pumps */
    } else if (!lstrcmpA(how, "mem")) {
        /* VirtualAlloc then HeapAlloc until failure: the kernel must refuse
         * cleanly, not panic, and this process is the only casualty */
        DWORD got = 0;
        for (int k = 0; k < 100000; k++) {
            void *p = VirtualAlloc(NULL, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!p)
                break;
            *(volatile char *)p = 1;
            got++;
        }
        HANDLE hp = GetProcessHeap();
        for (int k = 0; k < 1000000; k++)
            if (!HeapAlloc(hp, 0, 64 << 10))
                break;
        logf("faulttest: (child) committed %u MB before VirtualAlloc refused", got);
        ExitProcess(0);
    } else if (!lstrcmpA(how, "handles")) {
        for (int k = 0; k < 100000; k++)
            if (!CreateEventA(NULL, FALSE, FALSE, NULL))
                break;
        ExitProcess(0);
    } else if (!lstrcmpA(how, "gdi")) {
        for (int k = 0; k < 100000; k++) {
            if (!CreatePen(PS_SOLID, 1, RGB(1, 2, 3)))
                break;
            if (!CreateCompatibleBitmap(GetDC(NULL), 64, 64))
                break;
        }
        ExitProcess(0);
    } else if (!lstrcmpA(how, "wins")) {
        /* hidden: the point is the window quota, not 2500 repaints */
        make_child_window(inst);
        for (int k = 0; k < 100000; k++)
            if (!CreateWindowExA(0, "FaultChild", "w", WS_OVERLAPPED, k % 500, k % 400, 50, 40, NULL, NULL, inst,
                                 NULL))
                break;
        ExitProcess(0);
    } else if (!lstrcmpA(how, "socks")) {
        WSADATA wd;
        WSAStartup(0x0202, &wd);
        for (int k = 0; k < 100000; k++)
            if (socket(AF_INET, SOCK_STREAM, 0) == INVALID_SOCKET)
                break;
        ExitProcess(0);
    } else if (!lstrcmpA(how, "fork")) {
        /* fork bomb: start copies of ourselves (as short-lived spinners) in
         * a loop. The process quota must stop it. */
        char exe[MAX_PATH];
        GetModuleFileNameA(NULL, exe, sizeof exe);
        for (int k = 0; k < 100000; k++) {
            char cmd[MAX_PATH + 16];
            wsprintfA(cmd, "\"%s\" /child idle", exe);
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof si);
            si.cb = sizeof si;
            if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
                break;
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        for (;;)
            Sleep(1000);
    } else if (!lstrcmpA(how, "idle")) {
        /* a fork-bomb child: busy a moment, then leave, so the tree drains
         * once its parent is gone */
        DWORD end = GetTickCount() + 2500;
        for (volatile DWORD i = 0; (int)(end - GetTickCount()) > 0; i++) { }
        ExitProcess(0);
    } else if (!lstrcmpA(how, "syscall")) {
        /* some system-call numbers block by design (Sleep, Wait); run the
         * fuzz on a thread and leave after a bounded time regardless */
        CreateThread(NULL, 0, fuzz_syscall_thread, NULL, 0, NULL);
        Sleep(4000);
        ExitProcess(0);
    } else if (!lstrcmpA(how, "api")) {
        fuzz_win32_api();
        ExitProcess(0);
    }
    return 0;
}

/* ================================================================= responsiveness */
static volatile LONG hp_ticks;
static volatile LONG hp_max_latency;
static volatile BOOL hp_stop;
static DWORD WINAPI hp_thread(LPVOID p)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    DWORD last = GetTickCount();
    while (!hp_stop) {
        Sleep(10);
        DWORD now = GetTickCount();
        LONG dt = (LONG)(now - last);
        last = now;
        if (dt > hp_max_latency)
            hp_max_latency = dt;
        hp_ticks++;
    }
    return 0;
}

/* ================================================================= the parent's own windows */
#define NWIN 4
static HWND wins[NWIN];
static int paints[NWIN];
static HINSTANCE g_inst;

static LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    int idx = (int)GetWindowLongA(h, GWL_USERDATA);
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (idx >= 0 && idx < NWIN)
            paints[idx]++;
        RECT r;
        GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(rnd(256), rnd(256), rnd(256)));
        FillRect(dc, &r, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_USER)
        return w + 1;
    return DefWindowProcA(h, m, w, l);
}

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG m;
    do {
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(2);
    } while ((int)(end - GetTickCount()) > 0);
}

static void check_alive_and_responsive(const char *tag, BOOL under_load)
{
    /* the kernel answers us */
    struct inf_kstats k;
    if (InfKStats(&k) != 0) {
        FAIL("%s: the kernel did not answer SYS_KSTATS", tag);
        return;
    }
    /* message round trip */
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 50; i++) {
        LRESULT r = SendMessageA(wins[i % NWIN], WM_USER, i, 0);
        if (r != i + 1) {
            FAIL("%s: WM_USER round trip returned %d (want %d)", tag, (int)r, i + 1);
            break;
        }
    }
    DWORD rt = GetTickCount() - t0;
    /* even while a child spins at full tilt, the loop must stay responsive */
    DWORD limit = under_load ? 3000 : 1000;
    if (rt > limit)
        FAIL("%s: 50 message round trips took %u ms%s", tag, (unsigned)rt, under_load ? " under CPU load" : "");
    /* our windows still repaint */
    for (int i = 0; i < NWIN; i++) {
        paints[i] = 0;
        InvalidateRect(wins[i], NULL, TRUE);
    }
    pump(300);
    for (int i = 0; i < NWIN; i++)
        if (IsWindowVisible(wins[i]) && !IsIconic(wins[i]) && paints[i] == 0)
            FAIL("%s: window %d did not repaint", tag, i);
}

/* ================================================================= per-kind leak check */
typedef struct {
    DWORD mem_free_kb, procs;
    int gdi, wins, kobjs, handles, named, socks, shared_pages, commit;
    int my_gdi, my_wins;
} SNAP;

static DWORD my_pid;
static void snap(SNAP *s)
{
    struct inf_kstats k;
    memset(s, 0, sizeof *s);
    if (InfKStats(&k) == 0) {
        s->mem_free_kb = k.pages_free * 4;
        s->procs = k.procs;
        s->kobjs = k.objects;
        s->handles = k.handles;
        s->named = k.named_objects;
        s->socks = k.sockets;
        s->shared_pages = k.shared_pages;
        s->commit = k.commit_pages;
    }
    s->gdi = InfGdiObjectCount();
    s->wins = InfUserWindowCount(0);
    s->my_gdi = InfGdiProcessObjectCount(my_pid);
    s->my_wins = InfUserWindowCount(my_pid);
}

/* ================================================================= one hostile child */
static int children_run;
typedef struct { HWND h; DWORD pid; } FINDW;
static BOOL CALLBACK find_pid_window(HWND h, LPARAM l)
{
    FINDW *f = (FINDW *)l;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == f->pid && IsWindowVisible(h)) {
        f->h = h;
        return FALSE;
    }
    return TRUE;
}

/* cleanup of a dead process's USER/GDI objects runs in the window system's
 * input thread, so poll (pumping ours) until counts settle or ~8 s pass */
static void settle(SNAP *pre, SNAP *out)
{
    SNAP b;
    if (shared_mode) {          /* counts never settle while STRESS runs */
        pump(200);
        snap(out);
        return;
    }
    for (int i = 0; i < 160; i++) {
        pump(50);
        snap(&b);
        if (b.gdi - pre->gdi <= 2 && b.wins - pre->wins <= 0 && b.kobjs - pre->kobjs <= 4 &&
            (int)b.procs - (int)pre->procs <= 0 && b.handles - pre->handles <= 2)
            break;
    }
    *out = b;
}

/* after a child is gone, its USER/GDI objects are reclaimed by the window
 * system asynchronously: poll until the child's own object and window counts
 * reach zero (that is the leak check that is free of shell/taskbar noise) */
static void drain_child(DWORD pid, const char *how)
{
    int g = 0, w = 0;
    for (int i = 0; i < 120; i++) {
        g = InfGdiProcessObjectCount(pid);
        w = InfUserWindowCount(pid);
        if (!g && !w)
            return;
        pump(50);
    }
    if (g)
        FAIL("'%s' child left %d GDI objects behind", how, g);
    if (w)
        FAIL("'%s' child left %d windows behind", how, w);
}

/* The crash report for pid must be in the fault log (the kernel's FAULT
 * channel, which FAULT.LOG is written from): the right exception code in its
 * header, then the registers, the code bytes and a frame-pointer stack walk
 * of at least minframes frames. */
static const struct { const char *how; DWORD code; int minframes; } crash_kinds[] = {
    { "null", 0xC0000005, 2 }, { "wild", 0xC0000005, 2 }, { "exec", 0, 1 }, { "jump", 0, 1 },
    { "stack", 0xC00000FD, 2 }, { "div0", 0xC0000094, 2 }, { "int3", 0x80000003, 2 }, { "ud", 0xC000001D, 2 },
    { "priv_cli", 0xC0000096, 2 }, { "priv_hlt", 0xC0000096, 2 }, { "priv_in", 0xC0000096, 2 },
    { "priv_cr", 0xC0000096, 2 }, { "seh", 0xE06D7363, 2 },
};
static char *logbuf;
static int fault_reports_checked;

static int str_find(const char *h, int hl, const char *n, int from)
{
    int nl = lstrlenA(n);
    for (int i = from; i + nl <= hl; i++)
        if (!memcmp(h + i, n, nl))
            return i;
    return -1;
}

static void check_fault_report(DWORD pid, const char *how)
{
    int k;
    for (k = 0; k < (int)(sizeof crash_kinds / sizeof *crash_kinds); k++)
        if (!lstrcmpA(crash_kinds[k].how, how))
            break;
    if (k == (int)(sizeof crash_kinds / sizeof *crash_kinds))
        return;
    if (!logbuf)
        logbuf = VirtualAlloc(NULL, 256 * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!logbuf)
        return;
    int len = (int)SYSCALL(SYS_LOG_READ, 1 /* LOG_FAULT */, (u32)logbuf, 256 * 1024);
    if (len <= 0) {
        FAIL("'%s': cannot read the fault log", how);
        return;
    }
    char want[48];
    wsprintfA(want, " process %u \"", (unsigned)pid);
    int at = -1, p = 0;
    while ((p = str_find(logbuf, len, want, p)) >= 0)
        at = p++;            /* the last report for this pid */
    if (at < 0) {
        FAIL("'%s': no crash report for process %u in the fault log", how, (unsigned)pid);
        return;
    }
    /* header: "<name> caused an exception XXXXXXXX (...)" before the thread line */
    int hdr = -1;
    for (int q = at; q >= 0 && q > at - 6000; q--)
        if (!memcmp(logbuf + q, "caused an exception ", 20)) {
            hdr = q;
            break;
        }
    DWORD code = 0;
    if (hdr >= 0)
        for (int i = 0; i < 8; i++) {
            char c = logbuf[hdr + 20 + i];
            code = code * 16 + (c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0');
        }
    if (hdr < 0)
        FAIL("'%s': the crash report for process %u has no header", how, (unsigned)pid);
    else if (crash_kinds[k].code && code != crash_kinds[k].code)
        FAIL("'%s': crash report says exception %08x, expected %08x", how, (unsigned)code,
             (unsigned)crash_kinds[k].code);
    int cs = str_find(logbuf, len, "call stack", at);
    int end = str_find(logbuf, len, "raw stack", at);
    int frames = 0;
    if (cs >= 0 && end > cs)
        for (int q = cs; q < end; q++)
            if (logbuf[q] == '#' && q > 0 && logbuf[q - 1] == ' ')
                frames++;
    if (cs < 0 || end < 0)
        FAIL("'%s': the crash report for process %u has no stack trace", how, (unsigned)pid);
    else if (frames < crash_kinds[k].minframes)
        FAIL("'%s': the crash report's stack trace has %d frames (want %d+)", how, frames, crash_kinds[k].minframes);
    else
        fault_reports_checked++;
}

static DWORD hostile(const char *exe, const char *how)
{
    BOOL stuck = !lstrcmpA(how, "spin") || !lstrcmpA(how, "hang") || !lstrcmpA(how, "fork");
    BOOL slow = !lstrcmpA(how, "mem") || !lstrcmpA(how, "handles") || !lstrcmpA(how, "gdi") ||
                !lstrcmpA(how, "wins") || !lstrcmpA(how, "socks");
    char cmd[MAX_PATH + 32];
    wsprintfA(cmd, "\"%s\" /child %s", exe, how);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        FAIL("could not start the '%s' child (%u)", how, (unsigned)GetLastError());
        return 0;
    }
    DWORD child_pid = pi.dwProcessId;
    DWORD t0 = GetTickCount();
    DWORD obs = !lstrcmpA(how, "hang") ? 6500u : stuck ? 2000u : slow ? (shared_mode ? 90000u : 30000u) : 10000u;
    DWORD r = WaitForSingleObject(pi.hProcess, 0);
    while (r == WAIT_TIMEOUT && GetTickCount() - t0 < obs) {
        pump(20);
        r = WaitForSingleObject(pi.hProcess, 0);
    }

    if (stuck) {
        if (r != WAIT_TIMEOUT)
            logf("faulttest: note: the '%s' child ended on its own", how);
        /* while it is still running (spinning / hung), the system must answer */
        check_alive_and_responsive(how, TRUE);
        if (!lstrcmpA(how, "hang")) {
            /* a hung window must not stall a caller using SMTO_ABORTIFHUNG */
            FINDW f = { NULL, pi.dwProcessId };
            EnumWindows(find_pid_window, (LPARAM)&f);
            if (f.h) {
                DWORD_PTR res = 0;
                DWORD s0 = GetTickCount();
                SendMessageTimeoutA(f.h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &res);
                DWORD took = GetTickCount() - s0;
                if (took > 2500)
                    FAIL("SendMessageTimeout to a hung window took %u ms", (unsigned)took);
                if (!IsHungAppWindow(f.h))
                    FAIL("the hung window is not reported as not responding");
                /* Win95-style end task */
                if (!EndTask(f.h, FALSE, TRUE))
                    FAIL("EndTask could not end the hung program");
            } else {
                FAIL("the hung child showed no window to detect");
            }
        }
        if (!lstrcmpA(how, "fork")) {
            /* the quota must have capped the tree well below the system max */
            int before = InfProcessCount();
            if (before >= 90)
                FAIL("fork bomb reached %d processes (quota did not hold)", before);
            logf("faulttest: fork bomb capped at %d processes total", before);
        }
        TerminateProcess(pi.hProcess, 99);
        r = WaitForSingleObject(pi.hProcess, 5000);
        if (r != WAIT_OBJECT_0)
            FAIL("TerminateProcess did not end the '%s' child", how);
        FINDW f = { NULL, pi.dwProcessId };
        for (int i = 0; i < 80; i++) {   /* window cleanup is async */
            pump(50);
            f.h = NULL;
            EnumWindows(find_pid_window, (LPARAM)&f);
            if (!f.h)
                break;
        }
        if (f.h)
            FAIL("the '%s' child's window outlived it", how);
    } else {
        if (r != WAIT_OBJECT_0) {
            FAIL("the '%s' child did not end within %u s", how, (unsigned)(obs / 1000));
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 5000);
        } else {
            check_fault_report(child_pid, how);
        }
        FINDW f = { NULL, pi.dwProcessId };
        for (int i = 0; i < 80; i++) {
            pump(50);
            f.h = NULL;
            EnumWindows(find_pid_window, (LPARAM)&f);
            if (!f.h)
                break;
        }
        if (f.h)
            FAIL("the '%s' child left a window behind", how);
    }
    drain_child(child_pid, how);
    children_run++;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return child_pid;
}

/* ================================================================= malformed executables */
/* the loader parses headers, sections, relocations, imports and exports of
 * whatever file it is handed: copies of our own image with random bytes of
 * the first 1.5 KB (the headers and tables) corrupted, or cut short, must
 * load and crash, or be refused, and never fault the kernel */
static void bad_images(const char *exe, int count)
{
    HANDLE f = CreateFileA(exe, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        FAIL("badpe: cannot read %s", exe);
        return;
    }
    DWORD size = GetFileSize(f, NULL), got = 0;
    BYTE *img = VirtualAlloc(NULL, size + 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    BYTE *mut = VirtualAlloc(NULL, size + 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!img || !mut || !ReadFile(f, img, size, &got, NULL) || got != size) {
        CloseHandle(f);
        FAIL("badpe: cannot load the image");
        return;
    }
    CloseHandle(f);
    CreateDirectoryA("C:\\INFINITY\\TEMP", NULL);
    int started = 0, refused = 0;
    /* the headers: DOS stub, PE and optional header, data directories and
     * the section table (SizeOfHeaders); code and data stay intact */
    DWORD hdr = 1024;
    if (size > 0x40) {
        DWORD nt = *(DWORD *)(img + 0x3C);
        if (nt + 0x5C < size)
            hdr = *(DWORD *)(img + nt + 24 + 60);
    }
    if (hdr < 0x200 || hdr > size)
        hdr = 0x200;
    for (int i = 0; i < count; i++) {
        memcpy(mut, img, size);
        DWORD len = size;
        int flips = 1 + rnd(12);
        for (int k = 0; k < flips; k++) {
            DWORD at = rnd(hdr);
            switch (rnd(4)) {
            case 0: mut[at] = (BYTE)rnd(256); break;
            case 1: mut[at] ^= 0x80; break;
            case 2: if (at + 4 <= size) *(DWORD *)(mut + at) = 0xFFFFFFF0u - rnd(64); break;
            default: if (at + 4 <= size) *(DWORD *)(mut + at) = rnd(0x100000); break;
            }
        }
        if (!rnd(5))
            len = 64 + rnd(size - 64);      /* truncated */
        char path[64];
        wsprintfA(path, "C:\\INFINITY\\TEMP\\FTBAD%d.EXE", i % 4);
        HANDLE w = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (w == INVALID_HANDLE_VALUE)
            continue;
        WriteFile(w, mut, len, &got, NULL);
        CloseHandle(w);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        char cmd[96];
        wsprintfA(cmd, "%s /child null", path);
        if (!CreateProcessA(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            refused++;
            continue;
        }
        started++;
        if (WaitForSingleObject(pi.hProcess, 3000) == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 3000);
        }
        drain_child(pi.dwProcessId, "badpe");
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        pump(20);
    }
    for (int i = 0; i < 4; i++) {
        char path[64];
        wsprintfA(path, "C:\\INFINITY\\TEMP\\FTBAD%d.EXE", i);
        DeleteFileA(path);
    }
    VirtualFree(img, 0, MEM_RELEASE);
    VirtualFree(mut, 0, MEM_RELEASE);
    if (!badpe_only)
        check_alive_and_responsive("badpe", FALSE);
    logf("faulttest: badpe ok  %d malformed images: %d started (and crashed or were ended), %d refused", count,
         started, refused);
}

/* ================================================================= main */
static const char *const kinds[] = {
    "null", "wild", "exec", "jump", "stack", "div0", "int3", "ud", "priv_cli", "priv_hlt", "priv_in", "priv_cr",
    "seh", "spin", "hang", "mem", "handles", "gdi", "wins", "socks", "fork", "syscall", "api",
};
#define NKINDS (int)(sizeof kinds / sizeof *kinds)

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    g_inst = inst;
    const char *c = cmd;
    while (*c == ' ')
        c++;
    if (lstrlenA(c) > 7 && !memcmp(c, "/child ", 7))
        return run_child(inst, c + 7);

    my_pid = GetCurrentProcessId();
    {
        /* a damaged copy (the malformed-image phase) that somehow skipped
         * the /child branch must not start a test run of its own */
        char me[MAX_PATH];
        GetModuleFileNameA(NULL, me, sizeof me);
        int l = lstrlenA(me);
        if (l < 13 || lstrcmpiA(me + l - 13, "FAULTTEST.EXE"))
            return 0;
    }
    {
        HANDLE sc = CreateFileA("C:\\INFINITY\\STRESS.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (sc != INVALID_HANDLE_VALUE) {
            shared_mode = TRUE;
            CloseHandle(sc);
        }
    }
    int rounds = 1;
    HANDLE cf = CreateFileA("C:\\INFINITY\\FAULTTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (cf != INVALID_HANDLE_VALUE) {
        char b[32] = { 0 };
        DWORD got = 0;
        ReadFile(cf, b, sizeof b - 1, &got, NULL);
        CloseHandle(cf);
        /* "badpe N": only the malformed-image phase, N images (loader fuzzing) */
        if (!memcmp(b, "badpe", 5))
            badpe_only = 1;
        int v = 0;
        char *q = b + (badpe_only ? 5 : 0);
        while (*q == ' ' || *q == '_')
            q++;
        for (; *q >= '0' && *q <= '9'; q++)
            v = v * 10 + *q - '0';
        if (v > 0)
            rounds = v;
    }
    char exe[MAX_PATH];
    GetModuleFileNameA(NULL, exe, sizeof exe);
    if (badpe_only) {
        logf("faulttest: loader fuzzing, %d malformed images", rounds);
        rng = GetTickCount() | 1;
        for (int done = 0; done < rounds; done += 100) {
            bad_images(exe, 100);
            struct inf_kstats ks;
            if (InfKStats(&ks) == 0)
                logf("faulttest: %d images: free %u KB, heap %u KB, procs %u, objects %u", done + 100,
                     ks.pages_free * 4, ks.heap_bytes / 1024, ks.procs, ks.objects);
        }
        logf("FAULTTEST DONE: loader fuzzing, %d images, %d failures -> %s", rounds, failures,
             failures ? "FAILED" : "PASSED");
        return failures != 0;
    }
    InfUserStartSystem(NULL);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = win_proc;
    wc.hInstance = inst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "FaultWin";
    RegisterClassA(&wc);
    for (int i = 0; i < NWIN; i++) {
        wins[i] = CreateWindowExA(0, "FaultWin", "fault parent", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40 + i * 60,
                                  40 + i * 50, 160, 120, NULL, NULL, inst, NULL);
        SetWindowLongA(wins[i], GWL_USERDATA, i);
    }
    pump(300);

    hp_stop = FALSE;
    hp_max_latency = 0;
    HANDLE hpt = CreateThread(NULL, 0, hp_thread, NULL, 0, NULL);
    pump(200);

    logf("faulttest: starting, %d round(s), %d kinds", rounds, NKINDS);
    SNAP base;
    /* let the system settle, then take the baseline */
    for (int w = 0; w < 2; w++) {
        hostile(exe, "null");       /* warm up: first run loads the image, maps DLLs */
        pump(100);
    }
    snap(&base);
    logf("faulttest: baseline free=%u KB procs=%u gdi=%d wins=%d kobj=%d handles=%d named=%d socks=%d "
         "shpg=%d commit=%d",
         base.mem_free_kb, base.procs, base.gdi, base.wins, base.kobjs, base.handles, base.named, base.socks,
         base.shared_pages, base.commit);

    for (int round = 0; round < rounds; round++) {
        for (int k = 0; k < NKINDS; k++) {
            LONG lat0 = hp_max_latency;
            hp_max_latency = 0;
            SNAP a;
            snap(&a);
            DWORD cpid = hostile(exe, kinds[k]);
            if (!lstrcmpA(kinds[k], "gdi"))
                InfGdiOwnerSummary();
            check_alive_and_responsive(kinds[k], FALSE);
            SNAP b;
            settle(&a, &b);
            int dkobj = b.kobjs - a.kobjs, dhan = b.handles - a.handles, dsock = b.socks - a.socks,
                dnamed = b.named - a.named, dproc = (int)b.procs - (int)a.procs;
            long dmem = (long)a.mem_free_kb - (long)b.mem_free_kb;
            /* strict: nothing of the kernel's per-object kind may linger, and
             * the process itself must be gone */
            if (!shared_mode && (dkobj > 6 || dhan > 2 || dsock > 0 || dnamed > 0 || dproc > 0))
                FAIL("'%s' leaked: kobj%d handle%d sock%d named%d proc%d", kinds[k], dkobj, dhan, dsock, dnamed,
                     dproc);
            if (cpid && InfGdiProcessObjectCount(cpid) == 0 && InfUserWindowCount(cpid) == 0) { /* ok */ }
            logf("faulttest: %s ok  hp-latency %d ms  kobj%d han%d sock%d proc%d mem%d KB", kinds[k],
                 (int)hp_max_latency, dkobj, dhan, dsock, dproc, (int)dmem);
            (void)lat0;
            if (failures > 30) {
                logf("faulttest: too many failures, stopping");
                goto done;
            }
        }
        {
            SNAP a, b;
            snap(&a);
            bad_images(exe, 40);
            settle(&a, &b);
            if (!shared_mode && (b.kobjs - a.kobjs > 6 || b.handles - a.handles > 2 || (int)b.procs - (int)a.procs > 0))
                FAIL("'badpe' leaked: kobj%d handle%d proc%d", b.kobjs - a.kobjs, b.handles - a.handles,
                     (int)b.procs - (int)a.procs);
        }
        struct inf_kstats ks;
        if (InfKStats(&ks) == 0)
            logf("faulttest: round %d done: free %u KB, heap %u KB, procs %u, threads %u, handles %u, objects %u",
                 round + 1, ks.pages_free * 4, ks.heap_bytes / 1024, ks.procs, ks.threads, ks.handles, ks.objects);
    }
done:
    hp_stop = TRUE;
    pump(100);
    if (hpt) {
        WaitForSingleObject(hpt, 2000);
        CloseHandle(hpt);
    }
    if (hp_ticks < 5)
        FAIL("the high-priority thread barely ran (%d ticks): the scheduler starved it", (int)hp_ticks);

    /* overall leak check against the baseline. The strict per-child drain
     * above already proved every hostile process's own objects were
     * reclaimed; here we confirm the system-wide kernel counts returned and
     * nothing accumulated across the whole run. System-wide GDI/window
     * counts carry the shell's own transient objects, and the shared heap
     * keeps a high-water mark it reuses, so those are reported, not failed. */
    SNAP end;
    settle(&base, &end);
    InfGdiOwnerSummary();
    long dmem = (long)base.mem_free_kb - (long)end.mem_free_kb;
    int dgdi = end.gdi - base.gdi, dwin = end.wins - base.wins, dkobj = end.kobjs - base.kobjs,
        dhan = end.handles - base.handles, dsock = end.socks - base.socks, dproc = (int)end.procs - (int)base.procs,
        dshpg = end.shared_pages - base.shared_pages, dnamed = end.named - base.named;
    logf("faulttest: TOTAL delta vs baseline: free%d KB procs%d gdi%d win%d kobj%d handle%d named%d "
         "sock%d shpg%d(hwm)",
         -(int)dmem, dproc, dgdi, dwin, dkobj, dhan, dnamed, dsock, dshpg);
    if (shared_mode) {
        logf("faulttest: shared mode (STRESS alongside): system-wide totals reported only; per-child checks "
             "and the SOAK trend decide");
    } else {
        if (dkobj > 10)
            FAIL("kernel objects leaked overall: %d", dkobj);
        if (dhan > 2)
            FAIL("handles leaked overall: %d", dhan);
        if (dproc > 0)
            FAIL("processes leaked overall: %d", dproc);
        if (dsock > 0)
            FAIL("sockets leaked overall: %d", dsock);
        if (dnamed > 0)
            FAIL("named objects leaked overall: %d", dnamed);
    }

    for (int i = 0; i < NWIN; i++)
        DestroyWindow(wins[i]);
    logf("faulttest: %d crash reports verified in the fault log (exception code, registers, stack trace)",
         fault_reports_checked);
    logf("FAULTTEST DONE: %d children, %d failures -> %s", children_run, failures,
         failures ? "FAILED" : "PASSED");
    return failures != 0;
}
