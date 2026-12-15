/* Console API.
 *
 * A console is a kernel object (screen buffers, input queue, line editor,
 * title); see the console section of infsys.h. This file is a thin layer
 * over SYS_CONSOLE_*: it translates handles and records, and keeps the
 * per-process control handler list (in the PEB, since KERNEL32's data is
 * shared by every process).
 *
 * Handles: GetStdHandle gives either a redirected handle (file, pipe) that
 * the parent passed down, or one of three pseudo handles meaning "my
 * console's input / its primary screen buffer". CreateConsoleScreenBuffer
 * returns real kernel handles, which ReadFile/WriteFile also accept. The
 * STD_*_HANDLE constants are accepted wherever a console handle is.
 */
#include "k32.h"

#define STATUS_CONTROL_C_EXIT_CODE 0xC000013A

/* per-process list of control handlers, reachable through the PEB */
#define MAX_CTRL_HANDLERS 32
struct ctrl_list {
    u32 n;
    PHANDLER_ROUTINE fn[MAX_CTRL_HANDLERS];
};

BOOL k32_is_console_handle(HANDLE h)
{
    u32 v = (u32)h;
    return INF_CON_PSEUDO(v) || v == (u32)STD_INPUT_HANDLE || v == (u32)STD_OUTPUT_HANDLE ||
           v == (u32)STD_ERROR_HANDLE;
}

static BOOL have_console(void) { return inf_peb()->console != 0; }

/* the handle the kernel should see */
static u32 con_h(HANDLE h)
{
    u32 v = (u32)h;
    if (v == (u32)STD_INPUT_HANDLE || v == (u32)STD_OUTPUT_HANDLE || v == (u32)STD_ERROR_HANDLE)
        v = (u32)GetStdHandle(v);
    return v;
}

static BOOL ok(u32 r) { return !K32_ERR(r); }

/* ------------------------------------------------------------------ control handlers */
static DWORD WINAPI ctrl_dispatch(LPVOID param)
{
    DWORD ev = (DWORD)param;
    struct ctrl_list *l = (struct ctrl_list *)pdata()[PD_CTRL_HANDLER];
    /* the most recently added handler runs first */
    if (l)
        for (int i = (int)l->n - 1; i >= 0; i--)
            if (l->fn[i] && l->fn[i](ev)) {
                if (ev == CTRL_C_EVENT || ev == CTRL_BREAK_EVENT)
                    return 0;
                break;      /* close, logoff, shutdown: the process ends anyway */
            }
    ExitProcess(ev == CTRL_C_EVENT || ev == CTRL_BREAK_EVENT ? STATUS_CONTROL_C_EXIT_CODE : 0);
    return 0;
}

static void register_dispatcher(void)
{
    SYSCALL(SYS_CONSOLE_CTL, CON_SET_CTRL, (u32)ctrl_dispatch, 0xFFFFFFFFu);
}

BOOL WINAPI SetConsoleCtrlHandler(PHANDLER_ROUTINE fn, BOOL add)
{
    u32 *pd = pdata();
    if (!fn) {
        /* NULL: ignore (or stop ignoring) Ctrl+C; inherited by children */
        SYSCALL(SYS_CONSOLE_CTL, CON_SET_CTRL, (u32)ctrl_dispatch, add ? 1 : 0);
        return TRUE;
    }
    struct ctrl_list *l = (struct ctrl_list *)pd[PD_CTRL_HANDLER];
    if (!l) {
        if (!add) {
            set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        l = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *l);
        if (!l) {
            set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        pd[PD_CTRL_HANDLER] = (u32)l;
    }
    if (add) {
        if (l->n >= MAX_CTRL_HANDLERS) {
            set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        l->fn[l->n++] = fn;
        register_dispatcher();
        return TRUE;
    }
    for (int i = (int)l->n - 1; i >= 0; i--)
        if (l->fn[i] == fn) {
            for (u32 k = i; k + 1 < l->n; k++)
                l->fn[k] = l->fn[k + 1];
            l->n--;
            return TRUE;
        }
    set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL WINAPI GenerateConsoleCtrlEvent(DWORD ev, DWORD group)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_CTRL_EVENT, ev, group));
}

