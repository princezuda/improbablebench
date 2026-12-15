/*
 * virtio-input game controllers (virtio 1.0, PCI device 1AF4:1052).
 *
 * This is the real-hardware path for joysticks under QEMU, which has no
 * game port and no USB HID joystick of its own: a host controller is passed
 * through with
 *     -device virtio-input-host-pci,evdev=/dev/input/by-id/...-event-joystick
 * and arrives here with its evdev capabilities (EV_ABS axes with their
 * ranges, EV_KEY buttons in the BTN_JOYSTICK / BTN_GAMEPAD blocks, a hat as
 * ABS_HAT0X/Y). Keyboards and mice on the same transport are left alone.
 * With TabletAsJoystick = 1 in the joystick settings a virtio tablet
 * (-device virtio-tablet-pci) is taken as a 2-axis, 3-button stick instead,
 * which is how the test drives this path with QMP input-send-event.
 *
 * Only the event queue is used, with 64 eight-byte buffers the device
 * fills; a kernel thread polls the used ring every 4 ms and hands every
 * event to the joystick layer. Interrupts are suppressed (the queue says
 * NO_INTERRUPT and the ISR is read on every poll): the PCI line is level
 * triggered and shared, and nothing here services it.
 */
#include "kernel.h"
#include "devices.h"
#include "joystick.h"

#define VENDOR_VIRTIO 0x1AF4
#define DEV_INPUT     0x1052

/* PCI capability types */
#define CAP_COMMON 1
#define CAP_NOTIFY 2
#define CAP_ISR    3
#define CAP_DEVICE 4

/* common configuration */
#define C_DFSELECT 0x00
#define C_DF       0x04
#define C_GFSELECT 0x08
#define C_GF       0x0C
#define C_NUMQ     0x12
#define C_STATUS   0x14
#define C_QSELECT  0x16
#define C_QSIZE    0x18
#define C_QMSIX    0x1A
#define C_QENABLE  0x1C
#define C_QNOTOFF  0x1E
#define C_QDESC    0x20
#define C_QAVAIL   0x28
#define C_QUSED    0x30

#define ST_ACK       1
#define ST_DRIVER    2
#define ST_DRIVER_OK 4
#define ST_FEAT_OK   8
#define ST_FAILED    0x80

/* virtio_input_config */
#define CFG_SELECT 0
#define CFG_SUBSEL 1
#define CFG_SIZE   2
#define CFG_DATA   8
#define SEL_NAME     0x01
#define SEL_DEVIDS   0x03
#define SEL_EV_BITS  0x11
#define SEL_ABS_INFO 0x12

#define EV_SYN 0
#define EV_KEY 1
#define EV_ABS 3
#define ABS_X 0x00
#define ABS_Y 0x01
#define ABS_Z 0x02
#define ABS_RX 0x03
#define ABS_RY 0x04
#define ABS_RZ 0x05
#define ABS_THROTTLE 0x06
#define ABS_RUDDER 0x07
#define ABS_HAT0X 0x10
#define ABS_HAT0Y 0x11
#define BTN_LEFT 0x110
#define BTN_JOYSTICK 0x120
#define BTN_LAST 0x13F

#define QSZ 64

struct vq_desc { u32 addr_lo, addr_hi, len; u16 flags, next; } __attribute__((packed));
struct vq_avail { u16 flags, idx, ring[QSZ], used_event; } __attribute__((packed));
struct vq_used_elem { u32 id, len; } __attribute__((packed));
struct vq_used { u16 flags, idx; struct vq_used_elem ring[QSZ]; u16 avail_event; } __attribute__((packed));
struct vin_event { u16 type, code; u32 value; } __attribute__((packed));

struct vinput {
    struct pci_dev *pd;
    volatile u8 *common, *notify, *devcfg, *isr;
    u32 notify_mult;
    u16 notify_off;
    u32 qsize;
    struct vq_desc *desc;
    volatile struct vq_avail *avail;
    volatile struct vq_used *used;
    struct vin_event *ev;
    u16 last_used;
    int slot;
    int abs_axis[0x40];         /* evdev ABS code -> JOY_AXIS_*, -1 */
    int btn_index[BTN_LAST - BTN_LEFT + 1];
    int hat_x, hat_y;
    bool has_hat;
};

