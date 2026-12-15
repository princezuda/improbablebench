/* Processes and threads: system, the _spawn and _exec families, _cwait,
 * _popen, _beginthread(ex)/_endthread(ex), DLL loading helpers. */
#include "crt.h"

#define _P_WAIT 0
#define _P_NOWAIT 1
#define _P_OVERLAY 2
#define _P_NOWAITO 3
#define _P_DETACH 4

W32IMP DWORD WINAPI ResumeThread(HANDLE);
W32IMP BOOL WINAPI FreeLibrary(HMODULE);
#define CREATE_SUSPENDED 4

int _flushall(void);
int _close(int fd);
FILE *_fdopen(int fd, const char *mode);
int _pipe(int *fds, unsigned size, int mode);
long _get_osfhandle(int fd);
int _dup(int fd);
int _dup2(int a, int b);

static const char *default_comspec = "C:\\INFINITY\\SYSTEM\\PROMPT.EXE";

static const char *comspec(void)
{
    const char *c = getenv("COMSPEC");
    return c && *c ? c : default_comspec;
}

static int file_exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* try the name as given, then with the executable extensions */
static int try_exts(const char *base, char *out)
{
    const char *dot = strrchr(base, '.');
    const char *slash = strrchr(base, '\\');
    const char *fslash = strrchr(base, '/');
    if (fslash > slash)
        slash = fslash;
    int has_ext = dot && (!slash || dot > slash);
    if (strlen(base) >= MAX_PATH - 5)
        return 0;
    if (has_ext) {
        if (file_exists(base)) {
            strcpy(out, base);
            return 1;
        }
        return 0;
    }
    static const char *const exts[] = { ".com", ".exe", ".bat", ".cmd" };
    for (int i = 0; i < 4; i++) {
        strcpy(out, base);
        strcat(out, exts[i]);
        if (file_exists(out))
            return 1;
    }
    return 0;
}

static int find_program(const char *name, int search_path, char *out)
{
    if (try_exts(name, out))
        return 1;
    if (!search_path || strpbrk(name, "\\/:"))
        return 0;
    const char *path = getenv("PATH");
    if (!path)
        return 0;
    while (*path) {
        char dir[MAX_PATH];
        int n = 0;
        while (*path == ';')
            path++;
        while (*path && *path != ';' && n < MAX_PATH - 1) {
            if (*path != '"')
                dir[n++] = *path;
            path++;
        }
        if (!n)
            continue;
        if (dir[n - 1] != '\\' && dir[n - 1] != '/')
            dir[n++] = '\\';
        dir[n] = 0;
        if (n + strlen(name) >= MAX_PATH - 5)
            continue;
        strcat(dir, name);
        if (try_exts(dir, out))
            return 1;
    }
    return 0;
}

/* arguments joined by single spaces, as the original runtime passes them */
static char *join_args(const char *const *argv)
{
    size_t n = 1;
    for (int i = 0; argv && argv[i]; i++)
        n += strlen(argv[i]) + 1;
    char *s = malloc(n);
    if (!s)
        return NULL;
    s[0] = 0;
    for (int i = 0; argv && argv[i]; i++) {
        if (i)
            strcat(s, " ");
        strcat(s, argv[i]);
    }
    return s;
}

static char *env_block(const char *const *envp)
{
    if (!envp)
        return NULL;
    size_t n = 2;
    for (int i = 0; envp[i]; i++)
        n += strlen(envp[i]) + 1;
    char *b = malloc(n), *p = b;
    if (!b)
        return NULL;
    for (int i = 0; envp[i]; i++) {
        strcpy(p, envp[i]);
        p += strlen(p) + 1;
    }
    *p++ = 0;
    *p = 0;
    return b;
}