/* ------------------------------------------------------------------ attach, detach */
BOOL WINAPI AllocConsole(void)
{
    u32 r = SYSCALL(SYS_CONSOLE_ALLOC, 1);
    if (K32_ERR(r))
        return FALSE;
    inf_peb()->console = r;
    register_dispatcher();
    return TRUE;
}

BOOL WINAPI FreeConsole(void)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_FREE);
    inf_peb()->console = 0;
    return ok(r);
}

BOOL WINAPI AttachConsole(DWORD pid)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_ATTACH, pid);
    if (K32_ERR(r))
        return FALSE;
    inf_peb()->console = r;
    register_dispatcher();
    return TRUE;
}

HWND WINAPI GetConsoleWindow(void)
{
    if (!have_console())
        return NULL;
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_GET_WINDOW);
    return SYSERR(r) ? NULL : (HWND)r;
}

DWORD WINAPI GetConsoleProcessList(LPDWORD list, DWORD n)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_GET_PROCESSES, (u32)list, n);
    return K32_ERR(r) ? 0 : r;
}

/* ------------------------------------------------------------------ std handles */
HANDLE WINAPI GetStdHandle(DWORD which)
{
    struct inf_peb *peb = inf_peb();
    u32 h;
    if (which == STD_INPUT_HANDLE)
        h = peb->std_in;
    else if (which == STD_OUTPUT_HANDLE)
        h = peb->std_out;
    else if (which == STD_ERROR_HANDLE)
        h = peb->std_err;
    else {
        set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    if (h)
        return (HANDLE)h;
    if (!have_console() && peb->subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI)
        AllocConsole();         /* a console program always has one */
    if (!have_console())
        return NULL;
    return which == STD_INPUT_HANDLE ? CONSOLE_HANDLE_IN : which == STD_OUTPUT_HANDLE ? CONSOLE_HANDLE_OUT
                                                                                        : CONSOLE_HANDLE_ERR;
}

BOOL WINAPI SetStdHandle(DWORD which, HANDLE h)
{
    struct inf_peb *peb = inf_peb();
    u32 v = INF_CON_PSEUDO((u32)h) ? 0 : (u32)h;
    if (which == STD_INPUT_HANDLE)
        peb->std_in = v;
    else if (which == STD_OUTPUT_HANDLE)
        peb->std_out = v;
    else if (which == STD_ERROR_HANDLE)
        peb->std_err = v;
    else {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}

/* CreateProcess: hand STARTF_USESTDHANDLES handles to the kernel for the
 * next process this thread creates; NULL clears them. TRUE when set. */
BOOL k32_console_child_std(const STARTUPINFOA *si)
{
    if (!si) {
        SYSCALL(SYS_CONSOLE_CTL, CON_CHILD_STD, 0);
        return FALSE;
    }
    if (si->cb < sizeof(STARTUPINFOA) || !(si->dwFlags & STARTF_USESTDHANDLES))
        return FALSE;
    u32 h[3] = { con_h(si->hStdInput), con_h(si->hStdOutput), con_h(si->hStdError) };
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_CHILD_STD, (u32)h));
}

/* ------------------------------------------------------------------ read, write */
/* WriteFile on a pseudo console handle or a STD_* constant */
BOOL k32_console_write(HANDLE h, const void *buf, DWORD n, DWORD *written)
{
    u32 v = con_h(h);
    u32 r;
    if (INF_CON_PSEUDO(v))
        r = SYSCALL(SYS_CONSOLE_WRITE, v, (u32)buf, n);
    else
        r = SYSCALL(SYS_FILE_WRITE, v, (u32)buf, n);    /* the std handle was redirected */
    if (K32_ERR(r))
        return FALSE;
    if (written)
        *written = r;
    return TRUE;
}

BOOL WINAPI WriteConsoleA(HANDLE h, const VOID *buf, DWORD n, LPDWORD written, LPVOID reserved)
{
    if (written)
        *written = 0;
    u32 r = SYSCALL(SYS_CONSOLE_WRITE, con_h(h), (u32)buf, n);
    if (K32_ERR(r))
        return FALSE;
    if (written)
        *written = r;
    return TRUE;
}

