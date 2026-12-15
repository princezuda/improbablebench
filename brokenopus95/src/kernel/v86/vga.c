/*
 * Virtual VGA: registers, the four-plane video memory and how the guest
 * reaches it.
 *
 * Video memory is four 64 KB planes. How CPU accesses map onto them is set
 * by the sequencer and graphics controller exactly as on the hardware (map
 * mask, write modes 0-3, read modes 0-1, latches, set/reset, rotate and
 * logical function, bit mask, odd/even and chain-4 addressing), and that
 * full model runs for every access made while the window is trapped.
 *
 * Trapping every access would make the common layouts crawl, so whenever
 * the register state reduces to a plain byte store the window is mapped
 * straight into the VM instead:
 *   chain-4 (mode 13h)      a linear 64 KB shadow, byte x = plane x&3 at x>>2
 *   odd/even (text, CGA)    a linear shadow, byte a = plane a&1 at a&~1
 *   one plane, write mode 0 that plane's pages themselves (Mode X, EGA
 *                           sprite code, Wolfenstein's column drawing)
 * Shadows are folded back into the planes (dirty pages only, found through
 * the PTE dirty bits) before a frame is rendered and whenever the register
 * state stops qualifying, so the planar model is always the truth. Every
 * write also marks the 4 KB page of plane memory it went to (mem_dirty), and
 * a frame is drawn again only if a register that shows changed or the
 * program wrote a page the last frame showed: a game drawing into the page
 * it is not displaying costs no frames until it flips.
 *
 * Chain-4 note: the planes hold chained pixel x at offset x>>2, so the CRTC
 * reads a chained screen at the unscaled address counter; doubleword mode
 * is interpreted with that in mind (see vgarender.c).
 */
#include "vm.h"

static inline u8 ror8(u8 v, int n) { n &= 7; return n ? (u8)((v >> n) | (v << (8 - n))) : v; }
static inline u8 *PL(struct vvga *g, int p) { return g->planes + p * 0x10000; }

static u32 frame_of(void *va) { return vmm_translate(kernel_pd, (u32)va) & ~0xFFFu; }

int vga_init_vm(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    g->planes = vmalloc(0x40000);
    g->c4 = vmalloc(0x10000);
    g->oe = vmalloc(0x10000);
    if (!g->planes || !g->c4 || !g->oe)
        return -ERROR_NOT_ENOUGH_MEMORY;
    memset(g->planes, 0, 0x40000);
    memset(g->c4, 0, 0x10000);
    memset(g->oe, 0, 0x10000);
    for (int i = 0; i < 64; i++)
        g->plane_fr[i] = frame_of(g->planes + i * 4096);
    for (int i = 0; i < 16; i++) {
        g->c4_fr[i] = frame_of(g->c4 + i * 4096);
        g->oe_fr[i] = frame_of(g->oe + i * 4096);
    }
    for (int pg = 0xA0; pg < 0xC0; pg++)
        vm->ptype[pg] = PG_VGA;
    g->misc = 0x67;
    g->pel_mask = 0xFF;
    g->attr_idx = 0x20;
    g->vga_enable = 1;
    g->map = -1;
    g->pal_dirty = true;
    g->dirty = true;
    return 0;
}

void vga_free_vm(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    vfree(g->planes);
    vfree(g->c4);
    vfree(g->oe);
    if (g->svga)
        vfree(g->svga);
    kfree(g->svga_fr);
    kfree(g->rast);
    g->rast = NULL;
    g->planes = g->c4 = g->oe = g->svga = NULL;
}

void vga_mark_dirty(struct vm *vm) { vm->vga.dirty = true; }

/* ------------------------------------------------------------------ window */
static void window(struct vvga *g, u32 *base, u32 *len)
{
    switch ((g->gc[6] >> 2) & 3) {
    case 0: *base = 0xA0000; *len = 0x20000; break;
    case 1: *base = 0xA0000; *len = 0x10000; break;
    case 2: *base = 0xB0000; *len = 0x8000; break;
    default: *base = 0xB8000; *len = 0x8000; break;
    }
}

bool vga_mem_decoded(struct vm *vm, u32 lin)
{
    struct vvga *g = &vm->vga;
    if (g->vbe)
        return lin >= 0xA0000 && lin < 0xB0000;
    if (!(g->misc & 2))
        return false;
    u32 b, l;
    window(g, &b, &l);
    return lin >= b && lin < b + l;
}

/* ------------------------------------------------------------------ shadows */
static void c4_to_planes(struct vvga *g, int page)
{
    const u8 *s = g->c4 + page * 4096;
    u32 x0 = page * 4096;
    for (u32 i = 0; i < 4096; i += 4) {
        u32 o = (x0 + i) >> 2;
        PL(g, 0)[o] = s[i];
        PL(g, 1)[o] = s[i + 1];
        PL(g, 2)[o] = s[i + 2];
        PL(g, 3)[o] = s[i + 3];
    }
}

static void planes_to_c4(struct vvga *g)
{
    for (u32 o = 0; o < 0x4000; o++) {
        g->c4[o * 4] = PL(g, 0)[o];
        g->c4[o * 4 + 1] = PL(g, 1)[o];
        g->c4[o * 4 + 2] = PL(g, 2)[o];
        g->c4[o * 4 + 3] = PL(g, 3)[o];
    }
}

static void oe_to_planes(struct vvga *g, int page)
{
    const u8 *s = g->oe + page * 4096;
    u32 a0 = page * 4096;
    for (u32 i = 0; i < 4096; i += 2) {
        PL(g, 0)[a0 + i] = s[i];
        PL(g, 1)[a0 + i] = s[i + 1];
    }
}

