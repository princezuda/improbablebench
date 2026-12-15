/* ∞ Prompt: start-up, the interactive loop, the prompt string and the
 * DOS log. Every command line that runs is written to DOS.LOG. */
#include "prompt.h"
#undef MB_RIGHT
#undef MOD_SHIFT
#undef MOD_ALT
#include "infsys.h"

#define LOG_CHANNEL_DOS 2

HANDLE g_in, g_out, g_err;
int g_errorlevel;
int g_echo = 1;
volatile LONG g_break;
int g_exit;
int g_verify, g_breakon;
char g_exe[MAX_PATH];
char g_dcwd[26][MAX_PATH];
struct batch *g_batch;

/* ------------------------------------------------------------------ output */
void out(const char *s) { h_puts(g_out, s); }
void out_nl(void) { h_puts(g_out, "\r\n"); }

void outf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    h_vprintf(g_out, fmt, ap);
    va_end(ap);
}

void errf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    h_vprintf(g_err, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ DOS log */
void log_command(const char *line)
{
    char buf[600], cwd[MAX_PATH];
    if (!GetCurrentDirectoryA(sizeof cwd, cwd))
        c_strcpy(cwd, "?");
    rtl_snprintf(buf, sizeof buf, "%s>%s%s", cwd, g_batch ? " [batch] " : "", line);
    unsigned args[12] = { LOG_CHANNEL_DOS, (unsigned)buf };
    unsigned r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(SYS_DEBUG_PRINT), "d"(args) : "memory", "ecx");
    (void)r;
}

/* ------------------------------------------------------------------ prompt */
void print_prompt(void)
{
    char p[256], o[1024], cwd[MAX_PATH];
    if (!GetEnvironmentVariableA("PROMPT", p, sizeof p) || !p[0])
        c_strcpy(p, "$P$G");
    int k = 0;
    for (const char *s = p; *s && k < (int)sizeof o - 300; s++) {
        if (*s != '$') {
            o[k++] = *s;
            continue;
        }
        s++;
        if (!*s)
            break;
        SYSTEMTIME st;
        switch (c_toupper((u8)*s)) {
        case 'P':
            if (!GetCurrentDirectoryA(sizeof cwd, cwd))
                c_strcpy(cwd, "Current drive is no longer valid");
            for (const char *c = cwd; *c; c++)
                o[k++] = *c;
            break;
        case 'N':
            GetCurrentDirectoryA(sizeof cwd, cwd);
            o[k++] = cwd[0];
            break;
        case 'G': o[k++] = '>'; break;
        case 'L': o[k++] = '<'; break;
        case 'B': o[k++] = '|'; break;
        case 'Q': o[k++] = '='; break;
        case 'S': o[k++] = ' '; break;
        case 'A': o[k++] = '&'; break;
        case 'C': o[k++] = '('; break;
        case 'F': o[k++] = ')'; break;
        case '$': o[k++] = '$'; break;
        case 'E': o[k++] = 27; break;
        case 'H': o[k++] = 8; break;
        case '_': o[k++] = '\r'; o[k++] = '\n'; break;
        case 'V':
            k += rtl_snprintf(o + k, 64, "Infinity 95 [Version %s]", PROMPT_VERSION);
            break;
        case 'T':
            GetLocalTime(&st);
            k += rtl_snprintf(o + k, 32, "%2d:%02d:%02d.%02d", st.wHour, st.wMinute, st.wSecond,
                              st.wMilliseconds / 10);
            break;
        case 'D': {
            static const char *days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
            GetLocalTime(&st);
            k += rtl_snprintf(o + k, 32, "%s %02d-%02d-%04d", days[st.wDayOfWeek % 7], st.wMonth, st.wDay, st.wYear);
            break;
        }
        default:
            break;
        }
    }
    o[k] = 0;
    out(o);
}

