/*
 * PS/2 keyboard (IRQ 1) and mouse (IRQ 12), plus the VMware backdoor absolute
 * pointer when the virtual machine offers one. Scan codes are translated to
 * Windows virtual key codes here; raw set-1 codes travel along with every
 * event so DOS virtual machines get exactly what a real keyboard sends.
 */
#include "kernel.h"
#include "input.h"
#include "display.h"
#include "devices.h"

#define DATA 0x60
#define STATUS 0x64
#define CMD 0x64
#define RING 1024

static struct input_event ring[RING];
static volatile u32 rhead, rtail;
struct kobj *input_obj;
struct kobj *sas_obj;
volatile u32 sas_count;
u8 key_down[256];
volatile int mouse_x = 320, mouse_y = 240;
u32 mouse_buttons;
static u16 mods;
static bool e0;
static u8 mpkt[4];
static int mpos, mpktlen = 3;
static bool wheel_mouse;
static bool vmmouse_on;
static u64 last_sas;

/* set 1 scan code -> virtual key, plain and E0-prefixed */
static const u8 vk_plain[128] = {
    0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0x11, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0x10, 0xDC, 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0x10, 0x6A, 0x12, 0x20, 0x14, 0x70, 0x71, 0x72, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x90, 0x91, 0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61,
    0x62, 0x63, 0x60, 0x6E, 0, 0, 0xE2, 0x7A, 0x7B, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static u8 vk_ext(u8 sc)
{
    switch (sc) {
    case 0x1C: return 0x0D;     /* keypad enter */
    case 0x1D: return 0x11;     /* right ctrl */
    case 0x35: return 0x6F;     /* keypad / */
    case 0x38: return 0x12;     /* right alt */
    case 0x47: return 0x24;     /* home */
    case 0x48: return 0x26;     /* up */
    case 0x49: return 0x21;     /* page up */
    case 0x4B: return 0x25;     /* left */
    case 0x4D: return 0x27;     /* right */
    case 0x4F: return 0x23;     /* end */
    case 0x50: return 0x28;     /* down */
    case 0x51: return 0x22;     /* page down */
    case 0x52: return 0x2D;     /* insert */
    case 0x53: return 0x2E;     /* delete */
    case 0x5B: return 0x5B;     /* left logo */
    case 0x5C: return 0x5C;     /* right logo */
    case 0x5D: return 0x5D;     /* apps */
    case 0x37: return 0x2C;     /* print screen */
    default: return 0;
    }
}

void input_push(struct input_event *e)
{
    u32 f = irq_save();
    e->time = (u32)ticks;
    e->mods = mods;
    e->x = mouse_x;
    e->y = mouse_y;
    u32 next = (rhead + 1) % RING;
    if (next == rtail)
        rtail = (rtail + 1) % RING;     /* drop the oldest */
    ring[rhead] = *e;
    rhead = next;
    irq_restore(f);
    if (input_obj)
        event_set(input_obj);
}

int input_read(struct input_event *out, int max, u32 timeout_ms)
{
    for (;;) {
        u32 f = irq_save();
        int n = 0;
        while (rtail != rhead && n < max) {
            out[n++] = ring[rtail];
            rtail = (rtail + 1) % RING;
        }
        irq_restore(f);
        if (n || timeout_ms == 0)
            return n;
        if (kwait_one(input_obj, timeout_ms) == WAIT_TIMEOUT)
            return 0;
    }
}

u16 input_mods(void) { return mods; }

static void kbd_write(u8 v)
{
    for (int i = 0; i < 100000 && (inb(STATUS) & 2); i++)
        ;
    outb(DATA, v);
}

static void set_leds(void)
{
    u8 l = ((mods & MOD_SCROLL) ? 1 : 0) | ((mods & MOD_NUM) ? 2 : 0) | ((mods & MOD_CAPS) ? 4 : 0);
    kbd_write(0xED);
    kbd_write(l);
}

void input_key(u8 sc, bool ext, bool up)
{
    /* the numeric keypad may be a joystick (joystick.c) */
    extern bool joy_keypad_key(u8 scan, bool ext, bool up);
    if (joy_keypad_key(sc, ext, up))
        return;
    u8 vk = ext ? vk_ext(sc) : (sc < 128 ? vk_plain[sc] : 0);
    if (!ext && sc == 0x2A) vk = 0xA0;   /* left shift */
    if (!ext && sc == 0x36) vk = 0xA1;   /* right shift */
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = IEV_KEY;
    e.scan = sc;
    e.flags = (up ? IEF_UP : 0) | (ext ? IEF_EXTENDED : 0);
    if (!up && key_down[vk])
        e.flags |= IEF_REPEAT;
    key_down[vk] = !up;
    /* generic modifier virtual keys */
    u16 old = mods;
    bool shift = key_down[0xA0] || key_down[0xA1];
    if (vk == 0xA0 || vk == 0xA1) {
        key_down[0x10] = shift;
        vk = 0x10;
    }
    mods &= ~(MOD_SHIFT | MOD_CTRL | MOD_ALT);
    if (shift) mods |= MOD_SHIFT;
    if (key_down[0x11]) mods |= MOD_CTRL;
    if (key_down[0x12]) mods |= MOD_ALT;
    if (!up && !(e.flags & IEF_REPEAT)) {
        if (vk == 0x14) mods ^= MOD_CAPS;
        if (vk == 0x90) mods ^= MOD_NUM;
        if (vk == 0x91) mods ^= MOD_SCROLL;
    }
    if ((old ^ mods) & (MOD_CAPS | MOD_NUM | MOD_SCROLL))
        set_leds();
    e.vk = vk;
    /* Ctrl+Alt+Del is the secure attention sequence */
    if (!up && vk == 0x2E && (mods & MOD_CTRL) && (mods & MOD_ALT)) {
        sas_count++;
        klog(LOG_SYS, "Ctrl+Alt+Del pressed (%u)", sas_count);
        if (last_sas && ticks - last_sas < 4000 && sas_count >= 2) {
            klog(LOG_SYS, "Ctrl+Alt+Del twice: restarting");
            extern void system_restart_request(void);
            system_restart_request();
        }
        last_sas = ticks;
        if (sas_obj)
            event_set(sas_obj);
    }
    input_push(&e);
}

static u16 mouse_event_flags;

/* SetCursorPos: the position changes, the buttons are whatever they are.
 * The event says so, because USER may be tracking buttons pressed with
 * mouse_event that this driver never saw. */
void input_cursor_set(int x, int y)
{
    u32 f = irq_save();         /* the mouse interrupt must not take the flag */
    mouse_event_flags = IEF_SETPOS;
    input_mouse_move(0, 0, 0, mouse_buttons, true, x, y);
    mouse_event_flags = 0;
    irq_restore(f);
}

void input_mouse_move(int dx, int dy, int wheel, u32 buttons, bool absolute, int ax, int ay)
{
    int w = disp.info ? (int)disp.info->width : 640, h = disp.info ? (int)disp.info->height : 480;
    int ox = mouse_x, oy = mouse_y;
    if (absolute) {
        mouse_x = ax;
        mouse_y = ay;
    } else {
        mouse_x += dx;
        mouse_y += dy;
    }
    if (mouse_x < 0) mouse_x = 0;
    if (mouse_y < 0) mouse_y = 0;
    if (mouse_x >= w) mouse_x = w - 1;
    if (mouse_y >= h) mouse_y = h - 1;
    if (disp.info) {
        disp.info->cursor_x = mouse_x;
        disp.info->cursor_y = mouse_y;
        display_cursor_moved();
    }
    if (mouse_x == ox && mouse_y == oy && buttons == mouse_buttons && !wheel)
        return;
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = IEV_MOUSE;
    e.flags = mouse_event_flags;
    e.dx = absolute ? mouse_x - ox : dx;
    e.dy = absolute ? mouse_y - oy : dy;
    e.wheel = wheel;
    e.buttons = buttons;
    mouse_buttons = buttons;
    input_push(&e);
}

/* ------------------------------------------------------------------ vmmouse */
#define VMPORT 0x5658
#define VMMAGIC 0x564D5868
static void vmcall(u32 cmd, u32 *a, u32 *b, u32 *c, u32 *d)
{
    u32 ea = VMMAGIC, eb = *b, ec = cmd, ed = VMPORT;
    __asm__ volatile("inl %%dx, %%eax" : "+a"(ea), "+b"(eb), "+c"(ec), "+d"(ed));
    *a = ea;
    *b = eb;
    *c = ec;
    *d = ed;
}

static bool vmmouse_probe(void)
{
    u32 a, b = 0, c, d;
    /* GETVERSION; a machine without the backdoor raises #GP here unless the
     * port is simply unassigned, which reads back 0xFFFFFFFF */
    vmcall(10, &a, &b, &c, &d);
    if (b != VMMAGIC)
        return false;
    b = 0x45414552; /* READ_ID */
    vmcall(41, &a, &b, &c, &d);
    b = 0;
    vmcall(40, &a, &b, &c, &d);
    if ((a & 0xFFFF) == 0)
        return false;
    b = 1;
    vmcall(39, &a, &b, &c, &d);
    if (a != 0x3442554A)
        return false;
    b = 0x53424152; /* REQUEST_ABSOLUTE */
    vmcall(41, &a, &b, &c, &d);
    return true;
}

static void vmmouse_poll(void)
{
    for (int guard = 0; guard < 32; guard++) {
        u32 a, b = 0, c, d;
        vmcall(40, &a, &b, &c, &d);
        u32 n = a & 0xFFFF;
        if (n == 0xFFFF) {
            /* error: re-enable */
            vmmouse_probe();
            return;
        }
        if (n < 4)
            return;
        b = 4;
        vmcall(39, &a, &b, &c, &d);
        u32 btn = 0;
        if (a & 0x20) btn |= MB_LEFT;
        if (a & 0x10) btn |= MB_RIGHT;
        if (a & 0x08) btn |= MB_MIDDLE;
        int w = disp.info ? (int)disp.info->width : 640, h = disp.info ? (int)disp.info->height : 480;
        int x = (int)((u64)(b & 0xFFFF) * w / 65536), y = (int)((u64)(c & 0xFFFF) * h / 65536);
        int wheel = (s8)(d & 0xFF);
        input_mouse_move(0, 0, -wheel, btn, true, x, y);
    }
}

bool vmmouse_active(void) { return vmmouse_on; }

/* ------------------------------------------------------------------ ps/2 */
static void kbd_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    for (int i = 0; i < 16 && (inb(STATUS) & 1); i++) {
        u8 st = inb(STATUS);
        u8 v = inb(DATA);
        if (st & 0x20)
            continue;   /* aux byte arriving on the keyboard IRQ */
        if (v == 0xE0) {
            e0 = true;
            continue;
        }
        if (v == 0xE1 || v == 0xFA || v == 0xFE || v == 0x00 || v == 0xFF)
            continue;
        bool up = v & 0x80;
        u8 sc = v & 0x7F;
        if (e0 && (sc == 0x2A || sc == 0x36)) {   /* fake shifts */
            e0 = false;
            continue;
        }
        input_key(sc, e0, up);
        e0 = false;
    }
}

