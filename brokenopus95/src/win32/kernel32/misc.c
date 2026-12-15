/* Time, environment, command line, version, system information, and
 * starting other programs. */
#include "k32.h"

/* ------------------------------------------------------------------ time */
static void now(SYSTEMTIME *st)
{
    struct inf_time t;
    SYSCALL(SYS_GET_TIME, (u32)&t);
    st->wYear = t.year;
    st->wMonth = t.month;
    st->wDayOfWeek = t.dow;
    st->wDay = t.day;
    st->wHour = t.hour;
    st->wMinute = t.minute;
    st->wSecond = t.second;
    st->wMilliseconds = t.ms;
}

void WINAPI GetSystemTime(LPSYSTEMTIME st) { now(st); }
void WINAPI GetLocalTime(LPSYSTEMTIME st) { now(st); }
BOOL WINAPI SetSystemTime(const SYSTEMTIME *st)
{
    struct inf_time t = { st->wYear, st->wMonth, st->wDayOfWeek, st->wDay, st->wHour, st->wMinute, st->wSecond, 0 };
    return !K32_ERR(SYSCALL(SYS_SET_TIME, (u32)&t));
}
BOOL WINAPI SetLocalTime(const SYSTEMTIME *st) { return SetSystemTime(st); }
void WINAPI GetSystemTimeAsFileTime(LPFILETIME ft)
{
    SYSTEMTIME st;
    now(&st);
    SystemTimeToFileTime(&st, ft);
}

DWORD WINAPI GetTimeZoneInformation(LPTIME_ZONE_INFORMATION tz)
{
    memset(tz, 0, sizeof *tz);
    k32_a2w("Infinity Standard Time", tz->StandardName, 32);
    k32_a2w("Infinity Daylight Time", tz->DaylightName, 32);
    return TIME_ZONE_ID_UNKNOWN;
}
BOOL WINAPI SetTimeZoneInformation(const TIME_ZONE_INFORMATION *tz) { return TRUE; }
BOOL WINAPI SystemTimeToTzSpecificLocalTime(const TIME_ZONE_INFORMATION *tz, const SYSTEMTIME *a, LPSYSTEMTIME b)
{
    *b = *a;
    return TRUE;
}

DWORD WINAPI GetTickCount(void) { return SYSCALL(SYS_TICKS, 0); }

/* The performance counter is the kernel's microsecond clock, the same clock
 * timeGetTime and Sleep run on. It used to be the raw TSC divided by the CPU
 * speed in whole megahertz, which ran a fraction of a percent off the other
 * clocks (a game timing frames with it and sleeping with Sleep drifted). */
BOOL WINAPI QueryPerformanceFrequency(LARGE_INTEGER *f)
{
    f->QuadPart = 1000000;
    return TRUE;
}

BOOL WINAPI QueryPerformanceCounter(LARGE_INTEGER *c)
{
    u64 v;
    SYSCALL(SYS_PERF_COUNTER, (u32)&v, 0);
    c->QuadPart = v;
    return TRUE;
}

BOOL WINAPI GetProcessTimes(HANDLE h, LPFILETIME c, LPFILETIME e, LPFILETIME k, LPFILETIME u)
{
    memset(c, 0, sizeof *c);
    memset(e, 0, sizeof *e);
    memset(k, 0, sizeof *k);
    u64 t = (u64)GetTickCount() * 10000;
    u->dwLowDateTime = (DWORD)t;
    u->dwHighDateTime = (DWORD)(t >> 32);
    return TRUE;
}

BOOL WINAPI GetThreadTimes(HANDLE h, LPFILETIME c, LPFILETIME e, LPFILETIME k, LPFILETIME u)
{
    return GetProcessTimes(h, c, e, k, u);
}

/* ------------------------------------------------------------------ version */
DWORD WINAPI GetVersion(void) { return 0xC0000004; }   /* Windows 95: 4.0, platform bit set */

BOOL WINAPI GetVersionExA(LPOSVERSIONINFOA vi)
{
    if (vi->dwOSVersionInfoSize < sizeof(OSVERSIONINFOA)) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    vi->dwMajorVersion = 4;
    vi->dwMinorVersion = 0;
    vi->dwBuildNumber = 0x040003B6;    /* 4.00.950 */
    vi->dwPlatformId = VER_PLATFORM_WIN32_WINDOWS;
    k_strcpy(vi->szCSDVersion, "");
    return TRUE;
}

