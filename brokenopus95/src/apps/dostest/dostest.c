/*
 * DOSTEST.EXE: DOS virtual machine self test, started at boot by the kernel
 * when C:\INFINITY\DOSTEST.CFG exists. Runs every DOS program the file lists,
 * one at a time, in a test VM and reports how each one ended to the debug log
 * (APP.LOG and the serial port) as "dostest: ...". The DOS programs' own
 * console output and their screens at exit go to DOS.LOG.
 *
 * DOSTEST.CFG, one program per line, '#' starts a comment:
 *     <timeout seconds>[=code] <program> [arguments]
 *     W <timeout seconds>[=code] <program> [arguments]
 *     D <timeout seconds>[=code] <program> [arguments]
 *     F <timeout seconds>[=code] <program> [arguments]
 * A relative program name is looked up in C:\INFINITY\DOSTEST, which is also
 * the current directory. A plain line creates the VM directly with
 * SYS_VM_CREATE and VMF_TEST, so the program can use the debug port commands
 * (!shot, !text, !keys). A "W" line starts the program with CreateProcess,
 * which runs it inside a DOSWIN.EXE window, and checks that its exit code
 * comes back as the process exit code; a "D" line starts DOSWIN.EXE with the
 * program on its command line, an "F" line the same maximised (DOSWIN /MAX,
 * the full-screen view). The expected exit code is 0 unless "=code"
 * follows the timeout; "=254" expects the program to still be running at the
 * timeout and checks that closing it works. "S <program> [arguments]" starts a Windows program and
 * does not wait for it (INFSYS.EXE, for keyboard input on a system with no
 * shell running).
 */
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

#define TESTDIR "C:\\INFINITY\\DOSTEST"
static int passed, failed;

