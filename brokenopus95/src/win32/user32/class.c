/* Window classes. Classes are shared-memory objects keyed by atom; a class
 * registered by an application is visible only to that process, system
 * classes (buttons, edits, dialogs, ...) to every process. */
#include "user.h"

static CLS *classes;

static CLS *find(ATOM a, HINSTANCE inst, DWORD pid, BOOL exact_inst)
{
    CLS *any = NULL, *sys = NULL;
    for (CLS *c = classes; c; c = c->next) {
        if (c->atom != a)
            continue;
        if (c->pid == pid && pid) {
            if (!c->global && c->inst == inst)
                return c;
            if (!any || c->global)
                any = c;
        } else if (c->pid == 0) {
            sys = c;
        }
    }
    if (exact_inst)
        return NULL;
    return any ? any : sys;
}

CLS *class_find_atom(ATOM a, DWORD pid) { return find(a, NULL, pid, FALSE); }

CLS *class_find(const char *name, HINSTANCE inst, DWORD pid)
{
    ATOM a = user_find_atom(name);
    if (!a)
        return NULL;
    return find(a, inst, pid, FALSE);
}

static ATOM register_class(const WNDCLASSEXA *wc, const char *name, BOOL unicode, BOOL system)
{
    if (!wc || !name || (!is_intresource(name) && !*name)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (wc->cbClsExtra < 0 || wc->cbWndExtra < 0 || wc->cbClsExtra > 40000 || wc->cbWndExtra > 40000) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    DWORD pid = system ? 0 : GetCurrentProcessId();
    HINSTANCE inst = wc->hInstance ? wc->hInstance : GetModuleHandleA(NULL);
    LOCK();
    ATOM a = is_intresource(name) ? (ATOM)(ULONG_PTR)name : user_add_atom(name);
    if (!a) {
        UNLOCK();
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    for (CLS *c = classes; c; c = c->next)
        if (c->atom == a && c->pid == pid && (c->inst == inst || c->global || (wc->style & CS_GLOBALCLASS))) {
            UNLOCK();
            SetLastError(ERROR_CLASS_ALREADY_EXISTS);
            return 0;
        }
    CLS *c = InfSharedZalloc(sizeof(CLS) + wc->cbClsExtra);
    if (!c) {
        UNLOCK();
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    c->atom = a;
    c->style = wc->style;
    c->proc = wc->lpfnWndProc;
    c->unicode = unicode;
    c->cbcls = wc->cbClsExtra;
    c->cbwnd = wc->cbWndExtra;
    c->inst = inst;
    c->icon = wc->hIcon;
    c->iconsm = wc->cbSize >= sizeof(WNDCLASSEXA) ? wc->hIconSm : NULL;
    c->cursor = wc->hCursor;
    c->bg = wc->hbrBackground;
    if (wc->lpszMenuName)
        c->menuname = is_intresource(wc->lpszMenuName) ? (char *)wc->lpszMenuName : user_strdup(wc->lpszMenuName);
    c->pid = pid;
    c->global = system || (wc->style & CS_GLOBALCLASS);
    c->next = classes;
    classes = c;
    UNLOCK();
    return a;
}

ATOM WINAPI RegisterClassExA(const WNDCLASSEXA *wc)
{
    if (!wc || wc->cbSize != sizeof(WNDCLASSEXA)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return register_class(wc, wc->lpszClassName, FALSE, FALSE);
}

ATOM WINAPI RegisterClassA(const WNDCLASSA *w)
{
    if (!w) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    WNDCLASSEXA x;
    x.cbSize = sizeof(WNDCLASSA);   /* marks "no small icon" */
    x.style = w->style;
    x.lpfnWndProc = w->lpfnWndProc;
    x.cbClsExtra = w->cbClsExtra;
    x.cbWndExtra = w->cbWndExtra;
    x.hInstance = w->hInstance;
    x.hIcon = w->hIcon;
    x.hCursor = w->hCursor;
    x.hbrBackground = w->hbrBackground;
    x.lpszMenuName = w->lpszMenuName;
    x.lpszClassName = w->lpszClassName;
    x.hIconSm = NULL;
    return register_class(&x, w->lpszClassName, FALSE, FALSE);
}

/* USER's own classes */
ATOM user_register_system_class(const char *name, UINT style, WNDPROC proc, int cbwnd, HCURSOR cur, HBRUSH bg)
{
    WNDCLASSEXA x;
    memset(&x, 0, sizeof x);
    x.cbSize = sizeof x;
    x.style = style | CS_GLOBALCLASS;
    x.lpfnWndProc = proc;
    x.cbWndExtra = cbwnd;
    x.hInstance = user_inst;
    x.hCursor = cur;
    x.hbrBackground = bg;
    x.lpszClassName = name;
    return register_class(&x, name, FALSE, TRUE);
}

static const char *w2a_name(LPCWSTR w, char *buf, int n)
{
    if (is_intresource((LPCSTR)w))
        return (const char *)w;
    user_w2a_buf(w, -1, buf, n);
    return buf;
}

ATOM WINAPI RegisterClassExW(const WNDCLASSEXW *wc)
{
    if (!wc || wc->cbSize != sizeof(WNDCLASSEXW)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char name[256], menu[256];
    WNDCLASSEXA x;
    memcpy(&x, wc, sizeof x);
    x.cbSize = sizeof x;
    x.lpszMenuName = wc->lpszMenuName ? w2a_name(wc->lpszMenuName, menu, sizeof menu) : NULL;
    const char *n = w2a_name(wc->lpszClassName, name, sizeof name);
    x.lpszClassName = n;
    return register_class(&x, n, TRUE, FALSE);
}

ATOM WINAPI RegisterClassW(const WNDCLASSW *w)
{
    if (!w) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char name[256], menu[256];
    WNDCLASSEXA x;
    x.cbSize = sizeof(WNDCLASSA);
    x.style = w->style;
    x.lpfnWndProc = w->lpfnWndProc;
    x.cbClsExtra = w->cbClsExtra;
    x.cbWndExtra = w->cbWndExtra;
    x.hInstance = w->hInstance;
    x.hIcon = w->hIcon;
    x.hCursor = w->hCursor;
    x.hbrBackground = w->hbrBackground;
    x.lpszMenuName = w->lpszMenuName ? w2a_name(w->lpszMenuName, menu, sizeof menu) : NULL;
    x.lpszClassName = w2a_name(w->lpszClassName, name, sizeof name);
    x.hIconSm = NULL;
    return register_class(&x, x.lpszClassName, TRUE, FALSE);
}

static void class_free(CLS *c)
{
    CLS **pp = &classes;
    while (*pp && *pp != c)
        pp = &(*pp)->next;
    if (*pp)
        *pp = c->next;
    if (c->menuname && !is_intresource(c->menuname))
        InfSharedFree(c->menuname);
    if (c->classdc)
        InfReleaseWindowDC(c->classdc);
    InfSharedFree(c);
}

BOOL WINAPI UnregisterClassA(LPCSTR name, HINSTANCE inst)
{
    LOCK();
    ATOM a = user_find_atom(name ? name : "");
    DWORD pid = GetCurrentProcessId();
    CLS *c = a ? find(a, inst ? inst : GetModuleHandleA(NULL), pid, FALSE) : NULL;
    if (!c || c->pid != pid) {
        UNLOCK();
        SetLastError(ERROR_CLASS_DOES_NOT_EXIST);
        return FALSE;
    }
    if (c->refs > 0) {
        UNLOCK();
        SetLastError(ERROR_CLASS_HAS_WINDOWS);
        return FALSE;
    }
    class_free(c);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI UnregisterClassW(LPCWSTR name, HINSTANCE inst)
{
    char b[256];
    return UnregisterClassA(w2a_name(name, b, sizeof b), inst);
}

/* the process is going away: its classes go with it */
void class_process_cleanup(DWORD pid)
{
    CLS *c = classes, *n;
    for (; c; c = n) {
        n = c->next;
        if (c->pid == pid)
            class_free(c);
    }
}

static BOOL class_info(HINSTANCE inst, LPCSTR name, WNDCLASSEXA *out, ATOM *atom, BOOL *unicode)
{
    LOCK();
    ATOM a = user_find_atom(name ? name : "");
    CLS *c = a ? find(a, inst, GetCurrentProcessId(), FALSE) : NULL;
    if (!c) {
        UNLOCK();
        SetLastError(ERROR_CLASS_DOES_NOT_EXIST);
        return FALSE;
    }
    out->style = c->style;
    out->lpfnWndProc = c->proc;
    out->cbClsExtra = c->cbcls;
    out->cbWndExtra = c->cbwnd;
    out->hInstance = c->pid ? c->inst : inst;
    out->hIcon = c->icon;
    out->hIconSm = c->iconsm;
    out->hCursor = c->cursor;
    out->hbrBackground = c->bg;
    out->lpszMenuName = c->menuname;
    out->lpszClassName = name;
    if (atom)
        *atom = c->atom;
    if (unicode)
        *unicode = c->unicode;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI GetClassInfoExA(HINSTANCE inst, LPCSTR name, LPWNDCLASSEXA wc)
{
    WNDCLASSEXA x;
    ATOM a;
    if (!wc || !class_info(inst, name, &x, &a, NULL))
        return FALSE;
    x.cbSize = wc->cbSize;
    *wc = x;
    return a;
}

BOOL WINAPI GetClassInfoA(HINSTANCE inst, LPCSTR name, LPWNDCLASSA wc)
{
    WNDCLASSEXA x;
    ATOM a;
    if (!wc || !class_info(inst, name, &x, &a, NULL))
        return FALSE;
    wc->style = x.style;
    wc->lpfnWndProc = x.lpfnWndProc;
    wc->cbClsExtra = x.cbClsExtra;
    wc->cbWndExtra = x.cbWndExtra;
    wc->hInstance = x.hInstance;
    wc->hIcon = x.hIcon;
    wc->hCursor = x.hCursor;
    wc->hbrBackground = x.hbrBackground;
    wc->lpszMenuName = x.lpszMenuName;
    wc->lpszClassName = x.lpszClassName;
    return a;
}

BOOL WINAPI GetClassInfoExW(HINSTANCE inst, LPCWSTR name, LPWNDCLASSEXW wc)
{
    char b[256];
    WNDCLASSEXA x;
    ATOM a;
    if (!wc || !class_info(inst, w2a_name(name, b, sizeof b), &x, &a, NULL))
        return FALSE;
    UINT sz = wc->cbSize;
    memcpy(wc, &x, sizeof x);
    wc->cbSize = sz;
    wc->lpszMenuName = NULL;
    wc->lpszClassName = name;
    return a;
}

BOOL WINAPI GetClassInfoW(HINSTANCE inst, LPCWSTR name, LPWNDCLASSW wc)
{
    char b[256];
    WNDCLASSEXA x;
    ATOM a;
    if (!wc || !class_info(inst, w2a_name(name, b, sizeof b), &x, &a, NULL))
        return FALSE;
    wc->style = x.style;
    wc->lpfnWndProc = x.lpfnWndProc;
    wc->cbClsExtra = x.cbClsExtra;
    wc->cbWndExtra = x.cbWndExtra;
    wc->hInstance = x.hInstance;
    wc->hIcon = x.hIcon;
    wc->hCursor = x.hCursor;
    wc->hbrBackground = x.hbrBackground;
    wc->lpszMenuName = NULL;
    wc->lpszClassName = name;
    return a;
}

/* ------------------------------------------------------------------ class longs */
static DWORD class_long(HWND h, int idx, BOOL set, DWORD v, int size)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    CLS *c = w->cls;
    DWORD old = 0;
    if (idx >= 0) {
        if (idx + size > c->cbcls) {
            UNLOCK();
            SetLastError(ERROR_INVALID_INDEX);
            return 0;
        }
        if (size == 2) {
            old = *(WORD *)(c->extra + idx);
            if (set)
                *(WORD *)(c->extra + idx) = (WORD)v;
        } else {
            old = *(DWORD *)(c->extra + idx);
            if (set)
                *(DWORD *)(c->extra + idx) = v;
        }
        UNLOCK();
        return old;
    }
#define CL(field, type)                                                                                              \
    old = (DWORD)(ULONG_PTR)c->field;                                                                                \
    if (set)                                                                                                         \
        c->field = (type)(ULONG_PTR)v;
    switch (idx) {
    case GCL_MENUNAME: CL(menuname, char *); break;
    case GCL_HBRBACKGROUND: CL(bg, HBRUSH); break;
    case GCL_HCURSOR: CL(cursor, HCURSOR); break;
    case GCL_HICON: CL(icon, HICON); break;
    case GCL_HICONSM: CL(iconsm, HICON); break;
    case GCL_HMODULE: CL(inst, HINSTANCE); break;
    case GCL_CBWNDEXTRA: CL(cbwnd, int); break;
    case GCL_CBCLSEXTRA: old = c->cbcls; break;
    case GCL_WNDPROC: CL(proc, WNDPROC); break;
    case GCL_STYLE: CL(style, UINT); break;
    case GCW_ATOM: old = c->atom; break;
    default:
        SetLastError(ERROR_INVALID_INDEX);
        break;
    }
    UNLOCK();
    return old;
}

DWORD WINAPI GetClassLongA(HWND h, int i) { return class_long(h, i, FALSE, 0, 4); }
DWORD WINAPI GetClassLongW(HWND h, int i) { return class_long(h, i, FALSE, 0, 4); }
DWORD WINAPI SetClassLongA(HWND h, int i, LONG v) { return class_long(h, i, TRUE, v, 4); }
DWORD WINAPI SetClassLongW(HWND h, int i, LONG v) { return class_long(h, i, TRUE, v, 4); }
WORD WINAPI GetClassWord(HWND h, int i) { return (WORD)class_long(h, i, FALSE, 0, 2); }
WORD WINAPI SetClassWord(HWND h, int i, WORD v) { return (WORD)class_long(h, i, TRUE, v, 2); }

int WINAPI GetClassNameA(HWND h, LPSTR buf, int n)
{
    LOCK();
    WND *w = wnd_get_valid(h);
    int r = 0;
    if (w && buf && n > 0)
        r = user_atom_name(w->cls->atom, buf, n);
    UNLOCK();
    return r;
}

int WINAPI GetClassNameW(HWND h, LPWSTR buf, int n)
{
    char b[256];
    int r = GetClassNameA(h, b, sizeof b);
    if (!r || n <= 0)
        return 0;
    user_a2w(b, buf, n);
    return lstrlenW(buf);
}

UINT WINAPI RealGetWindowClassA(HWND h, LPSTR buf, UINT n) { return GetClassNameA(h, buf, n); }
UINT WINAPI RealGetWindowClassW(HWND h, LPWSTR buf, UINT n) { return GetClassNameW(h, buf, n); }