BOOL WINAPI GetVersionExW(LPOSVERSIONINFOW vi)
{
    OSVERSIONINFOA a;
    a.dwOSVersionInfoSize = sizeof a;
    GetVersionExA(&a);
    vi->dwMajorVersion = a.dwMajorVersion;
    vi->dwMinorVersion = a.dwMinorVersion;
    vi->dwBuildNumber = a.dwBuildNumber;
    vi->dwPlatformId = a.dwPlatformId;
    vi->szCSDVersion[0] = 0;
    return TRUE;
}

void WINAPI GetSystemInfo(LPSYSTEM_INFO si)
{
    struct inf_sysinfo s;
    SYSCALL(SYS_SYSTEM_INFO, (u32)&s);
    memset(si, 0, sizeof *si);
    si->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_INTEL;
    si->dwPageSize = 4096;
    si->lpMinimumApplicationAddress = (LPVOID)0x10000;
    si->lpMaximumApplicationAddress = (LPVOID)0x7FFEFFFF;
    si->dwActiveProcessorMask = 1;
    si->dwNumberOfProcessors = 1;
    si->dwProcessorType = s.cpu_family >= 5 ? PROCESSOR_INTEL_PENTIUM : PROCESSOR_INTEL_486;
    si->dwAllocationGranularity = 65536;
    si->wProcessorLevel = s.cpu_family > 6 ? 6 : s.cpu_family;
    si->wProcessorRevision = (s.cpu_model << 8);
}

BOOL WINAPI IsProcessorFeaturePresent(DWORD f)
{
    struct inf_sysinfo s;
    SYSCALL(SYS_SYSTEM_INFO, (u32)&s);
    switch (f) {
    case PF_MMX_INSTRUCTIONS_AVAILABLE: return (s.features & 1) != 0;
    case PF_XMMI_INSTRUCTIONS_AVAILABLE: return (s.features & 2) != 0;
    case PF_XMMI64_INSTRUCTIONS_AVAILABLE: return (s.features & 4) != 0;
    case PF_RDTSC_INSTRUCTION_AVAILABLE: return (s.features & 8) != 0;
    case PF_COMPARE_EXCHANGE_DOUBLE: return TRUE;
    default: return FALSE;
    }
}

/* kernel resource counters, for the fault/soak test: a thin wrapper over
 * SYS_KSTATS so a program can watch for leaks (see struct inf_kstats) */
int WINAPI InfKStats(struct inf_kstats *k)
{
    if (!k)
        return -1;
    k->size = sizeof *k;
    return SYSERR(SYSCALL(SYS_KSTATS, (u32)k)) ? -1 : 0;
}

/* how many processes exist now, for the fork-bomb check */
int WINAPI InfProcessCount(void)
{
    struct inf_procinfo pi;
    int n = 0;
    while (!SYSERR(SYSCALL(SYS_PROCESS_INFO, n, (u32)&pi)))
        n++;
    return n;
}

void WINAPI GlobalMemoryStatus(LPMEMORYSTATUS ms)
{
    struct inf_memstatus m;
    SYSCALL(SYS_MEMORY_STATUS, (u32)&m);
    ms->dwLength = sizeof *ms;
    ms->dwTotalPhys = m.total_kb * 1024;
    ms->dwAvailPhys = m.free_kb * 1024;
    ms->dwMemoryLoad = m.total_kb ? 100 - (m.free_kb * 100 / m.total_kb) : 0;
    ms->dwTotalPageFile = ms->dwTotalPhys * 2;
    ms->dwAvailPageFile = ms->dwAvailPhys * 2;
    ms->dwTotalVirtual = 0x7FFE0000;
    ms->dwAvailVirtual = 0x7FFE0000 - m.committed_kb * 1024;
}

BOOL WINAPI GlobalMemoryStatusEx(LPMEMORYSTATUSEX ms)
{
    MEMORYSTATUS m;
    GlobalMemoryStatus(&m);
    ms->dwMemoryLoad = m.dwMemoryLoad;
    ms->ullTotalPhys = m.dwTotalPhys;
    ms->ullAvailPhys = m.dwAvailPhys;
    ms->ullTotalPageFile = m.dwTotalPageFile;
    ms->ullAvailPageFile = m.dwAvailPageFile;
    ms->ullTotalVirtual = m.dwTotalVirtual;
    ms->ullAvailVirtual = m.dwAvailVirtual;
    ms->ullAvailExtendedVirtual = 0;
    return TRUE;
}

