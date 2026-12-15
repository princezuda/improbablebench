/* Signals and the startup exception filter, locale, console I/O, and the
 * C side of the 64-bit arithmetic helpers. */
#include "crt.h"

/* ------------------------------------------------------------------ 64-bit arithmetic */
s64 crt_i64_div(s64 a, s64 b) { return a / b; }
s64 crt_i64_rem(s64 a, s64 b) { return a % b; }
s64 crt_i64_mul(s64 a, s64 b) { return a * b; }
u64 crt_u64_div(u64 a, u64 b) { return a / b; }
u64 crt_u64_rem(u64 a, u64 b) { return a % b; }

/* ------------------------------------------------------------------ signals */
#define NSIG 23
static sighandler_t sig_action[NSIG];
static int ctrl_installed;

static int valid_sig(int s)
{
    return s == SIGINT || s == SIGILL || s == SIGFPE || s == SIGSEGV || s == SIGTERM || s == SIGBREAK ||
           s == SIGABRT;
}

static BOOL WINAPI ctrl_handler(DWORD ev)
{
    int sig = ev == CTRL_C_EVENT ? SIGINT : ev == CTRL_BREAK_EVENT ? SIGBREAK : 0;
    if (!sig)
        return FALSE;
    sighandler_t h = sig_action[sig];
    if (h == SIG_DFL)
        return FALSE;
    if (h == SIG_IGN)
        return TRUE;
    sig_action[sig] = SIG_DFL;
    h(sig);
    return TRUE;
}

sighandler_t signal(int sig, sighandler_t f)
{
    if (!valid_sig(sig) || f == SIG_ERR) {
        errno = EINVAL;
        return SIG_ERR;
    }
    if ((sig == SIGINT || sig == SIGBREAK) && !ctrl_installed) {
        ctrl_installed = 1;
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
    }
    sighandler_t old = sig_action[sig];
    sig_action[sig] = f;
    return old;
}

#define _FPE_INVALID 0x81
#define _FPE_DENORMAL 0x82
#define _FPE_ZERODIVIDE 0x83
#define _FPE_OVERFLOW 0x84
#define _FPE_UNDERFLOW 0x85
#define _FPE_INEXACT 0x86
#define _FPE_STACKOVERFLOW 0x8A
#define _FPE_EXPLICITGEN 0x8C

typedef void(CDECL *fpehandler_t)(int, int);

int raise(int sig)
{
    if (!valid_sig(sig)) {
        errno = EINVAL;
        return -1;
    }
    sighandler_t h = sig_action[sig];
    if (h == SIG_IGN)
        return 0;
    if (h == SIG_DFL)
        _exit(3);
    sig_action[sig] = SIG_DFL;
    if (sig == SIGFPE) {
        crt_td()->fpecode = _FPE_EXPLICITGEN;
        ((fpehandler_t)h)(SIGFPE, _FPE_EXPLICITGEN);
    } else
        h(sig);
    return 0;
}

void **__pxcptinfoptrs(void) { return (void **)&crt_td()->xcptinfo; }

