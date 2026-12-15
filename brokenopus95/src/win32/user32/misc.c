/* The rest of USER: sounds, shutdown, display settings and monitors,
 * window-station and DDE entry points (present so programs load and fall
 * back cleanly), help, and the crash dialog shown for faulting programs. */
#include "user.h"

/* ------------------------------------------------------------------ sounds */
typedef BOOL(WINAPI *PLAYSOUNDA)(LPCSTR, HMODULE, DWORD);
/* USER32 is one image shared by every process, so a function pointer into
 * WINMM (mapped per process, or not at all) cannot be cached in its data:
 * look it up in the calling process each time */
void user_play_sound(const char *event)
{
    HMODULE m = GetModuleHandleA("WINMM.DLL");
    if (!m)
        m = LoadLibraryA("WINMM.DLL");
    PLAYSOUNDA play_sound = m ? (PLAYSOUNDA)GetProcAddress(m, "PlaySoundA") : NULL;
    if (play_sound && play_sound(event, NULL, SND_ALIAS | SND_ASYNC | SND_NODEFAULT))
        return;
    SYSCALL(SYS_BEEP, 750, 120);
}

BOOL WINAPI MessageBeep(UINT type)
{
    const char *ev = "SystemDefault";
    switch (type) {
    case MB_ICONHAND: ev = "SystemHand"; break;
    case MB_ICONQUESTION: ev = "SystemQuestion"; break;
    case MB_ICONEXCLAMATION: ev = "SystemExclamation"; break;
    case MB_ICONASTERISK: ev = "SystemAsterisk"; break;
    case 0xFFFFFFFF:
        SYSCALL(SYS_BEEP, 750, 120);
        return TRUE;
    }
    user_play_sound(ev);
    return TRUE;
}

/* ------------------------------------------------------------------ shutdown */
BOOL WINAPI ExitWindowsEx(UINT flags, DWORD reason)
{
    BOOL force = (flags & EWX_FORCE) != 0;
    HWND list[256];
    int n = 0;
    LOCK();
    for (WND *w = desktop_wnd->child; w && n < 256; w = w->next)
        if (w->pid != GetCurrentProcessId() || w->tid == GetCurrentThreadId())
            list[n++] = w->self;
    UNLOCK();
    if (!force)
        for (int i = 0; i < n; i++) {
            DWORD_PTR ok = TRUE;
            if (IsWindow(list[i]) &&
                SendMessageTimeoutA(list[i], WM_QUERYENDSESSION, 0, 0, SMTO_ABORTIFHUNG, 5000, &ok) && !ok) {
                user_log("shutdown refused by window %p", list[i]);
                return FALSE;
            }
        }
    for (int i = 0; i < n; i++)
        if (IsWindow(list[i]))
            SendMessageTimeoutA(list[i], WM_ENDSESSION, TRUE, 0, SMTO_ABORTIFHUNG, 3000, NULL);
    UINT mode = flags & 0xF;
    if (mode == EWX_LOGOFF) {
        /* no users to log off: the shell restarts */
        if (shell_hwnd)
            PostMessageA(shell_hwnd, WM_CLOSE, 0, 0);
        return TRUE;
    }
    user_play_sound("SystemExit");
    Sleep(200);
    SYSCALL(SYS_SHUTDOWN, (mode & EWX_REBOOT) ? 1 : 2);
    return TRUE;
}

BOOL WINAPI LockWorkStation(void) { return FALSE; }

/* ------------------------------------------------------------------ display settings */
static int mode_list(u32 *modes, int max)
{
    int n = (int)SYSCALL(SYS_DISPLAY_MODES, (u32)modes, max);
    return n < 0 ? 0 : n;
}

static void fill_devmode(DEVMODEA *dm, int w, int h, int bpp)
{
    WORD size = dm->dmSize ? dm->dmSize : sizeof(DEVMODEA);
    memset(dm, 0, size < sizeof(DEVMODEA) ? size : sizeof(DEVMODEA));
    lstrcpynA((char *)dm->dmDeviceName, "Infinity Display", CCHDEVICENAME);
    dm->dmSpecVersion = DM_SPECVERSION;
    dm->dmSize = size;
    dm->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
    dm->dmBitsPerPel = bpp;
    dm->dmPelsWidth = w;
    dm->dmPelsHeight = h;
    dm->dmDisplayFrequency = disp_info && disp_info->refresh_hz ? disp_info->refresh_hz : 60;
}

