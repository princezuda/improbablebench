/* Infinity 95 implementation of the Infinity BASIC platform interface.
 * The interpreter runs on its own thread; this file only uses KERNEL32 so it
 * is safe to call from that thread. The window side lives in frontend.c. */
#include <windows.h>
#include "../core/qb.h"
#include "../core/qbexe.h"
#include "plat_win32.h"

/* ------------------------------------------------------------ memory */
void *qb_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void *qb_realloc(void *p, size_t n)
{
    if (!p)
        return qb_alloc(n);
    return HeapReAlloc(GetProcessHeap(), 0, p, n ? n : 1);
}
void qb_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------ shared state */
PlatState g_plat;

void plat_init(void)
{
    InitializeCriticalSection(&g_plat.keylock);
    InitializeCriticalSection(&g_plat.scrlock);
    InitializeCriticalSection(&g_plat.sndlock);
    g_plat.keyevent = CreateEventA(NULL, FALSE, FALSE, NULL);
    g_plat.sndevent = CreateEventA(NULL, FALSE, FALSE, NULL);
    GetModuleFileNameA(NULL, g_plat.exepath, sizeof g_plat.exepath);
}

/* ------------------------------------------------------------ time */
double plat_timer(void)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    /* combine the wall clock with the tick counter for sub-second steps */
    DWORD t = GetTickCount();
    double secs = st.wHour * 3600.0 + st.wMinute * 60.0 + st.wSecond;
    if (!g_plat.tick_base_set || secs != g_plat.last_secs) {
        g_plat.last_secs = secs;
        g_plat.tick_base = t;
        g_plat.tick_base_set = 1;
    }
    double frac = (t - g_plat.tick_base) / 1000.0;
    if (frac > 0.999)
        frac = 0.999;
    /* 18.2 Hz granularity like the original clock */
    double v = secs + frac;
    return (double)((long long)(v * 18.2065)) / 18.2065 + 0.0000001;
}

void plat_date(int *y, int *m, int *d)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    *y = st.wYear, *m = st.wMonth, *d = st.wDay;
}

void plat_time(int *h, int *m, int *s)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    *h = st.wHour, *m = st.wMinute, *s = st.wSecond;
}

void plat_set_date(int y, int m, int d) {}
void plat_set_time(int h, int m, int s) {}

void plat_sleep(double s)
{
    if (s <= 0)
        s = 0.001;
    DWORD ms = (DWORD)(s * 1000.0);
    Sleep(ms ? ms : 1);
}

void plat_sleep_key(double s)
{
    DWORD start = GetTickCount();
    for (;;) {
        if (g_plat.break_flag || g_plat.quit_flag)
            return;
        EnterCriticalSection(&g_plat.keylock);
        int have = g_plat.khead != g_plat.ktail;
        LeaveCriticalSection(&g_plat.keylock);
        if (have)
            return;
        if (s >= 0 && GetTickCount() - start >= (DWORD)(s * 1000.0))
            return;
        WaitForSingleObject(g_plat.keyevent, 20);
    }
}

void plat_vsync(void)
{
    /* 70 Hz frame pacing */
    DWORD now = GetTickCount();
    DWORD frame = (DWORD)(1000 / 70);
    DWORD next = g_plat.last_vsync + frame;
    if (g_plat.last_vsync && now < next && next - now <= frame)
        Sleep(next - now);
    g_plat.last_vsync = GetTickCount();
}

/* ------------------------------------------------------------ keys */
void plat_push_key(int k)
{
    EnterCriticalSection(&g_plat.keylock);
    int next = (g_plat.ktail + 1) % KEYQ;
    if (next != g_plat.khead) {
        g_plat.keys[g_plat.ktail] = k;
        g_plat.ktail = next;
    }
    LeaveCriticalSection(&g_plat.keylock);
    SetEvent(g_plat.keyevent);
}

void plat_clear_keys(void)
{
    EnterCriticalSection(&g_plat.keylock);
    g_plat.khead = g_plat.ktail = 0;
    LeaveCriticalSection(&g_plat.keylock);
}

