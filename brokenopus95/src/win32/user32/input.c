/* Input: the system input thread (reads the kernel's keyboard and mouse
 * events and routes them to the right thread's queue), keyboard state and
 * the US keyboard layout, mouse capture, cursors and carets. The receiving
 * thread does hit testing and activation itself, so a hung application can
 * never stall input to anyone else. */
#include "user.h"


volatile BYTE async_keys[256];
/* the same by scan code (0x80 | code for E0-prefixed keys: DirectInput's DIK
 * numbering), with a press count per key so pollers can see a press and
 * release that fell between two polls without disturbing anyone else */
static volatile BYTE scan_keys[256];
static volatile DWORD scan_presses[256];

void WINAPI InfGetKeyScanState(BYTE *state, DWORD *presses)
{
    for (int i = 0; i < 256; i++) {
        if (state)
            state[i] = scan_keys[i];
        if (presses)
            presses[i] = scan_presses[i];
    }
}
static BYTE toggles[256];
volatile LONG cursor_x, cursor_y;
RECT cursor_clip;
BOOL cursor_clip_on;
static u32 last_buttons;
static LONG routed_x = -1, routed_y = -1;  /* where the last WM_MOUSEMOVE was routed */
static HWND capture_hwnd;       /* global capture (the window receiving all mouse input) */
static DWORD capture_tid;
static HCURSOR current_cursor;
static int cursor_show_count;   /* <0 hidden */

typedef struct {
    HWND hwnd;
    int id;
    UINT mods, vk;
    DWORD tid;
} HOTKEY;
static HOTKEY hotkeys[64];

void desktop_thread_start(void);
void shell_notify(UINT code, HWND h);
void alt_tab_step(BOOL shift, BOOL start);
void alt_tab_finish(void);
static BOOL alt_tab_active;

/* ------------------------------------------------------------------ key state */
void input_queue_key_state(QUEUE *q, const MSG *m)
{
    UINT vk = (UINT)m->wParam & 0xFF;
    BOOL up;
    if (m->message == WM_INF_RAWKEY)
        up = (m->lParam & 0x80000000) != 0;
    else if (m->message == WM_KEYUP || m->message == WM_SYSKEYUP)
        up = TRUE;
    else if (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN)
        up = FALSE;
    else
        return;
    if (vk == VK_SHIFT) {
        /* one VK_SHIFT for two keys: down while either side is */
        UINT side = ((m->lParam >> 16) & 0x7F) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        if (!up)
            q->keys[side] |= 0x80;
        else
            q->keys[side] &= ~0x80;
        if (!up && !(q->keys[VK_SHIFT] & 0x80))
            q->keys[VK_SHIFT] ^= 1;
        if ((q->keys[VK_LSHIFT] | q->keys[VK_RSHIFT]) & 0x80)
            q->keys[VK_SHIFT] |= 0x80;
        else
            q->keys[VK_SHIFT] &= ~0x80;
        return;
    }
    if (!up) {
        if (!(q->keys[vk] & 0x80))
            q->keys[vk] ^= 1;
        q->keys[vk] |= 0x80;
    } else
        q->keys[vk] &= ~0x80;
    /* generic and sided modifiers track each other */
    if (vk == VK_SHIFT) {
        q->keys[VK_LSHIFT] = q->keys[VK_SHIFT];
    } else if (vk == VK_CONTROL) {
        if (m->lParam & (1 << 24))
            q->keys[VK_RCONTROL] = q->keys[VK_CONTROL];
        else
            q->keys[VK_LCONTROL] = q->keys[VK_CONTROL];
    } else if (vk == VK_MENU) {
        if (m->lParam & (1 << 24))
            q->keys[VK_RMENU] = q->keys[VK_MENU];
        else
            q->keys[VK_LMENU] = q->keys[VK_MENU];
    }
}

SHORT WINAPI GetKeyState(int vk)
{
    QUEUE *q = queue_current();
    vk &= 0xFF;
    BYTE s = q ? q->keys[vk] : async_keys[vk];
    if (vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL)
        s = (s & 0x80) | (toggles[vk] & 1);
    return (SHORT)(((s & 0x80) ? 0xFF80 : 0) | (s & 1));
}

SHORT WINAPI GetAsyncKeyState(int vk)
{
    vk &= 0xFF;
    BYTE s = async_keys[vk];
    SHORT r = (s & 0x80) ? (SHORT)0x8000 : 0;
    if (s & 1) {
        r |= 1;
        async_keys[vk] &= ~1;
    }
    return r;
}

BOOL WINAPI GetKeyboardState(PBYTE out)
{
    QUEUE *q = queue_current();
    if (!out)
        return FALSE;
    for (int i = 0; i < 256; i++)
        out[i] = q ? q->keys[i] : async_keys[i] & 0x80;
    out[VK_CAPITAL] = (out[VK_CAPITAL] & 0x80) | (toggles[VK_CAPITAL] & 1);
    out[VK_NUMLOCK] = (out[VK_NUMLOCK] & 0x80) | (toggles[VK_NUMLOCK] & 1);
    out[VK_SCROLL] = (out[VK_SCROLL] & 0x80) | (toggles[VK_SCROLL] & 1);
    return TRUE;
}

BOOL WINAPI SetKeyboardState(PBYTE in)
{
    QUEUE *q = queue_current();
    if (!q || !in)
        return FALSE;
    memcpy(q->keys, in, 256);
    return TRUE;
}

/* ------------------------------------------------------------------ layout (US) */
static const BYTE vk_to_scan[256] = {
    [VK_ESCAPE] = 0x01, ['1'] = 0x02, ['2'] = 0x03, ['3'] = 0x04, ['4'] = 0x05, ['5'] = 0x06, ['6'] = 0x07,
    ['7'] = 0x08, ['8'] = 0x09, ['9'] = 0x0A, ['0'] = 0x0B, [VK_OEM_MINUS] = 0x0C, [VK_OEM_PLUS] = 0x0D,
    [VK_BACK] = 0x0E, [VK_TAB] = 0x0F, ['Q'] = 0x10, ['W'] = 0x11, ['E'] = 0x12, ['R'] = 0x13, ['T'] = 0x14,
    ['Y'] = 0x15, ['U'] = 0x16, ['I'] = 0x17, ['O'] = 0x18, ['P'] = 0x19, [VK_OEM_4] = 0x1A, [VK_OEM_6] = 0x1B,
    [VK_RETURN] = 0x1C, [VK_CONTROL] = 0x1D, [VK_LCONTROL] = 0x1D, ['A'] = 0x1E, ['S'] = 0x1F, ['D'] = 0x20,
    ['F'] = 0x21, ['G'] = 0x22, ['H'] = 0x23, ['J'] = 0x24, ['K'] = 0x25, ['L'] = 0x26, [VK_OEM_1] = 0x27,
    [VK_OEM_7] = 0x28, [VK_OEM_3] = 0x29, [VK_SHIFT] = 0x2A, [VK_LSHIFT] = 0x2A, [VK_OEM_5] = 0x2B, ['Z'] = 0x2C,
    ['X'] = 0x2D, ['C'] = 0x2E, ['V'] = 0x2F, ['B'] = 0x30, ['N'] = 0x31, ['M'] = 0x32, [VK_OEM_COMMA] = 0x33,
    [VK_OEM_PERIOD] = 0x34, [VK_OEM_2] = 0x35, [VK_RSHIFT] = 0x36, [VK_MULTIPLY] = 0x37, [VK_MENU] = 0x38,
    [VK_LMENU] = 0x38, [VK_SPACE] = 0x39, [VK_CAPITAL] = 0x3A, [VK_F1] = 0x3B, [VK_F2] = 0x3C, [VK_F3] = 0x3D,
    [VK_F4] = 0x3E, [VK_F5] = 0x3F, [VK_F6] = 0x40, [VK_F7] = 0x41, [VK_F8] = 0x42, [VK_F9] = 0x43,
    [VK_F10] = 0x44, [VK_NUMLOCK] = 0x45, [VK_SCROLL] = 0x46, [VK_NUMPAD7] = 0x47, [VK_HOME] = 0x47,
    [VK_NUMPAD8] = 0x48, [VK_UP] = 0x48, [VK_NUMPAD9] = 0x49, [VK_PRIOR] = 0x49, [VK_SUBTRACT] = 0x4A,
    [VK_NUMPAD4] = 0x4B, [VK_LEFT] = 0x4B, [VK_NUMPAD5] = 0x4C, [VK_CLEAR] = 0x4C, [VK_NUMPAD6] = 0x4D,
    [VK_RIGHT] = 0x4D, [VK_ADD] = 0x4E, [VK_NUMPAD1] = 0x4F, [VK_END] = 0x4F, [VK_NUMPAD2] = 0x50,
    [VK_DOWN] = 0x50, [VK_NUMPAD3] = 0x51, [VK_NEXT] = 0x51, [VK_NUMPAD0] = 0x52, [VK_INSERT] = 0x52,
    [VK_DECIMAL] = 0x53, [VK_DELETE] = 0x53, [VK_OEM_102] = 0x56, [VK_F11] = 0x57, [VK_F12] = 0x58,
    [VK_LWIN] = 0x5B, [VK_RWIN] = 0x5C, [VK_APPS] = 0x5D, [VK_DIVIDE] = 0x35, [VK_SNAPSHOT] = 0x37,
    [VK_RCONTROL] = 0x1D, [VK_RMENU] = 0x38, [VK_PAUSE] = 0x45,
};

