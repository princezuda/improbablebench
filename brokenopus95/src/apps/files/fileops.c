/* Infinity Files: copy, move and delete on a worker thread. The window
 * that started the operation keeps running; a progress window appears when
 * the work takes longer than half a second, with a Cancel button. Errors
 * are put to the user (Abort / Retry / Ignore) from the UI thread, so a bad
 * file never hangs the program. */
#include "files.h"

typedef struct {
    int type;
    char **src;
    int nsrc;
    char dest[MAX_PATH];
    HWND owner, prog;
    volatile LONG cancel;
    unsigned long long total, done;
    int files_total, files_done;
    CRITICAL_SECTION lock;
    char cur[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    BOOL replace_all, skip_all;
    int errors;
    DWORD start;
} fop;

static fop *active;
BOOL fileop_busy(void) { return active != NULL; }

/* ------------------------------------------------------------------ progress window */
#define ID_CANCEL 100

static LRESULT CALLBACK prog_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    fop *op = (fop *)GetWindowLongA(h, 0);
    switch (m) {
    case WM_CREATE:
        CreateWindowExA(0, "Button", "Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 290, 92, 80, 24, h,
                        (HMENU)ID_CANCEL, kit_inst, NULL);
        SendMessageA(GetDlgItem(h, ID_CANCEL), WM_SETFONT, (WPARAM)kit_font, 0);
        SetTimer(h, 1, 250, NULL);
        return 0;
    case WM_TIMER:
        if (op && !IsWindowVisible(h) && GetTickCount() - op->start > 500) {
            ShowWindow(h, SW_SHOWNOACTIVATE);
        }
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_APP_PROGRESS:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == ID_CANCEL && op) {
            InterlockedExchange(&op->cancel, 1);
            EnableWindow(GetDlgItem(h, ID_CANCEL), FALSE);
        }
        return 0;
    case WM_CLOSE:
        if (op)
            InterlockedExchange(&op->cancel, 1);
        return 0;
    case WM_APP_ASK: {
        if (!IsWindowVisible(h))
            ShowWindow(h, SW_SHOW);
        return kit_msgbox(h, (const char *)l, "Infinity Files", (UINT)w);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        RECT top = { 0, 0, r.right, 88 };
        FillRect(dc, &top, GetSysColorBrush(COLOR_BTNFACE));
        RECT bot = { 0, 88, 280, r.bottom };
        FillRect(dc, &bot, GetSysColorBrush(COLOR_BTNFACE));
        if (op) {
            char a[MAX_PATH + 40], b[MAX_PATH * 2 + 40];
            int pct;
            EnterCriticalSection(&op->lock);
            kit_fmt(a, sizeof a, "%s %s", op->type == OP_DELETE ? "Deleting" : op->type == OP_MOVE ? "Moving" : "Copying",
                    op->cur);
            if (op->type == OP_DELETE)
                kit_fmt(b, sizeof b, "From '%s'", op->from);
            else
                kit_fmt(b, sizeof b, "From '%s' to '%s'", op->from, op->to);
            unsigned long long tot = op->total ? op->total : 1;
            pct = op->type == OP_DELETE ? (op->files_total ? op->files_done * 100 / op->files_total : 0)
                                        : (int)(op->done * 100 / tot);
            LeaveCriticalSection(&op->lock);
            if (pct > 100)
                pct = 100;
            HGDIOBJ of = SelectObject(dc, kit_font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            RECT t1 = { 12, 10, r.right - 12, 28 }, t2 = { 12, 30, r.right - 12, 48 };
            DrawTextA(dc, a, -1, &t1, DT_SINGLELINE | DT_NOPREFIX | DT_PATH_ELLIPSIS);
            DrawTextA(dc, b, -1, &t2, DT_SINGLELINE | DT_NOPREFIX | DT_PATH_ELLIPSIS);
            RECT bar = { 12, 56, r.right - 12, 76 };
            DrawEdge(dc, &bar, EDGE_SUNKEN, BF_RECT);
            RECT in = { bar.left + 2, bar.top + 2, bar.right - 2, bar.bottom - 2 };
            FillRect(dc, &in, GetSysColorBrush(COLOR_BTNFACE));
            /* Win95-style blocks */
            int wfull = in.right - in.left, wdone = wfull * pct / 100;
            for (int x = 0; x < wdone; x += 9) {
                RECT blk = { in.left + x, in.top + 1, in.left + (x + 7 < wdone ? x + 7 : wdone), in.bottom - 1 };
                FillRect(dc, &blk, GetSysColorBrush(COLOR_HIGHLIGHT));
            }
            char c[64];
            kit_fmt(c, sizeof c, "%d%% complete", pct);
            RECT t3 = { 12, 94, 280, 112 };
            DrawTextA(dc, c, -1, &t3, DT_SINGLELINE);
            SelectObject(dc, of);
        }
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

/* ------------------------------------------------------------------ worker helpers */
static int ask(fop *op, UINT flags, const char *fmt, ...)
{
    char msg[MAX_PATH * 3];
    va_list ap;
    va_start(ap, fmt);
    extern int rtl_vsnprintf(char *, size_t, const char *, va_list);
    rtl_vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    return (int)SendMessageA(op->prog, WM_APP_ASK, flags, (LPARAM)msg);
}

static void syserr(DWORD e, char *buf, int n)
{
    buf[0] = 0;
    if (!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, buf, n, NULL))
        kit_fmt(buf, n, "Error %u.", e);
    int l = lstrlenA(buf);
    while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r' || buf[l - 1] == ' '))
        buf[--l] = 0;
}

/* returns 0 retry, 1 skip, 2 abort */
static int on_error(fop *op, const char *what, const char *path)
{
    DWORD e = GetLastError();
    op->errors++;
    if (op->skip_all)
        return 1;
    char s[256];
    syserr(e, s, sizeof s);
    int r = ask(op, MB_ABORTRETRYIGNORE | MB_ICONEXCLAMATION, "Cannot %s '%s':\n%s", what, path, s);
    if (r == IDRETRY)
        return 0;
    if (r == IDIGNORE)
        return 1;
    InterlockedExchange(&op->cancel, 1);
    return 2;
}

static void set_cur(fop *op, const char *src, const char *dstdir)
{
    EnterCriticalSection(&op->lock);
    lstrcpynA(op->cur, kit_path_name(src), sizeof op->cur);
    kit_path_parent(src, op->from, sizeof op->from);
    lstrcpynA(op->to, dstdir ? dstdir : "", sizeof op->to);
    LeaveCriticalSection(&op->lock);
    PostMessageA(op->prog, WM_APP_PROGRESS, 0, 0);
}

static void measure(fop *op, const char *path)
{
    if (op->cancel)
        return;
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(path, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    FindClose(f);
    op->files_total++;
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        op->total += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        return;
    }
    char spec[MAX_PATH];
    kit_path_join(spec, sizeof spec, path, "*.*");
    f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        char sub[MAX_PATH];
        kit_path_join(sub, sizeof sub, path, fd.cFileName);
        measure(op, sub);
    } while (FindNextFileA(f, &fd) && !op->cancel);
    FindClose(f);
}

static BOOL is_inside(const char *child, const char *parent)
{
    int l = lstrlenA(parent);
    if (kit_strnicmp(child, parent, l))
        return FALSE;
    return child[l] == 0 || child[l] == '\\' || (l && parent[l - 1] == '\\');
}

static BOOL copy_file(fop *op, const char *src, const char *dst)
{
    for (;;) {
        HANDLE in = CreateFileA(src, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (in == INVALID_HANDLE_VALUE) {
            int r = on_error(op, "read", src);
            if (r == 0)
                continue;
            return FALSE;
        }
        DWORD attr = GetFileAttributesA(src);
        HANDLE out = CreateFileA(dst, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (out == INVALID_HANDLE_VALUE) {
            CloseHandle(in);
            int r = on_error(op, "create", dst);
            if (r == 0)
                continue;
            return FALSE;
        }
        static char buf[64 * 1024];
        BOOL ok = TRUE;
        for (;;) {
            DWORD got = 0, put = 0;
            if (op->cancel) {
                ok = FALSE;
                break;
            }
            if (!ReadFile(in, buf, sizeof buf, &got, NULL)) {
                ok = FALSE;
                break;
            }
            if (!got)
                break;
            if (!WriteFile(out, buf, got, &put, NULL) || put != got) {
                ok = FALSE;
                break;
            }
            EnterCriticalSection(&op->lock);
            op->done += got;
            LeaveCriticalSection(&op->lock);
        }
        FILETIME c, a, w;
        if (ok && GetFileTime(in, &c, &a, &w))
            SetFileTime(out, &c, &a, &w);
        DWORD err = GetLastError();
        CloseHandle(in);
        CloseHandle(out);
        if (!ok) {
            DeleteFileA(dst);
            if (op->cancel)
                return FALSE;
            SetLastError(err);
            int r = on_error(op, "copy", src);
            if (r == 0)
                continue;
            return FALSE;
        }
        if (attr != INVALID_FILE_ATTRIBUTES)
            SetFileAttributesA(dst, attr & ~FILE_ATTRIBUTE_DIRECTORY);
        return TRUE;
    }
}

/* the destination name for src inside dir; "Copy of" when it is the same file */
static void target_name(const char *src, const char *dir, char *out, int n)
{
    kit_path_join(out, n, dir, kit_path_name(src));
    if (kit_stricmp(out, src))
        return;
    for (int i = 1; i < 100; i++) {
        char nm[MAX_PATH];
        if (i == 1)
            kit_fmt(nm, sizeof nm, "Copy of %s", kit_path_name(src));
        else
            kit_fmt(nm, sizeof nm, "Copy (%d) of %s", i, kit_path_name(src));
        kit_path_join(out, n, dir, nm);
        if (!kit_exists(out))
            return;
    }
}

/* returns FALSE when the item should not be written (declined or cancelled) */
static BOOL confirm_replace(fop *op, const char *dst)
{
    if (!kit_exists(dst) || kit_is_dir(dst))
        return TRUE;
    if (op->replace_all)
        return TRUE;
    int r = ask(op, MB_YESNOCANCEL | MB_ICONQUESTION,
                "This folder already contains a file named '%s'.\n\nWould you like to replace it?\n\n"
                "(Yes replaces it, No skips it, Cancel stops.)", kit_path_name(dst));
    if (r == IDCANCEL) {
        InterlockedExchange(&op->cancel, 1);
        return FALSE;
    }
    return r == IDYES;
}

static BOOL copy_tree(fop *op, const char *src, const char *dst)
{
    if (op->cancel)
        return FALSE;
    DWORD a = GetFileAttributesA(src);
    if (a == INVALID_FILE_ATTRIBUTES)
        return on_error(op, "find", src) == 1;
    char dstdir[MAX_PATH];
    kit_path_parent(dst, dstdir, sizeof dstdir);
    set_cur(op, src, dstdir);
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        if (!confirm_replace(op, dst))
            return !op->cancel;
        if (kit_exists(dst))
            SetFileAttributesA(dst, FILE_ATTRIBUTE_NORMAL);
        BOOL ok = copy_file(op, src, dst);
        op->files_done++;
        return ok || !op->cancel;
    }
    while (!kit_is_dir(dst) && !CreateDirectoryA(dst, NULL)) {
        int r = on_error(op, "create the folder", dst);
        if (r)
            return r == 1;
    }
    op->files_done++;
    char spec[MAX_PATH];
    kit_path_join(spec, sizeof spec, src, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(spec, &fd);
    if (f == INVALID_HANDLE_VALUE)
        return TRUE;
    BOOL ok = TRUE;
    do {
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        char s2[MAX_PATH], d2[MAX_PATH];
        kit_path_join(s2, sizeof s2, src, fd.cFileName);
        kit_path_join(d2, sizeof d2, dst, fd.cFileName);
        if (!copy_tree(op, s2, d2))
            ok = FALSE;
    } while (!op->cancel && FindNextFileA(f, &fd));
    FindClose(f);
    return ok && !op->cancel;
}

static BOOL delete_tree(fop *op, const char *path)
{
    if (op->cancel)
        return FALSE;
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES)
        return TRUE;
    set_cur(op, path, NULL);
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        char spec[MAX_PATH];
        kit_path_join(spec, sizeof spec, path, "*.*");
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA(spec, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
                    continue;
                char sub[MAX_PATH];
                kit_path_join(sub, sizeof sub, path, fd.cFileName);
                delete_tree(op, sub);
            } while (!op->cancel && FindNextFileA(f, &fd));
            FindClose(f);
        }
        if (op->cancel)
            return FALSE;
        if (a & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesA(path, FILE_ATTRIBUTE_DIRECTORY);
        while (!RemoveDirectoryA(path)) {
            int r = on_error(op, "delete the folder", path);
            if (r)
                return FALSE;
        }
    } else {
        if (a & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN))
            SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        while (!DeleteFileA(path)) {
            int r = on_error(op, "delete", path);
            if (r)
                return FALSE;
        }
    }
    op->files_done++;
    PostMessageA(op->prog, WM_APP_PROGRESS, 0, 0);
    return TRUE;
}

