/*
 * The system BIOS: the virtual ROM at F000 (service stubs, configuration
 * table, 8x8 font, reset vector, model byte), the interrupt vector table and
 * BIOS data area, and the default handlers for the timer, keyboard and
 * INT 11h-1Ah services.
 *
 * Every vector the BIOS owns points at a four-byte stub "ARPL; IRET" in the
 * ROM, so programs can read, hook and chain the vectors exactly as on a PC.
 * When a program calls one directly the monitor recognises the stub and runs
 * the service without ever entering the ROM; when a hooked chain reaches the
 * stub, the ARPL traps and the service runs against the chain's frame.
 */
#include "vm.h"

#define BDA(o) (0x400 + (o))
static u8 b8(struct vm *vm, u32 o) { return vm_rd8(vm, BDA(o)); }
static u16 b16(struct vm *vm, u32 o) { return vm_rd16(vm, BDA(o)); }
static u32 b32(struct vm *vm, u32 o) { return vm_rd32(vm, BDA(o)); }
static void w8(struct vm *vm, u32 o, u8 v) { vm_wr8(vm, BDA(o), v); }
static void w16(struct vm *vm, u32 o, u16 v) { vm_wr16(vm, BDA(o), v); }
static void w32(struct vm *vm, u32 o, u32 v) { vm_wr32(vm, BDA(o), v); }

static void rom_put(struct vm *vm, u16 off, const void *data, u32 n)
{
    const u8 *s = data;
    for (u32 i = 0; i < n; i++) {
        u8 *p = vm_ptr(vm, LIN(ROM_SEG, off + i));
        if (p)
            *p = s[i];
    }
}

static void set_vec(struct vm *vm, u8 v, u16 seg, u16 off)
{
    vm_wr32(vm, v * 4, ((u32)seg << 16) | off);
}

static void stub_vec(struct vm *vm, u8 v) { set_vec(vm, v, ROM_SEG, STUB_OFF + v * 4); }

