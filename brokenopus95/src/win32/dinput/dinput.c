/* DINPUT.DLL: DirectInput (DirectX 3/5/7 interfaces) for the system
 * keyboard and mouse. Devices are polled: the keyboard from USER's
 * asynchronous key state (virtual keys mapped to DIK scan codes), the mouse
 * from cursor position differences (re-centred while an exclusive,
 * foreground mouse is acquired) and button states; the wheel comes from a
 * message hook on the cooperative window's thread. A 4 ms polling thread
 * turns state changes into buffered events for GetDeviceData and signals
 * SetEventNotification events. Joysticks are the kernel's game controllers
 * (SYS_JOY_*: the keypad joystick and virtio-input controllers), with
 * DIPROP_RANGE / DEADZONE / SATURATION per axis, DIJOYSTATE, DIJOYSTATE2 and
 * any application data format, and buffered data. */
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0700
#define DirectInputCreateA hdr_DirectInputCreateA
#define DirectInputCreateW hdr_DirectInputCreateW
#define DirectInputCreateEx hdr_DirectInputCreateEx
#include <dinput.h>
#undef DirectInputCreateA
#undef DirectInputCreateW
#undef DirectInputCreateEx
#include "sys.h"

int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

/* ------------------------------------------------------------------ GUIDs (defined here) */
#define BFC7 { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 }
static const GUID di_IID_IUnknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID di_IID_IClassFactory = { 0x00000001, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID di_IID_IDirectInputA = { 0x89521360, 0xAA8A, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInputW = { 0x89521361, 0xAA8A, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInput2A = { 0x5944E662, 0xAA8A, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInput2W = { 0x5944E663, 0xAA8A, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInput7A = { 0x9A4CB684, 0x236D, 0x11D3, { 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE } };
static const GUID di_IID_IDirectInput7W = { 0x9A4CB685, 0x236D, 0x11D3, { 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE } };
static const GUID di_IID_IDirectInputDeviceA = { 0x5944E680, 0xC92E, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInputDeviceW = { 0x5944E681, 0xC92E, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInputDevice2A = { 0x5944E682, 0xC92E, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInputDevice2W = { 0x5944E683, 0xC92E, 0x11CF, BFC7 };
static const GUID di_IID_IDirectInputDevice7A = { 0x57D7C6BC, 0x2356, 0x11D3, { 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE } };
static const GUID di_IID_IDirectInputDevice7W = { 0x57D7C6BD, 0x2356, 0x11D3, { 0x8E, 0x9D, 0x00, 0xC0, 0x4F, 0x68, 0x44, 0xAE } };
static const GUID di_GUID_SysMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, BFC7 };
static const GUID di_GUID_SysKeyboard = { 0x6F1D2B61, 0xD5A0, 0x11CF, BFC7 };
static const GUID di_GUID_XAxis = { 0xA36D02E0, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_YAxis = { 0xA36D02E1, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_ZAxis = { 0xA36D02E2, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_RxAxis = { 0xA36D02F4, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_RyAxis = { 0xA36D02F5, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_RzAxis = { 0xA36D02E3, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_Slider = { 0xA36D02E4, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_POV = { 0xA36D02F2, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_Joystick = { 0x6F1D2B70, 0xD5A0, 0x11CF, BFC7 };
static const GUID di_GUID_Button = { 0xA36D02F0, 0xC9F3, 0x11CF, BFC7 };
static const GUID di_GUID_Key = { 0x55728220, 0xD33C, 0x11CF, BFC7 };
static const GUID di_CLSID_DirectInput = { 0x25E609E0, 0xB259, 0x11CF, BFC7 };
static const GUID di_CLSID_DirectInputDevice = { 0x25E609E1, 0xB259, 0x11CF, BFC7 };

static BOOL guid_eq(const GUID *a, const GUID *b) { return a && b && !memcmp(a, b, sizeof(GUID)); }

static void di_log(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "DINPUT: ");
    rtl_vsnprintf(b + 8, sizeof b - 8, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

/* ------------------------------------------------------------------ the standard data formats */
#define KEYOBJ(n) { &di_GUID_Key, n, 0x8000000C | ((n) << 8), 0 }
static DIOBJECTDATAFORMAT kbd_objs[256] = {
#define K8(b) KEYOBJ(b), KEYOBJ(b + 1), KEYOBJ(b + 2), KEYOBJ(b + 3), KEYOBJ(b + 4), KEYOBJ(b + 5), KEYOBJ(b + 6), KEYOBJ(b + 7)
#define K64(b) K8(b), K8(b + 8), K8(b + 16), K8(b + 24), K8(b + 32), K8(b + 40), K8(b + 48), K8(b + 56)
    K64(0), K64(64), K64(128), K64(192)
};
const DIDATAFORMAT c_dfDIKeyboard = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 256, 256,
                                      kbd_objs };

static DIOBJECTDATAFORMAT mouse_objs[] = {
    { &di_GUID_XAxis, 0, 0x00FFFF03, 0 },
    { &di_GUID_YAxis, 4, 0x00FFFF03, 0 },
    { &di_GUID_ZAxis, 8, 0x80FFFF03, 0 },
    { NULL, 12, 0x00FFFF0C, 0 },
    { NULL, 13, 0x00FFFF0C, 0 },
    { NULL, 14, 0x80FFFF0C, 0 },
    { NULL, 15, 0x80FFFF0C, 0 },
    { NULL, 16, 0x80FFFF0C, 0 },
    { NULL, 17, 0x80FFFF0C, 0 },
    { NULL, 18, 0x80FFFF0C, 0 },
    { NULL, 19, 0x80FFFF0C, 0 },
};
const DIDATAFORMAT c_dfDIMouse = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 16, 7,
                                   mouse_objs };
const DIDATAFORMAT c_dfDIMouse2 = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_RELAXIS, 20, 11,
                                    mouse_objs };

/* DIJOYSTATE: six axes, two sliders, four hats, 32 buttons; DIJOYSTATE2 adds 96
 * buttons and the velocity, acceleration and force aspects of every axis */
#define JAXES(base, fl)                                                                                        \
    { &di_GUID_XAxis, (base) + 0, 0x80FFFF03, fl }, { &di_GUID_YAxis, (base) + 4, 0x80FFFF03, fl },            \
    { &di_GUID_ZAxis, (base) + 8, 0x80FFFF03, fl }, { &di_GUID_RxAxis, (base) + 12, 0x80FFFF03, fl },          \
    { &di_GUID_RyAxis, (base) + 16, 0x80FFFF03, fl }, { &di_GUID_RzAxis, (base) + 20, 0x80FFFF03, fl },        \
    { &di_GUID_Slider, (base) + 24, 0x80FFFF03, fl }, { &di_GUID_Slider, (base) + 28, 0x80FFFF03, fl }
#define JPOVS { &di_GUID_POV, 32, 0x80FFFF10, 0 }, { &di_GUID_POV, 36, 0x80FFFF10, 0 }, \
              { &di_GUID_POV, 40, 0x80FFFF10, 0 }, { &di_GUID_POV, 44, 0x80FFFF10, 0 }
#define JB(n) { NULL, 48 + (n), 0x80FFFF0C, 0 }
#define JB8(n) JB(n), JB(n + 1), JB(n + 2), JB(n + 3), JB(n + 4), JB(n + 5), JB(n + 6), JB(n + 7)
#define JB32(n) JB8(n), JB8(n + 8), JB8(n + 16), JB8(n + 24)
static DIOBJECTDATAFORMAT joy_objs[] = { JAXES(0, 0), JPOVS, JB32(0) };
static DIOBJECTDATAFORMAT joy2_objs[] = {
    JAXES(0, DIDOI_ASPECTPOSITION), JPOVS, JB32(0), JB32(32), JB32(64), JB32(96),
    JAXES(176, DIDOI_ASPECTVELOCITY), JAXES(208, DIDOI_ASPECTACCEL), JAXES(240, DIDOI_ASPECTFORCE),
};
const DIDATAFORMAT c_dfDIJoystick = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, 80,
                                      sizeof joy_objs / sizeof joy_objs[0], joy_objs };
const DIDATAFORMAT c_dfDIJoystick2 = { sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, 272,
                                       sizeof joy2_objs / sizeof joy2_objs[0], joy2_objs };

/* ------------------------------------------------------------------ virtual keys to DIK scan codes */
void WINAPI InfGetKeyScanState(BYTE *state, DWORD *presses);
static BYTE vk_to_dik[256];

static void keymap_init(void)
{
    static const BYTE pairs[][2] = {
        { VK_ESCAPE, 0x01 }, { VK_OEM_MINUS, 0x0C }, { VK_OEM_PLUS, 0x0D }, { VK_BACK, 0x0E }, { VK_TAB, 0x0F },
        { VK_OEM_4, 0x1A }, { VK_OEM_6, 0x1B }, { VK_RETURN, 0x1C }, { VK_LCONTROL, 0x1D }, { VK_OEM_1, 0x27 },
        { VK_OEM_7, 0x28 }, { VK_OEM_3, 0x29 }, { VK_LSHIFT, 0x2A }, { VK_OEM_5, 0x2B }, { VK_OEM_COMMA, 0x33 },
        { VK_OEM_PERIOD, 0x34 }, { VK_OEM_2, 0x35 }, { VK_RSHIFT, 0x36 }, { VK_MULTIPLY, 0x37 }, { VK_LMENU, 0x38 },
        { VK_SPACE, 0x39 }, { VK_CAPITAL, 0x3A }, { VK_NUMLOCK, 0x45 }, { VK_SCROLL, 0x46 }, { VK_NUMPAD7, 0x47 },
        { VK_NUMPAD8, 0x48 }, { VK_NUMPAD9, 0x49 }, { VK_SUBTRACT, 0x4A }, { VK_NUMPAD4, 0x4B }, { VK_NUMPAD5, 0x4C },
        { VK_NUMPAD6, 0x4D }, { VK_ADD, 0x4E }, { VK_NUMPAD1, 0x4F }, { VK_NUMPAD2, 0x50 }, { VK_NUMPAD3, 0x51 },
        { VK_NUMPAD0, 0x52 }, { VK_DECIMAL, 0x53 }, { 0xE2 /* VK_OEM_102 */, 0x56 }, { VK_F11, 0x57 },
        { VK_F12, 0x58 }, { VK_RCONTROL, 0x9D }, { VK_DIVIDE, 0xB5 }, { VK_SNAPSHOT, 0xB7 }, { VK_RMENU, 0xB8 },
        { VK_PAUSE, 0xC5 }, { VK_HOME, 0xC7 }, { VK_UP, 0xC8 }, { VK_PRIOR, 0xC9 }, { VK_LEFT, 0xCB },
        { VK_RIGHT, 0xCD }, { VK_END, 0xCF }, { VK_DOWN, 0xD0 }, { VK_NEXT, 0xD1 }, { VK_INSERT, 0xD2 },
        { VK_DELETE, 0xD3 }, { VK_LWIN, 0xDB }, { VK_RWIN, 0xDC }, { VK_APPS, 0xDD },
    };
    static const char row1[] = "1234567890", rowq[] = "QWERTYUIOP", rowa[] = "ASDFGHJKL", rowz[] = "ZXCVBNM";
    for (int i = 0; row1[i]; i++)
        vk_to_dik[(BYTE)row1[i]] = 0x02 + i;
    for (int i = 0; rowq[i]; i++)
        vk_to_dik[(BYTE)rowq[i]] = 0x10 + i;
    for (int i = 0; rowa[i]; i++)
        vk_to_dik[(BYTE)rowa[i]] = 0x1E + i;
    for (int i = 0; rowz[i]; i++)
        vk_to_dik[(BYTE)rowz[i]] = 0x2C + i;
    for (int i = 0; i < 10; i++)
        vk_to_dik[VK_F1 + i] = 0x3B + i;
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++)
        vk_to_dik[pairs[i][0]] = pairs[i][1];
}

static const char *dik_name(int dik)
{
    static const struct { BYTE dik; const char *name; } names[] = {
        { 0x01, "Esc" }, { 0x0C, "-" }, { 0x0D, "=" }, { 0x0E, "Backspace" }, { 0x0F, "Tab" }, { 0x1A, "[" },
        { 0x1B, "]" }, { 0x1C, "Enter" }, { 0x1D, "Ctrl" }, { 0x27, ";" }, { 0x28, "'" }, { 0x29, "`" },
        { 0x2A, "Shift" }, { 0x2B, "\\" }, { 0x33, "," }, { 0x34, "." }, { 0x35, "/" }, { 0x36, "Right Shift" },
        { 0x37, "Num *" }, { 0x38, "Alt" }, { 0x39, "Space" }, { 0x3A, "Caps Lock" }, { 0x45, "Num Lock" },
        { 0x46, "Scroll Lock" }, { 0x4A, "Num -" }, { 0x4E, "Num +" }, { 0x53, "Num Del" }, { 0x9D, "Right Ctrl" },
        { 0xB5, "Num /" }, { 0xB8, "Right Alt" }, { 0xC7, "Home" }, { 0xC8, "Up" }, { 0xC9, "Page Up" },
        { 0xCB, "Left" }, { 0xCD, "Right" }, { 0xCF, "End" }, { 0xD0, "Down" }, { 0xD1, "Page Down" },
        { 0xD2, "Insert" }, { 0xD3, "Delete" },
    };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
        if (names[i].dik == dik)
            return names[i].name;
    return NULL;
}

static void key_name(int dik, char *out)
{
    const char *n = dik_name(dik);
    if (n) {
        lstrcpyA(out, n);
        return;
    }
    for (int vk = 0; vk < 256; vk++)
        if (vk_to_dik[vk] == dik) {
            if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
                out[0] = (char)vk;
                out[1] = 0;
                return;
            }
            if (vk >= VK_F1 && vk <= VK_F12) {
                rtl_snprintf(out, 8, "F%d", vk - VK_F1 + 1);
                return;
            }
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
                rtl_snprintf(out, 8, "Num %d", vk - VK_NUMPAD0);
                return;
            }
        }
    rtl_snprintf(out, 16, "Key %d", dik);
}

/* ------------------------------------------------------------------ objects */
typedef struct FACE {
    void **vtbl;
    void *obj;
    int ver;                    /* interface version, | UNI for the wide flavour */
} FACE;
#define UNI 0x100
#define OBJ(T, this) ((T *)((FACE *)(this))->obj)
#define FVER(this) (((FACE *)(this))->ver)

typedef struct DIOBJ {
    FACE f[6];                  /* A, W, 2A, 2W, 7A, 7W */
    LONG ref;
    DWORD version;
    BOOL initialised;
} DIOBJ;

enum { DEV_KEYBOARD = 1, DEV_MOUSE = 2, DEV_JOYSTICK = 3 };

typedef struct EVT {
    DWORD ofs, data, time, seq;
} EVT;

typedef struct DEV {
    FACE f[6];                  /* Device A/W, Device2 A/W, Device7 A/W */
    LONG ref;
    int type;
    DWORD version;
    struct DEV *next;
    /* data format: where each object lands in the application's structure */
    BOOL have_format;
    DWORD data_size;
    int key_ofs[256];           /* -1: not in the format */
    int axis_ofs[3];
    int button_ofs[8];
    DWORD fmt_flags;
    /* cooperation */
    HWND hwnd;
    DWORD coop;
    HANDLE event;
    BOOL acquired, lost, cursor_hidden;
    /* state */
    BYTE keys[256];             /* DIK down states at the last poll */
    DWORD presses[256];         /* USER's per-key press counts at the last poll */
    POINT last;
    LONG acc[3];                /* relative motion since the last GetDeviceState */
    LONG absp[3];               /* absolute axis mode positions */
    BYTE buttons[8];
    BOOL absolute;
    /* buffer */
    DWORD bufsize;
    EVT *buf;
    DWORD head, count;
    BOOL overflow;
    /* joystick: the kernel slot, its objects and where the data format puts them */
    int slot;
    struct inf_joyinfo ji;
    int jnaxes;
    int jaxis[JOY_MAX_AXES];            /* DirectInput axis instance -> kernel axis */
    const GUID *jguid[JOY_MAX_AXES];
    int jaxis_ofs[JOY_MAX_AXES];
    int jbtn_ofs[JOY_MAX_BUTTONS];
    int jpov_ofs;
    int jpov_blank[4], njpov_blank;     /* hats in the format the device lacks: read centred */
    LONG jmin[JOY_MAX_AXES], jmax[JOY_MAX_AXES];
    DWORD jdead[JOY_MAX_AXES], jsat[JOY_MAX_AXES];
    LONG jlast[JOY_MAX_AXES];
    DWORD jlast_buttons, jlast_pov;
    BOOL jconnected;
} DEV;

static CRITICAL_SECTION di_cs;
static DEV *devices;
static HANDLE poll_thread;
static DWORD seq_counter;
static LONG wheel_pending;
static HHOOK wheel_hook;
static DWORD wheel_hook_tid;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        InitializeCriticalSection(&di_cs);
        keymap_init();
    }
    return TRUE;
}

/* ------------------------------------------------------------------ joysticks */
static BOOL joy_info(int slot, struct inf_joyinfo *ji)
{
    memset(ji, 0, sizeof *ji);
    ji->size = sizeof *ji;
    u32 r = SYSCALL(SYS_JOY_INFO, (u32)slot, (u32)ji);
    return !SYSERR(r) && (ji->flags & JOYI_PRESENT);
}

static BOOL joy_state(int slot, struct inf_joystate *st)
{
    memset(st, 0, sizeof *st);
    st->size = sizeof *st;
    u32 r = SYSCALL(SYS_JOY_STATE, (u32)slot, (u32)st);
    return !SYSERR(r) && (st->flags & JOYI_CONNECTED);
}

/* instance GUID of a slot, and the product GUID DirectInput builds from USB ids */
static void joy_instance_guid(int slot, GUID *g)
{
    static const GUID base = { 0x494E4600, 0x4A4F, 0x5953, { 0x49, 0x4E, 0x46, 0x39, 0x35, 0x4A, 0x4F, 0x59 } };
    *g = base;
    g->Data1 += slot;
}

static void joy_product_guid(const struct inf_joyinfo *ji, GUID *g)
{
    static const GUID base = { 0, 0, 0, { 0, 0, 'P', 'I', 'D', 'V', 'I', 'D' } };
    *g = base;
    g->Data1 = (ji->vendor & 0xFFFF) | (ji->product << 16);
}

static int joy_slot_of(REFGUID g)
{
    if (!g)
        return -1;
    struct inf_joyinfo ji;
    for (int s = 0; s < JOY_MAX_SLOTS; s++) {
        GUID ig;
        joy_instance_guid(s, &ig);
        if (guid_eq(g, &ig))
            return joy_info(s, &ji) ? s : -1;
    }
    if (guid_eq(g, &di_GUID_Joystick))
        for (int s = 0; s < JOY_MAX_SLOTS; s++)
            if (joy_info(s, &ji))
                return s;
    return -1;
}

static const char *joy_axis_name(int k)
{
    static const char *n[JOY_MAX_AXES] = { "X Axis", "Y Axis", "Throttle", "Rudder", "U Axis", "V Axis" };
    return n[k];
}

/* the objects of the controller in slot: axes X Y Z(throttle) Rz(rudder) Rx(U) Ry(V) */
static void joy_setup(DEV *d, int slot)
{
    static const GUID *const guids[JOY_MAX_AXES] = { &di_GUID_XAxis, &di_GUID_YAxis, &di_GUID_ZAxis,
                                                     &di_GUID_RzAxis, &di_GUID_RxAxis, &di_GUID_RyAxis };
    d->slot = slot;
    joy_info(slot, &d->ji);
    d->jnaxes = 0;
    for (int k = 0; k < JOY_MAX_AXES; k++)
        if (d->ji.axes & (1u << k)) {
            d->jaxis[d->jnaxes] = k;
            d->jguid[d->jnaxes] = guids[k];
            d->jnaxes++;
        }
    for (int i = 0; i < JOY_MAX_AXES; i++) {
        d->jaxis_ofs[i] = -1;
        d->jmin[i] = 0;
        d->jmax[i] = 65535;
        d->jdead[i] = 0;
        d->jsat[i] = 10000;
    }
    for (int b = 0; b < JOY_MAX_BUTTONS; b++)
        d->jbtn_ofs[b] = -1;
    d->jpov_ofs = -1;
    d->njpov_blank = 0;
}

/* 0..65535 from the kernel -> the application's range, through dead zone and saturation */
static LONG joy_scale(DEV *d, int i, DWORD v)
{
    LONG c = (LONG)v - 32767;
    LONG mag = (c < 0 ? -c : c) * 2;            /* 0..65536 */
    LONG dz = (LONG)(d->jdead[i] * 65536 / 10000), sat = (LONG)(d->jsat[i] * 65536 / 10000);
    LONG n;
    if (mag <= dz)
        n = 0;
    else if (mag >= sat)
        n = 65536;
    else
        n = (LONG)((LONGLONG)(mag - dz) * 65536 / (sat - dz));
    if (c < 0)
        n = -n;
    return d->jmin[i] + (LONG)((LONGLONG)(n + 65536) * (d->jmax[i] - d->jmin[i]) / 131072);
}

static DWORD joy_pov(DWORD p) { return p == 0xFFFF ? 0xFFFFFFFF : p; }

/* ------------------------------------------------------------------ polling */
static void push_event(DEV *d, int ofs, DWORD data, DWORD now)
{
    if (ofs < 0 || !d->bufsize || !d->buf)
        return;
    if (d->count == d->bufsize) {
        d->overflow = TRUE;
        d->head = (d->head + 1) % d->bufsize;
        d->count--;
    }
    EVT *e = &d->buf[(d->head + d->count) % d->bufsize];
    e->ofs = ofs;
    e->data = data;
    e->time = now;
    e->seq = ++seq_counter;
    d->count++;
}

static BOOL window_in_foreground(HWND h)
{
    HWND fg = GetForegroundWindow();
    if (!h)
        return TRUE;
    HWND top = GetAncestor(h, GA_ROOT);
    return fg == h || fg == top;
}

static void release_cursor(DEV *d)
{
    if (d->cursor_hidden) {
        ShowCursor(TRUE);
        ClipCursor(NULL);
        d->cursor_hidden = FALSE;
    }
}

static void center_of(DEV *d, POINT *p)
{
    RECT r;
    if (d->hwnd && GetWindowRect(d->hwnd, &r)) {
        p->x = (r.left + r.right) / 2;
        p->y = (r.top + r.bottom) / 2;
    } else {
        p->x = GetSystemMetrics(SM_CXSCREEN) / 2;
        p->y = GetSystemMetrics(SM_CYSCREEN) / 2;
    }
}

/* one poll: turn state changes into events; returns TRUE if anything changed */
static BOOL poll_device(DEV *d)
{
    if (!d->acquired)
        return FALSE;
    if ((d->coop & DISCL_FOREGROUND) && !window_in_foreground(d->hwnd)) {
        /* focus went elsewhere: the device is lost until acquired again */
        d->acquired = FALSE;
        d->lost = TRUE;
        release_cursor(d);
        return FALSE;
    }
    DWORD now = GetTickCount();
    BOOL changed = FALSE;
    if (d->type == DEV_KEYBOARD) {
        /* DIK codes are scan codes (0x80 | code for E0 keys), which is how
         * USER keeps its scan table: right shift, keypad Enter and the rest
         * come through apart, and a press that began and ended between two
         * polls shows in the press count without touching anyone's
         * GetAsyncKeyState bits */
        BYTE cur[256];
        DWORD pr[256];
        InfGetKeyScanState(cur, pr);
        for (int k = 1; k < 256; k++)
            if (!(cur[k] & 0x80) && !d->keys[k] && pr[k] != d->presses[k]) {
                push_event(d, d->key_ofs[k], 0x80, now);
                push_event(d, d->key_ofs[k], 0x00, now);
                changed = TRUE;
            }
        memcpy(d->presses, pr, sizeof pr);
        for (int k = 0; k < 256; k++)
            if (cur[k] != d->keys[k]) {
                push_event(d, d->key_ofs[k], cur[k], now);
                changed = TRUE;
            }
        memcpy(d->keys, cur, sizeof cur);
    } else if (d->type == DEV_JOYSTICK) {
        struct inf_joystate st;
        d->jconnected = joy_state(d->slot, &st);
        if (!d->jconnected)
            return FALSE;
        for (int i = 0; i < d->jnaxes; i++) {
            LONG v = joy_scale(d, i, st.axes[d->jaxis[i]]);
            if (v != d->jlast[i]) {
                d->jlast[i] = v;
                push_event(d, d->jaxis_ofs[i], (DWORD)v, now);
                changed = TRUE;
            }
        }
        DWORD chg = st.buttons ^ d->jlast_buttons;
        for (int b = 0; b < (int)d->ji.nbuttons && chg; b++)
            if (chg & (1u << b)) {
                push_event(d, d->jbtn_ofs[b], (st.buttons >> b) & 1 ? 0x80 : 0, now);
                changed = TRUE;
            }
        d->jlast_buttons = st.buttons;
        if ((d->ji.flags & JOYI_POV) && st.pov != d->jlast_pov) {
            d->jlast_pov = st.pov;
            push_event(d, d->jpov_ofs, joy_pov(st.pov), now);
            changed = TRUE;
        }
    } else {
        POINT p;
        GetCursorPos(&p);
        LONG dx = p.x - d->last.x, dy = p.y - d->last.y;
        LONG dz = InterlockedExchange(&wheel_pending, 0);
        d->last = p;
        if ((d->coop & DISCL_EXCLUSIVE) && (d->coop & DISCL_FOREGROUND)) {
            /* keep the (hidden) cursor away from the screen edges */
            POINT c;
            center_of(d, &c);
            if (p.x != c.x || p.y != c.y) {
                SetCursorPos(c.x, c.y);
                d->last = c;
            }
        }
        LONG dv[3] = { dx, dy, dz };
        for (int a = 0; a < 3; a++) {
            if (!dv[a])
                continue;
            d->acc[a] += dv[a];
            d->absp[a] += dv[a];
            push_event(d, d->axis_ofs[a], d->absolute ? (DWORD)d->absp[a] : (DWORD)dv[a], now);
            changed = TRUE;
        }
        static const int vks[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
        for (int b = 0; b < 3; b++) {
            BYTE v = (GetAsyncKeyState(vks[b]) & 0x8000) ? 0x80 : 0;
            if (v != d->buttons[b]) {
                d->buttons[b] = v;
                push_event(d, d->button_ofs[b], v, now);
                changed = TRUE;
            }
        }
    }
    return changed;
}

static DWORD WINAPI poll_main(LPVOID p)
{
    for (;;) {
        Sleep(4);
        HANDLE sig[16];
        int ns = 0;
        EnterCriticalSection(&di_cs);
        for (DEV *d = devices; d; d = d->next)
            if (d->acquired && poll_device(d) && d->event && ns < 16)
                sig[ns++] = d->event;
        LeaveCriticalSection(&di_cs);
        for (int i = 0; i < ns; i++)
            SetEvent(sig[i]);
    }
    return 0;
}

/* the wheel only arrives as a message: watch the cooperative window's thread */
static LRESULT CALLBACK wheel_proc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && lp) {
        const MSG *m = (const MSG *)lp;
        if (m->message == WM_MOUSEWHEEL)
            InterlockedExchangeAdd(&wheel_pending, (SHORT)HIWORD(m->wParam));
    }
    return CallNextHookEx(wheel_hook, code, wp, lp);
}

static void watch_wheel(HWND h)
{
    DWORD pid = 0, tid = h ? GetWindowThreadProcessId(h, &pid) : 0;
    if (!tid || pid != GetCurrentProcessId() || tid == wheel_hook_tid)
        return;
    if (wheel_hook)
        UnhookWindowsHookEx(wheel_hook);
    wheel_hook = SetWindowsHookExA(WH_GETMESSAGE, wheel_proc, NULL, tid);
    wheel_hook_tid = wheel_hook ? tid : 0;
}

/* ------------------------------------------------------------------ device objects */
static void *dev_face(DEV *d, int ver)
{
    int idx = (ver & 0xFF) >= 7 ? 4 : (ver & 0xFF) >= 2 ? 2 : 0;
    return &d->f[idx + ((ver & UNI) ? 1 : 0)];
}

static HRESULT WINAPI d_QueryInterface(void *this, REFIID iid, void **out)
{
    DEV *d = OBJ(DEV, this);
    if (!out)
        return E_POINTER;
    int v = -1;
    if (guid_eq(iid, &di_IID_IUnknown))
        v = FVER(this);
    else if (guid_eq(iid, &di_IID_IDirectInputDeviceA))
        v = 1;
    else if (guid_eq(iid, &di_IID_IDirectInputDeviceW))
        v = 1 | UNI;
    else if (guid_eq(iid, &di_IID_IDirectInputDevice2A))
        v = 2;
    else if (guid_eq(iid, &di_IID_IDirectInputDevice2W))
        v = 2 | UNI;
    else if (guid_eq(iid, &di_IID_IDirectInputDevice7A))
        v = 7;
    else if (guid_eq(iid, &di_IID_IDirectInputDevice7W))
        v = 7 | UNI;
    if (v < 0) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&d->ref);
    *out = dev_face(d, v);
    return S_OK;
}

static ULONG WINAPI d_AddRef(void *this) { return InterlockedIncrement(&OBJ(DEV, this)->ref); }

static ULONG WINAPI d_Release(void *this)
{
    DEV *d = OBJ(DEV, this);
    LONG r = InterlockedDecrement(&d->ref);
    if (r > 0)
        return r;
    EnterCriticalSection(&di_cs);
    for (DEV **pp = &devices; *pp; pp = &(*pp)->next)
        if (*pp == d) {
            *pp = d->next;
            break;
        }
    release_cursor(d);
    LeaveCriticalSection(&di_cs);
    if (d->buf)
        HeapFree(GetProcessHeap(), 0, d->buf);
    HeapFree(GetProcessHeap(), 0, d);
    return 0;
}

static HRESULT WINAPI d_GetCapabilities(void *this, DIDEVCAPS *caps)
{
    DEV *d = OBJ(DEV, this);
    if (!caps || (caps->dwSize != sizeof(DIDEVCAPS) && caps->dwSize != sizeof(DIDEVCAPS_DX3)))
        return DIERR_INVALIDPARAM;
    DWORD size = caps->dwSize;
    memset(caps, 0, size);
    caps->dwSize = size;
    caps->dwFlags = DIDC_ATTACHED;
    if (d->type == DEV_KEYBOARD) {
        caps->dwDevType = DIDEVTYPE_KEYBOARD | (DIDEVTYPEKEYBOARD_PCENH << 8);
        int n = 0;
        for (int k = 0; k < 256; k++)
            for (int vk = 0; vk < 256; vk++)
                if (vk_to_dik[vk] == k && k) {
                    n++;
                    break;
                }
        caps->dwButtons = n;
    } else if (d->type == DEV_JOYSTICK) {
        struct inf_joystate st;
        caps->dwFlags = (joy_state(d->slot, &st) ? DIDC_ATTACHED : 0) | DIDC_POLLEDDEVICE | DIDC_POLLEDDATAFORMAT;
        caps->dwDevType = DIDEVTYPE_JOYSTICK | (DIDEVTYPEJOYSTICK_TRADITIONAL << 8);
        caps->dwAxes = d->jnaxes;
        caps->dwButtons = d->ji.nbuttons;
        caps->dwPOVs = (d->ji.flags & JOYI_POV) ? 1 : 0;
    } else {
        caps->dwDevType = DIDEVTYPE_MOUSE | (DIDEVTYPEMOUSE_TRADITIONAL << 8);
        caps->dwAxes = 3;
        caps->dwButtons = 3;
    }
    return DI_OK;
}

/* the device's objects, in instance order */
typedef struct {
    const GUID *guid;
    DWORD type;                 /* DIDFT_* with the instance */
    char name[32];
    int ofs;                    /* offset in the current data format, -1 if none */
} OBJINFO;

static int list_objects(DEV *d, OBJINFO *out)
{
    int n = 0;
    if (d->type == DEV_JOYSTICK) {
        for (int i = 0; i < d->jnaxes; i++, n++) {
            out[n].guid = d->jguid[i];
            out[n].type = DIDFT_ABSAXIS | DIDFT_MAKEINSTANCE(i);
            lstrcpyA(out[n].name, joy_axis_name(d->jaxis[i]));
            static const int dijofs[JOY_MAX_AXES] = { 0, 4, 8, 20, 12, 16 };  /* where DIJOYSTATE has it */
            out[n].ofs = d->have_format ? d->jaxis_ofs[i] : dijofs[d->jaxis[i]];
        }
        for (int b = 0; b < (int)d->ji.nbuttons; b++, n++) {
            out[n].guid = &di_GUID_Button;
            out[n].type = DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(b);
            rtl_snprintf(out[n].name, sizeof out[n].name, "Button %d", b + 1);
            out[n].ofs = d->have_format ? d->jbtn_ofs[b] : 48 + b;
        }
        if (d->ji.flags & JOYI_POV) {
            out[n].guid = &di_GUID_POV;
            out[n].type = DIDFT_POV | DIDFT_MAKEINSTANCE(0);
            lstrcpyA(out[n].name, "Hat Switch");
            out[n].ofs = d->have_format ? d->jpov_ofs : 32;
            n++;
        }
        return n;
    }
    if (d->type == DEV_MOUSE) {
        static const char *an[3] = { "X-axis", "Y-axis", "Wheel" };
        const GUID *ag[3] = { &di_GUID_XAxis, &di_GUID_YAxis, &di_GUID_ZAxis };
        for (int a = 0; a < 3; a++, n++) {
            out[n].guid = ag[a];
            out[n].type = DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(a);
            lstrcpyA(out[n].name, an[a]);
            out[n].ofs = d->have_format ? d->axis_ofs[a] : a * 4;
        }
        static const char *bn[3] = { "Button 0", "Button 1", "Button 2" };
        for (int b = 0; b < 3; b++, n++) {
            out[n].guid = &di_GUID_Button;
            out[n].type = DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(b);
            lstrcpyA(out[n].name, bn[b]);
            out[n].ofs = d->have_format ? d->button_ofs[b] : 12 + b;
        }
        return n;
    }
    for (int k = 1; k < 256; k++) {
        BOOL mapped = FALSE;
        for (int vk = 0; vk < 256 && !mapped; vk++)
            mapped = vk_to_dik[vk] == k;
        if (!mapped)
            continue;
        out[n].guid = &di_GUID_Key;
        out[n].type = DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(k);
        key_name(k, out[n].name);
        out[n].ofs = d->have_format ? d->key_ofs[k] : k;
        n++;
    }
    return n;
}

static void fill_objinst(void *out, DWORD size, BOOL wide, const OBJINFO *o)
{
    /* DIDEVICEOBJECTINSTANCE: dwSize, guidType, dwOfs, dwType, dwFlags, name[260], (DX5 fields) */
    memset(out, 0, size);
    *(DWORD *)out = size;
    BYTE *p = out;
    memcpy(p + 4, o->guid, sizeof(GUID));
    *(DWORD *)(p + 20) = o->ofs < 0 ? 0 : o->ofs;
    *(DWORD *)(p + 24) = o->type;
    *(DWORD *)(p + 28) = 0;
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, o->name, -1, (WCHAR *)(p + 32), 260);
    else
        lstrcpynA((char *)(p + 32), o->name, 260);
}

static BOOL objinst_size_ok(DWORD size, BOOL wide)
{
    return wide ? (size == sizeof(DIDEVICEOBJECTINSTANCEW) || size == sizeof(DIDEVICEOBJECTINSTANCE_DX3W))
                : (size == sizeof(DIDEVICEOBJECTINSTANCEA) || size == sizeof(DIDEVICEOBJECTINSTANCE_DX3A));
}

typedef BOOL(CALLBACK *ENUMOBJCB)(const void *inst, void *ref);

static HRESULT WINAPI d_EnumObjects(void *this, ENUMOBJCB cb, void *ref, DWORD flags)
{
    DEV *d = OBJ(DEV, this);
    if (!cb)
        return DIERR_INVALIDPARAM;
    BOOL wide = (FVER(this) & UNI) != 0;
    DWORD size = (FVER(this) & 0xFF) >= 5 || d->version >= 0x500
                     ? (wide ? sizeof(DIDEVICEOBJECTINSTANCEW) : sizeof(DIDEVICEOBJECTINSTANCEA))
                     : (wide ? sizeof(DIDEVICEOBJECTINSTANCE_DX3W) : sizeof(DIDEVICEOBJECTINSTANCE_DX3A));
    static OBJINFO objs[260];
    EnterCriticalSection(&di_cs);
    int n = list_objects(d, objs);
    LeaveCriticalSection(&di_cs);
    DWORD want = flags & 0xFF;
    union {
        DIDEVICEOBJECTINSTANCEA a;
        DIDEVICEOBJECTINSTANCEW w;
    } inst;
    for (int i = 0; i < n; i++) {
        if (want && !(objs[i].type & want & (DIDFT_AXIS | DIDFT_BUTTON | DIDFT_POV)))
            continue;
        fill_objinst(&inst, size, wide, &objs[i]);
        if (cb(&inst, ref) == DIENUM_STOP)
            break;
    }
    return DI_OK;
}

static HRESULT WINAPI d_GetObjectInfo(void *this, void *out, DWORD obj, DWORD how)
{
    DEV *d = OBJ(DEV, this);
    BOOL wide = (FVER(this) & UNI) != 0;
    if (!out || !objinst_size_ok(*(DWORD *)out, wide))
        return DIERR_INVALIDPARAM;
    static OBJINFO objs[260];
    EnterCriticalSection(&di_cs);
    int n = list_objects(d, objs);
    LeaveCriticalSection(&di_cs);
    for (int i = 0; i < n; i++) {
        BOOL match = how == DIPH_BYOFFSET ? objs[i].ofs == (int)obj
                                          : how == DIPH_BYID ? (objs[i].type & 0x00FFFFFF) == (obj & 0x00FFFFFF) : FALSE;
        if (match) {
            fill_objinst(out, *(DWORD *)out, wide, &objs[i]);
            return DI_OK;
        }
    }
    return DIERR_OBJECTNOTFOUND;
}

/* joystick properties: the axis a header names (-1: the whole device, -2: no such axis) */
static int joy_prop_axis(DEV *d, const DIPROPHEADER *h)
{
    if (h->dwHow == DIPH_DEVICE)
        return -1;
    for (int i = 0; i < d->jnaxes; i++) {
        if (h->dwHow == DIPH_BYOFFSET && d->have_format && d->jaxis_ofs[i] == (int)h->dwObj)
            return i;
        if (h->dwHow == DIPH_BYID && (h->dwObj & DIDFT_AXIS) && DIDFT_GETINSTANCE(h->dwObj) == (DWORD)i)
            return i;
    }
    return -2;
}

static HRESULT joy_get_property(DEV *d, ULONG_PTR id, DIPROPHEADER *h)
{
    int a = joy_prop_axis(d, h);
    switch (id) {
    case 2:     /* DIPROP_AXISMODE */
        if (h->dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = DIPROPAXISMODE_ABS;
        return DI_OK;
    case 3:     /* DIPROP_GRANULARITY */
        if (h->dwSize < sizeof(DIPROPDWORD) || a < 0)
            return a == -2 ? DIERR_OBJECTNOTFOUND : DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = 1;
        return DI_OK;
    case 4:     /* DIPROP_RANGE */
        if (h->dwSize < sizeof(DIPROPRANGE) || a < 0)
            return a == -2 ? DIERR_OBJECTNOTFOUND : DIERR_INVALIDPARAM;
        ((DIPROPRANGE *)h)->lMin = d->jmin[a];
        ((DIPROPRANGE *)h)->lMax = d->jmax[a];
        return DI_OK;
    case 5:     /* DIPROP_DEADZONE */
    case 6:     /* DIPROP_SATURATION */
        if (h->dwSize < sizeof(DIPROPDWORD) || a < 0)
            return a == -2 ? DIERR_OBJECTNOTFOUND : DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = id == 5 ? d->jdead[a] : d->jsat[a];
        return DI_OK;
    case 10:    /* DIPROP_CALIBRATIONMODE */
        if (h->dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = DIPROPCALIBRATIONMODE_COOKED;
        return DI_OK;
    case 13:    /* DIPROP_INSTANCENAME */
    case 14:    /* DIPROP_PRODUCTNAME */
        if (h->dwSize < sizeof(DIPROPSTRING))
            return DIERR_INVALIDPARAM;
        MultiByteToWideChar(CP_ACP, 0, d->ji.name, -1, ((DIPROPSTRING *)h)->wsz, MAX_PATH);
        return DI_OK;
    case 15:    /* DIPROP_JOYSTICKID */
        if (h->dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = d->slot;
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT joy_set_property(DEV *d, ULONG_PTR id, const DIPROPHEADER *h)
{
    int a = joy_prop_axis(d, h);
    if (a == -2)
        return DIERR_OBJECTNOTFOUND;
    int from = a < 0 ? 0 : a, to = a < 0 ? d->jnaxes : a + 1;
    switch (id) {
    case 2:     /* DIPROP_AXISMODE: joysticks are absolute */
        if (h->dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM;
        return ((const DIPROPDWORD *)h)->dwData == DIPROPAXISMODE_ABS ? DI_OK : DIERR_UNSUPPORTED;
    case 4: {   /* DIPROP_RANGE */
        const DIPROPRANGE *r = (const DIPROPRANGE *)h;
        if (h->dwSize < sizeof(DIPROPRANGE) || r->lMin >= r->lMax)
            return DIERR_INVALIDPARAM;
        EnterCriticalSection(&di_cs);
        for (int i = from; i < to; i++) {
            d->jmin[i] = r->lMin;
            d->jmax[i] = r->lMax;
        }
        LeaveCriticalSection(&di_cs);
        return DI_OK;
    }
    case 5:     /* DIPROP_DEADZONE */
    case 6: {   /* DIPROP_SATURATION */
        DWORD v = h->dwSize >= sizeof(DIPROPDWORD) ? ((const DIPROPDWORD *)h)->dwData : 0xFFFFFFFF;
        if (v > 10000)
            return DIERR_INVALIDPARAM;
        EnterCriticalSection(&di_cs);
        for (int i = from; i < to; i++) {
            if (id == 5)
                d->jdead[i] = v;
            else
                d->jsat[i] = v;
        }
        LeaveCriticalSection(&di_cs);
        return DI_OK;
    }
    case 9:     /* DIPROP_AUTOCENTER, DIPROP_CALIBRATIONMODE: nothing to change */
    case 10:
        return DI_PROPNOEFFECT;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT WINAPI d_GetProperty(void *this, REFGUID prop, DIPROPHEADER *h)
{
    DEV *d = OBJ(DEV, this);
    if (!h || h->dwHeaderSize != sizeof(DIPROPHEADER))
        return DIERR_INVALIDPARAM;
    ULONG_PTR id = (ULONG_PTR)prop;
    if (id > 0xFFFF)
        return DIERR_UNSUPPORTED;
    if (d->type == DEV_JOYSTICK && id != 1)
        return joy_get_property(d, id, h);
    switch (id) {
    case 1:     /* DIPROP_BUFFERSIZE */
        if (h->dwSize < sizeof(DIPROPDWORD))
            return DIERR_INVALIDPARAM;
        ((DIPROPDWORD *)h)->dwData = d->bufsize;
        return DI_OK;
    case 2:     /* DIPROP_AXISMODE */
        if (h->dwSize < sizeof(DIPROPDWORD) || d->type != DEV_MOUSE)
            return DIERR_UNSUPPORTED;
        ((DIPROPDWORD *)h)->dwData = d->absolute ? DIPROPAXISMODE_ABS : DIPROPAXISMODE_REL;
        return DI_OK;
    case 3:     /* DIPROP_GRANULARITY */
        if (h->dwSize < sizeof(DIPROPDWORD) || d->type != DEV_MOUSE)
            return DIERR_UNSUPPORTED;
        ((DIPROPDWORD *)h)->dwData = (h->dwHow == DIPH_BYOFFSET && h->dwObj == (DWORD)d->axis_ofs[2]) ? WHEEL_DELTA : 1;
        return DI_OK;
    case 4:     /* DIPROP_RANGE */
        if (h->dwSize < sizeof(DIPROPRANGE) || d->type != DEV_MOUSE)
            return DIERR_UNSUPPORTED;
        ((DIPROPRANGE *)h)->lMin = DIPROPRANGE_NOMIN;
        ((DIPROPRANGE *)h)->lMax = DIPROPRANGE_NOMAX;
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT WINAPI d_SetProperty(void *this, REFGUID prop, const DIPROPHEADER *h)
{
    DEV *d = OBJ(DEV, this);
    if (!h || h->dwHeaderSize != sizeof(DIPROPHEADER))
        return DIERR_INVALIDPARAM;
    ULONG_PTR id = (ULONG_PTR)prop;
    if (id > 0xFFFF)
        return DIERR_UNSUPPORTED;
    if (d->type == DEV_JOYSTICK && id != 1)
        return joy_set_property(d, id, h);
    switch (id) {
    case 1: {   /* DIPROP_BUFFERSIZE */
        if (h->dwSize < sizeof(DIPROPDWORD) || h->dwHow != DIPH_DEVICE)
            return DIERR_INVALIDPARAM;
        if (d->acquired)
            return DIERR_ACQUIRED;
        DWORD n = ((const DIPROPDWORD *)h)->dwData;
        if (n > 4096)
            n = 4096;
        EnterCriticalSection(&di_cs);
        if (d->buf)
            HeapFree(GetProcessHeap(), 0, d->buf);
        d->buf = n ? HeapAlloc(GetProcessHeap(), 0, n * sizeof(EVT)) : NULL;
        d->bufsize = d->buf ? n : 0;
        d->head = d->count = 0;
        d->overflow = FALSE;
        LeaveCriticalSection(&di_cs);
        return DI_OK;
    }
    case 2:     /* DIPROP_AXISMODE */
        if (h->dwSize < sizeof(DIPROPDWORD) || d->type != DEV_MOUSE)
            return DIERR_UNSUPPORTED;
        if (d->acquired)
            return DIERR_ACQUIRED;
        d->absolute = ((const DIPROPDWORD *)h)->dwData == DIPROPAXISMODE_ABS;
        return DI_OK;
    case 5:     /* DIPROP_DEADZONE, DIPROP_SATURATION, DIPROP_RANGE: accepted, no effect on mice and keys */
    case 6:
    case 4:
        return DI_PROPNOEFFECT;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT WINAPI d_Acquire(void *this)
{
    DEV *d = OBJ(DEV, this);
    if (!d->have_format)
        return DIERR_INVALIDPARAM;
    EnterCriticalSection(&di_cs);
    if (d->acquired) {
        LeaveCriticalSection(&di_cs);
        return DI_NOEFFECT;
    }
    if ((d->coop & DISCL_FOREGROUND) && !window_in_foreground(d->hwnd)) {
        LeaveCriticalSection(&di_cs);
        return DIERR_OTHERAPPHASPRIO;
    }
    d->acquired = TRUE;
    d->lost = FALSE;
    /* keys held while acquiring are part of the state, not events */
    memset(d->keys, 0, sizeof d->keys);
    if (d->type == DEV_KEYBOARD) {
        InfGetKeyScanState(d->keys, d->presses);
    } else if (d->type == DEV_JOYSTICK) {
        /* the position at Acquire is state, not an event */
        struct inf_joystate st;
        d->jconnected = joy_state(d->slot, &st);
        for (int i = 0; i < d->jnaxes; i++)
            d->jlast[i] = joy_scale(d, i, d->jconnected ? st.axes[d->jaxis[i]] : 32767);
        d->jlast_buttons = d->jconnected ? st.buttons : 0;
        d->jlast_pov = d->jconnected ? st.pov : 0xFFFF;
    } else {
        GetCursorPos(&d->last);
        memset(d->acc, 0, sizeof d->acc);
        static const int vks[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
        for (int b = 0; b < 3; b++)
            d->buttons[b] = (GetAsyncKeyState(vks[b]) & 0x8000) ? 0x80 : 0;
        if ((d->coop & DISCL_EXCLUSIVE) && (d->coop & DISCL_FOREGROUND) && !d->cursor_hidden) {
            /* an exclusive mouse belongs to the application: no system cursor */
            ShowCursor(FALSE);
            d->cursor_hidden = TRUE;
            POINT c;
            center_of(d, &c);
            SetCursorPos(c.x, c.y);
            d->last = c;
        }
    }
    if (!poll_thread)
        poll_thread = CreateThread(NULL, 0, poll_main, NULL, 0, NULL);
    LeaveCriticalSection(&di_cs);
    return DI_OK;
}

static HRESULT WINAPI d_Unacquire(void *this)
{
    DEV *d = OBJ(DEV, this);
    EnterCriticalSection(&di_cs);
    BOOL was = d->acquired;
    d->acquired = FALSE;
    release_cursor(d);
    LeaveCriticalSection(&di_cs);
    return was ? DI_OK : DI_NOEFFECT;
}

static HRESULT not_acquired(DEV *d) { return d->lost ? DIERR_INPUTLOST : DIERR_NOTACQUIRED; }

static HRESULT WINAPI d_GetDeviceState(void *this, DWORD size, void *data)
{
    DEV *d = OBJ(DEV, this);
    if (!data)
        return DIERR_INVALIDPARAM;
    EnterCriticalSection(&di_cs);
    poll_device(d);
    if (!d->acquired) {
        HRESULT hr = not_acquired(d);
        LeaveCriticalSection(&di_cs);
        return hr;
    }
    if (size != d->data_size) {
        LeaveCriticalSection(&di_cs);
        return DIERR_INVALIDPARAM;
    }
    BYTE *out = data;
    memset(out, 0, size);
    if (d->type == DEV_JOYSTICK) {
        struct inf_joystate st;
        if (!joy_state(d->slot, &st)) {
            LeaveCriticalSection(&di_cs);
            return DIERR_INPUTLOST;
        }
        for (int i = 0; i < d->jnaxes; i++)
            if (d->jaxis_ofs[i] >= 0) {
                LONG v = joy_scale(d, i, st.axes[d->jaxis[i]]);
                memcpy(out + d->jaxis_ofs[i], &v, 4);
            }
        for (int b = 0; b < (int)d->ji.nbuttons; b++)
            if (d->jbtn_ofs[b] >= 0)
                out[d->jbtn_ofs[b]] = (st.buttons >> b) & 1 ? 0x80 : 0;
        DWORD centred = 0xFFFFFFFF, pov = joy_pov(st.pov);
        if (d->jpov_ofs >= 0)
            memcpy(out + d->jpov_ofs, &pov, 4);
        for (int k = 0; k < d->njpov_blank; k++)
            memcpy(out + d->jpov_blank[k], &centred, 4);
    } else if (d->type == DEV_KEYBOARD) {
        for (int k = 0; k < 256; k++)
            if (d->key_ofs[k] >= 0 && (DWORD)d->key_ofs[k] < size)
                out[d->key_ofs[k]] = d->keys[k];
    } else {
        for (int a = 0; a < 3; a++)
            if (d->axis_ofs[a] >= 0 && (DWORD)d->axis_ofs[a] + 4 <= size) {
                LONG v = d->absolute ? d->absp[a] : d->acc[a];
                memcpy(out + d->axis_ofs[a], &v, 4);
            }
        memset(d->acc, 0, sizeof d->acc);
        for (int b = 0; b < 8; b++)
            if (d->button_ofs[b] >= 0 && (DWORD)d->button_ofs[b] < size)
                out[d->button_ofs[b]] = d->buttons[b];
    }
    LeaveCriticalSection(&di_cs);
    return DI_OK;
}

static HRESULT WINAPI d_GetDeviceData(void *this, DWORD objsize, DIDEVICEOBJECTDATA *out, DWORD *inout, DWORD flags)
{
    DEV *d = OBJ(DEV, this);
    if (!inout)
        return DIERR_INVALIDPARAM;
    if (out && objsize != sizeof(DIDEVICEOBJECTDATA_DX3) && objsize != sizeof(DIDEVICEOBJECTDATA))
        return DIERR_INVALIDPARAM;
    EnterCriticalSection(&di_cs);
    poll_device(d);
    if (!d->acquired) {
        HRESULT hr = not_acquired(d);
        LeaveCriticalSection(&di_cs);
        *inout = 0;
        return hr;
    }
    if (!d->bufsize) {
        LeaveCriticalSection(&di_cs);
        return DIERR_NOTBUFFERED;
    }
    DWORD want = *inout, n = 0;
    BOOL peek = (flags & DIGDD_PEEK) != 0;
    DWORD head = d->head, count = d->count;
    while (n < want && count) {
        EVT *e = &d->buf[head];
        if (out) {
            DIDEVICEOBJECTDATA *o = (DIDEVICEOBJECTDATA *)((BYTE *)out + n * objsize);
            memset(o, 0, objsize);
            o->dwOfs = e->ofs;
            o->dwData = e->data;
            o->dwTimeStamp = e->time;
            o->dwSequence = e->seq;
        }
        head = (head + 1) % d->bufsize;
        count--;
        n++;
    }
    if (!peek) {
        d->head = head;
        d->count = count;
    }
    HRESULT hr = d->overflow ? DI_BUFFEROVERFLOW : DI_OK;
    if (!peek)
        d->overflow = FALSE;
    LeaveCriticalSection(&di_cs);
    *inout = n;
    return hr;
}

static const GUID *axis_guids[3] = { &di_GUID_XAxis, &di_GUID_YAxis, &di_GUID_ZAxis };

static BOOL is_axis_guid(const GUID *g)
{
    return guid_eq(g, &di_GUID_XAxis) || guid_eq(g, &di_GUID_YAxis) || guid_eq(g, &di_GUID_ZAxis) ||
           guid_eq(g, &di_GUID_RxAxis) || guid_eq(g, &di_GUID_RyAxis) || guid_eq(g, &di_GUID_RzAxis) ||
           guid_eq(g, &di_GUID_Slider);
}

/* place each of the application's objects on one of the controller's */
static void joy_set_format(DEV *d, const DIDATAFORMAT *f)
{
    for (int i = 0; i < JOY_MAX_AXES; i++)
        d->jaxis_ofs[i] = -1;
    for (int b = 0; b < JOY_MAX_BUTTONS; b++)
        d->jbtn_ofs[b] = -1;
    d->jpov_ofs = -1;
    d->njpov_blank = 0;
    int next_button = 0;
    for (DWORD i = 0; i < f->dwNumObjs; i++) {
        const DIOBJECTDATAFORMAT *o = &f->rgodf[i];
        DWORD type = o->dwType;
        DWORD inst = DIDFT_GETINSTANCE(type);
        BOOL any = (type & DIDFT_ANYINSTANCE) == DIDFT_ANYINSTANCE;
        DWORD aspect = o->dwFlags & DIDOI_ASPECTMASK;
        if (aspect && aspect != DIDOI_ASPECTPOSITION)
            continue;                   /* velocity, acceleration, force: not measured, read 0 */
        BOOL axis = o->pguid ? is_axis_guid(o->pguid) : (type & DIDFT_AXIS) != 0;
        BOOL pov = o->pguid ? guid_eq(o->pguid, &di_GUID_POV) : (type & DIDFT_POV) != 0;
        BOOL button = o->pguid ? guid_eq(o->pguid, &di_GUID_Button) : (type & DIDFT_BUTTON) != 0;
        if (axis) {
            if (o->dwOfs + 4 > f->dwDataSize)
                continue;
            for (int a = 0; a < d->jnaxes; a++) {
                if (d->jaxis_ofs[a] >= 0 || (!any && inst != (DWORD)a))
                    continue;
                if (o->pguid && !guid_eq(o->pguid, d->jguid[a]))
                    continue;
                d->jaxis_ofs[a] = o->dwOfs;
                break;
            }
        } else if (pov) {
            if (o->dwOfs + 4 > f->dwDataSize)
                continue;
            if ((d->ji.flags & JOYI_POV) && d->jpov_ofs < 0 && (any || inst == 0))
                d->jpov_ofs = o->dwOfs;
            else if (d->njpov_blank < 4)
                d->jpov_blank[d->njpov_blank++] = o->dwOfs;
        } else if (button) {
            int b = any ? next_button : (int)inst;
            if (b < (int)d->ji.nbuttons && d->jbtn_ofs[b] < 0 && o->dwOfs < f->dwDataSize)
                d->jbtn_ofs[b] = o->dwOfs;
            if (b >= next_button)
                next_button = b + 1;
        }
    }
}

static HRESULT WINAPI d_SetDataFormat(void *this, const DIDATAFORMAT *f)
{
    DEV *d = OBJ(DEV, this);
    if (!f || f->dwSize != sizeof(DIDATAFORMAT) || f->dwObjSize != sizeof(DIOBJECTDATAFORMAT) ||
        (f->dwNumObjs && !f->rgodf) || f->dwDataSize > 65536)
        return DIERR_INVALIDPARAM;
    if (d->acquired)
        return DIERR_ACQUIRED;
    EnterCriticalSection(&di_cs);
    for (int i = 0; i < 256; i++)
        d->key_ofs[i] = -1;
    for (int i = 0; i < 3; i++)
        d->axis_ofs[i] = -1;
    for (int i = 0; i < 8; i++)
        d->button_ofs[i] = -1;
    int next_axis = 0, next_button = 0, next_key = 1;
    DWORD nobj = f->dwNumObjs;
    if (d->type == DEV_JOYSTICK) {
        joy_set_format(d, f);
        nobj = 0;                       /* the loop below is for keyboards and mice */
    }
    for (DWORD i = 0; i < nobj; i++) {
        const DIOBJECTDATAFORMAT *o = &f->rgodf[i];
        DWORD type = o->dwType;
        DWORD inst = DIDFT_GETINSTANCE(type);
        BOOL any = (type & DIDFT_ANYINSTANCE) == DIDFT_ANYINSTANCE;
        if (d->type == DEV_KEYBOARD) {
            if (o->pguid && !guid_eq(o->pguid, &di_GUID_Key))
                continue;
            if (!(type & DIDFT_BUTTON) && (type & 0xFF))
                continue;
            int k = any ? next_key++ : (int)inst;
            if (k > 0 && k < 256 && o->dwOfs < f->dwDataSize)
                d->key_ofs[k] = o->dwOfs;
            continue;
        }
        /* mouse */
        int axis = -1;
        if (o->pguid) {
            for (int a = 0; a < 3; a++)
                if (guid_eq(o->pguid, axis_guids[a]))
                    axis = a;
            if (axis < 0 && !guid_eq(o->pguid, &di_GUID_Button))
                continue;
            if (axis >= 0 && !any && inst != (DWORD)axis)
                continue;
        } else if (type & DIDFT_AXIS) {
            axis = any ? next_axis : (int)inst;
        }
        if (axis >= 0) {
            if (axis < 3 && d->axis_ofs[axis] < 0 && o->dwOfs + 4 <= f->dwDataSize)
                d->axis_ofs[axis] = o->dwOfs;
            if (axis >= next_axis)
                next_axis = axis + 1;
            continue;
        }
        if ((type & DIDFT_BUTTON) || (o->pguid && guid_eq(o->pguid, &di_GUID_Button))) {
            int b = any ? next_button : (int)inst;
            if (b < 8 && d->button_ofs[b] < 0 && o->dwOfs < f->dwDataSize)
                d->button_ofs[b] = o->dwOfs;
            if (b >= next_button)
                next_button = b + 1;
        }
    }
    d->data_size = f->dwDataSize;
    d->fmt_flags = f->dwFlags;
    d->absolute = (f->dwFlags & DIDF_ABSAXIS) != 0;
    d->have_format = TRUE;
    LeaveCriticalSection(&di_cs);
    return DI_OK;
}

static HRESULT WINAPI d_SetEventNotification(void *this, HANDLE ev)
{
    DEV *d = OBJ(DEV, this);
    if (d->acquired)
        return DIERR_ACQUIRED;
    d->event = ev;
    return DI_OK;
}

static HRESULT WINAPI d_SetCooperativeLevel(void *this, HWND h, DWORD flags)
{
    DEV *d = OBJ(DEV, this);
    BOOL excl = (flags & DISCL_EXCLUSIVE) != 0, nonexcl = (flags & DISCL_NONEXCLUSIVE) != 0;
    BOOL fg = (flags & DISCL_FOREGROUND) != 0, bg = (flags & DISCL_BACKGROUND) != 0;
    if (excl == nonexcl || fg == bg)
        return DIERR_INVALIDPARAM;
    if (h && !IsWindow(h))
        return DIERR_INVALIDPARAM;
    if ((fg || excl) && !h)
        return DIERR_INVALIDPARAM;
    if (d->type == DEV_KEYBOARD && excl && bg)
        return DIERR_UNSUPPORTED;
    if (d->acquired)
        return DIERR_ACQUIRED;
    d->hwnd = h;
    d->coop = flags;
    if (d->type == DEV_MOUSE && h) {
        EnterCriticalSection(&di_cs);
        watch_wheel(h);
        LeaveCriticalSection(&di_cs);
    }
    di_log("%s SetCooperativeLevel hwnd=%p flags=%x",
           d->type == DEV_KEYBOARD ? "keyboard" : d->type == DEV_MOUSE ? "mouse" : "joystick", h, (unsigned)flags);
    return DI_OK;
}

static void fill_devinst(DEV *d, int type, void *out, DWORD size, BOOL wide, int slot)
{
    /* DIDEVICEINSTANCE: dwSize, guidInstance, guidProduct, dwDevType, tszInstanceName, tszProductName, (DX5) */
    memset(out, 0, size);
    BYTE *p = out;
    *(DWORD *)p = size;
    if (type == DEV_JOYSTICK) {
        struct inf_joyinfo ji;
        joy_info(slot, &ji);
        GUID g;
        joy_instance_guid(slot, &g);
        memcpy(p + 4, &g, sizeof g);
        joy_product_guid(&ji, &g);
        memcpy(p + 20, &g, sizeof g);
        *(DWORD *)(p + 36) = DIDEVTYPE_JOYSTICK | (DIDEVTYPEJOYSTICK_TRADITIONAL << 8);
        char inst[80];
        rtl_snprintf(inst, sizeof inst, "%s", ji.name);
        int names = wide ? 520 : 260;
        if (wide) {
            MultiByteToWideChar(CP_ACP, 0, inst, -1, (WCHAR *)(p + 40), 260);
            MultiByteToWideChar(CP_ACP, 0, ji.name, -1, (WCHAR *)(p + 40 + 520), 260);
        } else {
            lstrcpynA((char *)(p + 40), inst, 260);
            lstrcpynA((char *)(p + 40 + 260), ji.name, 260);
        }
        /* DirectX 5: guidFFDriver, then the HID usage (generic desktop, joystick) */
        if (size >= (DWORD)(40 + 2 * names + 16 + 4)) {
            *(WORD *)(p + 40 + 2 * names + 16) = 1;
            *(WORD *)(p + 40 + 2 * names + 18) = 4;
        }
        return;
    }
    const GUID *g = type == DEV_KEYBOARD ? &di_GUID_SysKeyboard : &di_GUID_SysMouse;
    memcpy(p + 4, g, sizeof(GUID));
    memcpy(p + 20, g, sizeof(GUID));
    *(DWORD *)(p + 36) = type == DEV_KEYBOARD ? DIDEVTYPE_KEYBOARD | (DIDEVTYPEKEYBOARD_PCENH << 8)
                                              : DIDEVTYPE_MOUSE | (DIDEVTYPEMOUSE_TRADITIONAL << 8);
    const char *name = type == DEV_KEYBOARD ? "Keyboard" : "Mouse";
    if (wide) {
        MultiByteToWideChar(CP_ACP, 0, name, -1, (WCHAR *)(p + 40), 260);
        MultiByteToWideChar(CP_ACP, 0, name, -1, (WCHAR *)(p + 40 + 520), 260);
    } else {
        lstrcpyA((char *)(p + 40), name);
        lstrcpyA((char *)(p + 40 + 260), name);
    }
}

static BOOL devinst_size_ok(DWORD size, BOOL wide)
{
    return wide ? (size == sizeof(DIDEVICEINSTANCEW) || size == sizeof(DIDEVICEINSTANCE_DX3W))
                : (size == sizeof(DIDEVICEINSTANCEA) || size == sizeof(DIDEVICEINSTANCE_DX3A));
}

static HRESULT WINAPI d_GetDeviceInfo(void *this, void *out)
{
    DEV *d = OBJ(DEV, this);
    BOOL wide = (FVER(this) & UNI) != 0;
    if (!out || !devinst_size_ok(*(DWORD *)out, wide))
        return DIERR_INVALIDPARAM;
    fill_devinst(d, d->type, out, *(DWORD *)out, wide, d->slot);
    return DI_OK;
}

static HRESULT WINAPI d_RunControlPanel(void *this, HWND h, DWORD f) { return DI_OK; }
static HRESULT WINAPI d_Initialize(void *this, HINSTANCE inst, DWORD ver, REFGUID g) { return DI_OK; }
static HRESULT WINAPI d_CreateEffect(void *this, REFGUID g, const void *e, void **out, IUnknown *u)
{
    if (out)
        *out = NULL;
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI d_EnumEffects(void *this, void *cb, void *ref, DWORD t) { return DI_OK; }
static HRESULT WINAPI d_GetEffectInfo(void *this, void *info, REFGUID g) { return DIERR_DEVICENOTREG; }
static HRESULT WINAPI d_GetForceFeedbackState(void *this, DWORD *s) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI d_SendForceFeedbackCommand(void *this, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI d_EnumCreatedEffectObjects(void *this, void *cb, void *ref, DWORD f) { return DI_OK; }
static HRESULT WINAPI d_Escape(void *this, void *esc) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI d_Poll(void *this)
{
    DEV *d = OBJ(DEV, this);
    EnterCriticalSection(&di_cs);
    poll_device(d);
    HRESULT hr = d->acquired ? (d->type == DEV_JOYSTICK ? DI_OK : DI_NOEFFECT) : not_acquired(d);
    LeaveCriticalSection(&di_cs);
    return hr;
}
static HRESULT WINAPI d_SendDeviceData(void *this, DWORD size, const void *data, DWORD *inout, DWORD f)
{
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI d_EnumEffectsInFile(void *this, const void *file, void *cb, void *ref, DWORD f)
{
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI d_WriteEffectToFile(void *this, const void *file, DWORD n, void *e, DWORD f)
{
    return DIERR_UNSUPPORTED;
}

/* one slot order: IDirectInputDevice is a prefix of Device2, which is a prefix of Device7 */
static void *dev_vtbl[] = {
    (void *)d_QueryInterface, (void *)d_AddRef, (void *)d_Release, (void *)d_GetCapabilities,
    (void *)d_EnumObjects, (void *)d_GetProperty, (void *)d_SetProperty, (void *)d_Acquire, (void *)d_Unacquire,
    (void *)d_GetDeviceState, (void *)d_GetDeviceData, (void *)d_SetDataFormat, (void *)d_SetEventNotification,
    (void *)d_SetCooperativeLevel, (void *)d_GetObjectInfo, (void *)d_GetDeviceInfo, (void *)d_RunControlPanel,
    (void *)d_Initialize,
    /* IDirectInputDevice2 */
    (void *)d_CreateEffect, (void *)d_EnumEffects, (void *)d_GetEffectInfo, (void *)d_GetForceFeedbackState,
    (void *)d_SendForceFeedbackCommand, (void *)d_EnumCreatedEffectObjects, (void *)d_Escape, (void *)d_Poll,
    (void *)d_SendDeviceData,
    /* IDirectInputDevice7 */
    (void *)d_EnumEffectsInFile, (void *)d_WriteEffectToFile,
};

static HRESULT dev_create(int type, DWORD version, int ver, void **out, int slot)
{
    DEV *d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *d);
    if (!d)
        return DIERR_OUTOFMEMORY;
    static const int vers[6] = { 1, 1 | UNI, 2, 2 | UNI, 7, 7 | UNI };
    for (int i = 0; i < 6; i++) {
        d->f[i].vtbl = dev_vtbl;
        d->f[i].obj = d;
        d->f[i].ver = vers[i];
    }
    d->ref = 1;
    d->type = type;
    d->version = version;
    for (int i = 0; i < 256; i++)
        d->key_ofs[i] = -1;
    for (int i = 0; i < 3; i++)
        d->axis_ofs[i] = -1;
    for (int i = 0; i < 8; i++)
        d->button_ofs[i] = -1;
    if (type == DEV_JOYSTICK)
        joy_setup(d, slot);
    EnterCriticalSection(&di_cs);
    d->next = devices;
    devices = d;
    LeaveCriticalSection(&di_cs);
    *out = dev_face(d, ver);
    return DI_OK;
}

/* ------------------------------------------------------------------ IDirectInput */
static void *di_face(DIOBJ *o, int ver)
{
    int idx = (ver & 0xFF) >= 7 ? 4 : (ver & 0xFF) >= 2 ? 2 : 0;
    return &o->f[idx + ((ver & UNI) ? 1 : 0)];
}

static int di_iid_version(REFIID iid)
{
    if (guid_eq(iid, &di_IID_IDirectInputA))
        return 1;
    if (guid_eq(iid, &di_IID_IDirectInputW))
        return 1 | UNI;
    if (guid_eq(iid, &di_IID_IDirectInput2A))
        return 2;
    if (guid_eq(iid, &di_IID_IDirectInput2W))
        return 2 | UNI;
    if (guid_eq(iid, &di_IID_IDirectInput7A))
        return 7;
    if (guid_eq(iid, &di_IID_IDirectInput7W))
        return 7 | UNI;
    return -1;
}

static HRESULT WINAPI i_QueryInterface(void *this, REFIID iid, void **out)
{
    DIOBJ *o = OBJ(DIOBJ, this);
    if (!out)
        return E_POINTER;
    int v = guid_eq(iid, &di_IID_IUnknown) ? FVER(this) : di_iid_version(iid);
    if (v < 0) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&o->ref);
    *out = di_face(o, v);
    return S_OK;
}

static ULONG WINAPI i_AddRef(void *this) { return InterlockedIncrement(&OBJ(DIOBJ, this)->ref); }

static ULONG WINAPI i_Release(void *this)
{
    DIOBJ *o = OBJ(DIOBJ, this);
    LONG r = InterlockedDecrement(&o->ref);
    if (r == 0)
        HeapFree(GetProcessHeap(), 0, o);
    return r < 0 ? 0 : r;
}

static int device_type(REFGUID g)
{
    if (guid_eq(g, &di_GUID_SysKeyboard))
        return DEV_KEYBOARD;
    if (guid_eq(g, &di_GUID_SysMouse))
        return DEV_MOUSE;
    if (joy_slot_of(g) >= 0)
        return DEV_JOYSTICK;
    return 0;
}

static HRESULT WINAPI i_CreateDevice(void *this, REFGUID g, void **out, IUnknown *outer)
{
    DIOBJ *o = OBJ(DIOBJ, this);
    if (!out || !g)
        return DIERR_INVALIDPARAM;
    *out = NULL;
    if (outer)
        return DIERR_NOAGGREGATION;
    int t = device_type(g);
    if (!t)
        return DIERR_DEVICENOTREG;
    int slot = t == DEV_JOYSTICK ? joy_slot_of(g) : -1;
    if (t == DEV_JOYSTICK)
        di_log("CreateDevice joystick %d", slot + 1);
    else
        di_log("CreateDevice %s", t == DEV_KEYBOARD ? "keyboard" : "mouse");
    /* the device interface matches the DirectInput one: A or W, 1/2/7 */
    return dev_create(t, o->version, FVER(this), out, slot);
}

static HRESULT WINAPI i_CreateDeviceEx(void *this, REFGUID g, REFIID iid, void **out, IUnknown *outer)
{
    void *dev;
    HRESULT hr = i_CreateDevice(this, g, &dev, outer);
    if (hr != DI_OK)
        return hr;
    hr = d_QueryInterface(dev, iid, out);
    d_Release(dev);
    return hr;
}

typedef BOOL(CALLBACK *ENUMDEVCB)(const void *inst, void *ref);

static HRESULT WINAPI i_EnumDevices(void *this, DWORD type, ENUMDEVCB cb, void *ref, DWORD flags)
{
    DIOBJ *o = OBJ(DIOBJ, this);
    if (!cb)
        return DIERR_INVALIDPARAM;
    BOOL wide = (FVER(this) & UNI) != 0;
    DWORD size = o->version >= 0x500 ? (wide ? sizeof(DIDEVICEINSTANCEW) : sizeof(DIDEVICEINSTANCEA))
                                     : (wide ? sizeof(DIDEVICEINSTANCE_DX3W) : sizeof(DIDEVICEINSTANCE_DX3A));
    if (flags & DIEDFL_FORCEFEEDBACK)
        return DI_OK;
    static const int order[2] = { DEV_MOUSE, DEV_KEYBOARD };
    union {
        DIDEVICEINSTANCEA a;
        DIDEVICEINSTANCEW w;
    } inst;
    DWORD t = type & 0xFF;
    for (int i = 0; i < 2 + JOY_MAX_SLOTS; i++) {
        int dt = i < 2 ? order[i] : DEV_JOYSTICK, slot = i - 2;
        if (t && t != DIDEVTYPE_DEVICE && !(t == DIDEVTYPE_MOUSE && dt == DEV_MOUSE) &&
            !(t == DIDEVTYPE_KEYBOARD && dt == DEV_KEYBOARD) && !(t == DIDEVTYPE_JOYSTICK && dt == DEV_JOYSTICK))
            continue;
        if (t == DIDEVTYPE_DEVICE)
            continue;
        if (dt == DEV_JOYSTICK) {
            struct inf_joyinfo ji;
            if (!joy_info(slot, &ji))
                continue;
            if ((flags & DIEDFL_ATTACHEDONLY) && !(ji.flags & JOYI_CONNECTED))
                continue;
        }
        fill_devinst(NULL, dt, &inst, size, wide, slot);
        if (cb(&inst, ref) == DIENUM_STOP)
            break;
    }
    return DI_OK;
}

static HRESULT WINAPI i_GetDeviceStatus(void *this, REFGUID g)
{
    int t = device_type(g);
    if (t == DEV_JOYSTICK) {
        struct inf_joyinfo ji;
        return joy_info(joy_slot_of(g), &ji) && (ji.flags & JOYI_CONNECTED) ? DI_OK : DI_NOTATTACHED;
    }
    return t ? DI_OK : DIERR_DEVICENOTREG;
}
static HRESULT WINAPI i_RunControlPanel(void *this, HWND h, DWORD f) { return DI_OK; }

static HRESULT WINAPI i_Initialize(void *this, HINSTANCE inst, DWORD version)
{
    DIOBJ *o = OBJ(DIOBJ, this);
    if (version > 0x0700)
        return DIERR_BETADIRECTINPUTVERSION;
    o->version = version;
    o->initialised = TRUE;
    return DI_OK;
}

static HRESULT WINAPI i_FindDevice(void *this, REFGUID cls, const void *name, GUID *out) { return DIERR_DEVICENOTREG; }

static void *di_vtbl[] = {
    (void *)i_QueryInterface, (void *)i_AddRef, (void *)i_Release, (void *)i_CreateDevice, (void *)i_EnumDevices,
    (void *)i_GetDeviceStatus, (void *)i_RunControlPanel, (void *)i_Initialize,
    /* IDirectInput2 */
    (void *)i_FindDevice,
    /* IDirectInput7 */
    (void *)i_CreateDeviceEx,
};

static HRESULT di_create(DWORD version, int ver, void **out, BOOL initialised)
{
    if (initialised && version > 0x0700)
        return DIERR_BETADIRECTINPUTVERSION;
    DIOBJ *o = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *o);
    if (!o)
        return DIERR_OUTOFMEMORY;
    static const int vers[6] = { 1, 1 | UNI, 2, 2 | UNI, 7, 7 | UNI };
    for (int i = 0; i < 6; i++) {
        o->f[i].vtbl = di_vtbl;
        o->f[i].obj = o;
        o->f[i].ver = vers[i];
    }
    o->ref = 1;
    o->version = version ? version : 0x0500;
    o->initialised = initialised;
    *out = di_face(o, ver);
    di_log("DirectInputCreate version %x", (unsigned)version);
    return DI_OK;
}

HRESULT WINAPI DirectInputCreateA(HINSTANCE inst, DWORD version, void **out, IUnknown *outer)
{
    if (!out)
        return DIERR_INVALIDPARAM;
    *out = NULL;
    if (outer)
        return DIERR_NOAGGREGATION;
    return di_create(version, version >= 0x0700 ? 7 : version >= 0x0500 ? 2 : 1, out, TRUE);
}

HRESULT WINAPI DirectInputCreateW(HINSTANCE inst, DWORD version, void **out, IUnknown *outer)
{
    if (!out)
        return DIERR_INVALIDPARAM;
    *out = NULL;
    if (outer)
        return DIERR_NOAGGREGATION;
    return di_create(version, (version >= 0x0700 ? 7 : version >= 0x0500 ? 2 : 1) | UNI, out, TRUE);
}

HRESULT WINAPI DirectInputCreateEx(HINSTANCE inst, DWORD version, REFIID iid, void **out, IUnknown *outer)
{
    if (!out)
        return DIERR_INVALIDPARAM;
    *out = NULL;
    if (outer)
        return DIERR_NOAGGREGATION;
    int v = di_iid_version(iid);
    if (v < 0)
        return DIERR_NOINTERFACE;
    return di_create(version, v, out, TRUE);
}

/* ------------------------------------------------------------------ class factory */
typedef struct {
    void **vtbl;
    LONG ref;
    BOOL device;
} FACTORY;

static HRESULT WINAPI cf_QueryInterface(FACTORY *f, REFIID iid, void **out)
{
    if (guid_eq(iid, &di_IID_IUnknown) || guid_eq(iid, &di_IID_IClassFactory)) {
        InterlockedIncrement(&f->ref);
        *out = f;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI cf_AddRef(FACTORY *f) { return InterlockedIncrement(&f->ref); }
static ULONG WINAPI cf_Release(FACTORY *f)
{
    LONG r = InterlockedDecrement(&f->ref);
    if (!r)
        HeapFree(GetProcessHeap(), 0, f);
    return r;
}
static HRESULT WINAPI cf_CreateInstance(FACTORY *f, IUnknown *outer, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (f->device)
        return E_NOINTERFACE;       /* devices come from IDirectInput::CreateDevice */
    int v = guid_eq(iid, &di_IID_IUnknown) ? 1 : di_iid_version(iid);
    if (v < 0)
        return E_NOINTERFACE;
    return di_create(0, v, out, FALSE);
}
static HRESULT WINAPI cf_LockServer(FACTORY *f, BOOL l) { return S_OK; }
static void *cf_vtbl[] = { (void *)cf_QueryInterface, (void *)cf_AddRef, (void *)cf_Release,
                           (void *)cf_CreateInstance, (void *)cf_LockServer };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    BOOL dev;
    if (guid_eq(clsid, &di_CLSID_DirectInput))
        dev = FALSE;
    else if (guid_eq(clsid, &di_CLSID_DirectInputDevice))
        dev = TRUE;
    else
        return CLASS_E_CLASSNOTAVAILABLE;
    FACTORY *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *f);
    if (!f)
        return E_OUTOFMEMORY;
    f->vtbl = cf_vtbl;
    f->device = dev;
    HRESULT hr = cf_QueryInterface(f, iid, out);
    if (hr != S_OK)
        HeapFree(GetProcessHeap(), 0, f);
    return hr;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
