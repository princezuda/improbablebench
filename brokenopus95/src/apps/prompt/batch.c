/* Batch files: running them, CALL, GOTO, SHIFT, IF and FOR. */
#include "prompt.h"

static int level_of(struct batch *b)
{
    int n = 0;
    for (; b; b = b->parent)
        n++;
    return n;
}

static void free_batch(struct batch *b)
{
    for (int i = 0; i < b->nlines; i++)
        xfree(b->lines[i]);
    xfree(b->lines);
    for (int i = 0; i < b->nargs; i++)
        xfree(b->args[i]);
    xfree(b);
}

static char **load_lines(const char *path, int *count)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    struct lreader *r = xalloc(sizeof *r);
    r->h = h;
    int cap = 64, n = 0;
    char **lines = xalloc(cap * sizeof *lines);
    char buf[LINE_MAX_P];
    int len;
    while ((len = lr_getline(r, buf, sizeof buf, NULL)) >= 0) {
        if (n == cap) {
            cap *= 2;
            lines = xrealloc(lines, cap * sizeof *lines);
        }
        lines[n++] = xstrdup(buf);
    }
    CloseHandle(h);
    xfree(r);
    *count = n;
    return lines;
}

/* %1 keeps its quotes, as in COMMAND.COM */
static void split_batch_args(struct batch *b, const char *args)
{
    const char *s = args;
    for (;;) {
        s = c_skipws(s);
        while (*s == ',' || *s == ';' || *s == '=')
            s = c_skipws(s + 1);
        if (!*s || b->nargs >= MAX_ARGS)
            break;
        char tok[LINE_MAX_P];
        int k = 0, q = 0;
        while (*s && (q || (*s != ' ' && *s != '\t' && *s != ',' && *s != ';' && *s != '='))) {
            if (*s == '"')
                q = !q;
            if (k < (int)sizeof tok - 1)
                tok[k++] = *s;
            s++;
        }
        tok[k] = 0;
        b->args[b->nargs++] = xstrdup(tok);
    }
}

static void batch_pop(void)
{
    struct batch *b = g_batch;
    if (!b)
        return;
    g_batch = b->parent;
    if (!g_batch)
        g_echo = b->echo_before;    /* the prompt comes back when the outermost batch ends */
    free_batch(b);
}

void batch_abort_all(void)
{
    while (g_batch)
        batch_pop();
}

static void batch_step(void)
{
    struct batch *b = g_batch;
    if (g_break) {
        InterlockedExchange((LONG *)&g_break, 0);
        if (ask_yn("Terminate batch job (Y/N)? ", "YN") == 'Y') {
            batch_abort_all();
            return;
        }
    }
    if (b->pc >= b->nlines) {
        batch_pop();
        return;
    }
    char line[LINE_MAX_P];
    c_strlcpy(line, b->lines[b->pc++], sizeof line);
    process_line(line, 1);
}

void batch_run_all(void)
{
    while (g_batch && !g_exit)
        batch_step();
    if (g_exit)
        batch_abort_all();
}

int batch_start(const char *path, const char *args, int is_call)
{
    struct batch *b = xalloc(sizeof *b);
    c_strlcpy(b->path, path, sizeof b->path);
    b->lines = load_lines(path, &b->nlines);
    if (!b->lines) {
        errf("Batch file missing\r\n");
        xfree(b);
        return 1;
    }
    b->args[b->nargs++] = xstrdup(path);
    split_batch_args(b, args ? args : "");
    b->echo_before = g_echo;
    if (g_batch && !is_call) {
        /* a batch file started from a batch file replaces it */
        struct batch *old = g_batch;
        b->parent = old->parent;
        b->echo_before = old->echo_before;
        g_batch = b;
        free_batch(old);
        return 0;
    }
    b->parent = g_batch;
    g_batch = b;
    int lvl = level_of(b);
    while (g_batch && level_of(g_batch) >= lvl && !g_exit)
        batch_step();
    if (g_exit)
        batch_abort_all();
    return 0;
}