void bios_init(struct vm *vm)
{
    /* ROM: stubs for every service id */
    for (int id = 0; id < STUB_MAX; id++) {
        u8 st[4] = { 0x63, 0xFF, 0xCF, 0x90 };
        if (id == SV_XMS || id == SV_CASEMAP || id == SV_VESA_WIN)
            st[2] = 0xCB;
        rom_put(vm, STUB_OFF + id * 4, st, 4);
    }
    u8 iret = 0xCF;
    rom_put(vm, ROM_IRET, &iret, 1);
    u8 reset[5] = { 0xEA, (STUB_OFF + SV_RESET * 4) & 0xFF, (STUB_OFF + SV_RESET * 4) >> 8, 0x00, 0xF0 };
    rom_put(vm, 0xFFF0, reset, 5);
    rom_put(vm, 0xFFF5, "01/01/95", 8);
    u8 model[2] = { 0xFC, 0x01 };
    rom_put(vm, 0xFFFE, model, 2);
    static const u8 cfg[10] = { 0x08, 0x00, 0xFC, 0x01, 0x00, 0x70, 0x40, 0x00, 0x00, 0x00 };
    rom_put(vm, 0xE6F5, cfg, sizeof cfg);
    static const u8 fdpt[11] = { 0xDF, 0x02, 0x25, 0x02, 0x12, 0x1B, 0xFF, 0x6C, 0xF6, 0x0F, 0x08 };
    rom_put(vm, 0xEFC7, fdpt, sizeof fdpt);
    rom_put(vm, 0xE000, "Infinity 95 virtual machine BIOS", 32);
    /* the CPU speed measurement (vm_cpu_calib): a mark, a loop of the kind
     * of 16-bit code games run (loads, stores, ALU, a branch) on scratch
     * space below the program's stack, and a mark */
    u16 st = STUB_OFF + SV_CALIB * 4;
    u8 calib[] = {
        0x9A, (u8)st, (u8)(st >> 8), 0x00, 0xF0,                /* call far F000:stub */
        0xB9, (u8)CALIB_LOOPS, (u8)(CALIB_LOOPS >> 8),          /* mov cx, CALIB_LOOPS */
        0x89, 0xE5,                                             /* mov bp, sp */
        0x83, 0xED, 0x20,                                       /* sub bp, 32 */
        0x8B, 0x46, 0x00,                                       /* l: mov ax, [bp] */
        0x01, 0xD8,                                             /* add ax, bx */
        0x89, 0x46, 0x02,                                       /* mov [bp+2], ax */
        0x8A, 0x56, 0x04,                                       /* mov dl, [bp+4] */
        0x01, 0xD3,                                             /* add bx, dx */
        0x31, 0xC2,                                             /* xor dx, ax */
        0x89, 0x56, 0x06,                                       /* mov [bp+6], dx */
        0x49,                                                   /* dec cx */
        0x75, 0xEB,                                             /* jnz l */
        0x9A, (u8)st, (u8)(st >> 8), 0x00, 0xF0,                /* call far F000:stub */
    };
    rom_put(vm, ROM_CALIB, calib, sizeof calib);

    /* IVT */
    for (int v = 0; v < 256; v++)
        set_vec(vm, v, ROM_SEG, ROM_IRET);
    static const u8 bios_vecs[] = { 0x00, 0x02, 0x05, 0x06, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
                                    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B,
                                    0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77 };
    for (u32 i = 0; i < sizeof bios_vecs; i++)
        stub_vec(vm, bios_vecs[i]);
    set_vec(vm, 0x1D, ROM_SEG, 0xF0A4);
    set_vec(vm, 0x1E, ROM_SEG, 0xEFC7);
    set_vec(vm, 0x41, 0, 0);
    set_vec(vm, 0x46, 0, 0);

    /* BIOS data area */
    for (u32 o = 0; o < 0x100; o++)
        w8(vm, o, 0);
    w16(vm, 0x10, 0x0026);              /* FPU, PS/2 mouse, 80x25 colour */
    w16(vm, 0x13, 640);
    w16(vm, 0x1A, 0x1E);
    w16(vm, 0x1C, 0x1E);
    w16(vm, 0x80, 0x1E);
    w16(vm, 0x82, 0x3E);
    w8(vm, 0x75, 1);
    w8(vm, 0x96, 0x10);
    for (int i = 0; i < 4; i++) {
        w8(vm, 0x78 + i, 0x14);
        w8(vm, 0x7C + i, 0x01);
    }
    /* tick count from the time of day */
    struct datetime dt;
    rtc_now(&dt);
    u32 secs = dt.hour * 3600 + dt.minute * 60 + dt.second;
    w32(vm, 0x6C, (u32)udiv64((u64)secs * 1193180, 65536, NULL));
    diskbios_init(vm);                  /* diskette tables, equipment bits */
}

/* ------------------------------------------------------------------ timer */
void bios_tick(struct vm *vm)
{
    u32 t = b32(vm, 0x6C) + 1;
    if (t >= 0x1800B0) {
        t = 0;
        w8(vm, 0x70, 1);
    }
    w32(vm, 0x6C, t);
    u8 m = b8(vm, 0x40);
    if (m && --m == 0)
        w8(vm, 0x3F, b8(vm, 0x3F) & 0xF0);
    w8(vm, 0x40, m);
}

static bool int1c_hooked(struct vm *vm)
{
    u32 v = vm_rd32(vm, 0x1C * 4);
    return v != (((u32)ROM_SEG << 16) | ROM_IRET) && v != (((u32)ROM_SEG << 16) | (STUB_OFF + 0x1C * 4));
}

/* Leave a hardware interrupt's frame exactly as an IRET does. A service
 * returns through vm_hle_return, which hands the caller the arithmetic flags
 * the service produced (CF and ZF are results); for an interrupt that would
 * hand the interrupted code the flags of whatever ran in the handler: a game
 * whose INT 8 does "add [acc], divisor / jc chain" and jumps to the BIOS
 * would come back with CF set in the middle of its own comparison. */
