/* Command lines: variable expansion, pipes, redirection, internal command
 * dispatch and starting programs. */
#include "prompt.h"

struct icmd {
    const char *name;
    int (*fn)(char *args);
};

static const struct icmd icmds[] = {
    { "DIR", cmd_dir },       { "CD", cmd_cd },          { "CHDIR", cmd_cd },       { "MD", cmd_md },
    { "MKDIR", cmd_md },      { "RD", cmd_rd },          { "RMDIR", cmd_rd },       { "DEL", cmd_del },
    { "ERASE", cmd_del },     { "COPY", cmd_copy },      { "MOVE", cmd_move },      { "REN", cmd_ren },
    { "RENAME", cmd_ren },    { "TYPE", cmd_type },      { "CLS", cmd_cls },        { "ECHO", cmd_echo },
    { "SET", cmd_set },       { "PATH", cmd_path },      { "PROMPT", cmd_prompt },  { "VER", cmd_ver },
    { "VOL", cmd_vol },       { "DATE", cmd_date },      { "TIME", cmd_time },      { "EXIT", cmd_exit },
    { "START", cmd_start },   { "CALL", cmd_call },      { "GOTO", cmd_goto },      { "IF", cmd_if },
    { "FOR", cmd_for },       { "SHIFT", cmd_shift },    { "PAUSE", cmd_pause },    { "REM", cmd_rem },
    { "TITLE", cmd_title },   { "COLOR", cmd_color },    { "HELP", cmd_help },      { "LOADHIGH", cmd_lh },
    { "LH", cmd_lh },         { "BREAK", cmd_break },    { "VERIFY", cmd_verify },  { "TRUENAME", cmd_truename },
    { NULL, NULL },
};

/* the name of an internal command ends at a space or one of these, so
 * "cd..", "cd\", "dir/w" and "echo." work as they do in COMMAND.COM */
static int cmd_delim(char c) { return !c || c == ' ' || c == '\t' || c_strchr("./\\,;=+:[(\"", c); }

static const struct icmd *match_internal(const char *s, const char **args)
{
    for (int i = 0; icmds[i].name; i++) {
        int n = (int)strlen(icmds[i].name);
        if (!c_strnicmp(s, icmds[i].name, n) && cmd_delim(s[n]) && s[n] != ':') {
            *args = s + n;
            return &icmds[i];
        }
    }
    return NULL;
}

int is_internal(const char *cmd)
{
    const char *a;
    const char *s = c_skipws(cmd);
    if (c_isalpha(s[0]) && s[1] == ':' && !*c_skipws(s + 2))
        return 1;
    return match_internal(s, &a) != NULL;
}

/* ------------------------------------------------------------------ words */
char *next_word(const char *s, char *word, int n)
{
    int k = 0, q = 0;
    s = c_skipws(s);
    while (*s && (q || (*s != ' ' && *s != '\t'))) {
        if (*s == '"') {
            q = !q;
            s++;
            continue;
        }
        if (k < n - 1)
            word[k++] = *s;
        s++;
    }
    word[k] = 0;
    return (char *)s;
}

int split_args(const char *s, char **argv, int max, char *store, int storesz)
{
    int argc = 0, k = 0;
    for (;;) {
        s = c_skipws(s);
        if (!*s || argc >= max)
            break;
        argv[argc++] = store + k;
        int q = 0, first = 1;
        while (*s && (q || (*s != ' ' && *s != '\t' && *s != ',' && *s != ';'))) {
            if (*s == '"') {
                q = !q;
                s++;
                continue;
            }
            /* "/W/P" is two switches */
            if (!q && *s == '/' && !first && store[k - 1] != 0 && argv[argc - 1][0] == '/') {
                if (k < storesz - 1)
                    store[k++] = 0;
                if (argc >= max)
                    break;
                argv[argc++] = store + k;
            }
            if (k < storesz - 2)
                store[k++] = *s;
            s++;
            first = 0;
        }
        store[k++] = 0;
        if (*s == ',' || *s == ';')
            s++;
    }
    return argc;
}