BOOL WINAPI WriteConsoleW(HANDLE h, const VOID *buf, DWORD n, LPDWORD written, LPVOID reserved)
{
    char tmp[512];
    const WCHAR *w = buf;
    DWORD done = 0;
    if (written)
        *written = 0;
    while (done < n) {
        DWORD k = n - done > sizeof tmp ? sizeof tmp : n - done;
        int m = WideCharToMultiByte(CP_OEMCP, 0, w + done, k, tmp, sizeof tmp, "?", NULL);
        DWORD put;
        if (!WriteConsoleA(h, tmp, m, &put, NULL))
            return done > 0;
        done += k;
        if (written)
            *written = done;
    }
    return TRUE;
}

BOOL WINAPI ReadConsoleA(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPVOID ctl)
{
    if (got)
        *got = 0;
    u32 r = SYSCALL(SYS_CONSOLE_READ, con_h(h), (u32)buf, n);
    if (K32_ERR(r))
        return FALSE;
    if (got)
        *got = r;
    return TRUE;
}

BOOL WINAPI ReadConsoleW(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPVOID ctl)
{
    char tmp[512];
    DWORD g = 0;
    if (got)
        *got = 0;
    if (!ReadConsoleA(h, tmp, n > sizeof tmp ? sizeof tmp : n, &g, ctl))
        return FALSE;
    int m = g ? MultiByteToWideChar(CP_OEMCP, 0, tmp, g, (WCHAR *)buf, n) : 0;
    if (got)
        *got = m;
    return TRUE;
}

/* ------------------------------------------------------------------ screen buffer */
static BOOL info(HANDLE h, struct inf_coninfo *ci)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_GET_INFO, con_h(h), (u32)ci));
}

BOOL WINAPI GetConsoleScreenBufferInfo(HANDLE h, PCONSOLE_SCREEN_BUFFER_INFO bi)
{
    struct inf_coninfo ci;
    if (!info(h, &ci))
        return FALSE;
    bi->dwSize.X = ci.cols;
    bi->dwSize.Y = ci.rows;
    bi->dwCursorPosition.X = ci.cx;
    bi->dwCursorPosition.Y = ci.cy;
    bi->wAttributes = ci.attr;
    bi->srWindow.Left = ci.win_left;
    bi->srWindow.Top = ci.win_top;
    bi->srWindow.Right = ci.win_right;
    bi->srWindow.Bottom = ci.win_bottom;
    bi->dwMaximumWindowSize.X = ci.max_cols;
    bi->dwMaximumWindowSize.Y = ci.max_rows;
    return TRUE;
}

BOOL WINAPI SetConsoleCursorPosition(HANDLE h, COORD c)
{
    if (c.X < 0 || c.Y < 0) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_CURSOR, con_h(h), (u32)c.X, (u32)c.Y));
}

BOOL WINAPI SetConsoleTextAttribute(HANDLE h, WORD a)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_ATTR, con_h(h), a));
}

BOOL WINAPI SetConsoleCursorInfo(HANDLE h, const CONSOLE_CURSOR_INFO *ci)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_CURSOR_INFO, con_h(h), ci->dwSize, ci->bVisible ? 1 : 0));
}

BOOL WINAPI GetConsoleCursorInfo(HANDLE h, PCONSOLE_CURSOR_INFO ci)
{
    struct inf_coninfo i;
    if (!info(h, &i))
        return FALSE;
    ci->dwSize = i.cursor_size;
    ci->bVisible = i.cursor_visible;
    return TRUE;
}

BOOL WINAPI SetConsoleScreenBufferSize(HANDLE h, COORD c)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_SIZE, con_h(h), (u32)c.X, (u32)c.Y));
}

BOOL WINAPI SetConsoleWindowInfo(HANDLE h, BOOL absolute, const SMALL_RECT *r)
{
    struct inf_conrect rc = { r->Left, r->Top, r->Right, r->Bottom };
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_WINDOW, con_h(h), absolute ? 1 : 0, (u32)&rc));
}

COORD WINAPI GetLargestConsoleWindowSize(HANDLE h)
{
    COORD c = { 0, 0 };
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_LARGEST, con_h(h));
    if (K32_ERR(r))
        return c;
    c.X = (SHORT)(r & 0xFFFF);
    c.Y = (SHORT)(r >> 16);
    return c;
}

