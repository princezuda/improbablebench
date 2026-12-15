/* MSVCRT.DLL: process and thread attach, the data the startup code of a
 * Visual C++ program reads (argv, environment, version numbers), exit
 * processing, errno and the runtime error messages. */
#include "crt.h"

/* ------------------------------------------------------------------ exported data */
int __argc;
char **__argv;
wchar_t **__wargv;
char **_environ;
wchar_t **_wenviron;
char **__initenv;
wchar_t **__winitenv;
char *_acmdln;
wchar_t *_wcmdln;
char *_pgmptr;
wchar_t *_wpgmptr;
int _fmode;
int _commode;
unsigned int _osver, _winver, _winmajor, _winminor, _osplatform;
int _adjust_fdiv;
int __app_type = _CONSOLE_APP;
void (*_aexit_rtn)(int) = _exit;
int _fileinfo = -1;
unsigned int __lc_codepage;
unsigned int __lc_collate_cp;
unsigned long __lc_handle[6];
int __setlc_active, __unguarded_readlc_active;
int _dowildcard;

HANDLE crt_heap;
CRITICAL_SECTION crt_lock_env, crt_lock_stream, crt_lock_heap, crt_lock_misc, crt_lock_exit;
static int exit_done;           /* atexit list and stream flushing have run */
static int exiting;
static int args_wild;
static HMODULE crt_self;

typedef int(CDECL *PIFV)(void);
typedef void(CDECL *PVFV)(void);
static PVFV *onexit_begin, *onexit_end, *onexit_cap;

/* ------------------------------------------------------------------ locks */
void crt_locks_init(void)
{
    InitializeCriticalSection(&crt_lock_env);
    InitializeCriticalSection(&crt_lock_stream);
    InitializeCriticalSection(&crt_lock_heap);
    InitializeCriticalSection(&crt_lock_misc);
    InitializeCriticalSection(&crt_lock_exit);
}

/* the old runtime exported its lock routines by number; keep a small table */
static CRITICAL_SECTION numbered_locks[48];
static int numbered_init[48];
void _lock(int n)
{
    if (n < 0 || n >= 48)
        return;
    if (!numbered_init[n]) {
        EnterCriticalSection(&crt_lock_misc);
        if (!numbered_init[n]) {
            InitializeCriticalSection(&numbered_locks[n]);
            numbered_init[n] = 1;
        }
        LeaveCriticalSection(&crt_lock_misc);
    }
    EnterCriticalSection(&numbered_locks[n]);
}
void _unlock(int n)
{
    if (n >= 0 && n < 48 && numbered_init[n])
        LeaveCriticalSection(&numbered_locks[n]);
}

/* ------------------------------------------------------------------ per thread */
struct crt_thread *crt_td(void)
{
    struct crt_thread *t = (struct crt_thread *)TEBF(TEB_CRTDATA_OFF);
    if (t)
        return t;
    t = HeapAlloc(crt_heap ? crt_heap : GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *t);
    if (!t) {
        static struct crt_thread emergency;
        t = &emergency;
    }
    t->holdrand = 1;
    TEBF(TEB_CRTDATA_OFF) = (u32)t;
    return t;
}

void crt_free_td(void)
{
    struct crt_thread *t = (struct crt_thread *)TEBF(TEB_CRTDATA_OFF);
    if (!t)
        return;
    TEBF(TEB_CRTDATA_OFF) = 0;
    if (t->tmpnam_buf)
        HeapFree(crt_heap, 0, t->tmpnam_buf);
    HeapFree(crt_heap, 0, t);
}

void crt_fpu_init(void)
{
    /* the Win32 default: 53-bit precision, round to nearest, all exceptions masked */
    unsigned short cw = 0x027F;
    __asm__ volatile("fninit\n\tfldcw %0" ::"m"(cw));
}

void crt_thread_attach(void)
{
    crt_fpu_init();
}

void crt_thread_detach(void)
{
    crt_free_td();
}

/* ------------------------------------------------------------------ errno */
int *_errno(void)
{
    return (int *)(crt_teb() + TEB_ERRNO_OFF);
}

unsigned long *__doserrno(void)
{
    return &crt_td()->doserrno;
}

int *__p__errno(void) { return _errno(); }

