/*
 * Game controllers.
 *
 * Every controller lives in one of JOY_MAX_SLOTS slots. Drivers report raw
 * values; the slot applies the calibration (raw min / centre / max per axis,
 * from the registry or the device's own range) and hands out 0..65535 with
 * 32767 in the middle, which is what WINMM, DirectInput and the DOS game
 * port all build on.
 *
 * Two sources exist:
 *   - the keypad joystick: with HKLM\System\CurrentControlSet\Control\
 *     Joystick\KeypadJoystick = 1 the numeric keypad is a digital 3-axis,
 *     4-button stick. 8/2/4/6 (and the diagonals 7/9/1/3) push the stick,
 *     0 (Ins), . (Del), Enter and + are buttons 1-4, - and * move the
 *     throttle (Z) down and up. With KeypadPassKeys = 0 (the default) the
 *     keys are taken from the keyboard so a game does not see both;
 *   - virtio-input controllers (virtio_input.c): a real joystick or gamepad
 *     passed through from the host.
 *
 * The keypad slot is registered after the virtio probe, so a real
 * controller is joystick 1 when there is one.
 */
#include "kernel.h"
#include "devices.h"
#include "input.h"
#include "proc.h"
#include "joystick.h"
#include "fs.h"
#include "registry/registry.h"

#define ERROR_DEVICE_NOT_CONNECTED 1167
#define ARG(i) (a[i])
#define E(x) ((u32)-(x))

struct joyslot {
    bool used;              /* registered */
    bool present;           /* configured (keypad: enabled) */
    bool connected;
    u32 flags;              /* JOYI_KEYPAD / JOYI_VIRTIO / JOYI_POV */
    u32 axes;               /* JOYA_* */
    u32 nbuttons;
    u16 vendor, product;
    int devid;
    char name[64];
    char driver[32];
    int raw[JOY_MAX_AXES];
    int rmin[JOY_MAX_AXES], rmax[JOY_MAX_AXES];
    struct inf_joycal cal;
    bool calibrated;
    u32 buttons;
    u32 pov;
    u32 seq;
    u32 time;
};

static struct joyslot slots[JOY_MAX_SLOTS];
static spinlock_t joy_lock;
static bool reg_loaded;

/* keypad joystick */
static int kp_slot = -1;
static bool kp_enabled, kp_pass;
static u32 kp_held;             /* direction keys down: bit per keypad position */
static u8 kp_consumed[256];     /* keys taken while enabled (| 0x80: E0 keys): their break codes are too */
enum { KP_UP = 1, KP_DOWN = 2, KP_LEFT = 4, KP_RIGHT = 8 };

static void touch(struct joyslot *s)
{
    s->seq++;
    s->time = (u32)ticks;
}

static int cal_axis(const struct joyslot *s, int a)
{
    int mn = s->rmin[a], mx = s->rmax[a], c;
    if (s->calibrated && s->cal.max[a] > s->cal.min[a]) {
        mn = s->cal.min[a];
        mx = s->cal.max[a];
        c = s->cal.center[a];
        if (c <= mn || c >= mx)
            c = mn + (mx - mn) / 2;
    } else {
        c = mn + (mx - mn) / 2;
    }
    if (mx <= mn)
        return 32767;
    int r = s->raw[a];
    s64 v;
    if (r <= c)
        v = c > mn ? (s64)(r - mn) * 32767 / (c - mn) : 0;
    else
        v = 32767 + (s64)(r - c) * 32768 / (mx - c);
    if (v < 0)
        v = 0;
    if (v > 65535)
        v = 65535;
    return (int)v;
}

