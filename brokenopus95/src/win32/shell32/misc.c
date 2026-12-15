/* Tray icons, app bars, drag-and-drop of files, recent documents, change
 * notification, command-line splitting and the small SHELL32 services. */
#include "sh.h"

/* ------------------------------------------------------------------ tray */
/* the tray is "Shell_TrayWnd"; INFSHELL.EXE's taskbar class is accepted as well */
static HWND tray_window(void)
{
    HWND h = FindWindowA(INFSHELL_TRAY_CLASS, NULL);
    return h ? h : FindWindowA(INFSHELL_TRAY_CLASS_ALT, NULL);
}

static BOOL notify_send(DWORD msg, HWND hwnd, UINT id, UINT flags, UINT cbmsg, HICON icon, const WCHAR *tip,
                        DWORD state, DWORD mask, const WCHAR *info, const WCHAR *title, DWORD infoflags, UINT timeout)
{
    HWND tray = tray_window();
    if (!tray)
        return FALSE;
    INFTRAYDATA d;
    memset(&d, 0, sizeof d);
    d.cbSize = sizeof d;
    d.dwMessage = msg;
    d.hWnd = (DWORD)(ULONG_PTR)hwnd;
    d.uID = id;
    d.uFlags = flags;
    d.uCallbackMessage = cbmsg;
    d.hIcon = (DWORD)(ULONG_PTR)icon;
    d.dwState = state;
    d.dwStateMask = mask;
    d.dwInfoFlags = infoflags;
    d.uTimeoutOrVersion = timeout;
    d.dwProcessId = GetCurrentProcessId();
    if (tip)
        lstrcpynW(d.szTip, tip, SH_ARRAY(d.szTip));
    if (info)
        lstrcpynW(d.szInfo, info, SH_ARRAY(d.szInfo));
    if (title)
        lstrcpynW(d.szInfoTitle, title, SH_ARRAY(d.szInfoTitle));
    COPYDATASTRUCT cds;
    cds.dwData = INFSHELL_COPYDATA_TRAY;
    cds.cbData = sizeof d;
    cds.lpData = &d;
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutA(tray, WM_COPYDATA, (WPARAM)hwnd, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &res))
        return FALSE;
    return res != 0;
}

/* NOTIFYICONDATA grew over the years; cbSize says which fields exist */
BOOL WINAPI Shell_NotifyIconA(DWORD msg, PNOTIFYICONDATAA nid)
{
    WCHAR tip[128], info[256], title[64];
    if (!nid)
        return FALSE;
    DWORD cb = nid->cbSize;
    BOOL v1 = cb < 488 / 2 + 100; /* the 88-byte Windows 95 layout has a 64-char tip */
    int tiplen = v1 ? 64 : 128;
    char t[129];
    lstrcpynA(t, nid->szTip, tiplen);
    sh_a2w(t, tip, 128);
    DWORD state = 0, mask = 0, iflags = 0, timeout = 0;
    info[0] = title[0] = 0;
    if (!v1) {
        state = nid->dwState;
        mask = nid->dwStateMask;
        sh_a2w(nid->szInfo, info, 256);
        sh_a2w(nid->szInfoTitle, title, 64);
        iflags = nid->dwInfoFlags;
        timeout = nid->uTimeout;
    }
    UINT flags = nid->uFlags & (v1 ? 7 : 0x7F);
    return notify_send(msg, nid->hWnd, nid->uID, flags, nid->uCallbackMessage, nid->hIcon, tip, state, mask, info,
                       title, iflags, timeout);
}