static void planes_to_oe(struct vvga *g)
{
    for (u32 a = 0; a < 0x10000; a += 2) {
        g->oe[a] = PL(g, 0)[a];
        g->oe[a + 1] = PL(g, 1)[a];
    }
}

/* fold the shadow pages the guest (or the kernel) wrote into the planes */
void vga_sync_shadows(struct vm *vm, bool all)
{
    struct vvga *g = &vm->vga;
    bool cur = vm->pt && (read_cr3() & ~0xFFFu) == vm->pd_phys;
    if (g->map == MAP_CHAIN4 && g->c4_live) {
        u32 kd = __atomic_exchange_n(&g->kdirty_c4, 0, __ATOMIC_SEQ_CST);
        u32 npg = g->win_len >> 12;
        for (u32 i = 0; i < 16; i++) {
            bool d = all || (kd & (1u << i));
            if (i < npg && vm->pt) {
                u32 pg = (g->win_lin >> 12) + i;
                if (vm->pt[pg] & PTE_D) {
                    vm->pt[pg] &= ~PTE_D;
                    if (cur)
                        invlpg(pg << 12);
                    d = true;
                }
            }
            if (d) {
                c4_to_planes(g, i);
                g->mem_dirty |= 1u << (i >> 2);
            }
        }
    } else if (g->map == MAP_ODDEVEN && g->oe_live) {
        u32 kd = __atomic_exchange_n(&g->kdirty_oe, 0, __ATOMIC_SEQ_CST);
        u32 npg = g->win_len >> 12;
        for (u32 i = 0; i < 16; i++) {
            bool d = all || (kd & (1u << i));
            if (i < npg && vm->pt) {
                u32 pg = (g->win_lin >> 12) + i;
                if (vm->pt[pg] & PTE_D) {
                    vm->pt[pg] &= ~PTE_D;
                    if (cur)
                        invlpg(pg << 12);
                    d = true;
                }
            }
            if (d) {
                oe_to_planes(g, i);
                g->mem_dirty |= 1u << i;
            }
        }
    } else if ((g->map == MAP_PLANE || g->map == MAP_SVGA) && vm->pt) {
        u32 npg = g->win_len >> 12;
        for (u32 i = 0; i < npg; i++) {
            u32 pg = (g->win_lin >> 12) + i;
            if (vm->pt[pg] & PTE_D) {
                vm->pt[pg] &= ~PTE_D;
                if (cur)
                    invlpg(pg << 12);
                if (g->map == MAP_SVGA)
                    g->dirty = true;
                else
                    g->mem_dirty |= 1u << i;
            }
        }
    }
}

static int compute_map(struct vm *vm, int *plane)
{
    struct vvga *g = &vm->vga;
    *plane = 0;
    if (g->vbe)
        return MAP_SVGA;
    if (!(g->misc & 2))
        return MAP_TRAP;
    u32 b, l;
    window(g, &b, &l);
    bool simple = (g->gc[5] & 0x0B) == 0 && (g->gc[3] & 0x1F) == 0 && g->gc[8] == 0xFF;
    if (!simple)
        return MAP_TRAP;
    u8 mm = g->seq[2] & 0xF, sre = g->gc[1] & 0xF;
    if (g->seq[4] & 8) {
        if (mm == 0xF && !sre && l <= 0x10000)
            return MAP_CHAIN4;
        return MAP_TRAP;
    }
    bool w_oe = !(g->seq[4] & 4), r_oe = (g->gc[5] & 0x10) != 0;
    if (w_oe && r_oe) {
        if (mm == 3 && !(sre & 3) && !(g->gc[4] & 2) && l <= 0x10000)
            return MAP_ODDEVEN;
        return MAP_TRAP;
    }
    if (!w_oe && !r_oe && mm && !(mm & (mm - 1)) && !(sre & mm) && l <= 0x10000) {
        int p = __builtin_ctz(mm);
        if ((g->gc[4] & 3) == p || g->mapmask_newer) {
            *plane = p;
            return MAP_PLANE;
        }
    }
    return MAP_TRAP;
}