static const struct {
    unsigned short oserr;
    unsigned char err;
} errmap[] = {
    { 1, EINVAL }, { 2, ENOENT }, { 3, ENOENT }, { 4, EMFILE }, { 5, EACCES }, { 6, EBADF }, { 7, ENOMEM },
    { 8, ENOMEM }, { 9, ENOMEM }, { 10, E2BIG }, { 11, ENOEXEC }, { 12, EINVAL }, { 13, EINVAL }, { 15, ENOENT },
    { 16, EACCES }, { 17, EXDEV }, { 18, ENOENT }, { 33, EACCES }, { 53, ENOENT }, { 65, EACCES }, { 67, ENOENT },
    { 80, EEXIST }, { 82, EACCES }, { 83, EACCES }, { 87, EINVAL }, { 89, EAGAIN }, { 108, EACCES }, { 109, EPIPE },
    { 112, ENOSPC }, { 114, EBADF }, { 124, EINVAL }, { 128, ECHILD }, { 129, ECHILD }, { 130, EBADF },
    { 131, EINVAL }, { 132, EACCES }, { 145, ENOTEMPTY }, { 158, EACCES }, { 161, ENOENT }, { 164, EAGAIN },
    { 167, EACCES }, { 183, EEXIST }, { 206, ENOENT }, { 215, EAGAIN }, { 1816, ENOMEM },
};

void _dosmaperr(unsigned long oserr)
{
    crt_td()->doserrno = oserr;
    for (unsigned i = 0; i < sizeof errmap / sizeof errmap[0]; i++)
        if (errmap[i].oserr == oserr) {
            errno = errmap[i].err;
            return;
        }
    if (oserr >= 19 && oserr <= 36)
        errno = EACCES;
    else if (oserr >= 188 && oserr <= 202)
        errno = ENOEXEC;
    else
        errno = EINVAL;
}

/* ------------------------------------------------------------------ diagnostics */
int crt_snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = crt_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

void crt_debug(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    crt_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

typedef int(WINAPI *MSGBOXA)(void *, const char *, const char *, UINT);

/* USER32 may be absent (or not loaded by this program): find MessageBoxA at
 * run time and fall back to the debug log and standard error. */
static int message_box(const char *title, const char *text, UINT style)
{
    HMODULE u = GetModuleHandleA("USER32.DLL");
    if (!u)
        u = LoadLibraryA("USER32.DLL");
    MSGBOXA mb = u ? (MSGBOXA)GetProcAddress(u, "MessageBoxA") : NULL;
    if (!mb)
        return -1;
    return mb(NULL, text, title, style);
}

static void write_stderr(const char *s)
{
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    ioinfo *io = crt_fdinfo(2);
    if (io && (io->osfile & FOPEN) && io->osfhnd != INVALID_HANDLE_VALUE)
        h = io->osfhnd;
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, s, strlen(s), &w, NULL);
    }
}

void crt_message_box_or_stderr(const char *title, const char *text)
{
    OutputDebugStringA(text);
    if (__app_type == _GUI_APP) {
        if (message_box(title, text, MB_OK | MB_ICONHAND | MB_TASKMODAL | MB_SETFOREGROUND) >= 0)
            return;
    }
    write_stderr("\r\n");
    write_stderr(text);
    write_stderr("\r\n");
}

static const char *rt_text(int num)
{
    switch (num) {
    case 2: return "R6002\r\n- floating point not loaded";
    case 8: return "R6008\r\n- not enough space for arguments";
    case 9: return "R6009\r\n- not enough space for environment";
    case 10: return "abnormal program termination";
    case 16: return "R6016\r\n- not enough space for thread data";
    case 17: return "R6017\r\n- unexpected multithread lock error";
    case 18: return "R6018\r\n- unexpected heap error";
    case 19: return "R6019\r\n- unable to open console device";
    case 24: return "R6024\r\n- not enough space for _onexit/atexit table";
    case 25: return "R6025\r\n- pure virtual function call";
    case 26: return "R6026\r\n- not enough space for stdio initialization";
    case 27: return "R6027\r\n- not enough space for lowio initialization";
    case 28: return "R6028\r\n- unable to initialize heap";
    default: return "runtime error";
    }
}

void crt_rt_error(int num, const char *msg)
{
    char text[600];
    char prog[MAX_PATH];
    if (!msg)
        msg = rt_text(num);
    if (!GetModuleFileNameA(NULL, prog, sizeof prog))
        strcpy(prog, "<program name unknown>");
    if (__app_type == _GUI_APP)
        crt_snprintf(text, sizeof text, "Runtime Error!\n\nProgram: %s\n\n%s\n", prog, msg);
    else
        crt_snprintf(text, sizeof text, "runtime error %s", msg);
    crt_message_box_or_stderr("C Runtime Library", text);
    _exit(255);
}