BOOL WINAPI EnumDisplaySettingsExA(LPCSTR dev, DWORD mode, LPDEVMODEA dm, DWORD flags)
{
    if (!dm)
        return FALSE;
    if (mode == ENUM_CURRENT_SETTINGS || mode == ENUM_REGISTRY_SETTINGS) {
        fill_devmode(dm, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN], InfScreenDepth());
        return TRUE;
    }
    u32 modes[32];
    int n = mode_list(modes, 32);
    /* every resolution in 8, 16 and 32 bits: games ask for 8 and are given a palette emulation */
    static const int depths[3] = { 8, 16, 32 };
    if ((int)mode >= n * 3)
        return FALSE;
    int m = mode / 3, d = mode % 3;
    fill_devmode(dm, modes[m] >> 16, modes[m] & 0xFFFF, depths[d]);
    return TRUE;
}

BOOL WINAPI EnumDisplaySettingsA(LPCSTR dev, DWORD mode, LPDEVMODEA dm)
{
    return EnumDisplaySettingsExA(dev, mode, dm, 0);
}

static void devmode_w(const DEVMODEA *a, DEVMODEW *w)
{
    WORD size = w->dmSize;
    memset(w, 0, sizeof *w < size ? sizeof *w : size);
    user_a2w((const char *)a->dmDeviceName, w->dmDeviceName, CCHDEVICENAME);
    w->dmSpecVersion = a->dmSpecVersion;
    w->dmSize = size ? size : sizeof *w;
    w->dmFields = a->dmFields;
    w->dmBitsPerPel = a->dmBitsPerPel;
    w->dmPelsWidth = a->dmPelsWidth;
    w->dmPelsHeight = a->dmPelsHeight;
    w->dmDisplayFrequency = a->dmDisplayFrequency;
}

BOOL WINAPI EnumDisplaySettingsExW(LPCWSTR dev, DWORD mode, LPDEVMODEW dm, DWORD flags)
{
    if (!dm)
        return FALSE;
    DEVMODEA a;
    a.dmSize = sizeof a;
    if (!EnumDisplaySettingsExA(NULL, mode, &a, flags))
        return FALSE;
    devmode_w(&a, dm);
    return TRUE;
}

BOOL WINAPI EnumDisplaySettingsW(LPCWSTR dev, DWORD mode, LPDEVMODEW dm)
{
    return EnumDisplaySettingsExW(dev, mode, dm, 0);
}

void WINAPI InfDisplayResized(void);

/* the saved desktop mode: HKEY_CURRENT_CONFIG\Display\Settings "Resolution" ("1024,768") and
 * "BitsPerPixel" ("8" or "32"), else the mode the system booted in */
static int boot_w, boot_h;

static void saved_mode(int *w, int *h, int *bpp)
{
    *w = boot_w ? boot_w : sys_metrics[SM_CXSCREEN];
    *h = boot_h ? boot_h : sys_metrics[SM_CYSCREEN];
    *bpp = 32;
    u32 key = 0, disp = 0, type = 0;
    char buf[32];
    u32 sz = sizeof buf - 1;
    if ((int)SYSCALL(SYS_REG_OPEN, 0x80000005u, (u32)"Display\\Settings", 0, (u32)&key, (u32)&disp, 0) < 0)
        return;
    u32 bsz = sizeof buf - 1;
    if ((int)SYSCALL(SYS_REG_QUERY, key, (u32)"BitsPerPixel", (u32)&type, (u32)buf, (u32)&bsz) >= 0 && type == REG_SZ) {
        buf[bsz < sizeof buf ? bsz : sizeof buf - 1] = 0;
        if (buf[0] == '8' && !buf[1])
            *bpp = 8;
    }
    if ((int)SYSCALL(SYS_REG_QUERY, key, (u32)"Resolution", (u32)&type, (u32)buf, (u32)&sz) >= 0 && type == REG_SZ) {
        buf[sz < sizeof buf ? sz : sizeof buf - 1] = 0;
        int a = 0, b = 0;
        const char *c = buf;
        while (*c >= '0' && *c <= '9')
            a = a * 10 + *c++ - '0';
        if (*c == ',' || *c == 'x')
            c++;
        while (*c >= '0' && *c <= '9')
            b = b * 10 + *c++ - '0';
        if (a >= 320 && b >= 200) {
            *w = a;
            *h = b;
        }
    }
    SYSCALL(SYS_REG_CLOSE, key);
}