/* ------------------------------------------------------------------ paths */
void full_path(const char *in, char *out)
{
    char tmp[MAX_PATH];
    char src[MAX_PATH];
    c_strlcpy(src, in, sizeof src);
    /* "D:foo" is relative to the current directory of D: */
    char cur[MAX_PATH];
    GetCurrentDirectoryA(sizeof cur, cur);
    if (c_isalpha(src[0]) && src[1] == ':' && src[2] != '\\' && src[2] != '/' &&
        c_toupper(src[0]) != c_toupper(cur[0])) {
        path_join(tmp, sizeof tmp, g_dcwd[c_toupper(src[0]) - 'A'], src + 2);
        c_strlcpy(src, tmp, sizeof src);
    }
    if (!GetFullPathNameA(src, MAX_PATH, out, NULL))
        c_strlcpy(out, src, MAX_PATH);
    /* no trailing backslash except on a root, and the case the disk uses */
    int l = (int)strlen(out);
    while (l > 3 && (out[l - 1] == '\\' || out[l - 1] == '/'))
        out[--l] = 0;
    if (l >= 2 && out[1] == ':')
        out[0] = (char)c_toupper(out[0]);
    if (l > 3) {
        char lng[MAX_PATH];
        DWORD r = GetLongPathNameA(out, lng, sizeof lng);
        if (r && r < MAX_PATH && !c_stricmp(lng, out))
            c_strcpy(out, lng);
    }
}

/* ------------------------------------------------------------------ expansion */
static int dynamic_var(const char *name, char *val, int n)
{
    if (!c_stricmp(name, "CD")) {
        GetCurrentDirectoryA(n, val);
        return 1;
    }
    if (!c_stricmp(name, "ERRORLEVEL")) {
        rtl_snprintf(val, n, "%d", g_errorlevel);
        return 1;
    }
    if (!c_stricmp(name, "RANDOM")) {
        rtl_snprintf(val, n, "%u", (GetTickCount() * 1103515245u + 12345u) >> 17 & 0x7FFF);
        return 1;
    }
    if (!c_stricmp(name, "DATE") || !c_stricmp(name, "TIME")) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        if (c_toupper(name[0]) == 'D')
            rtl_snprintf(val, n, "%02d-%02d-%04d", st.wMonth, st.wDay, st.wYear);
        else
            rtl_snprintf(val, n, "%2d:%02d:%02d.%02d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds / 10);
        return 1;
    }
    return 0;
}

static void emit(char *o, int *k, int max, const char *s)
{
    while (*s && *k < max - 1)
        o[(*k)++] = *s++;
}

/* %0-%9, %*, %% (batch files) and %NAME% */
static void expand_vars(const char *in, char *o, int max, struct batch *b)
{
    int k = 0;
    for (const char *p = in; *p && k < max - 1;) {
        if (*p != '%') {
            o[k++] = *p++;
            continue;
        }
        if (b && p[1] == '%') {
            o[k++] = '%';
            p += 2;
            continue;
        }
        if (b && c_isdigit(p[1])) {
            int i = b->shift + (p[1] - '0');
            if (i < b->nargs)
                emit(o, &k, max, b->args[i]);
            p += 2;
            continue;
        }
        if (b && p[1] == '*') {
            for (int i = b->shift + 1; i < b->nargs; i++) {
                if (i > b->shift + 1)
                    emit(o, &k, max, " ");
                emit(o, &k, max, b->args[i]);
            }
            p += 2;
            continue;
        }
        const char *e = c_strchr(p + 1, '%');
        if (e && e > p + 1 && e - p - 1 < 128) {
            char name[128], val[1024];
            int l = (int)(e - p - 1);
            memcpy(name, p + 1, l);
            name[l] = 0;
            DWORD vl = GetEnvironmentVariableA(name, val, sizeof val);
            if ((vl && vl < sizeof val) || dynamic_var(name, val, sizeof val)) {
                if (!vl)
                    vl = (DWORD)strlen(val);
                emit(o, &k, max, val);
                p = e + 1;
                continue;
            }
            if (b) {
                p = e + 1;      /* an undefined variable is empty in a batch file */
                continue;
            }
        }
        o[k++] = *p++;
    }
    o[k] = 0;
}