BOOL WINAPI Shell_NotifyIconW(DWORD msg, PNOTIFYICONDATAW nid)
{
    WCHAR tip[128];
    if (!nid)
        return FALSE;
    BOOL v1 = nid->cbSize < 300; /* 152-byte Unicode Windows 95 layout */
    lstrcpynW(tip, nid->szTip, v1 ? 64 : 128);
    UINT flags = nid->uFlags & (v1 ? 7 : 0x7F);
    return notify_send(msg, nid->hWnd, nid->uID, flags, nid->uCallbackMessage, nid->hIcon, tip,
                       v1 ? 0 : nid->dwState, v1 ? 0 : nid->dwStateMask, v1 ? NULL : nid->szInfo,
                       v1 ? NULL : nid->szInfoTitle, v1 ? 0 : nid->dwInfoFlags, v1 ? 0 : nid->uTimeout);
}


/* ------------------------------------------------------------------ app bars */
static void taskbar_rect(RECT *r)
{
    HWND tray = tray_window();
    if (tray && GetWindowRect(tray, r))
        return;
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    SetRect(r, 0, h - INFSHELL_TASKBAR_HEIGHT, w, h);
}

static UINT taskbar_edge(const RECT *r)
{
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    if (r->top <= 0 && r->bottom < h / 2 && r->right - r->left > r->bottom - r->top)
        return ABE_TOP;
    if (r->left <= 0 && r->right < w / 2 && r->bottom - r->top > r->right - r->left)
        return ABE_LEFT;
    if (r->right >= w && r->left > w / 2 && r->bottom - r->top > r->right - r->left)
        return ABE_RIGHT;
    return ABE_BOTTOM;
}

UINT_PTR WINAPI SHAppBarMessage(DWORD msg, PAPPBARDATA abd)
{
    RECT tb;
    taskbar_rect(&tb);
    switch (msg) {
    case ABM_GETTASKBARPOS:
        if (!abd)
            return FALSE;
        abd->rc = tb;
        abd->uEdge = taskbar_edge(&tb);
        abd->hWnd = tray_window();
        return TRUE;
    case ABM_GETSTATE:
        return ABS_ALWAYSONTOP;
    case ABM_GETAUTOHIDEBAR:
        return 0;
    case ABM_SETSTATE:
    case ABM_ACTIVATE:
    case ABM_WINDOWPOSCHANGED:
        break;
    }
    if (!abd)
        return FALSE;
    /* clip a proposed rectangle so it does not overlap the taskbar */
    if (msg == ABM_QUERYPOS || msg == ABM_SETPOS) {
        RECT *r = &abd->rc;
        UINT e = taskbar_edge(&tb);
        if (abd->uEdge == e) {
            if (e == ABE_BOTTOM && r->bottom > tb.top) {
                int hgt = r->bottom - r->top;
                r->bottom = tb.top;
                if (msg == ABM_SETPOS)
                    r->top = r->bottom - hgt;
            } else if (e == ABE_TOP && r->top < tb.bottom) {
                int hgt = r->bottom - r->top;
                r->top = tb.bottom;
                if (msg == ABM_SETPOS)
                    r->bottom = r->top + hgt;
            } else if (e == ABE_LEFT && r->left < tb.right) {
                int w = r->right - r->left;
                r->left = tb.right;
                if (msg == ABM_SETPOS)
                    r->right = r->left + w;
            } else if (e == ABE_RIGHT && r->right > tb.left) {
                int w = r->right - r->left;
                r->right = tb.left;
                if (msg == ABM_SETPOS)
                    r->left = r->right - w;
            }
        }
    }
    HWND tray = tray_window();
    if (!tray)
        return msg == ABM_NEW || msg == ABM_REMOVE || msg == ABM_QUERYPOS || msg == ABM_SETPOS;
    INFAPPBARDATA d;
    memset(&d, 0, sizeof d);
    d.cbSize = sizeof d;
    d.dwMessage = msg;
    d.hWnd = (DWORD)(ULONG_PTR)abd->hWnd;
    d.uCallbackMessage = abd->uCallbackMessage;
    d.uEdge = abd->uEdge;
    d.rc = abd->rc;
    d.lParam = (LONG)abd->lParam;
    d.dwProcessId = GetCurrentProcessId();
    COPYDATASTRUCT cds = { INFSHELL_COPYDATA_APPBAR, sizeof d, &d };
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutA(tray, WM_COPYDATA, (WPARAM)abd->hWnd, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &res))
        return msg == ABM_QUERYPOS || msg == ABM_SETPOS;
    return res;
}

