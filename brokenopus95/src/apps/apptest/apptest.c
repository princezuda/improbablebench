/* Application test launcher. The kernel runs it when C:\INFINITY\APPTEST.CFG
 * exists. It makes sure the window system is running (hosting its threads
 * when no INFSYS or shell did), then starts every command line listed in
 * C:\INFINITY\APPTEST.TXT, one per line; a line "wait <ms>" pauses. Used to
 * boot straight into FILES, JOTTER, DOODLE, DEVMGR, REGEDIT, LOGVIEW or
 * CONTROL for screenshot tests. */
#include <windows.h>

BOOL WINAPI InfUserStartSystem(HWND shell);
BOOL WINAPI InfUserSystemReady(void);

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    for (int i = 0; i < 80 && !InfUserSystemReady(); i++)
        Sleep(100);
    if (!InfUserSystemReady())
        InfUserStartSystem(NULL);
    HANDLE f = CreateFileA("C:\\INFINITY\\APPTEST.TXT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        OutputDebugStringA("APPTEST: no C:\\INFINITY\\APPTEST.TXT");
    } else {
        static char buf[8192];
        DWORD got = 0;
        ReadFile(f, buf, sizeof buf - 1, &got, NULL);
        CloseHandle(f);
        buf[got] = 0;
        char *p = buf;
        while (*p) {
            char *line = p;
            while (*p && *p != '\n' && *p != '\r')
                p++;
            if (*p)
                *p++ = 0;
            while (*p == '\n' || *p == '\r')
                p++;
            if (!line[0] || line[0] == '#')
                continue;
            if (line[0] == 'w' && line[1] == 'a' && line[2] == 'i' && line[3] == 't' && line[4] == ' ') {
                int ms = 0;
                for (char *q = line + 5; *q >= '0' && *q <= '9'; q++)
                    ms = ms * 10 + (*q - '0');
                Sleep(ms);
                continue;
            }
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof si);
            si.cb = sizeof si;
            char msg[400];
            if (CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, "C:\\", &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                wsprintfA(msg, "APPTEST: started %s", line);
            } else
                wsprintfA(msg, "APPTEST: cannot start %s (error %u)", line, GetLastError());
            OutputDebugStringA(msg);
        }
    }
    /* the window-system threads may live in this process */
    for (;;)
        Sleep(INFINITE);
    return 0;
}
