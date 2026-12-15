/*
 * GetOpenFileNamePreview / GetSaveFileNamePreview: a file dialog with a
 * preview pane. The pane opens the selected file through MCI and shows its
 * first frame fitted into the box, with the size and length under it, so any
 * clip the MCI drivers play can be looked at before it is chosen.
 *
 * Built from the standard USER32 controls: the folder, a list of folders,
 * drives and the files that match the current filter, the file name, the
 * "files of type" list, Open/Save and Cancel. Handles lpstrFile (name or full
 * path in, full path out), lpstrFileTitle, lpstrInitialDir, lpstrFilter and
 * nFilterIndex, lpstrTitle, lpstrDefExt, nFileOffset / nFileExtension and the
 * OFN_FILEMUSTEXIST / OFN_PATHMUSTEXIST / OFN_OVERWRITEPROMPT flags.
 */
#include "vfwint.h"
#include <digitalv.h>

enum { ID_PATH = 100, ID_LIST, ID_NAME, ID_TYPE, ID_OK, ID_CANCEL, ID_PREVIEW, ID_INFO, ID_NAMELBL, ID_TYPELBL,
       ID_PREVBOX, ID_LOOKLBL };

typedef struct {
    OPENFILENAMEA *ofn;
    BOOL save, done, ok;
    HWND wnd, list, name, type, path, preview, info;
    char dir[MAX_PATH];
    char filters[16][128];      /* pattern lists of lpstrFilter, by index */
    int nfilters, filter;
    BOOL prev_open;
    char prev_file[MAX_PATH];
} DLG;

