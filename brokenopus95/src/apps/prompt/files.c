/* File commands: DIR, COPY, MOVE, REN, DEL, MD, RD, TYPE, VOL, TRUENAME. */
#include "prompt.h"

/* ------------------------------------------------------------------ shared */
struct dent {
    char name[MAX_PATH];
    char sname[14];
    DWORD attr;
    u64 size;
    FILETIME wt;
};

static void short_of(const WIN32_FIND_DATAA *fd, char *out)
{
    const char *s = fd->cAlternateFileName[0] ? fd->cAlternateFileName : fd->cFileName;
    c_strlcpy(out, s, 14);
    c_strupr(out);
}

static int name_matches(const char *pat, const WIN32_FIND_DATAA *fd)
{
    if (wild_match(pat, fd->cFileName))
        return 1;
    return fd->cAlternateFileName[0] && wild_match(pat, fd->cAlternateFileName);
}

/* split "dir\pattern" (already a full path) */
static void split_dir(const char *full, char *dir, char *pat)
{
    c_strlcpy(dir, full, MAX_PATH);
    char *b = (char *)base_name(dir);
    c_strlcpy(pat, b, MAX_PATH);
    if (b > dir + 3 || (b == dir + 3 && dir[2] != '\\'))
        b[-1] = 0;      /* drop the separator, keep "C:\" */
    else
        *b = 0;
    if (!pat[0])
        c_strcpy(pat, "*.*");
}

/* resolve a file argument to directory + pattern: a directory means all of it */
static void resolve_spec(const char *arg, char *dir, char *pat)
{
    char full[MAX_PATH];
    full_path(arg[0] ? arg : ".", full);
    if (!has_wild(full) && is_dir(full)) {
        c_strlcpy(dir, full, MAX_PATH);
        c_strcpy(pat, "*.*");
        return;
    }
    split_dir(full, dir, pat);
    if (!c_strcmp(pat, "*"))
        c_strcpy(pat, "*.*");
}

/* files (not directories) matching dir\pat, in disk order */
static int list_files(const char *dir, const char *pat, struct dent **out, int want_dirs)
{
    char spec[MAX_PATH];
    path_join(spec, sizeof spec, dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    int n = 0, cap = 32;
    struct dent *v = xalloc(cap * sizeof *v);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!c_strcmp(fd.cFileName, ".") || !c_strcmp(fd.cFileName, ".."))
                continue;
            int d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (d != want_dirs && want_dirs != 2)
                continue;
            if (!name_matches(pat, &fd))
                continue;
            if (n == cap) {
                cap *= 2;
                v = xrealloc(v, cap * sizeof *v);
            }
            c_strlcpy(v[n].name, fd.cFileName, MAX_PATH);
            short_of(&fd, v[n].sname);
            v[n].attr = fd.dwFileAttributes;
            v[n].size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            v[n].wt = fd.ftLastWriteTime;
            n++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    *out = v;
    return n;
}

static int same_path(const char *a, const char *b)
{
    char x[MAX_PATH], y[MAX_PATH];
    full_path(a, x);
    full_path(b, y);
    if (!c_stricmp(x, y))
        return 1;
    char sx[MAX_PATH], sy[MAX_PATH];
    if (GetShortPathNameA(x, sx, sizeof sx) && GetShortPathNameA(y, sy, sizeof sy))
        return !c_stricmp(sx, sy);
    return 0;
}

/* DOS wildcard renaming: "*.BAK" applied to "FOO.TXT" gives "FOO.BAK" */
static void map_wild(const char *pat, const char *src, char *out)
{
    char pn[MAX_PATH], pe[MAX_PATH], sn[MAX_PATH], se[MAX_PATH];
    const char *d = c_strrchr(pat, '.');
    c_strlcpy(pn, pat, d ? (int)(d - pat) + 1 : MAX_PATH);
    c_strlcpy(pe, d ? d + 1 : "", MAX_PATH);
    int pat_dot = d != NULL;
    d = c_strrchr(src, '.');
    c_strlcpy(sn, src, d ? (int)(d - src) + 1 : MAX_PATH);
    c_strlcpy(se, d ? d + 1 : "", MAX_PATH);
    char on[MAX_PATH], oe[MAX_PATH];
    for (int part = 0; part < 2; part++) {
        const char *p = part ? pe : pn, *s = part ? se : sn;
        char *o = part ? oe : on;
        int k = 0, si = 0, sl = (int)strlen(s);
        for (; *p && k < MAX_PATH - 1; p++) {
            if (*p == '*') {
                while (si < sl && k < MAX_PATH - 1)
                    o[k++] = s[si++];
            } else if (*p == '?') {
                if (si < sl)
                    o[k++] = s[si];
                si++;
            } else {
                o[k++] = *p;
                si++;
            }
        }
        o[k] = 0;
    }
    if (oe[0] || (pat_dot && pe[0]))
        rtl_snprintf(out, MAX_PATH, "%s.%s", on, oe);
    else
        c_strlcpy(out, on, MAX_PATH);
}

static int prompt_overwrite(void)
{
    char v[64];
    if (GetEnvironmentVariableA("COPYCMD", v, sizeof v)) {
        if (c_strstr(v, "/-Y", 1))
            return 1;
        if (c_strstr(v, "/Y", 1))
            return 0;
    }
    return g_batch == NULL;     /* batch files do not ask, as in Windows 95 */
}

