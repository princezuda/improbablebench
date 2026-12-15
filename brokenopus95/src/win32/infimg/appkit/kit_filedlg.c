/* Application kit: Open / Save As. Uses COMDLG32's GetOpenFileNameA /
 * GetSaveFileNameA when that DLL is installed, otherwise a dialog of its
 * own: folder path, Up, a list of folders and files, file name, and the
 * type filter. */
#include "kit.h"


typedef struct {
    BOOL save;
    char dir[MAX_PATH];
    char *path;
    int n;
    const char *filter;
    const char *defext;
    char pattern[64];
} fdctx;

enum { ID_DIR = 101, ID_UP, ID_LIST, ID_NAME, ID_TYPE, ID_DRIVES };

/* "Text Documents|*.txt|All Files|*.*": nth pair */
static BOOL filter_pair(const char *f, int idx, char *name, int nn, char *pat, int np)
{
    int i = 0;
    while (*f) {
        const char *a = f;
        while (*f && *f != '|')
            f++;
        int al = (int)(f - a);
        if (!*f)
            return FALSE;
        f++;
        const char *b = f;
        while (*f && *f != '|')
            f++;
        int bl = (int)(f - b);
        if (*f)
            f++;
        if (i == idx) {
            if (name) {
                lstrcpynA(name, a, al + 1 < nn ? al + 1 : nn);
            }
            if (pat)
                lstrcpynA(pat, b, bl + 1 < np ? bl + 1 : np);
            return TRUE;
        }
        i++;
    }
    return FALSE;
}

static BOOL match_any(const char *pats, const char *name)
{
    char p[64];
    while (*pats) {
        int l = 0;
        while (*pats && *pats != ';' && l < 63)
            p[l++] = *pats++;
        p[l] = 0;
        if (*pats == ';')
            pats++;
        while (p[0] == ' ')
            memmove(p, p + 1, lstrlenA(p));
        if (p[0] && kit_wildmatch(p, name))
            return TRUE;
    }
    return FALSE;
}

static void fd_fill(HWND d, fdctx *c)
{
    HWND lb = GetDlgItem(d, ID_LIST);
    SendMessageA(lb, LB_RESETCONTENT, 0, 0);
    kit_dlg_settext(d, ID_DIR, c->dir);
    char spec[MAX_PATH];
    kit_path_join(spec, sizeof spec, c->dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    int nd = 0;
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
                continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
                continue;
            char item[MAX_PATH + 2];
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                kit_fmt(item, sizeof item, "[%s]", fd.cFileName);
                /* folders go first, in order */
                int pos = 0;
                while (pos < nd) {
                    char t[MAX_PATH + 2];
                    SendMessageA(lb, LB_GETTEXT, pos, (LPARAM)t);
                    if (kit_stricmp(t, item) > 0)
                        break;
                    pos++;
                }
                SendMessageA(lb, LB_INSERTSTRING, pos, (LPARAM)item);
                nd++;
            } else if (match_any(c->pattern, fd.cFileName)) {
                int cnt = (int)SendMessageA(lb, LB_GETCOUNT, 0, 0), pos = nd;
                while (pos < cnt) {
                    char t[MAX_PATH + 2];
                    SendMessageA(lb, LB_GETTEXT, pos, (LPARAM)t);
                    if (kit_stricmp(t, fd.cFileName) > 0)
                        break;
                    pos++;
                }
                SendMessageA(lb, LB_INSERTSTRING, pos, (LPARAM)fd.cFileName);
            }
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
}

static void fd_go(HWND d, fdctx *c, const char *dir)
{
    char n[MAX_PATH];
    kit_path_normalize(dir, n, sizeof n);
    if (!kit_is_dir(n)) {
        kit_error(d, "Open", "The folder \"%s\" was not found.", n);
        return;
    }
    lstrcpynA(c->dir, n, sizeof c->dir);
    fd_fill(d, c);
}

