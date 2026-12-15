/* Game controller test (JOYTEST.EXE).
 *
 * Started by the kernel when C:\INFINITY\JOYTEST.CFG exists. It switches the
 * keypad joystick on through the registry (and joyConfigChanged), then
 * types keypad keys through the kernel's keyboard path (SYS_JOY_CONTROL
 * JOYC_TEST_KEY: the same input_key() the PS/2 interrupt calls) and checks
 * what every layer reports:
 *   - the kernel slots (SYS_JOY_INFO / SYS_JOY_STATE) and calibration
 *   - WINMM: joyGetNumDevs, joyGetDevCaps A/W, joyGetPos, joyGetPosEx (flags,
 *     dead zone, raw data), thresholds, joySetCapture messages
 *   - DirectInput: EnumDevices, CreateDevice, capabilities, objects,
 *     DIJOYSTATE and DIJOYSTATE2 formats, ranges, dead zone, buffered data
 *   - that the keys do not reach applications unless KeypadPassKeys is set
 * With a virtio-input controller present (run_joytest.sh virtio drives one
 * over QMP) it also waits for that controller to move and press a button.
 * Results go to the debug log as "JOYTEST: ..." lines, ending with
 * "JOYTEST: done, N passed, M failed". */
#include <windows.h>
#include <mmsystem.h>
#define DIRECTINPUT_VERSION 0x0700
#include <dinput.h>
#include "sys.h"

BOOL WINAPI InfUserStartSystem(HWND shell);

static int passed, failed;

static void logf(const char *fmt, ...)
{
    char b[320];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "JOYTEST: ");
    wvsprintfA(b + 9, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static void check(BOOL ok, const char *what, ...)
{
    char b[260];
    va_list ap;
    va_start(ap, what);
    wvsprintfA(b, what, ap);
    va_end(ap);
    if (ok)
        passed++;
    else
        failed++;
    logf("%s %s", ok ? "ok  " : "FAIL", b);
}

/* ------------------------------------------------------------------ helpers */
static void key(int sc, int flags) { SYSCALL(SYS_JOY_CONTROL, JOYC_TEST_KEY, (u32)sc, (u32)flags); }
static void press(int sc) { key(sc, 0); }
static void release(int sc) { key(sc, JOYK_UP); }
static void tap(int sc)
{
    press(sc);
    release(sc);
}

static BOOL pump(DWORD ms)
{
    DWORD t0 = GetTickCount();
    do {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT)
                return FALSE;
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        if (ms)
            Sleep(10);
    } while (GetTickCount() - t0 < ms);
    return TRUE;
}

static BOOL pos(UINT id, JOYINFOEX *ji)
{
    memset(ji, 0, sizeof *ji);
    ji->dwSize = sizeof *ji;
    ji->dwFlags = JOY_RETURNALL;
    return joyGetPosEx(id, ji) == JOYERR_NOERROR;
}

static BOOL set_reg_dword(const char *name, DWORD v)
{
    HKEY h;
    DWORD disp;
    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, JOY_REG_SUBKEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &h, &disp))
        return FALSE;
    LONG e = RegSetValueExA(h, name, 0, REG_DWORD, (const BYTE *)&v, 4);
    RegCloseKey(h);
    return e == 0;
}

/* ------------------------------------------------------------------ the test window */
static int keys_numpad8, keys_a;
static struct {
    int moves, zmoves, downs, ups;
    LPARAM last_move;
    WPARAM last_down, last_up, last_move_buttons;
    LPARAM last_z;
} cap;

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_KEYDOWN:
        if (wp == VK_NUMPAD8)
            keys_numpad8++;
        if (wp == 'A')
            keys_a++;
        return 0;
    case MM_JOY1MOVE:
        cap.moves++;
        cap.last_move = lp;
        cap.last_move_buttons = wp;
        return 0;
    case MM_JOY1ZMOVE:
        cap.zmoves++;
        cap.last_z = lp;
        return 0;
    case MM_JOY1BUTTONDOWN:
        cap.downs++;
        cap.last_down = wp;
        return 0;
    case MM_JOY1BUTTONUP:
        cap.ups++;
        cap.last_up = wp;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

static HWND make_window(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "JoyTest";
    RegisterClassA(&wc);
    HWND w = CreateWindowExA(0, "JoyTest", "Game controller test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60, 360, 160,
                             NULL, NULL, wc.hInstance, NULL);
    SetForegroundWindow(w);
    SetFocus(w);
    pump(100);
    return w;
}

/* ------------------------------------------------------------------ kernel */
static int kp = -1;         /* the keypad joystick's slot */