static int irq_return(struct vm *vm, struct regs *r)
{
    if (vm->hle_mode != MODE_STUB)
        return HLE_RET;                 /* INT n executed directly: flags untouched */
    u16 ip = vpop16(vm, r);
    u16 cs = vpop16(vm, r);
    u16 fl = vpop16(vm, r);
    r->eip = ip;
    r->cs = cs;
    vm_set_flags(vm, r, fl, false);
    return HLE_NORET;
}

int bios_int8_cont(struct vm *vm, struct regs *r)
{
    /* the user's INT 1Ch returned: acknowledge and leave the INT 08 frame */
    vpic_eoi(vm, 0);
    vm->hle_mode = MODE_STUB;
    return irq_return(vm, r);
}

/* ------------------------------------------------------------------ keyboard */
struct keydef { u16 n, s, c, a; };
static const struct keydef keys[0x59] = {
    [0x01] = { 0x011B, 0x011B, 0x011B, 0x0100 },
    [0x02] = { 0x0231, 0x0221, 0, 0x7800 }, [0x03] = { 0x0332, 0x0340, 0x0300, 0x7900 },
    [0x04] = { 0x0433, 0x0423, 0, 0x7A00 }, [0x05] = { 0x0534, 0x0524, 0, 0x7B00 },
    [0x06] = { 0x0635, 0x0625, 0, 0x7C00 }, [0x07] = { 0x0736, 0x075E, 0x071E, 0x7D00 },
    [0x08] = { 0x0837, 0x0826, 0, 0x7E00 }, [0x09] = { 0x0938, 0x092A, 0, 0x7F00 },
    [0x0A] = { 0x0A39, 0x0A28, 0, 0x8000 }, [0x0B] = { 0x0B30, 0x0B29, 0, 0x8100 },
    [0x0C] = { 0x0C2D, 0x0C5F, 0x0C1F, 0x8200 }, [0x0D] = { 0x0D3D, 0x0D2B, 0, 0x8300 },
    [0x0E] = { 0x0E08, 0x0E08, 0x0E7F, 0x0E00 }, [0x0F] = { 0x0F09, 0x0F00, 0x9400, 0xA500 },
    [0x10] = { 0x1071, 0x1051, 0x1011, 0x1000 }, [0x11] = { 0x1177, 0x1157, 0x1117, 0x1100 },
    [0x12] = { 0x1265, 0x1245, 0x1205, 0x1200 }, [0x13] = { 0x1372, 0x1352, 0x1312, 0x1300 },
    [0x14] = { 0x1474, 0x1454, 0x1414, 0x1400 }, [0x15] = { 0x1579, 0x1559, 0x1519, 0x1500 },
    [0x16] = { 0x1675, 0x1655, 0x1615, 0x1600 }, [0x17] = { 0x1769, 0x1749, 0x1709, 0x1700 },
    [0x18] = { 0x186F, 0x184F, 0x180F, 0x1800 }, [0x19] = { 0x1970, 0x1950, 0x1910, 0x1900 },
    [0x1A] = { 0x1A5B, 0x1A7B, 0x1A1B, 0x1A00 }, [0x1B] = { 0x1B5D, 0x1B7D, 0x1B1D, 0x1B00 },
    [0x1C] = { 0x1C0D, 0x1C0D, 0x1C0A, 0x1C00 },
    [0x1E] = { 0x1E61, 0x1E41, 0x1E01, 0x1E00 }, [0x1F] = { 0x1F73, 0x1F53, 0x1F13, 0x1F00 },
    [0x20] = { 0x2064, 0x2044, 0x2004, 0x2000 }, [0x21] = { 0x2166, 0x2146, 0x2106, 0x2100 },
    [0x22] = { 0x2267, 0x2247, 0x2207, 0x2200 }, [0x23] = { 0x2368, 0x2348, 0x2308, 0x2300 },
    [0x24] = { 0x246A, 0x244A, 0x240A, 0x2400 }, [0x25] = { 0x256B, 0x254B, 0x250B, 0x2500 },
    [0x26] = { 0x266C, 0x264C, 0x260C, 0x2600 }, [0x27] = { 0x273B, 0x273A, 0, 0x2700 },
    [0x28] = { 0x2827, 0x2822, 0, 0x2800 }, [0x29] = { 0x2960, 0x297E, 0, 0x2900 },
    [0x2B] = { 0x2B5C, 0x2B7C, 0x2B1C, 0x2B00 },
    [0x2C] = { 0x2C7A, 0x2C5A, 0x2C1A, 0x2C00 }, [0x2D] = { 0x2D78, 0x2D58, 0x2D18, 0x2D00 },
    [0x2E] = { 0x2E63, 0x2E43, 0x2E03, 0x2E00 }, [0x2F] = { 0x2F76, 0x2F56, 0x2F16, 0x2F00 },
    [0x30] = { 0x3062, 0x3042, 0x3002, 0x3000 }, [0x31] = { 0x316E, 0x314E, 0x310E, 0x3100 },
    [0x32] = { 0x326D, 0x324D, 0x320D, 0x3200 }, [0x33] = { 0x332C, 0x333C, 0, 0x3300 },
    [0x34] = { 0x342E, 0x343E, 0, 0x3400 }, [0x35] = { 0x352F, 0x353F, 0, 0x3500 },
    [0x37] = { 0x372A, 0x372A, 0x9600, 0x3700 }, [0x39] = { 0x3920, 0x3920, 0x3920, 0x3920 },
    [0x3B] = { 0x3B00, 0x5400, 0x5E00, 0x6800 }, [0x3C] = { 0x3C00, 0x5500, 0x5F00, 0x6900 },
    [0x3D] = { 0x3D00, 0x5600, 0x6000, 0x6A00 }, [0x3E] = { 0x3E00, 0x5700, 0x6100, 0x6B00 },
    [0x3F] = { 0x3F00, 0x5800, 0x6200, 0x6C00 }, [0x40] = { 0x4000, 0x5900, 0x6300, 0x6D00 },
    [0x41] = { 0x4100, 0x5A00, 0x6400, 0x6E00 }, [0x42] = { 0x4200, 0x5B00, 0x6500, 0x6F00 },
    [0x43] = { 0x4300, 0x5C00, 0x6600, 0x7000 }, [0x44] = { 0x4400, 0x5D00, 0x6700, 0x7100 },
    [0x47] = { 0x4700, 0x4737, 0x7700, 0 }, [0x48] = { 0x4800, 0x4838, 0x8D00, 0 },
    [0x49] = { 0x4900, 0x4939, 0x8400, 0 }, [0x4A] = { 0x4A2D, 0x4A2D, 0x8E00, 0x4A00 },
    [0x4B] = { 0x4B00, 0x4B34, 0x7300, 0 }, [0x4C] = { 0x4C00, 0x4C35, 0x8F00, 0 },
    [0x4D] = { 0x4D00, 0x4D36, 0x7400, 0 }, [0x4E] = { 0x4E2B, 0x4E2B, 0x9000, 0x4E00 },
    [0x4F] = { 0x4F00, 0x4F31, 0x7500, 0 }, [0x50] = { 0x5000, 0x5032, 0x9100, 0 },
    [0x51] = { 0x5100, 0x5133, 0x7600, 0 }, [0x52] = { 0x5200, 0x5230, 0x9200, 0 },
    [0x53] = { 0x5300, 0x532E, 0x9300, 0 },
    [0x57] = { 0x8500, 0x8700, 0x8900, 0x8B00 }, [0x58] = { 0x8600, 0x8800, 0x8A00, 0x8C00 },
};

