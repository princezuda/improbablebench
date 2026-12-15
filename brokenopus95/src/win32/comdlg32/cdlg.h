/* COMDLG32 internals: the dialogs are ordinary dialog-manager dialogs built
 * from templates assembled in memory (or the application's own template),
 * with the standard control identifiers of <dlgs.h> so hooks and custom
 * templates find the controls they expect. */
#ifndef INF_CDLG_H
#define INF_CDLG_H

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <cderr.h>
#include <dlgs.h>
#include <stddef.h>

#define CD_ALLOC(n)      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n))
#define CD_FREE(p)       ((p) ? HeapFree(GetProcessHeap(), 0, (p)) : 0)
#define CD_MIN(a, b)     ((a) < (b) ? (a) : (b))
#define CD_MAX(a, b)     ((a) > (b) ? (a) : (b))

extern HINSTANCE cd_inst;

/* the error CommDlgExtendedError reports (per process, like the original) */
void cd_set_error(DWORD e);

/* dialog templates built in memory */
typedef struct {
    BYTE *buf;
    int len, cap;
    BOOL failed;
} DLGT;

void dt_begin(DLGT *t, DWORD style, int cx, int cy, const char *title);
void dt_item(DLGT *t, DWORD style, DWORD exstyle, int x, int y, int cx, int cy, WORD id, const char *cls,
             const char *text);
const DLGTEMPLATE *dt_get(DLGT *t);
void dt_free(DLGT *t);

/* built-in class atoms for dt_item */
#define DT_BUTTON   ((const char *)(ULONG_PTR)0x0080)
#define DT_EDIT     ((const char *)(ULONG_PTR)0x0081)
#define DT_STATIC   ((const char *)(ULONG_PTR)0x0082)
#define DT_LISTBOX  ((const char *)(ULONG_PTR)0x0083)
#define DT_COMBOBOX ((const char *)(ULONG_PTR)0x0085)

/* an application template named by (instance, name) or handed over as a handle */
const DLGTEMPLATE *cd_app_template(HINSTANCE inst, LPCSTR name, BOOL by_handle, BOOL wide);

/* small helpers */
void cd_a2w(const char *a, WCHAR *w, int n);
void cd_w2a(const WCHAR *w, char *a, int n);
char *cd_strdup_w(const WCHAR *w);
char *cd_multi_w2a(const WCHAR *w);     /* double-null list */
int cd_msgbox(HWND owner, UINT flags, const char *title, const char *fmt, ...);
void cd_center(HWND dlg, HWND owner);
BOOL cd_owner_ok(HWND h);

#endif