void _amsg_exit(int num)
{
    crt_rt_error(num, NULL);
}

void abort(void)
{
    char prog[MAX_PATH], text[600];
    if (!GetModuleFileNameA(NULL, prog, sizeof prog))
        strcpy(prog, "<program name unknown>");
    if (__app_type == _GUI_APP)
        crt_snprintf(text, sizeof text, "Runtime Error!\n\nProgram: %s\n\nabnormal program termination\n", prog);
    else
        crt_snprintf(text, sizeof text, "abnormal program termination");
    crt_message_box_or_stderr("C Runtime Library", text);
    raise(SIGABRT);
    _exit(3);
}

void _assert(const char *expr, const char *file, unsigned line)
{
    char text[1024], prog[MAX_PATH];
    if (!GetModuleFileNameA(NULL, prog, sizeof prog))
        strcpy(prog, "<program name unknown>");
    if (__app_type == _GUI_APP) {
        crt_snprintf(text, sizeof text,
                     "Assertion failed!\n\nProgram: %s\nFile: %s\nLine: %u\n\nExpression: %s\n\n"
                     "(Press Retry to debug the application - JIT must be enabled)",
                     prog, file ? file : "", line, expr ? expr : "");
        OutputDebugStringA(text);
        int r = message_box("C Runtime Library", text, MB_ABORTRETRYIGNORE | MB_ICONHAND | MB_TASKMODAL |
                            MB_SETFOREGROUND);
        if (r == IDIGNORE)
            return;
        if (r == IDRETRY) {
            DebugBreak();
            return;
        }
        raise(SIGABRT);
        _exit(3);
    }
    crt_snprintf(text, sizeof text, "Assertion failed: %s, file %s, line %u", expr ? expr : "", file ? file : "",
                 line);
    OutputDebugStringA(text);
    write_stderr(text);
    write_stderr("\r\n");
    abort();
}

int _set_error_mode(int mode)
{
    static int error_mode;
    int old = error_mode;
    if (mode >= 0 && mode <= 2)
        error_mode = mode;
    else if (mode != 3)
        return -1;
    return old;
}

/* ------------------------------------------------------------------ command line */
/* Split a command line the way the Visual C++ runtime of this era does:
 * the program name ends at a closing quote or white space and is taken
 * literally; in the arguments 2n backslashes before a quote become n and the
 * quote toggles quoting, 2n+1 become n and a literal quote, and a doubled
 * quote inside a quoted run yields one quote and closes the run. Returns
 * the number of arguments; stores them (NUL separated) when out != NULL. */
static int split_args(const char *cmd, char **argv, char *out, int *nchars)
{
    const char *p = cmd;
    int argc = 0, n = 0;
#define EMIT(ch) do { char _c = (ch); if (out) out[n] = _c; n++; } while (0)
    /* program name */
    if (argv)
        argv[argc] = out ? out + n : NULL;
    argc++;
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            EMIT(*p++);
        if (*p == '"')
            p++;
    } else {
        while (*p && *p != ' ' && *p != '\t')
            EMIT(*p++);
    }
    EMIT(0);
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (argv)
            argv[argc] = out ? out + n : NULL;
        argc++;
        int quoted = 0;
        for (;;) {
            int slashes = 0;
            while (*p == '\\') {
                p++;
                slashes++;
            }
            if (*p == '"') {
                for (int i = 0; i < slashes / 2; i++)
                    EMIT('\\');
                if (slashes & 1) {
                    EMIT('"');
                    p++;
                    continue;
                }
                if (quoted && p[1] == '"') {
                    EMIT('"');
                    p += 2;
                    quoted = 0;
                    continue;
                }
                quoted = !quoted;
                p++;
                continue;
            }
            for (int i = 0; i < slashes; i++)
                EMIT('\\');
            if (!*p || (!quoted && (*p == ' ' || *p == '\t')))
                break;
            EMIT(*p++);
        }
        EMIT(0);
    }
#undef EMIT
    if (nchars)
        *nchars = n;
    return argc;
}

static int has_wild(const char *s)
{
    for (; *s; s++)
        if (*s == '*' || *s == '?')
            return 1;
    return 0;
}