/* ------------------------------------------------------------------ driver interface */
int joy_register(const char *name, const char *driver, u32 flags, u32 axes, const int *rmin, const int *rmax,
                 u32 nbuttons, u16 vendor, u16 product)
{
    spin_lock(&joy_lock);
    int slot = -1;
    for (int i = 0; i < JOY_MAX_SLOTS; i++)
        if (!slots[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) {
        spin_unlock(&joy_lock);
        klog(LOG_DRV, "joystick: no free slot for %s", name);
        return -1;
    }
    struct joyslot *s = &slots[slot];
    memset(s, 0, sizeof *s);
    s->used = true;
    s->present = true;
    s->flags = flags & (JOYI_KEYPAD | JOYI_VIRTIO | JOYI_POV);
    s->axes = axes & 0x3F;
    s->nbuttons = MIN(nbuttons, (u32)JOY_MAX_BUTTONS);
    s->vendor = vendor;
    s->product = product;
    s->devid = -1;
    s->pov = 0xFFFF;
    strlcpy(s->name, name, sizeof s->name);
    strlcpy(s->driver, driver, sizeof s->driver);
    for (int a = 0; a < JOY_MAX_AXES; a++) {
        s->rmin[a] = rmin ? rmin[a] : 0;
        s->rmax[a] = rmax ? rmax[a] : 65535;
        s->raw[a] = s->rmin[a] + (s->rmax[a] - s->rmin[a]) / 2;
    }
    touch(s);
    spin_unlock(&joy_lock);
    klog(LOG_DRV, "joystick %d: %s (%s), axes %02x, %u buttons%s", slot + 1, name, driver, axes, nbuttons,
         (flags & JOYI_POV) ? ", hat" : "");
    return slot;
}

static struct joyslot *slot_of(int slot)
{
    return slot >= 0 && slot < JOY_MAX_SLOTS && slots[slot].used ? &slots[slot] : NULL;
}

void joy_set_connected(int slot, bool on)
{
    struct joyslot *s = slot_of(slot);
    if (!s)
        return;
    spin_lock(&joy_lock);
    if (s->connected != on) {
        s->connected = on;
        if (!on) {
            s->buttons = 0;
            s->pov = 0xFFFF;
        }
        touch(s);
    }
    spin_unlock(&joy_lock);
}

void joy_set_axis(int slot, int axis, int raw)
{
    struct joyslot *s = slot_of(slot);
    if (!s || axis < 0 || axis >= JOY_MAX_AXES)
        return;
    spin_lock(&joy_lock);
    if (s->raw[axis] != raw) {
        s->raw[axis] = raw;
        touch(s);
    }
    spin_unlock(&joy_lock);
}

void joy_set_buttons(int slot, u32 mask, u32 bits)
{
    struct joyslot *s = slot_of(slot);
    if (!s)
        return;
    spin_lock(&joy_lock);
    u32 nb = (s->buttons & ~mask) | (bits & mask);
    if (nb != s->buttons) {
        s->buttons = nb;
        touch(s);
    }
    spin_unlock(&joy_lock);
}

void joy_set_pov(int slot, u32 pov)
{
    struct joyslot *s = slot_of(slot);
    if (!s)
        return;
    spin_lock(&joy_lock);
    if (s->pov != pov) {
        s->pov = pov;
        touch(s);
    }
    spin_unlock(&joy_lock);
}

void joy_set_devid(int slot, int devid)
{
    struct joyslot *s = slot_of(slot);
    if (s)
        s->devid = devid;
}

/* ------------------------------------------------------------------ readers */
static void fill_state(const struct joyslot *s, struct inf_joystate *o)
{
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->flags = s->connected ? JOYI_CONNECTED : 0;
    for (int a = 0; a < JOY_MAX_AXES; a++) {
        bool have = (s->axes >> a) & 1;
        o->axes[a] = have ? (u32)cal_axis(s, a) : 32767;
        o->raw[a] = have ? (u32)s->raw[a] : 0;
    }
    o->buttons = s->buttons;
    o->pov = s->pov;
    o->seq = s->seq;
    o->time = s->time;
}

bool joy_get_state(int slot, struct inf_joystate *out)
{
    struct joyslot *s = slot_of(slot);
    if (!s)
        return false;
    spin_lock(&joy_lock);
    bool ok = s->present && s->connected;
    if (ok)
        fill_state(s, out);
    spin_unlock(&joy_lock);
    return ok;
}

static void fill_info(int slot, struct inf_joyinfo *o)
{
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->slot = slot;
    o->devid = -1;
    struct joyslot *s = slot_of(slot);
    if (!s)
        return;
    o->flags = s->flags | (s->present ? JOYI_PRESENT : 0) | (s->present && s->connected ? JOYI_CONNECTED : 0) |
               (s->calibrated ? JOYI_CALIBRATED : 0) | ((s->flags & JOYI_KEYPAD) && kp_pass ? JOYI_PASSKEYS : 0);
    o->axes = s->axes;
    for (int a = 0; a < JOY_MAX_AXES; a++)
        o->naxes += (s->axes >> a) & 1;
    o->nbuttons = s->nbuttons;
    o->devid = s->devid;
    o->vendor = s->vendor;
    o->product = s->product;
    strlcpy(o->name, s->name, sizeof o->name);
    strlcpy(o->driver, s->driver, sizeof o->driver);
}

bool joy_get_info(int slot, struct inf_joyinfo *out)
{
    if (slot < 0 || slot >= JOY_MAX_SLOTS)
        return false;
    spin_lock(&joy_lock);
    fill_info(slot, out);
    spin_unlock(&joy_lock);
    return (out->flags & JOYI_PRESENT) != 0;
}

int joy_nth_connected(int n)
{
    for (int i = 0; i < JOY_MAX_SLOTS; i++)
        if (slots[i].used && slots[i].present && slots[i].connected && n-- == 0)
            return i;
    return -1;
}

/* ------------------------------------------------------------------ keypad joystick */
static void kp_update_axes(void)
{
    struct joyslot *s = slot_of(kp_slot);
    if (!s)
        return;
    int x = 32767, y = 32767;
    if ((kp_held & KP_LEFT) && !(kp_held & KP_RIGHT))
        x = 0;
    else if ((kp_held & KP_RIGHT) && !(kp_held & KP_LEFT))
        x = 65535;
    if ((kp_held & KP_UP) && !(kp_held & KP_DOWN))
        y = 0;
    else if ((kp_held & KP_DOWN) && !(kp_held & KP_UP))
        y = 65535;
    joy_set_axis(kp_slot, JOY_AXIS_X, x);
    joy_set_axis(kp_slot, JOY_AXIS_Y, y);
}

/* the direction bits of a keypad key: 7 8 9 / 4 5 6 / 1 2 3 */
static u32 kp_dir_bits(u8 sc)
{
    switch (sc) {
    case 0x47: return KP_UP | KP_LEFT;      /* 7 */
    case 0x48: return KP_UP;                /* 8 */
    case 0x49: return KP_UP | KP_RIGHT;     /* 9 */
    case 0x4B: return KP_LEFT;              /* 4 */
    case 0x4D: return KP_RIGHT;             /* 6 */
    case 0x4F: return KP_DOWN | KP_LEFT;    /* 1 */
    case 0x50: return KP_DOWN;              /* 2 */
    case 0x51: return KP_DOWN | KP_RIGHT;   /* 3 */
    default: return 0;
    }
}

/* one held-key bit per keypad key, so two keys sharing a direction do not
 * release each other */
static u32 kp_keybits;

static u32 kp_keybit(u8 sc)
{
    switch (sc) {
    case 0x47: return 1 << 0;
    case 0x48: return 1 << 1;
    case 0x49: return 1 << 2;
    case 0x4B: return 1 << 3;
    case 0x4D: return 1 << 4;
    case 0x4F: return 1 << 5;
    case 0x50: return 1 << 6;
    case 0x51: return 1 << 7;
    default: return 0;
    }
}

static void kp_recompute_held(void)
{
    kp_held = 0;
    static const u8 codes[8] = { 0x47, 0x48, 0x49, 0x4B, 0x4D, 0x4F, 0x50, 0x51 };
    for (int i = 0; i < 8; i++)
        if (kp_keybits & (1u << i))
            kp_held |= kp_dir_bits(codes[i]);
}

bool joy_keypad_key(u8 sc, bool ext, bool up)
{
    sc &= 0x7F;
    bool mine;
    if (ext)
        mine = sc == 0x1C;                                          /* keypad Enter */
    else
        mine = (sc >= 0x47 && sc <= 0x53) || sc == 0x37;          /* 7..9 - 4..6 + 1..3 0 . and * */
    if (!mine)
        return false;
    if (!kp_enabled || kp_slot < 0) {
        /* a break code for a key taken before the joystick was switched off */
        if (up && kp_consumed[sc | (ext ? 0x80 : 0)]) {
            kp_consumed[sc | (ext ? 0x80 : 0)] = 0;
            return true;
        }
        return false;
    }
    u32 kb = ext ? 0 : kp_keybit(sc);
    if (kb) {
        if (up)
            kp_keybits &= ~kb;
        else
            kp_keybits |= kb;
        kp_recompute_held();
        kp_update_axes();
    } else if (ext && sc == 0x1C) {
        joy_set_buttons(kp_slot, 4, up ? 0 : 4);                    /* Enter: button 3 */
    } else if (sc == 0x52) {
        joy_set_buttons(kp_slot, 1, up ? 0 : 1);                    /* 0 / Ins: button 1 */
    } else if (sc == 0x53) {
        joy_set_buttons(kp_slot, 2, up ? 0 : 2);                    /* . / Del: button 2 */
    } else if (sc == 0x4E) {
        joy_set_buttons(kp_slot, 8, up ? 0 : 8);                    /* +: button 4 */
    } else if ((sc == 0x4A || sc == 0x37) && !up) {
        /* - lowers, * raises the throttle; auto-repeat keeps it moving */
        struct joyslot *s = slot_of(kp_slot);
        int z = s ? s->raw[JOY_AXIS_Z] : 32767;
        z += sc == 0x37 ? 4096 : -4096;
        if (z < 0)
            z = 0;
        if (z > 65535)
            z = 65535;
        joy_set_axis(kp_slot, JOY_AXIS_Z, z);
    }
    /* 5 has no function of its own: it is taken so it does not type */
    if (kp_pass)
        return false;
    kp_consumed[sc | (ext ? 0x80 : 0)] = !up;
    return true;
}

static void kp_apply(bool enable, bool pass)
{
    if (kp_slot < 0)
        return;
    struct joyslot *s = &slots[kp_slot];
    spin_lock(&joy_lock);
    kp_pass = pass;
    if (enable != kp_enabled) {
        kp_enabled = enable;
        kp_keybits = kp_held = 0;
        s->present = enable;
        s->connected = enable;
        s->buttons = 0;
        for (int a = 0; a < 3; a++)
            s->raw[a] = 32767;
        touch(s);
    }
    spin_unlock(&joy_lock);
    if (s->devid >= 0) {
        if (enable)
            device_set_status(s->devid, true, 0, pass ? "Keypad joystick (keys also typed)" : "Keypad joystick");
        else
            device_set_status(s->devid, false, 22, "This device is disabled.");
    }
}

/* ------------------------------------------------------------------ settings */
#define JOY_REG "HKLM\\" JOY_REG_SUBKEY

static void cal_value_name(const struct joyslot *s, char *out, u32 n)
{
    u32 j = 0;
    for (const char *p = s->name; *p && j + 1 < n; p++)
        out[j++] = (*p == '\\' || *p < ' ') ? '_' : *p;
    out[j] = 0;
}

static void load_calibration(int slot)
{
    struct joyslot *s = slot_of(slot);
    if (!s)
        return;
    char vn[64];
    cal_value_name(s, vn, sizeof vn);
    struct inf_joycal c;
    u32 type = 0, size = sizeof c;
    memset(&c, 0, sizeof c);
    bool ok = reg_read_value(JOY_REG "\\Calibration", vn, &type, &c, &size) == 0 && size == sizeof c;
    spin_lock(&joy_lock);
    if (ok) {
        s->cal = c;
        s->calibrated = true;
    } else {
        s->calibrated = false;
    }
    touch(s);
    spin_unlock(&joy_lock);
}

static void load_settings(void)
{
    u32 en = reg_get_dword(JOY_REG, "KeypadJoystick", 0);
    u32 pass = reg_get_dword(JOY_REG, "KeypadPassKeys", 0);
    kp_apply(en != 0, pass != 0);
    for (int i = 0; i < JOY_MAX_SLOTS; i++)
        if (slots[i].used)
            load_calibration(i);
}

void joy_init(void)
{
    /* the game port every DOS machine sees at 201h */
    device_add("gameport", "Standard Game Port (virtual, DOS machines)", DEVCLASS_GAMEPORT, -1, -1, 0x201, 1, 0, 0);
}

void joy_late_init(void)
{
    if (!reg_key_exists(JOY_REG)) {
        reg_create_key(JOY_REG);
        reg_write_dword(JOY_REG, "KeypadJoystick", 0);
        reg_write_dword(JOY_REG, "KeypadPassKeys", 0);
        reg_write_dword(JOY_REG, "TabletAsJoystick", 0);
    }
    virtio_input_probe(reg_get_dword(JOY_REG, "TabletAsJoystick", 0) != 0);
    static const int kmin[JOY_MAX_AXES] = { 0, 0, 0, 0, 0, 0 };
    static const int kmax[JOY_MAX_AXES] = { 65535, 65535, 65535, 65535, 65535, 65535 };
    kp_slot = joy_register("Keypad Joystick", "joystick", JOYI_KEYPAD, JOYA_X | JOYA_Y | JOYA_Z, kmin, kmax, 4,
                           0x045E, 0x0000);
    if (kp_slot >= 0) {
        slots[kp_slot].present = false;
        slots[kp_slot].connected = false;
        int id = device_add("joystick", "Keypad Joystick (numeric keypad)", DEVCLASS_GAMECTL, -1, -1, 0, 0, 0, 0);
        slots[kp_slot].devid = id;
        device_set_status(id, false, 22, "This device is disabled.");
    }
    reg_loaded = true;
    load_settings();
    registry_sync_devices();
    klog(LOG_DRV, "joystick: keypad joystick %s%s", kp_enabled ? "on" : "off",
         kp_enabled && kp_pass ? " (keys pass through)" : "");
}

/* ------------------------------------------------------------------ system calls */
u32 sys_joystick(u32 n, u32 *a)
{
    switch (n) {
    case SYS_JOY_INFO: {
        u32 sz = 0;
        if (ARG(0) >= JOY_MAX_SLOTS)
            return E(ERROR_NO_MORE_ITEMS);
        if (copy_from_user(&sz, ARG(1), 4) < 0 || sz < 16)
            return E(ERROR_INVALID_PARAMETER);
        struct inf_joyinfo o;
        joy_get_info(ARG(0), &o);
        if (copy_to_user(ARG(1), &o, MIN(sz, (u32)sizeof o)) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    case SYS_JOY_STATE: {
        u32 sz = 0;
        if (ARG(0) >= JOY_MAX_SLOTS)
            return E(ERROR_INVALID_PARAMETER);
        if (copy_from_user(&sz, ARG(1), 4) < 0 || sz < 16)
            return E(ERROR_INVALID_PARAMETER);
        struct inf_joystate o;
        if (!joy_get_state(ARG(0), &o))
            return E(ERROR_DEVICE_NOT_CONNECTED);
        if (copy_to_user(ARG(1), &o, MIN(sz, (u32)sizeof o)) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    case SYS_JOY_CONTROL:
        switch (ARG(0)) {
        case JOYC_RELOAD:
            if (!reg_loaded)
                return 0;
            /* a controller the settings now accept (TabletAsJoystick) comes up here */
            virtio_input_probe(reg_get_dword(JOY_REG, "TabletAsJoystick", 0) != 0);
            load_settings();
            registry_sync_devices();
            return 0;
        case JOYC_SET_KEYPAD:
            reg_create_key(JOY_REG);
            reg_write_dword(JOY_REG, "KeypadJoystick", ARG(1) ? 1 : 0);
            reg_write_dword(JOY_REG, "KeypadPassKeys", ARG(2) ? 1 : 0);
            kp_apply(ARG(1) != 0, ARG(2) != 0);
            klog(LOG_DRV, "joystick: keypad joystick %s%s", kp_enabled ? "on" : "off",
                 kp_enabled && kp_pass ? " (keys pass through)" : "");
            return 0;
        case JOYC_CALIBRATE: {
            struct joyslot *s = slot_of(ARG(1));
            if (!s)
                return E(ERROR_INVALID_PARAMETER);
            char vn[64];
            cal_value_name(s, vn, sizeof vn);
            if (!ARG(2)) {
                reg_delete_value(JOY_REG "\\Calibration", vn);
                spin_lock(&joy_lock);
                s->calibrated = false;
                touch(s);
                spin_unlock(&joy_lock);
                return 0;
            }
            struct inf_joycal c;
            if (copy_from_user(&c, ARG(2), sizeof c) < 0)
                return E(ERROR_INVALID_PARAMETER);
            reg_create_key(JOY_REG "\\Calibration");
            reg_write_binary(JOY_REG "\\Calibration", vn, &c, sizeof c);
            spin_lock(&joy_lock);
            s->cal = c;
            s->calibrated = true;
            touch(s);
            spin_unlock(&joy_lock);
            klog(LOG_DRV, "joystick %u: calibrated (X %d/%d/%d, Y %d/%d/%d)", ARG(1) + 1, c.min[0], c.center[0],
                 c.max[0], c.min[1], c.center[1], c.max[1]);
            return 0;
        }
        case JOYC_GET_CALIBRATION:
        case JOYC_RANGE: {
            struct joyslot *s = slot_of(ARG(1));
            if (!s)
                return E(ERROR_INVALID_PARAMETER);
            struct inf_joycal c;
            spin_lock(&joy_lock);
            if (ARG(0) == JOYC_GET_CALIBRATION && s->calibrated) {
                c = s->cal;
            } else {
                for (int i = 0; i < JOY_MAX_AXES; i++) {
                    c.min[i] = s->rmin[i];
                    c.max[i] = s->rmax[i];
                    c.center[i] = s->rmin[i] + (s->rmax[i] - s->rmin[i]) / 2;
                }
            }
            spin_unlock(&joy_lock);
            if (copy_to_user(ARG(2), &c, sizeof c) < 0)
                return E(ERROR_INVALID_PARAMETER);
            return (ARG(0) == JOYC_GET_CALIBRATION && s->calibrated) ? 1 : 0;
        }
        case JOYC_TEST_KEY:
            /* through the keyboard path, exactly as the PS/2 interrupt delivers it */
            input_key((u8)(ARG(1) & 0x7F), (ARG(2) & JOYK_EXT) != 0, (ARG(2) & JOYK_UP) != 0);
            return 0;
        }
        return E(ERROR_INVALID_FUNCTION);
    }
    return E(ERROR_INVALID_FUNCTION);
}