#define MAX_VIN 4
static struct vinput *vins[MAX_VIN];
static int nvin;
/* every virtio-input function looked at, kept (with its mapping) so a later
 * probe - TabletAsJoystick switched on - does not map it again */
static struct vinput *seen[8];
static int nseen;
static bool thread_started;

static inline u8 r8(volatile u8 *b, u32 o) { return *(volatile u8 *)(b + o); }
static inline u16 r16(volatile u8 *b, u32 o) { return *(volatile u16 *)(b + o); }
static inline u32 r32(volatile u8 *b, u32 o) { return *(volatile u32 *)(b + o); }
static inline void w8(volatile u8 *b, u32 o, u8 v) { *(volatile u8 *)(b + o) = v; }
static inline void w16(volatile u8 *b, u32 o, u16 v) { *(volatile u16 *)(b + o) = v; }
static inline void w32(volatile u8 *b, u32 o, u32 v) { *(volatile u32 *)(b + o) = v; }
#define BARRIER() __asm__ volatile("" ::: "memory")

/* the physical address of a memory BAR (0 when it is I/O, unassigned or above 4 GB) */
static u32 bar_phys(struct pci_dev *pd, int bar)
{
    u32 lo = pci_read32(pd->bus, pd->slot, pd->func, 0x10 + bar * 4);
    if (lo & 1)
        return 0;
    if (((lo >> 1) & 3) == 2 && bar < 5 && pci_read32(pd->bus, pd->slot, pd->func, 0x14 + bar * 4))
        return 0;
    return lo & ~15u;
}

static bool map_caps(struct vinput *v)
{
    struct pci_dev *pd = v->pd;
    if (!(pci_read16(pd->bus, pd->slot, pd->func, 6) & 0x10))
        return false;
    u8 p = pci_read8(pd->bus, pd->slot, pd->func, 0x34) & ~3;
    for (int guard = 0; p && guard < 48; guard++) {
        u8 id = pci_read8(pd->bus, pd->slot, pd->func, p);
        u8 next = pci_read8(pd->bus, pd->slot, pd->func, p + 1) & ~3;
        if (id == 0x09) {
            u8 type = pci_read8(pd->bus, pd->slot, pd->func, p + 3);
            u8 bar = pci_read8(pd->bus, pd->slot, pd->func, p + 4);
            u32 off = pci_read32(pd->bus, pd->slot, pd->func, p + 8);
            u32 len = pci_read32(pd->bus, pd->slot, pd->func, p + 12);
            u32 base = bar < 6 ? bar_phys(pd, bar) : 0;
            if (base && len && (type == CAP_COMMON || type == CAP_NOTIFY || type == CAP_DEVICE || type == CAP_ISR)) {
                volatile u8 *m = ioremap(base + off, len, false);
                if (type == CAP_COMMON && !v->common)
                    v->common = m;
                else if (type == CAP_NOTIFY && !v->notify) {
                    v->notify = m;
                    v->notify_mult = pci_read32(pd->bus, pd->slot, pd->func, p + 16);
                } else if (type == CAP_DEVICE && !v->devcfg)
                    v->devcfg = m;
                else if (type == CAP_ISR && !v->isr)
                    v->isr = m;
            }
        }
        p = next;
    }
    return v->common && v->notify && v->devcfg;
}

/* read one virtio_input_config selection; returns its size */
static u32 cfg_read(struct vinput *v, u8 sel, u8 sub, u8 *out, u32 max)
{
    w8(v->devcfg, CFG_SELECT, sel);
    w8(v->devcfg, CFG_SUBSEL, sub);
    BARRIER();
    u32 n = r8(v->devcfg, CFG_SIZE);
    if (n > max)
        n = max;
    for (u32 i = 0; i < n; i++)
        out[i] = r8(v->devcfg, CFG_DATA + i);
    return n;
}

static bool bit(const u8 *bm, u32 n, u32 b) { return b / 8 < n && (bm[b / 8] >> (b % 8)) & 1; }