/* argument i of the raw command line was quoted: wildcards stay literal */
static int arg_was_quoted(const char *cmd, int index)
{
    const char *p = cmd;
    int i = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            p++;
        if (*p)
            p++;
    } else
        while (*p && *p != ' ' && *p != '\t')
            p++;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            return 0;
        i++;
        int q = 0, anyq = 0;
        while (*p && (q || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') {
                q = !q;
                anyq = 1;
            }
            p++;
        }
        if (i == index)
            return anyq;
    }
}

static void build_argv(int wild)
{
    const char *cmd = _acmdln ? _acmdln : "";
    int nchars = 0;
    int argc = split_args(cmd, NULL, NULL, &nchars);
    char **argv = HeapAlloc(crt_heap, 0, (argc + 1) * sizeof(char *) + nchars + 1);
    if (!argv)
        crt_rt_error(8, NULL);
    char *strs = (char *)(argv + argc + 1);
    split_args(cmd, argv, strs, NULL);
    argv[argc] = NULL;
    if (wild) {
        /* expand unquoted wildcard arguments against the file system */
        int cap = argc + 16, n = 0;
        char **nv = HeapAlloc(crt_heap, 0, (cap + 1) * sizeof(char *));
        if (!nv)
            crt_rt_error(8, NULL);
        for (int i = 0; i < argc; i++) {
            int added = 0;
            if (i > 0 && has_wild(argv[i]) && !arg_was_quoted(cmd, i)) {
                WIN32_FIND_DATAA fd;
                HANDLE h = FindFirstFileA(argv[i], &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    int dirlen = 0;
                    for (int k = 0; argv[i][k]; k++)
                        if (argv[i][k] == '\\' || argv[i][k] == '/' || argv[i][k] == ':')
                            dirlen = k + 1;
                    do {
                        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
                            continue;
                        if (n + 1 >= cap) {
                            cap *= 2;
                            nv = HeapReAlloc(crt_heap, 0, nv, (cap + 1) * sizeof(char *));
                            if (!nv)
                                crt_rt_error(8, NULL);
                        }
                        char *s = HeapAlloc(crt_heap, 0, dirlen + strlen(fd.cFileName) + 1);
                        if (!s)
                            crt_rt_error(8, NULL);
                        memcpy(s, argv[i], dirlen);
                        strcpy(s + dirlen, fd.cFileName);
                        nv[n++] = s;
                        added++;
                    } while (FindNextFileA(h, &fd));
                    FindClose(h);
                }
            }
            if (!added) {
                if (n + 1 >= cap) {
                    cap *= 2;
                    nv = HeapReAlloc(crt_heap, 0, nv, (cap + 1) * sizeof(char *));
                    if (!nv)
                        crt_rt_error(8, NULL);
                }
                nv[n++] = argv[i];
            }
        }
        nv[n] = NULL;
        argv = nv;
        argc = n;
    }
    __argc = argc;
    __argv = argv;
}

static void build_wargv(void)
{
    wchar_t **wv = HeapAlloc(crt_heap, 0, (__argc + 1) * sizeof(wchar_t *));
    if (!wv)
        crt_rt_error(8, NULL);
    for (int i = 0; i < __argc; i++)
        wv[i] = crt_a2w_alloc(__argv[i]);
    wv[__argc] = NULL;
    __wargv = wv;
}

static void build_environ(void)
{
    char *block = GetEnvironmentStrings();
    int n = 0;
    if (block)
        for (char *p = block; *p; p += strlen(p) + 1)
            if (*p != '=')
                n++;
    char **env = HeapAlloc(crt_heap, 0, (n + 1) * sizeof(char *));
    if (!env)
        crt_rt_error(9, NULL);
    int i = 0;
    if (block) {
        for (char *p = block; *p; p += strlen(p) + 1) {
            if (*p == '=')
                continue;
            env[i] = HeapAlloc(crt_heap, 0, strlen(p) + 1);
            if (!env[i])
                crt_rt_error(9, NULL);
            strcpy(env[i], p);
            i++;
        }
        FreeEnvironmentStringsA(block);
    }
    env[i] = NULL;
    _environ = env;
    __initenv = env;
}

char *crt_w2a_alloc(const wchar_t *w)
{
    if (!w)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0)
        n = wcslen(w) + 1;
    char *a = malloc(n);
    if (!a)
        return NULL;
    if (WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL) <= 0) {
        int i = 0;
        for (; w[i]; i++)
            a[i] = w[i] < 256 ? (char)w[i] : '?';
        a[i] = 0;
    }
    return a;
}

