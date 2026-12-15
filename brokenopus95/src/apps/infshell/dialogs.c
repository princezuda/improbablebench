/* The shell's dialogs: Run, Shut Down, Close Program (Ctrl+Alt+Del),
 * Properties, Find, Help and the Control Panel. */
#include "shell.h"

/* ------------------------------------------------------------------ Run */
#define ID_RUNEDIT 100
#define ID_BROWSE 101
static DLG *run_dlg;

static int mru_load(char list[][MAX_PATH], int max)
{
    int len = 0, n = 0;
    char *d = read_file(RUNMRU_FILE, 32768, &len);
    if (!d)
        return 0;
    char *p = d;
    while (*p && n < max) {
        char *e = p;
        while (*e && *e != '\n')
            e++;
        char save = *e;
        *e = 0;
        scopy(list[n], p, MAX_PATH);
        str_trim(list[n]);
        if (list[n][0])
            n++;
        *e = save;
        p = *e ? e + 1 : e;
    }
    xfree(d);
    return n;
}

static void mru_add(const char *cmd)
{
    static char list[20][MAX_PATH];
    int n = mru_load(list, 19);
    char *out = xalloc(21 * (MAX_PATH + 2));
    if (!out)
        return;
    lstrcpyA(out, cmd);
    lstrcatA(out, "\r\n");
    for (int i = 0; i < n; i++)
        if (!str_ieq(list[i], cmd)) {
            lstrcatA(out, list[i]);
            lstrcatA(out, "\r\n");
        }
    if (!write_file(RUNMRU_FILE, out, lstrlenA(out)))
        slog("run: cannot write %s", RUNMRU_FILE);
    xfree(out);
}

static void run_mru_pick(MITEM *it, void *ctx)
{
    if (run_dlg) {
        dlg_set_text(run_dlg, ID_RUNEDIT, it->path);
        dlg_focus(run_dlg, ID_RUNEDIT);
    }
}

/* the command is resolved on a worker thread: a drive that does not answer
 * must never freeze the dialog (or the shell) */
typedef struct {
    int id;
    char cmd[512];
    char path[MAX_PATH];
    char args[1024];
    char err[700];
    int result;
    HWND hwnd;
} RUNJOB;
static int run_job_id, run_pending_id;

static DWORD WINAPI run_thread(LPVOID p)
{
    RUNJOB *j = p;
    j->result = run_resolve(j->cmd, j->path, j->args, sizeof j->args, j->err, sizeof j->err);
    if (!PostMessageA(j->hwnd, WM_SH_RUNDONE, 0, (LPARAM)j))
        xfree(j);
    return 0;
}

static void run_select_all(void)
{
    if (!run_dlg)
        return;
    CTL *e = dlg_ctl(run_dlg, ID_RUNEDIT);
    e->anchor = 0;
    e->caret = lstrlenA(e->text);
    dlg_focus(run_dlg, ID_RUNEDIT);
}

static void run_busy(DLG *d, BOOL busy)
{
    dlg_ctl(d, IDOK)->disabled = busy;
    dlg_ctl(d, ID_BROWSE)->disabled = busy;
    dlg_invalidate(d);
    SetCursor(LoadCursorA(NULL, busy ? IDC_WAIT : IDC_ARROW));
}