void vga_update_map(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    if (!vm->pt)
        return;
    int p;
    int m = compute_map(vm, &p);
    u32 base, len;
    if (m == MAP_SVGA) {
        base = 0xA0000;
        len = 0x10000;
    } else {
        window(g, &base, &len);
    }
    if (m == g->map && p == g->map_plane && base == g->win_lin && len == g->win_len &&
        (m != MAP_SVGA || g->map_bank == g->vbe_bank))
        return;
    if (m == MAP_PLANE && g->map == MAP_PLANE && base == g->win_lin && len == g->win_len) {
        /* Another plane through the same window: Mode X code switching the
         * map mask for every column (Wolfenstein's renderer) or every pixel
         * (its fizzle fade, Pickle Wars' dissolve). Only the pages the program
         * touched since the last switch are repointed; the others are
         * unmapped and come back one at a time when touched (vga_plane_fault),
         * so a switch costs what the program uses, not the whole window. */
        u32 npg = len >> 12, first = base >> 12;
        for (u32 i = 0; i < npg; i++) {
            u32 pte = vm->pt[first + i];
            if (!(pte & PTE_P))
                continue;
            if (pte & PTE_D)
                g->mem_dirty |= 1u << i;
            vm_set_pte(vm, first + i, (pte & PTE_A) ? g->plane_fr[p * 16 + i] : 0, PTE_W | PTE_U);
        }
        g->map_plane = p;
        return;
    }
    /* leaving a shadow: everything it holds goes back to the planes */
    if (g->map == MAP_CHAIN4 && g->c4_live)
        vga_sync_shadows(vm, true);
    else if (g->map == MAP_ODDEVEN && g->oe_live)
        vga_sync_shadows(vm, true);
    else
        vga_sync_shadows(vm, false);
    g->c4_live = g->oe_live = false;
    if (m == MAP_CHAIN4) {
        planes_to_c4(g);
        g->c4_live = true;
        g->kdirty_c4 = 0;
    } else if (m == MAP_ODDEVEN) {
        planes_to_oe(g);
        g->oe_live = true;
        g->kdirty_oe = 0;
    }
    for (u32 pg = 0xA0; pg < 0xC0; pg++)
        vm_set_pte(vm, pg, 0, 0);
    u32 npg = len >> 12, first = base >> 12;
    for (u32 i = 0; i < npg && m != MAP_TRAP; i++) {
        u32 fr = 0;
        switch (m) {
        case MAP_CHAIN4: fr = g->c4_fr[i]; break;
        case MAP_ODDEVEN: fr = g->oe_fr[i]; break;
        case MAP_PLANE: fr = g->plane_fr[p * 16 + i]; break;
        case MAP_SVGA: {
            u32 idx = g->vbe_bank * 16 + i;
            fr = g->svga_fr && idx < g->svga_pages ? g->svga_fr[idx] : 0;
            break;
        }
        }
        if (fr)
            vm_set_pte(vm, first + i, fr, PTE_W | PTE_U);
    }
    g->map = m;
    g->map_plane = p;
    g->map_bank = g->vbe_bank;
    g->win_lin = base;
    g->win_len = len;
}

/* a page of the window, left unmapped by a plane switch, is touched: map it
 * to the current plane and let the instruction run again */
bool vga_plane_fault(struct vm *vm, u32 addr)
{
    struct vvga *g = &vm->vga;
    if (g->map != MAP_PLANE || addr < g->win_lin || addr >= g->win_lin + g->win_len || !vm->pt)
        return false;
    u32 pg = addr >> 12;
    if (vm->pt[pg] & PTE_P)
        return false;
    vm_set_pte(vm, pg, g->plane_fr[g->map_plane * 16 + ((addr - g->win_lin) >> 12)], PTE_W | PTE_U);
    return true;
}

/* ------------------------------------------------------------------ memory access */
static u8 planar_read(struct vvga *g, u32 off)
{
    u32 po;
    int plane = 0;
    bool c4 = g->seq[4] & 8;
    bool oe = (g->gc[5] & 0x10) != 0;
    if (c4) {
        po = off >> 2;
        plane = off & 3;
    } else if (oe) {
        po = off & ~1u;
        plane = (g->gc[4] & 2) | (off & 1);
    } else {
        po = off;
    }
    po &= 0xFFFF;
    g->latch[0] = PL(g, 0)[po];
    g->latch[1] = PL(g, 1)[po];
    g->latch[2] = PL(g, 2)[po];
    g->latch[3] = PL(g, 3)[po];
    if (g->gc[5] & 8) {
        u8 cc = g->gc[2] & 0xF, dc = g->gc[7] & 0xF, res = 0xFF;
        for (int p = 0; p < 4; p++)
            if (dc & (1 << p))
                res &= (cc & (1 << p)) ? g->latch[p] : (u8)~g->latch[p];
        return res;
    }
    if (c4 || oe)
        return g->latch[plane];
    return g->latch[g->gc[4] & 3];
}

static void planar_write(struct vvga *g, u32 off, u8 val)
{
    u32 po;
    u8 en;
    if (g->seq[4] & 8) {
        po = off >> 2;
        en = 1 << (off & 3);
    } else if (!(g->seq[4] & 4)) {
        po = off & ~1u;
        en = (off & 1) ? 0xA : 0x5;
    } else {
        po = off;
        en = 0xF;
    }
    po &= 0xFFFF;
    en &= g->seq[2] & 0xF;
    if (!en)
        return;
    u8 mode = g->gc[5] & 3, func = (g->gc[3] >> 3) & 3, bm = g->gc[8];
    u8 sr = g->gc[0], sre = g->gc[1];
    u8 v = (mode == 0 || mode == 3) ? ror8(val, g->gc[3] & 7) : val;
    for (int p = 0; p < 4; p++) {
        if (!(en & (1 << p)))
            continue;
        u8 d, mask = bm, l = g->latch[p];
        switch (mode) {
        case 0:
            d = (sre & (1 << p)) ? ((sr & (1 << p)) ? 0xFF : 0) : v;
            break;
        case 1:
            PL(g, p)[po] = l;
            continue;
        case 2:
            d = (val & (1 << p)) ? 0xFF : 0;
            break;
        default:
            d = (sr & (1 << p)) ? 0xFF : 0;
            mask = v & bm;
            break;
        }
        switch (func) {
        case 1: d &= l; break;
        case 2: d |= l; break;
        case 3: d ^= l; break;
        }
        PL(g, p)[po] = (d & mask) | (l & ~mask);
    }
}

u8 vga_mem_read(struct vm *vm, u32 lin)
{
    struct vvga *g = &vm->vga;
    if (!vga_mem_decoded(vm, lin))
        return 0xFF;
    if (g->vbe) {
        u32 a = g->vbe_bank * 0x10000 + (lin - 0xA0000);
        return a < g->svga_pages * 4096 ? g->svga[a] : 0xFF;
    }
    u32 b, l;
    window(g, &b, &l);
    u32 off = (lin - b) & 0xFFFF;
    if (g->map == MAP_CHAIN4 && g->c4_live)
        return g->c4[off];
    if (g->map == MAP_ODDEVEN && g->oe_live)
        return g->oe[off];
    return planar_read(g, off);
}