static void notify_queue(struct vinput *v)
{
    BARRIER();
    w16(v->notify, v->notify_off * v->notify_mult, 0);
}

static bool setup_queue(struct vinput *v)
{
    w16(v->common, C_QSELECT, 0);
    u32 size = r16(v->common, C_QSIZE);
    if (!size)
        return false;
    v->qsize = size < QSZ ? size : QSZ;
    w16(v->common, C_QSIZE, v->qsize);
    u32 ph = pmm_alloc_contig(1, 1, DIRECT_MAP_MAX);
    if (!ph)
        return false;
    u8 *pg = PHYS2VIRT(ph);
    memset(pg, 0, PAGE_SIZE);
    v->desc = (struct vq_desc *)pg;
    v->avail = (volatile struct vq_avail *)(pg + 1024);
    v->used = (volatile struct vq_used *)(pg + 2048);
    v->ev = (struct vin_event *)(pg + 3072);
    for (u32 i = 0; i < v->qsize; i++) {
        v->desc[i].addr_lo = ph + 3072 + i * sizeof(struct vin_event);
        v->desc[i].addr_hi = 0;
        v->desc[i].len = sizeof(struct vin_event);
        v->desc[i].flags = 2;       /* device writes */
        v->desc[i].next = 0;
        v->avail->ring[i] = i;
    }
    v->avail->idx = v->qsize;
    /* polled: the device must not raise its (level-triggered, unhandled) INTx */
    v->avail->flags = 1;                /* VIRTQ_AVAIL_F_NO_INTERRUPT */
    w32(v->common, C_QDESC, ph);
    w32(v->common, C_QDESC + 4, 0);
    w32(v->common, C_QAVAIL, ph + 1024);
    w32(v->common, C_QAVAIL + 4, 0);
    w32(v->common, C_QUSED, ph + 2048);
    w32(v->common, C_QUSED + 4, 0);
    w16(v->common, C_QMSIX, 0xFFFF);
    v->notify_off = r16(v->common, C_QNOTOFF);
    w16(v->common, C_QENABLE, 1);
    return true;
}

static void hat_update(struct vinput *v)
{
    static const u16 pov[3][3] = { { 31500, 0, 4500 }, { 27000, 0xFFFF, 9000 }, { 22500, 18000, 13500 } };
    int x = v->hat_x < 0 ? 0 : v->hat_x > 0 ? 2 : 1;
    int y = v->hat_y < 0 ? 0 : v->hat_y > 0 ? 2 : 1;
    joy_set_pov(v->slot, pov[y][x]);
}

static void handle_event(struct vinput *v, const struct vin_event *e)
{
    if (e->type == EV_ABS && e->code < 0x40) {
        if (v->has_hat && (e->code == ABS_HAT0X || e->code == ABS_HAT0Y)) {
            if (e->code == ABS_HAT0X)
                v->hat_x = (int)e->value;
            else
                v->hat_y = (int)e->value;
            hat_update(v);
        } else if (v->abs_axis[e->code] >= 0) {
            joy_set_axis(v->slot, v->abs_axis[e->code], (int)e->value);
        }
    } else if (e->type == EV_KEY && e->code >= BTN_LEFT && e->code <= BTN_LAST) {
        int b = v->btn_index[e->code - BTN_LEFT];
        if (b >= 0)
            joy_set_buttons(v->slot, 1u << b, e->value ? 1u << b : 0);
    }
}

static void poll_thread(void *arg)
{
    for (;;) {
        for (int i = 0; i < nvin; i++) {
            struct vinput *v = vins[i];
            if (v->isr)
                (void)r8(v->isr, 0);        /* reading clears a pending interrupt */
            u16 idx = v->used->idx;
            bool any = false;
            while (v->last_used != idx) {
                BARRIER();
                u32 id = v->used->ring[v->last_used % v->qsize].id;
                if (id < v->qsize) {
                    handle_event(v, &v->ev[id]);
                    v->avail->ring[v->avail->idx % v->qsize] = id;
                    BARRIER();
                    v->avail->idx++;
                }
                v->last_used++;
                any = true;
            }
            if (any)
                notify_queue(v);
        }
        thread_sleep(4);
    }
}