BOOL WINAPI GetComputerNameA(LPSTR buf, LPDWORD n)
{
    /* the name lives in the registry, where the network settings change it */
    char name[MAX_COMPUTERNAME_LENGTH + 1] = "INFINITY95";
    u32 key = 0, disp = 0, type = 0, size = sizeof name;
    if (!K32_ERR(SYSCALL(SYS_REG_OPEN, 0x80000002u, (u32)"System\\CurrentControlSet\\Control\\ComputerName\\ComputerName",
                         0, (u32)&key, (u32)&disp, 0))) {
        char tmp[64];
        u32 sz = sizeof tmp;
        if (!K32_ERR(SYSCALL(SYS_REG_QUERY, key, (u32)"ComputerName", (u32)&type, (u32)tmp, (u32)&sz)) &&
            type == REG_SZ && sz > 1 && sz <= sizeof name) {
            k_strncpy0(name, tmp, sizeof name);
        }
        SYSCALL(SYS_REG_CLOSE, key);
        (void)size;
    }
    DWORD l = k_strlen(name);
    if (*n <= l) {
        *n = l + 1;
        set_last_error(ERROR_BUFFER_OVERFLOW);
        return FALSE;
    }
    k_strcpy(buf, name);
    *n = l;
    return TRUE;
}

BOOL WINAPI GetComputerNameW(LPWSTR buf, LPDWORD n)
{
    char a[32];
    DWORD l = sizeof a;
    if (!GetComputerNameA(a, &l))
        return FALSE;
    if (*n <= l) {
        *n = l + 1;
        return FALSE;
    }
    k32_a2w(a, buf, *n);
    *n = l;
    return TRUE;
}

BOOL WINAPI SetComputerNameA(LPCSTR n) { return TRUE; }

/* ------------------------------------------------------------------ command line */
LPSTR WINAPI GetCommandLineA(void) { return (LPSTR)inf_peb()->cmdline; }

LPWSTR WINAPI GetCommandLineW(void)
{
    u32 *pd = pdata();
    if (!pd[PD_CMDW])
        pd[PD_CMDW] = (u32)k32_a2w_alloc(GetCommandLineA());
    return (LPWSTR)pd[PD_CMDW];
}

void WINAPI GetStartupInfoA(LPSTARTUPINFOA si)
{
    struct inf_peb *peb = inf_peb();
    memset(si, 0, sizeof *si);
    si->cb = sizeof *si;
    si->dwFlags = STARTF_USESHOWWINDOW;
    si->wShowWindow = peb->show_cmd ? (WORD)peb->show_cmd : SW_SHOWNORMAL;
    si->lpTitle = (LPSTR)peb->image_path;
    si->hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si->hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si->hStdError = GetStdHandle(STD_ERROR_HANDLE);
}

void WINAPI GetStartupInfoW(LPSTARTUPINFOW si)
{
    STARTUPINFOA a;
    GetStartupInfoA(&a);
    memset(si, 0, sizeof *si);
    si->cb = sizeof *si;
    si->dwFlags = a.dwFlags;
    si->wShowWindow = a.wShowWindow;
    si->hStdInput = a.hStdInput;
    si->hStdOutput = a.hStdOutput;
    si->hStdError = a.hStdError;
}

/* ------------------------------------------------------------------ environment */
static char *env_block(void) { return (char *)inf_peb()->env; }

static int env_size(const char *e)
{
    const char *p = e;
    while (*p)
        p += k_strlen(p) + 1;
    return p - e + 1;
}

LPCH WINAPI GetEnvironmentStrings(void) { return env_block(); }

LPWCH WINAPI GetEnvironmentStringsW(void)
{
    char *e = env_block();
    int n = env_size(e);
    WCHAR *w = k32_alloc(n * 2);
    for (int i = 0; i < n; i++)
        w[i] = (u8)e[i];
    return w;
}

BOOL WINAPI FreeEnvironmentStringsA(LPCH p) { return TRUE; }
BOOL WINAPI FreeEnvironmentStringsW(LPWCH p)
{
    k32_free(p);
    return TRUE;
}