/* ------------------------------------------------------------------ redirection */
struct redir {
    char in[MAX_PATH], outp[MAX_PATH], err[MAX_PATH];
    int out_app, err_app;
    int err_to_out, out_to_err;
};

static int parse_redir(const char *in, char *cmd, int max, struct redir *r)
{
    memset(r, 0, sizeof *r);
    int k = 0, q = 0;
    for (const char *p = in; *p;) {
        char c = *p;
        if (c == '"')
            q = !q;
        int fd = -1;
        if (!q) {
            if (c == '<')
                fd = 0;
            else if (c == '>')
                fd = 1;
            else if ((c == '1' || c == '2') && p[1] == '>' && (p == in || p[-1] == ' ' || p[-1] == '\t'))
                fd = c - '0', p++;
        }
        if (fd < 0) {
            if (k < max - 1)
                cmd[k++] = c;
            p++;
            continue;
        }
        p++;
        int app = 0;
        if (fd && *p == '>') {
            app = 1;
            p++;
        }
        p = c_skipws(p);
        if (fd && *p == '&' && (p[1] == '1' || p[1] == '2')) {
            if (fd == 2 && p[1] == '1')
                r->err_to_out = 1;
            if (fd == 1 && p[1] == '2')
                r->out_to_err = 1;
            p += 2;
            continue;
        }
        char name[MAX_PATH];
        int n = 0, nq = 0;
        while (*p && (nq || (*p != ' ' && *p != '\t' && *p != '<' && *p != '>' && *p != '|'))) {
            if (*p == '"')
                nq = !nq;
            else if (n < MAX_PATH - 1)
                name[n++] = *p;
            p++;
        }
        name[n] = 0;
        if (!n)
            return -1;
        if (fd == 0)
            c_strlcpy(r->in, name, MAX_PATH);
        else if (fd == 1) {
            c_strlcpy(r->outp, name, MAX_PATH);
            r->out_app = app;
        } else {
            c_strlcpy(r->err, name, MAX_PATH);
            r->err_app = app;
        }
    }
    cmd[k] = 0;
    return 0;
}