/* ------------------------------------------------------------------ CALL, GOTO, SHIFT */
int cmd_call(char *a)
{
    if (help_switch(a)) {
        show_help("CALL");
        return 0;
    }
    char *s = c_skipws(a);
    if (!*s)
        return 0;
    if (*s == ':' && g_batch) {
        /* CALL :label runs the rest of this file from the label as a nested batch */
        char label[128];
        char *rest = next_word(s + 1, label, sizeof label);
        struct batch *cur = g_batch;
        char args[LINE_MAX_P];
        c_strlcpy(args, c_skipws(rest), sizeof args);
        struct batch *b = xalloc(sizeof *b);
        c_strlcpy(b->path, cur->path, sizeof b->path);
        b->lines = load_lines(cur->path, &b->nlines);
        if (!b->lines) {
            xfree(b);
            return 1;
        }
        b->args[b->nargs++] = xstrdup(cur->args[0]);
        split_batch_args(b, args);
        b->echo_before = g_echo;
        b->parent = g_batch;
        g_batch = b;
        char gl[140];
        rtl_snprintf(gl, sizeof gl, ":%s", label);
        int lvl = level_of(b);
        if (cmd_goto(gl) == 0)
            while (g_batch && level_of(g_batch) >= lvl && !g_exit)
                batch_step();
        return 0;
    }
    if (is_internal(s))
        return run_line(s);
    char word[MAX_PATH], full[MAX_PATH];
    char *rest = next_word(s, word, sizeof word);
    if (find_program(word, full) == 1) {
        int l = (int)strlen(full);
        if (l > 4 && !c_stricmp(full + l - 4, ".BAT"))
            return batch_start(full, c_skipws(rest), 1);
    }
    return run_line(s);
}

int cmd_goto(char *a)
{
    if (!g_batch)
        return 0;
    char label[128];
    char *s = c_skipws(a);
    if (*s == ':')
        s++;
    next_word(s, label, sizeof label);
    if (!c_stricmp(label, "EOF")) {
        g_batch->pc = g_batch->nlines;
        return 0;
    }
    for (int i = 0; i < g_batch->nlines; i++) {
        char *l = c_skipws(g_batch->lines[i]);
        if (*l != ':')
            continue;
        char w[128];
        next_word(l + 1, w, sizeof w);
        if (!c_stricmp(w, label)) {
            g_batch->pc = i + 1;
            return 0;
        }
    }
    errf("Label not found\r\n");
    batch_pop();
    return 1;
}

int cmd_shift(char *a)
{
    if (g_batch && g_batch->shift < g_batch->nargs)
        g_batch->shift++;
    return 0;
}

/* ------------------------------------------------------------------ IF */
static int word_is(const char *p, const char *w)
{
    int n = (int)strlen(w);
    return !c_strnicmp(p, w, n) && (p[n] == ' ' || p[n] == '\t');
}

static int exists(const char *name)
{
    char path[MAX_PATH];
    c_strlcpy(path, name, sizeof path);
    int l = (int)strlen(path);
    /* "IF EXIST DIR\NUL" is the DOS way of asking for a directory */
    if (l >= 4 && !c_stricmp(path + l - 4, "\\NUL")) {
        path[l - 4] = 0;
        return path[0] ? is_dir(path) : 1;
    }
    if (has_wild(path)) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(path, &fd);
        if (h == INVALID_HANDLE_VALUE)
            return 0;
        FindClose(h);
        return 1;
    }
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

/* one IF operand: a quoted string or a run up to a space or "==" */
static char *if_operand(char *p, char *out, int n)
{
    int k = 0, q = 0;
    while (*p) {
        if (*p == '"')
            q = !q;
        else if (!q && (*p == ' ' || *p == '\t' || (p[0] == '=' && p[1] == '=')))
            break;
        if (k < n - 1)
            out[k++] = *p;
        p++;
    }
    out[k] = 0;
    return p;
}

static int is_number(const char *s)
{
    if (*s == '-' || *s == '+')
        s++;
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!c_isdigit(*s))
            return 0;
    return 1;
}

