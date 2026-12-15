/* The window system's own process. It hosts USER's input thread (keyboard
 * and mouse routing) and the desktop window, so neither depends on the
 * shell or any application staying alive. The kernel starts it before the
 * shell and restarts it if it ever dies. */
#include <windows.h>

BOOL WINAPI InfUserStartSystem(HWND shell);

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    InfUserStartSystem(NULL);
    OutputDebugStringA("INFSYS: window system threads started");
    /* The threads normally live in this process. If a program started them
     * first (a test run without the shell) they die with it, so look again
     * every second and take them over. InfUserStartSystem does nothing while
     * they are alive. */
    for (;;) {
        Sleep(1000);
        InfUserStartSystem(NULL);
    }
    return 0;
}