void vga_mem_write(struct vm *vm, u32 lin, u8 v)
{
    struct vvga *g = &vm->vga;
    if (!vga_mem_decoded(vm, lin))
        return;
    if (g->vbe) {
        g->dirty = true;
        u32 a = g->vbe_bank * 0x10000 + (lin - 0xA0000);
        if (a < g->svga_pages * 4096)
            g->svga[a] = v;
        return;
    }
    u32 b, l;
    window(g, &b, &l);
    u32 off = (lin - b) & 0xFFFF;
    g->mem_dirty |= 1u << ((g->seq[4] & 8) ? off >> 14 : off >> 12);
    if (g->map == MAP_CHAIN4 && g->c4_live) {
        g->c4[off] = v;
        __atomic_fetch_or(&g->kdirty_c4, 1u << (off >> 12), __ATOMIC_SEQ_CST);
        return;
    }
    if (g->map == MAP_ODDEVEN && g->oe_live) {
        g->oe[off] = v;
        __atomic_fetch_or(&g->kdirty_oe, 1u << (off >> 12), __ATOMIC_SEQ_CST);
        return;
    }
    planar_write(g, off, v);
}

/* ------------------------------------------------------------------ timing */
void vga_timing(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    u8 *c = g->crtc;
    u32 htotal = c[0] + 5;
    u32 cw = (g->seq[1] & 1) ? 8 : 9;
    u32 dot = ((g->misc >> 2) & 3) == 1 ? 28322000 : 25175000;
    if (g->seq[1] & 8)
        dot /= 2;
    u32 vt = c[6] | ((c[7] & 1) << 8) | ((c[7] & 0x20) << 4);
    vt += 2;
    if (vt < 100)
        vt = 449;
    u64 line_dots = (u64)htotal * cw;
    u64 frame = udiv64((u64)PIT_HZ * line_dots * vt, dot, NULL);
    if (frame < PIT_HZ / 200)
        frame = PIT_HZ / 70;
    if (frame > PIT_HZ / 20)
        frame = PIT_HZ / 70;
    g->frame_ticks = frame;
    g->line_ticks_x256 = (u32)udiv64(frame * 256, vt, NULL);
    g->vtotal = vt;
    g->vrs = c[0x10] | ((c[7] & 4) << 6) | ((c[7] & 0x80) << 2);
    g->vre = c[0x11] & 0x0F;
    g->vde = (c[0x12] | ((c[7] & 2) << 7) | ((c[7] & 0x40) << 3)) + 1;
    if (vm->sh)
        vm->sh->refresh_hz = (u32)udiv64(PIT_HZ, frame, NULL);
    /* new timing, new frame grid: the next look takes the registers as they
     * are, and no retrace is owed to a poller */
    g->lat_ks = g->lat_kp = ~0ull;
    g->beam_at = g->beam_lag = 0;
}

/*
 * The CRTC reads the start address once a frame, at the start of vertical
 * retrace, and the pel panning in force is the one set before the frame's
 * first scanline. Games rely on that to scroll without tearing: Keen and
 * Wolfenstein write the start address (two separate byte registers) while
 * the old frame is still being scanned and the panning during the retrace,
 * and the picture changes only at those two points. Frames are rendered
 * whenever the host asks, so the values as of those moments are kept here:
 * before either register changes and before a frame is rendered, every
 * retrace (frame start) that has passed since the last look takes the
 * register's current value, which is the value it held at that moment.
 */
void vga_latch(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    if (!g->frame_ticks)
        vga_timing(vm);
    /* the retraces and frame starts the program sees (vga_beam_now): one
     * shown late after a stall still latches what it set before it */
    u64 now = vga_beam_now(vm), f = g->frame_ticks;
    u64 off = udiv64((u64)g->vrs * g->line_ticks_x256, 256, NULL);
    u64 ks = now >= off ? udiv64(now - off, f, NULL) + 1 : 0;
    if (ks != g->lat_ks) {
        g->lat_ks = ks;
        u16 st = ((u16)g->crtc[0x0C] << 8) | g->crtc[0x0D];
        if (st != g->lat_start)
            vm->flips++;
        g->lat_start = st;
    }
    u64 kp = udiv64(now, f, NULL) + 1;
    if (kp != g->lat_kp) {
        g->lat_kp = kp;
        g->lat_pel = g->attr[0x13];
    }
}

/* Which bits of the status does the loop reading it look at, and does it
 * loop until they are set? The instructions after the read say: TEST or AND
 * with an immediate, then a JZ or JNZ. Unknown code looks at everything. */
static u8 poll_mask(struct vm *vm, bool *wait_set)
{
    *wait_set = false;
    if (!vm->io_len)
        return 0xFF;
    u32 at = vm->io_lin + vm->io_len;
    u8 b[5];
    for (int i = 0; i < 5; i++) {
        u8 *p = vm_ptr(vm, at + i);
        if (!p)
            return 0xFF;
        b[i] = *p;
    }
    u8 mask;
    int n;
    if (b[0] == 0xA8 || b[0] == 0x24) {         /* TEST AL, imm8 / AND AL, imm8 */
        mask = b[1];
        n = 2;
    } else if (b[0] == 0xF6 && b[1] == 0xC0) {  /* TEST AL, imm8 (long form) */
        mask = b[2];
        n = 3;
    } else {
        return 0xFF;
    }
    *wait_set = b[n] == 0x74 && (s8)b[n + 1] < 0;     /* JZ back: loops while clear */
    return mask;
}