static BOOL fd_accept(HWND d, fdctx *c)
{
    char name[MAX_PATH], full[MAX_PATH * 2];
    kit_dlg_gettext(d, ID_NAME, name, sizeof name);
    if (!name[0])
        return FALSE;
    /* a pattern changes the filter, a folder navigates */
    for (char *p = name; *p; p++)
        if (*p == '*' || *p == '?') {
            lstrcpynA(c->pattern, name, sizeof c->pattern);
            fd_fill(d, c);
            return FALSE;
        }
    if (name[1] == ':' || name[0] == '\\')
        kit_path_normalize(name, full, sizeof full);
    else {
        char j[MAX_PATH * 2];
        kit_path_join(j, sizeof j, c->dir, name);
        kit_path_normalize(j, full, sizeof full);
    }
    if (kit_is_dir(full)) {
        fd_go(d, c, full);
        kit_dlg_settext(d, ID_NAME, "");
        return FALSE;
    }
    if (c->defext && !kit_path_ext(full)[0] && lstrlenA(full) + lstrlenA(c->defext) + 2 < (int)sizeof full) {
        lstrcatA(full, ".");
        lstrcatA(full, c->defext[0] == '.' ? c->defext + 1 : c->defext);
    }
    if (!c->save && !kit_exists(full)) {
        char m[MAX_PATH + 100];
        kit_fmt(m, sizeof m, "%s\nFile not found.\nCheck the file name and try again.", full);
        kit_msgbox(d, m, "Open", MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    if (c->save && kit_exists(full)) {
        char m[MAX_PATH + 100];
        kit_fmt(m, sizeof m, "%s already exists.\nDo you want to replace it?", full);
        if (kit_msgbox(d, m, "Save As", MB_YESNO | MB_ICONEXCLAMATION) != IDYES)
            return FALSE;
    }
    lstrcpynA(c->path, full, c->n);
    return TRUE;
}

static INT_PTR fd_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    fdctx *c = vc;
    switch (m) {
    case WM_INITDIALOG: {
        HWND cb = GetDlgItem(d, ID_TYPE);
        char nm[80], pt[64];
        for (int i = 0; filter_pair(c->filter, i, nm, sizeof nm, pt, sizeof pt); i++)
            SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)nm);
        SendMessageA(cb, CB_SETCURSEL, 0, 0);
        filter_pair(c->filter, 0, NULL, 0, c->pattern, sizeof c->pattern);
        HWND dr = GetDlgItem(d, ID_DRIVES);
        DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; i++)
            if (mask & (1u << i)) {
                char t[8];
                kit_fmt(t, sizeof t, "%c:\\", 'A' + i);
                if (i >= 2)
                    SendMessageA(dr, CB_ADDSTRING, 0, (LPARAM)t);
            }
        char cur[8];
        kit_fmt(cur, sizeof cur, "%c:\\", c->dir[0]);
        SendMessageA(dr, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)cur);
        kit_edit_keys(GetDlgItem(d, ID_DIR));
        fd_fill(d, c);
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDOK:
            if (fd_accept(d, c))
                kit_dlg_end(d, IDOK);
            return TRUE;
        case ID_UP: {
            char p[MAX_PATH];
            kit_path_parent(c->dir, p, sizeof p);
            fd_go(d, c, p);
            return TRUE;
        }
        case ID_DIR:
            if (HIWORD(w) == KITEN_RETURN) {
                char p[MAX_PATH];
                kit_dlg_gettext(d, ID_DIR, p, sizeof p);
                fd_go(d, c, p);
            }
            return TRUE;
        case ID_DRIVES:
            if (HIWORD(w) == CBN_SELCHANGE) {
                char t[8];
                HWND dr = GetDlgItem(d, ID_DRIVES);
                int s = (int)SendMessageA(dr, CB_GETCURSEL, 0, 0);
                if (s >= 0) {
                    SendMessageA(dr, CB_GETLBTEXT, s, (LPARAM)t);
                    fd_go(d, c, t);
                }
            }
            return TRUE;
        case ID_TYPE:
            if (HIWORD(w) == CBN_SELCHANGE) {
                int s = (int)SendMessageA(GetDlgItem(d, ID_TYPE), CB_GETCURSEL, 0, 0);
                filter_pair(c->filter, s, NULL, 0, c->pattern, sizeof c->pattern);
                fd_fill(d, c);
            }
            return TRUE;
        case ID_LIST: {
            HWND lb = GetDlgItem(d, ID_LIST);
            int s = (int)SendMessageA(lb, LB_GETCURSEL, 0, 0);
            if (s < 0)
                return TRUE;
            char t[MAX_PATH + 2];
            SendMessageA(lb, LB_GETTEXT, s, (LPARAM)t);
            BOOL isdir = t[0] == '[';
            if (HIWORD(w) == LBN_SELCHANGE && !isdir)
                kit_dlg_settext(d, ID_NAME, t);
            if (HIWORD(w) == LBN_DBLCLK) {
                if (isdir) {
                    t[lstrlenA(t) - 1] = 0;
                    char p[MAX_PATH];
                    kit_path_join(p, sizeof p, c->dir, t + 1);
                    fd_go(d, c, p);
                } else {
                    kit_dlg_settext(d, ID_NAME, t);
                    if (fd_accept(d, c))
                        kit_dlg_end(d, IDOK);
                }
            }
            return TRUE;
        }
        }
        break;
    }
    return FALSE;
}