bool bios_key_push(struct vm *vm, u16 code)
{
    u16 head = b16(vm, 0x1A), tail = b16(vm, 0x1C);
    u16 start = b16(vm, 0x80), end = b16(vm, 0x82);
    if (start < 0x1E || end > 0x100 || start >= end) {
        start = 0x1E;
        end = 0x3E;
    }
    u16 nt = tail + 2;
    if (nt >= end)
        nt = start;
    if (nt == head)
        return false;
    vm_wr16(vm, 0x400 + tail, code);
    w16(vm, 0x1C, nt);
    return true;
}

u16 bios_key_peek(struct vm *vm, bool remove)
{
    u16 head = b16(vm, 0x1A), tail = b16(vm, 0x1C);
    if (head == tail)
        return 0;
    u16 code = vm_rd16(vm, 0x400 + head);
    if (remove) {
        u16 start = b16(vm, 0x80), end = b16(vm, 0x82);
        if (start < 0x1E || end > 0x100 || start >= end) {
            start = 0x1E;
            end = 0x3E;
        }
        head += 2;
        if (head >= end)
            head = start;
        w16(vm, 0x1A, head);
    }
    return code;
}

static bool is_letter(u8 sc)
{
    return (sc >= 0x10 && sc <= 0x19) || (sc >= 0x1E && sc <= 0x26) || (sc >= 0x2C && sc <= 0x32);
}