wchar_t *crt_a2w_alloc(const char *a)
{
    if (!a)
        return NULL;
    int n = MultiByteToWideChar(CP_ACP, 0, a, -1, NULL, 0);
    if (n <= 0)
        n = strlen(a) + 1;
    wchar_t *w = malloc(n * sizeof(wchar_t));
    if (!w)
        return NULL;
    if (MultiByteToWideChar(CP_ACP, 0, a, -1, w, n) <= 0) {
        int i = 0;
        for (; a[i]; i++)
            w[i] = (unsigned char)a[i];
        w[i] = 0;
    }
    return w;
}

void crt_build_wenviron(void)
{
    EnterCriticalSection(&crt_lock_env);
    if (!_wenviron) {
        int n = 0;
        while (_environ && _environ[n])
            n++;
        wchar_t **w = malloc((n + 1) * sizeof(wchar_t *));
        if (w) {
            for (int i = 0; i < n; i++)
                w[i] = crt_a2w_alloc(_environ[i]);
            w[n] = NULL;
            _wenviron = w;
            if (!__winitenv)
                __winitenv = w;
        }
    }
    LeaveCriticalSection(&crt_lock_env);
}

typedef struct {
    int newmode;
} startupinfo_t;

int _set_new_mode(int mode);

int __getmainargs(int *argc, char ***argv, char ***envp, int dowildcard, startupinfo_t *si)
{
    if (dowildcard && !args_wild) {
        args_wild = 1;
        build_argv(1);
    }
    if (si && si->newmode)
        _set_new_mode(si->newmode);
    *argc = __argc;
    *argv = __argv;
    *envp = _environ;
    return 0;
}

int __wgetmainargs(int *argc, wchar_t ***argv, wchar_t ***envp, int dowildcard, startupinfo_t *si)
{
    if (dowildcard && !args_wild) {
        args_wild = 1;
        build_argv(1);
        __wargv = NULL;
    }
    if (!__wargv)
        build_wargv();
    crt_build_wenviron();
    if (si && si->newmode)
        _set_new_mode(si->newmode);
    *argc = __argc;
    *argv = __wargv;
    *envp = _wenviron;
    return 0;
}

void __set_app_type(int type)
{
    __app_type = type;
}

void __setusermatherr(int (*f)(void *));

/* accessors used by programs that import data through functions */
int *__p___argc(void) { return &__argc; }
char ***__p___argv(void) { return &__argv; }
wchar_t ***__p___wargv(void)
{
    if (!__wargv)
        build_wargv();
    return &__wargv;
}
char ***__p__environ(void) { return &_environ; }
wchar_t ***__p__wenviron(void)
{
    crt_build_wenviron();
    return &_wenviron;
}
char ***__p___initenv(void) { return &__initenv; }
wchar_t ***__p___winitenv(void) { return &__winitenv; }
char **__p__acmdln(void) { return &_acmdln; }
wchar_t **__p__wcmdln(void) { return &_wcmdln; }
char **__p__pgmptr(void) { return &_pgmptr; }
wchar_t **__p__wpgmptr(void) { return &_wpgmptr; }
int *__p__fmode(void) { return &_fmode; }
int *__p__commode(void) { return &_commode; }
unsigned int *__p__osver(void) { return &_osver; }
unsigned int *__p__winver(void) { return &_winver; }
unsigned int *__p__winmajor(void) { return &_winmajor; }
unsigned int *__p__winminor(void) { return &_winminor; }
int *__p___mb_cur_max(void) { return &__mb_cur_max; }
FILE *__p__iob(void) { return _iob; }
unsigned int *__p___lc_codepage(void) { return &__lc_codepage; }
unsigned int *__p___lc_collate_cp(void) { return &__lc_collate_cp; }
unsigned long *__p___lc_handle(void) { return __lc_handle; }
int *__p__dowildcard(void) { return &_dowildcard; }

int _get_osfhandle_dummy(void);

/* ------------------------------------------------------------------ exit */
void _initterm(PVFV *start, PVFV *end)
{
    for (; start < end; start++)
        if (*start)
            (*start)();
}

int _initterm_e(PIFV *start, PIFV *end)
{
    for (; start < end; start++)
        if (*start) {
            int r = (*start)();
            if (r)
                return r;
        }
    return 0;
}

typedef int(CDECL *onexit_t)(void);