typedef struct {
    DWORD lStructSize;
    HWND hwndOwner;
    HINSTANCE hInstance;
    LPCSTR lpstrFilter;
    LPSTR lpstrCustomFilter;
    DWORD nMaxCustFilter;
    DWORD nFilterIndex;
    LPSTR lpstrFile;
    DWORD nMaxFile;
    LPSTR lpstrFileTitle;
    DWORD nMaxFileTitle;
    LPCSTR lpstrInitialDir;
    LPCSTR lpstrTitle;
    DWORD Flags;
    WORD nFileOffset;
    WORD nFileExtension;
    LPCSTR lpstrDefExt;
    LPARAM lCustData;
    void *lpfnHook;
    LPCSTR lpTemplateName;
} kit_ofn;

BOOL kit_file_dialog(HWND owner, BOOL save, const char *title, const char *filter, const char *defext, char *path,
                     int n)
{
    static int tried;
    static BOOL(WINAPI * pOpen)(kit_ofn *);
    static BOOL(WINAPI * pSave)(kit_ofn *);
    if (!tried) {
        tried = 1;
        if (!GetEnvironmentVariableA("INF_KIT_FILEDLG", NULL, 0)) {
            HMODULE c = LoadLibraryA("COMDLG32.DLL");
            if (c) {
                pOpen = (void *)GetProcAddress(c, "GetOpenFileNameA");
                pSave = (void *)GetProcAddress(c, "GetSaveFileNameA");
            }
        }
    }
    char dir[MAX_PATH];
    if (path[0]) {
        if (kit_is_dir(path))
            lstrcpynA(dir, path, sizeof dir);
        else
            kit_path_parent(path, dir, sizeof dir);
    } else
        GetCurrentDirectoryA(sizeof dir, dir);
    if (!kit_is_dir(dir))
        lstrcpyA(dir, "C:\\");
    if ((save ? pSave : pOpen) != NULL) {
        /* COMDLG32 wants the filter as NUL-separated pairs */
        char f[512];
        int l = 0;
        for (const char *p = filter; *p && l < (int)sizeof f - 2; p++)
            f[l++] = *p == '|' ? 0 : *p;
        f[l++] = 0;
        f[l] = 0;
        char file[MAX_PATH];
        lstrcpynA(file, path[0] && !kit_is_dir(path) ? kit_path_name(path) : "", sizeof file);
        kit_ofn o;
        memset(&o, 0, sizeof o);
        o.lStructSize = sizeof o;
        o.hwndOwner = owner;
        o.lpstrFilter = f;
        o.nFilterIndex = 1;
        o.lpstrFile = file;
        o.nMaxFile = sizeof file;
        o.lpstrInitialDir = dir;
        o.lpstrTitle = title;
        o.lpstrDefExt = defext;
        o.Flags = save ? (0x2 /* OFN_OVERWRITEPROMPT */ | 0x800 /* PATHMUSTEXIST */)
                       : (0x1000 /* FILEMUSTEXIST */ | 0x800);
        if (!(save ? pSave : pOpen)(&o))
            return FALSE;
        lstrcpynA(path, file, n);
        return TRUE;
    }
    fdctx c;
    memset(&c, 0, sizeof c);
    c.save = save;
    lstrcpynA(c.dir, dir, sizeof c.dir);
    c.path = path;
    c.n = n;
    c.filter = filter;
    c.defext = defext;
    HWND d = kit_dlg_begin(owner, title, 440, 330);
    kit_dlg_item(d, "Static", save ? "Save &in:" : "Look &in:", WS_VISIBLE, 10, 13, 60, 16, 200);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 70, 10, 60, 160, ID_DRIVES);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 136, 10, 238, 22, ID_DIR);
    kit_dlg_item(d, "Button", "&Up", WS_VISIBLE | WS_TABSTOP, 380, 10, 50, 22, ID_UP);
    kit_dlg_item(d, "ListBox", "", WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 10, 40,
                 420, 200, ID_LIST);
    kit_dlg_item(d, "Static", "File &name:", WS_VISIBLE, 10, 253, 80, 16, 201);
    kit_dlg_item(d, "Edit", path[0] && !kit_is_dir(path) ? kit_path_name(path) : "", WS_VISIBLE | ES_AUTOHSCROLL, 95,
                 250, 250, 22, ID_NAME);
    kit_dlg_item(d, "Static", "Files of &type:", WS_VISIBLE, 10, 285, 80, 16, 202);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 95, 282, 250, 120, ID_TYPE);
    kit_dlg_item(d, "Button", save ? "&Save" : "&Open", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 355, 250, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 355, 282, 75, 23, IDCANCEL);
    SetPropA(d, "kit.focus", GetDlgItem(d, ID_NAME));
    return kit_dlg_run(d, fd_proc, &c) == IDOK;
}