HANDLE WINAPI CreateConsoleScreenBuffer(DWORD access, DWORD share, const SECURITY_ATTRIBUTES *sa, DWORD flags,
                                        LPVOID data)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_CREATE_BUFFER);
    if (K32_ERR(r))
        return INVALID_HANDLE_VALUE;
    return (HANDLE)r;
}

BOOL WINAPI SetConsoleActiveScreenBuffer(HANDLE h)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_ACTIVE, con_h(h)));
}

BOOL WINAPI FillConsoleOutputCharacterA(HANDLE h, CHAR c, DWORD n, COORD at, LPDWORD done)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_FILL, con_h(h), (u8)c, 0xFFFFFFFFu, (u32)at.X, (u32)at.Y, n);
    if (done)
        *done = SYSERR(r) ? 0 : r;
    return ok(r);
}

BOOL WINAPI FillConsoleOutputCharacterW(HANDLE h, WCHAR c, DWORD n, COORD at, LPDWORD done)
{
    char a = '?';
    WideCharToMultiByte(CP_OEMCP, 0, &c, 1, &a, 1, "?", NULL);
    return FillConsoleOutputCharacterA(h, a, n, at, done);
}

BOOL WINAPI FillConsoleOutputAttribute(HANDLE h, WORD a, DWORD n, COORD at, LPDWORD done)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_FILL, con_h(h), 0xFFFFFFFFu, a, (u32)at.X, (u32)at.Y, n);
    if (done)
        *done = SYSERR(r) ? 0 : r;
    return ok(r);
}

/* rectangles of CHAR_INFO: the kernel clips to the screen buffer and says
 * what it did in the rectangle; here the source side is clipped */
static BOOL cells_rect(HANDLE h, PCHAR_INFO buf, COORD size, COORD from, PSMALL_RECT rect, BOOL write, BOOL wide)
{
    int w = rect->Right - rect->Left + 1, hgt = rect->Bottom - rect->Top + 1;
    if (from.X < 0 || from.Y < 0 || from.X >= size.X || from.Y >= size.Y || w <= 0 || hgt <= 0) {
        rect->Right = rect->Left - 1;
        rect->Bottom = rect->Top - 1;
        return TRUE;
    }
    if (w > size.X - from.X)
        w = size.X - from.X;
    if (hgt > size.Y - from.Y)
        hgt = size.Y - from.Y;
    struct inf_conrect rc = { rect->Left, rect->Top, (short)(rect->Left + w - 1), (short)(rect->Top + hgt - 1) };
    u16 *cells = k32_alloc(w * hgt * 2);
    if (!cells) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    if (write)
        for (int y = 0; y < hgt; y++)
            for (int x = 0; x < w; x++) {
                const CHAR_INFO *ci = &buf[(from.Y + y) * size.X + from.X + x];
                u8 ch = (u8)ci->Char.AsciiChar;
                if (wide) {
                    WCHAR wc = ci->Char.UnicodeChar;
                    char a = '?';
                    if (wc < 128)
                        a = (char)wc;
                    else
                        WideCharToMultiByte(CP_OEMCP, 0, &wc, 1, &a, 1, "?", NULL);
                    ch = (u8)a;
                }
                cells[y * w + x] = ch | ((ci->Attributes & 0xFF) << 8);
            }
    struct inf_conrect orig = rc;
    u32 r = SYSCALL(SYS_CONSOLE_CTL, write ? CON_WRITE_CELLS : CON_READ_CELLS, con_h(h), (u32)cells, (u32)&rc);
    if (K32_ERR(r)) {
        k32_free(cells);
        return FALSE;
    }
    if (!write)
        for (int y = rc.top; y <= rc.bottom; y++)
            for (int x = rc.left; x <= rc.right; x++) {
                u16 v = cells[(y - orig.top) * w + (x - orig.left)];
                CHAR_INFO *ci = &buf[(from.Y + y - orig.top) * size.X + from.X + x - orig.left];
                if (wide) {
                    char a = (char)(v & 0xFF);
                    WCHAR wc = (u8)a;
                    if ((u8)a >= 128)
                        MultiByteToWideChar(CP_OEMCP, 0, &a, 1, &wc, 1);
                    ci->Char.UnicodeChar = wc;
                } else {
                    ci->Char.AsciiChar = (CHAR)(v & 0xFF);
                }
                ci->Attributes = v >> 8;
            }
    k32_free(cells);
    rect->Left = rc.left;
    rect->Top = rc.top;
    rect->Right = rc.right;
    rect->Bottom = rc.bottom;
    return TRUE;
}