static void save_mode(int w, int h, int bpp)
{
    u32 key = 0, disp = 0;
    if ((int)SYSCALL(SYS_REG_OPEN, 0x80000005u, (u32)"Display\\Settings", 1, (u32)&key, (u32)&disp, 0) < 0)
        return;
    char buf[32];
    wsprintfA(buf, "%d,%d", w, h);
    SYSCALL(SYS_REG_SET, key, (u32)"Resolution", REG_SZ, (u32)buf, lstrlenA(buf) + 1);
    wsprintfA(buf, "%d", bpp);
    SYSCALL(SYS_REG_SET, key, (u32)"BitsPerPixel", REG_SZ, (u32)buf, lstrlenA(buf) + 1);
    SYSCALL(SYS_REG_CLOSE, key);
}

/* The hardware always scans out 32 bpp; 8 bits per pixel is the 256-colour
 * palette mode GDI32 emulates on it (a real palette device: RC_PALETTE,
 * system palette, realisation, palette animation). 16 and 24 bpp requests
 * get true colour. */
LONG WINAPI ChangeDisplaySettingsExA(LPCSTR dev, LPDEVMODEA dm, HWND h, DWORD flags, LPVOID param)
{
    int w, hh, bpp;
    if (!boot_w) {
        boot_w = sys_metrics[SM_CXSCREEN];
        boot_h = sys_metrics[SM_CYSCREEN];
    }
    if (!dm) {
        /* back to the saved desktop mode */
        saved_mode(&w, &hh, &bpp);
    } else {
        w = (dm->dmFields & DM_PELSWIDTH) ? (int)dm->dmPelsWidth : sys_metrics[SM_CXSCREEN];
        hh = (dm->dmFields & DM_PELSHEIGHT) ? (int)dm->dmPelsHeight : sys_metrics[SM_CYSCREEN];
        bpp = InfScreenDepth();
        if (dm->dmFields & DM_BITSPERPEL) {
            if (dm->dmBitsPerPel == 8)
                bpp = 8;
            else if (dm->dmBitsPerPel == 16 || dm->dmBitsPerPel == 24 || dm->dmBitsPerPel == 32)
                bpp = 32;
            else if (dm->dmBitsPerPel)
                return DISP_CHANGE_BADMODE;
        }
    }
    u32 modes[32];
    int n = mode_list(modes, 32);
    BOOL found = FALSE;
    for (int i = 0; i < n; i++)
        if ((int)(modes[i] >> 16) == w && (int)(modes[i] & 0xFFFF) == hh)
            found = TRUE;
    if (!found)
        return DISP_CHANGE_BADMODE;
    if (flags & CDS_TEST)
        return DISP_CHANGE_SUCCESSFUL;
    if (dm && (flags & CDS_UPDATEREGISTRY))
        save_mode(w, hh, bpp);
    BOOL depth = bpp != InfScreenDepth();
    if (w == sys_metrics[SM_CXSCREEN] && hh == sys_metrics[SM_CYSCREEN] && !depth)
        return DISP_CHANGE_SUCCESSFUL;
    if ((w != sys_metrics[SM_CXSCREEN] || hh != sys_metrics[SM_CYSCREEN]) &&
        (int)SYSCALL(SYS_DISPLAY_SET_MODE, w, hh) < 0)
        return DISP_CHANGE_FAILED;
    if (depth)
        InfSetScreenDepth(bpp);
    InfDisplayResized();
    return DISP_CHANGE_SUCCESSFUL;
}

LONG WINAPI ChangeDisplaySettingsA(LPDEVMODEA dm, DWORD flags) { return ChangeDisplaySettingsExA(NULL, dm, NULL, flags, NULL); }

LONG WINAPI ChangeDisplaySettingsExW(LPCWSTR dev, LPDEVMODEW dm, HWND h, DWORD flags, LPVOID param)
{
    if (!dm)
        return ChangeDisplaySettingsExA(NULL, NULL, h, flags, param);
    DEVMODEA a;
    memset(&a, 0, sizeof a);
    a.dmSize = sizeof a;
    a.dmFields = dm->dmFields;
    a.dmPelsWidth = dm->dmPelsWidth;
    a.dmPelsHeight = dm->dmPelsHeight;
    a.dmBitsPerPel = dm->dmBitsPerPel;
    return ChangeDisplaySettingsExA(NULL, &a, h, flags, param);
}