static const char shifted_digits[] = ")!@#$%^&*(";

static UINT vk_char(UINT vk, BOOL shift, BOOL caps, BOOL num)
{
    if (vk >= 'A' && vk <= 'Z') {
        BOOL up = shift ^ caps;
        return up ? vk : vk + 32;
    }
    if (vk >= '0' && vk <= '9')
        return shift ? shifted_digits[vk - '0'] : vk;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
        return num ? '0' + vk - VK_NUMPAD0 : 0;
    switch (vk) {
    case VK_SPACE: return ' ';
    case VK_RETURN: return '\r';
    case VK_BACK: return '\b';
    case VK_TAB: return '\t';
    case VK_ESCAPE: return 0x1B;
    case VK_MULTIPLY: return '*';
    case VK_ADD: return '+';
    case VK_SUBTRACT: return '-';
    case VK_DECIMAL: return num ? '.' : 0;
    case VK_DIVIDE: return '/';
    case VK_OEM_1: return shift ? ':' : ';';
    case VK_OEM_PLUS: return shift ? '+' : '=';
    case VK_OEM_COMMA: return shift ? '<' : ',';
    case VK_OEM_MINUS: return shift ? '_' : '-';
    case VK_OEM_PERIOD: return shift ? '>' : '.';
    case VK_OEM_2: return shift ? '?' : '/';
    case VK_OEM_3: return shift ? '~' : '`';
    case VK_OEM_4: return shift ? '{' : '[';
    case VK_OEM_5: return shift ? '|' : '\\';
    case VK_OEM_6: return shift ? '}' : ']';
    case VK_OEM_7: return shift ? '"' : '\'';
    case VK_OEM_102: return shift ? '|' : '\\';
    }
    return 0;
}

UINT vk_to_char(UINT vk, UINT scan, const BYTE *keys, BOOL *dead)
{
    if (dead)
        *dead = FALSE;
    BOOL shift = (keys[VK_SHIFT] & 0x80) != 0;
    BOOL ctrl = (keys[VK_CONTROL] & 0x80) != 0;
    BOOL alt = (keys[VK_MENU] & 0x80) != 0;
    BOOL caps = (keys[VK_CAPITAL] & 1) != 0;
    BOOL num = (keys[VK_NUMLOCK] & 1) != 0;
    if (ctrl && alt)
        return 0;
    if (ctrl) {
        if (vk >= 'A' && vk <= 'Z')
            return vk - 'A' + 1;
        switch (vk) {
        case VK_OEM_4: return 0x1B;
        case VK_OEM_5: return 0x1C;
        case VK_OEM_6: return 0x1D;
        case VK_RETURN: return '\n';
        case VK_BACK: return 0x7F;
        case VK_SPACE: return ' ';
        case '2': return shift ? 0 : 0;
        case '6': return shift ? 0x1E : 0;
        case VK_OEM_MINUS: return shift ? 0x1F : 0;
        case VK_ESCAPE: return 0x1B;
        case VK_TAB: return 0;
        }
        return 0;
    }
    return vk_char(vk, shift, caps, num);
}

int WINAPI ToAsciiEx(UINT vk, UINT scan, const BYTE *keys, LPWORD out, UINT flags, HKL layout)
{
    if (!keys || !out)
        return 0;
    if (scan & 0x8000)
        return 0;   /* key up */
    UINT c = vk_to_char(vk & 0xFF, scan, keys, NULL);
    if (!c)
        return 0;
    out[0] = (WORD)c;
    return 1;
}

int WINAPI ToAscii(UINT vk, UINT scan, const BYTE *keys, LPWORD out, UINT flags)
{
    return ToAsciiEx(vk, scan, keys, out, flags, NULL);
}

int WINAPI ToUnicodeEx(UINT vk, UINT scan, const BYTE *keys, LPWSTR out, int n, UINT flags, HKL layout)
{
    WORD c;
    int r = ToAsciiEx(vk, scan, keys, &c, flags, layout);
    if (r > 0 && n > 0) {
        char a = (char)c;
        MultiByteToWideChar(CP_ACP, 0, &a, 1, out, 1);
        if (n > 1)
            out[1] = 0;
    }
    return r;
}

int WINAPI ToUnicode(UINT vk, UINT scan, const BYTE *keys, LPWSTR out, int n, UINT flags)
{
    return ToUnicodeEx(vk, scan, keys, out, n, flags, NULL);
}

UINT WINAPI MapVirtualKeyExA(UINT code, UINT type, HKL layout)
{
    switch (type) {
    case 0: /* VK -> scan */
        return code < 256 ? vk_to_scan[code] : 0;
    case 1: /* scan -> VK */
    case 3:
        for (int vk = 1; vk < 256; vk++)
            if (vk_to_scan[vk] == code) {
                if (type == 1 && (vk == VK_LSHIFT || vk == VK_LCONTROL || vk == VK_LMENU))
                    continue;
                /* prefer the plain key over its keypad twin */
                if (vk >= VK_PRIOR && vk <= VK_DOWN)
                    continue;
                if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_CLEAR)
                    continue;
                return vk;
            }
        return 0;
    case 2: { /* VK -> char (unshifted) */
        UINT c = vk_char(code, FALSE, FALSE, TRUE);
        if (code >= 'A' && code <= 'Z')
            c = code;
        return c;
    }
    }
    return 0;
}

UINT WINAPI MapVirtualKeyA(UINT code, UINT type) { return MapVirtualKeyExA(code, type, NULL); }
UINT WINAPI MapVirtualKeyW(UINT code, UINT type) { return MapVirtualKeyExA(code, type, NULL); }
UINT WINAPI MapVirtualKeyExW(UINT code, UINT type, HKL l) { return MapVirtualKeyExA(code, type, l); }

SHORT WINAPI VkKeyScanExA(CHAR ch, HKL layout)
{
    BYTE c = (BYTE)ch;
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c >= 'A' && c <= 'Z')
        return 0x100 | c;
    if (c >= '0' && c <= '9')
        return c;
    for (int i = 0; i < 10; i++)
        if (shifted_digits[i] == c)
            return 0x100 | ('0' + i);
    static const UINT oem[] = { VK_OEM_1, VK_OEM_PLUS, VK_OEM_COMMA, VK_OEM_MINUS, VK_OEM_PERIOD, VK_OEM_2,
                                VK_OEM_3, VK_OEM_4, VK_OEM_5, VK_OEM_6, VK_OEM_7, VK_SPACE, VK_RETURN, VK_TAB,
                                VK_BACK, VK_ESCAPE };
    for (unsigned i = 0; i < sizeof oem / sizeof oem[0]; i++) {
        if (vk_char(oem[i], FALSE, FALSE, FALSE) == c)
            return oem[i];
        if (vk_char(oem[i], TRUE, FALSE, FALSE) == c)
            return 0x100 | oem[i];
    }
    if (c >= 1 && c <= 26)
        return 0x200 | ('A' + c - 1);
    return -1;
}