BOOL WINAPI WriteConsoleOutputA(HANDLE h, const CHAR_INFO *buf, COORD size, COORD from, PSMALL_RECT rect)
{
    return cells_rect(h, (PCHAR_INFO)buf, size, from, rect, TRUE, FALSE);
}

BOOL WINAPI WriteConsoleOutputW(HANDLE h, const CHAR_INFO *buf, COORD size, COORD from, PSMALL_RECT rect)
{
    return cells_rect(h, (PCHAR_INFO)buf, size, from, rect, TRUE, TRUE);
}

BOOL WINAPI ReadConsoleOutputA(HANDLE h, PCHAR_INFO buf, COORD size, COORD from, PSMALL_RECT rect)
{
    return cells_rect(h, buf, size, from, rect, FALSE, FALSE);
}

BOOL WINAPI ReadConsoleOutputW(HANDLE h, PCHAR_INFO buf, COORD size, COORD from, PSMALL_RECT rect)
{
    return cells_rect(h, buf, size, from, rect, FALSE, TRUE);
}

/* runs of characters or attributes, wrapping at the end of each row:
 * mode 0 write chars, 1 write attrs, 2 read chars, 3 read attrs */
static BOOL cell_run(HANDLE h, void *data, DWORD n, COORD at, LPDWORD done, int mode)
{
    struct inf_coninfo ci;
    if (done)
        *done = 0;
    if (!info(h, &ci))
        return FALSE;
    if (at.X < 0 || at.Y < 0 || at.X >= ci.cols || at.Y >= ci.rows) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD k = 0;
    int x = at.X, y = at.Y;
    u16 cells[256];
    while (k < n && y < ci.rows) {
        int run = ci.cols - x;
        if ((DWORD)run > n - k)
            run = n - k;
        if (run > 256)
            run = 256;
        struct inf_conrect rc = { (short)x, (short)y, (short)(x + run - 1), (short)y };
        u32 hv = con_h(h);
        if (K32_ERR(SYSCALL(SYS_CONSOLE_CTL, CON_READ_CELLS, hv, (u32)cells, (u32)&rc)))
            return FALSE;
        for (int i = 0; i < run; i++) {
            u16 *c = &cells[i];
            switch (mode) {
            case 0: *c = (*c & 0xFF00) | ((const u8 *)data)[k + i]; break;
            case 1: *c = (*c & 0x00FF) | ((((const WORD *)data)[k + i] & 0xFF) << 8); break;
            case 2: ((u8 *)data)[k + i] = *c & 0xFF; break;
            case 3: ((WORD *)data)[k + i] = *c >> 8; break;
            }
        }
        if (mode < 2) {
            rc.left = x;
            rc.top = y;
            rc.right = x + run - 1;
            rc.bottom = y;
            if (K32_ERR(SYSCALL(SYS_CONSOLE_CTL, CON_WRITE_CELLS, hv, (u32)cells, (u32)&rc)))
                return FALSE;
        }
        k += run;
        x += run;
        if (x >= ci.cols) {
            x = 0;
            y++;
        }
    }
    if (done)
        *done = k;
    return TRUE;
}

BOOL WINAPI WriteConsoleOutputCharacterA(HANDLE h, LPCSTR s, DWORD n, COORD at, LPDWORD done)
{
    return cell_run(h, (void *)s, n, at, done, 0);
}

BOOL WINAPI WriteConsoleOutputCharacterW(HANDLE h, LPCWSTR s, DWORD n, COORD at, LPDWORD done)
{
    char *a = k32_alloc(n + 1);
    if (!a)
        return FALSE;
    int m = n ? WideCharToMultiByte(CP_OEMCP, 0, s, n, a, n, "?", NULL) : 0;
    BOOL r = cell_run(h, a, m, at, done, 0);
    k32_free(a);
    return r;
}

BOOL WINAPI WriteConsoleOutputAttribute(HANDLE h, const WORD *a, DWORD n, COORD at, LPDWORD done)
{
    return cell_run(h, (void *)a, n, at, done, 1);
}