int cmd_if(char *a)
{
    if (help_switch(a)) {
        show_help("IF");
        return 0;
    }
    char *p = c_skipws(a);
    int neg = 0, icase = 0, cond = 0;
    for (;;) {
        if (word_is(p, "NOT")) {
            neg = !neg;
            p = c_skipws(p + 3);
        } else if (word_is(p, "/I")) {
            icase = 1;
            p = c_skipws(p + 2);
        } else
            break;
    }
    char w1[MAX_PATH];
    if (word_is(p, "ERRORLEVEL")) {
        p = next_word(p + 10, w1, sizeof w1);
        if (!is_number(w1))
            goto syntax;
        cond = g_errorlevel >= c_atol(w1);
    } else if (word_is(p, "EXIST")) {
        p = next_word(p + 5, w1, sizeof w1);
        if (!w1[0])
            goto syntax;
        cond = exists(w1);
    } else if (word_is(p, "DEFINED")) {
        p = next_word(p + 7, w1, sizeof w1);
        char v[4];
        cond = GetEnvironmentVariableA(w1, v, sizeof v) != 0;
    } else {
        char left[LINE_MAX_P], right[LINE_MAX_P], op[8] = "==";
        p = if_operand(p, left, sizeof left);
        p = c_skipws(p);
        if (p[0] == '=' && p[1] == '=') {
            p = c_skipws(p + 2);
        } else {
            /* EQU NEQ LSS LEQ GTR GEQ */
            char w[8];
            char *q = next_word(p, w, sizeof w);
            static const char *ops[] = { "EQU", "NEQ", "LSS", "LEQ", "GTR", "GEQ", NULL };
            int found = 0;
            for (int i = 0; ops[i]; i++)
                if (!c_stricmp(w, ops[i]))
                    found = 1;
            if (!found)
                goto syntax;
            c_strlcpy(op, w, sizeof op);
            p = c_skipws(q);
        }
        p = if_operand(p, right, sizeof right);
        if (!left[0] && !right[0] && op[0] == '=')
            goto syntax;
        int c;
        if (is_number(left) && is_number(right) && op[0] != '=') {
            long x = c_atol(left), y = c_atol(right);
            c = x < y ? -1 : x > y ? 1 : 0;
        } else {
            c = icase ? c_stricmp(left, right) : c_strcmp(left, right);
        }
        if (!c_stricmp(op, "==") || !c_stricmp(op, "EQU"))
            cond = c == 0;
        else if (!c_stricmp(op, "NEQ"))
            cond = c != 0;
        else if (!c_stricmp(op, "LSS"))
            cond = c < 0;
        else if (!c_stricmp(op, "LEQ"))
            cond = c <= 0;
        else if (!c_stricmp(op, "GTR"))
            cond = c > 0;
        else
            cond = c >= 0;
    }
    if (neg)
        cond = !cond;
    p = c_skipws(p);
    if (!*p)
        goto syntax;
    if (!cond)
        return 0;
    return exec_command(p);
syntax:
    errf("Syntax error\r\n");
    return 1;
}

/* ------------------------------------------------------------------ FOR */
static void for_run(const char *body, char var, const char *value)
{
    char cmd[LINE_MAX_P];
    int k = 0;
    for (const char *p = body; *p && k < (int)sizeof cmd - 1;) {
        if (p[0] == '%' && p[1] == var) {
            for (const char *v = value; *v && k < (int)sizeof cmd - 1; v++)
                cmd[k++] = *v;
            p += 2;
            continue;
        }
        cmd[k++] = *p++;
    }
    cmd[k] = 0;
    if (g_batch && g_echo) {
        out_nl();
        print_prompt();
        out(cmd);
        out_nl();
    }
    log_command(cmd);
    exec_command(cmd);
}

int cmd_for(char *a)
{
    if (help_switch(a)) {
        show_help("FOR");
        return 0;
    }
    char *p = c_skipws(a);
    if (*p != '%')
        goto syntax;
    p++;
    if (*p == '%')
        p++;
    char var = *p;
    if (!var || var == ' ')
        goto syntax;
    p = c_skipws(p + 1);
    if (!word_is(p, "IN"))
        goto syntax;
    p = c_skipws(p + 2);
    if (*p != '(')
        goto syntax;
    char *setb = ++p;
    int q = 0;
    while (*p && (q || *p != ')')) {
        if (*p == '"')
            q = !q;
        p++;
    }
    if (*p != ')')
        goto syntax;
    *p++ = 0;
    p = c_skipws(p);
    if (!word_is(p, "DO"))
        goto syntax;
    char *body = c_skipws(p + 2);
    if (!*body)
        goto syntax;
    char *items[128];
    char store[LINE_MAX_P];
    int n = split_args(setb, items, 128, store, sizeof store);
    for (int i = 0; i < n && !g_exit; i++) {
        if (g_break)
            break;
        if (!has_wild(items[i])) {
            for_run(body, var, items[i]);
            continue;
        }
        char dir[MAX_PATH];
        c_strlcpy(dir, items[i], sizeof dir);
        *(char *)base_name(dir) = 0;
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(items[i], &fd);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
                continue;
            if (!wild_match(base_name(items[i]), fd.cFileName) &&
                !(fd.cAlternateFileName[0] && wild_match(base_name(items[i]), fd.cAlternateFileName)))
                continue;
            char v[MAX_PATH];
            rtl_snprintf(v, sizeof v, "%s%s", dir, fd.cFileName);
            for_run(body, var, v);
        } while (!g_break && FindNextFileA(h, &fd));
        FindClose(h);
    }
    return 0;
syntax:
    errf("Syntax error\r\n");
    return 1;
}