static void mouse_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    for (int i = 0; i < 16 && (inb(STATUS) & 1); i++) {
        u8 st = inb(STATUS);
        u8 v = inb(DATA);
        if (!(st & 0x20))
            continue;
        if (vmmouse_on)
            continue;
        if (mpos == 0 && !(v & 0x08))
            continue;   /* resync */
        mpkt[mpos++] = v;
        if (mpos < mpktlen)
            continue;
        mpos = 0;
        if (mpkt[0] & 0xC0)
            continue;   /* overflow */
        int dx = mpkt[1] - ((mpkt[0] & 0x10) ? 256 : 0);
        int dy = mpkt[2] - ((mpkt[0] & 0x20) ? 256 : 0);
        int wheel = mpktlen == 4 ? (s8)(mpkt[3] << 4) >> 4 : 0;
        u32 btn = mpkt[0] & 7;
        u32 b = 0;
        if (btn & 1) b |= MB_LEFT;
        if (btn & 2) b |= MB_RIGHT;
        if (btn & 4) b |= MB_MIDDLE;
        input_mouse_move(dx, -dy, wheel, b, false, 0, 0);
    }
    if (vmmouse_on)
        vmmouse_poll();
}

static int ctl_wait_write(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(STATUS) & 2))
            return 0;
    return -1;
}