SHORT WINAPI VkKeyScanA(CHAR ch) { return VkKeyScanExA(ch, NULL); }
SHORT WINAPI VkKeyScanW(WCHAR ch) { return ch < 256 ? VkKeyScanExA((CHAR)ch, NULL) : -1; }
SHORT WINAPI VkKeyScanExW(WCHAR ch, HKL l) { return ch < 256 ? VkKeyScanExA((CHAR)ch, l) : -1; }

DWORD WINAPI OemKeyScan(WORD oem)
{
    SHORT v = VkKeyScanA((CHAR)oem);
    if (v == -1)
        return 0xFFFFFFFF;
    return vk_to_scan[v & 0xFF] | ((v & 0x100) ? 0x20000 : 0) | ((v & 0x200) ? 0x40000 : 0);
}

static const struct {
    BYTE scan;
    const char *name;
} key_names[] = {
    { 0x01, "Esc" }, { 0x0E, "Backspace" }, { 0x0F, "Tab" }, { 0x1C, "Enter" }, { 0x1D, "Ctrl" },
    { 0x2A, "Shift" }, { 0x36, "Right Shift" }, { 0x38, "Alt" }, { 0x39, "Space" }, { 0x3A, "Caps Lock" },
    { 0x3B, "F1" }, { 0x3C, "F2" }, { 0x3D, "F3" }, { 0x3E, "F4" }, { 0x3F, "F5" }, { 0x40, "F6" },
    { 0x41, "F7" }, { 0x42, "F8" }, { 0x43, "F9" }, { 0x44, "F10" }, { 0x45, "Num Lock" },
    { 0x46, "Scroll Lock" }, { 0x47, "Home" }, { 0x48, "Up" }, { 0x49, "Page Up" }, { 0x4B, "Left" },
    { 0x4D, "Right" }, { 0x4F, "End" }, { 0x50, "Down" }, { 0x51, "Page Down" }, { 0x52, "Insert" },
    { 0x53, "Delete" }, { 0x57, "F11" }, { 0x58, "F12" },
};

int WINAPI GetKeyNameTextA(LONG lp, LPSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    BYTE scan = (lp >> 16) & 0xFF;
    for (unsigned i = 0; i < sizeof key_names / sizeof key_names[0]; i++)
        if (key_names[i].scan == scan) {
            lstrcpynA(buf, key_names[i].name, n);
            return lstrlenA(buf);
        }
    UINT vk = MapVirtualKeyA(scan, 1);
    UINT c = vk_char(vk, FALSE, FALSE, TRUE);
    if (vk >= 'A' && vk <= 'Z')
        c = vk;
    if (!c) {
        buf[0] = 0;
        return 0;
    }
    buf[0] = (char)c;
    if (n > 1)
        buf[1] = 0;
    return 1;
}

int WINAPI GetKeyNameTextW(LONG lp, LPWSTR buf, int n)
{
    char b[64];
    int r = GetKeyNameTextA(lp, b, sizeof b);
    user_a2w(b, buf, n);
    return r;
}

HKL WINAPI GetKeyboardLayout(DWORD tid) { return (HKL)0x04090409; }
int WINAPI GetKeyboardLayoutList(int n, HKL *list)
{
    if (n > 0 && list)
        list[0] = (HKL)0x04090409;
    return 1;
}
HKL WINAPI ActivateKeyboardLayout(HKL h, UINT f) { return (HKL)0x04090409; }
HKL WINAPI LoadKeyboardLayoutA(LPCSTR n, UINT f) { return (HKL)0x04090409; }
HKL WINAPI LoadKeyboardLayoutW(LPCWSTR n, UINT f) { return (HKL)0x04090409; }
BOOL WINAPI UnloadKeyboardLayout(HKL h) { return TRUE; }
BOOL WINAPI GetKeyboardLayoutNameA(LPSTR b)
{
    lstrcpyA(b, "00000409");
    return TRUE;
}
BOOL WINAPI GetKeyboardLayoutNameW(LPWSTR b)
{
    user_a2w("00000409", b, 9);
    return TRUE;
}
int WINAPI GetKeyboardType(int what)
{
    switch (what) {
    case 0: return 4;
    case 1: return 0;
    case 2: return 12;
    }
    return 0;
}

/* ------------------------------------------------------------------ capture */
HWND WINAPI GetCapture(void)
{
    QUEUE *q = queue_current();
    LOCK();
    HWND h = q && wnd_get(q->capture) ? q->capture : NULL;
    UNLOCK();
    return h;
}

HWND WINAPI SetCapture(HWND h)
{
    QUEUE *q = queue_current();
    if (!q)
        return NULL;
    LOCK();
    HWND old = q->capture;
    WND *w = wnd_get(h);
    if (w && w->tid != GetCurrentThreadId()) {
        UNLOCK();
        return NULL;
    }
    q->capture = w ? h : NULL;
    capture_hwnd = q->capture;
    capture_tid = q->tid;
    UNLOCK();
    if (old && old != h && IsWindow(old))
        SendMessageA(old, WM_CAPTURECHANGED, 0, (LPARAM)h);
    return old;
}

BOOL WINAPI ReleaseCapture(void)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    HWND old = q->capture;
    q->capture = NULL;
    q->capture_kind = 0;
    if (capture_tid == q->tid) {
        capture_hwnd = NULL;
        capture_tid = 0;
    }
    UNLOCK();
    if (old && IsWindow(old))
        SendMessageA(old, WM_CAPTURECHANGED, 0, 0);
    return TRUE;
}

BOOL WINAPI DragDetect(HWND h, POINT pt)
{
    RECT r = { pt.x - sys_metrics[SM_CXDRAG], pt.y - sys_metrics[SM_CYDRAG], pt.x + sys_metrics[SM_CXDRAG] + 1,
               pt.y + sys_metrics[SM_CYDRAG] + 1 };
    ClientToScreen(h, (POINT *)&r);
    ClientToScreen(h, (POINT *)&r.right);
    SetCapture(h);
    BOOL drag = FALSE;
    for (;;) {
        MSG m;
        if (!msg_peek(&m, NULL, 0, 0, PM_REMOVE, TRUE, FALSE))
            continue;
        if (m.message == WM_LBUTTONUP || m.message == WM_RBUTTONUP || m.message == WM_KEYDOWN) {
            break;
        }
        if (m.message == WM_MOUSEMOVE) {
            POINT p = m.pt;
            if (!PtInRect(&r, p)) {
                drag = TRUE;
                break;
            }
            continue;
        }
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        DispatchMessageA(&m);
    }
    ReleaseCapture();
    return drag;
}

/* ------------------------------------------------------------------ cursor position */
BOOL WINAPI GetCursorPos(LPPOINT p)
{
    if (!p)
        return FALSE;
    if (disp_info) {
        p->x = disp_info->cursor_x;
        p->y = disp_info->cursor_y;
    } else {
        p->x = cursor_x;
        p->y = cursor_y;
    }
    return TRUE;
}

BOOL WINAPI GetPhysicalCursorPos(LPPOINT p) { return GetCursorPos(p); }

BOOL WINAPI SetCursorPos(int x, int y)
{
    if (cursor_clip_on) {
        x = imax(cursor_clip.left, imin(x, cursor_clip.right - 1));
        y = imax(cursor_clip.top, imin(y, cursor_clip.bottom - 1));
    }
    x = imax(0, imin(x, sys_metrics[SM_CXSCREEN] - 1));
    y = imax(0, imin(y, sys_metrics[SM_CYSCREEN] - 1));
    SYSCALL(SYS_CURSOR_POS, x, y);
    cursor_x = x;
    cursor_y = y;
    /* the driver echoes the new position as a mouse event (IEF_SETPOS), which
     * the input thread turns into WM_MOUSEMOVE, as the original does */
    return TRUE;
}