LONG WINAPI ChangeDisplaySettingsW(LPDEVMODEW dm, DWORD flags) { return ChangeDisplaySettingsExW(NULL, dm, NULL, flags, NULL); }

BOOL WINAPI EnumDisplayDevicesA(LPCSTR dev, DWORD i, PDISPLAY_DEVICEA dd, DWORD f)
{
    if (i > 0 || !dd)
        return FALSE;
    lstrcpyA(dd->DeviceName, "\\\\.\\DISPLAY1");
    lstrcpyA(dd->DeviceString, "Infinity Display Adapter");
    dd->StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    if (dd->cb >= sizeof *dd) {
        lstrcpyA(dd->DeviceID, "PCI\\VEN_1234&DEV_1111");
        dd->DeviceKey[0] = 0;
    }
    return TRUE;
}

BOOL WINAPI EnumDisplayDevicesW(LPCWSTR dev, DWORD i, PDISPLAY_DEVICEW dd, DWORD f)
{
    if (i > 0 || !dd)
        return FALSE;
    DISPLAY_DEVICEA a;
    a.cb = sizeof a;
    EnumDisplayDevicesA(NULL, 0, &a, f);
    user_a2w(a.DeviceName, dd->DeviceName, 32);
    user_a2w(a.DeviceString, dd->DeviceString, 128);
    dd->StateFlags = a.StateFlags;
    return TRUE;
}

/* ------------------------------------------------------------------ monitors (one) */
#define THE_MONITOR ((HMONITOR)0x12340042)
HMONITOR WINAPI MonitorFromPoint(POINT p, DWORD f) { return THE_MONITOR; }
HMONITOR WINAPI MonitorFromRect(LPCRECT r, DWORD f) { return THE_MONITOR; }
HMONITOR WINAPI MonitorFromWindow(HWND h, DWORD f) { return THE_MONITOR; }

BOOL WINAPI GetMonitorInfoA(HMONITOR m, LPMONITORINFO mi)
{
    if (!mi || m != THE_MONITOR)
        return FALSE;
    SetRect(&mi->rcMonitor, 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN]);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &mi->rcWork, 0);
    mi->dwFlags = MONITORINFOF_PRIMARY;
    if (mi->cbSize >= sizeof(MONITORINFOEXA))
        lstrcpyA(((MONITORINFOEXA *)mi)->szDevice, "\\\\.\\DISPLAY1");
    return TRUE;
}

BOOL WINAPI GetMonitorInfoW(HMONITOR m, LPMONITORINFO mi)
{
    if (!mi || m != THE_MONITOR)
        return FALSE;
    DWORD sz = mi->cbSize;
    mi->cbSize = sizeof(MONITORINFO);
    GetMonitorInfoA(m, mi);
    mi->cbSize = sz;
    if (sz >= sizeof(MONITORINFOEXW))
        user_a2w("\\\\.\\DISPLAY1", ((MONITORINFOEXW *)mi)->szDevice, CCHDEVICENAME);
    return TRUE;
}

BOOL WINAPI EnumDisplayMonitors(HDC dc, LPCRECT clip, MONITORENUMPROC fn, LPARAM lp)
{
    RECT r = { 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN] };
    if (clip && !IntersectRect(&r, &r, clip))
        return TRUE;
    return fn ? fn(THE_MONITOR, dc, &r, lp) : FALSE;
}

