/* SHFileOperation: copy, move, delete and rename of files and whole trees,
 * with wildcards, multiple sources and destinations, confirmations and a
 * progress window. FOF_ALLOWUNDO deletes outright (there is no Recycle Bin). */
#include "sh.h"

#define DE_SAMEFILE 0x71
#define DE_MANYSRC1DEST 0x72
#define DE_DIFFDIR 0x73
#define DE_OPCANCELLED 0x75
#define DE_DESTSUBTREE 0x76
#define DE_INVALIDFILES 0x7C
#define DE_DESTSAMETREE 0x7D
#define DE_FLDDESTISFILE 0x7E
#define DE_FILEDESTISFLD 0x80
#define DE_ROOTDIR 0x74

typedef struct {
    SHFILEOPSTRUCTA *op;
    BOOL yes_to_all;       /* replace every file */
    BOOL yes_to_all_dirs;
    BOOL cancelled;
    HWND progress;
    HWND progress_text;
    DWORD last_pump;
    int done_count;
} OPCTX;

/* ------------------------------------------------------------------ progress window */
static volatile BOOL progress_cancel;

static LRESULT CALLBACK progress_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_COMMAND && LOWORD(wp) == IDCANCEL) {
        progress_cancel = TRUE;
        return 0;
    }
    if (m == WM_CLOSE) {
        progress_cancel = TRUE;
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static void progress_open(OPCTX *c, const char *title)
{
    WNDCLASSA wc;
    if (c->op->fFlags & FOF_SILENT)
        return;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = progress_proc;
    wc.hInstance = sh_inst;
    wc.hbrBackground = (HBRUSH)(COLOR_3DFACE + 1);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = "InfShFileProgress";
    RegisterClassA(&wc);
    progress_cancel = FALSE;
    c->progress = CreateWindowExA(WS_EX_DLGMODALFRAME, "InfShFileProgress", title,
                                  WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 380, 130, c->op->hwnd, NULL, sh_inst, NULL);
    if (!c->progress)
        return;
    ui_center(c->progress, c->op->hwnd);
    c->progress_text = CreateWindowExA(0, "Static", "", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, 12, 12, 350, 34,
                                       c->progress, NULL, sh_inst, NULL);
    HWND b = CreateWindowExA(0, "Button", "Cancel", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 280, 60, 80, 24,
                             c->progress, (HMENU)IDCANCEL, sh_inst, NULL);
    SendMessageA(c->progress_text, WM_SETFONT, (WPARAM)ui_font(), 0);
    SendMessageA(b, WM_SETFONT, (WPARAM)ui_font(), 0);
    ShowWindow(c->progress, SW_SHOWNORMAL);
    UpdateWindow(c->progress);
}

static void progress_close(OPCTX *c)
{
    if (c->progress)
        DestroyWindow(c->progress);
    c->progress = NULL;
}

/* returns FALSE when the user cancelled */
static BOOL progress_step(OPCTX *c, const char *verb, const char *from, const char *to)
{
    c->done_count++;
    if (c->progress) {
        char t[MAX_PATH * 2 + 32];
        if (!(c->op->fFlags & FOF_SIMPLEPROGRESS))
            sh_fmt(t, sizeof t, "%s %s\n%s%s", verb, PathFindFileNameA(from), to ? "to " : "", to ? to : "");
        else
            sh_fmt(t, sizeof t, "%s", c->op->lpszProgressTitle ? c->op->lpszProgressTitle : verb);
        SetWindowTextA(c->progress_text, t);
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
    if (progress_cancel)
        c->cancelled = TRUE;
    return !c->cancelled;
}

/* ------------------------------------------------------------------ helpers */
static BOOL is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static BOOL exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }
static BOOL has_wild(const char *p) { return StrChrA(p, '*') || StrChrA(p, '?'); }

/* next string of a double-NUL list */
static const char *next_str(const char *p) { return p + lstrlenA(p) + 1; }

static int confirm(OPCTX *c, const char *text, const char *title, UINT type)
{
    if (c->op->fFlags & FOF_NOCONFIRMATION)
        return IDYES;
    return lr_msgbox(c->op->hwnd, text, title, type | MB_ICONQUESTION);
}

/* "Copy of X", "Copy (2) of X" in dir */
static void unique_name(const char *dir, const char *name, char *out)
{
    char cand[MAX_PATH];
    for (int i = 1; i < 1000; i++) {
        if (i == 1)
            sh_fmt(cand, sizeof cand, "Copy of %s", name);
        else
            sh_fmt(cand, sizeof cand, "Copy (%d) of %s", i, name);
        PathCombineA(out, dir, cand);
        if (!exists(out))
            return;
    }
}

static BOOL same_path(const char *a, const char *b)
{
    char x[MAX_PATH], y[MAX_PATH];
    GetFullPathNameA(a, MAX_PATH, x, NULL);
    GetFullPathNameA(b, MAX_PATH, y, NULL);
    PathRemoveBackslashA(x);
    PathRemoveBackslashA(y);
    return !StrCmpIA(x, y);
}

/* is b inside a (or a itself)? */
static BOOL is_subtree(const char *a, const char *b)
{
    char x[MAX_PATH], y[MAX_PATH];
    GetFullPathNameA(a, MAX_PATH, x, NULL);
    GetFullPathNameA(b, MAX_PATH, y, NULL);
    PathRemoveBackslashA(x);
    int l = lstrlenA(x);
    return !StrCmpNIA(x, y, l) && (y[l] == 0 || y[l] == '\\');
}

static DWORD delete_tree(OPCTX *c, const char *path);

static DWORD delete_one(OPCTX *c, const char *path)
{
    if (!progress_step(c, "Deleting", path, NULL))
        return DE_OPCANCELLED;
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES)
        return ERROR_FILE_NOT_FOUND;
    if (a & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesA(path, a & ~FILE_ATTRIBUTE_READONLY);
    if (a & FILE_ATTRIBUTE_DIRECTORY)
        return delete_tree(c, path);
    return DeleteFileA(path) ? 0 : GetLastError();
}

static DWORD delete_tree(OPCTX *c, const char *path)
{
    char pat[MAX_PATH], child[MAX_PATH];
    WIN32_FIND_DATAA fd;
    PathCombineA(pat, path, "*.*");
    HANDLE h = FindFirstFileA(pat, &fd);
    DWORD err = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
                continue;
            PathCombineA(child, path, fd.cFileName);
            err = delete_one(c, child);
        } while (!err && FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (err)
        return err;
    return RemoveDirectoryA(path) ? 0 : GetLastError();
}

static DWORD copy_tree(OPCTX *c, const char *from, const char *to, BOOL move);

/* copy or move one file or directory to an exact destination path */
static DWORD transfer(OPCTX *c, const char *from, const char *to, BOOL move)
{
    char dest[MAX_PATH];
    lstrcpynA(dest, to, MAX_PATH);
    FILEOP_FLAGS fl = c->op->fFlags;
    if (same_path(from, dest)) {
        if (!(fl & FOF_RENAMEONCOLLISION) || move)
            return DE_SAMEFILE;
        char dir[MAX_PATH];
        lstrcpyA(dir, dest);
        PathRemoveFileSpecA(dir);
        unique_name(dir, PathFindFileNameA(from), dest);
    }
    BOOL srcdir = is_dir(from);
    if (srcdir && is_subtree(from, dest))
        return DE_DESTSUBTREE;
    if (exists(dest)) {
        if (fl & FOF_RENAMEONCOLLISION) {
            char dir[MAX_PATH];
            lstrcpyA(dir, dest);
            PathRemoveFileSpecA(dir);
            unique_name(dir, PathFindFileNameA(dest), dest);
        } else if (srcdir) {
            if (!is_dir(dest))
                return DE_FLDDESTISFILE;
            /* merge into the existing folder */
            if (!c->yes_to_all_dirs && !(fl & FOF_NOCONFIRMATION)) {
                char msg[MAX_PATH + 160];
                sh_fmt(msg, sizeof msg, "This folder already contains a folder named '%s'.\n\nIf the files in the "
                                        "existing folder have the same name as files in the folder you are moving or "
                                        "copying, they will be replaced. Do you still want to move or copy the folder?",
                       PathFindFileNameA(dest));
                int r = confirm(c, msg, "Confirm Folder Replace", MB_YESNOCANCEL);
                if (r == IDCANCEL) {
                    c->cancelled = TRUE;
                    return DE_OPCANCELLED;
                }
                if (r == IDNO)
                    return 0;
                c->yes_to_all_dirs = TRUE;
            }
        } else {
            if (is_dir(dest))
                return DE_FILEDESTISFLD;
            if (!c->yes_to_all && !(fl & FOF_NOCONFIRMATION)) {
                char msg[MAX_PATH + 100];
                sh_fmt(msg, sizeof msg, "This folder already contains a file named '%s'.\n\nWould you like to replace "
                                        "the existing file?", PathFindFileNameA(dest));
                int r = confirm(c, msg, "Confirm File Replace", MB_YESNOCANCEL);
                if (r == IDCANCEL) {
                    c->cancelled = TRUE;
                    return DE_OPCANCELLED;
                }
                if (r == IDNO)
                    return 0;
            }
            DWORD a = GetFileAttributesA(dest);
            if (a & FILE_ATTRIBUTE_READONLY)
                SetFileAttributesA(dest, a & ~FILE_ATTRIBUTE_READONLY);
        }
    }
    if (srcdir) {
        if (move && !exists(dest) && (from[0] | 0x20) == (dest[0] | 0x20) && from[1] == ':' && dest[1] == ':') {
            if (!progress_step(c, "Moving", from, dest))
                return DE_OPCANCELLED;
            if (MoveFileA(from, dest))
                return 0;
        }
        DWORD e = copy_tree(c, from, dest, move);
        if (!e && move)
            e = RemoveDirectoryA(from) ? 0 : GetLastError();
        return e;
    }
    if (!progress_step(c, move ? "Moving" : "Copying", from, dest))
        return DE_OPCANCELLED;
    if (move) {
        if (exists(dest))
            DeleteFileA(dest);
        if (MoveFileA(from, dest))
            return 0;
        if (!CopyFileA(from, dest, FALSE))
            return GetLastError();
        SetFileAttributesA(from, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileA(from) ? 0 : GetLastError();
    }
    return CopyFileA(from, dest, FALSE) ? 0 : GetLastError();
}

static DWORD copy_tree(OPCTX *c, const char *from, const char *to, BOOL move)
{
    char pat[MAX_PATH], s[MAX_PATH], d[MAX_PATH];
    WIN32_FIND_DATAA fd;
    if (!is_dir(to) && !CreateDirectoryA(to, NULL))
        return GetLastError();
    PathCombineA(pat, from, "*.*");
    HANDLE h = FindFirstFileA(pat, &fd);
    DWORD err = 0;
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        PathCombineA(s, from, fd.cFileName);
        PathCombineA(d, to, fd.cFileName);
        err = transfer(c, s, d, move);
    } while (!err && !c->cancelled && FindNextFileA(h, &fd));
    FindClose(h);
    return c->cancelled && !err ? DE_OPCANCELLED : err;
}

/* expand one pFrom entry into matching paths (wildcards in the last component) */
typedef struct {
    char **v;
    int n, cap;
} LIST;
static void list_add(LIST *l, const char *s)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        char **nv = sh_alloc(cap * sizeof(char *));
        if (!nv)
            return;
        if (l->v) {
            memcpy(nv, l->v, l->n * sizeof(char *));
            sh_free(l->v);
        }
        l->v = nv;
        l->cap = cap;
    }
    char *d = sh_alloc(lstrlenA(s) + 1);
    if (d) {
        lstrcpyA(d, s);
        l->v[l->n++] = d;
    }
}
static void list_free(LIST *l)
{
    for (int i = 0; i < l->n; i++)
        sh_free(l->v[i]);
    sh_free(l->v);
}