int plat_key_poll(void)
{
    int k = -1;
    EnterCriticalSection(&g_plat.keylock);
    if (g_plat.khead != g_plat.ktail) {
        k = g_plat.keys[g_plat.khead];
        g_plat.khead = (g_plat.khead + 1) % KEYQ;
    }
    LeaveCriticalSection(&g_plat.keylock);
    if (k < 0 && (g_plat.break_flag || g_plat.quit_flag))
        return KEY_BREAK;
    return k;
}

int plat_key_peek(void)
{
    int k = -1;
    EnterCriticalSection(&g_plat.keylock);
    if (g_plat.khead != g_plat.ktail)
        k = g_plat.keys[g_plat.khead];
    LeaveCriticalSection(&g_plat.keylock);
    return k;
}

int plat_key_wait(void)
{
    for (;;) {
        int k = plat_key_poll();
        if (k != -1)
            return k;
        WaitForSingleObject(g_plat.keyevent, 50);
    }
}

int plat_shift_state(void) { return g_plat.shift_state; }
int plat_last_scancode(void) { return g_plat.last_scan; }

int plat_break_requested(void)
{
    return g_plat.break_flag || g_plat.quit_flag;
}

/* ------------------------------------------------------------ display */
void plat_screen_lock(void) { EnterCriticalSection(&g_plat.scrlock); }
void plat_screen_unlock(void) { LeaveCriticalSection(&g_plat.scrlock); }
void plat_screen_mode_changed(int mode) { g_plat.mode_changed = 1; }

/* ------------------------------------------------------------ sound */
static DWORD WINAPI sound_thread(LPVOID arg)
{
    for (;;) {
        double f = 0, ms = 0;
        int have = 0;
        EnterCriticalSection(&g_plat.sndlock);
        if (g_plat.shead != g_plat.stail) {
            f = g_plat.sfreq[g_plat.shead];
            ms = g_plat.sms[g_plat.shead];
            have = 1;
        }
        LeaveCriticalSection(&g_plat.sndlock);
        if (!have) {
            WaitForSingleObject(g_plat.sndevent, 100);
            continue;
        }
        DWORD start = GetTickCount();
        if (f >= 37 && f <= 32767 && ms >= 1)
            Beep((DWORD)f, (DWORD)ms);
        DWORD spent = GetTickCount() - start;
        if (spent + 1 < ms)
            Sleep((DWORD)ms - spent);
        EnterCriticalSection(&g_plat.sndlock);
        if (g_plat.shead != g_plat.stail) {
            g_plat.shead = (g_plat.shead + 1) % SNDQ;
            g_plat.snotes--;
        }
        LeaveCriticalSection(&g_plat.sndlock);
    }
    return 0;
}

void plat_tone(double freq, double ms)
{
    if (!g_plat.sndthread) {
        DWORD id;
        g_plat.sndthread = CreateThread(NULL, 0, sound_thread, NULL, 0, &id);
    }
    EnterCriticalSection(&g_plat.sndlock);
    int next = (g_plat.stail + 1) % SNDQ;
    if (next != g_plat.shead) {
        g_plat.sfreq[g_plat.stail] = freq;
        g_plat.sms[g_plat.stail] = ms;
        g_plat.stail = next;
        g_plat.snotes++;
        DWORD now = GetTickCount();
        if (g_plat.snd_end < now)
            g_plat.snd_end = now;
        g_plat.snd_end += (DWORD)ms;
    }
    LeaveCriticalSection(&g_plat.sndlock);
    SetEvent(g_plat.sndevent);
}

double plat_sound_queued_ms(void)
{
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_plat.sndlock);
    double r = (g_plat.shead == g_plat.stail || g_plat.snd_end <= now) ? 0 : (double)(g_plat.snd_end - now);
    LeaveCriticalSection(&g_plat.sndlock);
    return r;
}

int plat_sound_queued_notes(void) { return g_plat.snotes; }

void plat_sound_stop(void)
{
    EnterCriticalSection(&g_plat.sndlock);
    if (g_plat.shead != g_plat.stail)
        g_plat.stail = (g_plat.shead + 1) % SNDQ;   /* let the current tone end */
    g_plat.snotes = g_plat.shead != g_plat.stail ? 1 : 0;
    g_plat.snd_end = GetTickCount();
    LeaveCriticalSection(&g_plat.sndlock);
}