static BOOL same_drive(const char *a, const char *b)
{
    return a[1] == ':' && b[1] == ':' && (a[0] | 32) == (b[0] | 32);
}

static DWORD WINAPI worker(LPVOID arg)
{
    fop *op = arg;
    kit_log("file operation %d: %d item(s) -> %s", op->type, op->nsrc, op->dest);
    for (int i = 0; i < op->nsrc && !op->cancel; i++)
        if (op->type != OP_MOVE || !same_drive(op->src[i], op->dest))
            measure(op, op->src[i]);
    for (int i = 0; i < op->nsrc && !op->cancel; i++) {
        const char *s = op->src[i];
        if (op->type == OP_DELETE) {
            delete_tree(op, s);
            continue;
        }
        char dst[MAX_PATH];
        if (kit_is_dir(s) && is_inside(op->dest, s)) {
            SetLastError(0);
            ask(op, MB_OK | MB_ICONEXCLAMATION, "Cannot %s '%s': the destination folder is inside the source folder.",
                op->type == OP_MOVE ? "move" : "copy", kit_path_name(s));
            op->errors++;
            continue;
        }
        if (op->type == OP_MOVE) {
            char parent[MAX_PATH];
            kit_path_parent(s, parent, sizeof parent);
            if (!kit_stricmp(parent, op->dest))
                continue;       /* already there */
            kit_path_join(dst, sizeof dst, op->dest, kit_path_name(s));
            set_cur(op, s, op->dest);
            if (same_drive(s, op->dest)) {
                if (!confirm_replace(op, dst))
                    continue;
                if (kit_exists(dst) && !kit_is_dir(dst)) {
                    SetFileAttributesA(dst, FILE_ATTRIBUTE_NORMAL);
                    DeleteFileA(dst);
                }
                BOOL moved = FALSE;
                for (;;) {
                    if (MoveFileA(s, dst)) {
                        moved = TRUE;
                        break;
                    }
                    /* a folder that exists at the destination: merge by copy + delete */
                    if (kit_is_dir(dst))
                        break;
                    int r = on_error(op, "move", s);
                    if (r)
                        break;
                }
                if (moved || op->cancel || !kit_is_dir(dst))
                    continue;
            }
            if (copy_tree(op, s, dst) && !op->cancel)
                delete_tree(op, s);
        } else {
            target_name(s, op->dest, dst, sizeof dst);
            copy_tree(op, s, dst);
        }
    }
    kit_log("file operation done: %d error(s)%s", op->errors, op->cancel ? ", cancelled" : "");
    PostMessageA(op->prog, WM_APP_OPDONE, 0, 0);
    return 0;
}

