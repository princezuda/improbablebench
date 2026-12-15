/*
 * WINMM joystick functions on the kernel's game controllers (SYS_JOY_*).
 *
 * Sixteen joystick ids exist, as with the Windows 95 driver; the first four
 * are the kernel's slots. Positions are 0..65535 on every axis with the
 * stick centred at 32767. joySetCapture starts a polling thread per captured
 * joystick that posts MM_JOYxMOVE / MM_JOYxZMOVE / MM_JOYxBUTTONDOWN /
 * MM_JOYxBUTTONUP to the window, honouring the movement threshold.
 */
#include "winmm.h"

#define JOY_SLOTS 16
#define JOY_PERIOD_MIN 10
#define JOY_PERIOD_MAX 1000
#define JOY_DEADZONE 2048               /* JOY_USEDEADZONE: +-1/16 of the half range */

static UINT joy_threshold[JOY_SLOTS];

static BOOL kinfo(UINT id, struct inf_joyinfo *ji)
{
    if (id >= JOY_MAX_SLOTS)
        return FALSE;
    memset(ji, 0, sizeof *ji);
    ji->size = sizeof *ji;
    u32 r = SYSCALL(SYS_JOY_INFO, id, (u32)ji);
    return !SYSERR(r) && (ji->flags & JOYI_PRESENT);
}

static BOOL kstate(UINT id, struct inf_joystate *st)
{
    if (id >= JOY_MAX_SLOTS)
        return FALSE;
    memset(st, 0, sizeof *st);
    st->size = sizeof *st;
    u32 r = SYSCALL(SYS_JOY_STATE, id, (u32)st);
    return !SYSERR(r) && (st->flags & JOYI_CONNECTED);
}

UINT WINAPI joyGetNumDevs(void) { return JOY_SLOTS; }

static void fill_caps(const struct inf_joyinfo *ji, JOYCAPSA *c)
{
    memset(c, 0, sizeof *c);
    if (ji->flags & JOYI_VIRTIO) {
        c->wMid = (WORD)ji->vendor;
        c->wPid = (WORD)ji->product;
    } else {
        c->wMid = 1;                    /* MM_MICROSOFT */
        c->wPid = 12;                   /* MM_PC_JOYSTICK */
    }
    mm_strlcpy(c->szPname, ji->name, sizeof c->szPname);
    c->wXmax = c->wYmax = c->wZmax = c->wRmax = c->wUmax = c->wVmax = 65535;
    c->wNumButtons = ji->nbuttons;
    c->wPeriodMin = JOY_PERIOD_MIN;
    c->wPeriodMax = JOY_PERIOD_MAX;
    c->wCaps = ((ji->axes & JOYA_Z) ? JOYCAPS_HASZ : 0) | ((ji->axes & JOYA_R) ? JOYCAPS_HASR : 0) |
               ((ji->axes & JOYA_U) ? JOYCAPS_HASU : 0) | ((ji->axes & JOYA_V) ? JOYCAPS_HASV : 0) |
               ((ji->flags & JOYI_POV) ? JOYCAPS_HASPOV | JOYCAPS_POV4DIR | JOYCAPS_POVCTS : 0);
    c->wMaxAxes = JOY_MAX_AXES;
    c->wNumAxes = ji->naxes;
    c->wMaxButtons = JOY_MAX_BUTTONS;
    mm_strlcpy(c->szRegKey, "DINPUT.DLL", sizeof c->szRegKey);
    c->szOEMVxD[0] = 0;
}

MMRESULT WINAPI joyGetDevCapsA(UINT_PTR id, LPJOYCAPSA caps, UINT size)
{
    if (!caps)
        return MMSYSERR_INVALPARAM;
    JOYCAPSA c;
    if (id == (UINT_PTR)-1) {
        /* the driver's own record: only the registry key */
        memset(&c, 0, sizeof c);
        mm_strlcpy(c.szRegKey, "DINPUT.DLL", sizeof c.szRegKey);
    } else {
        if (id >= JOY_SLOTS)
            return JOYERR_PARMS;
        struct inf_joyinfo ji;
        if (!kinfo((UINT)id, &ji))
            return JOYERR_PARMS;
        fill_caps(&ji, &c);
    }
    memcpy(caps, &c, MIN(size, (UINT)sizeof c));
    return JOYERR_NOERROR;
}