static void test_kernel_disabled(void)
{
    for (int s = 0; s < JOY_MAX_SLOTS; s++) {
        struct inf_joyinfo ji;
        memset(&ji, 0, sizeof ji);
        ji.size = sizeof ji;
        u32 r = SYSCALL(SYS_JOY_INFO, s, (u32)&ji);
        logf("slot %d: r=%d flags %02x axes %02x buttons %u \"%s\" (%s) devid %d", s, (int)r, ji.flags, ji.axes,
             ji.nbuttons, ji.name, ji.driver, ji.devid);
        if (ji.flags & JOYI_KEYPAD)
            kp = s;
    }
    struct inf_joyinfo ji;
    ji.size = sizeof ji;
    check(SYSERR(SYSCALL(SYS_JOY_INFO, JOY_MAX_SLOTS, (u32)&ji)), "SYS_JOY_INFO past the last slot fails");
    check(kp >= 0, "the keypad joystick has a slot (%d)", kp);
    if (kp < 0)
        kp = 0;
    memset(&ji, 0, sizeof ji);
    ji.size = sizeof ji;
    SYSCALL(SYS_JOY_INFO, kp, (u32)&ji);
    check(!(ji.flags & JOYI_PRESENT), "keypad joystick off by default");
    JOYINFOEX je;
    check(!pos(kp, &je) && joyGetPosEx(kp, &je) == JOYERR_UNPLUGGED, "joyGetPosEx unplugged while off");
    JOYCAPSA c;
    check(joyGetDevCapsA(kp, &c, sizeof c) == JOYERR_PARMS, "joyGetDevCaps: no joystick configured while off");
    struct inf_joystate st;
    st.size = sizeof st;
    check(SYSCALL(SYS_JOY_STATE, kp, (u32)&st) == (u32)-1167, "SYS_JOY_STATE: ERROR_DEVICE_NOT_CONNECTED");
}

static void test_enable(void)
{
    check(set_reg_dword("KeypadJoystick", 1) && set_reg_dword("KeypadPassKeys", 0), "registry: KeypadJoystick = 1");
    check(joyConfigChanged(0) == JOYERR_NOERROR, "joyConfigChanged");
    struct inf_joyinfo ji;
    memset(&ji, 0, sizeof ji);
    ji.size = sizeof ji;
    SYSCALL(SYS_JOY_INFO, kp, (u32)&ji);
    check((ji.flags & (JOYI_PRESENT | JOYI_CONNECTED)) == (JOYI_PRESENT | JOYI_CONNECTED),
          "keypad joystick present and connected (flags %02x)", ji.flags);
    check(ji.axes == (JOYA_X | JOYA_Y | JOYA_Z) && ji.naxes == 3 && ji.nbuttons == 4, "3 axes (X Y Z), 4 buttons");
}