static int ctl_wait_read(void)
{
    for (int i = 0; i < 200000; i++)
        if (inb(STATUS) & 1)
            return 0;
    return -1;
}

static void ctl_cmd(u8 c)
{
    ctl_wait_write();
    outb(CMD, c);
}

static int mouse_cmd(u8 c)
{
    ctl_cmd(0xD4);
    ctl_wait_write();
    outb(DATA, c);
    if (ctl_wait_read() < 0)
        return -1;
    return inb(DATA);
}

void ps2_init(void)
{
    input_obj = event_create(false, false);
    sas_obj = event_create(false, false);
    ctl_cmd(0xAD);          /* disable keyboard */
    ctl_cmd(0xA7);          /* disable aux */
    for (int i = 0; i < 64 && (inb(STATUS) & 1); i++)
        inb(DATA);
    ctl_cmd(0x20);
    ctl_wait_read();
    u8 cfg = inb(DATA);
    cfg |= 0x01 | 0x02 | 0x40;  /* IRQ1, IRQ12, translation */
    cfg &= ~0x30;               /* enable both clocks */
    ctl_cmd(0x60);
    ctl_wait_write();
    outb(DATA, cfg);
    ctl_cmd(0xAE);
    ctl_cmd(0xA8);

    /* mouse: defaults, then the IntelliMouse wheel knock */
    mouse_cmd(0xF6);
    mouse_cmd(0xF3); mouse_cmd(200);
    mouse_cmd(0xF3); mouse_cmd(100);
    mouse_cmd(0xF3); mouse_cmd(80);
    mouse_cmd(0xF2);
    ctl_wait_read();
    u8 id = inb(DATA);
    if (id == 3 || id == 4) {
        wheel_mouse = true;
        mpktlen = 4;
    }
    mouse_cmd(0xF3); mouse_cmd(100);
    mouse_cmd(0xF4);        /* enable reporting */
    for (int i = 0; i < 64 && (inb(STATUS) & 1); i++)
        inb(DATA);
    vmmouse_on = vmmouse_probe();
    if (disp.info) {
        mouse_x = disp.info->width / 2;
        mouse_y = disp.info->height / 2;
    }
    irq_register(1, kbd_irq, NULL, "PS/2 keyboard");
    irq_register(12, mouse_irq, NULL, "PS/2 mouse");
    device_add("i8042", "Standard 101/102-Key or Microsoft Natural Keyboard", DEVCLASS_KEYBOARD, 1, 0, 0x60, 1, 0, 0);
    device_add("i8042", wheel_mouse ? "Standard PS/2 Wheel Mouse" : "Standard PS/2 Port Mouse", DEVCLASS_MOUSE, 12,
               0, 0x64, 1, 0, 0);
    if (vmmouse_on)
        device_add("vmmouse", "Absolute pointing device (VMware backdoor)", DEVCLASS_MOUSE, 12, 0, 0x5658, 1, 0, 0);
    klog(LOG_DRV, "PS/2: keyboard ready, mouse id %u%s%s", id, wheel_mouse ? " (wheel)" : "",
         vmmouse_on ? ", absolute vmmouse active" : "");
}