static void expand_source(const char *spec, BOOL filesonly, LIST *out)
{
    char full[MAX_PATH], dir[MAX_PATH], p[MAX_PATH];
    if (!GetFullPathNameA(spec, MAX_PATH, full, NULL))
        lstrcpynA(full, spec, MAX_PATH);
    if (!has_wild(PathFindFileNameA(full))) {
        list_add(out, full);
        return;
    }
    lstrcpyA(dir, full);
    PathRemoveFileSpecA(dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(full, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        if (filesonly && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        PathCombineA(p, dir, fd.cFileName);
        list_add(out, p);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int do_operation(SHFILEOPSTRUCTA *op)
{
    OPCTX c;
    memset(&c, 0, sizeof c);
    c.op = op;
    op->fAnyOperationsAborted = FALSE;
    if (op->fFlags & FOF_WANTMAPPINGHANDLE)
        op->hNameMappings = NULL;
    if (!op->pFrom || !op->pFrom[0])
        return ERROR_INVALID_PARAMETER;
    UINT func = op->wFunc;
    if (func != FO_MOVE && func != FO_COPY && func != FO_DELETE && func != FO_RENAME)
        return ERROR_INVALID_PARAMETER;

    /* sources, with wildcards expanded; an entry that matches nothing is an error */
    LIST src = { 0 };
    int specs = 0;
    for (const char *p = op->pFrom; *p; p = next_str(p)) {
        int before = src.n;
        specs++;
        expand_source(p, (op->fFlags & FOF_FILESONLY) != 0, &src);
        if (src.n == before && !has_wild(p)) {
            list_free(&src);
            return ERROR_FILE_NOT_FOUND;
        }
    }
    for (int i = 0; i < src.n; i++)
        if (!exists(src.v[i])) {
            list_free(&src);
            return ERROR_FILE_NOT_FOUND;
        }
    if (!src.n) {
        list_free(&src);
        return func == FO_DELETE ? 0 : ERROR_FILE_NOT_FOUND;
    }

    DWORD err = 0;
    if (func == FO_DELETE) {
        if (!(op->fFlags & FOF_NOCONFIRMATION)) {
            char msg[MAX_PATH + 80];
            if (src.n == 1)
                sh_fmt(msg, sizeof msg, "Are you sure you want to delete '%s'?", PathFindFileNameA(src.v[0]));
            else
                sh_fmt(msg, sizeof msg, "Are you sure you want to delete these %d items?", src.n);
            if (lr_msgbox(op->hwnd, msg, src.n == 1 && is_dir(src.v[0]) ? "Confirm Folder Delete" : "Confirm File Delete",
                          MB_YESNO | MB_ICONQUESTION) != IDYES) {
                op->fAnyOperationsAborted = TRUE;
                list_free(&src);
                return 0;
            }
        }
        progress_open(&c, "Deleting...");
        for (int i = 0; i < src.n && !err; i++) {
            char root[MAX_PATH];
            lstrcpyA(root, src.v[i]);
            if (PathIsRootA(root)) {
                err = DE_ROOTDIR;
                break;
            }
            err = delete_one(&c, src.v[i]);
        }
        goto finish;
    }

    /* destinations */
    if (!op->pTo) {
        list_free(&src);
        return ERROR_INVALID_PARAMETER;
    }
    LIST dst = { 0 };
    for (const char *p = op->pTo; *p; p = next_str(p)) {
        char full[MAX_PATH];
        if (!GetFullPathNameA(p, MAX_PATH, full, NULL))
            lstrcpynA(full, p, MAX_PATH);
        list_add(&dst, full);
        if (!(op->fFlags & FOF_MULTIDESTFILES))
            break;
    }
    if (!dst.n) {
        list_free(&src);
        return ERROR_INVALID_PARAMETER;
    }

    if (func == FO_RENAME) {
        if (src.n != 1 || dst.n != 1) {
            err = DE_MANYSRC1DEST;
        } else {
            char to[MAX_PATH];
            const char *t = op->pTo;
            if (!StrChrA(t, '\\') && !StrChrA(t, ':')) {
                lstrcpyA(to, src.v[0]);
                PathRemoveFileSpecA(to);
                PathAppendA(to, t);
            } else
                lstrcpyA(to, dst.v[0]);
            if (same_path(src.v[0], to))
                err = 0;
            else if (exists(to))
                err = is_dir(to) ? DE_FILEDESTISFLD : ERROR_ALREADY_EXISTS;
            else
                err = MoveFileA(src.v[0], to) ? 0 : GetLastError();
        }
        list_free(&dst);
        goto finish;
    }

    BOOL move = func == FO_MOVE;
    progress_open(&c, move ? "Moving..." : "Copying...");
    if ((op->fFlags & FOF_MULTIDESTFILES) && dst.n > 1) {
        if (dst.n != src.n)
            err = DE_MANYSRC1DEST;
        for (int i = 0; i < src.n && !err; i++) {
            char target[MAX_PATH];
            if (is_dir(dst.v[i]) && !is_dir(src.v[i]))
                PathCombineA(target, dst.v[i], PathFindFileNameA(src.v[i]));
            else
                lstrcpyA(target, dst.v[i]);
            err = transfer(&c, src.v[i], target, move);
        }
    } else {
        const char *to = dst.v[0];
        BOOL many = src.n > 1 || specs > 1 || has_wild(op->pFrom);
        if (!is_dir(to) && many) {
            /* several sources into a folder that does not exist yet */
            if (exists(to))
                err = DE_FLDDESTISFILE;
            else if (!(op->fFlags & (FOF_NOCONFIRMMKDIR | FOF_NOCONFIRMATION))) {
                char msg[MAX_PATH + 100];
                sh_fmt(msg, sizeof msg, "The folder '%s' does not exist.\n\nDo you want to create it?", to);
                if (lr_msgbox(op->hwnd, msg, "Confirm Create Folder", MB_YESNO | MB_ICONQUESTION) != IDYES)
                    c.cancelled = TRUE;
            }
            if (!err && !c.cancelled && !sh_mkdir_tree(to))
                err = GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
        }
        for (int i = 0; i < src.n && !err && !c.cancelled; i++) {
            char target[MAX_PATH];
            if (is_dir(to) && !(!many && same_path(src.v[i], to) && !(op->fFlags & FOF_RENAMEONCOLLISION)))
                PathCombineA(target, to, PathFindFileNameA(src.v[i]));
            else
                lstrcpyA(target, to);
            /* a single source to a path whose parent is missing: create it quietly like Windows */
            char parent[MAX_PATH];
            lstrcpyA(parent, target);
            PathRemoveFileSpecA(parent);
            if (parent[0] && !is_dir(parent))
                sh_mkdir_tree(parent);
            err = transfer(&c, src.v[i], target, move);
        }
    }
    list_free(&dst);

finish:
    progress_close(&c);
    list_free(&src);
    if (c.cancelled || err == DE_OPCANCELLED) {
        op->fAnyOperationsAborted = TRUE;
        return err ? err : DE_OPCANCELLED;
    }
    if (!err)
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHA, NULL, NULL);
    else if (!(op->fFlags & (FOF_SILENT | FOF_NOERRORUI)) && err != DE_OPCANCELLED) {
        char msg[128];
        sh_fmt(msg, sizeof msg, "The operation could not be completed (error %u).", (unsigned)err);
        lr_msgbox(op->hwnd, msg, "Error", MB_OK | MB_ICONERROR);
    }
    return err;
}

int WINAPI SHFileOperationA(LPSHFILEOPSTRUCTA op)
{
    if (!op)
        return ERROR_INVALID_PARAMETER;
    return do_operation(op);
}

/* a double-NUL Unicode list to ANSI */
static char *list_w2a(LPCWSTR w)
{
    if (!w)
        return NULL;
    int n = 0;
    while (w[n] || w[n + 1])
        n++;
    n += 2;
    int bytes = WideCharToMultiByte(CP_ACP, 0, w, n, NULL, 0, NULL, NULL);
    char *a = sh_zalloc(bytes + 2);
    if (a)
        WideCharToMultiByte(CP_ACP, 0, w, n, a, bytes, NULL, NULL);
    return a;
}

int WINAPI SHFileOperationW(LPSHFILEOPSTRUCTW op)
{
    if (!op)
        return ERROR_INVALID_PARAMETER;
    SHFILEOPSTRUCTA a;
    char title[MAX_PATH];
    memset(&a, 0, sizeof a);
    a.hwnd = op->hwnd;
    a.wFunc = op->wFunc;
    a.fFlags = op->fFlags;
    char *from = list_w2a(op->pFrom), *to = list_w2a(op->pTo);
    a.pFrom = from;
    a.pTo = to;
    a.lpszProgressTitle = sh_w2a(op->lpszProgressTitle, title, MAX_PATH);
    int r = (op->pFrom && !from) ? ERROR_NOT_ENOUGH_MEMORY : do_operation(&a);
    op->fAnyOperationsAborted = a.fAnyOperationsAborted;
    op->hNameMappings = a.hNameMappings;
    sh_free(from);
    sh_free(to);
    return r;
}

void WINAPI SHFreeNameMappings(HANDLE h) {}

/* ANSI on Windows 95, Unicode on NT: a wide string is recognised by its second byte */
static BOOL looks_wide(const void *p) { return p && ((const BYTE *)p)[0] && !((const BYTE *)p)[1]; }
BOOL WINAPI Win32DeleteFile(PCWSTR p) { return looks_wide(p) ? DeleteFileW(p) : DeleteFileA((LPCSTR)p); }
BOOL WINAPI Win32CreateDirectory(LPCSTR p, LPSECURITY_ATTRIBUTES sa) { return CreateDirectoryA(p, sa); }
BOOL WINAPI Win32RemoveDirectory(LPCSTR p) { return RemoveDirectoryA(p); }