static HANDLE open_redir(const char *name, int mode)
{
    if (!c_stricmp(name, "CON"))
        return CreateFileA(mode ? "CONOUT$" : "CONIN$", mode ? GENERIC_WRITE : GENERIC_READ, 0, NULL,
                           OPEN_EXISTING, 0, NULL);
    HANDLE h;
    if (mode == 0)
        h = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    else
        h = CreateFileA(name, GENERIC_WRITE, FILE_SHARE_READ, NULL, mode == 2 ? OPEN_ALWAYS : CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    if (mode == 2)
        SetFilePointer(h, 0, NULL, FILE_END);
    return h;
}

/* open what the redirections name; the handles opened go into opened[] */
static int apply_redir(struct redir *r, HANDLE *in, HANDLE *outh, HANDLE *err, HANDLE opened[3])
{
    opened[0] = opened[1] = opened[2] = NULL;
    if (r->in[0]) {
        HANDLE h = open_redir(r->in, 0);
        if (!h) {
            errf("File not found - %s\r\n", r->in);
            return -1;
        }
        *in = opened[0] = h;
    }
    if (r->outp[0]) {
        HANDLE h = open_redir(r->outp, r->out_app ? 2 : 1);
        if (!h) {
            errf("File creation error - %s\r\n", r->outp);
            return -1;
        }
        *outh = opened[1] = h;
    }
    if (r->err[0]) {
        HANDLE h = open_redir(r->err, r->err_app ? 2 : 1);
        if (!h) {
            errf("File creation error - %s\r\n", r->err);
            return -1;
        }
        *err = opened[2] = h;
    }
    if (r->err_to_out)
        *err = *outh;
    if (r->out_to_err)
        *outh = *err;
    return 0;
}

static void close_opened(HANDLE opened[3])
{
    for (int i = 0; i < 3; i++)
        if (opened[i])
            CloseHandle(opened[i]);
}

static void set_std(HANDLE in, HANDLE o, HANDLE e)
{
    g_in = in;
    g_out = o;
    g_err = e;
    SetStdHandle(STD_INPUT_HANDLE, in);
    SetStdHandle(STD_OUTPUT_HANDLE, o);
    SetStdHandle(STD_ERROR_HANDLE, e);
}

/* ------------------------------------------------------------------ programs */
int find_program(const char *name, char *full)
{
    char exts[256];
    if (!GetEnvironmentVariableA("PATHEXT", exts, sizeof exts) || !exts[0])
        c_strcpy(exts, ".COM;.EXE;.BAT");
    const char *b = base_name(name);
    int has_ext = c_strchr(b, '.') != NULL;
    int has_path = b != name;
    char dirs[32][MAX_PATH];
    int nd = 0;
    if (has_path) {
        char d[MAX_PATH];
        c_strlcpy(d, name, (int)(b - name) + 1);
        full_path(d[0] ? d : ".", dirs[nd++]);
    } else {
        GetCurrentDirectoryA(MAX_PATH, dirs[nd++]);
        char path[2048];
        if (GetEnvironmentVariableA("PATH", path, sizeof path)) {
            const char *p = path;
            while (*p && nd < 32) {
                int k = 0;
                while (*p && *p != ';' && k < MAX_PATH - 1)
                    dirs[nd][k++] = *p++;
                dirs[nd][k] = 0;
                c_rtrim(dirs[nd]);
                if (k)
                    nd++;
                if (*p == ';')
                    p++;
            }
        }
    }
    for (int i = 0; i < nd; i++) {
        char cand[MAX_PATH];
        if (has_ext) {
            path_join(cand, sizeof cand, dirs[i], b);
            if (file_exists(cand)) {
                full_path(cand, full);
                const char *x = c_strrchr(b, '.');
                /* only programs and batch files can be run */
                const char *e = exts;
                while (*e) {
                    char one[16];
                    int k = 0;
                    while (*e && *e != ';' && k < 15)
                        one[k++] = *e++;
                    one[k] = 0;
                    if (*e == ';')
                        e++;
                    if (k && !c_stricmp(one, x))
                        return 1;
                }
                return 2;
            }
            continue;
        }
        const char *e = exts;
        while (*e) {
            char one[16];
            int k = 0;
            while (*e && *e != ';' && k < 15)
                one[k++] = *e++;
            one[k] = 0;
            if (*e == ';')
                e++;
            if (!k)
                continue;
            char nm[MAX_PATH];
            rtl_snprintf(nm, sizeof nm, "%s%s", b, one);
            path_join(cand, sizeof cand, dirs[i], nm);
            if (file_exists(cand)) {
                full_path(cand, full);
                return 1;
            }
        }
    }
    return 0;
}

/* 'B' batch, 'C' Win32 console, 'G' Win32 GUI, 'W' Win16, 'D' DOS */
static int exe_kind(const char *path)
{
    int l = (int)strlen(path);
    if (l > 4 && !c_stricmp(path + l - 4, ".BAT"))
        return 'B';
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 'D';
    u8 hdr[64];
    DWORD got = 0;
    int kind = 'D';
    if (ReadFile(h, hdr, sizeof hdr, &got, NULL) && got >= 64 && hdr[0] == 'M' && hdr[1] == 'Z') {
        u32 lfa = *(u32 *)(hdr + 0x3C);
        u8 nt[96];
        if (lfa && SetFilePointer(h, lfa, NULL, FILE_BEGIN) == lfa && ReadFile(h, nt, sizeof nt, &got, NULL) &&
            got >= 2) {
            if (got >= 94 && nt[0] == 'P' && nt[1] == 'E' && !nt[2] && !nt[3])
                kind = *(u16 *)(nt + 24 + 68) == IMAGE_SUBSYSTEM_WINDOWS_CUI ? 'C' : 'G';
            else if (nt[0] == 'N' && nt[1] == 'E')
                kind = 'W';
        }
    }
    CloseHandle(h);
    return kind;
}

static HANDLE spawn(const char *full, const char *cmdline, HANDLE in, HANDLE o, HANDLE e, DWORD flags, DWORD *err)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = o;
    si.hStdError = e;
    char cl[LINE_MAX_P];
    c_strlcpy(cl, cmdline, sizeof cl);
    if (!CreateProcessA(full, cl, NULL, NULL, TRUE, flags, GetEnvironmentStringsA(), NULL, &si, &pi)) {
        if (err)
            *err = GetLastError();
        return NULL;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void make_cmdline(char *cl, int n, const char *typed, const char *args)
{
    if (c_strchr(typed, ' '))
        rtl_snprintf(cl, n, "\"%s\"%s%s", typed, args[0] ? " " : "", args);
    else
        rtl_snprintf(cl, n, "%s%s%s", typed, args[0] ? " " : "", args);
}

/* wait: 1 wait, 0 do not, -1 decide by the kind of program */
int run_program(const char *full, const char *typed, const char *args, int wait, int newcon)
{
    int kind = exe_kind(full);
    if (wait < 0)
        wait = kind == 'C' || kind == 'D';
    char cl[LINE_MAX_P];
    make_cmdline(cl, sizeof cl, typed, args);
    DWORD err = 0;
    HANDLE hp = spawn(full, cl, g_in, g_out, g_err, newcon ? CREATE_NEW_CONSOLE : 0, &err);
    if (!hp) {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            errf("Bad command or file name\r\n");
        else
            errf("Cannot run %s (error %u)\r\n", full, err);
        g_errorlevel = 9009;
        return 1;
    }
    if (wait) {
        WaitForSingleObject(hp, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(hp, &code);
        g_errorlevel = (int)code;
    } else {
        g_errorlevel = 0;
    }
    CloseHandle(hp);
    return 0;
}

/* ------------------------------------------------------------------ one command */
int exec_command(char *cmd)
{
    char *s = c_skipws(cmd);
    c_rtrim(s);
    if (!*s || *s == ':')
        return 0;
    if (c_isalpha(s[0]) && s[1] == ':' && !*c_skipws(s + 2))
        return cmd_drive(s[0]);
    const char *a;
    const struct icmd *ic = match_internal(s, &a);
    if (ic) {
        if (ic->fn != cmd_echo)
            a = c_skipws(a);
        char *arg = xstrdup(a);
        int r = ic->fn(arg);
        xfree(arg);
        return r;
    }
    char word[MAX_PATH];
    const char *rest = next_word(s, word, sizeof word);
    /* "xcopy/s": the switch is not part of the name */
    char *sl = word[0] ? c_strchr(word + 1, '/') : NULL;
    char args[LINE_MAX_P];
    if (sl) {
        rtl_snprintf(args, sizeof args, "%s%s", sl, rest);
        *sl = 0;
    } else {
        c_strlcpy(args, c_skipws(rest), sizeof args);
    }
    char full[MAX_PATH];
    int f = find_program(word, full);
    if (f != 1) {
        errf("Bad command or file name\r\n");
        g_errorlevel = 9009;
        return 1;
    }
    if (exe_kind(full) == 'B')
        return batch_start(full, c_skipws(args), 0);
    return run_program(full, word, c_skipws(args), -1, 0);
}

static int run_segment(char *seg)
{
    struct redir r;
    char cmd[LINE_MAX_P];
    if (parse_redir(seg, cmd, sizeof cmd, &r) < 0) {
        errf("Syntax error\r\n");
        return 1;
    }
    HANDLE oin = g_in, oout = g_out, oerr = g_err;
    HANDLE in = g_in, o = g_out, e = g_err, opened[3];
    if (apply_redir(&r, &in, &o, &e, opened) < 0) {
        close_opened(opened);
        g_errorlevel = 1;
        return 1;
    }
    int redirected = opened[0] || opened[1] || opened[2] || r.err_to_out || r.out_to_err;
    if (redirected)
        set_std(in, o, e);
    int ret = exec_command(cmd);
    if (redirected) {
        set_std(oin, oout, oerr);
        close_opened(opened);
    }
    return ret;
}

/* every stage of a pipeline is its own process; internal commands and
 * batch files run in a child PROMPT /C */
static int run_pipeline(char **segs, int n)
{
    HANDLE procs[16];
    int np = 0, last_proc = -1;
    HANDLE prev = NULL;
    for (int i = 0; i < n; i++) {
        HANDLE rd = NULL, wr = NULL;
        if (i < n - 1 && !CreatePipe(&rd, &wr, NULL, 0)) {
            errf("Cannot create a pipe\r\n");
            break;
        }
        HANDLE in = prev ? prev : g_in, o = wr ? wr : g_out, e = g_err, opened[3];
        struct redir r;
        char cmd[LINE_MAX_P];
        HANDLE hp = NULL;
        if (parse_redir(segs[i], cmd, sizeof cmd, &r) < 0) {
            errf("Syntax error\r\n");
        } else if (apply_redir(&r, &in, &o, &e, opened) == 0) {
            char *s = c_skipws(cmd);
            c_rtrim(s);
            char word[MAX_PATH], full[MAX_PATH], args[LINE_MAX_P], cl[LINE_MAX_P];
            const char *rest = next_word(s, word, sizeof word);
            int f = is_internal(s) ? 0 : find_program(word, full);
            if (!*s) {
                errf("Syntax error\r\n");
            } else if (is_internal(s) || (f == 1 && exe_kind(full) == 'B')) {
                rtl_snprintf(cl, sizeof cl, "PROMPT.EXE /C %s", s);
                hp = spawn(g_exe, cl, in, o, e, 0, NULL);
            } else if (f == 1) {
                c_strlcpy(args, c_skipws(rest), sizeof args);
                make_cmdline(cl, sizeof cl, word, args);
                hp = spawn(full, cl, in, o, e, 0, NULL);
                if (!hp)
                    errf("Bad command or file name\r\n");
            } else {
                errf("Bad command or file name\r\n");
                g_errorlevel = 9009;
            }
        }
        close_opened(opened);
        if (hp) {
            procs[np] = hp;
            if (i == n - 1)
                last_proc = np;
            np++;
        }
        if (wr)
            CloseHandle(wr);
        if (prev)
            CloseHandle(prev);
        prev = rd;
    }
    if (prev)
        CloseHandle(prev);
    if (np)
        WaitForMultipleObjects(np, procs, TRUE, INFINITE);
    for (int i = 0; i < np; i++) {
        if (i == last_proc) {
            DWORD code = 0;
            GetExitCodeProcess(procs[i], &code);
            g_errorlevel = (int)code;
        }
        CloseHandle(procs[i]);
    }
    return 0;
}

int run_line(char *line)
{
    char *s = c_skipws(line);
    /* REM and labels are never parsed for pipes or redirection */
    const char *a;
    const struct icmd *ic = match_internal(s, &a);
    if ((ic && ic->fn == cmd_rem) || *s == ':')
        return 0;
    char *segs[16];
    int n = 0, q = 0;
    segs[n++] = s;
    for (char *p = s; *p; p++) {
        if (*p == '"')
            q = !q;
        else if (*p == '|' && !q && n < 16) {
            *p = 0;
            segs[n++] = p + 1;
        }
    }
    if (n == 1)
        return run_segment(s);
    for (int i = 0; i < n; i++)
        if (!*c_skipws(segs[i])) {
            errf("Syntax error\r\n");
            return 1;
        }
    return run_pipeline(segs, n);
}

int process_line(const char *raw, int from_batch)
{
    char exp[LINE_MAX_P];
    expand_vars(raw, exp, sizeof exp, from_batch ? g_batch : NULL);
    char *s = c_skipws(exp);
    int quiet = 0;
    while (*s == '@') {
        quiet = 1;
        s = c_skipws(s + 1);
    }
    c_rtrim(s);
    if (*s == ':')
        return 0;
    if (from_batch && g_echo && !quiet && *s) {
        out_nl();
        print_prompt();
        out(s);
        out_nl();
    }
    if (!*s)
        return 0;
    log_command(s);
    return run_line(s);
}
