/* QBASIC.EXE: the Infinity BASIC environment.
 *
 *   QBASIC.EXE [file.bas]                 open the editor (double-click on .BAS)
 *   QBASIC.EXE /RUN file.bas [args]       run a program, then close
 *   QBASIC.EXE /MAKE file.bas [out.exe]   compile to a standalone EXE
 *                                         (default C:\APPS\<name>.EXE)
 *   QBASIC.EXE /MAKE /Q ...               the same without message boxes
 */
#include <windows.h>
#include "../core/qb.h"
#include "../core/qbexe.h"
#include "plat_win32.h"

static int next_arg(const char **pp, char *out, int n)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p)
        return 0;
    int k = 0, q = 0;
    while (*p && (q || (*p != ' ' && *p != '\t'))) {
        if (*p == '"')
            q = !q;
        else if (k < n - 1)
            out[k++] = *p;
        p++;
    }
    out[k] = 0;
    *pp = p;
    return 1;
}

static char *load_source(char *path, int n, int *len)
{
    int err;
    void *h = plat_fopen(path, PF_READ, &err);
    if (!h) {
        /* try with the usual extension */
        int dot = 0;
        for (const char *q = path; *q; q++)
            if (*q == '.')
                dot = 1;
            else if (*q == '\\' || *q == '/')
                dot = 0;
        if (!dot && (int)strlen(path) + 4 < n) {
            lstrcatA(path, ".BAS");
            h = plat_fopen(path, PF_READ, &err);
        }
        if (!h)
            return 0;
    }
    int64_t sz = plat_fsize(h);
    char *b = qb_alloc((size_t)sz + 1);
    int got = plat_fread(h, b, (int)sz);
    plat_fclose(h);
    *len = got > 0 ? got : 0;
    return b;
}

static void base_title(const char *path, char *out, int n)
{
    const char *b = path;
    for (const char *q = path; *q; q++)
        if (*q == '\\' || *q == '/' || *q == ':')
            b = q + 1;
    qb_snprintf(out, n, "%s - %s", QB_TITLE, b);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    plat_init();
    const char *p = cmd ? cmd : "";
    char a[MAX_PATH], file[MAX_PATH] = "", out[MAX_PATH] = "";
    int mode = 0, quiet = 0;     /* 0 edit, 1 run, 2 make */
    while (next_arg(&p, a, sizeof a)) {
        if (!lstrcmpiA(a, "/RUN") || !lstrcmpiA(a, "-RUN")) {
            mode = 1;
        } else if (!lstrcmpiA(a, "/MAKE") || !lstrcmpiA(a, "-MAKE")) {
            mode = 2;
        } else if (!lstrcmpiA(a, "/Q")) {
            quiet = 1;
        } else if (!file[0]) {
            qb_strlcpy(file, a, sizeof file);
            if (mode == 1) {
                /* the rest of the line is the program's COMMAND$ */
                while (*p == ' ')
                    p++;
                qb_strlcpy(g_plat.cmdargs, p, sizeof g_plat.cmdargs);
                break;
            }
        } else if (mode == 2 && !out[0]) {
            qb_strlcpy(out, a, sizeof out);
        }
    }
    if (mode == 0)
        return fe_run_ide(inst, file, show);
    if (!file[0]) {
        if (!quiet)
            MessageBoxA(NULL, "Usage: QBASIC /RUN file.bas  or  QBASIC /MAKE file.bas [out.exe]", QB_TITLE, MB_OK);
        return 1;
    }
    int len;
    char *src = load_source(file, sizeof file, &len);
    if (!src) {
        if (!quiet)
            MessageBoxA(NULL, file, "File not found", MB_OK | MB_ICONSTOP);
        return 1;
    }
    CompErr e;
    Prog *prog = qb_compile(src, len, &e);
    qb_free(src);
    if (!prog) {
        char m[200];
        qb_snprintf(m, sizeof m, "%s\n\nLine %d: %s", file, e.line + 1, e.msg);
        if (!quiet)
            MessageBoxA(NULL, m, QB_TITLE, MB_OK | MB_ICONSTOP);
        return 2;
    }
    if (mode == 2) {
        char msg[300];
        int ok = plat_make_exe(prog, file, out, msg, sizeof msg);
        if (!quiet) {
            char m[400];
            qb_snprintf(m, sizeof m, ok ? "Created %s" : "Make EXE failed: %s", msg);
            MessageBoxA(NULL, m, QB_TITLE, MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONSTOP));
        }
        return ok ? 0 : 3;
    }
    char title[300];
    base_title(file, title, sizeof title);
    return fe_run_program(inst, prog, title, show, 1);
}