static void run_start(DLG *d)
{
    if (run_pending_id)
        return;
    char cmd[512];
    scopy(cmd, dlg_ctl(d, ID_RUNEDIT)->text, sizeof cmd);
    str_trim(cmd);
    if (!cmd[0])
        return;
    RUNJOB *j = xalloc(sizeof *j);
    if (!j)
        return;
    j->id = ++run_job_id;
    scopy(j->cmd, cmd, sizeof j->cmd);
    j->hwnd = d->hwnd;
    HANDLE t = CreateThread(NULL, 0, run_thread, j, 0, NULL);
    if (!t) {
        xfree(j);
        msgbox(d->hwnd, "Infinity 95 could not start another task. Close a program and try again.", "Run",
               MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(t);
    run_pending_id = j->id;
    run_busy(d, TRUE);
    SetTimer(d->hwnd, 3, 8000, NULL);
}

static LRESULT run_msg(DLG *d, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled)
{
    if (msg == WM_SH_RUNDONE) {
        *handled = TRUE;
        RUNJOB *j = (RUNJOB *)lp;
        if (j->id != run_pending_id) {
            xfree(j);               /* written off after the time-out */
            return 0;
        }
        run_pending_id = 0;
        KillTimer(d->hwnd, 3);
        run_busy(d, FALSE);
        char cmd[512], err[700];
        scopy(cmd, j->cmd, sizeof cmd);
        scopy(err, j->err, sizeof err);
        BOOL ok = FALSE;
        if (j->result == RUN_URL)
            ok = shell_start_url(j->args, d->hwnd);
        else if (j->result == RUN_PATH)
            ok = shell_open_path(j->path, j->args, d->hwnd);
        xfree(j);
        if (ok) {
            mru_add(cmd);
            dlg_end(d, IDOK);
            return 0;
        }
        if (err[0])
            msgbox(d->hwnd, err, cmd, MB_OK | MB_ICONERROR);
        run_select_all();
        return 0;
    }
    if (msg == WM_TIMER && wp == 3) {
        *handled = TRUE;
        KillTimer(d->hwnd, 3);
        if (!run_pending_id)
            return 0;
        run_pending_id = 0;
        run_busy(d, FALSE);
        char m[700], shown[120];
        scopy(shown, dlg_ctl(d, ID_RUNEDIT)->text, sizeof shown);
        wsprintfA(m, "Infinity 95 cannot reach '%s'. The drive or folder is not responding. Check that the disk is "
                     "ready and try again.", shown);
        msgbox(d->hwnd, m, "Run", MB_OK | MB_ICONWARNING);
        run_select_all();
        return 0;
    }
    return 0;
}

static void run_cmd(DLG *d, int id, int code)
{
    if (id == ID_RUNEDIT && code == EN_DROP) {
        static char list[20][MAX_PATH];
        int n = mru_load(list, 20);
        MENU *m = menu_new(MK_POPUP);
        for (int i = 0; i < n; i++) {
            MITEM *it = menu_add(m, list[i], -1, 1);
            if (it)
                scopy(it->path, list[i], MAX_PATH);
        }
        if (!n) {
            MITEM *it = menu_add(m, "(No history yet)", -1, 0);
            if (it)
                it->flags |= MI_DISABLED;
        }
        CTL *e = dlg_ctl(d, ID_RUNEDIT);
        m->fixed_w = e->r.right - e->r.left;
        POINT p = { e->r.left, e->r.bottom };
        ClientToScreen(d->hwnd, &p);
        menu_popup(m, p.x, p.y, FALSE, run_mru_pick, NULL);
        return;
    }
    if (code != BN_CLICK)
        return;
    if (id == IDCANCEL) {
        dlg_end(d, IDCANCEL);
        return;
    }
    if (id == ID_BROWSE) {
        char path[MAX_PATH];
        if (browse_dialog(d->hwnd, path, MAX_PATH, "Browse", TRUE)) {
            char q[MAX_PATH + 4];
            BOOL space = FALSE;
            for (char *p = path; *p; p++)
                if (*p == ' ')
                    space = TRUE;
            wsprintfA(q, space ? "\"%s\"" : "%s", path);
            dlg_set_text(d, ID_RUNEDIT, q);
        }
        dlg_focus(d, ID_RUNEDIT);
        return;
    }
    if (id == IDOK)
        run_start(d);
}

static void run_destroy(DLG *d)
{
    run_dlg = NULL;
    run_pending_id = 0;
}

void run_dialog(const char *initial)
{
    if (run_dlg) {
        SetForegroundWindow(run_dlg->hwnd);
        return;
    }
    DLG *d = dlg_create("Run", 341, 152, NULL, IC_RUN);
    if (!d)
        return;
    run_dlg = d;
    d->on_cmd = run_cmd;
    d->on_msg = run_msg;
    d->on_destroy = run_destroy;
    dlg_add(d, C_ICON, 12, 14, 32, 32, "", 0)->icon = IC_RUN;
    dlg_add(d, C_LABEL, 56, 14, 276, 34,
            "Type the name of a program, folder, or document, and Infinity 95 will open it for you.", 0);
    dlg_add(d, C_LABEL, 12, 64, 40, 16, "Open:", 0);
    char list[1][MAX_PATH];
    const char *init = initial;
    if (!init && mru_load(list, 1))
        init = list[0];
    CTL *e = dlg_add(d, C_EDIT, 56, 60, 276, 22, init ? init : "", ID_RUNEDIT);
    e->drop = TRUE;
    e->anchor = 0;
    e->caret = lstrlenA(e->text);
    d->focus = d->nctl - 1;
    dlg_add(d, C_BUTTON, 98, 118, 75, 23, "OK", IDOK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 179, 118, 75, 23, "Cancel", IDCANCEL);
    dlg_add(d, C_BUTTON, 260, 118, 75, 23, "Browse...", ID_BROWSE);
    slog("run dialog open");
    dlg_show(d);
}

/* ------------------------------------------------------------------ Shut Down */
static HWND dim_wnd;
static CANVAS dim_cv;

static LRESULT CALLBACK dim_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dim_cv.dc)
            BitBlt(dc, 0, 0, dim_cv.w, dim_cv.h, dim_cv.dc, 0, 0, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATEANDEAT;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* the Win95 touch: everything behind the question goes half dark */
static void dim_screen(BOOL on)
{
    if (!on) {
        if (dim_wnd)
            DestroyWindow(dim_wnd);
        dim_wnd = NULL;
        cv_free(&dim_cv);
        return;
    }
    static BOOL reg;
    if (!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = dim_proc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "InfShellDim";
        RegisterClassA(&wc);
        reg = TRUE;
    }
    if (!cv_ensure(&dim_cv, g_sw, g_sh))
        return;
    HDC sdc = GetDC(NULL);
    BitBlt(dim_cv.dc, 0, 0, g_sw, g_sh, sdc, 0, 0, SRCCOPY);
    ReleaseDC(NULL, sdc);
    GdiFlush();
    for (int y = 0; y < g_sh; y++)
        for (int x = (y & 1); x < g_sw; x += 2)
            dim_cv.px[y * g_sw + x] = 0;
    dim_wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, "InfShellDim", "", WS_POPUP, 0, 0,
                              g_sw, g_sh, NULL, NULL, g_inst, NULL);
    ShowWindow(dim_wnd, SW_SHOWNA);
    UpdateWindow(dim_wnd);
}

static BOOL shutdown_open;

/* dlg_run_modal frees the dialog, so the choice is captured through on_cmd */
static int shut_choice;
static void shut_cmd(DLG *d, int id, int code)
{
    if (code == BN_CLICK && (id == 10 || id == 11 || id == 12))
        shut_choice = id - 10;
    else if (code == BN_CLICK && id == 20)
        msgbox(d->hwnd, "Shut down: closes every program and turns the computer off.\nRestart: closes every program and "
                        "starts Infinity 95 again.\nDOS mode: restarts the computer (the DOS box is inside Infinity 95: "
                        "use \xE2\x88\x9E Prompt).",
               "Shut Down", MB_OK | MB_ICONINFORMATION);
    else if (code == BN_CLICK && (id == IDYES || id == IDNO || id == IDCANCEL))
        dlg_end(d, id == IDCANCEL ? IDNO : id);
}

static void do_shutdown(int choice)
{
    UINT how = choice == 0 ? EWX_SHUTDOWN : EWX_REBOOT;
    slog("shutdown: %s", choice == 0 ? "shut down" : choice == 1 ? "restart" : "restart in DOS mode (restart)");
    character_event("Goodbye!");
    menu_close_all();
    if (!ExitWindowsEx(how, 0)) {
        dim_screen(FALSE);
        msgbox(NULL, "A program did not allow Infinity 95 to shut down. Close it and try again.", "Shut Down",
               MB_OK | MB_ICONWARNING);
    }
}

void shutdown_dialog(void)
{
    if (shutdown_open)
        return;
    shutdown_open = TRUE;
    menu_close_all();
    /* let whatever the menu covered repaint before the screen is captured */
    UpdateWindow(g_desktop);
    UpdateWindow(g_taskbar);
    DWORD until = GetTickCount() + 200;
    MSG pm;
    while (GetTickCount() < until) {
        while (PeekMessageA(&pm, NULL, 0, 0, PM_REMOVE)) {
            if (pm.message == WM_QUIT) {
                PostQuitMessage(0);
                break;
            }
            TranslateMessage(&pm);
            DispatchMessageA(&pm);
        }
        Sleep(10);
    }
    dim_screen(TRUE);
    DLG *d = dlg_create("Shut Down Infinity 95", 330, 150, NULL, IC_SHUTDOWN);
    if (!d) {
        dim_screen(FALSE);
        shutdown_open = FALSE;
        return;
    }
    SetWindowPos(d->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    dlg_add(d, C_ICON, 14, 14, 32, 32, "", 0)->icon = IC_SHUTDOWN;
    dlg_add(d, C_LABEL, 62, 14, 250, 16, "Are you sure you want to:", 0);
    CTL *r1 = dlg_add(d, C_RADIO, 62, 36, 250, 18, "Shut down the computer?", 10);
    CTL *r2 = dlg_add(d, C_RADIO, 62, 56, 250, 18, "Restart the computer?", 11);
    CTL *r3 = dlg_add(d, C_RADIO, 62, 76, 250, 18, "Restart the computer in DOS mode?", 12);
    r1->group = r2->group = r3->group = 1;
    r1->checked = TRUE;
    shut_choice = 0;
    d->focus = 2;
    dlg_add(d, C_BUTTON, 86, 114, 75, 23, "Yes", IDYES)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 167, 114, 75, 23, "No", IDNO);
    dlg_add(d, C_BUTTON, 248, 114, 75, 23, "Help", 20);
    d->on_cmd = shut_cmd;
    int r = dlg_run_modal(d);
    shutdown_open = FALSE;
    if (r == IDYES)
        do_shutdown(shut_choice);
    else
        dim_screen(FALSE);
}

/* ------------------------------------------------------------------ Close Program */
#define ID_TASKS 200
#define ID_ENDTASK 201
#define ID_SHUTDOWN 202
static DLG *cp_dlg;

typedef struct {
    HWND list[128];
    int n;
} TASKS;

static BOOL CALLBACK collect_task(HWND h, LPARAM lp)
{
    TASKS *t = (TASKS *)lp;
    if (t->n >= 128)
        return FALSE;
    DWORD style = 0, ex = 0;
    HWND owner = NULL;
    if (!InfGetWindowInfo(h, &style, &ex, &owner, NULL))
        return TRUE;
    if (!(style & WS_VISIBLE) || owner || (ex & WS_EX_TOOLWINDOW))
        return TRUE;
    if (!(style & WS_CAPTION) && !(ex & WS_EX_APPWINDOW))
        return TRUE;
    if (h == g_desktop || h == g_taskbar || (cp_dlg && h == cp_dlg->hwnd))
        return TRUE;
    char title[8];
    if (!GetWindowTextA(h, title, sizeof title))
        return TRUE;
    t->list[t->n++] = h;
    return TRUE;
}

static void cp_fill(DLG *d)
{
    CTL *l = dlg_ctl(d, ID_TASKS);
    HWND selh = l->sel >= 0 && l->sel < l->n ? (HWND)l->items[l->sel].data : NULL;
    int oldtop = l->top;
    TASKS t;
    t.n = 0;
    EnumWindows(collect_task, (LPARAM)&t);
    list_clear(l);
    for (int i = 0; i < t.n; i++) {
        char title[200], line[260];
        GetWindowTextA(t.list[i], title, sizeof title);
        if (IsHungAppWindow(t.list[i]))
            wsprintfA(line, "%s [Not responding]", title);
        else
            scopy(line, title, sizeof line);
        HICON ic = NULL;
        InfGetWindowInfo(t.list[i], NULL, NULL, NULL, &ic);
        LITEM *it = list_add(l, line, "", ic ? -1 : IC_APP, (LPARAM)t.list[i]);
        if (it && ic)
            it->hicon = ic;
        if (t.list[i] == selh)
            l->sel = l->n - 1;
    }
    list_add(l, "Infinity Shell", "", IC_INFINITY, 0);
    l->top = oldtop;
    if (l->sel < 0)
        l->sel = 0;
    dlg_invalidate(d);
}

static void cp_timer(DLG *d) { cp_fill(d); }

static void end_task(DLG *d)
{
    CTL *l = dlg_ctl(d, ID_TASKS);
    if (l->sel < 0 || l->sel >= l->n)
        return;
    HWND h = (HWND)l->items[l->sel].data;
    if (h == (HWND)1) {
        msgbox(d->hwnd, "This part of the shell cannot be ended on its own. End \"Infinity Shell\" to restart the "
                        "whole shell.", "Close Program", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (!h) {
        slog("close program: ending the shell (it restarts)");
        ExitProcess(0);
    }
    if (!IsWindow(h)) {
        cp_fill(d);
        return;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (IsHungAppWindow(h)) {
        slog("close program: terminating hung process %u", pid);
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (!p || !TerminateProcess(p, 1))
            msgbox(d->hwnd, "The program could not be ended.", "Close Program", MB_OK | MB_ICONERROR);
        if (p)
            CloseHandle(p);
    } else {
        slog("close program: asking window %p (pid %u) to close", h, pid);
        PostMessageA(h, WM_CLOSE, 0, 0);
    }
    dlg_end(d, IDOK);
}

static void cp_cmd(DLG *d, int id, int code)
{
    if (id == ID_TASKS && code == LN_DBLCLK)
        end_task(d);
    if (code != BN_CLICK)
        return;
    if (id == ID_ENDTASK)
        end_task(d);
    else if (id == ID_SHUTDOWN) {
        dlg_end(d, IDCANCEL);
        shell_post(SHCMD_SHUTDOWN, NULL);
    } else if (id == IDCANCEL)
        dlg_end(d, IDCANCEL);
}

static void cp_destroy(DLG *d) { cp_dlg = NULL; }

void closeprog_dialog(void)
{
    if (cp_dlg) {
        SetForegroundWindow(cp_dlg->hwnd);
        return;
    }
    menu_close_all();
    DLG *d = dlg_create("Close Program", 330, 262, NULL, IC_APP);
    if (!d)
        return;
    cp_dlg = d;
    d->on_cmd = cp_cmd;
    d->on_timer = cp_timer;
    d->on_destroy = cp_destroy;
    SetWindowPos(d->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    CTL *l = dlg_add(d, C_LIST, 10, 10, 310, 160, "", ID_TASKS);
    l->rowh = 18;
    dlg_add(d, C_LABEL, 10, 178, 310, 44,
            "WARNING: Pressing CTRL+ALT+DEL again will restart your computer. You will lose unsaved information in "
            "all programs that are running.", 0);
    dlg_add(d, C_BUTTON, 83, 230, 75, 23, "End Task", ID_ENDTASK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 164, 230, 75, 23, "Shut Down", ID_SHUTDOWN);
    dlg_add(d, C_BUTTON, 245, 230, 75, 23, "Cancel", IDCANCEL);
    d->focus = 0;
    cp_fill(d);
    slog("close program dialog open, %d tasks", l->n);
    dlg_show(d);
}

void closeprog_sas(void)
{
    if (cp_dlg && IsWindow(cp_dlg->hwnd)) {
        slog("Ctrl+Alt+Del pressed twice: restarting");
        ExitWindowsEx(EWX_REBOOT | EWX_FORCE, 0);
        return;
    }
    closeprog_dialog();
}

/* ------------------------------------------------------------------ Properties */
static void fmt_size(char *out, DWORD b)
{
    if (b < 1024)
        wsprintfA(out, "%u bytes", b);
    else if (b < 1024 * 1024)
        wsprintfA(out, "%uKB (%u bytes)", (b + 1023) / 1024, b);
    else
        wsprintfA(out, "%u.%uMB (%u bytes)", b / (1024 * 1024), (b % (1024 * 1024)) * 10 / (1024 * 1024), b);
}

static void fmt_time(char *out, FILETIME ft)
{
    FILETIME lt;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&ft, &lt);
    FileTimeToSystemTime(&lt, &st);
    int h = st.wHour % 12;
    wsprintfA(out, "%02d/%02d/%04d %d:%02d %s", st.wMonth, st.wDay, st.wYear, h ? h : 12, st.wMinute,
              st.wHour < 12 ? "AM" : "PM");
}

static DWORD dir_size(const char *dir, int *files, int depth, int *budget)
{
    DENTRY *e = xalloc(256 * sizeof(DENTRY));
    if (!e)
        return 0;
    int n = dir_list(dir, e, 256, FALSE);
    DWORD total = 0;
    for (int i = 0; i < n && *budget > 0; i++, (*budget)--) {
        if (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 6) {
                char sub[MAX_PATH];
                path_join(sub, dir, e[i].name);
                total += dir_size(sub, files, depth + 1, budget);
            }
        } else {
            total += e[i].size;
            (*files)++;
        }
    }
    xfree(e);
    return total;
}

void properties_dialog(const char *path, const char *display, int virt)
{
    char title[200];
    wsprintfA(title, "%s Properties", display);
    DLG *d = dlg_create(title, 330, 290, NULL, -1);
    if (!d)
        return;
    d->on_cmd = NULL;
    HICON ic = virt == 1 ? icon_stock(IC_COMPUTER, 32) : virt == 2 ? icon_stock(IC_BIN, 32) : icon_for_path(path, 32);
    CTL *i = dlg_add(d, C_ICON, 16, 14, 32, 32, "", 0);
    i->hicon = ic;
    dlg_add(d, C_LABEL, 70, 22, 240, 16, display, 0);
    dlg_add(d, C_HLINE, 14, 54, 302, 2, "", 0);
    const char *keys[8];
    char vals[8][300];
    int n = 0;
    if (virt == 1) {
        MEMORYSTATUS ms;
        ms.dwLength = sizeof ms;
        GlobalMemoryStatus(&ms);
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        keys[n] = "System:";
        scopy(vals[n++], "Infinity 95", 300);
        keys[n] = "Shell:";
        scopy(vals[n++], "Infinity Shell (INFSHELL.EXE)", 300);
        keys[n] = "Memory:";
        wsprintfA(vals[n++], "%u KB RAM, %u KB free", (DWORD)(ms.dwTotalPhys / 1024), (DWORD)(ms.dwAvailPhys / 1024));
        keys[n] = "Processor:";
        wsprintfA(vals[n++], "x86 family %u", si.wProcessorLevel);
        keys[n] = "Screen:";
        wsprintfA(vals[n++], "%d x %d, 32-bit colour", g_sw, g_sh);
    } else if (virt == 2) {
        int files = 0, budget = 5000;
        DWORD sz = dir_size(DELETED_DIR, &files, 0, &budget);
        keys[n] = "Location:";
        scopy(vals[n++], DELETED_DIR, 300);
        keys[n] = "Contains:";
        wsprintfA(vals[n++], "%d file(s)", files);
        keys[n] = "Size:";
        fmt_size(vals[n++], sz);
    } else {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(path, &fd);
        BOOL isdir = dir_exists(path);
        const char *ext = path_ext(path);
        keys[n] = "Type:";
        if (isdir)
            scopy(vals[n], "File Folder", 300);
        else if (is_shortcut_ext(ext))
            scopy(vals[n], "Shortcut", 300);
        else if (str_ieq(ext, ".EXE") || str_ieq(ext, ".COM"))
            scopy(vals[n], "Application", 300);
        else if (*ext)
            wsprintfA(vals[n], "%s File", ext + 1);
        else
            scopy(vals[n], "File", 300);
        n++;
        keys[n] = "Location:";
        path_dir(vals[n++], path);
        if (isdir) {
            int files = 0, budget = 5000;
            DWORD sz = dir_size(path, &files, 0, &budget);
            keys[n] = "Size:";
            fmt_size(vals[n++], sz);
            keys[n] = "Contains:";
            wsprintfA(vals[n++], "%d file(s)", files);
        } else if (h != INVALID_HANDLE_VALUE) {
            keys[n] = "Size:";
            fmt_size(vals[n++], fd.nFileSizeLow);
        }
        if (h != INVALID_HANDLE_VALUE) {
            keys[n] = "Modified:";
            fmt_time(vals[n++], fd.ftLastWriteTime);
            FindClose(h);
        }
        if (is_shortcut_ext(ext)) {
            SHORTCUT s;
            if (shortcut_read(path, &s)) {
                keys[n] = "Target:";
                scopy(vals[n], s.target, 300);
                scat(vals[n], " ", 300);
                scat(vals[n], s.args, 300);
                n++;
            }
        }
        DWORD a = GetFileAttributesA(path);
        keys[n] = "Attributes:";
        wsprintfA(vals[n++], "%s%s%s%s", (a & FILE_ATTRIBUTE_READONLY) ? "Read-only " : "",
                  (a & FILE_ATTRIBUTE_HIDDEN) ? "Hidden " : "", (a & FILE_ATTRIBUTE_ARCHIVE) ? "Archive " : "",
                  (a & FILE_ATTRIBUTE_SYSTEM) ? "System" : "");
    }
    int y = 66;
    for (int k = 0; k < n; k++) {
        dlg_add(d, C_LABEL, 16, y, 76, 16, keys[k], 0);
        dlg_add(d, C_LABEL, 96, y, 220, 30, vals[k], 0);
        y += lstrlenA(vals[k]) > 34 ? 32 : 22;
    }
    dlg_add(d, C_BUTTON, 164, 256, 75, 23, "OK", IDOK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 245, 256, 75, 23, "Cancel", IDCANCEL);
    d->focus = d->nctl - 2;
    dlg_show(d);
}

/* ------------------------------------------------------------------ Find */
#define ID_NAMED 300
#define ID_LOOKIN 301
#define ID_FINDNOW 302
#define ID_STOP 303
#define ID_NEW 304
#define ID_RESULTS 305
#define ID_STATUS 306
static DLG *find_dlg;
static int find_gen;

static void find_results(DLG *d)
{
    SRESULT *r = xalloc(200 * sizeof(SRESULT));
    if (!r)
        return;
    BOOL done = FALSE;
    int n = search_results(find_gen, r, 200, &done);
    CTL *l = dlg_ctl(d, ID_RESULTS);
    int sel = l->sel;
    list_clear(l);
    for (int i = 0; i < n; i++) {
        LITEM *it = list_add(l, r[i].name, r[i].where, r[i].icon, 0);
        if (it) {
            scopy(it->text2, r[i].where, sizeof it->text2);
            if (r[i].icon < 0)
                it->hicon = icon_for_path(r[i].path, 16);
            /* the full path rides in text2's tail: keep it separately */
        }
    }
    l->sel = sel < n ? sel : -1;
    xfree(d->data);
    d->data = r;               /* keeps the paths for opening */
    char st[80];
    wsprintfA(st, done ? "%d file(s) found" : "Searching... %d file(s) found so far", n);
    dlg_set_text(d, ID_STATUS, st);
    dlg_ctl(d, ID_STOP)->disabled = done;
    dlg_invalidate(d);
}

static LRESULT find_msg(DLG *d, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled)
{
    if (msg == WM_SH_SEARCHDONE) {
        *handled = TRUE;
        if ((int)wp == find_gen)
            find_results(d);
    }
    return 0;
}

static void find_cmd(DLG *d, int id, int code)
{
    if (id == ID_RESULTS && code == LN_DBLCLK) {
        CTL *l = dlg_ctl(d, ID_RESULTS);
        SRESULT *r = d->data;
        if (r && l->sel >= 0 && l->sel < l->n)
            shell_open_path(r[l->sel].path, NULL, d->hwnd);
        return;
    }
    if (code != BN_CLICK)
        return;
    if (id == ID_FINDNOW) {
        char q[128], root[MAX_PATH];
        scopy(q, dlg_ctl(d, ID_NAMED)->text, sizeof q);
        scopy(root, dlg_ctl(d, ID_LOOKIN)->text, sizeof root);
        str_trim(q);
        str_trim(root);
        if (!q[0])
            return;
        find_gen = search_start(q, TRUE, root, d->hwnd);
        slog("find: '%s' in %s", q, root);
        find_results(d);
    } else if (id == ID_STOP) {
        search_cancel();
        dlg_set_text(d, ID_STATUS, "Search stopped");
        dlg_ctl(d, ID_STOP)->disabled = TRUE;
    } else if (id == ID_NEW) {
        search_cancel();
        dlg_set_text(d, ID_NAMED, "");
        list_clear(dlg_ctl(d, ID_RESULTS));
        dlg_set_text(d, ID_STATUS, "");
        dlg_focus(d, ID_NAMED);
    } else if (id == IDCANCEL) {
        search_cancel();
        dlg_end(d, IDCANCEL);
    }
}

static void find_destroy(DLG *d)
{
    xfree(d->data);
    d->data = NULL;
    find_dlg = NULL;
}

void find_dialog(void)
{
    if (find_dlg) {
        SetForegroundWindow(find_dlg->hwnd);
        return;
    }
    DLG *d = dlg_create("Find: All Files", 440, 330, NULL, IC_FIND);
    if (!d)
        return;
    find_dlg = d;
    d->on_cmd = find_cmd;
    d->on_msg = find_msg;
    d->on_destroy = find_destroy;
    dlg_add(d, C_LABEL, 12, 16, 60, 16, "Named:", 0);
    dlg_add(d, C_EDIT, 76, 12, 250, 22, "", ID_NAMED);
    d->focus = d->nctl - 1;
    dlg_add(d, C_LABEL, 12, 46, 60, 16, "Look in:", 0);
    dlg_add(d, C_EDIT, 76, 42, 250, 22, "C:\\", ID_LOOKIN);
    dlg_add(d, C_BUTTON, 346, 11, 84, 23, "Find Now", ID_FINDNOW)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 346, 39, 84, 23, "Stop", ID_STOP)->disabled = TRUE;
    dlg_add(d, C_BUTTON, 346, 67, 84, 23, "New Search", ID_NEW);
    CTL *l = dlg_add(d, C_LIST, 10, 100, 420, 196, "", ID_RESULTS);
    l->columns = 190;
    dlg_add(d, C_LABEL, 12, 304, 300, 16, "", ID_STATUS);
    dlg_add(d, C_BUTTON, 346, 300, 84, 23, "Close", IDCANCEL);
    dlg_show(d);
}

/* ------------------------------------------------------------------ Help */
void help_dialog(void)
{
    DLG *d = dlg_create("Infinity 95 Help", 400, 370, NULL, IC_HELP);
    if (!d)
        return;
    dlg_add(d, C_ICON, 14, 14, 32, 32, "", 0)->icon = IC_INFINITY;
    dlg_add(d, C_LABEL, 60, 14, 320, 20, "Welcome to Infinity 95", 0);
    dlg_add(d, C_LABEL, 60, 40, 326, 290,
            "Start button (or Ctrl+Esc, or the logo key): opens the Start menu. Type straight away to search "
            "programs and files; Enter opens the top hit.\n\n"
            "Win+R or Start > Run: open a program, folder or document by name.\n\n"
            "Taskbar: click a button to switch to a program, click it again to minimise; right-click for "
            "Restore, Minimize, Maximize and Close.\n\n"
            "Desktop: drag icons to arrange them; right-click for more. Put Windows 95 programs and games into "
            "the winapps folder and they appear in Start > Programs > Games.\n\n"
            "Ctrl+Alt+Del: Close Program, for ending a program that has stopped responding.\n\n"
            "Start > Settings > Skins: change the colours, wallpaper, cursors and helper character.", 0);
    dlg_add(d, C_BUTTON, 316, 338, 75, 23, "OK", IDOK)->is_default = TRUE;
    d->focus = d->nctl - 1;
    dlg_show(d);
}

/* ------------------------------------------------------------------ Control Panel */
static void cpl_cmd(DLG *d, int id, int code)
{
    if (id == 100 && code == LN_DBLCLK) {
        CTL *l = dlg_ctl(d, 100);
        if (l->sel < 0)
            return;
        int what = (int)l->items[l->sel].data;
        switch (what) {
        case 1:
            shell_post(SHCMD_SKINS, NULL);
            break;
        case 2:
            properties_dialog("", "My Computer", 1);
            break;
        case 3:
            shell_open_path(DEVMGR_EXE, NULL, d->hwnd);
            break;
        case 4:
            shell_open_path(REGEDIT_EXE, NULL, d->hwnd);
            break;
        case 5:
            shell_open_path(LOGVIEW_EXE, NULL, d->hwnd);
            break;
        }
        return;
    }
    if (code == BN_CLICK && (id == IDOK || id == IDCANCEL))
        dlg_end(d, id);
}

void control_panel(void)
{
    if (file_exists(CONTROL_EXE)) {
        shell_open_path(CONTROL_EXE, NULL, NULL);
        return;
    }
    DLG *d = dlg_create("Control Panel", 300, 230, NULL, IC_CONTROL);
    if (!d)
        return;
    d->on_cmd = cpl_cmd;
    CTL *l = dlg_add(d, C_LIST, 10, 10, 280, 176, "", 100);
    l->rowh = 20;
    list_add(l, "Display and Skins", "", IC_SKINS, 1);
    list_add(l, "System", "", IC_COMPUTER, 2);
    list_add(l, "Device Manager", "", IC_DEVMGR, 3);
    list_add(l, "Registry Editor", "", IC_REGEDIT, 4);
    list_add(l, "Log Viewer", "", IC_LOGVIEW, 5);
    l->sel = 0;
    d->focus = 0;
    dlg_add(d, C_LABEL, 10, 196, 200, 30, "Double-click an item to open it.", 0);
    dlg_add(d, C_BUTTON, 215, 198, 75, 23, "Close", IDCANCEL);
    dlg_show(d);
}
