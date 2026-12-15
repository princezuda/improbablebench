/* Boot-time test of Infinity BASIC (runs when C:\INFINITY\QBTEST.CFG exists).
 *
 * Writes a BASIC program to C:\APPS, compiles it with QBASIC.EXE /MAKE into a
 * standalone C:\APPS\QBTEST.EXE, runs that EXE and checks the file it writes;
 * runs the same program through QBASIC.EXE /RUN; compiles every sample into
 * C:\APPS; opens the IDE on a sample and closes it again. Every result is
 * logged as "qbtest: <what> ok|FAILED".
 *
 * Lines in QBTEST.CFG of the form "show <command line>" are started at the
 * end and left running (for screenshots).
 */
#include <windows.h>

#define QBASIC "C:\\INFINITY\\QBASIC\\QBASIC.EXE"
#define SAMPLES "C:\\INFINITY\\QBASIC\\SAMPLES\\"

static int failures;

static void logf(const char *what, int ok)
{
    char buf[300];
    wsprintfA(buf, "qbtest: %-52s %s", what, ok ? "ok" : "FAILED");
    OutputDebugStringA(buf);
    if (!ok)
        failures++;
}

static void note(const char *msg)
{
    char buf[300];
    wsprintfA(buf, "qbtest: %s", msg);
    OutputDebugStringA(buf);
}

static const char program[] =
    "' QBTEST.BAS - written by QBTEST.EXE, compiled by Infinity BASIC\r\n"
    "DECLARE FUNCTION Fact& (n AS INTEGER)\r\n"
    "DEFINT A-Z\r\n"
    "TYPE Pair\r\n"
    "  a AS INTEGER\r\n"
    "  b AS STRING * 4\r\n"
    "END TYPE\r\n"
    "DIM p AS Pair\r\n"
    "SCREEN 13\r\n"
    "LINE (10, 10)-(50, 50), 4, BF\r\n"
    "CIRCLE (160, 100), 30, 14\r\n"
    "PAINT (160, 100), 2, 14\r\n"
    "s& = 0\r\n"
    "FOR i = 1 TO 100: s& = s& + i: NEXT\r\n"
    "p.a = 42: p.b = \"four\"\r\n"
    "OPEN \"C:\\APPS\\QBTEST.TXT\" FOR OUTPUT AS #1\r\n"
    "PRINT #1, \"sum=\"; s&\r\n"
    "PRINT #1, \"point=\"; POINT(20, 20); POINT(160, 100)\r\n"
    "PRINT #1, \"fact=\"; Fact&(10)\r\n"
    "PRINT #1, USING \"pi=#.####\"; ATN(1) * 4\r\n"
    "PRINT #1, \"udt=\"; p.a; p.b\r\n"
    "PRINT #1, \"str=\"; UCASE$(\"infinity\"); LEN(STR$(3.5))\r\n"
    "CLOSE #1\r\n"
    "SYSTEM\r\n"
    "FUNCTION Fact& (n AS INTEGER)\r\n"
    "  IF n <= 1 THEN Fact& = 1 ELSE Fact& = n * Fact&(n - 1)\r\n"
    "END FUNCTION\r\n";

static const char expected[] =
    "sum= 5050 \r\n"
    "point= 4  2 \r\n"
    "fact= 3628800 \r\n"
    "pi=3.1416\r\n"
    "udt= 42 four\r\n"
    "str=INFINITY 4 \r\n";

static int write_file(const char *name, const char *data, int n)
{
    HANDLE h = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    DWORD w = 0;
    WriteFile(h, data, (DWORD)n, &w, NULL);
    CloseHandle(h);
    return (int)w == n;
}

static int read_file(const char *name, char *buf, int max)
{
    HANDLE h = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    DWORD r = 0;
    ReadFile(h, buf, (DWORD)max - 1, &r, NULL);
    CloseHandle(h);
    buf[r] = 0;
    return (int)r;
}

static DWORD file_size(const char *name)
{
    HANDLE h = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    DWORD s = GetFileSize(h, NULL);
    CloseHandle(h);
    return s;
}

/* runs a command line; returns the exit code, -1 if it could not start,
 * -2 on timeout (the process is then terminated) */
static int run(const char *cmdline, DWORD timeout)
{
    char line[400];
    lstrcpynA(line, cmdline, sizeof line);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return -1;
    DWORD r = WaitForSingleObject(pi.hProcess, timeout);
    DWORD code = 0;
    if (r != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 99);
        code = (DWORD)-2;
    } else
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