DWORD WINAPI GetEnvironmentVariableA(LPCSTR name, LPSTR buf, DWORD n)
{
    int nl = k_strlen(name);
    for (char *p = env_block(); p && *p; p += k_strlen(p) + 1) {
        if (!k_strnicmp(p, name, nl) && p[nl] == '=') {
            const char *v = p + nl + 1;
            DWORD vl = k_strlen(v);
            if (!buf || n <= vl)
                return vl + 1;
            k_strcpy(buf, v);
            return vl;
        }
    }
    set_last_error(ERROR_ENVVAR_NOT_FOUND);
    return 0;
}

BOOL WINAPI SetEnvironmentVariableA(LPCSTR name, LPCSTR value)
{
    char *old = env_block();
    int oldsize = env_size(old);
    int nl = k_strlen(name);
    int add = value ? nl + 1 + k_strlen(value) + 1 : 0;
    char *nb = k32_alloc(oldsize + add + 2);
    if (!nb)
        return FALSE;
    char *o = nb;
    for (char *p = old; *p; p += k_strlen(p) + 1) {
        if (!k_strnicmp(p, name, nl) && p[nl] == '=')
            continue;
        k_strcpy(o, p);
        o += k_strlen(p) + 1;
    }
    if (value) {
        rtl_snprintf(o, add + 1, "%s=%s", name, value);
        o += add;
    }
    *o = 0;
    inf_peb()->env = (u32)nb;
    return TRUE;
}

DWORD WINAPI ExpandEnvironmentStringsA(LPCSTR src, LPSTR dst, DWORD n)
{
    char out[4096];
    DWORD k = 0;
    for (const char *p = src; *p && k < sizeof out - 1;) {
        if (*p == '%') {
            const char *e = p + 1;
            while (*e && *e != '%')
                e++;
            if (*e == '%' && e > p + 1) {
                char name[128];
                int l = e - p - 1;
                if (l > 127)
                    l = 127;
                memcpy(name, p + 1, l);
                name[l] = 0;
                char val[1024];
                DWORD vl = GetEnvironmentVariableA(name, val, sizeof val);
                if (vl && vl < sizeof val) {
                    for (DWORD i = 0; i < vl && k < sizeof out - 1; i++)
                        out[k++] = val[i];
                    p = e + 1;
                    continue;
                }
            }
        }
        out[k++] = *p++;
    }
    out[k] = 0;
    if (!dst || n <= k)
        return k + 1;
    k_strcpy(dst, out);
    return k + 1;
}

/* ------------------------------------------------------------------ processes */
static int first_token(const char *cmd, char *out, int n)
{
    const char *p = cmd;
    while (*p == ' ' || *p == '\t')
        p++;
    int k = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && k < n - 1)
            out[k++] = *p++;
    } else {
        while (*p && *p != ' ' && *p != '\t' && k < n - 1)
            out[k++] = *p++;
    }
    out[k] = 0;
    return k;
}

static bool resolve_program(const char *name, char *full)
{
    char dir[MAX_PATH];
    DWORD r = SearchPathA(NULL, name, ".EXE", MAX_PATH, full, NULL);
    if (r)
        return true;
    static const char *const exts[] = { ".COM", ".BAT", NULL };
    for (int i = 0; exts[i]; i++)
        if (SearchPathA(NULL, name, exts[i], MAX_PATH, full, NULL))
            return true;
    /* WinApps folder and PATH */
    char path[1024];
    if (GetEnvironmentVariableA("PATH", path, sizeof path)) {
        if (SearchPathA(path, name, ".EXE", MAX_PATH, full, NULL))
            return true;
        if (SearchPathA(path, name, ".COM", MAX_PATH, full, NULL))
            return true;
    }
    GetWindowsDirectoryA(dir, sizeof dir);
    k_strcpy(dir + k_strlen(dir), "\\WINAPPS");
    if (SearchPathA(dir, name, ".EXE", MAX_PATH, full, NULL))
        return true;
    return false;
}