/* ------------------------------------------------------------------ drag and drop of files */
void WINAPI DragAcceptFiles(HWND hwnd, BOOL accept)
{
    LONG ex = GetWindowLongA(hwnd, GWL_EXSTYLE);
    SetWindowLongA(hwnd, GWL_EXSTYLE, accept ? (ex | WS_EX_ACCEPTFILES) : (ex & ~WS_EX_ACCEPTFILES));
}

static DROPFILES *drop_lock(HDROP h) { return h ? (DROPFILES *)GlobalLock((HGLOBAL)h) : NULL; }

UINT WINAPI DragQueryFileA(HDROP h, UINT index, LPSTR buf, UINT cch)
{
    DROPFILES *df = drop_lock(h);
    if (!df)
        return 0;
    UINT r = 0, i = 0;
    const BYTE *p = (const BYTE *)df + df->pFiles;
    for (;; i++) {
        if (df->fWide ? !*(const WCHAR *)p : !*p)
            break;
        int len = df->fWide ? lstrlenW((LPCWSTR)p) : lstrlenA((LPCSTR)p);
        if (i == index) {
            char tmp[MAX_PATH * 2];
            const char *s = (const char *)p;
            if (df->fWide) {
                WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)p, -1, tmp, sizeof tmp, NULL, NULL);
                s = tmp;
            }
            r = lstrlenA(s);
            if (buf && cch) {
                lstrcpynA(buf, s, cch);
                r = lstrlenA(buf);
            }
            GlobalUnlock((HGLOBAL)h);
            return r;
        }
        p += (len + 1) * (df->fWide ? 2 : 1);
    }
    GlobalUnlock((HGLOBAL)h);
    return index == 0xFFFFFFFF ? i : 0;
}

UINT WINAPI DragQueryFileW(HDROP h, UINT index, LPWSTR buf, UINT cch)
{
    char tmp[MAX_PATH * 2];
    if (index == 0xFFFFFFFF)
        return DragQueryFileA(h, index, NULL, 0);
    UINT n = DragQueryFileA(h, index, tmp, sizeof tmp);
    if (!n)
        return 0;
    if (!buf)
        return MultiByteToWideChar(CP_ACP, 0, tmp, -1, NULL, 0) - 1;
    sh_a2w(tmp, buf, cch);
    return lstrlenW(buf);
}


BOOL WINAPI DragQueryPoint(HDROP h, LPPOINT pt)
{
    DROPFILES *df = drop_lock(h);
    if (!df)
        return FALSE;
    if (pt)
        *pt = df->pt;
    BOOL client = !df->fNC;
    GlobalUnlock((HGLOBAL)h);
    return client;
}

void WINAPI DragFinish(HDROP h)
{
    if (h)
        GlobalFree((HGLOBAL)h);
}

/* ------------------------------------------------------------------ recent documents */
void WINAPI SHAddToRecentDocs(UINT flags, LPCVOID pv)
{
    char recent[MAX_PATH], target[MAX_PATH], lnk[MAX_PATH], name[MAX_PATH];
    if (!folder_path(CSIDL_RECENT, recent, TRUE))
        return;
    if (!pv) {
        /* clear the list */
        char pat[MAX_PATH], f[MAX_PATH];
        WIN32_FIND_DATAA fd;
        PathCombineA(pat, recent, "*.lnk");
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                PathCombineA(f, recent, fd.cFileName);
                DeleteFileA(f);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        return;
    }
    switch (flags & 0xFF) {
    case SHARD_PIDL:
        if (!pidl_to_path(pv, target))
            return;
        break;
    case SHARD_PATHA:
        lstrcpynA(target, pv, MAX_PATH);
        break;
    case SHARD_PATHW:
        sh_w2a(pv, target, MAX_PATH);
        break;
    default:
        return;
    }
    if (!target[0])
        return;
    GetFullPathNameA(target, MAX_PATH, name, NULL);
    lstrcpyA(target, name);
    lstrcpyA(name, PathFindFileNameA(target));
    sh_fmt(lnk, sizeof lnk, "%s\\%s.lnk", recent, name);
    shelllink_write(lnk, target, NULL, NULL, NULL);
}

