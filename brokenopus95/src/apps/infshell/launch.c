/* Starting things: shortcut files, file associations (the registry's HKCR
 * when ADVAPI32 is there, a built-in table when not), command lines typed
 * into Run, and the launches themselves. CreateProcess runs on a worker
 * thread and reports back with a posted message, so a slow or broken
 * program can never freeze the shell; a launch that has not reported after
 * a while is written off with a message instead of being waited for. */
#include "shell.h"

/* ------------------------------------------------------------------ shortcuts */
BOOL is_program_ext(const char *e)
{
    return str_ieq(e, ".EXE") || str_ieq(e, ".COM") || str_ieq(e, ".BAT") || str_ieq(e, ".PIF");
}

BOOL is_shortcut_ext(const char *e) { return str_ieq(e, ".LNK") || str_ieq(e, ".INF95LNK"); }

int builtin_icon_by_name(const char *n)
{
    static const struct { const char *name; int id; } t[] = {
        { "computer", IC_COMPUTER }, { "prompt", IC_PROMPT }, { "jotter", IC_JOTTER }, { "doodle", IC_DOODLE },
        { "basic", IC_BASIC }, { "files", IC_FILES }, { "folder", IC_FOLDER }, { "bin", IC_BIN }, { "app", IC_APP },
        { "dos", IC_DOS }, { "web", IC_WEB }, { "text", IC_TEXT }, { "image", IC_IMAGE }, { "winapps", IC_WINAPPS },
        { "settings", IC_SETTINGS }, { "control", IC_CONTROL }, { "skins", IC_SKINS }, { "devmgr", IC_DEVMGR },
        { "regedit", IC_REGEDIT }, { "logview", IC_LOGVIEW }, { "calc", IC_CALC }, { "help", IC_HELP },
        { "find", IC_FIND }, { "run", IC_RUN }, { "shutdown", IC_SHUTDOWN }, { "games", IC_GAMES },
        { "tools", IC_TOOLS }, { "programs", IC_PROGRAMS }, { "documents", IC_DOCUMENTS },
        { "infinity", IC_INFINITY }, { "drive", IC_DRIVE }, { "network", IC_NETWORK },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (str_ieq(n, t[i].name))
            return t[i].id;
    return IC_APP;
}

/* the binary .LNK format, just enough to find the target and its arguments */
static BOOL lnk_binary(const u8 *d, int len, SHORTCUT *s)
{
    if (len < 0x4C)
        return FALSE;
    DWORD flags = *(const DWORD *)(d + 0x14);
    int pos = 0x4C;
    if (flags & 1) {
        if (pos + 2 > len)
            return FALSE;
        pos += 2 + *(const WORD *)(d + pos);
    }
    if (flags & 2) {
        if (pos + 28 > len)
            return FALSE;
        DWORD size = *(const DWORD *)(d + pos), lflags = *(const DWORD *)(d + pos + 8);
        DWORD base = *(const DWORD *)(d + pos + 16), suffix = *(const DWORD *)(d + pos + 24);
        if ((lflags & 1) && base && pos + (int)base < len) {
            scopy(s->target, (const char *)d + pos + base, MAX_PATH);
            if (suffix && pos + (int)suffix < len)
                scat(s->target, (const char *)d + pos + suffix, MAX_PATH);
        }
        pos += size;
    }
    BOOL uni = (flags & 0x80) != 0;
    char *fields[5] = { NULL, NULL, s->dir, s->args, s->icon };
    int sizes[5] = { 0, 0, MAX_PATH, sizeof s->args, MAX_PATH };
    char tmp[MAX_PATH];
    for (int i = 0; i < 5; i++) {
        if (!(flags & (4u << i)))
            continue;
        if (pos + 2 > len)
            break;
        int n = *(const WORD *)(d + pos);
        pos += 2;
        int bytes = uni ? n * 2 : n;
        if (pos + bytes > len)
            break;
        int k = 0;
        for (int j = 0; j < n && k < MAX_PATH - 1; j++)
            tmp[k++] = uni ? (char)d[pos + j * 2] : (char)d[pos + j];
        tmp[k] = 0;
        if (i == 1 && !s->target[0]) {
            /* relative path: resolved later against the shortcut's folder */
            scopy(s->target, tmp, MAX_PATH);
        } else if (fields[i])
            scopy(fields[i], tmp, sizes[i]);
        pos += bytes;
    }
    /* "path,index": we only use the path */
    for (char *p = s->icon; *p; p++)
        if (*p == ',')
            *p = 0;
    return s->target[0] != 0;
}

BOOL shortcut_read(const char *path, SHORTCUT *s)
{
    memset(s, 0, sizeof *s);
    path_strip_ext(s->name, path, sizeof s->name);
    int len = 0;
    char *d = read_file(path, 16384, &len);
    if (!d)
        return FALSE;
    BOOL ok = FALSE;
    if (len >= 4 && d[0] == 'L' && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        ok = lnk_binary((u8 *)d, len, s);
        if (ok && !(s->target[1] == ':' || s->target[0] == '\\')) {
            char dir[MAX_PATH];
            path_dir(dir, path);
            path_join(s->target, dir, s->target);
        }
    } else {
        char *p = d;
        while (*p) {
            char *e = p;
            while (*e && *e != '\n')
                e++;
            char save = *e;
            *e = 0;
            char line[1024];
            scopy(line, p, sizeof line);
            str_trim(line);
            char *eq = line;
            while (*eq && *eq != '=')
                eq++;
            if (*eq == '=' && line[0] != ';' && line[0] != '[') {
                *eq = 0;
                char *k = line, *v = eq + 1;
                str_trim(k);
                str_trim(v);
                if (str_ieq(k, "name"))
                    scopy(s->name, v, sizeof s->name);
                else if (str_ieq(k, "target"))
                    scopy(s->target, v, MAX_PATH);
                else if (str_ieq(k, "args") || str_ieq(k, "arguments"))
                    scopy(s->args, v, sizeof s->args);
                else if (str_ieq(k, "dir") || str_ieq(k, "workdir"))
                    scopy(s->dir, v, MAX_PATH);
                else if (str_ieq(k, "icon"))
                    scopy(s->icon, v, MAX_PATH);
            }
            *e = save;
            p = *e ? e + 1 : e;
        }
        ok = s->target[0] != 0;
    }
    xfree(d);
    return ok;
}

BOOL shortcut_write(const char *path, const SHORTCUT *s)
{
    char buf[2048];
    wsprintfA(buf, "[Shortcut]\r\nname=%s\r\ntarget=%s\r\nargs=%s\r\ndir=%s\r\nicon=%s\r\n", s->name, s->target, s->args,
              s->dir, s->icon);
    return write_file(path, buf, lstrlenA(buf));
}

/* ------------------------------------------------------------------ recent documents */
int recent_list(char paths[][MAX_PATH], int max)
{
    int len = 0, n = 0;
    char *d = read_file(RECENT_FILE, 16384, &len);
    if (!d)
        return 0;
    char *p = d;
    while (*p && n < max) {
        char *e = p;
        while (*e && *e != '\n')
            e++;
        char save = *e;
        *e = 0;
        scopy(paths[n], p, MAX_PATH);
        str_trim(paths[n]);
        if (paths[n][0])
            n++;
        *e = save;
        p = *e ? e + 1 : e;
    }
    xfree(d);
    return n;
}

void recent_add(const char *path)
{
    static char list[16][MAX_PATH];
    int n = recent_list(list, 15);
    char *out = xalloc(17 * (MAX_PATH + 2));
    if (!out)
        return;
    lstrcpyA(out, path);
    lstrcatA(out, "\r\n");
    for (int i = 0; i < n; i++)
        if (!str_ieq(list[i], path)) {
            lstrcatA(out, list[i]);
            lstrcatA(out, "\r\n");
        }
    write_file(RECENT_FILE, out, lstrlenA(out));
    xfree(out);
}

void recent_clear(void) { DeleteFileA(RECENT_FILE); }

/* ------------------------------------------------------------------ associations */
static const struct { const char *ext; const char *cmd; } builtin_assoc[] = {
    { ".TXT", "\"" JOTTER_EXE "\" \"%1\"" }, { ".LOG", "\"" JOTTER_EXE "\" \"%1\"" },
    { ".INI", "\"" JOTTER_EXE "\" \"%1\"" }, { ".CFG", "\"" JOTTER_EXE "\" \"%1\"" },
    { ".ME", "\"" JOTTER_EXE "\" \"%1\"" }, { ".NFO", "\"" JOTTER_EXE "\" \"%1\"" },
    { ".DIZ", "\"" JOTTER_EXE "\" \"%1\"" }, { ".BMP", "\"" DOODLE_EXE "\" \"%1\"" },
    { ".BAS", "\"" QBASIC_EXE "\" /RUN \"%1\"" }, { ".HTM", "\"" WEB_EXE "\" \"%1\"" },
    { ".HTML", "\"" WEB_EXE "\" \"%1\"" },
};

static void subst_arg(char *out, int n, const char *tmpl, const char *path)
{
    out[0] = 0;
    BOOL done = FALSE;
    for (const char *p = tmpl; *p;) {
        if (p[0] == '%' && (p[1] == '1' || p[1] == 'L' || p[1] == 'l')) {
            /* registry commands often leave %1 unquoted: quote paths with spaces */
            BOOL quoted = p > tmpl && p[-1] == '"', space = FALSE;
            for (const char *q = path; *q; q++)
                if (*q == ' ')
                    space = TRUE;
            if (space && !quoted)
                scat(out, "\"", n);
            scat(out, path, n);
            if (space && !quoted)
                scat(out, "\"", n);
            done = TRUE;
            p += 2;
        } else if (p[0] == '%' && p[1] == '*') {
            p += 2;
        } else {
            char c[2] = { *p++, 0 };
            scat(out, c, n);
        }
    }
    if (!done) {
        scat(out, " \"", n);
        scat(out, path, n);
        scat(out, "\"", n);
    }
}

BOOL assoc_command(const char *path, char *cmd, int n)
{
    const char *ext = path_ext(path);
    if (!*ext)
        return FALSE;
    char prog[128], key[300], tmpl[600];
    tmpl[0] = 0;
    if (reg_get(HKEY_CLASSES_ROOT, ext, "", prog, sizeof prog)) {
        wsprintfA(key, "%s\\shell\\open\\command", prog);
        reg_get(HKEY_CLASSES_ROOT, key, "", tmpl, sizeof tmpl);
    }
    if (!tmpl[0]) {
        wsprintfA(key, "%s\\shell\\open\\command", ext);
        reg_get(HKEY_CLASSES_ROOT, key, "", tmpl, sizeof tmpl);
    }
    if (!tmpl[0])
        for (unsigned i = 0; i < sizeof builtin_assoc / sizeof builtin_assoc[0]; i++)
            if (str_ieq(ext, builtin_assoc[i].ext))
                scopy(tmpl, builtin_assoc[i].cmd, sizeof tmpl);
    if (!tmpl[0])
        return FALSE;
    subst_arg(cmd, n, tmpl, path);
    return TRUE;
}

/* ------------------------------------------------------------------ launching */
typedef struct {
    int id;
    char cmdline[1200];
    char dir[MAX_PATH];
    char name[160];
    HWND owner;
    BOOL ok;
    DWORD err;
} LAUNCH;

#define MAXPEND 16
static struct {
    int id;
    DWORD start;
    char name[160];
    BOOL written_off;
} pend[MAXPEND];
static int next_id = 1;
static CRITICAL_SECTION pend_lock;
static BOOL pend_init;

static DWORD WINAPI launch_thread(LPVOID p)
{
    LAUNCH *l = p;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    memset(&pi, 0, sizeof pi);
    l->ok = CreateProcessA(NULL, l->cmdline, NULL, NULL, FALSE, 0, NULL, l->dir[0] ? l->dir : NULL, &si, &pi);
    l->err = l->ok ? 0 : GetLastError();
    if (l->ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    PostMessageA(g_main, WM_SH_LAUNCHED, 0, (LPARAM)l);
    return 0;
}

static BOOL launch(const char *cmdline, const char *dir, const char *name, HWND owner)
{
    if (!pend_init) {
        InitializeCriticalSection(&pend_lock);
        pend_init = TRUE;
    }
    LAUNCH *l = xalloc(sizeof *l);
    if (!l)
        return FALSE;
    scopy(l->cmdline, cmdline, sizeof l->cmdline);
    scopy(l->dir, dir, MAX_PATH);
    scopy(l->name, name, sizeof l->name);
    l->owner = owner;
    EnterCriticalSection(&pend_lock);
    l->id = next_id++;
    for (int i = 0; i < MAXPEND; i++)
        if (!pend[i].id) {
            pend[i].id = l->id;
            pend[i].start = GetTickCount();
            pend[i].written_off = FALSE;
            scopy(pend[i].name, name, sizeof pend[i].name);
            break;
        }
    LeaveCriticalSection(&pend_lock);
    slog("launch: %s (dir %s)", cmdline, dir && dir[0] ? dir : "-");
    HANDLE t = CreateThread(NULL, 0, launch_thread, l, 0, NULL);
    if (!t) {
        slog("launch: cannot create a thread");
        xfree(l);
        return FALSE;
    }
    CloseHandle(t);
    return TRUE;
}

void launch_result(HWND owner, LPARAM lp)
{
    LAUNCH *l = (LAUNCH *)lp;
    BOOL written_off = FALSE;
    EnterCriticalSection(&pend_lock);
    for (int i = 0; i < MAXPEND; i++)
        if (pend[i].id == l->id) {
            written_off = pend[i].written_off;
            pend[i].id = 0;
        }
    LeaveCriticalSection(&pend_lock);
    if (l->ok) {
        slog("launch: started %s", l->name);
    } else {
        char msg[700];
        slog("launch: %s failed, error %u", l->name, l->err);
        if (l->err == ERROR_FILE_NOT_FOUND || l->err == ERROR_PATH_NOT_FOUND)
            wsprintfA(msg, "Cannot find the file '%s' (or one of its components). Make sure the path and filename are "
                           "correct and that all required libraries are available.", l->name);
        else if (l->err == ERROR_BAD_EXE_FORMAT)
            wsprintfA(msg, "'%s' is not a valid program for Infinity 95.", l->name);
        else if (l->err == ERROR_MOD_NOT_FOUND || l->err == ERROR_DLL_NOT_FOUND)
            wsprintfA(msg, "Cannot start '%s'. A required .DLL file was not found.", l->name);
        else if (l->err == ERROR_NOT_ENOUGH_MEMORY || l->err == ERROR_OUTOFMEMORY)
            wsprintfA(msg, "There is not enough memory to start '%s'. Quit one or more programs, and then try again.",
                      l->name);
        else
            wsprintfA(msg, "Cannot start '%s' (error %u).", l->name, l->err);
        if (!written_off || l->err)
            msgbox(IsWindow(l->owner) ? l->owner : NULL, msg, path_file(l->name), MB_OK | MB_ICONERROR);
        character_event("That program did not start. The error message says why.");
    }
    xfree(l);
}

/* launches that never reported: tell the user once, keep the shell going */
void launch_poll(void)
{
    if (!pend_init)
        return;
    char name[160];
    name[0] = 0;
    EnterCriticalSection(&pend_lock);
    for (int i = 0; i < MAXPEND; i++)
        if (pend[i].id && !pend[i].written_off && GetTickCount() - pend[i].start > 15000) {
            pend[i].written_off = TRUE;
            scopy(name, pend[i].name, sizeof name);
            break;
        }
    LeaveCriticalSection(&pend_lock);
    if (name[0]) {
        char msg[400];
        slog("launch: %s has not started after 15 s", name);
        wsprintfA(msg, "'%s' is taking a long time to start. It may have stopped responding.", name);
        msgbox(NULL, msg, "Infinity 95", MB_OK | MB_ICONWARNING);
    }
}

static void not_found(HWND owner, const char *what)
{
    char msg[600];
    wsprintfA(msg, "Cannot find the file '%s' (or one of its components). Make sure the path and filename are correct "
                   "and that all required libraries are available.", what);
    msgbox(owner, msg, path_file(what), MB_OK | MB_ICONERROR);
}

/* the program part of a command line (quoted or not) */
static void first_token(const char *cmd, char *out, int n)
{
    const char *p = cmd;
    while (*p == ' ')
        p++;
    int k = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && k < n - 1)
            out[k++] = *p++;
    } else
        while (*p && *p != ' ' && k < n - 1)
            out[k++] = *p++;
    out[k] = 0;
}