/* ------------------------------------------------------------------ WINMM */
static void test_winmm(void)
{
    check(joyGetNumDevs() == 16, "joyGetNumDevs = %u", joyGetNumDevs());
    JOYCAPSA c;
    memset(&c, 0, sizeof c);
    MMRESULT r = joyGetDevCapsA(kp, &c, sizeof c);
    check(r == JOYERR_NOERROR, "joyGetDevCapsA (%u)", r);
    logf("caps: \"%s\" mid %u pid %u x %u..%u buttons %u axes %u/%u caps %x period %u..%u regkey %s", c.szPname,
         c.wMid, c.wPid, c.wXmin, c.wXmax, c.wNumButtons, c.wNumAxes, c.wMaxAxes, c.wCaps, c.wPeriodMin,
         c.wPeriodMax, c.szRegKey);
    check(!lstrcmpA(c.szPname, "Keypad Joystick") && c.wNumButtons == 4 && c.wNumAxes == 3 && c.wXmax == 65535 &&
              (c.wCaps & JOYCAPS_HASZ) && !(c.wCaps & JOYCAPS_HASPOV),
          "caps describe a 3-axis 4-button stick with Z");
    JOYCAPSW w;
    memset(&w, 0, sizeof w);
    check(joyGetDevCapsW(kp, &w, sizeof w) == JOYERR_NOERROR && w.wNumButtons == 4 && w.szPname[0] == 'K' &&
              w.wYmax == 65535,
          "joyGetDevCapsW");
    check(joyGetDevCapsA(kp, NULL, sizeof c) == MMSYSERR_INVALPARAM, "joyGetDevCaps NULL");
    check(joyGetDevCapsA(99, &c, sizeof c) == JOYERR_PARMS, "joyGetDevCaps id 99");
    JOYINFOEX j;
    check(pos(kp, &j), "joyGetPosEx");
    check(j.dwXpos == 32767 && j.dwYpos == 32767 && j.dwZpos == 32767 && j.dwButtons == 0 && j.dwButtonNumber == 0,
          "centred at rest: %u %u %u buttons %x", j.dwXpos, j.dwYpos, j.dwZpos, j.dwButtons);
    j.dwSize = 12;
    check(joyGetPosEx(kp, &j) == JOYERR_PARMS, "joyGetPosEx with a bad dwSize");

    press(0x4B);
    pos(kp, &j);
    check(j.dwXpos == 0 && j.dwYpos == 32767, "keypad 4: X left (%u, %u)", j.dwXpos, j.dwYpos);
    press(0x48);
    pos(kp, &j);
    check(j.dwXpos == 0 && j.dwYpos == 0, "keypad 4 + 8: up-left (%u, %u)", j.dwXpos, j.dwYpos);
    release(0x4B);
    pos(kp, &j);
    check(j.dwXpos == 32767 && j.dwYpos == 0, "release 4: up (%u, %u)", j.dwXpos, j.dwYpos);
    release(0x48);
    press(0x51);
    pos(kp, &j);
    check(j.dwXpos == 65535 && j.dwYpos == 65535, "keypad 3: down-right (%u, %u)", j.dwXpos, j.dwYpos);
    press(0x4B);
    pos(kp, &j);
    check(j.dwXpos == 32767 && j.dwYpos == 65535, "3 + 4: left and right cancel (%u, %u)", j.dwXpos, j.dwYpos);
    release(0x4B);
    release(0x51);
    pos(kp, &j);
    check(j.dwXpos == 32767 && j.dwYpos == 32767, "all released: centred");

    static const struct { int sc, ext; DWORD bit; const char *name; } btn[4] = {
        { 0x52, 0, 1, "0" }, { 0x53, 0, 2, "." }, { 0x1C, JOYK_EXT, 4, "Enter" }, { 0x4E, 0, 8, "+" } };
    for (int i = 0; i < 4; i++) {
        key(btn[i].sc, btn[i].ext);
        pos(kp, &j);
        check(j.dwButtons == btn[i].bit && j.dwButtonNumber == 1, "keypad %s: button %d (%x)", btn[i].name, i + 1,
              j.dwButtons);
        key(btn[i].sc, btn[i].ext | JOYK_UP);
    }
    for (int i = 0; i < 4; i++)
        key(btn[i].sc, btn[i].ext);
    pos(kp, &j);
    check(j.dwButtons == 15 && j.dwButtonNumber == 4, "all four buttons (%x, %u)", j.dwButtons, j.dwButtonNumber);
    JOYINFO ji;
    r = joyGetPos(kp, &ji);
    check(r == JOYERR_NOERROR && ji.wButtons == 15 && ji.wXpos == 32767, "joyGetPos buttons %x", ji.wButtons);
    for (int i = 0; i < 4; i++)
        key(btn[i].sc, btn[i].ext | JOYK_UP);

    tap(0x4A);
    tap(0x4A);
    pos(kp, &j);
    check(j.dwZpos == 32767 - 8192, "keypad - twice: throttle %u", j.dwZpos);
    /* only the requested fields are written */
    memset(&j, 0xAA, sizeof j);
    j.dwSize = sizeof j;
    j.dwFlags = JOY_RETURNZ;
    joyGetPosEx(kp, &j);
    check(j.dwZpos == 32767 - 8192 && j.dwXpos == 0xAAAAAAAA, "JOY_RETURNZ alone");
    tap(0x37);
    tap(0x37);
    pos(kp, &j);
    check(j.dwZpos == 32767, "keypad * twice: throttle back to %u", j.dwZpos);
    for (int i = 0; i < 20; i++)
        tap(0x37);
    pos(kp, &j);
    check(j.dwZpos == 65535, "throttle stops at the top (%u)", j.dwZpos);
    for (int i = 0; i < 8; i++)
        tap(0x4A);

    UINT t = 99;
    BOOL ok = joySetThreshold(kp, 1234) == JOYERR_NOERROR && joyGetThreshold(kp, &t) == JOYERR_NOERROR;
    check(ok && t == 1234, "joySetThreshold / joyGetThreshold (%u)", t);
    joySetThreshold(kp, 0);

    /* calibration: centre moved to a quarter, so the rest position reads right of centre */
    struct inf_joycal cal;
    memset(&cal, 0, sizeof cal);
    check(SYSCALL(SYS_JOY_CONTROL, JOYC_RANGE, kp, (u32)&cal) == 0 && cal.max[0] == 65535 && cal.center[0] == 32767,
          "device range 0..65535");
    cal.center[0] = 16384;
    check(SYSCALL(SYS_JOY_CONTROL, JOYC_CALIBRATE, kp, (u32)&cal) == 0, "JOYC_CALIBRATE");
    pos(kp, &j);
    check(j.dwXpos > 43000 && j.dwXpos < 44500 && j.dwYpos == 32767, "calibrated X at rest %u", j.dwXpos);
    memset(&j, 0, sizeof j);
    j.dwSize = sizeof j;
    j.dwFlags = JOY_RETURNX | JOY_RETURNRAWDATA;
    joyGetPosEx(kp, &j);
    check(j.dwXpos == 32767, "JOY_RETURNRAWDATA ignores the calibration (%u)", j.dwXpos);
    SYSCALL(SYS_JOY_CONTROL, JOYC_CALIBRATE, kp, 0);
    pos(kp, &j);
    check(j.dwXpos == 32767, "calibration removed (%u)", j.dwXpos);
}