/* ------------------------------------------------------------------ questions */
static HANDLE console_input(void)
{
    /* questions always go to the keyboard, even when stdin is redirected */
    if (is_console(g_in))
        return g_in;
    HANDLE h = CreateFileA("CONIN$", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    return is_console(h) ? h : g_in;
}

int ask_yn(const char *question, const char *choices)
{
    HANDLE in = console_input();
    for (;;) {
        out(question);
        int k = read_key(in);
        if (!k) {
            out_nl();
            return c_toupper((u8)choices[0]);
        }
        for (const char *c = choices; *c; c++)
            if (c_toupper((u8)*c) == k) {
                char e[4] = { (char)k, '\r', '\n', 0 };
                out(e);
                return k;
            }
        out_nl();
    }
}

int pause_key(void)
{
    out("Press any key to continue . . .");
    int k = read_key(console_input());
    out_nl();
    return k;
}

/* ------------------------------------------------------------------ input */
static struct lreader stdin_reader;

/* -1 end of input, -2 interrupted by Ctrl+C */
static int read_command(char *buf, int max)
{
    if (is_console(g_in)) {
        int k = 0;
        for (;;) {
            char tmp[256];
            DWORD got = 0;
            if (!ReadConsoleA(g_in, tmp, sizeof tmp, &got, NULL)) {
                if (GetLastError() == 995)
                    return -2;
                return k ? k : -1;
            }
            if (!got)
                return k ? k : -1;
            for (DWORD i = 0; i < got; i++) {
                if (tmp[i] == '\n') {
                    buf[k] = 0;
                    c_rtrim(buf);
                    return (int)strlen(buf);
                }
                if (tmp[i] != '\r' && k < max - 1)
                    buf[k++] = tmp[i];
            }
        }
    }
    stdin_reader.h = g_in;
    int n = lr_getline(&stdin_reader, buf, max, NULL);
    if (n >= 0) {
        out(buf);       /* show what was read, as if typed */
        out_nl();
    }
    return n;
}

static BOOL WINAPI on_ctrl(DWORD ev)
{
    if (ev == CTRL_C_EVENT || ev == CTRL_BREAK_EVENT) {
        InterlockedExchange((LONG *)&g_break, 1);
        return TRUE;        /* the interpreter survives; the running child does not */
    }
    return FALSE;
}

/* ------------------------------------------------------------------ start-up */
static void init_dirs(void)
{
    for (int d = 0; d < 26; d++)
        rtl_snprintf(g_dcwd[d], MAX_PATH, "%c:\\", 'A' + d);
    char cwd[MAX_PATH];
    if (GetCurrentDirectoryA(sizeof cwd, cwd) && c_isalpha(cwd[0])) {
        char fixed[MAX_PATH];
        full_path(cwd, fixed);
        c_strlcpy(g_dcwd[c_toupper(fixed[0]) - 'A'], fixed, MAX_PATH);
        SetCurrentDirectoryA(fixed);
    }
}

static void init_env(void)
{
    char v[MAX_PATH];
    if (!GetEnvironmentVariableA("COMSPEC", v, sizeof v))
        SetEnvironmentVariableA("COMSPEC", g_exe);
    if (!GetEnvironmentVariableA("PROMPT", v, sizeof v))
        SetEnvironmentVariableA("PROMPT", "$p$g");
    if (!GetEnvironmentVariableA("PATHEXT", v, sizeof v))
        SetEnvironmentVariableA("PATHEXT", ".COM;.EXE;.BAT");
}

/* PROMPT.EXE /RUN "program" args: kernel32 hands us batch files and DOS
 * programs started with CreateProcess */
static int run_mode(const char *rest)
{
    char path[MAX_PATH];
    const char *args = next_word(rest, path, sizeof path);
    args = c_skipws(args);
    int l = (int)strlen(path);
    if (l > 4 && !c_stricmp(path + l - 4, ".BAT")) {
        batch_start(path, args, 0);
        batch_run_all();
        return g_errorlevel;
    }
    static const char *hosts[] = { "C:\\INFINITY\\SYSTEM\\DOSWIN.EXE", "C:\\INFINITY\\DOSWIN.EXE", NULL };
    for (int i = 0; hosts[i]; i++)
        if (file_exists(hosts[i])) {
            char a[LINE_MAX_P];
            rtl_snprintf(a, sizeof a, "\"%s\" %s", path, args);
            run_program(hosts[i], "DOSWIN.EXE", a, 1, 0);
            return g_errorlevel;
        }
    errf("%s is an MS-DOS program; the DOS virtual machine (DOSWIN.EXE) is not installed.\r\n", base_name(path));
    return 1;
}

static void banner(void)
{
    out("\r\nInfinity 95 \xEC Prompt\r\n\r\n");
}

static void interactive(void)
{
    char line[LINE_MAX_P];
    int blank_before = 0;
    for (;;) {
        if (g_exit)
            break;
        if (blank_before)
            out_nl();
        if (g_echo)
            print_prompt();
        InterlockedExchange((LONG *)&g_break, 0);
        int n = read_command(line, sizeof line);
        if (n == -2) {
            blank_before = 0;       /* the console already echoed ^C and a new line */
            continue;
        }
        if (n < 0)
            break;
        char *s = c_skipws(line);
        if (!*s) {
            blank_before = 0;
            continue;
        }
        process_line(s, 0);
        batch_run_all();
        blank_before = 1;
    }
}

int main(int argc, char **argv, char **envp)
{
    GetModuleFileNameA(NULL, g_exe, sizeof g_exe);
    g_in = GetStdHandle(STD_INPUT_HANDLE);
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_err = GetStdHandle(STD_ERROR_HANDLE);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    init_env();
    init_dirs();

    /* switches: /C command, /K command, /RUN program; the rest are accepted and ignored */
    const char *cl = GetCommandLineA();
    char tok[MAX_PATH];
    const char *p = next_word(cl, tok, sizeof tok);     /* our own name */
    int mode = 0;       /* 0 interactive, 'C', 'K', 'R' */
    const char *rest = "";
    for (;;) {
        p = c_skipws(p);
        if (!*p)
            break;
        if (p[0] == '/' && (p[1] == 'C' || p[1] == 'c' || p[1] == 'K' || p[1] == 'k') &&
            (!p[2] || p[2] == ' ' || p[2] == '\t' || p[2] == '"')) {
            mode = c_toupper(p[1]);
            rest = c_skipws(p + 2);
            break;
        }
        if (!c_strnicmp(p, "/RUN", 4) && (!p[4] || p[4] == ' ')) {
            mode = 'R';
            rest = c_skipws(p + 4);
            break;
        }
        p = next_word(p, tok, sizeof tok);   /* /E:nnnn, /P, /Y, a path: nothing to do */
    }
    if (mode == 'R')
        return run_mode(rest);
    if (mode == 'C' || mode == 'K') {
        char line[LINE_MAX_P];
        c_strlcpy(line, rest, sizeof line);
        if (line[0])
            process_line(line, 0);
        batch_run_all();
        if (mode == 'C' || g_exit)
            return g_errorlevel;
    } else {
        banner();
    }
    interactive();
    return g_errorlevel;
}