/* the progress window outlives the worker; it frees the operation */
static LRESULT CALLBACK prog_outer(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_APP_OPDONE) {
        fop *op = (fop *)GetWindowLongA(h, 0);
        if (op) {
            PostMessageA(op->owner, WM_APP_REFRESH, 0, 0);
            /* tell every other Infinity Files window too */
            HWND o = NULL;
            while ((o = FindWindowExA(NULL, o, "InfinityFiles", NULL)) != NULL)
                if (o != op->owner)
                    PostMessageA(o, WM_APP_REFRESH, 0, 0);
            SetWindowLongA(h, 0, 0);
            for (int i = 0; i < op->nsrc; i++)
                kit_free(op->src[i]);
            kit_free(op->src);
            DeleteCriticalSection(&op->lock);
            kit_free(op);
            active = NULL;
        }
        DestroyWindow(h);
        return 0;
    }
    return prog_proc(h, m, w, l);
}

void fileop_start(HWND owner, int type, char **src, int nsrc, const char *dest)
{
    if (active) {
        kit_msgbox(owner, "Another file operation is still running. Wait for it to finish.", "Infinity Files",
                   MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (!nsrc)
        return;
    fop *op = kit_alloc(sizeof *op);
    op->type = type;
    op->nsrc = nsrc;
    op->src = kit_alloc(sizeof(char *) * nsrc);
    for (int i = 0; i < nsrc; i++)
        op->src[i] = kit_strdup(src[i]);
    lstrcpynA(op->dest, dest ? dest : "", sizeof op->dest);
    op->owner = owner;
    op->start = GetTickCount();
    InitializeCriticalSection(&op->lock);
    static int registered;
    if (!registered) {
        registered = 1;
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = prog_outer;
        wc.hInstance = kit_inst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "FilesProgress";
        wc.cbWndExtra = 4;
        RegisterClassA(&wc);
    }
    RECT r = { 0, 0, 382, 124 };
    AdjustWindowRectEx(&r, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME);
    RECT o;
    GetWindowRect(owner, &o);
    int w = r.right - r.left, h = r.bottom - r.top;
    const char *title = type == OP_DELETE ? "Deleting..." : type == OP_MOVE ? "Moving..." : "Copying...";
    op->prog = CreateWindowExA(WS_EX_DLGMODALFRAME, "FilesProgress", title, WS_POPUP | WS_CAPTION | WS_SYSMENU,
                               (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 2, w, h, owner, NULL, kit_inst, NULL);
    if (!op->prog) {
        kit_error(owner, "Infinity Files", "Cannot start the file operation.");
        return;
    }
    SetWindowLongA(op->prog, 0, (LONG)op);
    active = op;
    HANDLE t = CreateThread(NULL, 0, worker, op, 0, NULL);
    if (!t) {
        kit_error(owner, "Infinity Files", "Cannot start the file operation.");
        PostMessageA(op->prog, WM_APP_OPDONE, 0, 0);
        return;
    }
    CloseHandle(t);
}