BOOL WINAPI ClipCursor(const RECT *r)
{
    LOCK();
    if (r) {
        cursor_clip = *r;
        cursor_clip_on = TRUE;
    } else
        cursor_clip_on = FALSE;
    UNLOCK();
    if (r) {
        POINT p;
        GetCursorPos(&p);
        if (!PtInRect(r, p))
            SetCursorPos(p.x, p.y);
    }
    return TRUE;
}

BOOL WINAPI GetClipCursor(LPRECT r)
{
    if (!r)
        return FALSE;
    if (cursor_clip_on)
        *r = cursor_clip;
    else
        SetRect(r, 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN]);
    return TRUE;
}

/* ------------------------------------------------------------------ cursor shape */
void cursor_set_image(HCURSOR h)
{
    struct dispinfo *d = disp_info;
    if (!d)
        return;
    ICONOBJ *ic = icon_get(h);
    if (!ic || !ic->argb) {
        d->cursor_visible = 0;
        return;
    }
    int w = imin(ic->w, 32), hh = imin(ic->h, 32);
    unsigned tmp[32 * 32];
    memset(tmp, 0, sizeof tmp);
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < w; x++)
            tmp[y * 32 + x] = ic->argb[y * ic->w + x];
    d->cursor_visible = 0;
    memcpy(d->cursor_img, tmp, sizeof tmp);
    d->cursor_w = 32;
    d->cursor_h = 32;
    d->cursor_hot_x = ic->hotx;
    d->cursor_hot_y = ic->hoty;
    d->cursor_visible = cursor_show_count >= 0;
    SYSCALL0(SYS_DISPLAY_KICK);
}

HCURSOR WINAPI SetCursor(HCURSOR h)
{
    HCURSOR old = current_cursor;
    /* the screen's cursor is shared with the other processes, so a hidden
     * cursor is hidden again even if this process already asked for it */
    if (h == old && (h || !disp_info || !disp_info->cursor_visible))
        return old;
    current_cursor = h;
    if (h) {
        cursor_set_image(h);
    } else if (disp_info) {
        disp_info->cursor_visible = 0;
        SYSCALL0(SYS_DISPLAY_KICK);
    }
    return old;
}

HCURSOR WINAPI GetCursor(void) { return current_cursor; }

int WINAPI ShowCursor(BOOL show)
{
    int n = show ? __sync_add_and_fetch(&cursor_show_count, 1) : __sync_sub_and_fetch(&cursor_show_count, 1);
    if (disp_info) {
        disp_info->cursor_visible = n >= 0 && current_cursor;
        SYSCALL0(SYS_DISPLAY_KICK);
    }
    return n;
}

BOOL WINAPI GetCursorInfo(PCURSORINFO ci)
{
    if (!ci)
        return FALSE;
    ci->flags = cursor_show_count >= 0 ? CURSOR_SHOWING : 0;
    ci->hCursor = current_cursor;
    GetCursorPos(&ci->ptScreenPos);
    return TRUE;
}

/* ------------------------------------------------------------------ caret */
static void caret_draw(CARET *c)
{
    if (!c->hwnd || !IsWindow(c->hwnd))
        return;
    HDC dc = GetDCEx(c->hwnd, NULL, DCX_USESTYLE | DCX_CACHE);
    if (!dc)
        return;
    if (c->bmp && c->bmp != (HBITMAP)1) {
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ o = SelectObject(mem, c->bmp);
        BitBlt(dc, c->x, c->y, c->w, c->h, mem, 0, 0, SRCINVERT);
        SelectObject(mem, o);
        DeleteDC(mem);
    } else if (c->bmp == (HBITMAP)1) {
        HBRUSH gb = CreateSolidBrush(RGB(128, 128, 128));
        HGDIOBJ o = SelectObject(dc, gb);
        PatBlt(dc, c->x, c->y, c->w, c->h, PATINVERT);
        SelectObject(dc, o);
        DeleteObject(gb);
    } else
        PatBlt(dc, c->x, c->y, c->w, c->h, DSTINVERT);
    ReleaseDC(c->hwnd, dc);
}

static void caret_set(CARET *c, BOOL on)
{
    if (c->on == on)
        return;
    c->on = on;
    caret_draw(c);
}

void caret_blink(QUEUE *q)
{
    CARET *c = &q->caret;
    if (!c->hwnd || c->hidden)
        return;
    DWORD now = GetTickCount();
    if ((int)(now - c->next_toggle) >= 0) {
        caret_set(c, !c->on);
        c->next_toggle = now + c->blink;
    }
}

BOOL WINAPI CreateCaret(HWND h, HBITMAP bmp, int w, int hgt)
{
    QUEUE *q = queue_current();
    if (!q || !IsWindow(h))
        return FALSE;
    DestroyCaret();
    LOCK();
    CARET *c = &q->caret;
    c->hwnd = h;
    c->bmp = bmp;
    if (bmp && bmp != (HBITMAP)1) {
        BITMAP b;
        if (GetObjectA(bmp, sizeof b, &b)) {
            w = b.bmWidth;
            hgt = b.bmHeight;
        }
    }
    c->w = w ? w : sys_metrics[SM_CXBORDER];
    c->h = hgt ? hgt : sys_metrics[SM_CYBORDER];
    c->x = c->y = 0;
    c->hidden = 1;
    c->on = FALSE;
    c->next_toggle = GetTickCount();
    UNLOCK();
    return TRUE;
}

BOOL WINAPI DestroyCaret(void)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    CARET *c = &q->caret;
    if (!c->hwnd) {
        UNLOCK();
        return FALSE;
    }
    caret_set(c, FALSE);
    c->hwnd = NULL;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI SetCaretPos(int x, int y)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    CARET *c = &q->caret;
    if (!c->hwnd) {
        UNLOCK();
        return FALSE;
    }
    if (c->x != x || c->y != y) {
        BOOL was = c->on;
        caret_set(c, FALSE);
        c->x = x;
        c->y = y;
        if (!c->hidden && was)
            caret_set(c, TRUE);
        c->next_toggle = GetTickCount() + c->blink;
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI GetCaretPos(LPPOINT p)
{
    QUEUE *q = queue_current();
    if (!q || !p)
        return FALSE;
    p->x = q->caret.x;
    p->y = q->caret.y;
    return TRUE;
}

BOOL WINAPI HideCaret(HWND h)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    CARET *c = &q->caret;
    if (!c->hwnd || (h && c->hwnd != h)) {
        UNLOCK();
        return FALSE;
    }
    caret_set(c, FALSE);
    c->hidden++;
    UNLOCK();
    return TRUE;
}

BOOL WINAPI ShowCaret(HWND h)
{
    QUEUE *q = queue_current();
    if (!q)
        return FALSE;
    LOCK();
    CARET *c = &q->caret;
    if (!c->hwnd || (h && c->hwnd != h) || !c->hidden) {
        UNLOCK();
        return FALSE;
    }
    c->hidden--;
    if (!c->hidden) {
        caret_set(c, TRUE);
        c->next_toggle = GetTickCount() + c->blink;
    }
    UNLOCK();
    return TRUE;
}

UINT WINAPI GetCaretBlinkTime(void)
{
    QUEUE *q = (QUEUE *)TEB_FIELD(TEB_USERQ);
    return q ? q->caret.blink : 530;
}

BOOL WINAPI SetCaretBlinkTime(UINT ms)
{
    QUEUE *q = queue_current();
    if (q)
        q->caret.blink = ms ? ms : 530;
    return TRUE;
}