BOOL WINAPI ReadConsoleOutputCharacterA(HANDLE h, LPSTR s, DWORD n, COORD at, LPDWORD done)
{
    return cell_run(h, s, n, at, done, 2);
}

BOOL WINAPI ReadConsoleOutputCharacterW(HANDLE h, LPWSTR s, DWORD n, COORD at, LPDWORD done)
{
    char *a = k32_alloc(n + 1);
    DWORD got = 0;
    if (!a)
        return FALSE;
    BOOL r = cell_run(h, a, n, at, &got, 2);
    if (r && got)
        got = MultiByteToWideChar(CP_OEMCP, 0, a, got, s, n);
    if (done)
        *done = got;
    k32_free(a);
    return r;
}

BOOL WINAPI ReadConsoleOutputAttribute(HANDLE h, LPWORD a, DWORD n, COORD at, LPDWORD done)
{
    return cell_run(h, a, n, at, done, 3);
}

static BOOL scroll(HANDLE h, const SMALL_RECT *r, const SMALL_RECT *clip, COORD dest, u8 ch, WORD attr)
{
    struct inf_conscroll s;
    memset(&s, 0, sizeof s);
    s.src.left = r->Left;
    s.src.top = r->Top;
    s.src.right = r->Right;
    s.src.bottom = r->Bottom;
    if (clip) {
        s.has_clip = 1;
        s.clip.left = clip->Left;
        s.clip.top = clip->Top;
        s.clip.right = clip->Right;
        s.clip.bottom = clip->Bottom;
    }
    s.dest_x = dest.X;
    s.dest_y = dest.Y;
    s.fill = ch | ((attr & 0xFF) << 8);
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SCROLL, con_h(h), (u32)&s));
}

BOOL WINAPI ScrollConsoleScreenBufferA(HANDLE h, const SMALL_RECT *r, const SMALL_RECT *clip, COORD dest,
                                       const CHAR_INFO *fill)
{
    return scroll(h, r, clip, dest, (u8)fill->Char.AsciiChar, fill->Attributes);
}

BOOL WINAPI ScrollConsoleScreenBufferW(HANDLE h, const SMALL_RECT *r, const SMALL_RECT *clip, COORD dest,
                                       const CHAR_INFO *fill)
{
    char a = '?';
    WCHAR wc = fill->Char.UnicodeChar;
    if (wc < 128)
        a = (char)wc;
    else
        WideCharToMultiByte(CP_OEMCP, 0, &wc, 1, &a, 1, "?", NULL);
    return scroll(h, r, clip, dest, (u8)a, fill->Attributes);
}

/* ------------------------------------------------------------------ input records */
static void to_record(const struct inf_conevent *e, INPUT_RECORD *ir, BOOL wide)
{
    memset(ir, 0, sizeof *ir);
    switch (e->type) {
    case CONEV_KEY:
        ir->EventType = KEY_EVENT;
        ir->Event.KeyEvent.bKeyDown = e->down;
        ir->Event.KeyEvent.wRepeatCount = e->repeat ? e->repeat : 1;
        ir->Event.KeyEvent.wVirtualKeyCode = e->vk;
        ir->Event.KeyEvent.wVirtualScanCode = e->scan;
        ir->Event.KeyEvent.dwControlKeyState = e->ctrl;
        if (wide) {
            char a = (char)e->ch;
            WCHAR w = e->ch & 0xFF;
            if ((u8)a >= 128)
                MultiByteToWideChar(CP_OEMCP, 0, &a, 1, &w, 1);
            ir->Event.KeyEvent.uChar.UnicodeChar = w;
        } else {
            ir->Event.KeyEvent.uChar.AsciiChar = (CHAR)e->ch;
        }
        break;
    case CONEV_MOUSE:
        ir->EventType = MOUSE_EVENT;
        ir->Event.MouseEvent.dwMousePosition.X = e->x;
        ir->Event.MouseEvent.dwMousePosition.Y = e->y;
        ir->Event.MouseEvent.dwButtonState = e->buttons;
        ir->Event.MouseEvent.dwControlKeyState = e->ctrl;
        ir->Event.MouseEvent.dwEventFlags = e->flags;
        break;
    case CONEV_SIZE:
        ir->EventType = WINDOW_BUFFER_SIZE_EVENT;
        ir->Event.WindowBufferSizeEvent.dwSize.X = e->x;
        ir->Event.WindowBufferSizeEvent.dwSize.Y = e->y;
        break;
    case CONEV_MENU:
        ir->EventType = MENU_EVENT;
        ir->Event.MenuEvent.dwCommandId = e->flags;
        break;
    default:
        ir->EventType = FOCUS_EVENT;
        ir->Event.FocusEvent.bSetFocus = e->down;
        break;
    }
}