static BOOL start_program(const char *exe, const char *args, const char *dir, HWND owner)
{
    char cmd[1200], d[MAX_PATH];
    wsprintfA(cmd, "\"%s\"", exe);
    if (args && args[0]) {
        scat(cmd, " ", sizeof cmd);
        scat(cmd, args, sizeof cmd);
    }
    if (dir && dir[0])
        scopy(d, dir, MAX_PATH);
    else
        path_dir(d, exe);
    return launch(cmd, d, exe, owner);
}

void open_folder_path(const char *path)
{
    if (file_exists(FILES_EXE)) {
        char a[MAX_PATH + 4];
        wsprintfA(a, "\"%s\"", path);
        start_program(FILES_EXE, a, NULL, NULL);
    } else
        folder_open(path, NULL, str_ieq(path, WINAPPS_DIR) ? 1 : 0);
}

static BOOL open_path_depth(const char *path, const char *args, const char *dir, HWND owner, int depth)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) {
        not_found(owner, path);
        return FALSE;
    }
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        if (str_ieq(path, WINAPPS_DIR) || str_ieq(path, DELETED_DIR))
            folder_open(path, NULL, str_ieq(path, WINAPPS_DIR) ? 1 : 0);
        else
            open_folder_path(path);
        return TRUE;
    }
    const char *ext = path_ext(path);
    if (is_shortcut_ext(ext)) {
        SHORTCUT s;
        if (depth > 2 || !shortcut_read(path, &s)) {
            msgbox(owner, "This shortcut is damaged and cannot be opened.", path_file(path), MB_OK | MB_ICONERROR);
            return FALSE;
        }
        char full[1200];
        full[0] = 0;
        if (s.args[0])
            scopy(full, s.args, sizeof full);
        if (args && args[0]) {
            if (full[0])
                scat(full, " ", sizeof full);
            scat(full, args, sizeof full);
        }
        return open_path_depth(s.target, full, s.dir, owner, depth + 1);
    }
    if (is_program_ext(ext))
        return start_program(path, args, dir, owner);
    char cmd[1200], exe[MAX_PATH];
    if (!assoc_command(path, cmd, sizeof cmd)) {
        char msg[500];
        wsprintfA(msg, "There is no program associated with '%s'. Open it from inside the program you want to use, "
                       "or run that program and pass the file to it.", path_file(path));
        msgbox(owner, msg, "Open", MB_OK | MB_ICONINFORMATION);
        return FALSE;
    }
    first_token(cmd, exe, MAX_PATH);
    if (!file_exists(exe)) {
        not_found(owner, exe);
        return FALSE;
    }
    recent_add(path);
    char d[MAX_PATH];
    path_dir(d, path);
    return launch(cmd, d, exe, owner);
}