static void process_scancode(struct vm *vm, u8 sc)
{
    u8 f1 = b8(vm, 0x17), f2 = b8(vm, 0x18), f3 = b8(vm, 0x96);
    bool e0 = f3 & 2;
    bool brk = sc & 0x80;
    u8 code = sc & 0x7F;
    f3 &= ~3;
    if (sc == 0xE0) {
        w8(vm, 0x96, f3 | 2);
        return;
    }
    if (sc == 0xE1) {
        w8(vm, 0x96, f3 | 1);
        vm->kbd.e1_count = 2;
        return;
    }
    if (vm->kbd.e1_count) {
        vm->kbd.e1_count--;
        w8(vm, 0x96, f3);
        return;                                 /* Pause: the sequence is swallowed */
    }
    switch (code) {
    case 0x2A:
    case 0x36:
        if (e0)
            break;                              /* fake shifts around grey keys */
        if (brk) f1 &= ~(code == 0x2A ? 2 : 1); else f1 |= code == 0x2A ? 2 : 1;
        goto flags;
    case 0x1D:
        if (e0) {
            if (brk) f3 &= ~4; else f3 |= 4;
        } else {
            if (brk) f2 &= ~1; else f2 |= 1;
        }
        f1 = ((f2 & 1) || (f3 & 4)) ? (f1 | 4) : (f1 & ~4);
        goto flags;
    case 0x38:
        if (e0) {
            if (brk) f3 &= ~8; else f3 |= 8;
        } else {
            if (brk) f2 &= ~2; else f2 |= 2;
        }
        f1 = ((f2 & 2) || (f3 & 8)) ? (f1 | 8) : (f1 & ~8);
        goto flags;
    case 0x3A:
        if (brk) f2 &= ~0x40; else if (!(f2 & 0x40)) { f2 |= 0x40; f1 ^= 0x40; }
        goto flags;
    case 0x45:
        if (brk) f2 &= ~0x20; else if (!(f2 & 0x20)) { f2 |= 0x20; f1 ^= 0x20; }
        goto flags;
    case 0x46:
        if (e0) {
            if (!brk) {                         /* Ctrl+Break */
                w8(vm, 0x71, 0x80);
                bios_key_push(vm, 0x0000);
                vm->dos.brk = true;
            }
            break;
        }
        if (brk) f2 &= ~0x10; else if (!(f2 & 0x10)) { f2 |= 0x10; f1 ^= 0x10; }
        goto flags;
    case 0x52:
        if (!brk && !(f1 & 0x0C))
            f1 ^= 0x80;
        break;
    default:
        break;
    }
    if (!brk && code < 0x59) {
        const struct keydef *k = &keys[code];
        u16 v;
        bool shift = f1 & 3, ctrl = f1 & 4, alt = f1 & 8;
        if (alt)
            v = k->a;
        else if (ctrl)
            v = k->c;
        else {
            bool s = shift;
            if (is_letter(code) && (f1 & 0x40))
                s = !s;
            if (!e0 && code >= 0x47 && code <= 0x53 && code != 0x4A && code != 0x4E && (f1 & 0x20))
                s = !s;
            v = s ? k->s : k->n;
        }
        if (e0) {
            /* grey keys: enhanced codes */
            if (code == 0x1C) v = ctrl ? 0xE00A : 0xE00D;
            else if (code == 0x35) v = 0xE02F;
            else if (code >= 0x47 && code <= 0x53 && !alt) {
                static const u8 ctl_grey[] = { 0x77, 0x8D, 0x84, 0, 0x73, 0, 0x74, 0, 0x75, 0x91, 0x76, 0x92, 0x93 };
                if (ctrl && ctl_grey[code - 0x47])
                    v = (ctl_grey[code - 0x47] << 8) | 0xE0;
                else
                    v = (code << 8) | 0xE0;
            } else if (code >= 0x47 && code <= 0x53 && alt) {
                v = (u16)((code + 0x50) << 8);
            }
        }
        if (v)
            bios_key_push(vm, v);
    }
    w8(vm, 0x96, f3);
    return;
flags:
    w8(vm, 0x17, f1);
    w8(vm, 0x18, f2);
    w8(vm, 0x96, f3);
}

