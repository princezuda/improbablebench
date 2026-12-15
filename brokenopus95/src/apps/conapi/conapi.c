/* CONAPI.EXE: exercises the Win32 console API against the kernel console
 * and reports each check on the console and in APP.LOG. Run it from a
 * console (the boot test runs it from its batch file). Exit code = the
 * number of failed checks. */
#include "../conlib/conlib.h"
#undef MB_RIGHT
#undef MOD_SHIFT
#undef MOD_ALT
#include "infsys.h"

static HANDLE out, in;

static unsigned sys(unsigned n, unsigned a0, unsigned a1, unsigned a2)
{
    unsigned args[12] = { a0, a1, a2 };
    unsigned r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(n), "d"(args) : "memory", "ecx");
    return r;
}

/* type a key the way the console window (CONHOST) does */
static void host_key(unsigned con, WORD vk, char ch, DWORD ctrl)
{
    struct inf_conevent e;
    memset(&e, 0, sizeof e);
    e.type = CONEV_KEY;
    e.down = 1;
    e.vk = vk;
    e.ch = (u8)ch;
    e.repeat = 1;
    e.ctrl = ctrl;
    sys(SYS_CONSOLE_CTL, CON_HOST_KEY, con, (unsigned)&e);
    e.down = 0;
    sys(SYS_CONSOLE_CTL, CON_HOST_KEY, con, (unsigned)&e);
}

static BOOL WINAPI ignore_ctrl(DWORD ev) { return TRUE; }
static int failures;

static void report(const char *what, int ok)
{
    char buf[160];
    rtl_snprintf(buf, sizeof buf, "conapi: %-44s %s", what, ok ? "ok" : "FAILED");
    OutputDebugStringA(buf);
    h_printf(out, "%s\r\n", buf);
    if (!ok)
        failures++;
}

static void key(INPUT_RECORD *r, WORD vk, char ch, int down)
{
    memset(r, 0, sizeof *r);
    r->EventType = KEY_EVENT;
    r->Event.KeyEvent.bKeyDown = down;
    r->Event.KeyEvent.wRepeatCount = 1;
    r->Event.KeyEvent.wVirtualKeyCode = vk;
    r->Event.KeyEvent.uChar.AsciiChar = ch;
}

static void type_text(const char *s)
{
    INPUT_RECORD r[64];
    int n = 0;
    for (; *s && n < 62; s++) {
        WORD vk = *s == '\r' ? VK_RETURN : (WORD)c_toupper((u8)*s);
        key(&r[n++], vk, *s, 1);
        key(&r[n++], vk, *s, 0);
    }
    DWORD w;
    WriteConsoleInputA(in, r, n, &w);
}

static volatile LONG ctrl_seen = -1;
static BOOL WINAPI on_ctrl(DWORD ev)
{
    InterlockedExchange((LONG *)&ctrl_seen, (LONG)ev);
    return TRUE;
}