BOOL shell_open_path(const char *path, const char *args, HWND owner)
{
    slog("open: %s %s", path, args ? args : "");
    return open_path_depth(path, args, NULL, owner, 0);
}

/* ------------------------------------------------------------------ the Run command line */
static BOOL try_ext(char *p)
{
    static const char *exts[] = { ".EXE", ".COM", ".BAT", ".LNK", ".PIF" };
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES)
        return TRUE;
    if (*path_ext(p))
        return FALSE;
    int n = lstrlenA(p);
    for (int i = 0; i < 5; i++) {
        lstrcpyA(p + n, exts[i]);
        if (file_exists(p))
            return TRUE;
    }
    p[n] = 0;
    return FALSE;
}

static BOOL resolve_name(const char *name, char *out)
{
    char t[MAX_PATH];
    if (!name[0] || lstrlenA(name) >= MAX_PATH - 8)
        return FALSE;
    BOOL has_path = FALSE;
    for (const char *p = name; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            has_path = TRUE;
    if (has_path) {
        char *fp;
        if (!GetFullPathNameA(name, MAX_PATH, t, &fp))
            scopy(t, name, MAX_PATH);
        int n = lstrlenA(t);
        if (n == 2 && t[1] == ':')
            lstrcatA(t, "\\");
        if (try_ext(t)) {
            scopy(out, t, MAX_PATH);
            return TRUE;
        }
        return FALSE;
    }
    /* bare names: the system folders, the desktop, then PATH */
    static const char *dirs[] = { SHELL_ROOT, SHELL_ROOT "\\SYSTEM", DESKTOP_DIR, WINAPPS_DIR };
    for (int i = 0; i < 4; i++) {
        path_join(t, dirs[i], name);
        if (try_ext(t) && (i != 3 || !dir_exists(t))) {
            scopy(out, t, MAX_PATH);
            return TRUE;
        }
    }
    char env[1024];
    DWORD n = GetEnvironmentVariableA("PATH", env, sizeof env);
    if (n && n < sizeof env) {
        char *p = env;
        while (*p) {
            char *e = p;
            while (*e && *e != ';')
                e++;
            char save = *e;
            *e = 0;
            if (*p) {
                path_join(t, p, name);
                if (try_ext(t) && file_exists(t)) {
                    scopy(out, t, MAX_PATH);
                    return TRUE;
                }
            }
            *e = save;
            p = *e ? e + 1 : e;
        }
    }
    return FALSE;
}

/* Work out what a typed command line names. Touches only the file system
 * (no windows), so the Run dialog can call it on a worker thread and give up
 * on it if a drive does not answer. Returns RUN_NOTFOUND with err filled,
 * RUN_PATH with the path and its arguments, or RUN_URL. */
int run_resolve(const char *cmdin, char *path, char *args, int argsn, char *err, int errn)
{
    char cmd[1024];
    scopy(cmd, cmdin, sizeof cmd);
    str_trim(cmd);
    err[0] = 0;
    path[0] = 0;
    args[0] = 0;
    if (!cmd[0])
        return RUN_NOTFOUND;
    slog("run: %s", cmd);
    if (str_istarts(cmd, "http://") || str_istarts(cmd, "https://") || str_istarts(cmd, "www.")) {
        if (!file_exists(WEB_EXE)) {
            wsprintfA(err, "Cannot find the file '%s' (or one of its components). Make sure the path and filename "
                           "are correct and that all required libraries are available.", WEB_EXE);
            return RUN_NOTFOUND;
        }
        scopy(path, WEB_EXE, MAX_PATH);
        scopy(args, cmd, argsn);
        return RUN_URL;
    }
    char file[MAX_PATH];
    const char *rest = "";
    BOOL found = FALSE;
    if (cmd[0] == '"') {
        const char *p = cmd + 1;
        int k = 0;
        while (*p && *p != '"' && k < MAX_PATH - 1)
            file[k++] = *p++;
        file[k] = 0;
        if (*p == '"')
            p++;
        while (*p == ' ')
            p++;
        rest = p;
        found = resolve_name(file, path);
    } else {
        /* an unquoted path may contain spaces: try the longest prefix that names something */
        int ends[64], ne = 0, n = lstrlenA(cmd);
        for (int i = 1; i <= n && ne < 64; i++)
            if (i == n || cmd[i] == ' ')
                ends[ne++] = i;
        for (int k = ne - 1; k >= 0 && !found; k--) {
            if (ends[k] >= MAX_PATH)
                continue;
            memcpy(file, cmd, ends[k]);
            file[ends[k]] = 0;
            str_trim(file);
            if (resolve_name(file, path)) {
                found = TRUE;
                rest = cmd + ends[k];
                while (*rest == ' ')
                    rest++;
            }
        }
        if (!found)
            first_token(cmd, file, MAX_PATH);
    }
    if (!found) {
        char shown[120];
        scopy(shown, file, sizeof shown);
        wsprintfA(err, "Cannot find the file '%s' (or one of its components). Make sure the path and filename are "
                       "correct and that all required libraries are available.", shown);
        slog("run: not found: %s", file);
        return RUN_NOTFOUND;
    }
    scopy(args, rest, argsn);
    return RUN_PATH;
}

BOOL shell_start_url(const char *url, HWND owner) { return start_program(WEB_EXE, url, NULL, owner); }

BOOL shell_run_command(const char *cmdin, HWND owner, char *err, int errn)
{
    char path[MAX_PATH], args[1024];
    int r = run_resolve(cmdin, path, args, sizeof args, err, errn);
    if (r == RUN_NOTFOUND)
        return FALSE;
    if (r == RUN_URL)
        return start_program(path, args, NULL, owner);
    return shell_open_path(path, args, owner);
}