onexit_t _onexit(onexit_t f)
{
    EnterCriticalSection(&crt_lock_exit);
    if (onexit_end >= onexit_cap) {
        int cap = onexit_cap - onexit_begin;
        int used = onexit_end - onexit_begin;
        int ncap = cap ? cap * 2 : 32;
        PVFV *nb = onexit_begin ? HeapReAlloc(crt_heap, 0, onexit_begin, ncap * sizeof(PVFV))
                                : HeapAlloc(crt_heap, 0, ncap * sizeof(PVFV));
        if (!nb) {
            LeaveCriticalSection(&crt_lock_exit);
            return NULL;
        }
        onexit_begin = nb;
        onexit_end = nb + used;
        onexit_cap = nb + ncap;
    }
    *onexit_end++ = (PVFV)f;
    LeaveCriticalSection(&crt_lock_exit);
    return f;
}

int atexit(PVFV f)
{
    return _onexit((onexit_t)f) ? 0 : -1;
}

/* a DLL built against this runtime keeps its own list; we only grow it */
onexit_t __dllonexit(onexit_t f, PVFV **pbegin, PVFV **pend)
{
    EnterCriticalSection(&crt_lock_exit);
    PVFV *b = *pbegin, *e = *pend;
    size_t used = e - b;
    size_t cap = b ? _msize(b) / sizeof(PVFV) : 0;
    if (used + 1 > cap) {
        size_t ncap = cap < 16 ? 32 : cap * 2;
        PVFV *nb = b ? realloc(b, ncap * sizeof(PVFV)) : malloc(ncap * sizeof(PVFV));
        if (!nb) {
            LeaveCriticalSection(&crt_lock_exit);
            return NULL;
        }
        b = nb;
        e = nb + used;
    }
    *e++ = (PVFV)f;
    *pbegin = b;
    *pend = e;
    LeaveCriticalSection(&crt_lock_exit);
    return f;
}

static void run_exit_list(void)
{
    for (;;) {
        EnterCriticalSection(&crt_lock_exit);
        if (!onexit_begin || onexit_end <= onexit_begin) {
            LeaveCriticalSection(&crt_lock_exit);
            break;
        }
        PVFV f = *--onexit_end;
        LeaveCriticalSection(&crt_lock_exit);
        if (f)
            f();
    }
}

static void doexit(int code, int quick, int retcaller)
{
    EnterCriticalSection(&crt_lock_exit);
    exiting = 1;
    int first = !exit_done;
    exit_done = 1;
    LeaveCriticalSection(&crt_lock_exit);
    if (!quick && first) {
        run_exit_list();
        crt_stdio_term();
    }
    if (retcaller)
        return;
    ExitProcess(code);
}

void exit(int code)
{
    doexit(code, 0, 0);
    for (;;)
        ;
}

void _exit(int code)
{
    doexit(code, 1, 0);
    for (;;)
        ;
}

void _cexit(void) { doexit(0, 0, 1); }
void _c_exit(void) { doexit(0, 1, 1); }

/* ------------------------------------------------------------------ DllMain */
static void init_version(void)
{
    DWORD v = GetVersion();
    _winminor = (v >> 8) & 0xFF;
    _winmajor = v & 0xFF;
    _winver = (_winmajor << 8) + _winminor;
    _osver = (v >> 16) & 0xFFFF;
    OSVERSIONINFOA vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    _osplatform = GetVersionExA(&vi) ? vi.dwPlatformId : 1;
}

extern double _HUGE;

BOOL WINAPI DllMain(HMODULE inst, DWORD reason, void *reserved)
{
    switch (reason) {
    case 1: {   /* process attach */
        crt_self = inst;
        crt_heap = HeapCreate(0, 0x10000, 0);
        if (!crt_heap)
            crt_heap = GetProcessHeap();
        crt_locks_init();
        crt_fpu_init();
        init_version();
        _acmdln = GetCommandLineA();
        _wcmdln = GetCommandLineW();
        char path[MAX_PATH];
        if (!GetModuleFileNameA(NULL, path, sizeof path))
            path[0] = 0;
        _pgmptr = HeapAlloc(crt_heap, 0, strlen(path) + 1);
        if (_pgmptr)
            strcpy(_pgmptr, path);
        _wpgmptr = crt_a2w_alloc(path);
        build_environ();
        build_argv(0);
        crt_lowio_init();
        crt_stdio_init();
        return TRUE;
    }
    case 2:     /* thread attach */
        crt_thread_attach();
        return TRUE;
    case 3:     /* thread detach */
        crt_thread_detach();
        return TRUE;
    case 0:     /* process detach: ExitProcess called without exit() */
        if (!exit_done) {
            exit_done = 1;
            run_exit_list();
            crt_stdio_term();
        }
        return TRUE;
    }
    return TRUE;
}