static int check_output(const char *what)
{
    char buf[1024];
    int n = read_file("C:\\APPS\\QBTEST.TXT", buf, sizeof buf);
    int ok = n >= 0 && !lstrcmpA(buf, expected);
    logf(what, ok);
    if (!ok && n >= 0) {
        /* show what the program actually wrote */
        for (char *p = buf; *p; p++)
            if (*p == '\r' || *p == '\n')
                *p = '|';
        note(buf);
    }
    return ok;
}

static void start_detached(const char *cmdline)
{
    char line[400];
    lstrcpynA(line, cmdline, sizeof line);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static void test_ide(void)
{
    char line[300];
    wsprintfA(line, "%s %sSNAKE.BAS", QBASIC, SAMPLES);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        logf("IDE starts", 0);
        return;
    }
    HWND w = NULL;
    for (int i = 0; i < 100 && !w; i++) {
        Sleep(200);
        w = FindWindowA("InfinityBasicWindow", NULL);
    }
    logf("IDE window opens", w != NULL);
    if (w) {
        char title[200];
        GetWindowTextA(w, title, sizeof title);
        note(title);
        int ok = 0;
        for (char *p = title; *p; p++)
            if (!memcmp(p, "SNAKE", 5) || !memcmp(p, "snake", 5))
                ok = 1;
        logf("IDE title names the loaded program", ok);
        PostMessageA(w, WM_CLOSE, 0, 0);
    }
    DWORD r = WaitForSingleObject(pi.hProcess, 15000);
    logf("IDE closes on WM_CLOSE", r == WAIT_OBJECT_0);
    if (r != WAIT_OBJECT_0)
        TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    char buf[400];
    note("starting");
    CreateDirectoryA("C:\\APPS", NULL);
    logf("write C:\\APPS\\QBTEST.BAS", write_file("C:\\APPS\\QBTEST.BAS", program, sizeof program - 1));

    /* 1. compile to a standalone executable */
    DeleteFileA("C:\\APPS\\QBTEST.EXE");
    wsprintfA(buf, "%s /MAKE /Q C:\\APPS\\QBTEST.BAS", QBASIC);
    int code = run(buf, 60000);
    wsprintfA(buf, "QBASIC /MAKE exit code %d", code);
    logf(buf, code == 0);
    DWORD exesize = file_size("C:\\APPS\\QBTEST.EXE"), stub = file_size("C:\\INFINITY\\QBASIC\\QBRUN.EXE");
    wsprintfA(buf, "C:\\APPS\\QBTEST.EXE written (%u bytes, stub %u)", (unsigned)exesize, (unsigned)stub);
    logf(buf, exesize > stub && stub > 0);

    /* 2. run the compiled program */
    DeleteFileA("C:\\APPS\\QBTEST.TXT");
    code = run("C:\\APPS\\QBTEST.EXE", 60000);
    wsprintfA(buf, "compiled QBTEST.EXE runs (exit code %d)", code);
    logf(buf, code == 0);
    check_output("compiled program output matches");

    /* 3. the interpreter path */
    DeleteFileA("C:\\APPS\\QBTEST.TXT");
    wsprintfA(buf, "%s /RUN C:\\APPS\\QBTEST.BAS", QBASIC);
    code = run(buf, 60000);
    wsprintfA(buf, "QBASIC /RUN exit code %d", code);
    logf(buf, code == 0);
    check_output("interpreted program output matches");

    /* 4. every sample compiles into C:\APPS */
    static const char *const samples[] = { "SNAKE", "ARTILLRY", "PONG", "DRAWPLAY", "PLASMA", "ADVENTUR" };
    for (unsigned i = 0; i < sizeof samples / sizeof *samples; i++) {
        wsprintfA(buf, "%s /MAKE /Q %s%s.BAS", QBASIC, SAMPLES, samples[i]);
        code = run(buf, 60000);
        char out[80];
        wsprintfA(out, "C:\\APPS\\%s.EXE", samples[i]);
        wsprintfA(buf, "sample %s compiles to %s", samples[i], out);
        logf(buf, code == 0 && file_size(out) > stub);
    }

    /* 5. the editor */
    test_ide();

    wsprintfA(buf, "done, %d failure%s", failures, failures == 1 ? "" : "s");
    note(buf);

    /* optional programs to leave running */
    char cfg[1024];
    if (read_file("C:\\INFINITY\\QBTEST.CFG", cfg, sizeof cfg) > 0) {
        char *p = cfg;
        while (*p) {
            char *e = p;
            while (*e && *e != '\r' && *e != '\n')
                e++;
            char save = *e;
            *e = 0;
            if (!memcmp(p, "show ", 5)) {
                note(p);
                start_detached(p + 5);
                Sleep(500);
            }
            *e = save;
            p = e;
            while (*p == '\r' || *p == '\n')
                p++;
        }
    }
    return failures ? 1 : 0;
}