/* ceil(a * b / 256) and floor(a * 256 / b), the beam's line arithmetic */
static inline u64 line_start(struct vvga *g, u64 line) { return udiv64(line * g->line_ticks_x256 + 255, 256, NULL); }
static inline u64 hblank_start(struct vvga *g, u64 line)
{
    return udiv64(line * g->line_ticks_x256 * 100 + (u64)g->line_ticks_x256 * 80 + 25599, 25600, NULL);
}

/* the next change of the display enable bit after time t: the horizontal
 * retrace of t's line, the next line's display, or the next frame's first
 * line after the vertical blanking */
static u64 next_de_change(struct vvga *g, u64 t)
{
    u64 pos;
    u64 fr = udiv64(t, g->frame_ticks, &pos);
    u64 f0 = fr * g->frame_ticks;
    u32 line = (u32)udiv64(pos * 256, g->line_ticks_x256, NULL);
    if (line >= g->vde)
        return f0 + g->frame_ticks;
    u64 hb = f0 + hblank_start(g, line);
    if (t < hb)
        return hb;
    if (line + 1 >= g->vde)
        return f0 + g->frame_ticks;
    return f0 + line_start(g, line + 1);
}

/* how long (frames) the polling program's beam may run behind the real one
 * and a pause in its polling may last (the host held it up). A loop that
 * was polling continuously when the pause came (the same read, twice or
 * more in a row) lost the CPU rather than did work: its pause and its beam
 * may be up to VM_CATCHUP_MS behind, so a stall of the whole machine costs
 * it no retrace either. */
#define BEAM_HOLD 4

static u64 beam_hold(struct vvga *g)
{
    u64 h = BEAM_HOLD * g->frame_ticks, c = ms_to_pit(VM_CATCHUP_MS);
    return g->beam_polling && c > h ? c : h;
}

/* the beam the program sees is never ahead of what channel 0 reads while
 * the timer ticks it missed are caught up (vm_timer_now), so a program that
 * times the beam with the PIT finds the two agreeing */
static u64 beam_valid_lag(struct vm *vm, u64 now)
{
    struct vvga *g = &vm->vga;
    u64 lag = 0;
    if (g->beam_lag && g->frame_ticks && now - g->beam_at < beam_hold(g) && g->beam_lag <= now)
        lag = g->beam_lag;
    u64 t = now - vm_timer_now(vm, now);
    return lag > t ? lag : t;
}

/* the beam's time as the program polling the status sees it (see
 * input_status1); the palette log and the CRTC latches use it too, so a
 * split lands on the scanline the program counted to and a start address
 * set before a retrace it was shown late is in force after it */
u64 vga_beam_now(struct vm *vm)
{
    u64 now = vm_now(vm);
    return now - beam_valid_lag(vm, now);
}

/* how far behind the machine the beam is (see vm_owed_lag) */
u64 vga_owed_lag(struct vm *vm, u64 now)
{
    struct vvga *g = &vm->vga;
    if (g->beam_lag && g->frame_ticks && now - g->beam_at < beam_hold(g) && g->beam_lag <= now)
        return g->beam_lag;
    return 0;
}

/*
 * Input status 1: the vertical retrace (bit 3) and display enable (bit 0).
 *
 * The beam runs on the host's clock, but a program polling it runs when the
 * host lets it: the VM thread loses the CPU for a millisecond to another
 * thread, a trap costs tens of microseconds, and the retrace pulse lasts two
 * scanlines (64 us) and the horizontal retrace 6 us. A loop that misses
 * them waits a whole frame for the next pulse (the frame rate halves), or
 * counts a scanline short (a palette split counted down the screen by the
 * display enable bit lands lower every time it misses one: Lemmings' level
 * preview). So while the same loop keeps polling, the beam as it is shown
 * never passes an event the loop watches unseen: when the beam has gone past
 * a whole retrace pulse (a loop testing bit 3) or past more than one change
 * of display enable (a loop testing bit 0) since the last poll, the poll
 * sees the beam just inside the first of them instead, and the beam the
 * program sees runs that much behind the real one from then on (beam_lag):
 * what it does next happens, as far as the program can tell, right after
 * the event, and the palette log places its changes on the program's own
 * scanlines. A loop that waits for the retrace to begin catches up with the
 * real beam at once whenever no pulse lies between (it sees the bit clear
 * either way); a scanline counter catches up a change per poll, and it polls
 * many times per scanline. After a pause of BEAM_HOLD frames, or from
 * another loop, the beam is the real one.
 *
 * The same holds when the whole machine stalled (the host stopped the
 * guest for tens of milliseconds): a loop that was polling when it stopped
 * may lag up to VM_CATCHUP_MS (beam_hold), and every pulse that passed is
 * shown in turn, each from its start, so a program counting retraces loses
 * none; and while the timer ticks the stall took are being caught up the
 * beam does not run ahead of them (beam_valid_lag).
 */