/* ------------------------------------------------------------------ hot keys */
BOOL WINAPI RegisterHotKey(HWND h, int id, UINT mods, UINT vk)
{
    LOCK();
    for (int i = 0; i < 64; i++)
        if (hotkeys[i].vk == vk && hotkeys[i].mods == mods && hotkeys[i].tid) {
            UNLOCK();
            SetLastError(ERROR_HOTKEY_ALREADY_REGISTERED);
            return FALSE;
        }
    for (int i = 0; i < 64; i++)
        if (!hotkeys[i].tid) {
            hotkeys[i].hwnd = h;
            hotkeys[i].id = id;
            hotkeys[i].mods = mods;
            hotkeys[i].vk = vk;
            hotkeys[i].tid = GetCurrentThreadId();
            UNLOCK();
            return TRUE;
        }
    UNLOCK();
    return FALSE;
}

BOOL WINAPI UnregisterHotKey(HWND h, int id)
{
    LOCK();
    for (int i = 0; i < 64; i++)
        if (hotkeys[i].tid && hotkeys[i].hwnd == h && hotkeys[i].id == id) {
            hotkeys[i].tid = 0;
            UNLOCK();
            return TRUE;
        }
    UNLOCK();
    return FALSE;
}

static BOOL win_held, win_combo;
static BOOL alt_held, alt_alone, alt_released_alone;

/* for DefWindowProc: the Alt release being handled followed a lone Alt press */
BOOL user_alt_released_alone(void) { return alt_released_alone; }
static BYTE hotkey_eaten[256];