static void from_record(const INPUT_RECORD *ir, struct inf_conevent *e, BOOL wide)
{
    memset(e, 0, sizeof *e);
    switch (ir->EventType) {
    case KEY_EVENT:
        e->type = CONEV_KEY;
        e->down = ir->Event.KeyEvent.bKeyDown ? 1 : 0;
        e->repeat = ir->Event.KeyEvent.wRepeatCount;
        e->vk = ir->Event.KeyEvent.wVirtualKeyCode;
        e->scan = ir->Event.KeyEvent.wVirtualScanCode;
        e->ctrl = ir->Event.KeyEvent.dwControlKeyState;
        if (wide) {
            WCHAR w = ir->Event.KeyEvent.uChar.UnicodeChar;
            char a = '?';
            if (w < 128)
                a = (char)w;
            else
                WideCharToMultiByte(CP_OEMCP, 0, &w, 1, &a, 1, "?", NULL);
            e->ch = (u8)a;
        } else {
            e->ch = (u8)ir->Event.KeyEvent.uChar.AsciiChar;
        }
        break;
    case MOUSE_EVENT:
        e->type = CONEV_MOUSE;
        e->x = ir->Event.MouseEvent.dwMousePosition.X;
        e->y = ir->Event.MouseEvent.dwMousePosition.Y;
        e->buttons = ir->Event.MouseEvent.dwButtonState;
        e->ctrl = ir->Event.MouseEvent.dwControlKeyState;
        e->flags = ir->Event.MouseEvent.dwEventFlags;
        break;
    case WINDOW_BUFFER_SIZE_EVENT:
        e->type = CONEV_SIZE;
        e->x = ir->Event.WindowBufferSizeEvent.dwSize.X;
        e->y = ir->Event.WindowBufferSizeEvent.dwSize.Y;
        break;
    case MENU_EVENT:
        e->type = CONEV_MENU;
        e->flags = ir->Event.MenuEvent.dwCommandId;
        break;
    default:
        e->type = CONEV_FOCUS;
        e->down = ir->Event.FocusEvent.bSetFocus ? 1 : 0;
        break;
    }
}

static BOOL read_input(HANDLE h, PINPUT_RECORD buf, DWORD n, LPDWORD got, u32 flags, DWORD timeout, BOOL wide)
{
    struct inf_conevent ev[32];
    if (got)
        *got = 0;
    if (n > 32)
        n = 32;
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_READ_INPUT, con_h(h), (u32)ev, n, flags, timeout);
    if (K32_ERR(r))
        return FALSE;
    for (u32 i = 0; i < r; i++)
        to_record(&ev[i], &buf[i], wide);
    if (got)
        *got = r;
    return TRUE;
}

BOOL WINAPI ReadConsoleInputA(HANDLE h, PINPUT_RECORD buf, DWORD n, LPDWORD got)
{
    return read_input(h, buf, n, got, CONRD_REMOVE | CONRD_WAIT, INFINITE, FALSE);
}

BOOL WINAPI ReadConsoleInputW(HANDLE h, PINPUT_RECORD buf, DWORD n, LPDWORD got)
{
    return read_input(h, buf, n, got, CONRD_REMOVE | CONRD_WAIT, INFINITE, TRUE);
}

BOOL WINAPI PeekConsoleInputA(HANDLE h, PINPUT_RECORD buf, DWORD n, LPDWORD got)
{
    return read_input(h, buf, n, got, 0, 0, FALSE);
}

BOOL WINAPI PeekConsoleInputW(HANDLE h, PINPUT_RECORD buf, DWORD n, LPDWORD got)
{
    return read_input(h, buf, n, got, 0, 0, TRUE);
}