BOOL WINAPI CreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit,
                           DWORD flags, LPVOID env, LPCSTR dir, LPSTARTUPINFOA si, LPPROCESS_INFORMATION pi)
{
    char prog[MAX_PATH], full[MAX_PATH];
    if (app && *app)
        k_strncpy0(prog, app, sizeof prog);
    else if (cmd)
        first_token(cmd, prog, sizeof prog);
    else {
        set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!resolve_program(prog, full)) {
        set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE;
    }
    char cl[1024];
    k_strncpy0(cl, cmd && *cmd ? cmd : full, sizeof cl);
    u32 show = (si && (si->dwFlags & STARTF_USESHOWWINDOW)) ? si->wShowWindow : SW_SHOWNORMAL;
    u32 ids[4] = { 0 };
    /* batch files and DOS programs run in a DOS virtual machine */
    int fl = k_strlen(full);
    bool bat = fl > 4 && !k_stricmp(full + fl - 4, ".BAT");
    BOOL stdset = k32_console_child_std(si);     /* STARTF_USESTDHANDLES for the kernel */
    if (!env)
        env = env_block();                       /* the child inherits this process's environment */
    u32 r = bat ? (u32)-5000 : SYSCALL(SYS_CREATE_PROCESS, (u32)full, (u32)cl, flags, (u32)dir, (u32)env, show,
                                      (u32)ids);
    if ((int)r == -5000 || (int)r == -5001) {
        /* DOS (5000) or Win16 (5001): hand to the host program */
        char host[MAX_PATH * 2];
        const char *args = cl;
        char tok[MAX_PATH];
        first_token(cl, tok, sizeof tok);
        const char *rest = cl;
        while (*rest == ' ') rest++;
        if (*rest == '"') {
            rest++;
            while (*rest && *rest != '"') rest++;
            if (*rest) rest++;
        } else {
            while (*rest && *rest != ' ') rest++;
        }
        (void)args;
        /* batch files run in the command interpreter, DOS programs in the DOS
         * virtual machine host window, Win16 programs in the Win16 host */
        const char *hexe;
        if (bat) {
            hexe = "C:\\INFINITY\\PROMPT.EXE";
            rtl_snprintf(host, sizeof host, "C:\\INFINITY\\PROMPT.EXE /C \"%s\"%s", full, rest);
        } else if ((int)r == -5000) {
            hexe = "C:\\INFINITY\\SYSTEM\\DOSWIN.EXE";
            rtl_snprintf(host, sizeof host, "C:\\INFINITY\\SYSTEM\\DOSWIN.EXE \"%s\"%s", full, rest);
        } else {
            hexe = "C:\\INFINITY\\SYSTEM\\WIN16HST.EXE";
            rtl_snprintf(host, sizeof host, "C:\\INFINITY\\SYSTEM\\WIN16HST.EXE \"%s\"%s", full, rest);
        }
        r = SYSCALL(SYS_CREATE_PROCESS, (u32)hexe, (u32)host, flags, (u32)dir, (u32)env, show, (u32)ids);
    }
    if (stdset)
        k32_console_child_std(NULL);
    if (K32_ERR(r))
        return FALSE;
    if (pi) {
        pi->dwProcessId = ids[0];
        pi->dwThreadId = ids[1];
        pi->hProcess = (HANDLE)ids[2];
        pi->hThread = (HANDLE)ids[3];
    } else {
        CloseHandle((HANDLE)ids[2]);
        CloseHandle((HANDLE)ids[3]);
    }
    return TRUE;
}

BOOL WINAPI CreateProcessW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta,
                           BOOL inherit, DWORD flags, LPVOID env, LPCWSTR dir, LPSTARTUPINFOW si,
                           LPPROCESS_INFORMATION pi)
{
    char a[MAX_PATH], c[1024], d[MAX_PATH];
    if (app)
        k32_w2a(app, a, sizeof a);
    if (cmd)
        k32_w2a(cmd, c, sizeof c);
    if (dir)
        k32_w2a(dir, d, sizeof d);
    STARTUPINFOA sa;
    memset(&sa, 0, sizeof sa);
    sa.cb = sizeof sa;
    if (si) {
        sa.dwFlags = si->dwFlags;
        sa.wShowWindow = si->wShowWindow;
        sa.hStdInput = si->hStdInput;
        sa.hStdOutput = si->hStdOutput;
        sa.hStdError = si->hStdError;
    }
    return CreateProcessA(app ? a : NULL, cmd ? c : NULL, pa, ta, inherit, flags, env, dir ? d : NULL, &sa, pi);
}