static BOOL hotkey_check(UINT vk, UINT mods)
{
    for (int i = 0; i < 64; i++) {
        HOTKEY *k = &hotkeys[i];
        if (!k->tid || k->vk != vk || (k->mods & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)) != mods)
            continue;
        QUEUE *q = queue_for_thread(k->tid);
        if (!q) {
            k->tid = 0;
            continue;
        }
        queue_post(q, k->hwnd, WM_HOTKEY, k->id, MAKELPARAM(mods, vk));
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ the input thread */
static UINT mk_flags(u32 buttons)
{
    UINT f = 0;
    if (buttons & INF_MB_LEFT)
        f |= swap_buttons ? MK_RBUTTON : MK_LBUTTON;
    if (buttons & INF_MB_RIGHT)
        f |= swap_buttons ? MK_LBUTTON : MK_RBUTTON;
    if (buttons & INF_MB_MIDDLE)
        f |= MK_MBUTTON;
    if (async_keys[VK_SHIFT] & 0x80)
        f |= MK_SHIFT;
    if (async_keys[VK_CONTROL] & 0x80)
        f |= MK_CONTROL;
    return f;
}

static void route_mouse(UINT msg, int x, int y, u32 buttons, int wheel, DWORD time)
{
    LOCK();
    WND *target = NULL;
    QUEUE *q = NULL;
    if (capture_hwnd && (target = wnd_get(capture_hwnd)) && target->q && !target->q->dead) {
        q = target->q;
    } else {
        POINT pt = { x, y };
        if (capture_hwnd)
            capture_hwnd = NULL;
        target = win_from_point(desktop_wnd, pt, TRUE, FALSE);
        if (!target)
            target = desktop_wnd;
        q = target->q;
        if (msg == WM_MOUSEWHEEL && fg_queue) {
            q = fg_queue;
            target = NULL;
        }
    }
    if (q && !q->dead) {
        MSG m;
        m.hwnd = target ? target->self : NULL;
        m.message = WM_INF_RAWMOUSE;
        m.wParam = msg;
        m.lParam = (LPARAM)((wheel & 0xFFFF) << 16) | mk_flags(buttons);
        m.time = time;
        m.pt.x = x;
        m.pt.y = y;
        queue_post_input(q, &m, 0, msg == WM_MOUSEMOVE);
    }
    UNLOCK();
}

static void rit_mouse_locked(struct input_event *e);

/* mouse events come from the input thread and from mouse_event / SendInput
 * on any thread; the button and position state they update is one piece,
 * so they take turns (a lost race here dropped a button release, and a
 * move/size loop waiting for it never ended) */
static void rit_mouse(struct input_event *e)
{
    LOCK();
    rit_mouse_locked(e);
    UNLOCK();
}

static void rit_mouse_locked(struct input_event *e)
{
    int x = e->x, y = e->y;
    if ((e->flags & INF_IEF_SETPOS) && disp_info && (x != disp_info->cursor_x || y != disp_info->cursor_y))
        return;     /* the echo of a SetCursorPos the cursor has already moved on from */
    if (cursor_clip_on && (x < cursor_clip.left || x >= cursor_clip.right || y < cursor_clip.top ||
                           y >= cursor_clip.bottom)) {
        x = imax(cursor_clip.left, imin(x, cursor_clip.right - 1));
        y = imax(cursor_clip.top, imin(y, cursor_clip.bottom - 1));
        SYSCALL(SYS_CURSOR_POS, x, y);
    }
    /* compared with the last position routed, not the cursor: SetCursorPos
     * (and mouse_event, which goes through it) has already moved that */
    BOOL moved = x != routed_x || y != routed_y;
    routed_x = x;
    routed_y = y;
    cursor_x = x;
    cursor_y = y;
    /* a SetCursorPos echo carries the driver's buttons, which know nothing of
     * mouse_event presses: it only moves */
    u32 b = (e->flags & INF_IEF_SETPOS) ? last_buttons : e->buttons, changed = b ^ last_buttons;
    static const struct { u32 bit; UINT down, up; BYTE vk; } btn[3] = {
        { INF_MB_LEFT, WM_LBUTTONDOWN, WM_LBUTTONUP, VK_LBUTTON },
        { INF_MB_RIGHT, WM_RBUTTONDOWN, WM_RBUTTONUP, VK_RBUTTON },
        { INF_MB_MIDDLE, WM_MBUTTONDOWN, WM_MBUTTONUP, VK_MBUTTON },
    };
    if (moved)
        route_mouse(WM_MOUSEMOVE, x, y, b, 0, e->time);
    for (int i = 0; i < 3; i++) {
        if (!(changed & btn[i].bit))
            continue;
        BOOL down = (b & btn[i].bit) != 0;
        int k = i;
        if (swap_buttons && i < 2)
            k = 1 - i;
        BYTE vk = btn[k].vk;
        if (down) {
            async_keys[vk] = 0x81;
            alt_alone = FALSE;      /* Alt+click is not a lone Alt */
        } else
            async_keys[vk] &= ~0x80;
        route_mouse(down ? btn[k].down : btn[k].up, x, y, b, 0, e->time);
    }
    last_buttons = b;
    if (e->wheel)
        route_mouse(WM_MOUSEWHEEL, x, y, b, -e->wheel * WHEEL_DELTA, e->time);
}

static void rit_key_locked(struct input_event *e);

/* keys come from the input thread and from keybd_event / SendInput: one at a time */
static void rit_key(struct input_event *e)
{
    LOCK();
    rit_key_locked(e);
    UNLOCK();
}

static void rit_key_locked(struct input_event *e)
{
    UINT vk = e->vk & 0xFF;
    BOOL up = (e->flags & INF_IEF_UP) != 0;
    BOOL repeat = (e->flags & INF_IEF_REPEAT) != 0;
    if (!vk)
        return;
    BOOL was_down = (async_keys[vk] & 0x80) != 0;
    if (!up) {
        if (!was_down)
            toggles[vk] ^= 1;
        async_keys[vk] = 0x81;
    } else
        async_keys[vk] &= ~0x80;
    {
        UINT sc = (e->scan & 0x7F) | ((e->flags & INF_IEF_EXTENDED) ? 0x80 : 0);
        if (sc) {
            if (!up) {
                if (!(scan_keys[sc] & 0x80))
                    scan_presses[sc]++;
                scan_keys[sc] = 0x80;
            } else
                scan_keys[sc] = 0;
        }
    }
    if (vk == VK_SHIFT) {
        /* left and right shift are one VK_SHIFT, down while either is */
        UINT side = (e->scan & 0x7F) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        if (!up)
            async_keys[side] = 0x81;
        else
            async_keys[side] &= ~0x80;
        if ((async_keys[VK_LSHIFT] | async_keys[VK_RSHIFT]) & 0x80)
            async_keys[VK_SHIFT] |= 0x80;
        else
            async_keys[VK_SHIFT] &= ~0x80;
    }
    if (vk == VK_CONTROL)
        async_keys[(e->flags & INF_IEF_EXTENDED) ? VK_RCONTROL : VK_LCONTROL] = async_keys[VK_CONTROL];
    if (vk == VK_MENU)
        async_keys[(e->flags & INF_IEF_EXTENDED) ? VK_RMENU : VK_LMENU] = async_keys[VK_MENU];
    toggles[VK_CAPITAL] = (e->mods & INF_MOD_CAPS) ? 1 : 0;
    toggles[VK_NUMLOCK] = (e->mods & INF_MOD_NUM) ? 1 : 0;
    toggles[VK_SCROLL] = (e->mods & INF_MOD_SCROLL) ? 1 : 0;
    BOOL alt = (e->mods & INF_MOD_ALT) != 0, ctrl = (e->mods & INF_MOD_CTRL) != 0, shift = (e->mods & INF_MOD_SHIFT) != 0;

    /* was Alt pressed and released with nothing else in between? (the menu
     * bar only activates then; an app that handles Alt+Enter itself never
     * shows DefWindowProc the Enter, so this is judged here, on raw input) */
    if (vk == VK_MENU) {
        if (!up && !repeat && !alt_held) {
            alt_alone = TRUE;
            alt_held = TRUE;
        } else if (up) {
            alt_released_alone = alt_alone;
            alt_held = FALSE;
        }
    } else if (!up)
        alt_alone = FALSE;

    /* the logo key is a modifier: Start opens when it is released with
     * nothing pressed in between; with a key it makes a MOD_WIN hotkey */
    if (vk == VK_LWIN || vk == VK_RWIN) {
        if (!up) {
            if (!win_held)
                win_combo = FALSE;
            win_held = TRUE;
        } else if (!(async_keys[vk == VK_LWIN ? VK_RWIN : VK_LWIN] & 0x80)) {
            win_held = FALSE;
            if (!win_combo)
                shell_notify(HSHELL_TASKMAN, NULL);
        }
    } else if (!up && win_held)
        win_combo = TRUE;
    /* the release of a key that fired a hotkey is not the application's either */
    if (up && hotkey_eaten[vk]) {
        hotkey_eaten[vk] = 0;
        return;
    }

    /* system keys */
    if (!up) {
        UINT hm = (alt ? MOD_ALT : 0) | (ctrl ? MOD_CONTROL : 0) | (shift ? MOD_SHIFT : 0) | (win_held ? MOD_WIN : 0);
        if ((vk == VK_TAB && alt && !ctrl)) {
            alt_tab_step(shift, !alt_tab_active);
            alt_tab_active = TRUE;
            return;
        }
        if (vk == VK_ESCAPE && ctrl && !alt) {
            shell_notify(HSHELL_TASKMAN, NULL);
            return;
        }
        if (vk == VK_ESCAPE && alt && !ctrl) {
            /* Alt+Esc: send the active window to the back */
            HWND a = GetForegroundWindow();
            if (a) {
                LOCK();
                WND *w = wnd_get(a);
                if (w && w->q)
                    queue_post(w->q, a, WM_SYSCOMMAND, SC_PREVWINDOW, 0);
                UNLOCK();
            }
            return;
        }
        if (vk == VK_SNAPSHOT) {
            shell_notify(0x7F00, NULL);    /* print screen: the shell copies the screen */
            return;
        }
        LOCK();
        BOOL hk = hotkey_check(vk, hm);
        UNLOCK();
        if (hk) {
            hotkey_eaten[vk] = 1;
            return;
        }
    } else if (vk == VK_MENU && alt_tab_active) {
        alt_tab_active = FALSE;
        alt_tab_finish();
        return;
    }
    if (alt_tab_active && (vk == VK_TAB || vk == VK_MENU || vk == VK_SHIFT))
        return;

    LOCK();
    QUEUE *q = fg_queue;
    if (!q || q->dead)
        q = desktop_wnd && desktop_wnd->q ? desktop_wnd->q : NULL;
    if (q) {
        MSG m;
        m.hwnd = NULL;
        m.message = WM_INF_RAWKEY;
        m.wParam = vk;
        m.lParam = 1 | ((e->scan & 0xFF) << 16) | ((e->flags & INF_IEF_EXTENDED) ? (1 << 24) : 0) |
                   (alt ? (1 << 29) : 0) | ((was_down || up) ? (1 << 30) : 0) | (up ? (1u << 31) : 0);
        if (vk == VK_MENU && up)
            m.lParam &= ~(1 << 29);
        if (vk == VK_MENU && !up)
            m.lParam |= 1 << 29;
        m.time = e->time;
        m.pt.x = cursor_x;
        m.pt.y = cursor_y;
        queue_post_input(q, &m, 0, FALSE);
    }
    UNLOCK();
}

static DWORD WINAPI rit_thread(LPVOID p)
{
    QUEUE *me = queue_current();
    LOCK();
    me->flags |= QF_SYSTEM;
    sys_queue = me;
    UNLOCK();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    struct input_event ev[64];
    DWORD last_reap = GetTickCount(), reap_again = 0;
    user_log("USER: input thread running");
    for (;;) {
        int n = (int)SYSCALL(SYS_INPUT_READ, (u32)ev, 64, reap_again ? 60 : 250);
        if (n < 0)
            n = 0;
        BOOL reap = FALSE;
        for (int i = 0; i < n; i++) {
            if (ev[i].type == INF_IEV_KEY)
                rit_key(&ev[i]);
            else if (ev[i].type == INF_IEV_MOUSE)
                rit_mouse(&ev[i]);
            else if (ev[i].type == INF_IEV_THREADEXIT)
                reap = TRUE;
        }
        /* the exiting thread may still be finishing in the kernel: look again shortly */
        if (reap)
            reap_again = GetTickCount() + 60;
        if (reap || (reap_again && (int)(GetTickCount() - reap_again) >= 0) || GetTickCount() - last_reap >= 1000) {
            if (!reap)
                reap_again = 0;
            last_reap = GetTickCount();
            queue_reap_dead();
        }
    }
    return 0;
}

/* are the input and desktop threads alive? (their process may have died) */
static BOOL system_threads_alive(void)
{
    if (!user_system_ready || !sys_queue || sys_queue->dead || !queue_for_thread(sys_queue->tid))
        return FALSE;
    if (!desktop_wnd->q || desktop_wnd->q->dead || !queue_for_thread(desktop_wnd->tid))
        return FALSE;
    return TRUE;
}

void input_system_start(void)
{
    LOCK();
    if (system_threads_alive()) {
        UNLOCK();
        return;
    }
    user_system_ready = TRUE;
    UNLOCK();
    desktop_thread_start();
    HANDLE t = CreateThread(NULL, 0, rit_thread, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    /* wait until the input thread has its queue so a second caller sees it alive */
    for (int i = 0; i < 200 && !sys_queue; i++)
        Sleep(5);
}

/* the system process (INFSYS.EXE) calls this with NULL at boot; the shell
 * calls it with its main window. The input and desktop threads run in the
 * first caller's process and are recreated if that process ever dies. */
BOOL WINAPI InfUserStartSystem(HWND shell)
{
    if (shell) {
        /* one shell at a time: a live shell window of another process keeps the job */
        LOCK();
        WND *cur = shell_hwnd ? wnd_get(shell_hwnd) : NULL;
        BOOL take = !cur || (cur->flags & WF_DESTROYED) || !cur->q || cur->q->dead ||
                    cur->pid == GetCurrentProcessId();
        if (take)
            shell_hwnd = shell;
        UNLOCK();
        if (!take)
            user_log("USER: process %u asked to be the shell while another one is running; refused",
                     (unsigned)GetCurrentProcessId());
        else
            SYSCALL0(SYS_SHELL_READY);
    }
    input_system_start();
    SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
    return TRUE;
}

/* the process that hosted the system threads is going away */
void input_system_process_gone(DWORD pid)
{
    if (sys_queue && sys_queue->pid == pid) {
        sys_queue = NULL;
        user_system_ready = FALSE;
    }
    if (desktop_wnd && desktop_wnd->pid == pid) {
        desktop_wnd->q = NULL;
        desktop_wnd->tid = 0;
        user_system_ready = FALSE;
    }
    if (shell_hwnd) {
        WND *s = wnd_get(shell_hwnd);
        if (!s || s->pid == pid)
            shell_hwnd = NULL;
    }
}

BOOL WINAPI InfSetTaskbarWindow(HWND h)
{
    taskbar_hwnd = h;
    return TRUE;
}

/* ------------------------------------------------------------------ mouse translation (receiving thread) */
BOOL translate_mouse(QUEUE *q, MSG *m, BOOL remove)
{
    UINT msg = (UINT)m->wParam;
    POINT pt = m->pt;
    UINT keys = (UINT)(m->lParam & 0xFFFF);
    short wheel = (short)((DWORD)m->lParam >> 16);
    HWND target = m->hwnd;
    LOCK();
    WND *w = wnd_get(target);
    BOOL captured = q->capture && wnd_get(q->capture);
    if (captured) {
        target = q->capture;
        w = wnd_get(target);
    } else if (msg == WM_MOUSEWHEEL) {
        target = q->focus ? q->focus : q->active;
        w = wnd_get(target);
    } else if (!w || w->tid != q->tid) {
        /* the window changed hands or vanished: find ours under the point */
        w = win_from_point(desktop_wnd, pt, TRUE, FALSE);
        if (!w || w->tid != q->tid) {
            UNLOCK();
            return FALSE;
        }
        target = w->self;
    }
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    BOOL disabled = FALSE;
    for (WND *x = w; x && x != desktop_wnd; x = (x->style & WS_CHILD) ? x->parent : NULL)
        if (x->style & WS_DISABLED)
            disabled = TRUE;
    int capkind = q->capture_kind;
    UNLOCK();

    LRESULT ht = HTCLIENT;
    if (msg == WM_MOUSEWHEEL) {
        m->hwnd = target;
        m->message = WM_MOUSEWHEEL;
        m->wParam = MAKEWPARAM(keys, wheel);
        m->lParam = MAKELPARAM(pt.x, pt.y);
        return TRUE;
    }
    if (!captured) {
        if (disabled)
            ht = HTERROR;
        else {
            ht = SendMessageA(target, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
            /* transparent: the window underneath (same thread) gets it */
            for (int guard = 0; ht == HTTRANSPARENT && guard < 16; guard++) {
                LOCK();
                WND *cw = wnd_get(target), *next = NULL;
                if (cw) {
                    for (WND *s = cw->next; s; s = s->next)
                        if ((s->style & WS_VISIBLE) && s->tid == q->tid) {
                            RECT r;
                            wnd_screen_rect(s, &r);
                            if (PtInRect(&r, pt)) {
                                next = s;
                                break;
                            }
                        }
                    if (!next && cw->parent && cw->parent != desktop_wnd)
                        next = cw->parent;
                }
                UNLOCK();
                if (!next)
                    return FALSE;
                target = next->self;
                ht = SendMessageA(target, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
            }
        }
    }
    if (!IsWindow(target))
        return FALSE;
    BOOL down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
    if (!remove)
        goto cook;
    /* per-queue key state for the buttons */
    LOCK();
    switch (msg) {
    case WM_LBUTTONDOWN: q->keys[VK_LBUTTON] = 0x80 | (q->keys[VK_LBUTTON] ^ 1); break;
    case WM_LBUTTONUP: q->keys[VK_LBUTTON] &= ~0x80; break;
    case WM_RBUTTONDOWN: q->keys[VK_RBUTTON] = 0x80 | (q->keys[VK_RBUTTON] ^ 1); break;
    case WM_RBUTTONUP: q->keys[VK_RBUTTON] &= ~0x80; break;
    case WM_MBUTTONDOWN: q->keys[VK_MBUTTON] = 0x80 | (q->keys[VK_MBUTTON] ^ 1); break;
    case WM_MBUTTONUP: q->keys[VK_MBUTTON] &= ~0x80; break;
    }
    UNLOCK();
    if (!captured && capkind == 0) {
        /* the cursor shape */
        HWND setcur = target;
        if (disabled) {
            /* the disabled window's top-level ancestor answers (it beeps and shows the modal popup) */
            LOCK();
            WND *tw = wnd_get(target);
            WND *top = tw ? wnd_top_level(tw) : NULL;
            setcur = top ? top->self : target;
            UNLOCK();
        }
        SendMessageA(setcur, WM_SETCURSOR, (WPARAM)setcur, MAKELPARAM(ht, msg));
    }
    if (down && !captured) {
        LOCK();
        WND *tw = wnd_get(target);
        WND *top = tw ? wnd_top_level(tw) : NULL;
        BOOL need = top && top != desktop_wnd && (q->active != top->self || fg_queue != q) &&
                    !(top->exstyle & WS_EX_NOACTIVATE);
        HWND toph = top ? top->self : NULL;
        UNLOCK();
        if (need && !disabled) {
            LRESULT ma = SendMessageA(target, WM_MOUSEACTIVATE, (WPARAM)toph, MAKELPARAM(ht, msg));
            if (ma == MA_ACTIVATE || ma == MA_ACTIVATEANDEAT || ma == 0) {
                LOCK();
                WND *t2 = wnd_get(toph);
                if (t2)
                    win_activate(t2, TRUE);
                UNLOCK();
            }
            if (ma == MA_ACTIVATEANDEAT || ma == MA_NOACTIVATEANDEAT)
                return FALSE;
        }
    }
    if (ht == HTERROR || ht == HTNOWHERE)
        return FALSE;
    if (down && remove && !captured) {
        /* tell the ancestors of a child window that a button went down on it */
        HWND c = target;
        for (int guard = 0; guard < 32; guard++) {
            LONG st = GetWindowLongA(c, GWL_STYLE), ex = GetWindowLongA(c, GWL_EXSTYLE);
            if (!(st & WS_CHILD) || (ex & WS_EX_NOPARENTNOTIFY))
                break;
            HWND p = GetParent(c);
            if (!p)
                break;
            POINT pc = pt;
            ScreenToClient(p, &pc);
            SendMessageA(p, WM_PARENTNOTIFY, msg, MAKELPARAM(pc.x, pc.y));
            c = p;
        }
    }
    /* WM_MOUSELEAVE tracking */
    LOCK();
    if (q->mouse_hwnd != target) {
        if (q->track_hwnd && q->track_hwnd == q->mouse_hwnd && (q->track_flags & TME_LEAVE)) {
            queue_post(q, q->track_hwnd, (q->track_flags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE, 0, 0);
            q->track_hwnd = NULL;
            q->track_flags = 0;
        }
        q->mouse_hwnd = target;
    }
    UNLOCK();
cook:;
    UINT out = msg;
    WPARAM wp = keys;
    LPARAM lp;
    if (ht != HTCLIENT && !captured) {
        out = msg - WM_MOUSEMOVE + WM_NCMOUSEMOVE;
        wp = ht;
        lp = MAKELPARAM(pt.x, pt.y);
    } else {
        POINT c = pt;
        ScreenToClient(target, &c);
        lp = MAKELPARAM(c.x, c.y);
    }
    /* double clicks */
    if (down && remove) {
        LOCK();
        WND *tw = wnd_get(target);
        BOOL dbl_ok = tw && ((ht != HTCLIENT && !captured) || (tw->cls->style & CS_DBLCLKS));
        DWORD now = m->time;
        BOOL dbl = dbl_ok && q->last_click_hwnd == target && q->last_click_msg == msg &&
                   now - q->last_click_time <= dblclick_time &&
                   iabs(pt.x - q->last_click_pt.x) <= dblclick_cx && iabs(pt.y - q->last_click_pt.y) <= dblclick_cy;
        if (dbl) {
            out += WM_LBUTTONDBLCLK - WM_LBUTTONDOWN;
            q->last_click_hwnd = NULL;
        } else {
            q->last_click_hwnd = target;
            q->last_click_msg = msg;
            q->last_click_time = now;
            q->last_click_pt = pt;
        }
        UNLOCK();
    }
    if (remove && hook_present(WH_MOUSE)) {
        MOUSEHOOKSTRUCT mh = { pt, target, (UINT)ht, 0 };
        if (hook_call(WH_MOUSE, HC_ACTION, out, (LPARAM)&mh))
            return FALSE;
    }
    m->hwnd = target;
    m->message = out;
    m->wParam = wp;
    m->lParam = lp;
    return TRUE;
}

BOOL WINAPI TrackMouseEvent(LPTRACKMOUSEEVENT t)
{
    if (!t || t->cbSize < sizeof *t)
        return FALSE;
    QUEUE *q = queue_current();
    LOCK();
    if (t->dwFlags & TME_QUERY) {
        t->dwFlags = q->track_flags;
        t->hwndTrack = q->track_hwnd;
        t->dwHoverTime = 400;
    } else if (t->dwFlags & TME_CANCEL) {
        if (q->track_hwnd == t->hwndTrack) {
            q->track_flags = 0;
            q->track_hwnd = NULL;
        }
    } else {
        q->track_flags = t->dwFlags;
        q->track_hwnd = t->hwndTrack;
        /* already outside: leave at once */
        POINT p = { cursor_x, cursor_y };
        WND *w = win_from_point(desktop_wnd, p, FALSE, FALSE);
        if ((t->dwFlags & TME_LEAVE) && (!w || w->self != t->hwndTrack)) {
            queue_post(q, t->hwndTrack, (t->dwFlags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE, 0, 0);
            q->track_flags = 0;
            q->track_hwnd = NULL;
        } else
            q->mouse_hwnd = t->hwndTrack;
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI _TrackMouseEvent(LPTRACKMOUSEEVENT t) { return TrackMouseEvent(t); }

/* ------------------------------------------------------------------ synthesized input */
void WINAPI keybd_event(BYTE vk, BYTE scan, DWORD flags, ULONG_PTR extra)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = INF_IEV_KEY;
    /* a sided modifier is the generic key on that side, as the keyboard sends it:
     * VK_RSHIFT is VK_SHIFT with scan code 36h, VK_RCONTROL / VK_RMENU are
     * extended VK_CONTROL / VK_MENU */
    switch (vk) {
    case VK_LSHIFT: vk = VK_SHIFT; if (!scan) scan = 0x2A; break;
    case VK_RSHIFT: vk = VK_SHIFT; if (!scan) scan = 0x36; break;
    case VK_LCONTROL: vk = VK_CONTROL; break;
    case VK_RCONTROL: vk = VK_CONTROL; flags |= KEYEVENTF_EXTENDEDKEY; break;
    case VK_LMENU: vk = VK_MENU; break;
    case VK_RMENU: vk = VK_MENU; flags |= KEYEVENTF_EXTENDEDKEY; break;
    }
    e.vk = vk;
    e.scan = scan ? scan : vk_to_scan[vk];
    e.flags = ((flags & KEYEVENTF_KEYUP) ? INF_IEF_UP : 0) | ((flags & KEYEVENTF_EXTENDEDKEY) ? INF_IEF_EXTENDED : 0);
    e.time = GetTickCount();
    e.mods = ((async_keys[VK_SHIFT] & 0x80) ? INF_MOD_SHIFT : 0) | ((async_keys[VK_CONTROL] & 0x80) ? INF_MOD_CTRL : 0) |
             ((async_keys[VK_MENU] & 0x80) ? INF_MOD_ALT : 0) | (toggles[VK_CAPITAL] ? INF_MOD_CAPS : 0) |
             (toggles[VK_NUMLOCK] ? INF_MOD_NUM : 0);
    if (vk == VK_SHIFT) e.mods = (flags & KEYEVENTF_KEYUP) ? e.mods & ~INF_MOD_SHIFT : e.mods | INF_MOD_SHIFT;
    if (vk == VK_CONTROL) e.mods = (flags & KEYEVENTF_KEYUP) ? e.mods & ~INF_MOD_CTRL : e.mods | INF_MOD_CTRL;
    if (vk == VK_MENU) e.mods = (flags & KEYEVENTF_KEYUP) ? e.mods & ~INF_MOD_ALT : e.mods | INF_MOD_ALT;
    rit_key(&e);
}

void WINAPI mouse_event(DWORD flags, DWORD dx, DWORD dy, DWORD data, ULONG_PTR extra)
{
    POINT p;
    GetCursorPos(&p);
    if (flags & MOUSEEVENTF_MOVE) {
        if (flags & MOUSEEVENTF_ABSOLUTE) {
            p.x = MulDiv(dx, sys_metrics[SM_CXSCREEN], 65536);
            p.y = MulDiv(dy, sys_metrics[SM_CYSCREEN], 65536);
        } else {
            p.x += (int)dx;
            p.y += (int)dy;
        }
        SetCursorPos(p.x, p.y);
        GetCursorPos(&p);
    }
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = INF_IEV_MOUSE;
    e.x = p.x;
    e.y = p.y;
    u32 b = last_buttons;
    if (flags & MOUSEEVENTF_LEFTDOWN) b |= INF_MB_LEFT;
    if (flags & MOUSEEVENTF_LEFTUP) b &= ~INF_MB_LEFT;
    if (flags & MOUSEEVENTF_RIGHTDOWN) b |= INF_MB_RIGHT;
    if (flags & MOUSEEVENTF_RIGHTUP) b &= ~INF_MB_RIGHT;
    if (flags & MOUSEEVENTF_MIDDLEDOWN) b |= INF_MB_MIDDLE;
    if (flags & MOUSEEVENTF_MIDDLEUP) b &= ~INF_MB_MIDDLE;
    e.buttons = b;
    if (flags & MOUSEEVENTF_WHEEL)
        e.wheel = -(int)(short)data / WHEEL_DELTA;
    e.time = GetTickCount();
    rit_mouse(&e);
}

UINT WINAPI SendInput(UINT n, LPINPUT in, int size)
{
    for (UINT i = 0; i < n; i++) {
        if (in[i].type == INPUT_KEYBOARD)
            keybd_event((BYTE)in[i].ki.wVk, (BYTE)in[i].ki.wScan, in[i].ki.dwFlags, in[i].ki.dwExtraInfo);
        else if (in[i].type == INPUT_MOUSE)
            mouse_event(in[i].mi.dwFlags, in[i].mi.dx, in[i].mi.dy, in[i].mi.mouseData, in[i].mi.dwExtraInfo);
    }
    return n;
}

BOOL WINAPI BlockInput(BOOL b) { return FALSE; }
BOOL WINAPI AttachThreadInput(DWORD a, DWORD b, BOOL attach) { return TRUE; }
BOOL WINAPI GetLastInputInfo(PLASTINPUTINFO p)
{
    if (!p)
        return FALSE;
    p->dwTime = GetTickCount();
    return TRUE;
}

BOOL WINAPI GetGUIThreadInfo(DWORD tid, PGUITHREADINFO gi)
{
    if (!gi)
        return FALSE;
    LOCK();
    QUEUE *q = tid ? queue_for_thread(tid) : fg_queue;
    memset(&gi->flags, 0, sizeof *gi - sizeof gi->cbSize);
    if (q) {
        gi->hwndActive = q->active;
        gi->hwndFocus = q->focus;
        gi->hwndCapture = q->capture;
        gi->hwndCaret = q->caret.hwnd;
        SetRect(&gi->rcCaret, q->caret.x, q->caret.y, q->caret.x + q->caret.w, q->caret.y + q->caret.h);
        if (q->caret.on)
            gi->flags |= GUI_CARETBLINKING;
        if (q->capture_kind == 1)
            gi->flags |= GUI_INMOVESIZE;
        if (q->menu_mode)
            gi->flags |= GUI_INMENUMODE;
    }
    UNLOCK();
    return q != NULL;
}