MMRESULT WINAPI joyGetDevCapsW(UINT_PTR id, LPJOYCAPSW caps, UINT size)
{
    if (!caps)
        return MMSYSERR_INVALPARAM;
    JOYCAPSA a;
    MMRESULT r = joyGetDevCapsA(id, &a, sizeof a);
    if (r != JOYERR_NOERROR)
        return r;
    JOYCAPSW w;
    memset(&w, 0, sizeof w);
    w.wMid = a.wMid;
    w.wPid = a.wPid;
    mm_a2w(a.szPname, w.szPname, MAXPNAMELEN);
    /* the numeric fields are laid out alike between the two names */
    memcpy(&w.wXmin, &a.wXmin, (BYTE *)&a.szRegKey - (BYTE *)&a.wXmin);
    mm_a2w(a.szRegKey, w.szRegKey, MAXPNAMELEN);
    mm_a2w(a.szOEMVxD, w.szOEMVxD, MAX_JOYSTICKOEMVXDNAME);
    memcpy(caps, &w, MIN(size, (UINT)sizeof w));
    return JOYERR_NOERROR;
}

MMRESULT WINAPI joyGetPos(UINT id, LPJOYINFO ji)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    if (!ji)
        return MMSYSERR_INVALPARAM;
    struct inf_joystate st;
    if (!kstate(id, &st)) {
        memset(ji, 0, sizeof *ji);
        return JOYERR_UNPLUGGED;
    }
    ji->wXpos = st.axes[0];
    ji->wYpos = st.axes[1];
    ji->wZpos = st.axes[2];
    ji->wButtons = st.buttons & 0xF;
    return JOYERR_NOERROR;
}

static DWORD deadzone(DWORD v) { return (v > 32767 - JOY_DEADZONE && v < 32767 + JOY_DEADZONE) ? 32767 : v; }

MMRESULT WINAPI joyGetPosEx(UINT id, LPJOYINFOEX ji)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    if (!ji)
        return MMSYSERR_INVALPARAM;
    if (ji->dwSize != sizeof(JOYINFOEX))
        return JOYERR_PARMS;
    struct inf_joystate st;
    if (!kstate(id, &st))
        return JOYERR_UNPLUGGED;
    DWORD f = ji->dwFlags;
    /* the calibration flags ask for uncalibrated readings */
    BOOL raw = (f & JOY_RETURNRAWDATA) || (f & 0x0FFF0000);
    DWORD *out[6] = { &ji->dwXpos, &ji->dwYpos, &ji->dwZpos, &ji->dwRpos, &ji->dwUpos, &ji->dwVpos };
    static const DWORD want[6] = { JOY_RETURNX, JOY_RETURNY, JOY_RETURNZ, JOY_RETURNR, JOY_RETURNU, JOY_RETURNV };
    for (int a = 0; a < 6; a++) {
        if (!(f & want[a]))
            continue;
        DWORD v = raw ? st.raw[a] : st.axes[a];
        if ((f & JOY_USEDEADZONE) && !raw && a < 2)
            v = deadzone(v);
        *out[a] = v;
    }
    if (f & JOY_RETURNBUTTONS) {
        ji->dwButtons = st.buttons;
        DWORD n = 0;
        for (DWORD b = st.buttons; b; b &= b - 1)
            n++;
        ji->dwButtonNumber = n;
    }
    if (f & (JOY_RETURNPOV | JOY_RETURNPOVCTS)) {
        DWORD p = st.pov;
        if (p != 0xFFFF && !(f & JOY_RETURNPOVCTS)) {
            /* four directions: the nearest quadrant, diagonals going clockwise */
            p = ((p + 4499) / 9000 % 4) * 9000;
        }
        ji->dwPOV = p;
    }
    return JOYERR_NOERROR;
}

MMRESULT WINAPI joyGetThreshold(UINT id, LPUINT t)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    if (!t)
        return MMSYSERR_INVALPARAM;
    *t = joy_threshold[id];
    return JOYERR_NOERROR;
}

MMRESULT WINAPI joySetThreshold(UINT id, UINT t)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    joy_threshold[id] = t;
    return JOYERR_NOERROR;
}

/* ------------------------------------------------------------------ capture */
typedef BOOL(WINAPI *ISWINDOW)(HWND);
static ISWINDOW is_window;

typedef struct {
    HWND hwnd;
    UINT period;
    BOOL changed;
    HANDLE thread;
    volatile LONG stop;
} CAPTURE;
static CAPTURE captures[2];