UINT WINAPI WinExec(LPCSTR cmd, UINT show)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = (WORD)show;
    char buf[1024];
    k_strncpy0(buf, cmd, sizeof buf);
    if (!CreateProcessA(NULL, buf, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND ? 2 : e == ERROR_PATH_NOT_FOUND ? 3 : 11;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 33;
}

/* ------------------------------------------------------------------ misc */
BOOL WINAPI Beep(DWORD freq, DWORD ms)
{
    SYSCALL(SYS_BEEP, freq, ms);
    return TRUE;
}

DWORD WINAPI GetLogicalDriveStringsW(DWORD n, LPWSTR buf)
{
    char tmp[128];
    DWORD r = GetLogicalDriveStringsA(sizeof tmp, tmp);
    if (r > n)
        return r;
    for (DWORD i = 0; i <= r; i++)
        buf[i] = (u8)tmp[i];
    return r;
}

BOOL WINAPI GetUserNameA_k32(LPSTR buf, LPDWORD n);

void WINAPI SetLastErrorAndExit(void) {}

/* thunking and VxD entry points that exist on Windows 95 */
DWORD WINAPI VxDCall0(DWORD service) { return 0; }
BOOL WINAPI ThunkConnect32(LPVOID a, LPSTR b, LPSTR c, LPSTR d, DWORD e, LPVOID f) { return TRUE; }
DWORD WINAPI LoadLibrary16(LPCSTR n) { return 0; }
void WINAPI FreeLibrary16(DWORD h) {}
DWORD WINAPI GetProcAddress16(DWORD h, LPCSTR n) { return 0; }
DWORD WINAPI MapLS(LPVOID p) { return (DWORD)p; }
void WINAPI UnMapLS(DWORD p) {}
LPVOID WINAPI MapSL(DWORD p) { return (LPVOID)p; }
void WINAPI _DebugOut(void) {}
DWORD WINAPI GetProcessVersion(DWORD pid) { return 0x00040000; }
BOOL WINAPI SetProcessShutdownParameters(DWORD a, DWORD b) { return TRUE; }
BOOL WINAPI GetProcessShutdownParameters(LPDWORD a, LPDWORD b)
{
    *a = 0x280;
    *b = 0;
    return TRUE;
}
BOOL WINAPI SetProcessWorkingSetSize(HANDLE h, SIZE_T a, SIZE_T b) { return TRUE; }
BOOL WINAPI GetProcessWorkingSetSize(HANDLE h, PSIZE_T a, PSIZE_T b)
{
    *a = 1 << 20;
    *b = 16 << 20;
    return TRUE;
}
DWORD WINAPI GetCurrentProcessorNumber(void) { return 0; }
UINT WINAPI SetConsoleCtrlHandlerDummy(void) { return 0; }
BOOL WINAPI RegisterServiceProcess(DWORD pid, DWORD type) { return TRUE; }
BOOL WINAPI SetSystemPowerState(BOOL s, BOOL f) { return TRUE; }
BOOL WINAPI GetSystemPowerStatus(LPSYSTEM_POWER_STATUS s)
{
    memset(s, 0, sizeof *s);
    s->ACLineStatus = 1;
    s->BatteryFlag = 128;
    s->BatteryLifePercent = 255;
    s->BatteryLifeTime = (DWORD)-1;
    s->BatteryFullLifeTime = (DWORD)-1;
    return TRUE;
}
DWORD WINAPI GetDllDirectoryA(DWORD n, LPSTR b) { if (n) b[0] = 0; return 0; }
BOOL WINAPI SetDllDirectoryA(LPCSTR p) { return TRUE; }
void WINAPI GetNativeSystemInfo(LPSYSTEM_INFO si) { GetSystemInfo(si); }
UINT WINAPI GetSystemDirectoryW(LPWSTR b, UINT n)
{
    char a[MAX_PATH];
    UINT l = GetSystemDirectoryA(a, sizeof a);
    if (n <= l)
        return l + 1;
    k32_a2w(a, b, n);
    return l;
}
UINT WINAPI GetWindowsDirectoryW(LPWSTR b, UINT n)
{
    char a[MAX_PATH];
    UINT l = GetWindowsDirectoryA(a, sizeof a);
    if (n <= l)
        return l + 1;
    k32_a2w(a, b, n);
    return l;
}