void bios_int09_work(struct vm *vm)
{
    kmutex_lock(&vm->lock);
    u8 sc = kbd_read(vm, 0x60);
    kmutex_unlock(&vm->lock);
    process_scancode(vm, sc);
    vpic_eoi(vm, 1);
}

/* ------------------------------------------------------------------ fast IRQ path */
bool bios_irq_can_fast(struct vm *vm, int irq)
{
    if (irq == 0)
        return !int1c_hooked(vm);
    return true;
}

void bios_irq_fast(struct vm *vm, struct regs *r, int irq)
{
    (void)r;
    switch (irq) {
    case 0:
        bios_tick(vm);
        vpic_eoi(vm, 0);
        break;
    case 1:
        bios_int09_work(vm);
        break;
    case 8:
        kmutex_lock(&vm->lock);
        vm_out(vm, 0x70, 0x0C);
        vm_in(vm, 0x71);
        kmutex_unlock(&vm->lock);
        vpic_eoi(vm, 8);
        break;
    default:
        vpic_eoi(vm, irq);
        break;
    }
}

/* ------------------------------------------------------------------ INT 15h */
static int int15(struct vm *vm, struct regs *r)
{
    set_cf(r, false);
    switch (AH(r)) {
    case 0x4F:
        set_cf(r, true);
        return HLE_RET;
    case 0x24:
        switch (AL(r)) {
        case 0: vm_set_a20(vm, false); SET_AH(r, 0); break;
        case 1: vm_set_a20(vm, true); SET_AH(r, 0); break;
        case 2: SET_AL(r, vm->a20); SET_AH(r, 0); break;
        case 3: SET_BX(r, 3); SET_AH(r, 0); break;
        default: SET_AH(r, 0x86); set_cf(r, true); break;
        }
        return HLE_RET;
    case 0x84: {
        /* joystick: DX=0 switches in AL, DX=1 resistive inputs in AX BX CX DX */
        u16 v[4] = { 0, 0, 0, 0 };
        if (DX(r) == 0) {
            gameport_bios(vm, 0, v);
            SET_AL(r, (u8)v[0]);
        } else if (DX(r) == 1) {
            gameport_bios(vm, 1, v);
            SET_AX(r, v[0]);
            SET_BX(r, v[1]);
            SET_CX(r, v[2]);
            SET_DX(r, v[3]);
        } else {
            SET_AH(r, 0x86);
            set_cf(r, true);
        }
        return HLE_RET;
    }
    case 0x85:
    case 0x90:
    case 0x91:
        SET_AH(r, 0);
        return HLE_RET;
    case 0x86: {
        u64 now = vm_now(vm);
        if (!vm->wait_deadline) {
            u32 us = ((u32)CX(r) << 16) | DX(r);
            vm->wait_deadline = now + us_to_pit(us);
        }
        if (now < vm->wait_deadline && !vm_should_stop(vm))
            return HLE_RETRY;
        vm->wait_deadline = 0;
        SET_AH(r, 0);
        return HLE_RET;
    }
    case 0x87: {
        u32 gdt = LIN(ES(r), SI(r));
        u8 d[16];
        vm_read(vm, gdt + 0x10, d, 16);
        u32 src = d[2] | (d[3] << 8) | (d[4] << 16) | ((u32)d[7] << 24);
        u32 dst = d[10] | (d[11] << 8) | (d[12] << 16) | ((u32)d[15] << 24);
        u32 n = (u32)CX(r) * 2;
        if (src + n > 0x110000 || dst + n > 0x110000) {
            SET_AH(r, 0x03);
            set_cf(r, true);
            return HLE_RET;
        }
        u8 buf[512];
        while (n) {
            u32 k = MIN(n, (u32)sizeof buf);
            vm_read(vm, src, buf, k);
            vm_write(vm, dst, buf, k);
            src += k;
            dst += k;
            n -= k;
        }
        SET_AH(r, 0);
        return HLE_RET;
    }
    case 0x88:
        SET_AX(r, 0);                       /* extended memory belongs to the XMS driver */
        return HLE_RET;
    case 0xC0:
        r->v86_es = ROM_SEG;
        SET_BX(r, 0xE6F5);
        SET_AH(r, 0);
        return HLE_RET;
    default:
        SET_AH(r, 0x86);
        set_cf(r, true);
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ INT 16h */
static int int16(struct vm *vm, struct regs *r)
{
    u8 fn = AH(r);
    switch (fn) {
    case 0x00:
    case 0x10: {
        u16 k = bios_key_peek(vm, true);
        if (!k && b16(vm, 0x1A) == b16(vm, 0x1C))
            return vm_should_stop(vm) ? HLE_RET : HLE_RETRY;
        if (fn == 0x00) {
            if ((k & 0xFF) == 0xE0 && (k >> 8))
                k &= 0xFF00;
            else if ((k & 0xFF) == 0xE0)
                k = 0xE0;
        }
        SET_AX(r, k);
        return HLE_RET;
    }
    case 0x01:
    case 0x11: {
        u16 head = b16(vm, 0x1A), tail = b16(vm, 0x1C);
        if (head == tail) {
            set_zf(r, true);
            /* a program polling the keyboard in a loop: give the host a moment */
            thread_yield();
            return HLE_RET;
        }
        u16 k = vm_rd16(vm, 0x400 + head);
        if (fn == 0x01 && (k & 0xFF) == 0xE0 && (k >> 8))
            k &= 0xFF00;
        SET_AX(r, k);
        set_zf(r, false);
        return HLE_RET;
    }
    case 0x02:
        SET_AL(r, b8(vm, 0x17));
        return HLE_RET;
    case 0x12: {
        u8 f2 = b8(vm, 0x18), f3 = b8(vm, 0x96);
        u8 hi = (f2 & 1) | ((f2 & 2) << 0) | ((f3 & 4) ? 4 : 0) | ((f3 & 8) ? 8 : 0) | (f2 & 0xF0);
        SET_AL(r, b8(vm, 0x17));
        SET_AH(r, hi);
        return HLE_RET;
    }
    case 0x03:
        return HLE_RET;
    case 0x05:
        SET_AL(r, bios_key_push(vm, CX(r)) ? 0 : 1);
        return HLE_RET;
    case 0x09:
        SET_AL(r, 0x30);
        return HLE_RET;
    case 0x0A:
        SET_BX(r, 0x41AB);
        return HLE_RET;
    default:
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ INT 1Ah */
static u8 bcd(u32 v) { return ((v / 10) << 4) | (v % 10); }

static int int1a(struct vm *vm, struct regs *r)
{
    struct datetime dt;
    switch (AH(r)) {
    case 0x00: {
        u32 t = b32(vm, 0x6C);
        SET_CX(r, t >> 16);
        SET_DX(r, t & 0xFFFF);
        SET_AL(r, b8(vm, 0x70));
        w8(vm, 0x70, 0);
        return HLE_RET;
    }
    case 0x01:
        w32(vm, 0x6C, ((u32)CX(r) << 16) | DX(r));
        w8(vm, 0x70, 0);
        return HLE_RET;
    case 0x02:
        unix_to_datetime(time_unix() + vm->dos.time_adjust_s, &dt);
        SET_CH(r, bcd(dt.hour));
        SET_CL(r, bcd(dt.minute));
        SET_DH(r, bcd(dt.second));
        SET_DL(r, 0);
        set_cf(r, false);
        return HLE_RET;
    case 0x04:
        unix_to_datetime(time_unix() + vm->dos.time_adjust_s, &dt);
        SET_CH(r, bcd(dt.year / 100));
        SET_CL(r, bcd(dt.year % 100));
        SET_DH(r, bcd(dt.month));
        SET_DL(r, bcd(dt.day));
        set_cf(r, false);
        return HLE_RET;
    case 0x03:
    case 0x05:
        set_cf(r, false);
        return HLE_RET;
    case 0xB1:
        SET_AH(r, 0x81);
        set_cf(r, true);
        return HLE_RET;
    default:
        set_cf(r, true);
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ dispatch */
int bios_int(struct vm *vm, struct regs *r, u8 vec)
{
    switch (vec) {
    case 0x00: {
        const char *msg = "\r\nDivide overflow\r\n";
        dos_con_write(vm, (const u8 *)msg, strlen(msg));
        vm_log(vm, "divide overflow, program terminated");
        if (vm->hle_mode == MODE_STUB) {
            /* drop the exception frame */
            vpop16(vm, r);
            vpop16(vm, r);
            vpop16(vm, r);
        }
        dos_terminate(vm, r, 0xFF, 0, 0);
        return HLE_NORET;
    }
    case 0x02:
    case 0x05:
        return HLE_RET;
    case 0x06:
        vm_crash(vm, r, "invalid opcode");
        return HLE_NORET;
    case 0x08:
        bios_tick(vm);
        if (int1c_hooked(vm)) {
            vm_make_frame(vm, r);
            /* call the user's INT 1Ch; it returns to the continuation stub */
            u32 f = vm_get_flags(vm, r);
            vpush16(vm, r, (u16)f);
            vpush16(vm, r, ROM_SEG);
            vpush16(vm, r, STUB_OFF + SV_INT8_CONT * 4);
            u32 v = vm_rd32(vm, 0x1C * 4);
            r->cs = v >> 16;
            r->eip = v & 0xFFFF;
            vm->vif = false;
            return HLE_NORET;
        }
        vpic_eoi(vm, 0);
        return irq_return(vm, r);
    case 0x09:
        bios_int09_work(vm);
        return irq_return(vm, r);
    case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        vpic_eoi(vm, vec - 8);
        return irq_return(vm, r);
    case 0x70:
        bios_irq_fast(vm, r, 8);
        return irq_return(vm, r);
    case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        vpic_eoi(vm, vec - 0x70 + 8);
        return irq_return(vm, r);
    case 0x11:
        SET_AX(r, b16(vm, 0x10));
        return HLE_RET;
    case 0x12:
        SET_AX(r, b16(vm, 0x13));
        return HLE_RET;
    case 0x13:
        if (DL(r) < 0x80 && AH(r) != 0x0D)
            return bios_int13_floppy(vm, r);    /* diskette drives: diskbios.c */
        if (AH(r) == 0x00 || AH(r) == 0x0D) {
            SET_AH(r, 0);
            set_cf(r, false);
        } else if (AH(r) == 0x15) {
            SET_AH(r, 0);
            set_cf(r, false);
        } else {
            SET_AH(r, 0x01);
            set_cf(r, true);
        }
        w8(vm, 0x41, AH(r));
        return HLE_RET;
    case 0x14:
        SET_AX(r, 0x8000);
        return HLE_RET;
    case 0x15:
        return int15(vm, r);
    case 0x16:
        return int16(vm, r);
    case 0x17:
        SET_AH(r, 0x30);
        return HLE_RET;
    case 0x18:
        vm_terminate(vm, 0, "the program called INT 18h (no ROM BASIC)");
        return HLE_NORET;
    case 0x19:
        vm_terminate(vm, 0, "the program rebooted the machine");
        return HLE_NORET;
    case 0x1A:
        return int1a(vm, r);
    case 0x1B:
        w8(vm, 0x71, 0x80);
        return HLE_RET;
    default:
        return HLE_RET;
    }
}