/* ------------------------------------------------------------------ keys stay out of applications */
static void test_passkeys(HWND w)
{
    keys_numpad8 = keys_a = 0;
    SetForegroundWindow(w);
    SetFocus(w);
    pump(50);
    tap(0x48);
    tap(0x1E);          /* 'A': shows the window gets keys at all */
    pump(400);
    if (!keys_a) {
        logf("skip: the test window does not have the keyboard focus");
        return;
    }
    check(keys_numpad8 == 0, "keypad keys taken from applications while the joystick is on (%d)", keys_numpad8);
    SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, 1, 1);
    keys_numpad8 = 0;
    press(0x48);
    JOYINFOEX j;
    pos(kp, &j);
    release(0x48);
    pump(400);
    check(keys_numpad8 == 1 && j.dwYpos == 0, "KeypadPassKeys = 1: the key is typed and moves the stick (%d, %u)",
          keys_numpad8, j.dwYpos);
    SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, 1, 0);
}

/* ------------------------------------------------------------------ capture */
static void test_capture(HWND w)
{
    if (kp > 1) {
        logf("skip: capture messages exist for joysticks 1 and 2 only (keypad is %d)", kp + 1);
        return;
    }
    memset(&cap, 0, sizeof cap);
    check(joySetCapture(w, kp, 20, TRUE) == JOYERR_NOERROR, "joySetCapture");
    check(joySetCapture(w, kp, 20, TRUE) == JOYERR_NOCANDO, "joySetCapture twice: JOYERR_NOCANDO");
    check(joySetCapture(NULL, kp, 20, TRUE) == JOYERR_PARMS, "joySetCapture without a window: JOYERR_PARMS");
    pump(150);
    check(cap.moves == 0, "changed-only capture: no move while still (%d)", cap.moves);
    press(0x4D);
    pump(200);
    check(cap.moves >= 1 && LOWORD(cap.last_move) == 65535 && HIWORD(cap.last_move) == 32767,
          "MM_JOY1MOVE to the right (%d moves, %u,%u)", cap.moves, LOWORD(cap.last_move), HIWORD(cap.last_move));
    press(0x52);
    pump(200);
    check(cap.downs == 1 && cap.last_down == (JOY_BUTTON1CHG | JOY_BUTTON1) && LOWORD(cap.last_move) == 65535,
          "MM_JOY1BUTTONDOWN (%x)", (unsigned)cap.last_down);
    release(0x52);
    pump(200);
    check(cap.ups == 1 && cap.last_up == JOY_BUTTON1CHG, "MM_JOY1BUTTONUP (%x)", (unsigned)cap.last_up);
    release(0x4D);
    tap(0x4A);
    pump(200);
    check(cap.zmoves >= 1 && LOWORD(cap.last_z) < 32767, "MM_JOY1ZMOVE (%u)", LOWORD(cap.last_z));
    tap(0x37);
    /* threshold: a move smaller than it sends nothing */
    joySetThreshold(kp, 40000);
    int before = cap.moves;
    press(0x48);
    pump(200);
    release(0x48);
    pump(200);
    check(cap.moves == before, "a move within the threshold is not reported (%d)", cap.moves - before);
    joySetThreshold(kp, 0);
    check(joyReleaseCapture(kp) == JOYERR_NOERROR, "joyReleaseCapture");
    before = cap.moves;
    press(0x4B);
    pump(200);
    release(0x4B);
    pump(100);
    check(cap.moves == before, "no messages after the release");
    /* periodic capture: messages at the polling rate even when still */
    memset(&cap, 0, sizeof cap);
    joySetCapture(w, kp, 20, FALSE);
    pump(300);
    joyReleaseCapture(kp);
    check(cap.moves >= 5, "periodic capture posts while still (%d in 300 ms)", cap.moves);
}