int main(int argc, char **argv, char **envp)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD w;
    if (argc >= 2 && !c_stricmp(argv[1], "/BREAK")) {
        /* press Ctrl+C on our console as the keyboard would, then answer the question it causes */
        SetConsoleCtrlHandler(ignore_ctrl, TRUE);
        unsigned id = sys(SYS_CONSOLE_ALLOC, 0, 0, 0);
        host_key(id, 'C', 3, LEFT_CTRL_PRESSED);
        if (argc >= 3)
            host_key(id, (WORD)c_toupper((u8)argv[2][0]), argv[2][0], 0);
        Sleep(100);
        return 0;
    }
    CONSOLE_SCREEN_BUFFER_INFO bi;

    int ok = GetConsoleScreenBufferInfo(out, &bi);
    report("GetConsoleScreenBufferInfo", ok && bi.dwSize.X == 80 && bi.dwSize.Y == 300 &&
                                             bi.srWindow.Right - bi.srWindow.Left == 79 &&
                                             bi.srWindow.Bottom - bi.srWindow.Top == 24);
    SHORT base = bi.dwCursorPosition.Y + 2;     /* scratch rows below the output so far */
    if (base > 260)
        base = 10;

    /* cursor movement and text written at it */
    COORD c = { 10, base };
    SetConsoleCursorPosition(out, c);
    WriteConsoleA(out, "XY", 2, &w, NULL);
    char rd[16] = { 0 };
    ReadConsoleOutputCharacterA(out, rd, 2, c, &w);
    GetConsoleScreenBufferInfo(out, &bi);
    report("cursor move + write + read back chars", !memcmp(rd, "XY", 2) && bi.dwCursorPosition.X == 12 &&
                                                        bi.dwCursorPosition.Y == base);

    /* attributes */
    COORD ca = { 12, base };
    SetConsoleCursorPosition(out, ca);
    SetConsoleTextAttribute(out, 0x1E);
    WriteConsoleA(out, "A", 1, &w, NULL);
    SetConsoleTextAttribute(out, 0x07);
    WORD attr = 0;
    ReadConsoleOutputAttribute(out, &attr, 1, ca, &w);
    report("SetConsoleTextAttribute", attr == 0x1E);

    /* processed output: tab, backspace, carriage return */
    COORD cp = { 0, (SHORT)(base + 1) };
    SetConsoleCursorPosition(out, cp);
    WriteConsoleA(out, "ab\tc\bd", 6, &w, NULL);
    char line[16] = { 0 };
    ReadConsoleOutputCharacterA(out, line, 9, cp, &w);
    report("processed output (TAB, BS)", !memcmp(line, "ab      d", 9));

    /* WriteConsoleOutput / ReadConsoleOutput round trip */
    CHAR_INFO blk[8], back[8];
    for (int i = 0; i < 8; i++) {
        blk[i].Char.AsciiChar = (CHAR)('0' + i);
        blk[i].Attributes = (WORD)(0x10 + i);
    }
    COORD bsz = { 4, 2 }, bat = { 0, 0 };
    SMALL_RECT r = { 20, (SHORT)(base + 2), 23, (SHORT)(base + 3) };
    ok = WriteConsoleOutputA(out, blk, bsz, bat, &r);
    SMALL_RECT r2 = { 20, (SHORT)(base + 2), 23, (SHORT)(base + 3) };
    memset(back, 0, sizeof back);
    ok &= ReadConsoleOutputA(out, back, bsz, bat, &r2);
    int same = 1;
    for (int i = 0; i < 8; i++)
        if (back[i].Char.AsciiChar != blk[i].Char.AsciiChar || back[i].Attributes != blk[i].Attributes)
            same = 0;
    report("WriteConsoleOutput/ReadConsoleOutput round trip", ok && same && r2.Right == 23);

    /* clipping at the right edge of the buffer */
    SMALL_RECT rc = { 78, (SHORT)(base + 4), 81, (SHORT)(base + 5) };
    WriteConsoleOutputA(out, blk, bsz, bat, &rc);
    report("WriteConsoleOutput clips to the buffer", rc.Left == 78 && rc.Right == 79);

    /* FillConsoleOutputCharacter / Attribute */
    COORD cf = { 0, (SHORT)(base + 6) };
    DWORD n1 = 0, n2 = 0;
    FillConsoleOutputCharacterA(out, 'S', 10, cf, &n1);
    FillConsoleOutputAttribute(out, 0x2F, 10, cf, &n2);
    ReadConsoleOutputCharacterA(out, line, 10, cf, &w);
    report("FillConsoleOutputCharacter/Attribute", n1 == 10 && n2 == 10 && !memcmp(line, "SSSSSSSSSS", 10));

    /* ScrollConsoleScreenBuffer: move the S row down one, fill with '.' */
    SMALL_RECT sr = { 0, (SHORT)(base + 6), 9, (SHORT)(base + 6) };
    COORD dest = { 0, (SHORT)(base + 7) };
    CHAR_INFO fill;
    fill.Char.AsciiChar = '.';
    fill.Attributes = 0x07;
    ok = ScrollConsoleScreenBufferA(out, &sr, NULL, dest, &fill);
    char up[12] = { 0 }, down[12] = { 0 };
    COORD c6 = { 0, (SHORT)(base + 6) }, c7 = { 0, (SHORT)(base + 7) };
    ReadConsoleOutputCharacterA(out, up, 10, c6, &w);
    ReadConsoleOutputCharacterA(out, down, 10, c7, &w);
    report("ScrollConsoleScreenBuffer", ok && !memcmp(up, "..........", 10) && !memcmp(down, "SSSSSSSSSS", 10));

    /* scroll with a clip rectangle: only columns 0-4 change */
    SMALL_RECT sr2 = { 0, (SHORT)(base + 7), 9, (SHORT)(base + 7) };
    SMALL_RECT clip = { 0, (SHORT)(base + 6), 4, (SHORT)(base + 7) };
    COORD d2 = { 0, (SHORT)(base + 6) };
    fill.Char.AsciiChar = '-';
    ScrollConsoleScreenBufferA(out, &sr2, &clip, d2, &fill);
    ReadConsoleOutputCharacterA(out, up, 10, c6, &w);
    ReadConsoleOutputCharacterA(out, down, 10, c7, &w);
    report("ScrollConsoleScreenBuffer with clipping", !memcmp(up, "SSSSS.....", 10) && !memcmp(down, "-----SSSSS", 10));

    /* cursor info */
    CONSOLE_CURSOR_INFO ci = { 50, TRUE }, cb;
    SetConsoleCursorInfo(out, &ci);
    GetConsoleCursorInfo(out, &cb);
    report("Set/GetConsoleCursorInfo", cb.dwSize == 50 && cb.bVisible);
    ci.dwSize = 25;
    SetConsoleCursorInfo(out, &ci);

    /* modes */
    DWORD mode = 0;
    ok = GetConsoleMode(in, &mode);
    report("default input mode is cooked", ok && (mode & 7) == 7);
    ok = GetConsoleMode(out, &mode);
    report("default output mode is processed + wrap", ok && (mode & 3) == 3);

    /* input queue */
    FlushConsoleInputBuffer(in);
    type_text("q");
    DWORD nev = 0;
    GetNumberOfConsoleInputEvents(in, &nev);
    INPUT_RECORD ir[4];
    DWORD got = 0;
    PeekConsoleInputA(in, ir, 4, &got);
    int peek_ok = got == 2 && ir[0].Event.KeyEvent.uChar.AsciiChar == 'q';
    ReadConsoleInputA(in, ir, 4, &got);
    report("WriteConsoleInput / Peek / ReadConsoleInput",
           nev == 2 && peek_ok && got == 2 && ir[0].EventType == KEY_EVENT && ir[0].Event.KeyEvent.bKeyDown);
    report("WaitForSingleObject(stdin) times out when empty", WaitForSingleObject(in, 50) == WAIT_TIMEOUT);

    /* cooked line input with editing: "hellp" BACKSPACE "o" ENTER */
    COORD ce = { 0, (SHORT)(base + 9) };
    SetConsoleCursorPosition(out, ce);
    type_text("hellp\bo\r");
    char buf[64] = { 0 };
    DWORD rn = 0;
    ok = ReadConsoleA(in, buf, sizeof buf, &rn, NULL);
    report("ReadConsole cooked line with backspace", ok && rn == 7 && !memcmp(buf, "hello\r\n", 7));
    /* the history: Up arrow brings the line back */
    INPUT_RECORD hk[4];
    key(&hk[0], VK_UP, 0, 1);
    key(&hk[1], VK_RETURN, '\r', 1);
    WriteConsoleInputA(in, hk, 2, &w);
    rn = 0;
    ok = ReadConsoleA(in, buf, sizeof buf, &rn, NULL);
    report("ReadConsole history (Up arrow)", ok && rn == 7 && !memcmp(buf, "hello\r\n", 7));

    /* raw input */
    GetConsoleMode(in, &mode);
    SetConsoleMode(in, mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT));
    type_text("zw");
    rn = 0;
    ReadConsoleA(in, buf, 2, &rn, NULL);
    SetConsoleMode(in, mode);
    report("ReadConsole raw", rn == 2 && buf[0] == 'z' && buf[1] == 'w');

    /* a second screen buffer */
    HANDLE sb = CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, 0, NULL, CONSOLE_TEXTMODE_BUFFER, NULL);
    ok = sb != INVALID_HANDLE_VALUE && SetConsoleActiveScreenBuffer(sb);
    WriteFile(sb, "second", 6, &w, NULL);
    COORD z = { 0, 0 };
    char sbt[8] = { 0 };
    ReadConsoleOutputCharacterA(sb, sbt, 6, z, &w);
    CONSOLE_SCREEN_BUFFER_INFO b2;
    GetConsoleScreenBufferInfo(sb, &b2);
    ok = ok && !memcmp(sbt, "second", 6) && GetFileType(sb) == FILE_TYPE_CHAR;
    SetConsoleActiveScreenBuffer(out);
    CloseHandle(sb);
    report("CreateConsoleScreenBuffer + WriteFile to it", ok && b2.dwSize.X == 80 && b2.dwSize.Y == 25);

    /* buffer size */
    COORD big = { 100, 400 };
    ok = SetConsoleScreenBufferSize(out, big);
    GetConsoleScreenBufferInfo(out, &bi);
    int sized = bi.dwSize.X == 100 && bi.dwSize.Y == 400;
    COORD norm = { 80, 300 };
    SetConsoleScreenBufferSize(out, norm);
    report("SetConsoleScreenBufferSize", ok && sized);

    /* title */
    char title[64] = { 0 };
    SetConsoleTitleA("Console API test");
    GetConsoleTitleA(title, sizeof title);
    report("Set/GetConsoleTitle", !c_strcmp(title, "Console API test"));
    report("code pages are 437", GetConsoleCP() == 437 && GetConsoleOutputCP() == 437);
    report("GetFileType(stdout) is a character device", GetFileType(out) == FILE_TYPE_CHAR);

    /* Ctrl+C on a console of our own, so the batch running us is not disturbed */
    SetConsoleCursorPosition(out, ce);
    h_puts(out, "\r\n");
    FreeConsole();
    ok = AllocConsole();
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    in = GetStdHandle(STD_INPUT_HANDLE);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
    for (int i = 0; i < 100 && ctrl_seen < 0; i++)
        Sleep(10);
    report("Ctrl+C reaches the registered handler", ok && ctrl_seen == CTRL_C_EVENT);
    ctrl_seen = -1;
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, 0);
    for (int i = 0; i < 100 && ctrl_seen < 0; i++)
        Sleep(10);
    report("Ctrl+Break reaches the registered handler", ctrl_seen == CTRL_BREAK_EVENT);
    /* the keyboard path: keys arrive from the host, Ctrl+C becomes a signal */
    unsigned id = sys(SYS_CONSOLE_ALLOC, 0, 0, 0);
    host_key(id, 'O', 'o', 0);
    host_key(id, 'K', 'k', 0);
    host_key(id, VK_RETURN, '\r', 0);
    rn = 0;
    memset(buf, 0, sizeof buf);
    ReadConsoleA(in, buf, sizeof buf, &rn, NULL);
    report("keys from the host reach ReadConsole", rn == 4 && !memcmp(buf, "ok\r\n", 4));
    ctrl_seen = -1;
    FlushConsoleInputBuffer(in);    /* the Enter key-up is still queued */
    host_key(id, 'C', 3, LEFT_CTRL_PRESSED);
    for (int i = 0; i < 100 && ctrl_seen < 0; i++)
        Sleep(10);
    GetNumberOfConsoleInputEvents(in, &nev);
    report("host Ctrl+C is a signal, not input", ctrl_seen == CTRL_C_EVENT && nev <= 1);
    FlushConsoleInputBuffer(in);
    SetConsoleCtrlHandler(NULL, TRUE);
    ctrl_seen = -1;
    GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
    Sleep(200);
    report("SetConsoleCtrlHandler(NULL, TRUE) ignores Ctrl+C", ctrl_seen == -1);

    char fin[64];
    rtl_snprintf(fin, sizeof fin, "conapi: finished, %d failures", failures);
    OutputDebugStringA(fin);
    h_printf(out, "%s\r\n", fin);
    return failures;
}