/* ------------------------------------------------------------------ change notification */
void WINAPI SHChangeNotify(LONG event, UINT flags, LPCVOID a, LPCVOID b) {}
ULONG WINAPI SHChangeNotifyRegister(HWND h, int sources, LONG events, UINT msg, int n, const SHChangeNotifyEntry *entries)
{
    static ULONG next = 1;
    return next++;
}
BOOL WINAPI SHChangeNotifyDeregister(ULONG id) { return TRUE; }
BOOL WINAPI SHChangeNotifyUpdateEntryList(DWORD a, DWORD b, DWORD c, DWORD d) { return TRUE; }
HANDLE WINAPI SHChangeNotification_Lock(HANDLE h, DWORD pid, LPITEMIDLIST **pidls, LONG *event)
{
    if (event)
        *event = 0;
    return NULL;
}
BOOL WINAPI SHChangeNotification_Unlock(HANDLE h) { return TRUE; }

/* ------------------------------------------------------------------ CommandLineToArgvW */
/* the Windows rules: 2n backslashes + quote -> n backslashes and a quote toggle,
 * 2n+1 backslashes + quote -> n backslashes and a literal quote; argv[0] is
 * taken verbatim up to the closing quote or the first blank */
LPWSTR *WINAPI CommandLineToArgvW(LPCWSTR cmd, int *argc)
{
    WCHAR self[MAX_PATH];
    if (!argc) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (!cmd || !*cmd) {
        GetModuleFileNameW(NULL, self, MAX_PATH);
        LPWSTR *r = (LPWSTR *)LocalAlloc(LMEM_FIXED, 2 * sizeof(LPWSTR) + (lstrlenW(self) + 1) * 2);
        if (!r)
            return NULL;
        r[0] = (LPWSTR)(r + 2);
        r[1] = NULL;
        lstrcpyW(r[0], self);
        *argc = 1;
        return r;
    }
    int len = lstrlenW(cmd);
    /* pass 1 counts, pass 2 writes */
    LPWSTR *argv = NULL;
    WCHAR *out = NULL;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        const WCHAR *p = cmd;
        int o = 0;
        n = 0;
        /* argv[0] */
        if (*p == '"') {
            p++;
            if (pass)
                argv[n] = out + o;
            while (*p && *p != '"') {
                if (pass)
                    out[o] = *p;
                o++;
                p++;
            }
            if (*p == '"')
                p++;
        } else {
            if (pass)
                argv[n] = out + o;
            while (*p && *p != ' ' && *p != '\t') {
                if (pass)
                    out[o] = *p;
                o++;
                p++;
            }
        }
        if (pass)
            out[o] = 0;
        o++;
        n++;
        for (;;) {
            while (*p == ' ' || *p == '\t')
                p++;
            if (!*p)
                break;
            if (pass)
                argv[n] = out + o;
            BOOL q = FALSE;
            while (*p && (q || (*p != ' ' && *p != '\t'))) {
                if (*p == '\\') {
                    int bs = 0;
                    while (*p == '\\') {
                        bs++;
                        p++;
                    }
                    if (*p == '"') {
                        for (int i = 0; i < bs / 2; i++) {
                            if (pass)
                                out[o] = '\\';
                            o++;
                        }
                        if (bs & 1) {
                            if (pass)
                                out[o] = '"';
                            o++;
                            p++;
                        }
                    } else
                        for (int i = 0; i < bs; i++) {
                            if (pass)
                                out[o] = '\\';
                            o++;
                        }
                } else if (*p == '"') {
                    p++;
                    if (q && *p == '"') {
                        /* "" inside quotes: a literal quote */
                        if (pass)
                            out[o] = '"';
                        o++;
                        p++;
                    } else
                        q = !q;
                } else {
                    if (pass)
                        out[o] = *p;
                    o++;
                    p++;
                }
            }
            if (pass)
                out[o] = 0;
            o++;
            n++;
        }
        if (!pass) {
            argv = (LPWSTR *)LocalAlloc(LMEM_FIXED, (n + 1) * sizeof(LPWSTR) + (o + len + 2) * sizeof(WCHAR));
            if (!argv)
                return NULL;
            out = (WCHAR *)(argv + n + 1);
        }
    }
    argv[n] = NULL;
    *argc = n;
    return argv;
}