/* ------------------------------------------------------------------ window stations and desktops */
#define THE_WINSTA ((HWINSTA)0x0F10)
#define THE_DESK ((HDESK)0x0F14)
HWINSTA WINAPI GetProcessWindowStation(void) { return THE_WINSTA; }
BOOL WINAPI SetProcessWindowStation(HWINSTA h) { return TRUE; }
HDESK WINAPI GetThreadDesktop(DWORD t) { return THE_DESK; }
BOOL WINAPI SetThreadDesktop(HDESK d) { return TRUE; }
HDESK WINAPI OpenInputDesktop(DWORD f, BOOL i, ACCESS_MASK a) { return THE_DESK; }
HDESK WINAPI OpenDesktopA(LPCSTR n, DWORD f, BOOL i, ACCESS_MASK a) { return THE_DESK; }
HDESK WINAPI OpenDesktopW(LPCWSTR n, DWORD f, BOOL i, ACCESS_MASK a) { return THE_DESK; }
BOOL WINAPI CloseDesktop(HDESK d) { return TRUE; }
BOOL WINAPI SwitchDesktop(HDESK d) { return TRUE; }
BOOL WINAPI CloseWindowStation(HWINSTA h) { return TRUE; }
HWINSTA WINAPI OpenWindowStationA(LPCSTR n, BOOL i, ACCESS_MASK a) { return THE_WINSTA; }
HWINSTA WINAPI OpenWindowStationW(LPCWSTR n, BOOL i, ACCESS_MASK a) { return THE_WINSTA; }
BOOL WINAPI GetUserObjectInformationA(HANDLE h, int idx, PVOID buf, DWORD n, LPDWORD need)
{
    if (idx == UOI_FLAGS && buf && n >= sizeof(USEROBJECTFLAGS)) {
        USEROBJECTFLAGS *f = buf;
        f->fInherit = FALSE;
        f->fReserved = FALSE;
        f->dwFlags = WSF_VISIBLE;
        if (need)
            *need = sizeof *f;
        return TRUE;
    }
    if (idx == UOI_NAME && buf) {
        lstrcpynA(buf, h == THE_WINSTA ? "WinSta0" : "Default", n);
        if (need)
            *need = lstrlenA(buf) + 1;
        return TRUE;
    }
    return FALSE;
}
BOOL WINAPI GetUserObjectInformationW(HANDLE h, int idx, PVOID buf, DWORD n, LPDWORD need)
{
    if (idx == UOI_NAME && buf) {
        user_a2w(h == THE_WINSTA ? "WinSta0" : "Default", buf, n / 2);
        if (need)
            *need = (lstrlenW(buf) + 1) * 2;
        return TRUE;
    }
    return GetUserObjectInformationA(h, idx, buf, n, need);
}