static BOOL window_ok(HWND h)
{
    if (!is_window) {
        HMODULE u = GetModuleHandleA("USER32.DLL");
        if (u)
            is_window = (ISWINDOW)GetProcAddress(u, "IsWindow");
    }
    return h && (!is_window || is_window(h));
}

static DWORD diff(DWORD a, DWORD b) { return a > b ? a - b : b - a; }

static DWORD WINAPI capture_main(LPVOID p)
{
    UINT id = (UINT)(UINT_PTR)p;
    CAPTURE *c = &captures[id];
    DWORD lx = 0, ly = 0, lz = 0, lb = 0;
    BOOL first = TRUE;
    while (!c->stop) {
        Sleep(c->period);
        if (c->stop)
            break;
        if (!window_ok(c->hwnd))
            break;                      /* the window is gone: the capture ends with it */
        struct inf_joystate st;
        if (!kstate(id, &st))
            continue;
        DWORD x = st.axes[0], y = st.axes[1], z = st.axes[2], b = st.buttons & 0xF;
        DWORD th = joy_threshold[id];
        LPARAM xy = MAKELONG((WORD)x, (WORD)y);
        if (first) {
            lx = x, ly = y, lz = z, lb = b;
            first = FALSE;
            if (!c->changed)
                mm_post_message(c->hwnd, MM_JOY1MOVE + id, b, xy);
            continue;
        }
        /* buttons first, so a press is reported at the position it happened */
        DWORD chg = b ^ lb;
        if (chg & b)
            mm_post_message(c->hwnd, MM_JOY1BUTTONDOWN + id, ((chg & b) << 8) | b, xy);
        if (chg & ~b)
            mm_post_message(c->hwnd, MM_JOY1BUTTONUP + id, ((chg & ~b & 0xF) << 8) | b, xy);
        lb = b;
        if (!c->changed || diff(x, lx) > th || diff(y, ly) > th) {
            if (!c->changed || x != lx || y != ly) {
                mm_post_message(c->hwnd, MM_JOY1MOVE + id, b, xy);
                lx = x;
                ly = y;
            }
        }
        if (diff(z, lz) > th && z != lz) {
            mm_post_message(c->hwnd, MM_JOY1ZMOVE + id, b, (WORD)z);
            lz = z;
        }
    }
    mm_lock();
    if (!c->stop) {
        /* ended by itself (window destroyed): free the slot */
        CloseHandle(c->thread);
        c->thread = NULL;
        c->hwnd = NULL;
    }
    mm_unlock();
    return 0;
}

MMRESULT WINAPI joySetCapture(HWND h, UINT id, UINT period, WINBOOL changed)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    if (id >= 2)
        return JOYERR_PARMS;            /* the capture messages exist for joysticks 1 and 2 only */
    if (!window_ok(h))
        return JOYERR_PARMS;
    struct inf_joystate st;
    if (!kstate(id, &st))
        return JOYERR_UNPLUGGED;
    if (period < JOY_PERIOD_MIN)
        period = JOY_PERIOD_MIN;
    if (period > JOY_PERIOD_MAX)
        period = JOY_PERIOD_MAX;
    mm_lock();
    CAPTURE *c = &captures[id];
    if (c->thread) {
        mm_unlock();
        return JOYERR_NOCANDO;
    }
    c->hwnd = h;
    c->period = period;
    c->changed = changed;
    c->stop = 0;
    c->thread = CreateThread(NULL, 0, capture_main, (LPVOID)(UINT_PTR)id, 0, NULL);
    MMRESULT r = c->thread ? JOYERR_NOERROR : JOYERR_NOCANDO;
    mm_unlock();
    return r;
}

MMRESULT WINAPI joyReleaseCapture(UINT id)
{
    if (id >= JOY_SLOTS)
        return JOYERR_PARMS;
    if (id >= 2)
        return JOYERR_NOERROR;
    mm_lock();
    CAPTURE *c = &captures[id];
    HANDLE t = c->thread;
    if (!t) {
        mm_unlock();
        return JOYERR_NOERROR;
    }
    c->stop = 1;
    c->thread = NULL;
    c->hwnd = NULL;
    mm_unlock();
    WaitForSingleObject(t, 3000);
    CloseHandle(t);
    return JOYERR_NOERROR;
}

/* Control Panel / setup programs: the settings in the registry changed */
MMRESULT WINAPI joyConfigChanged(DWORD flags)
{
    SYSCALL(SYS_JOY_CONTROL, JOYC_RELOAD);
    return JOYERR_NOERROR;
}