static const char *axis_name(int a)
{
    static const char *n[JOY_MAX_AXES] = { "X", "Y", "Z", "R", "U", "V" };
    return a >= 0 && a < JOY_MAX_AXES ? n[a] : "?";
}

static void probe_one(struct pci_dev *pd, bool tablet_ok)
{
    struct vinput *v = NULL;
    for (int i = 0; i < nseen; i++)
        if (seen[i]->pd == pd)
            v = seen[i];
    if (!v) {
        if (nseen >= (int)ARRAY_SIZE(seen) || !(v = kzalloc(sizeof *v)))
            return;
        v->pd = pd;
        seen[nseen++] = v;
        pci_enable_busmaster(pd);
        if (!map_caps(v))
            klog(LOG_DRV, "virtio-input %02x:%02x: no usable virtio 1.0 capabilities", pd->bus, pd->slot);
    }
    if (!v->common || !v->notify || !v->devcfg)
        return;
    /* what kind of device is it? */
    u8 keys[128], abs[16], name[128], ids[8];
    memset(keys, 0, sizeof keys);
    memset(abs, 0, sizeof abs);
    memset(name, 0, sizeof name);
    memset(ids, 0, sizeof ids);
    u32 nk = cfg_read(v, SEL_EV_BITS, EV_KEY, keys, sizeof keys);
    u32 na = cfg_read(v, SEL_EV_BITS, EV_ABS, abs, sizeof abs);
    cfg_read(v, SEL_NAME, 0, name, sizeof name - 1);
    cfg_read(v, SEL_DEVIDS, 0, ids, sizeof ids);
    bool joybtn = false;
    for (u32 b = BTN_JOYSTICK; b <= BTN_LAST; b++)
        joybtn |= bit(keys, nk, b);
    bool has_xy = bit(abs, na, ABS_X) && bit(abs, na, ABS_Y);
    bool tablet = has_xy && bit(keys, nk, BTN_LEFT) && !joybtn;
    if (!has_xy || (!joybtn && !(tablet && tablet_ok))) {
        klog(LOG_DRV, "virtio-input %02x:%02x: \"%s\" is not a game controller%s", pd->bus, pd->slot, name,
             tablet ? " (a tablet; TabletAsJoystick=1 takes it)" : "");
        return;
    }
    /* axes: X Y, throttle (Z), rudder (R), U and V from the rest */
    for (int i = 0; i < 0x40; i++)
        v->abs_axis[i] = -1;
    int rmin[JOY_MAX_AXES], rmax[JOY_MAX_AXES];
    for (int i = 0; i < JOY_MAX_AXES; i++) {
        rmin[i] = 0;
        rmax[i] = 65535;
    }
    static const struct { int axis; u8 codes[2]; } order[] = {
        { JOY_AXIS_X, { ABS_X, 0xFF } }, { JOY_AXIS_Y, { ABS_Y, 0xFF } }, { JOY_AXIS_Z, { ABS_THROTTLE, ABS_Z } },
        { JOY_AXIS_R, { ABS_RUDDER, ABS_RZ } }, { JOY_AXIS_U, { ABS_RX, 0xFF } }, { JOY_AXIS_V, { ABS_RY, 0xFF } },
    };
    u32 axes = 0;
    char axlog[64] = "";
    for (u32 k = 0; k < ARRAY_SIZE(order); k++)
        for (int c = 0; c < 2; c++) {
            u8 code = order[k].codes[c];
            if (code == 0xFF || !bit(abs, na, code) || v->abs_axis[code] >= 0)
                continue;
            u8 info[20];
            memset(info, 0, sizeof info);
            cfg_read(v, SEL_ABS_INFO, code, info, sizeof info);
            int mn = (int)(info[0] | info[1] << 8 | info[2] << 16 | (u32)info[3] << 24);
            int mx = (int)(info[4] | info[5] << 8 | info[6] << 16 | (u32)info[7] << 24);
            if (mx <= mn)
                continue;
            v->abs_axis[code] = order[k].axis;
            rmin[order[k].axis] = mn;
            rmax[order[k].axis] = mx;
            axes |= 1u << order[k].axis;
            snprintf(axlog + strlen(axlog), sizeof axlog - strlen(axlog), " %s=%d..%d", axis_name(order[k].axis),
                     mn, mx);
            break;
        }
    v->has_hat = bit(abs, na, ABS_HAT0X) && bit(abs, na, ABS_HAT0Y);
    /* buttons in evdev code order */
    u32 nb = 0;
    for (u32 b = BTN_LEFT; b <= BTN_LAST; b++) {
        v->btn_index[b - BTN_LEFT] = -1;
        bool want = b >= BTN_JOYSTICK ? bit(keys, nk, b) : (tablet && b <= BTN_LEFT + 2 && bit(keys, nk, b));
        if (want && nb < JOY_MAX_BUTTONS)
            v->btn_index[b - BTN_LEFT] = nb++;
    }
    /* bring it up */
    w8(v->common, C_STATUS, 0);
    for (int i = 0; i < 1000 && r8(v->common, C_STATUS); i++)
        ;
    w8(v->common, C_STATUS, ST_ACK);
    w8(v->common, C_STATUS, ST_ACK | ST_DRIVER);
    w32(v->common, C_DFSELECT, 1);
    u32 hi = r32(v->common, C_DF);
    w32(v->common, C_GFSELECT, 0);
    w32(v->common, C_GF, 0);
    w32(v->common, C_GFSELECT, 1);
    w32(v->common, C_GF, hi & 1);           /* VIRTIO_F_VERSION_1 */
    w8(v->common, C_STATUS, ST_ACK | ST_DRIVER | ST_FEAT_OK);
    if (!(hi & 1) || !(r8(v->common, C_STATUS) & ST_FEAT_OK) || !setup_queue(v)) {
        w8(v->common, C_STATUS, ST_FAILED);
        klog(LOG_DRV, "virtio-input %02x:%02x: device setup failed", pd->bus, pd->slot);
        pd->claimed = true;             /* do not try again */
        return;
    }
    w8(v->common, C_STATUS, ST_ACK | ST_DRIVER | ST_FEAT_OK | ST_DRIVER_OK);
    notify_queue(v);
    char nm[64];
    if (name[0])
        strlcpy(nm, (char *)name, sizeof nm);
    else
        strlcpy(nm, "Virtio game controller", sizeof nm);
    u16 vendor = ids[2] | ids[3] << 8, product = ids[4] | ids[5] << 8;
    v->slot = joy_register(nm, "virtio-input", JOYI_VIRTIO | (v->has_hat ? JOYI_POV : 0), axes, rmin, rmax, nb,
                           vendor, product);
    if (v->slot < 0)
        return;
    joy_set_connected(v->slot, true);
    /* the PCI entry becomes the controller in Device Manager */
    struct device *d = device_get(pd->devid);
    if (d) {
        d->cls = DEVCLASS_GAMECTL;
        snprintf(d->desc, sizeof d->desc, "%s (virtio)", nm);
        strlcpy(d->driver, "virtio-input", sizeof d->driver);
        joy_set_devid(v->slot, pd->devid);
    }
    pd->claimed = true;
    klog(LOG_DRV, "virtio-input %02x:%02x: \"%s\" %04x:%04x is joystick %d:%s, %u buttons%s", pd->bus, pd->slot, nm,
         vendor, product, v->slot + 1, axlog, nb, v->has_hat ? ", hat" : "");
    vins[nvin++] = v;
}

void virtio_input_probe(bool tablet_as_joystick)
{
    for (int i = 0; nvin < MAX_VIN; i++) {
        struct pci_dev *pd = pci_find(VENDOR_VIRTIO, DEV_INPUT, i);
        if (!pd)
            break;
        if (!pd->claimed)
            probe_one(pd, tablet_as_joystick);
    }
    if (nvin && !thread_started) {
        thread_started = true;
        thread_create_kernel("virtio-input", poll_thread, NULL, 18);
    }
}