static BOOL write_input(HANDLE h, const INPUT_RECORD *buf, DWORD n, LPDWORD w, BOOL wide)
{
    DWORD done = 0;
    if (w)
        *w = 0;
    while (done < n) {
        struct inf_conevent ev[16];
        DWORD k = n - done > 16 ? 16 : n - done;
        for (DWORD i = 0; i < k; i++)
            from_record(&buf[done + i], &ev[i], wide);
        u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_WRITE_INPUT, con_h(h), (u32)ev, k);
        if (K32_ERR(r))
            return FALSE;
        done += r;
        if (r < k)
            break;
    }
    if (w)
        *w = done;
    return TRUE;
}

BOOL WINAPI WriteConsoleInputA(HANDLE h, const INPUT_RECORD *buf, DWORD n, LPDWORD w)
{
    return write_input(h, buf, n, w, FALSE);
}

BOOL WINAPI WriteConsoleInputW(HANDLE h, const INPUT_RECORD *buf, DWORD n, LPDWORD w)
{
    return write_input(h, buf, n, w, TRUE);
}

BOOL WINAPI GetNumberOfConsoleInputEvents(HANDLE h, LPDWORD n)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_INPUT_COUNT, con_h(h));
    if (K32_ERR(r))
        return FALSE;
    *n = r;
    return TRUE;
}

BOOL WINAPI FlushConsoleInputBuffer(HANDLE h)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_FLUSH_INPUT, con_h(h)));
}

/* WaitForSingleObject on a console handle: input handles are signalled
 * while events are queued, output handles always */
DWORD k32_console_wait(HANDLE h, DWORD ms)
{
    u32 v = con_h(h);
    if (!INF_CON_PSEUDO(v)) {
        HANDLE r = (HANDLE)v;
        return WaitForMultipleObjects(1, &r, FALSE, ms);
    }
    if (v != INF_CON_IN)
        return WAIT_OBJECT_0;
    struct inf_conevent ev;
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_READ_INPUT, v, (u32)&ev, 1, CONRD_WAIT, ms);
    if (SYSERR(r))
        return WAIT_FAILED;
    return r ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}

/* ------------------------------------------------------------------ modes, title, code pages */
BOOL WINAPI GetConsoleMode(HANDLE h, LPDWORD mode)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_GET_MODE, con_h(h));
    if (K32_ERR(r))
        return FALSE;
    *mode = r;
    return TRUE;
}

BOOL WINAPI SetConsoleMode(HANDLE h, DWORD mode)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_MODE, con_h(h), mode));
}

BOOL WINAPI SetConsoleTitleA(LPCSTR t)
{
    return ok(SYSCALL(SYS_CONSOLE_CTL, CON_SET_TITLE, (u32)t));
}

BOOL WINAPI SetConsoleTitleW(LPCWSTR t)
{
    char a[128];
    WideCharToMultiByte(CP_OEMCP, 0, t, -1, a, sizeof a, "?", NULL);
    a[sizeof a - 1] = 0;
    return SetConsoleTitleA(a);
}

DWORD WINAPI GetConsoleTitleA(LPSTR buf, DWORD n)
{
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_GET_TITLE, (u32)buf, n);
    return K32_ERR(r) ? 0 : r;
}

DWORD WINAPI GetConsoleTitleW(LPWSTR buf, DWORD n)
{
    char a[128];
    u32 r = SYSCALL(SYS_CONSOLE_CTL, CON_GET_TITLE, (u32)a, sizeof a);
    if (K32_ERR(r))
        return 0;
    if (!n)
        return r;
    int m = MultiByteToWideChar(CP_OEMCP, 0, a, -1, buf, n);
    if (m <= 0) {
        buf[n - 1] = 0;
        m = n;
    }
    return m - 1;
}

UINT WINAPI GetConsoleCP(void) { return 437; }
UINT WINAPI GetConsoleOutputCP(void) { return 437; }
BOOL WINAPI SetConsoleCP(UINT cp) { return TRUE; }
BOOL WINAPI SetConsoleOutputCP(UINT cp) { return TRUE; }

BOOL WINAPI GetNumberOfConsoleMouseButtons(LPDWORD n)
{
    *n = 2;
    return TRUE;
}
