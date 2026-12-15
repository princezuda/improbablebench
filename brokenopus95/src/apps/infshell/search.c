/* The search behind the Start menu's search bar and Find: one worker
 * thread. Programs come from the catalogue (built-in programs, the Start
 * menu folders, the desktop, winapps); files come from a breadth-first walk
 * of the disks with a budget of entries and time, abandoned the moment a
 * newer query arrives. Results are shared under a lock and announced with a
 * posted message, so the menu keeps up with typing. */
#include "shell.h"

#define MAXRES 200
#define FILE_BUDGET 40000
#define TIME_BUDGET 5000

static CRITICAL_SECTION cs;
static HANDLE wake;
static volatile LONG gen;
static char q[128];
static BOOL q_files_only;
static char q_root[MAX_PATH];
static HWND q_notify;
static SRESULT *res;
static int nres, res_gen;
static BOOL res_done;

/* ------------------------------------------------------------------ the catalogue */
int winapps_list(char (*paths)[MAX_PATH], int max)
{
    /* breadth first, three levels, programs and shortcuts only */
    char(*dirs)[MAX_PATH] = xalloc(64 * MAX_PATH);
    int depth[64];
    DENTRY *e = xalloc(256 * sizeof(DENTRY));
    int nd = 0, n = 0;
    if (!dirs || !e) {
        xfree(dirs);
        xfree(e);
        return 0;
    }
    scopy(dirs[nd], WINAPPS_DIR, MAX_PATH);
    depth[nd++] = 0;
    for (int d = 0; d < nd && n < max; d++) {
        int k = dir_list(dirs[d], e, 256, TRUE);
        for (int i = 0; i < k && n < max; i++) {
            char full[MAX_PATH];
            path_join(full, dirs[d], e[i].name);
            if (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
                if (depth[d] < 2 && nd < 64) {
                    scopy(dirs[nd], full, MAX_PATH);
                    depth[nd++] = depth[d] + 1;
                }
                continue;
            }
            const char *ext = path_ext(e[i].name);
            if (is_program_ext(ext) || is_shortcut_ext(ext))
                scopy(paths[n++], full, MAX_PATH);
        }
    }
    xfree(dirs);
    xfree(e);
    return n;
}

static void walk_programs(const char *dir, const char *where, int depth, catalog_fn fn, void *ctx, int *budget)
{
    DENTRY *e = xalloc(128 * sizeof(DENTRY));
    if (!e)
        return;
    int n = dir_list(dir, e, 128, TRUE);
    for (int i = 0; i < n && *budget > 0; i++, (*budget)--) {
        char full[MAX_PATH], w[160];
        path_join(full, dir, e[i].name);
        if (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 3) {
                scopy(w, where, sizeof w);
                scat(w, "\\", sizeof w);
                scat(w, e[i].name, sizeof w);
                walk_programs(full, w, depth + 1, fn, ctx, budget);
            }
            continue;
        }
        char name[128];
        item_display_name(full, name, sizeof name);
        fn(name, full, "", -1, where, ctx);
    }
    xfree(e);
}