/* ------------------------------------------------------------------ DIR */
struct dopt {
    int wide, bare, pause, sub, lower;
    DWORD want, deny;
    char order[16];
    int lines, rows;
    u64 files, bytes, dirs;         /* totals for /S */
    int listed_dirs;
};

static int dir_line(struct dopt *o)
{
    if (!o->pause)
        return 0;
    if (++o->lines >= o->rows - 1) {
        o->lines = 0;
        pause_key();
    }
    return g_break;
}

static void dirout(struct dopt *o, const char *s)
{
    out(s);
    dir_line(o);
}

static struct dopt *cmp_opt;
static int ext_cmp(const struct dent *a, const struct dent *b)
{
    const char *x = c_strrchr(a->name, '.'), *y = c_strrchr(b->name, '.');
    return c_stricmp(x ? x : "", y ? y : "");
}

static int ftcmp(const FILETIME *a, const FILETIME *b)
{
    u64 x = ((u64)a->dwHighDateTime << 32) | a->dwLowDateTime;
    u64 y = ((u64)b->dwHighDateTime << 32) | b->dwLowDateTime;
    return x < y ? -1 : x > y ? 1 : 0;
}

static int dent_cmp(const struct dent *a, const struct dent *b)
{
    int rev = 0;
    for (const char *p = cmp_opt->order; *p; p++) {
        if (*p == '-') {
            rev = 1;
            continue;
        }
        int c = 0;
        switch (c_toupper((u8)*p)) {
        case 'N': c = c_stricmp(a->name, b->name); break;
        case 'E': c = ext_cmp(a, b); break;
        case 'S': c = a->size < b->size ? -1 : a->size > b->size ? 1 : 0; break;
        case 'D': c = ftcmp(&a->wt, &b->wt); break;
        case 'G': c = ((b->attr & FILE_ATTRIBUTE_DIRECTORY) != 0) - ((a->attr & FILE_ATTRIBUTE_DIRECTORY) != 0); break;
        default: break;
        }
        if (rev)
            c = -c;
        rev = 0;
        if (c)
            return c;
    }
    return 0;
}

static void sort_dents(struct dent *v, int n, struct dopt *o)
{
    if (!o->order[0])
        return;
    cmp_opt = o;
    /* insertion sort through an index keeps it simple and stable */
    struct dent tmp;
    for (int i = 1; i < n; i++) {
        memcpy(&tmp, &v[i], sizeof tmp);
        int j = i - 1;
        while (j >= 0 && dent_cmp(&v[j], &tmp) > 0) {
            memcpy(&v[j + 1], &v[j], sizeof tmp);
            j--;
        }
        memcpy(&v[j + 1], &tmp, sizeof tmp);
    }
}

static int attr_ok(DWORD a, struct dopt *o)
{
    return (a & o->want) == o->want && !(a & o->deny);
}

static void fmt_datetime(const FILETIME *ft, char *out)
{
    SYSTEMTIME st;
    FileTimeToSystemTime(ft, &st);
    int h = st.wHour % 12;
    if (!h)
        h = 12;
    rtl_snprintf(out, 32, "%02d-%02d-%02d %2d:%02d%c", st.wMonth, st.wDay, st.wYear % 100, h, st.wMinute,
                 st.wHour < 12 ? 'a' : 'p');
}

static void lowercase(char *s, struct dopt *o)
{
    if (o->lower)
        for (; *s; s++)
            *s = (char)c_tolower((u8)*s);
}