/* ------------------------------------------------------------------ DDE (no servers: callers fall back) */
UINT WINAPI DdeInitializeA(LPDWORD inst, PFNCALLBACK cb, DWORD cmd, DWORD res)
{
    if (inst)
        *inst = 0x1D1D;
    return DMLERR_NO_ERROR;
}
UINT WINAPI DdeInitializeW(LPDWORD inst, PFNCALLBACK cb, DWORD cmd, DWORD res) { return DdeInitializeA(inst, cb, cmd, res); }
BOOL WINAPI DdeUninitialize(DWORD inst) { return TRUE; }
HCONV WINAPI DdeConnect(DWORD inst, HSZ a, HSZ b, PCONVCONTEXT c) { return NULL; }
HCONVLIST WINAPI DdeConnectList(DWORD inst, HSZ a, HSZ b, HCONVLIST l, PCONVCONTEXT c) { return NULL; }
BOOL WINAPI DdeDisconnect(HCONV c) { return TRUE; }
BOOL WINAPI DdeDisconnectList(HCONVLIST l) { return TRUE; }
HDDEDATA WINAPI DdeClientTransaction(LPBYTE d, DWORD n, HCONV c, HSZ i, UINT f, UINT t, DWORD to, LPDWORD r) { return NULL; }
UINT WINAPI DdeGetLastError(DWORD inst) { return DMLERR_NO_CONV_ESTABLISHED; }
HSZ WINAPI DdeCreateStringHandleA(DWORD inst, LPCSTR s, int cp) { return (HSZ)(ULONG_PTR)(s ? RegisterWindowMessageA(s) : 0); }
HSZ WINAPI DdeCreateStringHandleW(DWORD inst, LPCWSTR s, int cp) { return (HSZ)(ULONG_PTR)(s ? RegisterWindowMessageW(s) : 0); }
BOOL WINAPI DdeFreeStringHandle(DWORD inst, HSZ h) { return TRUE; }
BOOL WINAPI DdeKeepStringHandle(DWORD inst, HSZ h) { return TRUE; }
DWORD WINAPI DdeQueryStringA(DWORD inst, HSZ h, LPSTR buf, DWORD n, int cp)
{
    char b[256];
    int r = user_atom_name((ATOM)(ULONG_PTR)h, b, sizeof b);
    if (buf && n)
        lstrcpynA(buf, b, n);
    return r;
}
DWORD WINAPI DdeQueryStringW(DWORD inst, HSZ h, LPWSTR buf, DWORD n, int cp)
{
    char b[256];
    int r = user_atom_name((ATOM)(ULONG_PTR)h, b, sizeof b);
    if (buf && n)
        user_a2w(b, buf, n);
    return r;
}
int WINAPI DdeCmpStringHandles(HSZ a, HSZ b) { return a == b ? 0 : a < b ? -1 : 1; }
HDDEDATA WINAPI DdeNameService(DWORD inst, HSZ a, HSZ b, UINT c) { return (HDDEDATA)1; }
HDDEDATA WINAPI DdeCreateDataHandle(DWORD inst, LPBYTE d, DWORD n, DWORD off, HSZ i, UINT f, UINT c) { return NULL; }
DWORD WINAPI DdeGetData(HDDEDATA h, LPBYTE d, DWORD n, DWORD off) { return 0; }
LPBYTE WINAPI DdeAccessData(HDDEDATA h, LPDWORD n) { return NULL; }
BOOL WINAPI DdeUnaccessData(HDDEDATA h) { return TRUE; }
BOOL WINAPI DdeFreeDataHandle(HDDEDATA h) { return TRUE; }
BOOL WINAPI DdePostAdvise(DWORD inst, HSZ a, HSZ b) { return TRUE; }
BOOL WINAPI DdeEnableCallback(DWORD inst, HCONV c, UINT f) { return TRUE; }
BOOL WINAPI DdeAbandonTransaction(DWORD inst, HCONV c, DWORD t) { return TRUE; }
UINT WINAPI DdeQueryConvInfo(HCONV c, DWORD t, PCONVINFO ci) { return 0; }
LPARAM WINAPI PackDDElParam(UINT msg, UINT_PTR lo, UINT_PTR hi) { return MAKELPARAM(lo, hi); }
BOOL WINAPI UnpackDDElParam(UINT msg, LPARAM lp, PUINT_PTR lo, PUINT_PTR hi)
{
    if (lo)
        *lo = LOWORD(lp);
    if (hi)
        *hi = HIWORD(lp);
    return TRUE;
}
BOOL WINAPI FreeDDElParam(UINT msg, LPARAM lp) { return TRUE; }
LPARAM WINAPI ReuseDDElParam(LPARAM lp, UINT a, UINT b, UINT_PTR lo, UINT_PTR hi) { return MAKELPARAM(lo, hi); }
BOOL WINAPI ImpersonateDdeClientWindow(HWND a, HWND b) { return FALSE; }

/* ------------------------------------------------------------------ help */
BOOL WINAPI WinHelpA(HWND h, LPCSTR file, UINT cmd, ULONG_PTR data)
{
    user_log("WinHelp(%s, %u): no help viewer", file ? file : "", cmd);
    return cmd == HELP_QUIT;
}
BOOL WINAPI WinHelpW(HWND h, LPCWSTR file, UINT cmd, ULONG_PTR data) { return cmd == HELP_QUIT; }

/* ------------------------------------------------------------------ misc */
DWORD WINAPI GetGuiResources(HANDLE p, DWORD flags) { return flags == 0 ? InfGdiObjectCount() : 64; }
BOOL WINAPI IsGUIThread(BOOL convert)
{
    if (TEB_FIELD(TEB_USERQ))
        return TRUE;
    if (convert)
        return queue_current() != NULL;
    return FALSE;
}
void WINAPI SetDebugErrorLevel(DWORD l) {}
void WINAPI SetLastErrorEx(DWORD e, DWORD t) { SetLastError(e); }
BOOL WINAPI SetLayeredWindowAttributes(HWND h, COLORREF k, BYTE a, DWORD f) { return FALSE; }
BOOL WINAPI UpdateLayeredWindow(HWND h, HDC d, POINT *p, SIZE *s, HDC sd, POINT *sp, COLORREF k, BLENDFUNCTION *b, DWORD f) { return FALSE; }
HDEVNOTIFY WINAPI RegisterDeviceNotificationA(HANDLE h, LPVOID f, DWORD fl) { return (HDEVNOTIFY)1; }
HDEVNOTIFY WINAPI RegisterDeviceNotificationW(HANDLE h, LPVOID f, DWORD fl) { return (HDEVNOTIFY)1; }
BOOL WINAPI UnregisterDeviceNotification(HDEVNOTIFY h) { return TRUE; }
BOOL WINAPI GetAltTabInfoA(HWND h, int i, PALTTABINFO p, LPSTR s, UINT n) { return FALSE; }
BOOL WINAPI GetWindowRgnBox(HWND h, LPRECT r) { return FALSE; }
UINT WINAPI GetWindowDpi(HWND h) { return 96; }
BOOL WINAPI IsWindowRedirectedForPrint(HWND h) { return FALSE; }
DWORD WINAPI GetSysColorBrushCount(void) { return COLOR_GRADIENTINACTIVECAPTION + 1; }