static u8 input_status1(struct vm *vm)
{
    struct vvga *g = &vm->vga;
    vm->beam_tick = ticks;
    if (!g->frame_ticks)
        vga_timing(vm);
    u64 F = g->frame_ticks;
    u32 vrlen = (g->vre - (g->vrs & 0xF)) & 0xF;
    if (!vrlen)
        vrlen = 16;
    u64 now = vm_now(vm);
    bool wait_set;
    u8 mask = poll_mask(vm, &wait_set);
    u64 hold = beam_hold(g);
    bool same = g->beam_at && now - g->beam_at < hold && vm->io_lin - g->beam_ip + 32 <= 64 &&
                g->beam_lag < hold &&
                g->beam_lag <= now;
    /* never ahead of the timer the program is still being given */
    u64 tnow = vm_timer_now(vm, now);
    u64 t = g->beam_at && tnow < g->beam_prev ? g->beam_prev : tnow;
    if (same) {
        u64 prev = g->beam_prev;
        u64 pulse = line_start(g, vrlen);
        u64 off = line_start(g, g->vrs);
        /* how far the beam may be shown on: a loop waiting for the retrace,
         * or counting display enable changes, may catch up with the real
         * beam; anything else keeps the beam where the program believes it */
        u64 target = (mask & 1) || ((mask & 8) && wait_set) ? tnow : now - g->beam_lag;
        if (target > tnow)
            target = tnow;
        if (target < prev)
            target = prev;
        t = target;
        if (mask & 8) {
            /* the first retrace pulse after the last poll: if it began since,
             * it is seen from its start (it passed whole, or a loop waiting
             * for it would see only its end and time it short) */
            u64 k = prev >= off ? udiv64(prev - off, F, NULL) + 1 : 0;
            u64 ps = k * F + off;
            if (ps > prev && (ps + pulse <= t || (wait_set && ps < t))) {
                if (now - ps > 2 * F)
                    g->vr_caught_up++;          /* shown well after it happened */
                t = ps + 1;                     /* the whole pulse still to come */
            }
        }
        if (mask & 1) {
            u64 c1 = next_de_change(g, prev);
            if (c1 <= t) {
                u64 c2 = next_de_change(g, c1);
                if (c2 <= t)
                    t = c1 + 1;                 /* just past the first change */
            }
        }
    }
    g->beam_polling = same && vm->io_lin == g->beam_ip && g->poll_n >= 2;
    g->beam_lag = now - t;
    g->beam_prev = t;
    g->beam_at = now;
    g->beam_ip = vm->io_lin;
    u64 pos;
    udiv64(t, F, &pos);
    u32 line = (u32)udiv64(pos * 256, g->line_ticks_x256 ? g->line_ticks_x256 : 256, NULL);
    bool vr = line >= g->vrs && line < g->vrs + vrlen;
    if (vr && !g->vr_last)
        vm->retraces++;
    g->vr_last = vr;
    /* display enable: off during vertical blanking and the horizontal retrace */
    u64 lpos = pos * 256 - (u64)line * g->line_ticks_x256;
    bool hblank = lpos * 100 >= (u64)g->line_ticks_x256 * 80;
    bool de_off = line >= g->vde || hblank;
    u8 v = (de_off ? 1 : 0) | (vr ? 8 : 0);
    /* a program spinning on the retrace bit: let the host have the CPU until
     * shortly before the next retrace instead of burning it on traps */
    if (vm->io_lin == g->poll_ip) {
        if (++g->poll_n > 32 && !vr && line < g->vrs && (mask == 0xFF || !(mask & 1)) && g->beam_lag < F) {
            /* wake well before the pulse: a sleep can run long when the host
             * is busy (a pulse missed meanwhile is still shown, above) */
            u32 left = (u32)udiv64((u64)(g->vrs - line) * g->line_ticks_x256, 256, NULL);
            u32 ms = pit_to_ms(left);
            if (ms >= 8)
                vm->io_sleep = ms - 6;
        }
    } else {
        g->poll_ip = vm->io_lin;
        g->poll_n = 0;
    }
    return v;
}

/* ------------------------------------------------------------------ ports */
static bool mono(struct vvga *g) { return !(g->misc & 1); }

/* two frames' changes are the same split: the same entries set to the same
 * colours, in the same order (a fade or a colour cycle changes the values) */
static bool same_split(const struct rastev *a, u32 na, const struct rastev *b, u32 nb)
{
    if (na != nb || !na)
        return false;
    for (u32 i = 0; i < na; i++)
        if (a[i].idx != b[i].idx || memcmp(a[i].rgb, b[i].rgb, 3))
            return false;
    return true;
}

#define RAST_KEEP 4             /* frames a split is shown without a newer one */

/* a DAC entry is about to change: log it if the beam is in the picture */
static void raster_dac(struct vm *vm, u8 idx, const u8 *rgb)
{
    struct vvga *g = &vm->vga;
    if (!g->frame_ticks)
        vga_timing(vm);
    if (!g->frame_ticks || !g->line_ticks_x256)
        return;
    /* palettes are written hundreds of times a frame: the frame's start is
     * kept, and only a new frame costs a 64-bit division. The beam is the
     * one the program sees (vga_beam_now): a split it counted down to a
     * scanline is logged on that scanline. */
    u64 now = vga_beam_now(vm);
    if (now < g->rast_f0 || now - g->rast_f0 >= g->frame_ticks || g->rast_ft != g->frame_ticks) {
        u64 pos;
        g->rast_fn = udiv64(now, g->frame_ticks, &pos);
        g->rast_f0 = now - pos;
        g->rast_ft = g->frame_ticks;
    }
    u64 f = g->rast_fn;
    u32 line = (u32)(((u32)(now - g->rast_f0) << 8) / g->line_ticks_x256);
    struct vraster *r = g->rast;
    if (!r) {
        if (line >= g->vde)
            return;                     /* not in the picture: nothing to log */
        r = g->rast = kzalloc(sizeof *r);
        if (!r)
            return;
        r->frame = f;
        memcpy(r->start, g->dac, sizeof r->start);
    }
    if (f != r->frame) {
        /* a new frame: the old log, if it had changes in the picture and is
         * the frame just before, becomes the one shown */
        if (r->n && r->n <= RAST_MAX) {
            r->done_split = r->done_n && r->frame - r->done_frame <= RAST_KEEP;
            r->done_same = r->done_split && same_split(r->ev, r->n, r->done_ev, r->done_n);
            r->done_frame = r->frame;
            memcpy(r->done_start, r->start, sizeof r->start);
            r->done_n = r->n;
            memcpy(r->done_ev, r->ev, r->n * sizeof r->ev[0]);
        }
        r->frame = f;
        r->n = 0;
        memcpy(r->start, g->dac, sizeof r->start);
    }
    if (line >= g->vde || line == 0)
        return;
    if (r->n < RAST_MAX) {
        struct rastev *e = &r->ev[r->n];
        e->line = (u16)line;
        e->idx = idx;
        memcpy(e->rgb, rgb, 3);
    }
    if (r->n <= RAST_MAX)
        r->n++;
}