/* filter around main() in the startup code: route faults to signal() handlers */
int _XcptFilter(unsigned long code, EXCEPTION_POINTERS *ep)
{
    int sig = 0, fpe = 0;
    switch (code) {
    case STATUS_ACCESS_VIOLATION: sig = SIGSEGV; break;
    case STATUS_ILLEGAL_INSTRUCTION:
    case STATUS_PRIVILEGED_INSTRUCTION: sig = SIGILL; break;
    case STATUS_FLOAT_DENORMAL_OPERAND: sig = SIGFPE; fpe = _FPE_DENORMAL; break;
    case STATUS_FLOAT_DIVIDE_BY_ZERO: sig = SIGFPE; fpe = _FPE_ZERODIVIDE; break;
    case STATUS_FLOAT_INEXACT_RESULT: sig = SIGFPE; fpe = _FPE_INEXACT; break;
    case STATUS_FLOAT_INVALID_OPERATION: sig = SIGFPE; fpe = _FPE_INVALID; break;
    case STATUS_FLOAT_OVERFLOW: sig = SIGFPE; fpe = _FPE_OVERFLOW; break;
    case STATUS_FLOAT_STACK_CHECK: sig = SIGFPE; fpe = _FPE_STACKOVERFLOW; break;
    case STATUS_FLOAT_UNDERFLOW: sig = SIGFPE; fpe = _FPE_UNDERFLOW; break;
    }
    sighandler_t h = sig ? sig_action[sig] : SIG_DFL;
    if (h == SIG_DFL)
        return UnhandledExceptionFilter(ep);
    if (h == SIG_IGN)
        return EXCEPTION_CONTINUE_EXECUTION;
    sig_action[sig] = SIG_DFL;
    struct crt_thread *t = crt_td();
    EXCEPTION_POINTERS *old = t->xcptinfo;
    t->xcptinfo = ep;
    if (sig == SIGFPE) {
        int oldcode = t->fpecode;
        t->fpecode = fpe;
        __asm__ volatile("fnclex");
        ((fpehandler_t)h)(SIGFPE, fpe);
        t->fpecode = oldcode;
    } else
        h(sig);
    t->xcptinfo = old;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* ------------------------------------------------------------------ locale */
#define LC_ALL 0
#define LC_MAX 5
static char locale_name[LC_MAX + 1][64] = { "C", "C", "C", "C", "C", "C" };
static const char *system_locale = "English_United States.1252";

static int acceptable_locale(const char *l)
{
    if (!*l || !strcmp(l, "C") || !_stricmp(l, "POSIX") || !_strnicmp(l, "English", 7) ||
        !_strnicmp(l, "american", 8) || !_stricmp(l, "us") || !_stricmp(l, "usa") || !_stricmp(l, ".ACP") ||
        !_stricmp(l, ".OCP") || !_stricmp(l, ".1252") || !_strnicmp(l, "en", 2))
        return 1;
    return 0;
}

char *setlocale(int cat, const char *loc)
{
    static char composite[400];
    if (cat < 0 || cat > LC_MAX)
        return NULL;
    if (loc) {
        if (!acceptable_locale(loc))
            return NULL;
        const char *name = !strcmp(loc, "C") || !_stricmp(loc, "POSIX") ? "C" : system_locale;
        if (cat == LC_ALL)
            for (int i = 0; i <= LC_MAX; i++)
                strcpy(locale_name[i], name);
        else {
            strcpy(locale_name[cat], name);
            strcpy(locale_name[0], name);
            for (int i = 1; i <= LC_MAX; i++)
                if (strcmp(locale_name[i], name))
                    strcpy(locale_name[0], "");
        }
    }
    if (cat == LC_ALL && !locale_name[0][0]) {
        static const char *const names[] = { "", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY", "LC_NUMERIC", "LC_TIME" };
        composite[0] = 0;
        for (int i = 1; i <= LC_MAX; i++) {
            if (i > 1)
                strcat(composite, ";");
            strcat(composite, names[i]);
            strcat(composite, "=");
            strcat(composite, locale_name[i]);
        }
        return composite;
    }
    return locale_name[cat];
}

wchar_t *_wsetlocale(int cat, const wchar_t *loc)
{
    static wchar_t wbuf[400];
    char *a = loc ? crt_w2a_alloc(loc) : NULL;
    char *r = setlocale(cat, a);
    free(a);
    if (!r)
        return NULL;
    int i = 0;
    for (; r[i] && i < 399; i++)
        wbuf[i] = (unsigned char)r[i];
    wbuf[i] = 0;
    return wbuf;
}

struct lconv {
    char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point,
        *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space, p_sign_posn,
        n_sign_posn;
};

static struct lconv c_lconv = { ".", "", "", "", "", "", "", "", "", "", 127, 127, 127, 127, 127, 127, 127, 127 };

struct lconv *localeconv(void) { return &c_lconv; }
unsigned int ___lc_codepage_func(void) { return 0; }
unsigned int ___lc_collate_cp_func(void) { return 0; }
unsigned long *___lc_handle_func(void) { extern unsigned long __lc_handle[6]; return __lc_handle; }
int ___mb_cur_max_func(void) { return __mb_cur_max; }

/* helpers the C++ library imports from the runtime */
int __crtLCMapStringA(DWORD lcid, DWORD flags, const char *src, int n, char *dst, int dn, int cp, BOOL err)
{
    return LCMapStringA(lcid, flags, src, n, dst, dn);
}
int __crtCompareStringA(DWORD lcid, DWORD flags, const char *a, int an, const char *b, int bn, int cp)
{
    return CompareStringA(lcid, flags, a, an, b, bn);
}
BOOL __crtGetStringTypeA(DWORD type, const char *s, int n, WORD *out, int cp, DWORD lcid, BOOL err)
{
    return GetStringTypeA(lcid, type, s, n, out);
}

/* ------------------------------------------------------------------ console */
static HANDLE con_in = INVALID_HANDLE_VALUE, con_out = INVALID_HANDLE_VALUE;
static int ungot = EOF;
static int pending_ext = -1;

static HANDLE cin(void)
{
    if (con_in == INVALID_HANDLE_VALUE) {
        con_in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                             OPEN_EXISTING, 0, NULL);
        if (con_in == INVALID_HANDLE_VALUE)
            con_in = GetStdHandle(STD_INPUT_HANDLE);
    }
    return con_in;
}

static HANDLE cout(void)
{
    if (con_out == INVALID_HANDLE_VALUE) {
        con_out = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
                              NULL);
        if (con_out == INVALID_HANDLE_VALUE)
            con_out = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    return con_out;
}

/* extended keys come back as 0 or 0xE0 followed by the scan code */
static int ext_prefix(WORD vk)
{
    switch (vk) {
    case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x28:
    case 0x2D: case 0x2E:
        return 0xE0;
    }
    if (vk >= 0x70 && vk <= 0x7B)   /* F1-F12 */
        return 0;
    return -1;
}

static int key_from_record(const INPUT_RECORD *r, int *second)
{
    if (r->EventType != KEY_EVENT || !r->Event.KeyEvent.bKeyDown)
        return -1;
    unsigned char c = (unsigned char)r->Event.KeyEvent.uChar.AsciiChar;
    if (c) {
        *second = -1;
        return c;
    }
    int p = ext_prefix(r->Event.KeyEvent.wVirtualKeyCode);
    if (p < 0)
        return -1;
    *second = r->Event.KeyEvent.wVirtualScanCode & 0xFF;
    return p;
}

int _getch(void)
{
    if (ungot != EOF) {
        int c = ungot;
        ungot = EOF;
        return c;
    }
    if (pending_ext >= 0) {
        int c = pending_ext;
        pending_ext = -1;
        return c;
    }
    HANDLE h = cin();
    DWORD mode = 0;
    int have_mode = GetConsoleMode(h, &mode);
    if (have_mode)
        SetConsoleMode(h, 0);
    int result = EOF;
    for (;;) {
        INPUT_RECORD r;
        DWORD n = 0;
        if (!ReadConsoleInputA(h, &r, 1, &n) || !n)
            break;
        int second;
        int c = key_from_record(&r, &second);
        if (c < 0)
            continue;
        if (second >= 0)
            pending_ext = second;
        result = c;
        break;
    }
    if (have_mode)
        SetConsoleMode(h, mode);
    return result;
}

int _putch(int c)
{
    char ch = (char)c;
    DWORD w;
    return WriteConsoleA(cout(), &ch, 1, &w, NULL) && w == 1 ? (c & 0xFF) : EOF;
}

int _getche(void)
{
    int c = _getch();
    if (c != EOF && c != 0 && c != 0xE0)
        _putch(c);
    return c;
}

int _ungetch(int c)
{
    if (c == EOF || ungot != EOF)
        return EOF;
    ungot = c & 0xFF;
    return ungot;
}

int _kbhit(void)
{
    if (ungot != EOF || pending_ext >= 0)
        return 1;
    HANDLE h = cin();
    DWORD n = 0;
    if (!GetNumberOfConsoleInputEvents(h, &n) || !n)
        return 0;
    INPUT_RECORD recs[64];
    if (n > 64)
        n = 64;
    DWORD got = 0;
    if (!PeekConsoleInputA(h, recs, n, &got))
        return 0;
    for (DWORD i = 0; i < got; i++) {
        int second;
        if (key_from_record(&recs[i], &second) >= 0)
            return 1;
    }
    return 0;
}

int _cputs(const char *s)
{
    DWORD w;
    size_t n = strlen(s);
    return WriteConsoleA(cout(), s, n, &w, NULL) && w == n ? 0 : -1;
}

int _cprintf(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int r = crt_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    DWORD w;
    int n = r < (int)sizeof buf ? r : (int)sizeof buf - 1;
    WriteConsoleA(cout(), buf, n, &w, NULL);
    return r;
}

char *_cgets(char *buf)
{
    int max = (unsigned char)buf[0];
    HANDLE h = cin();
    DWORD mode = 0;
    int have_mode = GetConsoleMode(h, &mode);
    if (have_mode)
        SetConsoleMode(h, ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    char tmp[260];
    DWORD n = 0;
    if (!ReadConsoleA(h, tmp, max + 2 < 258 ? max + 2 : 258, &n, NULL))
        n = 0;
    if (have_mode)
        SetConsoleMode(h, mode);
    while (n && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r'))
        n--;
    if ((int)n > max - 1 && max > 0)
        n = max - 1;
    memcpy(buf + 2, tmp, n);
    buf[2 + n] = 0;
    buf[1] = (char)n;
    return buf + 2;
}

int _cscanf(const char *fmt, ...)
{
    char buf[258];
    buf[0] = (char)255;
    char *line = _cgets(buf);
    va_list ap;
    va_start(ap, fmt);
    extern int vsscanf(const char *, const char *, va_list);
    int r = vsscanf(line, fmt, ap);
    va_end(ap);
    return r;
}

wint_t _getwch(void)
{
    int c = _getch();
    return c == EOF ? WEOF : (wint_t)c;
}

wint_t _getwche(void)
{
    int c = _getche();
    return c == EOF ? WEOF : (wint_t)c;
}

wint_t _putwch(wchar_t c) { return _putch(c < 256 ? c : '?') == EOF ? WEOF : c; }

/* ------------------------------------------------------------------ errno accessors */
int _get_errno(int *v)
{
    if (!v)
        return EINVAL;
    *v = errno;
    return 0;
}
int _set_errno(int v)
{
    errno = v;
    return 0;
}
int _get_doserrno(unsigned long *v)
{
    if (!v)
        return EINVAL;
    *v = crt_td()->doserrno;
    return 0;
}