/* ------------------------------------------------------------------ helpers */
static char lc(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static BOOL wild(const char *p, const char *s)
{
    for (; *p; p++, s++) {
        if (*p == '*') {
            while (p[1] == '*')
                p++;
            if (!p[1])
                return TRUE;
            for (; *s; s++)
                if (wild(p + 1, s))
                    return TRUE;
            return FALSE;
        }
        if (!*s)
            return FALSE;
        if (*p != '?' && lc(*p) != lc(*s))
            return FALSE;
    }
    return !*s;
}

/* "*.avi;*.mpg" against a name ("*.*" and "*" match everything) */
static BOOL match_list(const char *list, const char *name)
{
    char pat[64];
    while (*list) {
        int k = 0;
        while (*list == ' ' || *list == ';')
            list++;
        while (*list && *list != ';' && k < 63)
            pat[k++] = *list++;
        pat[k] = 0;
        if (!k)
            continue;
        if (!lstrcmpA(pat, "*.*") || wild(pat, name))
            return TRUE;
    }
    return FALSE;
}

static void join(char *out, const char *dir, const char *name)
{
    lstrcpynA(out, dir, MAX_PATH);
    int l = lstrlenA(out);
    if (l && out[l - 1] != '\\' && l < MAX_PATH - 1)
        out[l++] = '\\', out[l] = 0;
    lstrcpynA(out + l, name, MAX_PATH - l);
}

static BOOL is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ------------------------------------------------------------------ the list */
static void fill(DLG *d)
{
    SendMessageA(d->list, WM_SETREDRAW, FALSE, 0);
    SendMessageA(d->list, LB_RESETCONTENT, 0, 0);
    char pat[MAX_PATH];
    join(pat, d->dir, "*.*");
    WIN32_FIND_DATAA fd;
    /* folders first, then files, each in the order the directory has them sorted */
    for (int pass = 0; pass < 2; pass++) {
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE)
            break;
        do {
            BOOL dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!lstrcmpA(fd.cFileName, "."))
                continue;
            if (!lstrcmpA(fd.cFileName, "..") && lstrlenA(d->dir) <= 3)
                continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
                continue;
            char item[MAX_PATH + 2];
            if (pass == 0 && dir) {
                wsprintfA(item, "[%s]", fd.cFileName);
                SendMessageA(d->list, LB_ADDSTRING, 0, (LPARAM)item);
            } else if (pass == 1 && !dir &&
                       ((d->nfilters == 0 && d->filter != 15) || match_list(d->filters[d->filter], fd.cFileName))) {
                SendMessageA(d->list, LB_ADDSTRING, 0, (LPARAM)fd.cFileName);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++)
        if (drives & (1u << i)) {
            char item[8] = "[-a-]";
            item[2] = (char)('a' + i);
            SendMessageA(d->list, LB_ADDSTRING, 0, (LPARAM)item);
        }
    SendMessageA(d->list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(d->list, NULL, TRUE);
    SetWindowTextA(d->path, d->dir);
}

static void set_dir(DLG *d, const char *p)
{
    char full[MAX_PATH];
    char *fp;
    if (!GetFullPathNameA(p, MAX_PATH, full, &fp))
        lstrcpynA(full, p, MAX_PATH);
    int l = lstrlenA(full);
    if (l > 3 && full[l - 1] == '\\')
        full[l - 1] = 0;
    if (!is_dir(full))
        return;
    lstrcpynA(d->dir, full, MAX_PATH);
    fill(d);
}

/* ------------------------------------------------------------------ preview */
static void preview_close(DLG *d)
{
    if (d->prev_open) {
        mciSendStringA("close vfwpreview", NULL, 0, NULL);
        d->prev_open = FALSE;
    }
    d->prev_file[0] = 0;
    SetWindowTextA(d->info, "");
    InvalidateRect(d->preview, NULL, TRUE);
}

static void preview(DLG *d, const char *file)
{
    if (!lstrcmpiA(file, d->prev_file))
        return;
    preview_close(d);
    if (!exists(file))
        return;
    lstrcpynA(d->prev_file, file, MAX_PATH);
    char cmd[MAX_PATH + 64], ret[64];
    wsprintfA(cmd, "open \"%s\" alias vfwpreview", file);
    if (mciSendStringA(cmd, NULL, 0, NULL)) {
        SetWindowTextA(d->info, "No preview");
        return;
    }
    d->prev_open = TRUE;
    DWORD ms = 0;
    mciSendStringA("set vfwpreview time format ms", NULL, 0, NULL);
    if (!mciSendStringA("status vfwpreview length", ret, sizeof ret, NULL))
        for (const char *p = ret; *p >= '0' && *p <= '9'; p++)
            ms = ms * 10 + *p - '0';
    char info[96];
    ret[0] = 0;
    mciSendStringA("capability vfwpreview has video", ret, sizeof ret, NULL);
    RECT src = { 0, 0, 0, 0 };
    if (!lstrcmpiA(ret, "true") && !mciSendStringA("where vfwpreview source", ret, sizeof ret, NULL)) {
        const char *p = ret;
        LONG v[4] = { 0, 0, 0, 0 };
        for (int i = 0; i < 4; i++) {
            while (*p == ' ')
                p++;
            while (*p >= '0' && *p <= '9')
                v[i] = v[i] * 10 + *p++ - '0';
        }
        SetRect(&src, 0, 0, v[2], v[3]);
    }
    if (src.right > 0 && src.bottom > 0) {
        RECT c;
        GetClientRect(d->preview, &c);
        /* fit, keeping the shape; never enlarge more than twice */
        int w = c.right, h = src.bottom * c.right / src.right;
        if (h > c.bottom) {
            h = c.bottom;
            w = src.right * c.bottom / src.bottom;
        }
        if (w > src.right * 2) {
            w = src.right * 2;
            h = src.bottom * 2;
        }
        wsprintfA(cmd, "window vfwpreview handle %u", (unsigned)(UINT_PTR)d->preview);
        mciSendStringA(cmd, NULL, 0, NULL);
        wsprintfA(cmd, "put vfwpreview destination at %d %d %d %d", (c.right - w) / 2, (c.bottom - h) / 2, w, h);
        mciSendStringA(cmd, NULL, 0, NULL);
        mciSendStringA("seek vfwpreview to start", NULL, 0, NULL);
        wsprintfA(info, "%ld x %ld, %u.%u seconds", src.right, src.bottom, (unsigned)(ms / 1000),
                  (unsigned)(ms % 1000 / 100));
    } else {
        wsprintfA(info, "Sound, %u.%u seconds", (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
    }
    SetWindowTextA(d->info, info);
    InvalidateRect(d->preview, NULL, TRUE);
}

static LRESULT CALLBACK preview_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        DLG *d = (DLG *)GetWindowLongA(h, GWL_USERDATA);
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        FillRect(dc, &c, GetSysColorBrush(COLOR_BTNFACE));
        if (d && d->prev_open) {
            char cmd[64];
            wsprintfA(cmd, "update vfwpreview hdc %u", (unsigned)(UINT_PTR)dc);
            mciSendStringA(cmd, NULL, 0, NULL);
        }
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND)
        return 1;
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ accept */
static void selection_to_name(DLG *d)
{
    int i = (int)SendMessageA(d->list, LB_GETCURSEL, 0, 0);
    if (i < 0)
        return;
    char item[MAX_PATH + 2];
    SendMessageA(d->list, LB_GETTEXT, i, (LPARAM)item);
    if (item[0] == '[') {
        preview_close(d);
        return;
    }
    SetWindowTextA(d->name, item);
    char full[MAX_PATH];
    join(full, d->dir, item);
    if (!d->save)
        preview(d, full);
}

/* returns TRUE when the dialog is finished */
static BOOL dlg_accept(DLG *d)
{
    char name[MAX_PATH], full[MAX_PATH];
    GetWindowTextA(d->name, name, sizeof name);
    int i = (int)SendMessageA(d->list, LB_GETCURSEL, 0, 0);
    if (!name[0] && i >= 0) {
        char item[MAX_PATH + 2];
        SendMessageA(d->list, LB_GETTEXT, i, (LPARAM)item);
        lstrcpynA(name, item, sizeof name);
    }
    if (!name[0])
        return FALSE;
    /* a folder or a drive from the list */
    int l = lstrlenA(name);
    if (name[0] == '[' && name[l - 1] == ']') {
        if (l == 5 && name[1] == '-' && name[3] == '-') {
            char drv[4] = "c:\\";
            drv[0] = name[2];
            set_dir(d, drv);
        } else {
            name[l - 1] = 0;
            join(full, d->dir, name + 1);
            set_dir(d, full);
        }
        SetWindowTextA(d->name, "");
        return FALSE;
    }
    /* a pattern typed into the name box becomes the filter */
    BOOL wildcard = FALSE;
    for (const char *p = name; *p; p++)
        if (*p == '*' || *p == '?')
            wildcard = TRUE;
    if (name[1] == ':' || name[0] == '\\')
        lstrcpynA(full, name, sizeof full);
    else
        join(full, d->dir, name);
    if (wildcard) {
        lstrcpynA(d->filters[15], name, sizeof d->filters[15]);     /* slot 15: a typed pattern */
        d->filter = 15;
        fill(d);
        return FALSE;
    }
    if (is_dir(full)) {
        set_dir(d, full);
        SetWindowTextA(d->name, "");
        return FALSE;
    }
    /* default extension */
    const char *base = full;
    for (const char *p = full; *p; p++)
        if (*p == '\\')
            base = p + 1;
    BOOL has_ext = FALSE;
    for (const char *p = base; *p; p++)
        if (*p == '.')
            has_ext = TRUE;
    OPENFILENAMEA *o = d->ofn;
    if (!has_ext && o->lpstrDefExt && o->lpstrDefExt[0] && !exists(full)) {
        int fl = lstrlenA(full);
        if (fl + 1 + lstrlenA(o->lpstrDefExt) < MAX_PATH)
            wsprintfA(full + fl, ".%s", o->lpstrDefExt);
    }
    if (!d->save && (o->Flags & OFN_FILEMUSTEXIST) && !exists(full)) {
        char msg[MAX_PATH + 96];
        wsprintfA(msg, "%s\nFile not found.\nPlease verify the correct file name was given.", full);
        MessageBoxA(d->wnd, msg, o->lpstrTitle ? o->lpstrTitle : "Open", MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    if (d->save && (o->Flags & OFN_OVERWRITEPROMPT) && exists(full)) {
        char msg[MAX_PATH + 64];
        wsprintfA(msg, "%s already exists.\nDo you want to replace it?", full);
        if (MessageBoxA(d->wnd, msg, o->lpstrTitle ? o->lpstrTitle : "Save As", MB_YESNO | MB_ICONEXCLAMATION) != IDYES)
            return FALSE;
    }
    if (!o->lpstrFile || (DWORD)lstrlenA(full) >= o->nMaxFile) {
        if (o->lpstrFile && o->nMaxFile >= 2)
            *(WORD *)o->lpstrFile = (WORD)lstrlenA(full) + 1;      /* the size it needed */
        d->ok = FALSE;
        return TRUE;
    }
    lstrcpyA(o->lpstrFile, full);
    base = full;
    for (const char *p = full; *p; p++)
        if (*p == '\\')
            base = p + 1;
    o->nFileOffset = (WORD)(base - full);
    const char *dot = NULL;
    for (const char *p = base; *p; p++)
        if (*p == '.')
            dot = p;
    o->nFileExtension = dot ? (WORD)(dot + 1 - full) : (WORD)lstrlenA(full);
    if (o->lpstrFileTitle && o->nMaxFileTitle)
        lstrcpynA(o->lpstrFileTitle, base, o->nMaxFileTitle);
    if (d->nfilters && d->filter < 15)
        o->nFilterIndex = d->filter + 1;
    d->ok = TRUE;
    return TRUE;
}

/* ------------------------------------------------------------------ window */
static LRESULT CALLBACK dlg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DLG *d = (DLG *)GetWindowLongA(h, GWL_USERDATA);
    switch (msg) {
    case WM_COMMAND:
        if (!d)
            break;
        switch (LOWORD(wp)) {
        case ID_OK:
            if (dlg_accept(d))
                d->done = TRUE;
            return 0;
        case ID_CANCEL:
            d->ok = FALSE;
            d->done = TRUE;
            return 0;
        case ID_LIST:
            if (HIWORD(wp) == LBN_SELCHANGE)
                selection_to_name(d);
            else if (HIWORD(wp) == LBN_DBLCLK && dlg_accept(d))
                d->done = TRUE;
            return 0;
        case ID_TYPE:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                int i = (int)SendMessageA(d->type, CB_GETCURSEL, 0, 0);
                if (i >= 0 && i < d->nfilters) {
                    d->filter = i;
                    fill(d);
                }
            }
            return 0;
        }
        break;
    case WM_CLOSE:
        if (d) {
            d->ok = FALSE;
            d->done = TRUE;
        }
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static HWND ctl(HWND parent, const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id,
                DWORD ex)
{
    HWND c = CreateWindowExA(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, (HMENU)(UINT_PTR)id,
                             vfw_inst, NULL);
    SendMessageA(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    return c;
}

BOOL vfw_file_dialog(OPENFILENAMEA *o, BOOL save)
{
    if (!o || o->lStructSize < sizeof(OPENFILENAMEA) - 12)
        return FALSE;
    static BOOL registered;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = dlg_proc;
        wc.hInstance = vfw_inst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "VfwFileDialog";
        wc.cbWndExtra = 0;
        RegisterClassA(&wc);
        wc.lpfnWndProc = preview_proc;
        wc.lpszClassName = "VfwPreviewPane";
        wc.hbrBackground = NULL;
        RegisterClassA(&wc);
        registered = TRUE;
    }
    DLG *d = vfw_alloc(sizeof *d);
    if (!d)
        return FALSE;
    d->ofn = o;
    d->save = save;
    /* filters: "Description\0patterns\0...\0\0" */
    const char *f = o->lpstrFilter;
    char descs[16][96];
    while (f && *f && d->nfilters < 15) {
        lstrcpynA(descs[d->nfilters], f, sizeof descs[0]);
        f += lstrlenA(f) + 1;
        if (!*f)
            break;
        lstrcpynA(d->filters[d->nfilters], f, sizeof d->filters[0]);
        f += lstrlenA(f) + 1;
        d->nfilters++;
    }
    d->filter = o->nFilterIndex >= 1 && (int)o->nFilterIndex <= d->nfilters ? (int)o->nFilterIndex - 1 : 0;
    /* the starting folder: the path in lpstrFile, the initial directory, or the current one */
    char start[MAX_PATH] = "", initial_name[MAX_PATH] = "";
    if (o->lpstrFile && o->lpstrFile[0]) {
        lstrcpynA(start, o->lpstrFile, sizeof start);
        char *slash = NULL;
        for (char *p = start; *p; p++)
            if (*p == '\\')
                slash = p;
        if (slash) {
            lstrcpynA(initial_name, slash + 1, sizeof initial_name);
            slash[slash == start + 2 ? 1 : 0] = 0;
        } else {
            lstrcpynA(initial_name, start, sizeof initial_name);
            start[0] = 0;
        }
    }
    if (!start[0] && o->lpstrInitialDir)
        lstrcpynA(start, o->lpstrInitialDir, sizeof start);
    if (!start[0] || !is_dir(start))
        GetCurrentDirectoryA(sizeof start, start);
    HWND owner = o->hwndOwner;
    const char *title = o->lpstrTitle ? o->lpstrTitle : save ? "Save As" : "Open";
    int W = save ? 380 : 560, H = 330;
    RECT pr;
    if (owner && IsWindow(owner))
        GetWindowRect(owner, &pr);
    else
        SetRect(&pr, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int x = pr.left + (pr.right - pr.left - W) / 2, y = pr.top + (pr.bottom - pr.top - H) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND w = CreateWindowExA(WS_EX_DLGMODALFRAME, "VfwFileDialog", title, WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, W,
                             H, owner, NULL, vfw_inst, NULL);
    if (!w) {
        vfw_free(d);
        return FALSE;
    }
    d->wnd = w;
    SetWindowLongA(w, GWL_USERDATA, (LONG)(LONG_PTR)d);
    ctl(w, "Static", save ? "Save &in:" : "Look &in:", 0, 10, 12, 60, 16, ID_LOOKLBL, 0);
    d->path = ctl(w, "Static", "", SS_LEFTNOWORDWRAP, 72, 12, 280, 16, ID_PATH, 0);
    d->list = ctl(w, "ListBox", "", WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY | LBS_HASSTRINGS, 10, 34, 340, 176, ID_LIST,
                  WS_EX_CLIENTEDGE);
    ctl(w, "Static", "File &name:", 0, 10, 222, 80, 16, ID_NAMELBL, 0);
    d->name = ctl(w, "Edit", initial_name, WS_TABSTOP | ES_AUTOHSCROLL, 96, 219, 170, 22, ID_NAME, WS_EX_CLIENTEDGE);
    ctl(w, "Static", save ? "Save as &type:" : "Files of &type:", 0, 10, 252, 84, 16, ID_TYPELBL, 0);
    d->type = ctl(w, "ComboBox", "", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 96, 249, 170, 160, ID_TYPE, 0);
    ctl(w, "Button", save ? "&Save" : "&Open", WS_TABSTOP | BS_DEFPUSHBUTTON, 276, 218, 74, 24, ID_OK, 0);
    ctl(w, "Button", "Cancel", WS_TABSTOP | BS_PUSHBUTTON, 276, 248, 74, 24, ID_CANCEL, 0);
    for (int i = 0; i < d->nfilters; i++)
        SendMessageA(d->type, CB_ADDSTRING, 0, (LPARAM)descs[i]);
    SendMessageA(d->type, CB_SETCURSEL, d->filter, 0);
    if (!save) {
        ctl(w, "Button", "Preview", BS_GROUPBOX, 362, 28, 184, 214, ID_PREVBOX, 0);
        d->preview = CreateWindowExA(WS_EX_CLIENTEDGE, "VfwPreviewPane", "", WS_CHILD | WS_VISIBLE, 372, 48, 164, 148,
                                     w, (HMENU)ID_PREVIEW, vfw_inst, NULL);
        SetWindowLongA(d->preview, GWL_USERDATA, (LONG)(LONG_PTR)d);
        d->info = ctl(w, "Static", "", SS_CENTER, 368, 204, 172, 30, ID_INFO, 0);
    }
    set_dir(d, start);
    if (!d->dir[0]) {
        lstrcpyA(d->dir, "C:\\");
        fill(d);
    }
    if (owner)
        EnableWindow(owner, FALSE);
    ShowWindow(w, SW_SHOW);
    int sel = initial_name[0] ? (int)SendMessageA(d->list, LB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)initial_name) : -1;
    if (sel >= 0) {
        SendMessageA(d->list, LB_SETCURSEL, sel, 0);
        selection_to_name(d);           /* and its preview */
    } else if (!initial_name[0] && SendMessageA(d->list, LB_GETCOUNT, 0, 0) > 0)
        SendMessageA(d->list, LB_SETCURSEL, 0, 0);
    SetFocus(initial_name[0] ? d->name : d->list);
    if (initial_name[0])
        SendMessageA(d->name, EM_SETSEL, 0, -1);
    MSG m;
    while (!d->done && GetMessageA(&m, NULL, 0, 0)) {
        if (m.message == WM_KEYDOWN && (m.hwnd == w || IsChild(w, m.hwnd))) {
            if (m.wParam == VK_ESCAPE) {
                d->ok = FALSE;
                d->done = TRUE;
                continue;
            }
            if (m.wParam == VK_RETURN) {
                if (dlg_accept(d))
                    d->done = TRUE;
                continue;
            }
        }
        if (IsDialogMessageA(w, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    if (m.message == WM_QUIT && !d->done)
        PostQuitMessage((int)m.wParam);
    preview_close(d);
    if (owner) {
        EnableWindow(owner, TRUE);
        SetActiveWindow(owner);
    }
    DestroyWindow(w);
    BOOL ok = d->ok;
    vfw_free(d);
    return ok;
}

/* the wide versions go through the ANSI one */
BOOL vfw_file_dialog_w(OPENFILENAMEW *w, BOOL save)
{
    if (!w)
        return FALSE;
    OPENFILENAMEA a;
    memset(&a, 0, sizeof a);
    a.lStructSize = sizeof a;
    a.hwndOwner = w->hwndOwner;
    a.Flags = w->Flags;
    a.nFilterIndex = w->nFilterIndex;
    char file[MAX_PATH] = "", title[128] = "", dir[MAX_PATH] = "", ext[16] = "", ftitle[MAX_PATH] = "";
    static char filter[1024];
    if (w->lpstrFile)
        WideCharToMultiByte(CP_ACP, 0, w->lpstrFile, -1, file, sizeof file, NULL, NULL);
    a.lpstrFile = file;
    a.nMaxFile = sizeof file;
    if (w->lpstrTitle) {
        WideCharToMultiByte(CP_ACP, 0, w->lpstrTitle, -1, title, sizeof title, NULL, NULL);
        a.lpstrTitle = title;
    }
    if (w->lpstrInitialDir) {
        WideCharToMultiByte(CP_ACP, 0, w->lpstrInitialDir, -1, dir, sizeof dir, NULL, NULL);
        a.lpstrInitialDir = dir;
    }
    if (w->lpstrDefExt) {
        WideCharToMultiByte(CP_ACP, 0, w->lpstrDefExt, -1, ext, sizeof ext, NULL, NULL);
        a.lpstrDefExt = ext;
    }
    if (w->lpstrFilter) {
        /* double-NUL terminated list */
        const WCHAR *s = w->lpstrFilter;
        int n = 0;
        while (*s && n < (int)sizeof filter - 2) {
            int l = WideCharToMultiByte(CP_ACP, 0, s, -1, filter + n, sizeof filter - n - 1, NULL, NULL);
            if (l <= 0)
                break;
            n += l;
            while (*s)
                s++;
            s++;
        }
        filter[n] = 0;
        filter[n + 1] = 0;
        a.lpstrFilter = filter;
    }
    if (w->lpstrFileTitle) {
        a.lpstrFileTitle = ftitle;
        a.nMaxFileTitle = sizeof ftitle;
    }
    if (!vfw_file_dialog(&a, save))
        return FALSE;
    if (!w->lpstrFile || (DWORD)lstrlenA(file) >= w->nMaxFile)
        return FALSE;
    MultiByteToWideChar(CP_ACP, 0, file, -1, w->lpstrFile, w->nMaxFile);
    if (w->lpstrFileTitle && w->nMaxFileTitle)
        MultiByteToWideChar(CP_ACP, 0, ftitle, -1, w->lpstrFileTitle, w->nMaxFileTitle);
    w->nFileOffset = a.nFileOffset;
    w->nFileExtension = a.nFileExtension;
    w->nFilterIndex = a.nFilterIndex;
    return TRUE;
}