/* the palette changes to apply while drawing a frame now: those of the last
 * complete frame, when it and the one before it both changed the palette in
 * the picture (a split the program keeps making; a palette loaded once while
 * the beam was in the picture is simply the new palette from then on), or
 * when both changed only a few entries: a split whose timing slipped for a
 * frame (a second palette set a few lines late, or the first one set inside
 * the picture rather than in the blanking) is still the split, and drawing
 * that frame as it was scanned keeps the screen steady where falling back
 * to one palette would show the other one for the whole frame. */
#define RAST_SMALL 32

u32 vga_raster(struct vm *vm, u8 (*start)[3], struct rastev *ev)
{
    struct vvga *g = &vm->vga;
    struct vraster *r = g->rast;
    if (!r || !g->frame_ticks)
        return 0;
    u64 f = udiv64(vga_beam_now(vm), g->frame_ticks, NULL);
    /* the latest complete frame with changes, and the one with changes
     * before it: both recent, or this is no split (a frame or two may pass
     * without changes logged while the host held the program up) */
    if (r->frame < f && r->n && r->n <= RAST_MAX) {
        if (f - r->frame <= RAST_KEEP && r->done_n && r->frame - r->done_frame <= RAST_KEEP &&
            (r->n <= RAST_SMALL || same_split(r->ev, r->n, r->done_ev, r->done_n))) {
            memcpy(start, r->start, sizeof r->start);
            memcpy(ev, r->ev, r->n * sizeof ev[0]);
            return r->n;
        }
        return 0;
    }
    if (r->done_n && f - r->done_frame <= RAST_KEEP && (r->done_same || (r->done_split && r->done_n <= RAST_SMALL))) {
        memcpy(start, r->done_start, sizeof r->done_start);
        memcpy(ev, r->done_ev, r->done_n * sizeof ev[0]);
        return r->done_n;
    }
    return 0;
}

u8 vga_read_port(struct vm *vm, u16 port)
{
    struct vvga *g = &vm->vga;
    if ((port >= 0x3B0 && port <= 0x3BF && !mono(g)) || (port >= 0x3D0 && port <= 0x3DF && mono(g))) {
        if (port != 0x3BA && port != 0x3DA && port != 0x3B4 && port != 0x3D4 && port != 0x3B5 && port != 0x3D5)
            return 0xFF;
        if ((port & 0xF) == 0xA || (port & 0xF) == 4 || (port & 0xF) == 5)
            return 0xFF;
    }
    switch (port) {
    case 0x3C0:
        return g->attr_idx;
    case 0x3C1:
        return g->attr[g->attr_idx & 0x1F];
    case 0x3C2:
        return 0x10;
    case 0x3C3:
        return g->vga_enable;
    case 0x3C4:
        return g->seq_idx;
    case 0x3C5:
        return g->seq_idx < 8 ? g->seq[g->seq_idx] : 0xFF;
    case 0x3C6:
        return g->pel_mask;
    case 0x3C7:
        return g->dac_state;
    case 0x3C8:
        return g->dac_widx;
    case 0x3C9: {
        u8 v = g->dac[g->dac_ridx][g->dac_rc];
        if (++g->dac_rc == 3) {
            g->dac_rc = 0;
            g->dac_ridx++;
        }
        return v;
    }
    case 0x3CA:
        return g->feature;
    case 0x3CC:
        return g->misc;
    case 0x3CE:
        return g->gc_idx;
    case 0x3CF:
        return g->gc_idx < 9 ? g->gc[g->gc_idx] : 0xFF;
    case 0x3B4:
    case 0x3D4:
        return g->crtc_idx;
    case 0x3B5:
    case 0x3D5:
        if (g->crtc_idx == 0x22)
            return g->latch[g->gc[4] & 3];
        if (g->crtc_idx == 0x24)
            return g->attr_ff ? 0x80 : 0;
        if (g->crtc_idx == 0x26)
            return g->attr_idx;
        return g->crtc_idx < 0x19 ? g->crtc[g->crtc_idx] : 0xFF;
    case 0x3BA:
    case 0x3DA:
        g->attr_ff = false;
        return input_status1(vm);
    default:
        return 0xFF;
    }
}

static void crtc_write(struct vm *vm, u8 v)
{
    struct vvga *g = &vm->vga;
    u8 i = g->crtc_idx;
    if (i >= 0x19)
        return;
    if ((g->crtc[0x11] & 0x80) && i <= 7) {
        if (i == 7)
            g->crtc[7] = (g->crtc[7] & ~0x10) | (v & 0x10);
        return;
    }
    if (g->crtc[i] == v)
        return;
    if (i == 0x0C || i == 0x0D)
        vga_latch(vm);
    g->crtc[i] = v;
    g->dirty = true;
    if (i <= 7 || i == 9 || (i >= 0x10 && i <= 0x12))
        vga_timing(vm);
}

