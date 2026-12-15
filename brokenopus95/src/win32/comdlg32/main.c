/* COMDLG32 entry point, CommDlgExtendedError, GetFileTitle, the in-memory
 * dialog template builder and small helpers shared by the dialogs. */
#include "cdlg.h"

HINSTANCE cd_inst;
static DWORD last_error;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        cd_inst = inst;
        InitCommonControls();
    }
    return TRUE;
}

void cd_set_error(DWORD e) { last_error = e; }

DWORD WINAPI CommDlgExtendedError(void) { return last_error; }

/* ------------------------------------------------------------------ templates */
static void dt_need(DLGT *t, int n)
{
    if (t->failed || t->len + n <= t->cap)
        return;
    int cap = t->cap ? t->cap * 2 : 1024;
    while (cap < t->len + n)
        cap *= 2;
    BYTE *b = t->buf ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, t->buf, cap) : CD_ALLOC(cap);
    if (!b) {
        t->failed = TRUE;
        return;
    }
    t->buf = b;
    t->cap = cap;
}

static void dt_word(DLGT *t, WORD w)
{
    dt_need(t, 2);
    if (t->failed)
        return;
    *(WORD *)(t->buf + t->len) = w;
    t->len += 2;
}

static void dt_dword(DLGT *t, DWORD d)
{
    dt_word(t, LOWORD(d));
    dt_word(t, HIWORD(d));
}

static void dt_str(DLGT *t, const char *s)
{
    if (s)
        for (; *s; s++)
            dt_word(t, (BYTE)*s);
    dt_word(t, 0);
}

static void dt_align(DLGT *t)
{
    while (t->len & 3)
        dt_word(t, 0);
}

void dt_begin(DLGT *t, DWORD style, int cx, int cy, const char *title)
{
    memset(t, 0, sizeof *t);
    dt_dword(t, style | DS_SETFONT);
    dt_dword(t, 0);
    dt_word(t, 0);          /* item count, patched as items arrive */
    dt_word(t, 0);
    dt_word(t, 0);
    dt_word(t, cx);
    dt_word(t, cy);
    dt_word(t, 0);          /* menu */
    dt_word(t, 0);          /* class */
    dt_str(t, title);
    dt_word(t, 8);
    dt_str(t, "MS Sans Serif");
}

void dt_item(DLGT *t, DWORD style, DWORD exstyle, int x, int y, int cx, int cy, WORD id, const char *cls,
             const char *text)
{
    dt_align(t);
    dt_dword(t, style | WS_CHILD);
    dt_dword(t, exstyle);
    dt_word(t, x);
    dt_word(t, y);
    dt_word(t, cx);
    dt_word(t, cy);
    dt_word(t, id);
    if (IS_INTRESOURCE(cls)) {
        dt_word(t, 0xFFFF);
        dt_word(t, (WORD)(ULONG_PTR)cls);
    } else
        dt_str(t, cls);
    dt_str(t, text);
    dt_word(t, 0);
    if (!t->failed)
        ((DLGTEMPLATE *)t->buf)->cdit++;
}

const DLGTEMPLATE *dt_get(DLGT *t) { return t->failed ? NULL : (const DLGTEMPLATE *)t->buf; }

void dt_free(DLGT *t)
{
    CD_FREE(t->buf);
    memset(t, 0, sizeof *t);
}

const DLGTEMPLATE *cd_app_template(HINSTANCE inst, LPCSTR name, BOOL by_handle, BOOL wide)
{
    if (by_handle)
        return inst ? (const DLGTEMPLATE *)LockResource((HGLOBAL)inst) : NULL;
    HRSRC r = wide ? FindResourceW(inst, (LPCWSTR)name, (LPCWSTR)RT_DIALOG) : FindResourceA(inst, name, (LPCSTR)RT_DIALOG);
    if (!r) {
        cd_set_error(CDERR_FINDRESFAILURE);
        return NULL;
    }
    HGLOBAL g = LoadResource(inst, r);
    if (!g) {
        cd_set_error(CDERR_LOADRESFAILURE);
        return NULL;
    }
    const DLGTEMPLATE *t = LockResource(g);
    if (!t)
        cd_set_error(CDERR_LOCKRESFAILURE);
    return t;
}

/* ------------------------------------------------------------------ helpers */
void cd_a2w(const char *a, WCHAR *w, int n)
{
    if (!w || n <= 0)
        return;
    w[0] = 0;
    if (a)
        MultiByteToWideChar(CP_ACP, 0, a, -1, w, n);
    w[n - 1] = 0;
}

void cd_w2a(const WCHAR *w, char *a, int n)
{
    if (!a || n <= 0)
        return;
    a[0] = 0;
    if (w)
        WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
    a[n - 1] = 0;
}

char *cd_strdup_w(const WCHAR *w)
{
    if (!w)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = CD_ALLOC(n + 1);
    if (a)
        WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
    return a;
}

char *cd_multi_w2a(const WCHAR *w)
{
    if (!w)
        return NULL;
    int len = 0;
    while (w[len] || w[len + 1])
        len++;
    len += 2;
    char *a = CD_ALLOC(len * 2 + 2);
    if (a)
        WideCharToMultiByte(CP_ACP, 0, w, len, a, len * 2, NULL, NULL);
    return a;
}

int cd_msgbox(HWND owner, UINT flags, const char *title, const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    return MessageBoxA(owner, b, title, flags);
}

void cd_center(HWND dlg, HWND owner)
{
    RECT r, o;
    GetWindowRect(dlg, &r);
    if (owner && IsWindow(owner) && IsWindowVisible(owner) && !IsIconic(owner))
        GetWindowRect(owner, &o);
    else
        SetRect(&o, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = o.left + (o.right - o.left - w) / 2, y = o.top + (o.bottom - o.top - h) / 2;
    x = CD_MAX(0, CD_MIN(x, GetSystemMetrics(SM_CXSCREEN) - w));
    y = CD_MAX(0, CD_MIN(y, GetSystemMetrics(SM_CYSCREEN) - h));
    SetWindowPos(dlg, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

BOOL cd_owner_ok(HWND h) { return !h || IsWindow(h); }

/* ------------------------------------------------------------------ GetFileTitle */
static const char *title_of(const char *path)
{
    const char *t = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            t = p + 1;
    return t;
}

short WINAPI GetFileTitleA(LPCSTR file, LPSTR buf, WORD cb)
{
    if (!file)
        return -1;
    const char *t = title_of(file);
    if (!*t)
        return -1;
    for (const char *p = t; *p; p++)
        if (*p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '|' || *p == '"')
            return -1;
    int n = lstrlenA(t) + 1;
    if (!buf || cb < n)
        return (short)n;
    lstrcpyA(buf, t);
    return 0;
}

short WINAPI GetFileTitleW(LPCWSTR file, LPWSTR buf, WORD cb)
{
    if (!file)
        return -1;
    char a[MAX_PATH * 2], t[MAX_PATH * 2];
    cd_w2a(file, a, sizeof a);
    short r = GetFileTitleA(a, t, sizeof t);
    if (r)
        return r;
    int n = lstrlenA(t) + 1;
    if (!buf || cb < n)
        return (short)n;
    cd_a2w(t, buf, cb);
    return 0;
}