/* ------------------------------------------------------------------ DirectInput */
static const GUID g_XAxis = { 0xA36D02E0, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_YAxis = { 0xA36D02E1, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_ZAxis = { 0xA36D02E2, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_RxAxis = { 0xA36D02F4, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_RyAxis = { 0xA36D02F5, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_RzAxis = { 0xA36D02E3, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_Slider = { 0xA36D02E4, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_POV = { 0xA36D02F2, 0xC9F3, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_Joystick = { 0x6F1D2B70, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
static const GUID g_IID_Device2A = { 0x5944E682, 0xC92E, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };

/* the application's own copy of the joystick formats, as games link it from dinput.lib */
#define AX(g, o, f) { &g, o, 0x80FFFF03, f }
#define BT(n) { NULL, 48 + (n), 0x80FFFF0C, 0 }
#define BT8(n) BT(n), BT(n + 1), BT(n + 2), BT(n + 3), BT(n + 4), BT(n + 5), BT(n + 6), BT(n + 7)
#define POVS { &g_POV, 32, 0x80FFFF10, 0 }, { &g_POV, 36, 0x80FFFF10, 0 }, { &g_POV, 40, 0x80FFFF10, 0 }, \
             { &g_POV, 44, 0x80FFFF10, 0 }
#define AXES(b, f) AX(g_XAxis, b, f), AX(g_YAxis, b + 4, f), AX(g_ZAxis, b + 8, f), AX(g_RxAxis, b + 12, f), \
                   AX(g_RyAxis, b + 16, f), AX(g_RzAxis, b + 20, f), AX(g_Slider, b + 24, f), AX(g_Slider, b + 28, f)
static DIOBJECTDATAFORMAT js_objs[] = { AXES(0, 0), POVS, BT8(0), BT8(8), BT8(16), BT8(24) };
static DIDATAFORMAT js_fmt = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(DIJOYSTATE),
                               sizeof js_objs / sizeof js_objs[0], js_objs };
static DIOBJECTDATAFORMAT js2_objs[] = { AXES(0, DIDOI_ASPECTPOSITION), POVS, BT8(0), BT8(8), BT8(16), BT8(24),
                                         AXES(176, DIDOI_ASPECTVELOCITY), AXES(208, DIDOI_ASPECTACCEL) };
static DIDATAFORMAT js2_fmt = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(DIJOYSTATE2),
                                sizeof js2_objs / sizeof js2_objs[0], js2_objs };

static int ndev_found;
static GUID found_guid;
static char found_name[260];
static BOOL CALLBACK dev_cb(LPCDIDEVICEINSTANCEA d, LPVOID ref)
{
    ndev_found++;
    found_guid = d->guidInstance;
    lstrcpynA(found_name, d->tszInstanceName, sizeof found_name);
    logf("EnumDevices: \"%s\" / \"%s\" type %08x usage %u:%u", d->tszInstanceName, d->tszProductName,
         (unsigned)d->dwDevType, d->wUsagePage, d->wUsage);
    return DIENUM_CONTINUE;
}

static int nobj_axes, nobj_buttons, nobj_pov;
static BOOL CALLBACK obj_cb(LPCDIDEVICEOBJECTINSTANCEA o, LPVOID ref)
{
    if (o->dwType & DIDFT_AXIS)
        nobj_axes++;
    if (o->dwType & DIDFT_BUTTON)
        nobj_buttons++;
    if (o->dwType & DIDFT_POV)
        nobj_pov++;
    logf("object \"%s\" type %08x ofs %u", o->tszName, (unsigned)o->dwType, (unsigned)o->dwOfs);
    return DIENUM_CONTINUE;
}

static void set_range(LPDIRECTINPUTDEVICEA dev, DWORD how, DWORD obj, LONG lo, LONG hi)
{
    DIPROPRANGE r;
    r.diph.dwSize = sizeof r;
    r.diph.dwHeaderSize = sizeof r.diph;
    r.diph.dwHow = how;
    r.diph.dwObj = obj;
    r.lMin = lo;
    r.lMax = hi;
    IDirectInputDevice_SetProperty(dev, DIPROP_RANGE, &r.diph);
}

static HRESULT set_dword(LPDIRECTINPUTDEVICEA dev, REFGUID prop, DWORD how, DWORD obj, DWORD v)
{
    DIPROPDWORD p;
    p.diph.dwSize = sizeof p;
    p.diph.dwHeaderSize = sizeof p.diph;
    p.diph.dwHow = how;
    p.diph.dwObj = obj;
    p.dwData = v;
    return IDirectInputDevice_SetProperty(dev, prop, &p.diph);
}

static HRESULT state(LPDIRECTINPUTDEVICE2A d2, DIJOYSTATE *s)
{
    IDirectInputDevice2_Poll(d2);
    return IDirectInputDevice2_GetDeviceState(d2, sizeof *s, s);
}

static void test_dinput(HWND w)
{
    LPDIRECTINPUTA di;
    HRESULT hr = DirectInputCreateA(GetModuleHandleA(NULL), 0x0500, &di, NULL);
    check(hr == DI_OK, "DirectInputCreateA (%x)", (unsigned)hr);
    if (hr != DI_OK)
        return;
    int connected = 0;
    for (int s = 0; s < JOY_MAX_SLOTS; s++) {
        struct inf_joyinfo ji;
        memset(&ji, 0, sizeof ji);
        ji.size = sizeof ji;
        SYSCALL(SYS_JOY_INFO, s, (u32)&ji);
        connected += (ji.flags & JOYI_CONNECTED) != 0;
    }
    ndev_found = 0;
    IDirectInput_EnumDevices(di, DIDEVTYPE_JOYSTICK, dev_cb, NULL, DIEDFL_ATTACHEDONLY);
    check(ndev_found == connected && !lstrcmpA(found_name, "Keypad Joystick"), "EnumDevices(JOYSTICK): %d, \"%s\"",
          ndev_found, found_name);
    int all = ndev_found;
    ndev_found = 0;
    IDirectInput_EnumDevices(di, 0, dev_cb, NULL, 0);
    check(ndev_found == all + 2, "EnumDevices(all): keyboard, mouse and the joystick (%d)", ndev_found);
    ndev_found = 0;
    IDirectInput_EnumDevices(di, DIDEVTYPE_JOYSTICK, dev_cb, NULL, DIEDFL_ATTACHEDONLY);
    check(IDirectInput_GetDeviceStatus(di, &found_guid) == DI_OK, "GetDeviceStatus");

    LPDIRECTINPUTDEVICEA dev;
    hr = IDirectInput_CreateDevice(di, &found_guid, &dev, NULL);
    check(hr == DI_OK, "CreateDevice (%x)", (unsigned)hr);
    if (hr != DI_OK)
        return;
    LPDIRECTINPUTDEVICE2A d2 = NULL;
    check(IDirectInputDevice_QueryInterface(dev, &g_IID_Device2A, (void **)&d2) == DI_OK, "QI IDirectInputDevice2A");
    DIDEVCAPS caps;
    memset(&caps, 0, sizeof caps);
    caps.dwSize = sizeof caps;
    IDirectInputDevice_GetCapabilities(dev, &caps);
    check(caps.dwAxes == 3 && caps.dwButtons == 4 && caps.dwPOVs == 0 && (caps.dwFlags & DIDC_ATTACHED) &&
              (caps.dwFlags & DIDC_POLLEDDEVICE) && GET_DIDEVICE_TYPE(caps.dwDevType) == DIDEVTYPE_JOYSTICK,
          "GetCapabilities: %u axes %u buttons %u POVs flags %x", caps.dwAxes, caps.dwButtons, caps.dwPOVs,
          caps.dwFlags);
    nobj_axes = nobj_buttons = nobj_pov = 0;
    IDirectInputDevice_EnumObjects(dev, obj_cb, NULL, DIDFT_ALL);
    check(nobj_axes == 3 && nobj_buttons == 4 && nobj_pov == 0, "EnumObjects: %d axes, %d buttons", nobj_axes,
          nobj_buttons);
    check(IDirectInputDevice_SetDataFormat(dev, &js_fmt) == DI_OK, "SetDataFormat DIJOYSTATE");
    check(IDirectInputDevice_SetCooperativeLevel(dev, w, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND) == DI_OK,
          "SetCooperativeLevel background");
    set_range(dev, DIPH_DEVICE, 0, -1000, 1000);
    check(set_dword(dev, DIPROP_BUFFERSIZE, DIPH_DEVICE, 0, 32) == DI_OK, "DIPROP_BUFFERSIZE");
    DIPROPRANGE rg;
    rg.diph.dwSize = sizeof rg;
    rg.diph.dwHeaderSize = sizeof rg.diph;
    rg.diph.dwHow = DIPH_BYOFFSET;
    rg.diph.dwObj = DIJOFS_Y;
    hr = IDirectInputDevice_GetProperty(dev, DIPROP_RANGE, &rg.diph);
    check(hr == DI_OK && rg.lMin == -1000 && rg.lMax == 1000, "DIPROP_RANGE by offset: %d..%d", rg.lMin, rg.lMax);
    DIPROPDWORD pd;
    pd.diph.dwSize = sizeof pd;
    pd.diph.dwHeaderSize = sizeof pd.diph;
    pd.diph.dwHow = DIPH_DEVICE;
    pd.diph.dwObj = 0;
    hr = IDirectInputDevice_GetProperty(dev, DIPROP_JOYSTICKID, &pd.diph);
    check(hr == DI_OK && pd.dwData == (DWORD)kp, "DIPROP_JOYSTICKID %u", pd.dwData);
    DIJOYSTATE s;
    check(state(d2, &s) == DIERR_NOTACQUIRED, "GetDeviceState before Acquire: DIERR_NOTACQUIRED");
    check(IDirectInputDevice_Acquire(dev) == DI_OK, "Acquire");
    check(IDirectInputDevice2_Poll(d2) == DI_OK, "Poll");
    hr = state(d2, &s);
    check(hr == DI_OK && s.lX == 0 && s.lY == 0 && s.lZ == 0 && s.rgdwPOV[0] == 0xFFFFFFFF &&
              s.rgdwPOV[3] == 0xFFFFFFFF && !s.rgbButtons[0] && s.lRz == 0,
          "DIJOYSTATE at rest: %d %d %d POV %x", s.lX, s.lY, s.lZ, s.rgdwPOV[0]);
    press(0x4B);
    state(d2, &s);
    check(s.lX == -1000 && s.lY == 0, "keypad 4: lX %d", s.lX);
    release(0x4B);
    press(0x51);
    press(0x52);
    state(d2, &s);
    check(s.lX == 1000 && s.lY == 1000 && s.rgbButtons[0] == 0x80 && !s.rgbButtons[1], "keypad 3 + 0: %d %d button %x",
          s.lX, s.lY, s.rgbButtons[0]);
    release(0x52);
    release(0x51);
    key(0x1C, JOYK_EXT);
    state(d2, &s);
    check(s.rgbButtons[2] == 0x80 && !s.rgbButtons[0], "keypad Enter: button 3");
    key(0x1C, JOYK_EXT | JOYK_UP);

    /* throttle with its own range and a dead zone */
    set_range(dev, DIPH_BYOFFSET, DIJOFS_Z, 0, 255);
    tap(0x4A);
    tap(0x4A);
    state(d2, &s);
    check(s.lZ == 95, "lZ in 0..255 after two steps down: %d", s.lZ);
    check(set_dword(dev, DIPROP_DEADZONE, DIPH_BYOFFSET, DIJOFS_Z, 3000) == DI_OK, "DIPROP_DEADZONE on Z");
    state(d2, &s);
    check(s.lZ == 127 && s.lX == 0, "inside the dead zone Z reads centred: %d", s.lZ);
    set_dword(dev, DIPROP_DEADZONE, DIPH_BYOFFSET, DIJOFS_Z, 0);
    tap(0x37);
    tap(0x37);

    /* buffered data */
    DIDEVICEOBJECTDATA od[32];
    DWORD n = 32;
    IDirectInputDevice_GetDeviceData(dev, sizeof od[0], od, &n, 0);     /* drain */
    press(0x4D);
    Sleep(60);
    release(0x4D);
    press(0x53);
    Sleep(60);
    release(0x53);
    Sleep(60);
    n = 32;
    hr = IDirectInputDevice_GetDeviceData(dev, sizeof od[0], od, &n, 0);
    int xr = 0, xc = 0, bd = 0, bu = 0;
    for (DWORD i = 0; i < n; i++) {
        logf("event ofs %u data %d seq %u", (unsigned)od[i].dwOfs, (int)od[i].dwData, (unsigned)od[i].dwSequence);
        if (od[i].dwOfs == DIJOFS_X && (LONG)od[i].dwData == 1000)
            xr++;
        if (od[i].dwOfs == DIJOFS_X && (LONG)od[i].dwData == 0)
            xc++;
        if (od[i].dwOfs == DIJOFS_BUTTON1 && od[i].dwData == 0x80)
            bd++;
        if (od[i].dwOfs == DIJOFS_BUTTON1 && od[i].dwData == 0)
            bu++;
    }
    check(hr == DI_OK && xr == 1 && xc == 1 && bd == 1 && bu == 1, "GetDeviceData: X right and back, button 2 down/up");

    /* DIJOYSTATE2 on a second device, default range */
    LPDIRECTINPUTDEVICEA dv2;
    if (IDirectInput_CreateDevice(di, &g_Joystick, &dv2, NULL) == DI_OK) {
        LPDIRECTINPUTDEVICE2A e2;
        IDirectInputDevice_QueryInterface(dv2, &g_IID_Device2A, (void **)&e2);
        check(IDirectInputDevice_SetDataFormat(dv2, &js2_fmt) == DI_OK, "SetDataFormat DIJOYSTATE2");
        IDirectInputDevice_SetCooperativeLevel(dv2, w, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
        IDirectInputDevice_Acquire(dv2);
        press(0x48);
        press(0x4E);
        DIJOYSTATE2 s2;
        memset(&s2, 0x55, sizeof s2);
        IDirectInputDevice2_Poll(e2);
        hr = IDirectInputDevice2_GetDeviceState(e2, sizeof s2, &s2);
        check(hr == DI_OK && s2.lX == 32767 && s2.lY == 0 && s2.rgbButtons[3] == 0x80 && s2.lVX == 0 &&
                  s2.rgbButtons[100] == 0 && s2.rgdwPOV[0] == 0xFFFFFFFF,
              "DIJOYSTATE2 via GUID_Joystick: %d %d button 4 %x", s2.lX, s2.lY, s2.rgbButtons[3]);
        release(0x4E);
        release(0x48);
        check(IDirectInputDevice2_GetDeviceState(e2, sizeof(DIJOYSTATE), &s2) == DIERR_INVALIDPARAM,
              "GetDeviceState with the wrong size");
        IDirectInputDevice_Unacquire(dv2);
        IDirectInputDevice2_Release(e2);
        IDirectInputDevice_Release(dv2);
    } else {
        check(FALSE, "CreateDevice(GUID_Joystick)");
    }

    /* unplugged under an acquired device */
    SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, 0, 0);
    check(state(d2, &s) == DIERR_INPUTLOST, "switched off while acquired: DIERR_INPUTLOST");
    ndev_found = 0;
    IDirectInput_EnumDevices(di, DIDEVTYPE_JOYSTICK, dev_cb, NULL, DIEDFL_ATTACHEDONLY);
    check(ndev_found == connected - 1, "EnumDevices(ATTACHEDONLY) without the keypad when off (%d)", ndev_found);
    SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, 1, 0);
    check(state(d2, &s) == DI_OK, "back on: GetDeviceState works again");
    IDirectInputDevice_Unacquire(dev);
    IDirectInputDevice2_Release(d2);
    IDirectInputDevice_Release(dev);
    IDirectInput_Release(di);
}

/* ------------------------------------------------------------------ a real (virtio) controller */
/* does C:\INFINITY\JOYTEST.CFG contain this (lower-case) word? */
static BOOL cfg_says(const char *word)
{
    char b[64] = "";
    HANDLE f = CreateFileA("C:\\INFINITY\\JOYTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD n = 0;
    ReadFile(f, b, sizeof b - 1, &n, NULL);
    CloseHandle(f);
    b[n] = 0;
    CharLowerA(b);
    int wl = lstrlenA(word);
    for (int i = 0; i + wl <= (int)n; i++)
        if (!memcmp(b + i, word, wl))
            return TRUE;
    return FALSE;
}

static void test_virtio(void)
{
    if (cfg_says("virtio")) {
        /* the QEMU tablet stands in for a joystick: take it now, as a hotplug */
        check(set_reg_dword("TabletAsJoystick", 1), "registry: TabletAsJoystick = 1");
        joyConfigChanged(0);
    }
    int vs = -1;
    struct inf_joyinfo ji;
    for (int s = 0; s < JOY_MAX_SLOTS; s++) {
        memset(&ji, 0, sizeof ji);
        ji.size = sizeof ji;
        SYSCALL(SYS_JOY_INFO, s, (u32)&ji);
        if ((ji.flags & JOYI_VIRTIO) && (ji.flags & JOYI_CONNECTED)) {
            vs = s;
            break;
        }
    }
    if (vs < 0) {
        logf("no virtio controller (run_joytest.sh virtio adds one)");
        return;
    }
    logf("virtio controller: joystick %d \"%s\", axes %02x, %u buttons; waiting for input", vs + 1, ji.name, ji.axes,
         ji.nbuttons);
    logf("the virtio controller is joystick %d, the keypad joystick %d", vs + 1, kp + 1);
    JOYCAPSA c;
    MMRESULT r = joyGetDevCapsA(vs, &c, sizeof c);
    check(r == JOYERR_NOERROR && c.wNumButtons == ji.nbuttons, "joyGetDevCaps on the virtio controller: \"%s\"",
          c.szPname);
    BOOL lo = FALSE, hi = FALSE, btn = FALSE, ylo = FALSE;
    DWORD t0 = GetTickCount();
    JOYINFOEX j;
    while (GetTickCount() - t0 < 40000 && !(lo && hi && btn && ylo)) {
        if (pos(vs, &j)) {
            if (j.dwXpos < 8000 && !lo)
                logf("virtio: X %u", j.dwXpos), lo = TRUE;
            if (j.dwXpos > 57000 && !hi)
                logf("virtio: X %u", j.dwXpos), hi = TRUE;
            if (j.dwYpos < 8000 && !ylo)
                logf("virtio: Y %u", j.dwYpos), ylo = TRUE;
            if ((j.dwButtons & 1) && !btn)
                logf("virtio: buttons %x", j.dwButtons), btn = TRUE;
        }
        Sleep(10);
    }
    check(lo && hi && ylo, "virtio controller axes follow the device");
    check(btn, "virtio controller button 1");
    set_reg_dword("TabletAsJoystick", 0);
}

/* ------------------------------------------------------------------ the real keyboard */
/* run_joytest.sh keys types keypad 4, 2 and 0 on QEMU's PS/2 keyboard */
static void test_ps2_keys(void)
{
    if (!cfg_says("keys"))
        return;
    SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, 1, 0);
    logf("waiting for keypad keys from the PS/2 keyboard");
    BOOL left = FALSE, down = FALSE, b1 = FALSE;
    DWORD t0 = GetTickCount();
    JOYINFOEX j;
    while (GetTickCount() - t0 < 40000 && !(left && down && b1)) {
        if (pos(kp, &j)) {
            if (j.dwXpos == 0 && !left)
                logf("PS/2: X %u", j.dwXpos), left = TRUE;
            if (j.dwYpos == 65535 && !down)
                logf("PS/2: Y %u", j.dwYpos), down = TRUE;
            if ((j.dwButtons & 1) && !b1)
                logf("PS/2: buttons %x", j.dwButtons), b1 = TRUE;
        }
        Sleep(5);
    }
    check(left && down, "keypad 4 and 2 on the PS/2 keyboard move the stick");
    check(b1, "keypad 0 on the PS/2 keyboard is button 1");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    InfUserStartSystem(NULL);
    logf("start");
    test_kernel_disabled();
    test_enable();
    test_winmm();
    HWND w = make_window();
    test_passkeys(w);
    test_capture(w);
    test_dinput(w);
    test_virtio();
    test_ps2_keys();
    /* leave the setting as it was found */
    set_reg_dword("KeypadJoystick", 0);
    joyConfigChanged(0);
    JOYINFOEX j;
    check(!pos(kp, &j), "switched off again through the registry");
    DestroyWindow(w);
    logf("done, %d passed, %d failed", passed, failed);
    return failed;
}