void vga_write_port(struct vm *vm, u16 port, u8 v)
{
    struct vvga *g = &vm->vga;
    if (vm->trace_calls && vm->vga_traced < 3000 && port != 0x3C8 && port != 0x3C9) {
        /* C:\INFINITY\DOSTRACE.ON: the register writes too (index ports with the index) */
        vm->vga_traced++;
        u8 idx = port == 0x3C5 ? g->seq_idx : port == 0x3CF ? g->gc_idx : (port & 0xFFF7) == 0x3B5 ? g->crtc_idx
                 : port == 0x3C0 ? g->attr_idx : 0;
        vm_log(vm, "vga out %03x %02x (index %02x) at %05x now %u", port, v, idx, vm->io_lin, (u32)vm_now(vm));
    }
    if ((port >= 0x3B0 && port <= 0x3BF && !mono(g)) || (port >= 0x3D0 && port <= 0x3DF && mono(g)))
        return;
    switch (port) {
    case 0x3C0:
    case 0x3C1:
        if (!g->attr_ff) {
            if ((g->attr_idx ^ v) & 0x20)
                g->dirty = true;        /* the palette address source: the screen blanks or shows */
            g->attr_idx = v & 0x3F;
        } else {
            u8 i = g->attr_idx & 0x1F;
            if (i < 0x15 && g->attr[i] != v) {
                if (i == 0x13)
                    vga_latch(vm);
                g->attr[i] = v;
                g->pal_dirty = true;
                g->dirty = true;
            }
        }
        g->attr_ff = !g->attr_ff;
        break;
    case 0x3C2:
        g->misc = v;
        vga_timing(vm);
        vga_update_map(vm);
        g->dirty = true;
        break;
    case 0x3C3:
        g->vga_enable = v & 1;
        break;
    case 0x3C4:
        g->seq_idx = v & 7;
        break;
    case 0x3C5: {
        u8 i = g->seq_idx;
        if (i == 2)
            g->mapmask_newer = true;
        else if (g->seq[i] != v)
            g->dirty = true;
        g->seq[i] = v;
        if (i == 1)
            vga_timing(vm);
        if (i == 2 || i == 4)
            vga_update_map(vm);
        break;
    }
    case 0x3C6:
        g->pel_mask = v;
        g->pal_dirty = true;
        break;
    case 0x3C7:
        g->dac_ridx = v;
        g->dac_rc = 0;
        g->dac_state = 3;
        break;
    case 0x3C8:
        g->dac_widx = v;
        g->dac_wc = 0;
        g->dac_state = 0;
        break;
    case 0x3C9:
        g->dac_wtmp[g->dac_wc++] = v & 0x3F;
        if (g->dac_wc == 3) {
            raster_dac(vm, g->dac_widx, g->dac_wtmp);
            g->dac[g->dac_widx][0] = g->dac_wtmp[0];
            g->dac[g->dac_widx][1] = g->dac_wtmp[1];
            g->dac[g->dac_widx][2] = g->dac_wtmp[2];
            g->dac_widx++;
            g->dac_wc = 0;
            g->pal_dirty = true;
            g->dirty = true;
        }
        break;
    case 0x3CE:
        g->gc_idx = v & 0xF;
        break;
    case 0x3CF: {
        u8 i = g->gc_idx;
        if (i > 8)
            break;
        if (i == 4)
            g->mapmask_newer = false;
        g->gc[i] = v;
        if (i == 1 || i == 3 || i == 4 || i == 5 || i == 6 || i == 8)
            vga_update_map(vm);
        if (i == 5 || i == 6)
            g->dirty = true;
        break;
    }
    case 0x3B4:
    case 0x3D4:
        g->crtc_idx = v & 0x3F;
        break;
    case 0x3B5:
    case 0x3D5:
        crtc_write(vm, v);
        break;
    case 0x3BA:
    case 0x3DA:
        if (g->tandy && port == 0x3DA)
            g->tandy_idx = v & 0x1F;    /* the Tandy video gate array's address */
        else
            g->feature = v;
        break;
    case 0x3DE:
        if (g->tandy && g->tandy_idx >= 0x10 && g->tandy_pal[g->tandy_idx & 15] != (v & 15)) {
            g->tandy_pal[g->tandy_idx & 15] = v & 15;
            g->dirty = true;
        }
        break;
    default:
        break;
    }
}

/* load a 64-byte BIOS parameter table entry into the registers */
void vga_set_mode_regs(struct vm *vm, const u8 *t)
{
    struct vvga *g = &vm->vga;
    g->misc = t[9];
    g->seq[0] = 0x03;
    for (int i = 0; i < 4; i++)
        g->seq[1 + i] = t[5 + i];
    for (int i = 0; i < 25; i++)
        g->crtc[i] = t[10 + i];
    for (int i = 0; i < 20; i++)
        g->attr[i] = t[35 + i];
    g->attr[0x14] = 0;
    for (int i = 0; i < 9; i++)
        g->gc[i] = t[55 + i];
    g->attr_ff = false;
    g->attr_idx = 0x20;
    g->mapmask_newer = false;
    g->pal_dirty = true;
    g->dirty = true;
    vga_timing(vm);
    vga_update_map(vm);
}

bool vga_is_text(struct vm *vm)
{
    return !vm->vga.vbe && !(vm->vga.gc[6] & 1);
}