void catalog_walk(catalog_fn fn, void *ctx)
{
    static const struct { const char *name, *path; int icon; const char *where; } builtin[] = {
        { "Jotter", JOTTER_EXE, IC_JOTTER, "Accessories" },
        { "Doodle", DOODLE_EXE, IC_DOODLE, "Accessories" },
        { "Infinity BASIC", QBASIC_EXE, IC_BASIC, "Accessories" },
        { "∞ Prompt", PROMPT_EXE, IC_PROMPT, "Accessories" },
        { "Calculator", CALC_EXE, IC_CALC, "Accessories" },
        { "Infinity Files", FILES_EXE, IC_FILES, "Programs" },
        { "My Computer", "shell:mycomputer", IC_COMPUTER, "Desktop" },
        { "Device Manager", DEVMGR_EXE, IC_DEVMGR, "System Tools" },
        { "Registry Editor", REGEDIT_EXE, IC_REGEDIT, "System Tools" },
        { "Log Viewer", LOGVIEW_EXE, IC_LOGVIEW, "System Tools" },
        { "Web browser", WEB_EXE, IC_WEB, "Programs" },
        { "Run...", "shell:run", IC_RUN, "Start menu" },
        { "Shut Down...", "shell:shutdown", IC_SHUTDOWN, "Start menu" },
        { "Skins", "shell:skins", IC_SKINS, "Settings" },
        { "Control Panel", "shell:control", IC_CONTROL, "Settings" },
        { "Find Files or Folders", "shell:find", IC_FIND, "Start menu" },
        { "Help", "shell:help", IC_HELP, "Start menu" },
        { "Close Program (task list)", "shell:closeprog", IC_APP, "Ctrl+Alt+Del" },
        { "Deleted Items", "shell:deleted", IC_BIN, "Desktop" },
        { "winapps", WINAPPS_DIR, IC_WINAPPS, "Desktop" },
    };
    for (unsigned i = 0; i < sizeof builtin / sizeof builtin[0]; i++) {
        if (str_ieq(builtin[i].path, CALC_EXE) && !file_exists(CALC_EXE))
            continue;
        fn(builtin[i].name, builtin[i].path, "", builtin[i].icon, builtin[i].where, ctx);
    }
    int budget = 400;
    walk_programs(PROGRAMS_DIR, "Programs", 0, fn, ctx, &budget);
    DENTRY *e = xalloc(128 * sizeof(DENTRY));
    if (e) {
        int n = dir_list(DESKTOP_DIR, e, 128, TRUE);
        for (int i = 0; i < n; i++) {
            char full[MAX_PATH], name[128];
            path_join(full, DESKTOP_DIR, e[i].name);
            if (str_ieq(full, WINAPPS_DIR))
                continue;
            item_display_name(full, name, sizeof name);
            fn(name, full, "", -1, "Desktop", ctx);
        }
        xfree(e);
    }
    char(*list)[MAX_PATH] = xalloc(150 * MAX_PATH);
    if (list) {
        int n = winapps_list(list, 150);
        for (int i = 0; i < n; i++) {
            char name[128];
            item_display_name(list[i], name, sizeof name);
            fn(name, list[i], "", -1, "winapps", ctx);
        }
        xfree(list);
    }
}

/* ------------------------------------------------------------------ matching */
static int score(const char *name, const char *query)
{
    int i = str_ifind(name, query);
    if (i < 0)
        return 0;
    if (i == 0)
        return 300;
    char p = name[i - 1];
    if (p == ' ' || p == '\\' || p == '-' || p == '_' || p == '.' || (u8)p == 0x9E)
        return 200;
    return 100;
}

static BOOL stale(int mygen) { return gen != mygen; }

static void add_result(int mygen, const char *name, const char *path, const char *args, int icon, const char *where,
                       int sc, BOOL sorted)
{
    EnterCriticalSection(&cs);
    char key[MAX_PATH];
    scopy(key, path, MAX_PATH);
    if (is_shortcut_ext(path_ext(path))) {
        SHORTCUT s;
        if (shortcut_read(path, &s) && s.target[0])
            scopy(key, s.target, MAX_PATH);
    }
    if (res_gen == mygen && nres < MAXRES) {
        for (int i = 0; i < nres; i++)
            if (str_ieq(res[i].key, key) || str_ieq(res[i].path, path)) {
                LeaveCriticalSection(&cs);
                return;
            }
        int at = nres;
        if (sorted)
            while (at > 0 && res[at - 1].score < sc)
                at--;
        memmove(&res[at + 1], &res[at], (nres - at) * sizeof(SRESULT));
        SRESULT *r = &res[at];
        scopy(r->name, name, sizeof r->name);
        scopy(r->path, path, MAX_PATH);
        scopy(r->args, args, sizeof r->args);
        scopy(r->where, where, sizeof r->where);
        scopy(r->key, key, MAX_PATH);
        r->icon = icon;
        r->score = sc;
        nres++;
    }
    LeaveCriticalSection(&cs);
}

typedef struct {
    int gen;
    const char *q;
} CATCTX;

static void catalog_match(const char *name, const char *path, const char *args, int icon, const char *where,
                          void *p)
{
    CATCTX *c = p;
    if (stale(c->gen))
        return;
    int s = score(name, c->q);
    if (!s) {
        char fn[MAX_PATH];
        path_strip_ext(fn, path, sizeof fn);
        if (!str_istarts(path, "shell:") && score(fn, c->q))
            s = 50;
    }
    if (s)
        add_result(c->gen, name, path, args, icon, where, s + 1000, TRUE);
}

static void notify(HWND h, int mygen)
{
    if (h)
        PostMessageA(h, WM_SH_SEARCHDONE, mygen, 0);
}