/* ------------------------------------------------------------ files */
static int map_err(void)
{
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND: return E_FILENOTFOUND;
    case ERROR_PATH_NOT_FOUND: return E_PATHNOTFOUND;
    case ERROR_ACCESS_DENIED: return E_PERMISSION;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return E_FILEEXISTS;
    case ERROR_TOO_MANY_OPEN_FILES: return E_TOOMANY;
    case ERROR_DISK_FULL: return E_DISKFULL;
    case ERROR_INVALID_NAME: return E_BADNAME;
    }
    return E_PATHACCESS;
}

void *plat_fopen(const char *name, int flags, int *err)
{
    DWORD access = 0, disp;
    if (flags & PF_READ)
        access |= GENERIC_READ;
    if (flags & (PF_WRITE | PF_APPEND | PF_CREATE))
        access |= GENERIC_WRITE;
    if (flags & PF_CREATE)
        disp = CREATE_ALWAYS;
    else if (flags & PF_APPEND)
        disp = OPEN_ALWAYS;
    else
        disp = OPEN_EXISTING;
    HANDLE h = CreateFileA(name, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        *err = map_err();
        return 0;
    }
    *err = 0;
    return (void *)h;
}

int plat_fread(void *h, void *buf, int n)
{
    DWORD got = 0;
    if (!ReadFile((HANDLE)h, buf, (DWORD)n, &got, NULL))
        return -1;
    return (int)got;
}

int plat_fwrite(void *h, const void *buf, int n)
{
    DWORD put = 0;
    if (!WriteFile((HANDLE)h, buf, (DWORD)n, &put, NULL))
        return -1;
    return (int)put;
}

int plat_fseek(void *h, int64_t pos)
{
    LONG hi = (LONG)(pos >> 32);
    DWORD r = SetFilePointer((HANDLE)h, (LONG)(pos & 0xFFFFFFFF), &hi, FILE_BEGIN);
    return r == 0xFFFFFFFF && GetLastError() != NO_ERROR ? -1 : 0;
}

int64_t plat_fsize(void *h)
{
    DWORD hi = 0;
    DWORD lo = GetFileSize((HANDLE)h, &hi);
    return ((int64_t)hi << 32) | lo;
}

void plat_fclose(void *h) { CloseHandle((HANDLE)h); }
int plat_fexists(const char *name) { return GetFileAttributesA(name) != 0xFFFFFFFF; }
int plat_remove(const char *name) { return DeleteFileA(name) ? 0 : map_err(); }

int plat_rename(const char *from, const char *to)
{
    if (GetFileAttributesA(to) != 0xFFFFFFFF)
        return E_FILEEXISTS;
    return MoveFileA(from, to) ? 0 : map_err();
}

int plat_mkdir(const char *name) { return CreateDirectoryA(name, NULL) ? 0 : E_PATHACCESS; }
int plat_rmdir(const char *name) { return RemoveDirectoryA(name) ? 0 : E_PATHACCESS; }
int plat_chdir(const char *name) { return SetCurrentDirectoryA(name) ? 0 : E_PATHNOTFOUND; }
int plat_curdir(char *buf, int n) { return GetCurrentDirectoryA((DWORD)n, buf) > 0; }

int plat_list_dir(const char *pattern, PlatDirEnt *ents, int max)
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int n = 0;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        qb_strlcpy(ents[n].name, fd.cFileName, sizeof ents[n].name);
        ents[n].isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        ents[n].size = fd.nFileSizeLow;
        n++;
    } while (n < max && FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

/* ------------------------------------------------------------ process */
int plat_shell(const char *cmd)
{
    char line[600];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!cmd || !*cmd)
        qb_strlcpy(line, "COMMAND.COM", sizeof line);
    else
        qb_strlcpy(line, cmd, sizeof line);
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        /* try through the command interpreter */
        qb_snprintf(line, sizeof line, "COMMAND.COM /C %s", cmd ? cmd : "");
        if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            return E_FILENOTFOUND;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

const char *plat_command_line(void) { return g_plat.cmdargs; }

const char *plat_getenv(const char *name)
{
    static char buf[512];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof buf);
    return n && n < sizeof buf ? buf : 0;
}