/* ------------------------------------------------------------------ the crash dialog */
/* kernel32's unhandled-exception path calls this with the full report (the
 * kernel has already written it, with the deep stack walk, to FAULT.LOG) */
static const char *crash_text;
static LRESULT CALLBACK crash_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        RECT r;
        GetClientRect(h, &r);
        HWND e = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", crash_text,
                                 WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY |
                                     ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                 10, 44, r.right - 20, r.bottom - 90, h, (HMENU)100, user_inst, NULL);
        SendMessageA(e, WM_SETFONT, (WPARAM)font_fixed_h, 0);
        HWND b = CreateWindowExA(0, "Button", "Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                 r.right - 95, r.bottom - 36, 85, 25, h, (HMENU)IDOK, user_inst, NULL);
        SendMessageA(b, WM_SETFONT, (WPARAM)font_gui_h, 0);
        SetFocus(b);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        DrawIcon(dc, 10, 6, LoadIconA(NULL, (LPCSTR)IDI_HAND));
        SelectObject(dc, font_gui_h);
        SetBkMode(dc, TRANSPARENT);
        TextOutA(dc, 52, 8, "This program has performed an illegal operation and will be shut down.", 70);
        TextOutA(dc, 52, 24, "The details below are also saved in C:\\INFINITY\\LOGS\\FAULT.LOG.", 64);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
            DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI InfCrashDialog(const char *title, const char *text)
{
    static BOOL registered;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = crash_proc;
        wc.hInstance = user_inst;
        wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "InfinityCrashReport";
        RegisterClassA(&wc);
        registered = TRUE;
    }
    crash_text = text ? text : "";
    int W = 560, H = 380;
    HWND h = CreateWindowExA(WS_EX_TOPMOST | WS_EX_DLGMODALFRAME, "InfinityCrashReport", title ? title : "Program Error",
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, (sys_metrics[SM_CXSCREEN] - W) / 2,
                             (sys_metrics[SM_CYSCREEN] - H) / 2, W, H, NULL, NULL, user_inst, NULL);
    if (!h)
        return 0;
    MessageBeep(MB_ICONHAND);
    SetForegroundWindow(h);
    MSG m;
    while (IsWindow(h) && GetMessageA(&m, NULL, 0, 0) > 0) {
        if (IsDialogMessageA(h, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 1;
}

/* EndTask, as Task Manager and the Close Program dialog use it: a window
 * that still answers is asked to close (WM_CLOSE) and given five seconds;
 * a hung one, or any with fForce, has its process ended at once. */
BOOL WINAPI EndTask(HWND h, BOOL shutdown, BOOL force)
{
    (void)shutdown;
    DWORD pid = 0;
    if (!IsWindow(h) || !GetWindowThreadProcessId(h, &pid) || !pid)
        return FALSE;
    if (!force && !IsHungAppWindow(h)) {
        PostMessageA(h, WM_CLOSE, 0, 0);
        for (int i = 0; i < 100 && IsWindow(h); i++)
            Sleep(50);
        if (!IsWindow(h))
            return TRUE;
        if (!IsHungAppWindow(h))
            return FALSE;       /* it answered and chose to stay (e.g. "save changes?") */
    }
    user_log("EndTask: ending process %u (window %p %s)", (unsigned)pid, h, force ? "forced" : "not responding");
    HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    BOOL ok = p && TerminateProcess(p, 1);
    if (p)
        CloseHandle(p);
    return ok;
}
