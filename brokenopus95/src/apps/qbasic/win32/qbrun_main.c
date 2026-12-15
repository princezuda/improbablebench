/* QBRUN.EXE: the Infinity BASIC runtime stub. "Make EXE" copies this file
 * and appends the compiled program; at start-up the stub reads its own file
 * and runs whatever is embedded there. */
#include <windows.h>
#include "../core/qb.h"
#include "plat_win32.h"

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    plat_init();
    qb_strlcpy(g_plat.cmdargs, cmd ? cmd : "", sizeof g_plat.cmdargs);
    Prog *p = plat_embedded_program();
    if (!p) {
        MessageBoxA(NULL,
                    "This is the Infinity BASIC runtime.\n\n"
                    "It runs programs made with Run/Make EXE in Infinity BASIC.",
                    QB_TITLE, MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    char title[MAX_PATH];
    const char *b = g_plat.exepath;
    for (const char *q = g_plat.exepath; *q; q++)
        if (*q == '\\' || *q == '/')
            b = q + 1;
    qb_strlcpy(title, b, sizeof title);
    return fe_run_program(inst, p, title, show, 1);
}