const char *plat_getenv_index(int n)
{
    static char buf[512];
    char *env = GetEnvironmentStringsA();
    if (!env)
        return 0;
    char *p = env;
    const char *r = 0;
    for (int i = 1; *p; i++) {
        if (i == n) {
            qb_strlcpy(buf, p, sizeof buf);
            r = buf;
            break;
        }
        p += lstrlenA(p) + 1;
    }
    FreeEnvironmentStringsA(env);
    return r;
}

int plat_setenv(const char *assign)
{
    char name[256];
    int i = 0;
    while (assign[i] && assign[i] != '=' && i < 255) {
        name[i] = assign[i];
        i++;
    }
    name[i] = 0;
    if (assign[i] != '=')
        return 0;
    return SetEnvironmentVariableA(name, assign[i + 1] ? assign + i + 1 : NULL) != 0;
}

void plat_debug(const char *msg) { OutputDebugStringA(msg); }

/* ------------------------------------------------------------ make EXE */
static int read_all(const char *path, uint8_t **out, int *len)
{
    int err;
    void *h = plat_fopen(path, PF_READ, &err);
    if (!h)
        return 0;
    int64_t n = plat_fsize(h);
    uint8_t *b = qb_alloc((size_t)n + 1);
    int got = plat_fread(h, b, (int)n);
    plat_fclose(h);
    if (got != (int)n) {
        qb_free(b);
        return 0;
    }
    *out = b;
    *len = (int)n;
    return 1;
}

/* QBRUN.EXE lives next to QBASIC.EXE */
static void stub_path(char *out, int n)
{
    qb_strlcpy(out, g_plat.exepath, n);
    int cut = 0;
    for (int i = 0; out[i]; i++)
        if (out[i] == '\\' || out[i] == '/')
            cut = i + 1;
    qb_strlcpy(out + cut, "QBRUN.EXE", n - cut);
}

int plat_make_exe(struct Prog *p, const char *srcname, const char *outname, char *msg, int msglen)
{
    char stub[MAX_PATH], out[MAX_PATH];
    stub_path(stub, sizeof stub);
    uint8_t *sb;
    int sl;
    if (!read_all(stub, &sb, &sl)) {
        qb_snprintf(msg, msglen, "cannot read %s", stub);
        return 0;
    }
    if (outname && *outname)
        qb_strlcpy(out, outname, sizeof out);
    else {
        char base[64];
        const char *b = srcname && *srcname ? srcname : "PROGRAM.BAS";
        for (const char *q = b; *q; q++)
            if (*q == '\\' || *q == '/' || *q == ':')
                b = q + 1;
        int k = 0;
        while (b[k] && b[k] != '.' && k < 60) {
            base[k] = (char)qb_toupper((unsigned char)b[k]);
            k++;
        }
        base[k] = 0;
        qb_snprintf(out, sizeof out, "C:\\APPS\\%s.EXE", base);
    }
    /* create the target folder */
    char dir[MAX_PATH];
    qb_strlcpy(dir, out, sizeof dir);
    int cut = 0;
    for (int i = 0; dir[i]; i++)
        if (dir[i] == '\\' || dir[i] == '/')
            cut = i;
    if (cut > 2) {
        dir[cut] = 0;
        CreateDirectoryA(dir, NULL);
    }
    uint8_t *img;
    int n;
    if (!qbexe_build(sb, sl, p, &img, &n)) {
        qb_free(sb);
        qb_strlcpy(msg, "cannot serialize the program", msglen);
        return 0;
    }
    qb_free(sb);
    int err;
    void *h = plat_fopen(out, PF_WRITE | PF_CREATE, &err);
    if (!h) {
        qb_free(img);
        qb_snprintf(msg, msglen, "cannot write %s", out);
        return 0;
    }
    int w = plat_fwrite(h, img, n);
    plat_fclose(h);
    qb_free(img);
    if (w != n) {
        qb_snprintf(msg, msglen, "disk full writing %s", out);
        return 0;
    }
    qb_strlcpy(msg, out, msglen);
    return 1;
}

/* the program embedded in this very executable, if any */
Prog *plat_embedded_program(void)
{
    uint8_t *b;
    int n;
    if (!read_all(g_plat.exepath, &b, &n))
        return 0;
    Prog *p = qbexe_extract(b, n);
    qb_free(b);
    return p;
}