/* ------------------------------------------------------------------ small services */
HRESULT WINAPI SHGetInstanceExplorer(IUnknown **out)
{
    if (out)
        *out = NULL;
    return E_FAIL;
}
void WINAPI SHSetInstanceExplorer(IUnknown *u) {}

DWORD WINAPI SHFormatDrive(HWND h, UINT drive, UINT id, UINT options)
{
    lr_msgbox(h, "Formatting disks is not available in Infinity 95.", "Format", MB_OK | MB_ICONINFORMATION);
    return SHFMT_NOFORMAT;
}

HRESULT WINAPI SHQueryRecycleBinA(LPCSTR root, LPSHQUERYRBINFO info)
{
    if (!info || info->cbSize < sizeof(DWORD))
        return E_INVALIDARG;
    info->i64Size = 0;
    info->i64NumItems = 0;
    return S_OK;
}
HRESULT WINAPI SHQueryRecycleBinW(LPCWSTR root, LPSHQUERYRBINFO info) { return SHQueryRecycleBinA(NULL, info); }
HRESULT WINAPI SHEmptyRecycleBinA(HWND h, LPCSTR root, DWORD flags) { return S_OK; }
HRESULT WINAPI SHEmptyRecycleBinW(HWND h, LPCWSTR root, DWORD flags) { return S_OK; }
BOOL WINAPI SHUpdateRecycleBinIcon(void) { return TRUE; }

DWORD WINAPI SHRestricted(RESTRICTIONS rest) { return 0; }
BOOL WINAPI RegisterShellHook(HWND h, DWORD type) { return TRUE; }
BOOL WINAPI IsLFNDriveA(LPCSTR path)
{
    DWORD maxlen = 0;
    char root[4] = "C:\\";
    if (path && path[0] && path[1] == ':')
        root[0] = path[0];
    if (!GetVolumeInformationA(path && path[0] == '\\' ? NULL : root, NULL, 0, NULL, &maxlen, NULL, NULL, 0))
        return TRUE;
    return maxlen > 12;
}
BOOL WINAPI IsLFNDriveW(LPCWSTR path)
{
    char a[MAX_PATH];
    return IsLFNDriveA(sh_w2a(path, a, MAX_PATH));
}
BOOL WINAPI IsLFNDrive(LPCSTR path) { return IsLFNDriveA(path); }

int WINAPI DriveType(int drive)
{
    char root[4] = { (char)('A' + drive), ':', '\\', 0 };
    return GetDriveTypeA(root);
}
int WINAPI RealDriveType(int drive, BOOL ok) { return DriveType(drive); }
BOOL WINAPI IsNetDrive(int drive) { return DriveType(drive) == DRIVE_REMOTE; }
void WINAPI InvalidateDriveType(int drive) {}

