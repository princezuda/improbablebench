/* Boot-time self test: exercises the loader, heap, files, threads, sync and
 * structured exception handling, logging every result to APP.LOG. */
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
static int failures;

static void report(const char *what, int ok)
{
    char buf[256];
    rtl_snprintf(buf, sizeof buf, "selftest: %-40s %s", what, ok ? "ok" : "FAILED");
    OutputDebugStringA(buf);
    if (!ok)
        failures++;
}

static volatile LONG counter;
static DWORD WINAPI worker(LPVOID p)
{
    for (int i = 0; i < 1000; i++)
        InterlockedIncrement(&counter);
    return (DWORD)p + 1;
}

typedef struct REG { struct REG *prev; void *handler; } REG;
static volatile int handled;
static DWORD saved_esp, saved_ebp, resume_eip;

static int __cdecl av_handler(EXCEPTION_RECORD *rec, void *frame, CONTEXT *ctx, void *dc)
{
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && !(rec->ExceptionFlags & 2)) {
        handled = 1;
        /* skip the faulting "movl %eax, (0)" (5 bytes: a3 00 00 00 00) */
        ctx->Eip += 5;
        return ExceptionContinueExecution;
    }
    return ExceptionContinueSearch;
}

static int seh_test(void)
{
    REG r;
    handled = 0;
    __asm__ volatile("movl %%fs:0, %%eax\n\tmovl %%eax, %0" : "=m"(r.prev) :: "eax");
    r.handler = (void *)av_handler;
    __asm__ volatile("movl %0, %%fs:0" :: "r"(&r) : "memory");
    __asm__ volatile(".byte 0xa3, 0, 0, 0, 0" ::: "memory");   /* mov [0], eax */
    __asm__ volatile("movl %0, %%fs:0" :: "r"(r.prev) : "memory");
    return handled;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    OutputDebugStringA("selftest: starting");
    char path[MAX_PATH];
    report("GetModuleFileName", GetModuleFileNameA(NULL, path, sizeof path) > 0);
    OutputDebugStringA(path);

    /* heap */
    char *blocks[200];
    int ok = 1;
    for (int i = 0; i < 200; i++) {
        blocks[i] = HeapAlloc(GetProcessHeap(), 0, 16 + i * 37);
        if (!blocks[i])
            ok = 0;
        else
            memset(blocks[i], i, 16 + i * 37);
    }
    for (int i = 0; i < 200; i += 2)
        HeapFree(GetProcessHeap(), 0, blocks[i]);
    for (int i = 1; i < 200; i += 2)
        if (blocks[i][0] != (char)i || blocks[i][15 + i * 37] != (char)i)
            ok = 0;
    void *big = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 3 * 1024 * 1024);
    ok &= big != NULL && ((char *)big)[3 * 1024 * 1024 - 1] == 0;
    HeapFree(GetProcessHeap(), 0, big);
    report("heap alloc/free/coalesce", ok);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 100);
    char *gp = GlobalLock(g);
    lstrcpyA(gp, "moveable");
    GlobalUnlock(g);
    report("GlobalAlloc moveable", g && GlobalHandle(gp) == g && !lstrcmpA(GlobalLock(g), "moveable"));
    GlobalUnlock(g);
    GlobalFree(g);

    /* files */
    CreateDirectoryA("C:\\INFINITY\\TEMP", NULL);
    HANDLE h = CreateFileA("C:\\INFINITY\\TEMP\\Self Test Long Name.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0,
                           NULL);
    DWORD n = 0;
    const char *text = "Infinity 95 file test\r\n";
    WriteFile(h, text, lstrlenA(text), &n, NULL);
    CloseHandle(h);
    char buf[64] = { 0 };
    h = CreateFileA("C:\\INFINITY\\TEMP\\SELFTE~1.TXT", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    ReadFile(h, buf, sizeof buf - 1, &n, NULL);
    report("file write/read via short name", h != INVALID_HANDLE_VALUE && !lstrcmpA(buf, text));
    report("GetFileSize", GetFileSize(h, NULL) == (DWORD)lstrlenA(text));
    CloseHandle(h);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA("C:\\INFINITY\\TEMP\\*.txt", &fd);
    report("FindFirstFile long name", f != INVALID_HANDLE_VALUE && !lstrcmpA(fd.cFileName, "Self Test Long Name.txt"));
    FindClose(f);
    report("DeleteFile", DeleteFileA("C:\\INFINITY\\TEMP\\Self Test Long Name.txt"));
    report("file gone", GetFileAttributesA("C:\\INFINITY\\TEMP\\Self Test Long Name.txt") == INVALID_FILE_ATTRIBUTES);
    SetCurrentDirectoryA("C:\\INFINITY\\TEMP");
    SetCurrentDirectoryA("../");
    GetCurrentDirectoryA(sizeof buf, buf);
    report("cd ../ goes up one level", !lstrcmpiA(buf, "C:\\INFINITY"));

    /* INI files */
    WritePrivateProfileStringA("Test", "Answer", "42", "SELFTEST.INI");
    report("INI round trip", GetPrivateProfileIntA("Test", "Answer", 0, "SELFTEST.INI") == 42);

    /* threads */
    HANDLE th[4];
    for (int i = 0; i < 4; i++)
        th[i] = CreateThread(NULL, 0, worker, (LPVOID)i, 0, NULL);
    DWORD w = WaitForMultipleObjects(4, th, TRUE, 10000);
    DWORD code = 0;
    GetExitCodeThread(th[3], &code);
    report("4 threads, wait all", w == WAIT_OBJECT_0 && counter == 4000 && code == 4);
    for (int i = 0; i < 4; i++)
        CloseHandle(th[i]);

    /* events and critical sections */
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    report("wait timeout", WaitForSingleObject(ev, 50) == WAIT_TIMEOUT);
    SetEvent(ev);
    report("auto-reset event", WaitForSingleObject(ev, 0) == WAIT_OBJECT_0 && WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);
    CloseHandle(ev);
    CRITICAL_SECTION cs;
    InitializeCriticalSection(&cs);
    EnterCriticalSection(&cs);
    EnterCriticalSection(&cs);
    LeaveCriticalSection(&cs);
    LeaveCriticalSection(&cs);
    report("critical section recursion", cs.LockCount == -1);

    /* structured exception handling */
    report("SEH access violation handled", seh_test());

    DWORD t0 = GetTickCount();
    Sleep(100);
    DWORD dt = GetTickCount() - t0;
    report("Sleep(100)", dt >= 95 && dt < 400);

    rtl_snprintf(buf, sizeof buf, "selftest: finished, %d failures", failures);
    OutputDebugStringA(buf);
    return failures;
}