static void file_walk(int mygen, const char *query, const char *root, HWND h)
{
    int cap = 1500, head = 0, tail = 0;
    char **queue = xalloc(cap * sizeof(char *));
    if (!queue)
        return;
    DWORD start = GetTickCount(), last_note = start;
    int visited = 0, found_before = 0;
    if (root && root[0])
        queue[tail++] = xstrdup(root);
    else {
        queue[tail++] = xstrdup("C:\\");
        if (GetDriveTypeA("D:\\") > DRIVE_NO_ROOT_DIR)
            queue[tail++] = xstrdup("D:\\");
    }
    while (head < tail && !stale(mygen)) {
        char *dir = queue[head];
        queue[head++] = NULL;
        char pat[MAX_PATH];
        path_join(pat, dir, "*");
        WIN32_FIND_DATAA fd;
        HANDLE fh = FindFirstFileA(pat, &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do {
                if (stale(mygen))
                    break;
                if (++visited > FILE_BUDGET || GetTickCount() - start > TIME_BUDGET)
                    break;
                if (fd.cFileName[0] == '.' && (!fd.cFileName[1] || (fd.cFileName[1] == '.' && !fd.cFileName[2])))
                    continue;
                char full[MAX_PATH];
                path_join(full, dir, fd.cFileName);
                BOOL isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                int s = score(fd.cFileName, query);
                if (s) {
                    char where[96];
                    scopy(where, dir, sizeof where);
                    add_result(mygen, fd.cFileName, full, "", isdir ? IC_FOLDER : -1, where, s, FALSE);
                }
                if (isdir && tail < cap)
                    queue[tail++] = xstrdup(full);
            } while (FindNextFileA(fh, &fd));
            FindClose(fh);
        }
        xfree(dir);
        if (visited > FILE_BUDGET || GetTickCount() - start > TIME_BUDGET) {
            slog("search: budget reached after %d entries, %u ms", visited, GetTickCount() - start);
            break;
        }
        if (GetTickCount() - last_note > 200 && nres != found_before) {
            found_before = nres;
            last_note = GetTickCount();
            notify(h, mygen);
        }
        EnterCriticalSection(&cs);
        BOOL full = nres >= MAXRES;
        LeaveCriticalSection(&cs);
        if (full)
            break;
    }
    for (int i = head; i < tail; i++)
        xfree(queue[i]);
    xfree(queue);
}

static DWORD WINAPI worker(LPVOID p)
{
    for (;;) {
        WaitForSingleObject(wake, INFINITE);
        char query[128], root[MAX_PATH];
        EnterCriticalSection(&cs);
        int mygen = gen;
        scopy(query, q, sizeof query);
        scopy(root, q_root, sizeof root);
        BOOL files_only = q_files_only;
        HWND h = q_notify;
        LeaveCriticalSection(&cs);
        if (!query[0])
            continue;
        DWORD t0 = GetTickCount();
        if (!files_only) {
            CATCTX c = { mygen, query };
            catalog_walk(catalog_match, &c);
            if (!stale(mygen))
                notify(h, mygen);
        }
        if (!stale(mygen))
            file_walk(mygen, query, root, h);
        EnterCriticalSection(&cs);
        if (res_gen == mygen)
            res_done = TRUE;
        int n = nres;
        LeaveCriticalSection(&cs);
        if (!stale(mygen)) {
            slog("search '%s': %d results in %u ms", query, n, GetTickCount() - t0);
            notify(h, mygen);
        }
    }
    return 0;
}

int search_start(const char *query, BOOL files_only, const char *root, HWND h)
{
    EnterCriticalSection(&cs);
    int g = ++gen;
    scopy(q, query, sizeof q);
    q_files_only = files_only;
    scopy(q_root, root ? root : "", MAX_PATH);
    q_notify = h;
    nres = 0;
    res_gen = g;
    res_done = FALSE;
    LeaveCriticalSection(&cs);
    SetEvent(wake);
    return g;
}

void search_cancel(void)
{
    EnterCriticalSection(&cs);
    gen++;
    LeaveCriticalSection(&cs);
}

int search_results(int g, SRESULT *out, int max, BOOL *done)
{
    EnterCriticalSection(&cs);
    int n = 0;
    if (g == res_gen) {
        n = nres < max ? nres : max;
        memcpy(out, res, n * sizeof(SRESULT));
        *done = res_done;
    } else
        *done = FALSE;
    LeaveCriticalSection(&cs);
    return n;
}

void search_init(void)
{
    InitializeCriticalSection(&cs);
    wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    res = xalloc(MAXRES * sizeof(SRESULT) + sizeof(SRESULT));
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (t) {
        SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(t);
    }
}