/* list one directory; returns the number of entries shown */
static int dir_one(const char *dir, const char *pat, struct dopt *o, int *any_shown)
{
    char spec[MAX_PATH], line[600];
    path_join(spec, sizeof spec, dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    int n = 0, cap = 64;
    struct dent *v = xalloc(cap * sizeof *v);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!attr_ok(fd.dwFileAttributes, o))
                continue;
            int dots = !c_strcmp(fd.cFileName, ".") || !c_strcmp(fd.cFileName, "..");
            if (!dots && !name_matches(pat, &fd))
                continue;
            if (dots && c_strcmp(pat, "*.*") && c_strcmp(pat, "*"))
                continue;
            if (dots && o->bare)
                continue;
            if (n == cap) {
                cap *= 2;
                v = xrealloc(v, cap * sizeof *v);
            }
            c_strlcpy(v[n].name, fd.cFileName, MAX_PATH);
            if (dots)
                c_strcpy(v[n].sname, fd.cFileName);
            else
                short_of(&fd, v[n].sname);
            v[n].attr = fd.dwFileAttributes;
            v[n].size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            v[n].wt = fd.ftLastWriteTime;
            n++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    sort_dents(v, n, o);
    u64 files = 0, bytes = 0, dirs = 0;
    if (n && !o->bare) {
        rtl_snprintf(line, sizeof line, " Directory of %s\r\n", dir);
        if (*any_shown)
            dirout(o, "\r\n");
        dirout(o, line);
        dirout(o, "\r\n");
    }
    if (n)
        *any_shown = 1;
    int col = 0;
    for (int i = 0; i < n && !g_break; i++) {
        struct dent *e = &v[i];
        int isdir = (e->attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isdir)
            dirs++;
        else {
            files++;
            bytes += e->size;
        }
        if (o->bare) {
            char nm[MAX_PATH];
            if (o->sub)
                path_join(nm, sizeof nm, dir, e->name);
            else
                c_strlcpy(nm, e->name, sizeof nm);
            lowercase(nm, o);
            rtl_snprintf(line, sizeof line, "%s\r\n", nm);
            dirout(o, line);
            continue;
        }
        if (o->wide) {
            char nm[20];
            char s[14];
            c_strlcpy(s, e->sname, sizeof s);
            lowercase(s, o);
            if (isdir)
                rtl_snprintf(nm, sizeof nm, "[%s]", s);
            else
                c_strlcpy(nm, s, sizeof nm);
            rtl_snprintf(line, sizeof line, "%-16s", nm);
            out(line);
            if (++col == 5) {
                col = 0;
                dirout(o, "\r\n");
            }
            continue;
        }
        char base[10] = "", ext[4] = "";
        if (!c_strcmp(e->sname, ".") || !c_strcmp(e->sname, "..")) {
            c_strcpy(base, e->sname);
        } else {
            const char *dot = c_strrchr(e->sname, '.');
            c_strlcpy(base, e->sname, dot ? (int)(dot - e->sname) + 1 : 9);
            if (dot)
                c_strlcpy(ext, dot + 1, 4);
        }
        lowercase(base, o);
        lowercase(ext, o);
        char dt[32], size[32];
        fmt_datetime(&e->wt, dt);
        char lname[MAX_PATH];
        c_strlcpy(lname, e->name, sizeof lname);
        lowercase(lname, o);
        if (isdir)
            rtl_snprintf(line, sizeof line, "%-8s %-3s   <DIR>        %s %s\r\n", base, ext, dt, lname);
        else
            rtl_snprintf(line, sizeof line, "%-8s %-3s %14s  %s %s\r\n", base, ext, fmt_commas(e->size, size), dt,
                         lname);
        dirout(o, line);
    }
    if (col)
        dirout(o, "\r\n");
    xfree(v);
    if (n && !o->bare && o->sub) {
        char b[32];
        rtl_snprintf(line, sizeof line, "%10u file(s)%15s bytes\r\n", (u32)files, fmt_commas(bytes, b));
        dirout(o, line);
    }
    o->files += files;
    o->bytes += bytes;
    o->dirs += dirs;
    if (n)
        o->listed_dirs++;
    /* subdirectories */
    if (o->sub && !g_break) {
        struct dent *sd;
        int ns = list_files(dir, "*.*", &sd, 1);
        cmp_opt = o;
        char save[16];
        c_strlcpy(save, o->order, sizeof save);
        c_strcpy(o->order, "N");
        sort_dents(sd, ns, o);
        c_strlcpy(o->order, save, sizeof o->order);
        for (int i = 0; i < ns && !g_break; i++) {
            char sub[MAX_PATH];
            path_join(sub, sizeof sub, dir, sd[i].name);
            dir_one(sub, pat, o, any_shown);
        }
        xfree(sd);
    }
    return n;
}

static u64 free_bytes(const char *dir)
{
    char root[4] = { dir[0], ':', '\\', 0 };
    ULARGE_INTEGER avail, total, fr;
    if (GetDiskFreeSpaceExA(root, &avail, &total, &fr))
        return fr.QuadPart;
    return 0;
}

void print_volume(char drive)
{
    char root[4] = { drive, ':', '\\', 0 };
    char label[64] = "";
    DWORD serial = 0;
    if (!GetVolumeInformationA(root, label, sizeof label, &serial, NULL, NULL, NULL, 0)) {
        errf("Invalid drive specification\r\n");
        return;
    }
    if (label[0])
        outf(" Volume in drive %c is %s\r\n", c_toupper(drive), label);
    else
        outf(" Volume in drive %c has no label\r\n", c_toupper(drive));
    outf(" Volume Serial Number is %04X-%04X\r\n", serial >> 16, serial & 0xFFFF);
}