static void logf(const char *fmt, ...)
{
    char buf[400] = "dostest: ";
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf + 9, sizeof buf - 9, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static int is_space(char c) { return c == ' ' || c == '\t'; }

static void full_path(const char *prog, char *out, int n)
{
    int abs = 0;
    for (const char *p = prog; *p; p++)
        if (*p == '\\' || *p == ':')
            abs = 1;
    if (abs)
        rtl_snprintf(out, n, "%s", prog);
    else
        rtl_snprintf(out, n, "%s\\%s", TESTDIR, prog);
}

/* a program named by full path runs in its own folder, as a game expects */
static void dir_of(const char *path, char *dir, int n)
{
    rtl_snprintf(dir, n, "%s", path);
    char *slash = NULL;
    for (char *p = dir; *p; p++)
        if (*p == '\\')
            slash = p;
    if (slash && slash - dir > 2)
        *slash = 0;
    else if (slash)
        slash[1] = 0;
}

/* a VM made directly, in test mode */
static void run_vm(const char *prog, const char *args, DWORD timeout_s, u32 expect)
{
    char path[MAX_PATH];
    full_path(prog, path, sizeof path);
    DWORD t0 = GetTickCount();
    char dir[MAX_PATH];
    dir_of(path, dir, sizeof dir);
    u32 h = SYSCALL(SYS_VM_CREATE, (u32)path, (u32)args, (u32)dir, VMF_TEST);
    if (SYSERR(h)) {
        logf("%-12s cannot start: error %d", prog, -(int)h);
        failed++;
        return;
    }
    const struct vm_shared *sh = (const struct vm_shared *)SYSCALL(SYS_VM_INFO, h);
    if (SYSERR((u32)sh) || sh->magic != VM_SHARED_MAGIC)
        sh = NULL;
    DWORD w = WaitForSingleObject((HANDLE)h, timeout_s * 1000);
    int timed_out = w != WAIT_OBJECT_0;
    if (timed_out) {
        SYSCALL(SYS_VM_CONTROL, h, VMC_CLOSE, 254);
        WaitForSingleObject((HANDLE)h, 5000);
    }
    u32 code = 0xFFFFFFFF;
    u32 st = SYSCALL(SYS_VM_STATE, h, (u32)&code);
    /* "=254" expects the harness to have to close the program at the timeout */
    int ok = st == VM_STATE_EXITED && code == expect && (!timed_out || expect == 254);
    if (sh)
        logf("%-12s %s, exit code %u, %u ms, %u frames, last mode %02x %ux%u", prog,
             timed_out ? "TIMEOUT" : "ended", code, GetTickCount() - t0, sh->frames, sh->mode, sh->width,
             sh->height);
    else
        logf("%-12s %s, exit code %u, %u ms", prog, timed_out ? "TIMEOUT" : "ended", code, GetTickCount() - t0);
    logf("%-12s %s", prog, ok ? "ok" : "FAILED");
    if (ok)
        passed++;
    else
        failed++;
    if (sh)
        UnmapViewOfFile(sh);
    CloseHandle((HANDLE)h);
}

/* a DOS program started like any other program: it runs in DOSWIN.EXE */
static void run_process(const char *prog, const char *args, DWORD timeout_s, u32 expect, int direct)
{
    char path[MAX_PATH], cmd[400];
    full_path(prog, path, sizeof path);
    if (direct)
        rtl_snprintf(cmd, sizeof cmd, "C:\\INFINITY\\SYSTEM\\DOSWIN.EXE %s%s%s%s", direct == 2 ? "/MAX " : "", path,
                     args[0] ? " " : "", args);
    else
        rtl_snprintf(cmd, sizeof cmd, "%s%s%s", path, args[0] ? " " : "", args);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    DWORD t0 = GetTickCount();
    char dir[MAX_PATH];
    dir_of(path, dir, sizeof dir);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        logf("%-12s CreateProcess failed: error %u", prog, GetLastError());
        failed++;
        return;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, timeout_s * 1000);
    if (w != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 254);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0xFFFFFFFF;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    int ok = code == expect && (w == WAIT_OBJECT_0 || expect == 254);
    logf("%-12s %s: %s, exit code %u (want %u), %u ms: %s", prog,
         direct == 2 ? "in DOSWIN.EXE /MAX" : direct ? "in DOSWIN.EXE" : "by CreateProcess", w == WAIT_OBJECT_0 ? "ended" : "TIMEOUT", code, expect,
         GetTickCount() - t0, ok ? "ok" : "FAILED");
    if (ok)
        passed++;
    else
        failed++;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    HANDLE f = CreateFileA("C:\\INFINITY\\DOSTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        logf("no C:\\INFINITY\\DOSTEST.CFG");
        return 1;
    }
    static char buf[8192];
    DWORD got = 0;
    ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    buf[got] = 0;
    MEMORYSTATUS ms0, ms1;
    ms0.dwLength = sizeof ms0;
    GlobalMemoryStatus(&ms0);
    logf("starting, %u KB of memory free", (unsigned)(ms0.dwAvailPhys / 1024));
    char *p = buf;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n')
            p++;
        if (*p)
            *p++ = 0;
        for (char *q = line; *q; q++)
            if (*q == '#' || *q == '\r') {
                *q = 0;
                break;
            }
        while (is_space(*line))
            line++;
        if ((line[0] == 'S' || line[0] == 's') && is_space(line[1])) {
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof si);
            si.cb = sizeof si;
            line += 2;
            while (is_space(*line))
                line++;
            if (CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                logf("started %s", line);
                Sleep(1000);
            } else {
                logf("cannot start %s: error %u", line, GetLastError());
            }
            continue;
        }
        int via_host = 0;
        if ((line[0] == 'W' || line[0] == 'w' || line[0] == 'D' || line[0] == 'd' || line[0] == 'F' ||
             line[0] == 'f') && is_space(line[1])) {
            via_host = (line[0] | 0x20) == 'w' ? 1 : (line[0] | 0x20) == 'd' ? 2 : 3;
            line += 2;
            while (is_space(*line))
                line++;
        }
        if (!*line)
            continue;
        DWORD timeout = 0;
        while (*line >= '0' && *line <= '9')
            timeout = timeout * 10 + (*line++ - '0');
        if (!timeout)
            timeout = 20;
        u32 expect = 0;
        if (*line == '=') {
            line++;
            while (*line >= '0' && *line <= '9')
                expect = expect * 10 + (*line++ - '0');
        }
        while (is_space(*line))
            line++;
        char prog[MAX_PATH];
        int n = 0;
        while (*line && !is_space(*line) && n < MAX_PATH - 1)
            prog[n++] = *line++;
        prog[n] = 0;
        while (is_space(*line))
            line++;
        char *end = line;
        while (*end)
            end++;
        while (end > line && is_space(end[-1]))
            *--end = 0;
        if (!prog[0])
            continue;
        if (via_host)
            run_process(prog, line, timeout, expect, via_host - 1);
        else
            run_vm(prog, line, timeout, expect);
    }
    Sleep(500);                         /* let the last VM's process be reaped */
    ms1.dwLength = sizeof ms1;
    GlobalMemoryStatus(&ms1);
    logf("finished: %d passed, %d failed, %u KB of memory free (%d KB less than at the start)", passed, failed,
         (unsigned)(ms1.dwAvailPhys / 1024), (int)((long long)ms0.dwAvailPhys - (long long)ms1.dwAvailPhys) / 1024);
    return failed;
}