static intptr_t do_spawn(int mode, const char *path, const char *const *argv, const char *const *envp, int search)
{
    char full[MAX_PATH];
    if (!path || !argv || !argv[0]) {
        errno = EINVAL;
        return -1;
    }
    if (mode < _P_WAIT || mode > _P_DETACH) {
        errno = EINVAL;
        return -1;
    }
    if (!find_program(path, search, full)) {
        errno = ENOENT;
        return -1;
    }
    char *cmd = join_args(argv);
    char *env = env_block(envp);
    if (!cmd || (envp && !env)) {
        free(cmd);
        free(env);
        errno = ENOMEM;
        return -1;
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    BYTE *fdblk = NULL;
    crt_inherit_fds(&si, &fdblk);
    _flushall();
    DWORD flags = mode == _P_DETACH ? DETACHED_PROCESS : 0;
    BOOL ok = CreateProcessA(full, cmd, NULL, NULL, TRUE, flags, env, NULL, &si, &pi);
    DWORD err = GetLastError();
    free(cmd);
    free(env);
    free(fdblk);
    if (!ok) {
        _dosmaperr(err);
        return -1;
    }
    CloseHandle(pi.hThread);
    switch (mode) {
    case _P_WAIT: {
        DWORD code = 0;
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        return (intptr_t)code;
    }
    case _P_OVERLAY:
        CloseHandle(pi.hProcess);
        _exit(0);
    case _P_NOWAITO:
    case _P_DETACH:
        CloseHandle(pi.hProcess);
        return 0;
    default:
        return (intptr_t)pi.hProcess;
    }
}

intptr_t _spawnve(int mode, const char *path, const char *const *argv, const char *const *envp)
{
    return do_spawn(mode, path, argv, envp, 0);
}
intptr_t _spawnv(int mode, const char *path, const char *const *argv) { return do_spawn(mode, path, argv, NULL, 0); }
intptr_t _spawnvpe(int mode, const char *path, const char *const *argv, const char *const *envp)
{
    return do_spawn(mode, path, argv, envp, 1);
}
intptr_t _spawnvp(int mode, const char *path, const char *const *argv) { return do_spawn(mode, path, argv, NULL, 1); }

/* the l forms: collect the NULL-terminated argument list (and for the e
 * forms the environment pointer that follows it) */
#define MAXARGS 256
#define COLLECT(first, ap, argv, envp, want_env)                                                                      \
    do {                                                                                                             \
        int n_ = 0;                                                                                                  \
        argv[n_++] = first;                                                                                          \
        const char *a_;                                                                                              \
        while (first && n_ < MAXARGS - 1 && (a_ = va_arg(ap, const char *)))                                         \
            argv[n_++] = a_;                                                                                         \
        argv[n_] = NULL;                                                                                             \
        if (want_env)                                                                                                \
            envp = va_arg(ap, const char *const *);                                                                  \
    } while (0)

static intptr_t spawn_list(int mode, const char *path, int search, int want_env, const char *arg0, va_list ap)
{
    const char *argv[MAXARGS];
    const char *const *envp = NULL;
    COLLECT(arg0, ap, argv, envp, want_env);
    return do_spawn(mode, path, argv, envp, search);
}

#define LFORM(name, mode, search, env)                                                                               \
    intptr_t name(int m_, const char *path, const char *arg0, ...)                                                  \
    {                                                                                                                \
        va_list ap;                                                                                                  \
        va_start(ap, arg0);                                                                                          \
        intptr_t r = spawn_list(m_, path, search, env, arg0, ap);                                                   \
        va_end(ap);                                                                                                  \
        return r;                                                                                                    \
    }
#define XFORM(name, search, env)                                                                                     \
    intptr_t name(const char *path, const char *arg0, ...)                                                          \
    {                                                                                                                \
        va_list ap;                                                                                                  \
        va_start(ap, arg0);                                                                                          \
        intptr_t r = spawn_list(_P_OVERLAY, path, search, env, arg0, ap);                                           \
        va_end(ap);                                                                                                  \
        return r;                                                                                                    \
    }

LFORM(_spawnl, 0, 0, 0)
LFORM(_spawnlp, 0, 1, 0)
LFORM(_spawnle, 0, 0, 1)
LFORM(_spawnlpe, 0, 1, 1)
XFORM(_execl, 0, 0)
XFORM(_execlp, 1, 0)
XFORM(_execle, 0, 1)
XFORM(_execlpe, 1, 1)

intptr_t _execve(const char *path, const char *const *argv, const char *const *envp)
{
    return do_spawn(_P_OVERLAY, path, argv, envp, 0);
}
intptr_t _execv(const char *path, const char *const *argv) { return do_spawn(_P_OVERLAY, path, argv, NULL, 0); }
intptr_t _execvpe(const char *path, const char *const *argv, const char *const *envp)
{
    return do_spawn(_P_OVERLAY, path, argv, envp, 1);
}
intptr_t _execvp(const char *path, const char *const *argv) { return do_spawn(_P_OVERLAY, path, argv, NULL, 1); }

/* wide forms convert and forward */
static char **wargs_to_a(const wchar_t *const *w)
{
    int n = 0;
    while (w && w[n])
        n++;
    char **a = malloc((n + 1) * sizeof(char *));
    if (!a)
        return NULL;
    for (int i = 0; i < n; i++)
        a[i] = crt_w2a_alloc(w[i]);
    a[n] = NULL;
    return a;
}

static void free_args(char **a)
{
    for (int i = 0; a && a[i]; i++)
        free(a[i]);
    free(a);
}

static intptr_t wspawn(int mode, const wchar_t *path, const wchar_t *const *argv, const wchar_t *const *envp,
                       int search)
{
    char *p = crt_w2a_alloc(path);
    char **a = wargs_to_a(argv);
    char **e = envp ? wargs_to_a(envp) : NULL;
    intptr_t r = do_spawn(mode, p, (const char *const *)a, (const char *const *)e, search);
    free(p);
    free_args(a);
    free_args(e);
    return r;
}

intptr_t _wspawnv(int m, const wchar_t *p, const wchar_t *const *a) { return wspawn(m, p, a, NULL, 0); }
intptr_t _wspawnve(int m, const wchar_t *p, const wchar_t *const *a, const wchar_t *const *e)
{
    return wspawn(m, p, a, e, 0);
}
intptr_t _wspawnvp(int m, const wchar_t *p, const wchar_t *const *a) { return wspawn(m, p, a, NULL, 1); }
intptr_t _wspawnvpe(int m, const wchar_t *p, const wchar_t *const *a, const wchar_t *const *e)
{
    return wspawn(m, p, a, e, 1);
}
static intptr_t wspawn_list(int mode, const wchar_t *path, int search, const wchar_t *a0, va_list ap)
{
    const wchar_t *argv[MAXARGS];
    int n = 0;
    argv[n++] = a0;
    const wchar_t *a;
    while (a0 && n < MAXARGS - 1 && (a = va_arg(ap, const wchar_t *)))
        argv[n++] = a;
    argv[n] = NULL;
    return wspawn(mode, path, argv, NULL, search);
}
intptr_t _wspawnl(int m, const wchar_t *p, const wchar_t *a0, ...)
{
    va_list ap;
    va_start(ap, a0);
    intptr_t r = wspawn_list(m, p, 0, a0, ap);
    va_end(ap);
    return r;
}
intptr_t _wspawnlp(int m, const wchar_t *p, const wchar_t *a0, ...)
{
    va_list ap;
    va_start(ap, a0);
    intptr_t r = wspawn_list(m, p, 1, a0, ap);
    va_end(ap);
    return r;
}
intptr_t _wexecv(const wchar_t *p, const wchar_t *const *a) { return wspawn(_P_OVERLAY, p, a, NULL, 0); }
intptr_t _wexecvp(const wchar_t *p, const wchar_t *const *a) { return wspawn(_P_OVERLAY, p, a, NULL, 1); }
intptr_t _wexecl(const wchar_t *p, const wchar_t *a0, ...)
{
    va_list ap;
    va_start(ap, a0);
    intptr_t r = wspawn_list(_P_OVERLAY, p, 0, a0, ap);
    va_end(ap);
    return r;
}
intptr_t _wexeclp(const wchar_t *p, const wchar_t *a0, ...)
{
    va_list ap;
    va_start(ap, a0);
    intptr_t r = wspawn_list(_P_OVERLAY, p, 1, a0, ap);
    va_end(ap);
    return r;
}

intptr_t _cwait(int *status, intptr_t h, int action)
{
    DWORD code;
    if (WaitForSingleObject((HANDLE)h, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess((HANDLE)h, &code)) {
        errno = ECHILD;
        return -1;
    }
    if (status)
        *status = (int)code;
    CloseHandle((HANDLE)h);
    return h;
}

int system(const char *cmd)
{
    const char *cs = comspec();
    if (!cmd)
        return GetFileAttributesA(cs) != INVALID_FILE_ATTRIBUTES;
    const char *argv[4] = { cs, "/c", cmd, NULL };
    intptr_t r = do_spawn(_P_WAIT, cs, argv, NULL, 0);
    return (int)r;
}

int _wsystem(const wchar_t *cmd)
{
    if (!cmd)
        return system(NULL);
    char *a = crt_w2a_alloc(cmd);
    int r = system(a);
    free(a);
    return r;
}

/* ------------------------------------------------------------------ pipes to commands */
static struct {
    FILE *f;
    HANDLE proc;
} popen_tab[32];

FILE *_popen(const char *cmd, const char *mode)
{
    int rd = mode && mode[0] == 'r';
    if (!cmd || !mode || (mode[0] != 'r' && mode[0] != 'w')) {
        errno = EINVAL;
        return NULL;
    }
    int text = !(mode[1] == 'b' || (mode[1] && mode[2] == 'b'));
    int fds[2];
    if (_pipe(fds, 4096, (text ? _O_TEXT : _O_BINARY) | _O_NOINHERIT) < 0)
        return NULL;
    int child_fd = rd ? fds[1] : fds[0], our_fd = rd ? fds[0] : fds[1];
    HANDLE ch = INVALID_HANDLE_VALUE;
    DuplicateHandle(GetCurrentProcess(), (HANDLE)_get_osfhandle(child_fd), GetCurrentProcess(), &ch, 0, TRUE,
                    DUPLICATE_SAME_ACCESS);
    _close(child_fd);
    const char *cs = comspec();
    size_t n = strlen(cs) + strlen(cmd) + 8;
    char *line = malloc(n);
    if (!line) {
        _close(our_fd);
        CloseHandle(ch);
        return NULL;
    }
    crt_snprintf(line, n, "%s /c %s", cs, cmd);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = rd ? GetStdHandle(STD_INPUT_HANDLE) : ch;
    si.hStdOutput = rd ? ch : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    /* the child also inherits our standard handles for runtimes that ignore STARTUPINFO */
    DWORD which = rd ? STD_OUTPUT_HANDLE : STD_INPUT_HANDLE;
    HANDLE saved = GetStdHandle(which);
    SetStdHandle(which, ch);
    _flushall();
    BOOL ok = CreateProcessA(cs, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    DWORD err = GetLastError();
    SetStdHandle(which, saved);
    free(line);
    CloseHandle(ch);
    if (!ok) {
        _close(our_fd);
        _dosmaperr(err);
        return NULL;
    }
    CloseHandle(pi.hThread);
    FILE *f = _fdopen(our_fd, rd ? "r" : "w");
    if (!f) {
        _close(our_fd);
        CloseHandle(pi.hProcess);
        return NULL;
    }
    EnterCriticalSection(&crt_lock_misc);
    for (int i = 0; i < 32; i++)
        if (!popen_tab[i].f) {
            popen_tab[i].f = f;
            popen_tab[i].proc = pi.hProcess;
            break;
        }
    LeaveCriticalSection(&crt_lock_misc);
    return f;
}

FILE *_wpopen(const wchar_t *cmd, const wchar_t *mode)
{
    char m[8];
    int i = 0;
    for (; mode && mode[i] && i < 7; i++)
        m[i] = (char)mode[i];
    m[i] = 0;
    char *c = crt_w2a_alloc(cmd);
    FILE *f = _popen(c, m);
    free(c);
    return f;
}

int fclose(FILE *f);

int _pclose(FILE *f)
{
    HANDLE p = NULL;
    EnterCriticalSection(&crt_lock_misc);
    for (int i = 0; i < 32; i++)
        if (popen_tab[i].f == f) {
            p = popen_tab[i].proc;
            popen_tab[i].f = NULL;
            break;
        }
    LeaveCriticalSection(&crt_lock_misc);
    if (!p) {
        errno = EINVAL;
        return -1;
    }
    fclose(f);
    DWORD code = 0;
    WaitForSingleObject(p, INFINITE);
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return (int)code;
}

/* ------------------------------------------------------------------ threads */
typedef void(CDECL *thread_fn)(void *);
typedef unsigned(STDCALL *thread_ex_fn)(void *);

struct thread_start {
    void *fn;
    void *arg;
    int ex;
    HANDLE h;
};

void _endthread(void);
void _endthreadex(unsigned code);

static DWORD WINAPI thread_entry(void *p)
{
    struct thread_start ts = *(struct thread_start *)p;
    free(p);
    struct crt_thread *t = crt_td();
    t->start = ts.fn;
    t->arg = ts.arg;
    t->is_ex = ts.ex;
    t->thandle = ts.ex ? NULL : ts.h;
    crt_fpu_init();
    if (ts.ex)
        _endthreadex(((thread_ex_fn)ts.fn)(ts.arg));
    ((thread_fn)ts.fn)(ts.arg);
    _endthread();
    return 0;
}

unsigned long _beginthread(thread_fn fn, unsigned stack, void *arg)
{
    struct thread_start *ts = malloc(sizeof *ts);
    if (!ts) {
        errno = EAGAIN;
        return (unsigned long)-1;
    }
    ts->fn = (void *)fn;
    ts->arg = arg;
    ts->ex = 0;
    DWORD tid;
    HANDLE h = CreateThread(NULL, stack, thread_entry, ts, CREATE_SUSPENDED, &tid);
    if (!h) {
        free(ts);
        _dosmaperr(GetLastError());
        return (unsigned long)-1;
    }
    ts->h = h;
    ResumeThread(h);
    return (unsigned long)h;
}

unsigned long _beginthreadex(void *sec, unsigned stack, thread_ex_fn fn, void *arg, unsigned flags, unsigned *tid)
{
    struct thread_start *ts = malloc(sizeof *ts);
    if (!ts) {
        errno = EAGAIN;
        return 0;
    }
    ts->fn = (void *)fn;
    ts->arg = arg;
    ts->ex = 1;
    ts->h = NULL;
    DWORD id;
    HANDLE h = CreateThread(sec, stack, thread_entry, ts, flags, &id);
    if (!h) {
        free(ts);
        _dosmaperr(GetLastError());
        return 0;
    }
    if (tid)
        *tid = id;
    return (unsigned long)h;
}

void _endthread(void)
{
    struct crt_thread *t = (struct crt_thread *)TEBF(TEB_CRTDATA_OFF);
    HANDLE h = t ? t->thandle : NULL;
    crt_free_td();
    if (h)
        CloseHandle(h);
    ExitThread(0);
}

void _endthreadex(unsigned code)
{
    crt_free_td();
    ExitThread(code);
}

unsigned long __threadid(void) { return GetCurrentThreadId(); }
unsigned long __threadhandle(void) { return (unsigned long)GetCurrentThread(); }

/* ------------------------------------------------------------------ DLLs */
intptr_t _loaddll(char *name) { return (intptr_t)LoadLibraryA(name); }
int _unloaddll(intptr_t h) { return FreeLibrary((HMODULE)h) ? 0 : (int)GetLastError(); }
void *_getdllprocaddr(intptr_t h, char *name, intptr_t ordinal)
{
    if (name)
        return ordinal == -1 ? GetProcAddress((HMODULE)h, name) : NULL;
    return ordinal == -1 ? NULL : GetProcAddress((HMODULE)h, (const char *)ordinal);
}