int cmd_dir(char *a)
{
    if (help_switch(a)) {
        show_help("DIR");
        return 0;
    }
    struct dopt o;
    memset(&o, 0, sizeof o);
    o.deny = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    char env[128];
    char all[LINE_MAX_P];
    all[0] = 0;
    if (GetEnvironmentVariableA("DIRCMD", env, sizeof env)) {
        c_strlcpy(all, env, sizeof all);
        c_strlcat(all, " ", sizeof all);
    }
    c_strlcat(all, a, sizeof all);
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(all, argv, MAX_ARGS, store, sizeof store);
    const char *specs[MAX_ARGS];
    int nspecs = 0;
    for (int i = 0; i < argc; i++) {
        char *s = argv[i];
        if (s[0] != '/') {
            specs[nspecs++] = s;
            continue;
        }
        int neg = s[1] == '-';
        char c = (char)c_toupper((u8)s[neg ? 2 : 1]);
        const char *arg = s + (neg ? 3 : 2);
        if (*arg == ':')
            arg++;
        switch (c) {
        case 'W': o.wide = !neg; break;
        case 'B': o.bare = !neg; break;
        case 'P': o.pause = !neg; break;
        case 'S': o.sub = !neg; break;
        case 'L': o.lower = !neg; break;
        case 'V': break;
        case 'A':
            o.want = o.deny = 0;
            for (int n = 0; arg[0]; arg++) {
                if (*arg == '-') {
                    n = 1;
                    continue;
                }
                DWORD bit = 0;
                switch (c_toupper((u8)*arg)) {
                case 'D': bit = FILE_ATTRIBUTE_DIRECTORY; break;
                case 'H': bit = FILE_ATTRIBUTE_HIDDEN; break;
                case 'S': bit = FILE_ATTRIBUTE_SYSTEM; break;
                case 'R': bit = FILE_ATTRIBUTE_READONLY; break;
                case 'A': bit = FILE_ATTRIBUTE_ARCHIVE; break;
                default:
                    errf("Invalid switch - /A%s\r\n", arg);
                    return 1;
                }
                if (n)
                    o.deny |= bit;
                else
                    o.want |= bit;
                n = 0;
            }
            break;
        case 'O':
            c_strlcpy(o.order, *arg ? arg : "GN", sizeof o.order);
            if (neg)
                c_strcpy(o.order, "");
            break;
        default:
            errf("Invalid switch - %s\r\n", s);
            return 1;
        }
    }
    if (o.pause) {
        CONSOLE_SCREEN_BUFFER_INFO bi;
        if (GetConsoleScreenBufferInfo(g_out, &bi))
            o.rows = bi.srWindow.Bottom - bi.srWindow.Top + 1;
        else
            o.pause = 0;
    }
    if (!nspecs)
        specs[nspecs++] = ".";
    int rc = 0;
    for (int si = 0; si < nspecs && !g_break; si++) {
        char dir[MAX_PATH], pat[MAX_PATH];
        resolve_spec(specs[si], dir, pat);
        if (!is_dir(dir)) {
            errf("Invalid directory\r\n");
            rc = 1;
            continue;
        }
        if (!o.bare && si == 0) {
            print_volume(dir[0]);
            dir_line(&o);
            dir_line(&o);
        }
        u64 f0 = o.files, b0 = o.bytes, d0 = o.dirs;
        int shown = 0;
        o.listed_dirs = 0;
        int n = dir_one(dir, pat, &o, &shown);
        (void)n;
        char line[128], b[32];
        if (!shown) {
            if (!o.bare) {
                rtl_snprintf(line, sizeof line, " Directory of %s\r\n\r\n", dir);
                out(line);
            }
            errf("File not found\r\n");
            rc = 1;
            continue;
        }
        if (o.bare)
            continue;
        if (o.sub) {
            dirout(&o, "\r\n");
            dirout(&o, "     Total files listed:\r\n");
        }
        rtl_snprintf(line, sizeof line, "%10u file(s)%15s bytes\r\n", (u32)(o.files - f0),
                     fmt_commas(o.bytes - b0, b));
        dirout(&o, line);
        rtl_snprintf(line, sizeof line, "%10u dir(s)%16s bytes free\r\n", (u32)(o.dirs - d0),
                     fmt_commas(free_bytes(dir), b));
        dirout(&o, line);
    }
    return rc;
}