/* ANSI strings on Windows 95 (the header declares the NT Unicode form) */
BOOL WINAPI GetFileNameFromBrowse(HWND h, PWSTR wfile, UINT n, PCWSTR wdir, PCWSTR wext, PCWSTR wfilter, PCWSTR wtitle)
{
    LPSTR file = (LPSTR)wfile;
    LPCSTR dir = (LPCSTR)wdir, ext = (LPCSTR)wext, filter = (LPCSTR)wfilter, title = (LPCSTR)wtitle;
    typedef BOOL(WINAPI * GOFN)(OPENFILENAMEA *);
    GOFN f = (GOFN)lr_proc("COMDLG32.DLL", "GetOpenFileNameA");
    if (!f)
        return FALSE;
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o;
    o.hwndOwner = h;
    o.lpstrFile = file;
    o.nMaxFile = n;
    o.lpstrInitialDir = dir;
    o.lpstrDefExt = ext;
    o.lpstrFilter = filter;
    o.lpstrTitle = title;
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    return f(&o);
}

int __cdecl ShellMessageBoxA(HINSTANCE inst, HWND h, LPCSTR text, LPCSTR title, UINT type, ...)
{
    char t[1024], c[256], out[2048];
    if ((ULONG_PTR)text < 0x10000) {
        if (!LoadStringA(inst, (UINT)(ULONG_PTR)text, t, sizeof t))
            t[0] = 0;
        text = t;
    }
    if (title && (ULONG_PTR)title < 0x10000) {
        if (!LoadStringA(inst, (UINT)(ULONG_PTR)title, c, sizeof c))
            c[0] = 0;
        title = c;
    }
    va_list ap;
    va_start(ap, type);
    wvnsprintfA(out, sizeof out, text, ap);
    va_end(ap);
    return lr_msgbox(h, out, title ? title : "Infinity 95", type);
}

/* SHGetSettings: the Explorer view defaults */
void WINAPI SHGetSettings(LPSHELLFLAGSTATE sfs, DWORD mask)
{
    if (sfs)
        memset(sfs, 0, sizeof *sfs);
}

HRESULT WINAPI SHLoadInProc(REFCLSID clsid) { return S_OK; }
BOOL WINAPI SHRunControlPanel(PCWSTR wcmd, HWND h)
{
    char a[MAX_PATH];
    const BYTE *b = (const BYTE *)wcmd;
    LPCSTR cmd = (b && b[0] && !b[1]) ? sh_w2a(wcmd, a, MAX_PATH) : (LPCSTR)wcmd;
    char line[MAX_PATH + 32];
    sh_fmt(line, sizeof line, "CONTROL.EXE %s", cmd ? cmd : "");
    return WinExec(line, SW_SHOWNORMAL) > 32;
}
void WINAPI Control_RunDLLA(HWND h, HINSTANCE inst, LPCSTR cmd, int show) { SHRunControlPanel((PCWSTR)cmd, h); }

/* StrRetToStrN: copy a STRRET (returned by IShellFolder::GetDisplayNameOf) */
BOOL WINAPI StrRetToStrNA(LPSTR out, DWORD n, LPSTRRET sr, LPCITEMIDLIST pidl)
{
    if (!out || !sr)
        return FALSE;
    switch (sr->uType) {
    case STRRET_WSTR:
        WideCharToMultiByte(CP_ACP, 0, sr->pOleStr, -1, out, n, NULL, NULL);
        SHFree(sr->pOleStr);
        sr->pOleStr = NULL;
        break;
    case STRRET_CSTR:
        lstrcpynA(out, sr->cStr, n);
        break;
    case STRRET_OFFSET:
        lstrcpynA(out, (LPCSTR)pidl + sr->uOffset, n);
        break;
    default:
        return FALSE;
    }
    return TRUE;
}
HRESULT WINAPI StrRetToBufA(LPSTRRET sr, LPCITEMIDLIST pidl, LPSTR out, UINT n)
{
    return StrRetToStrNA(out, n, sr, pidl) ? S_OK : E_FAIL;
}