/* ------------------------------------------------------------------ copying */
/* append src to an open destination; ascii stops at ^Z */
static int copy_data(const char *src, HANDLE dst, int ascii)
{
    HANDLE h = CreateFileA(src, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    char *buf = xalloc(32768);
    DWORD got, put;
    int ok = 0;
    while (ReadFile(h, buf, 32768, &got, NULL) && got) {
        DWORD n = got;
        int stop = 0;
        if (ascii)
            for (DWORD i = 0; i < got; i++)
                if (buf[i] == 0x1A) {
                    n = i;
                    stop = 1;
                    break;
                }
        if (n && (!WriteFile(dst, buf, n, &put, NULL) || put != n)) {
            ok = -2;
            break;
        }
        if (stop)
            break;
    }
    xfree(buf);
    CloseHandle(h);
    return ok;
}

static int copy_one(const char *src, const char *dst, int ascii)
{
    if (!c_stricmp(base_name(dst), "CON") || !c_stricmp(dst, "CON"))
        return copy_data(src, g_out, ascii);
    if (!ascii)
        return CopyFileA(src, dst, FALSE) ? 0 : -1;
    HANDLE d = CreateFileA(dst, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (d == INVALID_HANDLE_VALUE)
        return -1;
    int r = copy_data(src, d, 1);
    DWORD put;
    char z = 0x1A;
    WriteFile(d, &z, 1, &put, NULL);
    CloseHandle(d);
    return r;
}

/* COPY CON file: type lines until Ctrl+Z */
static int copy_con(const char *dst)
{
    char full[MAX_PATH];
    full_path(dst, full);
    HANDLE d = CreateFileA(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (d == INVALID_HANDLE_VALUE) {
        errf("File creation error\r\n");
        return 1;
    }
    char buf[512];
    DWORD got, put;
    int done = 0;
    while (!done && !g_break && ReadFile(g_in, buf, sizeof buf, &got, NULL) && got) {
        DWORD n = got;
        for (DWORD i = 0; i < got; i++)
            if (buf[i] == 0x1A) {
                n = i;
                done = 1;
                break;
            }
        WriteFile(d, buf, n, &put, NULL);
    }
    CloseHandle(d);
    if (g_break) {
        DeleteFileA(full);
        outf("%9u file(s) copied\r\n", 0);
        return 1;
    }
    outf("%9u file(s) copied\r\n", 1);
    return 0;
}

struct copyargs {
    char *items[MAX_ARGS];
    int plus_before[MAX_ARGS];      /* item was joined to the previous one by '+' */
    int n;
    int ascii, binary, yes, noyes;
};

static void copy_parse(char *a, struct copyargs *c)
{
    memset(c, 0, sizeof *c);
    char *p = a;
    int pending_plus = 0;
    for (;;) {
        p = c_skipws(p);
        if (!*p)
            break;
        if (*p == '+') {
            pending_plus = 1;
            p++;
            continue;
        }
        char tok[MAX_PATH];
        int k = 0, q = 0;
        while (*p && (q || (*p != ' ' && *p != '\t' && *p != '+'))) {
            if (*p == '"')
                q = !q;
            else if (!q && *p == '/' && k) {
                break;      /* "file/B" */
            } else if (k < MAX_PATH - 1)
                tok[k++] = *p;
            p++;
        }
        tok[k] = 0;
        if (tok[0] == '/' || (!k && *p == '/')) {
            if (!k) {
                /* a switch starting here */
                tok[k++] = *p++;
                while (*p && *p != ' ' && *p != '\t' && *p != '/' && *p != '+' && k < MAX_PATH - 1)
                    tok[k++] = *p++;
                tok[k] = 0;
            }
            char s = (char)c_toupper((u8)tok[1]);
            if (s == 'A')
                c->ascii = 1, c->binary = 0;
            else if (s == 'B')
                c->binary = 1, c->ascii = 0;
            else if (s == 'Y')
                c->yes = 1;
            else if (s == '-' && c_toupper((u8)tok[2]) == 'Y')
                c->noyes = 1;
            continue;
        }
        if (!k)
            continue;
        if (c->n < MAX_ARGS) {
            c->plus_before[c->n] = pending_plus;
            c->items[c->n++] = xstrdup(tok);
        }
        pending_plus = 0;
    }
}

int cmd_copy(char *a)
{
    if (help_switch(a)) {
        show_help("COPY");
        return 0;
    }
    struct copyargs c;
    copy_parse(a, &c);
    int rc = 0;
    /* sources: the first item and every item joined by '+'; then the destination */
    int nsrc = 0;
    while (nsrc < c.n && (nsrc == 0 || c.plus_before[nsrc]))
        nsrc++;
    const char *dest = nsrc < c.n ? c.items[nsrc] : NULL;
    if (nsrc + 1 < c.n) {
        errf("Too many parameters - %s\r\n", c.items[nsrc + 1]);
        rc = 1;
        goto done;
    }
    if (!nsrc) {
        errf("Required parameter missing\r\n");
        rc = 1;
        goto done;
    }
    int ask = !c.yes && (c.noyes || prompt_overwrite());
    int all = 0;
    if (nsrc == 1 && !c_stricmp(c.items[0], "CON")) {
        if (!dest) {
            errf("Required parameter missing\r\n");
            rc = 1;
            goto done;
        }
        rc = copy_con(dest);
        goto done;
    }
    int concat = nsrc > 1;
    /* expand the first source to see whether it is one file or many */
    char sdir[MAX_PATH], spat[MAX_PATH];
    resolve_spec(c.items[0], sdir, spat);
    struct dent *files;
    int nf = list_files(sdir, spat, &files, 0);
    char ddir[MAX_PATH] = "", dfull[MAX_PATH] = "";
    int dest_is_dir = 0, dest_wild = 0;
    if (dest) {
        if (!c_stricmp(dest, "CON")) {
            c_strcpy(dfull, "CON");
        } else {
            full_path(dest, dfull);
            int dl = (int)strlen(dest);
            dest_is_dir = is_dir(dfull) || (dl && (dest[dl - 1] == '\\' || dest[dl - 1] == ':'));
            dest_wild = has_wild(dfull);
        }
    } else {
        GetCurrentDirectoryA(sizeof dfull, dfull);
        dest_is_dir = 1;
    }
    if (!concat && nf > 1 && dest && !dest_is_dir && !dest_wild && c_stricmp(dfull, "CON"))
        concat = 1;         /* COPY *.TXT ALL.TXT joins them */
    if (!concat) {
        if (!nf) {
            errf("File not found - %s\r\n", c.items[0]);
            outf("%9u file(s) copied\r\n", 0);
            rc = 1;
            xfree(files);
            goto done;
        }
        int copied = 0, show = has_wild(spat) || nf > 1;
        for (int i = 0; i < nf && !g_break; i++) {
            char src[MAX_PATH], dst[MAX_PATH];
            path_join(src, sizeof src, sdir, files[i].name);
            if (!c_stricmp(dfull, "CON"))
                c_strcpy(dst, "CON");
            else if (dest_is_dir)
                path_join(dst, sizeof dst, dfull, files[i].name);
            else if (dest_wild) {
                char nm[MAX_PATH], dd[MAX_PATH], dp[MAX_PATH];
                split_dir(dfull, dd, dp);
                map_wild(dp, files[i].name, nm);
                path_join(dst, sizeof dst, dd, nm);
            } else
                c_strlcpy(dst, dfull, sizeof dst);
            if (c_stricmp(dst, "CON") && same_path(src, dst)) {
                errf("File cannot be copied onto itself\r\n");
                rc = 1;
                continue;
            }
            if (show)
                outf("%s\r\n", src);
            if (c_stricmp(dst, "CON") && ask && !all && GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) {
                char q[MAX_PATH + 40];
                rtl_snprintf(q, sizeof q, "Overwrite %s (Yes/No/All)? ", dst);
                int k = ask_yn(q, "YNA");
                if (k == 'N')
                    continue;
                if (k == 'A')
                    all = 1;
            }
            if (copy_one(src, dst, c.ascii) < 0) {
                errf("Unable to copy %s\r\n", files[i].name);
                rc = 1;
                continue;
            }
            copied++;
        }
        xfree(files);
        outf("%9u file(s) copied\r\n", copied);
        goto done;
    }
    xfree(files);
    /* concatenation: text mode unless /B was given */
    {
        int ascii = !c.binary;
        char target[MAX_PATH];
        int append_first = 0;
        if (dest && !dest_is_dir)
            c_strlcpy(target, dfull, sizeof target);
        else {
            char f0[MAX_PATH];
            full_path(c.items[0], f0);
            if (dest && dest_is_dir)
                path_join(target, sizeof target, dfull, base_name(f0));
            else {
                c_strlcpy(target, f0, sizeof target);
                append_first = 1;
            }
        }
        if (!append_first && same_path(c.items[0], target))
            append_first = 1;
        char tmpname[MAX_PATH];
        rtl_snprintf(tmpname, sizeof tmpname, "%s.$$$", target);
        HANDLE d;
        if (append_first) {
            d = CreateFileA(target, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (d != INVALID_HANDLE_VALUE) {
                /* text mode: continue at the ^Z, if there is one */
                DWORD sz = GetFileSize(d, NULL);
                SetFilePointer(d, 0, NULL, FILE_END);
                if (ascii && sz) {
                    HANDLE r = CreateFileA(target, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                           OPEN_EXISTING, 0, NULL);
                    char ch;
                    DWORD got;
                    SetFilePointer(r, sz - 1, NULL, FILE_BEGIN);
                    if (ReadFile(r, &ch, 1, &got, NULL) && got && ch == 0x1A)
                        SetFilePointer(d, sz - 1, NULL, FILE_BEGIN);
                    CloseHandle(r);
                }
            }
        } else if (!c_stricmp(target, "CON")) {
            d = g_out;
        } else {
            if (ask && GetFileAttributesA(target) != INVALID_FILE_ATTRIBUTES) {
                char q[MAX_PATH + 40];
                rtl_snprintf(q, sizeof q, "Overwrite %s (Yes/No/All)? ", target);
                if (ask_yn(q, "YNA") == 'N') {
                    outf("%9u file(s) copied\r\n", 0);
                    goto done;
                }
            }
            d = CreateFileA(tmpname, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        }
        if (d == INVALID_HANDLE_VALUE) {
            errf("File creation error - %s\r\n", target);
            rc = 1;
            goto done;
        }
        int nsources = 0;
        for (int i = 0; i < nsrc && !g_break; i++) {
            char dir[MAX_PATH], pat[MAX_PATH];
            resolve_spec(c.items[i], dir, pat);
            struct dent *fl;
            int k = list_files(dir, pat, &fl, 0);
            if (!k)
                errf("File not found - %s\r\n", c.items[i]);
            for (int j = 0; j < k; j++) {
                char src[MAX_PATH];
                path_join(src, sizeof src, dir, fl[j].name);
                if (same_path(src, target)) {
                    if (append_first && i == 0) {
                        outf("%s\r\n", src);
                        nsources++;
                    }
                    continue;
                }
                outf("%s\r\n", src);
                copy_data(src, d, ascii);
                nsources++;
            }
            xfree(fl);
        }
        if (ascii && d != g_out) {
            DWORD put;
            char z = 0x1A;
            WriteFile(d, &z, 1, &put, NULL);
        }
        if (d != g_out)
            CloseHandle(d);
        if (!append_first && c_stricmp(target, "CON")) {
            if (nsources) {
                DeleteFileA(target);
                MoveFileA(tmpname, target);
            } else {
                DeleteFileA(tmpname);
            }
        }
        outf("%9u file(s) copied\r\n", nsources ? 1 : 0);
        if (!nsources)
            rc = 1;
    }
done:
    for (int i = 0; i < c.n; i++)
        xfree(c.items[i]);
    return rc;
}

/* ------------------------------------------------------------------ MOVE, REN */
int cmd_move(char *a)
{
    if (help_switch(a)) {
        show_help("MOVE");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    int yes = 0, noyes = 0;
    const char *names[MAX_ARGS];
    int n = 0;
    for (int i = 0; i < argc; i++) {
        if (argv[i][0] == '/') {
            if (c_toupper((u8)argv[i][1]) == 'Y')
                yes = 1;
            else if (argv[i][1] == '-')
                noyes = 1;
            continue;
        }
        names[n++] = argv[i];
    }
    if (n < 2) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    int ask = !yes && (noyes || prompt_overwrite());
    char dfull[MAX_PATH];
    full_path(names[n - 1], dfull);
    int dest_dir = is_dir(dfull);
    int rc = 0, moved = 0;
    for (int s = 0; s < n - 1; s++) {
        char sfull[MAX_PATH];
        full_path(names[s], sfull);
        /* a whole directory: rename it */
        if (!has_wild(sfull) && is_dir(sfull)) {
            char dst[MAX_PATH];
            if (dest_dir)
                path_join(dst, sizeof dst, dfull, base_name(sfull));
            else
                c_strlcpy(dst, dfull, sizeof dst);
            if (MoveFileA(sfull, dst)) {
                outf("%s => %s [ok]\r\n", sfull, dst);
                moved++;
            } else {
                errf("Unable to move %s\r\n", sfull);
                rc = 1;
            }
            continue;
        }
        char dir[MAX_PATH], pat[MAX_PATH];
        resolve_spec(names[s], dir, pat);
        struct dent *fl;
        int k = list_files(dir, pat, &fl, 0);
        if (!k) {
            errf("File not found - %s\r\n", names[s]);
            rc = 1;
        }
        if ((k > 1 || n > 2) && !dest_dir) {
            errf("Cannot move multiple files to a single file\r\n");
            xfree(fl);
            return 1;
        }
        for (int i = 0; i < k && !g_break; i++) {
            char src[MAX_PATH], dst[MAX_PATH];
            path_join(src, sizeof src, dir, fl[i].name);
            if (dest_dir)
                path_join(dst, sizeof dst, dfull, fl[i].name);
            else
                c_strlcpy(dst, dfull, sizeof dst);
            if (same_path(src, dst))
                continue;
            if (GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) {
                if (ask) {
                    char q[MAX_PATH + 40];
                    rtl_snprintf(q, sizeof q, "Overwrite %s (Yes/No/All)? ", dst);
                    int key = ask_yn(q, "YNA");
                    if (key == 'N')
                        continue;
                    if (key == 'A')
                        ask = 0;
                }
                DeleteFileA(dst);
            }
            if (MoveFileA(src, dst)) {
                outf("%s => %s [ok]\r\n", src, dst);
                moved++;
            } else {
                outf("%s => %s [unable to move]\r\n", src, dst);
                rc = 1;
            }
        }
        xfree(fl);
    }
    return rc;
}

int cmd_ren(char *a)
{
    if (help_switch(a)) {
        show_help("REN");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    if (argc < 2) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    if (argc > 2) {
        errf("Too many parameters - %s\r\n", argv[2]);
        return 1;
    }
    if (c_strchr(argv[1], '\\') || c_strchr(argv[1], ':')) {
        errf("Invalid parameter - %s\r\n", argv[1]);
        return 1;
    }
    char full[MAX_PATH], dir[MAX_PATH], pat[MAX_PATH];
    full_path(argv[0], full);
    split_dir(full, dir, pat);
    struct dent *fl;
    int k = list_files(dir, pat, &fl, 2);
    int rc = 0, done = 0;
    for (int i = 0; i < k; i++) {
        char nm[MAX_PATH], src[MAX_PATH], dst[MAX_PATH];
        map_wild(argv[1], fl[i].name, nm);
        path_join(src, sizeof src, dir, fl[i].name);
        path_join(dst, sizeof dst, dir, nm);
        if (c_stricmp(src, dst) && GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) {
            errf("Duplicate file name or file not found\r\n");
            rc = 1;
            continue;
        }
        if (!MoveFileA(src, dst)) {
            errf("Duplicate file name or file not found\r\n");
            rc = 1;
            continue;
        }
        done++;
    }
    if (!k) {
        errf("Duplicate file name or file not found\r\n");
        rc = 1;
    }
    xfree(fl);
    return rc;
}

/* ------------------------------------------------------------------ DEL */
int cmd_del(char *a)
{
    if (help_switch(a)) {
        show_help("DEL");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    int askeach = 0, quiet = 0, n = 0, rc = 0;
    for (int i = 0; i < argc; i++) {
        if (argv[i][0] != '/')
            continue;
        char s = (char)c_toupper((u8)argv[i][1]);
        if (s == 'P')
            askeach = 1;
        else if (s == 'Q')
            quiet = 1;
    }
    for (int i = 0; i < argc && !g_break; i++) {
        if (argv[i][0] == '/')
            continue;
        n++;
        char dir[MAX_PATH], pat[MAX_PATH];
        resolve_spec(argv[i], dir, pat);
        if (!is_dir(dir)) {
            errf("Invalid directory\r\n");
            rc = 1;
            continue;
        }
        if (!c_strcmp(pat, "*.*") && !quiet && !askeach) {
            if (ask_yn("All files in directory will be deleted!\r\nAre you sure (Y/N)?", "YN") != 'Y')
                continue;
        }
        struct dent *fl;
        int k = list_files(dir, pat, &fl, 0);
        if (!k) {
            errf("File not found\r\n");
            rc = 1;
        }
        for (int j = 0; j < k && !g_break; j++) {
            char path[MAX_PATH];
            path_join(path, sizeof path, dir, fl[j].name);
            if (fl[j].attr & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
                continue;
            if (askeach) {
                char q[MAX_PATH + 40];
                rtl_snprintf(q, sizeof q, "%s,    Delete (Y/N)?", path);
                if (ask_yn(q, "YN") != 'Y')
                    continue;
            }
            if ((fl[j].attr & FILE_ATTRIBUTE_READONLY) || !DeleteFileA(path)) {
                errf("Access denied - %s\r\n", path);
                rc = 1;
            }
        }
        xfree(fl);
    }
    if (!n) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    return rc;
}

/* ------------------------------------------------------------------ MD, RD */
static int make_dirs(const char *full)
{
    if (is_dir(full))
        return 0;
    char tmp[MAX_PATH];
    c_strlcpy(tmp, full, sizeof tmp);
    for (char *p = tmp + 3; *p; p++)
        if (*p == '\\') {
            *p = 0;
            if (!is_dir(tmp) && !CreateDirectoryA(tmp, NULL))
                return -1;
            *p = '\\';
        }
    return CreateDirectoryA(tmp, NULL) ? 0 : -1;
}

int cmd_md(char *a)
{
    if (help_switch(a)) {
        show_help("MD");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    if (!argc) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    int rc = 0;
    for (int i = 0; i < argc; i++) {
        char full[MAX_PATH];
        full_path(argv[i], full);
        if (GetFileAttributesA(full) != INVALID_FILE_ATTRIBUTES || make_dirs(full) < 0) {
            errf("Unable to create directory\r\n");
            rc = 1;
        }
    }
    return rc;
}

static int remove_tree(const char *dir)
{
    struct dent *fl;
    int k = list_files(dir, "*.*", &fl, 2);
    int ok = 0;
    for (int i = 0; i < k; i++) {
        char p[MAX_PATH];
        path_join(p, sizeof p, dir, fl[i].name);
        if (fl[i].attr & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL);
        if (fl[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (remove_tree(p) < 0)
                ok = -1;
        } else if (!DeleteFileA(p))
            ok = -1;
    }
    xfree(fl);
    if (!RemoveDirectoryA(dir))
        ok = -1;
    return ok;
}

int cmd_rd(char *a)
{
    if (help_switch(a)) {
        show_help("RD");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    int sub = 0, quiet = 0, n = 0, rc = 0;
    for (int i = 0; i < argc; i++)
        if (argv[i][0] == '/') {
            char s = (char)c_toupper((u8)argv[i][1]);
            if (s == 'S')
                sub = 1;
            else if (s == 'Q')
                quiet = 1;
        }
    for (int i = 0; i < argc; i++) {
        if (argv[i][0] == '/')
            continue;
        n++;
        char full[MAX_PATH], cwd[MAX_PATH];
        full_path(argv[i], full);
        GetCurrentDirectoryA(sizeof cwd, cwd);
        int fl = (int)strlen(full);
        if (!c_strnicmp(cwd, full, fl) && (cwd[fl] == 0 || cwd[fl] == '\\')) {
            errf("Attempt to remove current directory - %s\r\n", full);
            rc = 1;
            continue;
        }
        if (!is_dir(full)) {
            errf("Invalid path, not directory,\r\nor directory not empty\r\n");
            rc = 1;
            continue;
        }
        if (sub) {
            if (!quiet) {
                char q[MAX_PATH + 40];
                rtl_snprintf(q, sizeof q, "%s, Are you sure (Y/N)? ", full);
                if (ask_yn(q, "YN") != 'Y')
                    continue;
            }
            if (remove_tree(full) < 0) {
                errf("Unable to remove all of %s\r\n", full);
                rc = 1;
            }
        } else if (!RemoveDirectoryA(full)) {
            errf("Invalid path, not directory,\r\nor directory not empty\r\n");
            rc = 1;
        }
    }
    if (!n) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    return rc;
}

/* ------------------------------------------------------------------ TYPE, VOL, TRUENAME */
int cmd_type(char *a)
{
    if (help_switch(a)) {
        show_help("TYPE");
        return 0;
    }
    char *argv[MAX_ARGS];
    char store[LINE_MAX_P];
    int argc = split_args(a, argv, MAX_ARGS, store, sizeof store);
    if (!argc) {
        errf("Required parameter missing\r\n");
        return 1;
    }
    int rc = 0;
    for (int i = 0; i < argc && !g_break; i++) {
        char dir[MAX_PATH], pat[MAX_PATH];
        char full[MAX_PATH];
        full_path(argv[i], full);
        if (is_dir(full)) {
            errf("Access denied - %s\r\n", argv[i]);
            rc = 1;
            continue;
        }
        split_dir(full, dir, pat);
        struct dent *fl;
        int k = list_files(dir, pat, &fl, 0);
        if (!k) {
            errf("File not found - %s\r\n", argv[i]);
            rc = 1;
        }
        for (int j = 0; j < k && !g_break; j++) {
            char path[MAX_PATH];
            path_join(path, sizeof path, dir, fl[j].name);
            if (k > 1 || argc > 1)
                outf("\r\n%s\r\n\r\n\r\n", path);
            HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
                                   NULL);
            if (h == INVALID_HANDLE_VALUE) {
                errf("Unable to open %s\r\n", path);
                rc = 1;
                continue;
            }
            char buf[4096];
            DWORD got;
            while (!g_break && ReadFile(h, buf, sizeof buf, &got, NULL) && got) {
                DWORD n = got;
                int stop = 0;
                for (DWORD x = 0; x < got; x++)
                    if (buf[x] == 0x1A) {
                        n = x;
                        stop = 1;
                        break;
                    }
                h_write(g_out, buf, n);
                if (stop)
                    break;
            }
            CloseHandle(h);
        }
        xfree(fl);
    }
    return rc;
}

int cmd_vol(char *a)
{
    if (help_switch(a)) {
        show_help("VOL");
        return 0;
    }
    char *s = c_skipws(a);
    char d;
    if (c_isalpha(s[0]) && s[1] == ':')
        d = s[0];
    else {
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(sizeof cwd, cwd);
        d = cwd[0];
    }
    print_volume(d);
    return 0;
}

int cmd_truename(char *a)
{
    char *s = c_skipws(a);
    char full[MAX_PATH], sh[MAX_PATH];
    char w[MAX_PATH];
    next_word(s, w, sizeof w);
    full_path(w[0] ? w : ".", full);
    if (GetShortPathNameA(full, sh, sizeof sh)) {
        c_strupr(sh);
        outf("%s\r\n", sh);
    } else {
        c_strupr(full);
        outf("%s\r\n", full);
    }
    return 0;
}
