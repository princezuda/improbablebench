/*
 * The diskette BIOS of a DOS machine: INT 13h for drives 00h and 01h (A: and
 * B:) on top of the kernel's floppy driver (drivers/floppy.c), the diskette
 * parameter tables INT 1Eh and AH=08h/18h point at, the BIOS data area's
 * diskette bytes, and the DOS absolute disk calls INT 25h / INT 26h for
 * floppy drives.
 *
 * The disk-change line behaves as on a PC: a machine that has not seen the
 * latest change of a drive gets status 06h ("disk changed") once - from
 * AH=16h, or from the first read, write or verify after the change - and
 * after that the disk reads normally. Every machine keeps its own record of
 * what it has seen, so the kernel's file system noticing a change first
 * never hides it from a DOS program.
 *
 * Status codes (AH, and BDA 40:41): 00h ok, 01h bad command, 02h address
 * mark not found, 03h write protected, 04h sector not found, 06h disk
 * changed, 0Ch media type not found, 10h CRC error, 20h controller failure,
 * 40h seek failed, 80h timeout (no disk in the drive).
 */
#include "vm.h"

#define BDA(o) (0x400 + (o))

/* diskette parameter tables in the ROM, one per format (11 bytes each);
 * F000:EFC7 is the 1.44 MB one INT 1Eh points at, as on an AT */
#define DPT_1440 0xEFC7
static const u16 dpt_off[6] = { 0, 0xEF00, 0xEF10, 0xEF20, DPT_1440, 0xEF40 };   /* by FDT_* */
static const u8 dpt_data[6][11] = {
    { 0 },
    { 0xDF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x0F, 0x08 },   /* 360 KB */
    { 0xDF, 0x02, 0x25, 0x02, 0x0F, 0x1B, 0xFF, 0x54, 0xF6, 0x0F, 0x08 },   /* 1.2 MB */
    { 0xDF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x0F, 0x08 },   /* 720 KB */
    { 0xDF, 0x02, 0x25, 0x02, 0x12, 0x1B, 0xFF, 0x6C, 0xF6, 0x0F, 0x08 },   /* 1.44 MB */
    { 0xAF, 0x02, 0x25, 0x02, 0x24, 0x1B, 0xFF, 0x53, 0xF6, 0x0F, 0x08 },   /* 2.88 MB */
};

static int nfloppies(void) { return fd_exists(0) + fd_exists(1) + (!fd_exists(0) && fd_exists(1)); }

void diskbios_init(struct vm *vm)
{
    for (int t = 1; t <= FDT_2880K; t++)
        for (int i = 0; i < 11; i++) {
            u8 *p = vm_ptr(vm, LIN(ROM_SEG, dpt_off[t] + i));
            if (p)
                *p = dpt_data[t][i];
        }
    /* equipment word: diskette drives installed, how many */
    int n = nfloppies();
    u16 eq = vm_rd16(vm, BDA(0x10)) & ~0x00C1;
    if (n)
        eq |= 0x0001 | ((n - 1) << 6);
    vm_wr16(vm, BDA(0x10), eq);
    for (int u = 0; u < 2; u++) {
        u32 gen = 0;
        /* a fresh machine has seen the disk that is in the drive now: no change pending */
        if (fd_exists(u) && fd_is_virtual(u))
            fd_media(u, &gen);
        else if (fd_exists(u))
            gen = 0xFFFFFFFF;       /* physical: learnt at the first access */
        vm->fdb[u].gen = gen;
        vm->fdb[u].fmt_set = false;
    }
    vm_wr8(vm, BDA(0x3E), 0);       /* recalibrate needed: none seen yet */
    vm_wr8(vm, BDA(0x3F), 0);       /* motors off */
    vm_wr8(vm, BDA(0x41), 0);
}

static u8 status_of(int e)
{
    switch (-e) {
    case 0: return 0x00;
    case ERROR_NOT_READY: return 0x80;
    case ERROR_WRITE_PROTECT: return 0x03;
    case ERROR_SECTOR_NOT_FOUND: return 0x04;
    case ERROR_CRC: return 0x10;
    case ERROR_SEEK: return 0x40;
    case ERROR_UNRECOGNIZED_MEDIA: return 0x0C;
    case ERROR_INVALID_DRIVE: return 0x80;
    case ERROR_NOT_ENOUGH_MEMORY: return 0x20;
    default: return 0x20;
    }
}

static int done(struct vm *vm, struct regs *r, u8 st)
{
    SET_AH(r, st);
    set_cf(r, st != 0);
    vm_wr8(vm, BDA(0x41), st);
    return HLE_RET;
}

static void motor(struct vm *vm, int unit)
{
    vm_wr8(vm, BDA(0x3F), (vm_rd8(vm, BDA(0x3F)) & 0xF0) | (1 << unit));
    vm_wr8(vm, BDA(0x40), 0x25);    /* motor off after about 2 s */
    vm_wr8(vm, BDA(0x3E), vm_rd8(vm, BDA(0x3E)) | (1 << unit));
}

/* the media state byte (40:90 + unit): data rate and "established" */
static void media_state(struct vm *vm, int unit, const struct fd_geom *g)
{
    u8 rate = g->rate == 0 ? 0x00 : g->rate == 1 ? 0x40 : g->rate == 2 ? 0x80 : 0xC0;
    u8 st = g->cyls <= 42 ? 0x04 : g->spt == 15 ? 0x05 : 0x07;
    vm_wr8(vm, BDA(0x90 + unit), rate | 0x10 | st);
}

/* the change line, as this machine sees it: 1 changed (now seen), 0 not, <0 no disk */
static int changed(struct vm *vm, int unit)
{
    u32 gen = 0;
    int p = fd_media(unit, &gen);
    if (p < 0)
        return p;
    if (gen != vm->fdb[unit].gen) {
        bool first = vm->fdb[unit].gen == 0xFFFFFFFF;
        vm->fdb[unit].gen = gen;
        /* a physical drive's first look: the disk that was there when the machine started */
        if (!first)
            return 1;
    }
    return p ? 0 : -ERROR_NOT_READY;
}

static const struct fd_geom *fmt_of(struct vm *vm, int unit)
{
    return vm->fdb[unit].fmt_set ? &vm->fdb[unit].fmt : NULL;
}

int bios_int13_floppy(struct vm *vm, struct regs *r)
{
    int unit = DL(r);
    bool exists = unit < 2 && fd_exists(unit);
    u8 fn = AH(r);
    switch (fn) {
    case 0x00:                      /* reset */
        if (exists)
            fd_reset(unit);
        return done(vm, r, 0);
    case 0x01: {                    /* status of the last operation */
        u8 st = vm_rd8(vm, BDA(0x41));
        SET_AH(r, st);
        set_cf(r, st != 0);
        vm_wr8(vm, BDA(0x41), 0);
        return HLE_RET;
    }
    case 0x02:                      /* read sectors */
    case 0x03:                      /* write sectors */
    case 0x04: {                    /* verify sectors */
        u32 count = AL(r);
        SET_AL(r, 0);
        if (!exists)
            return done(vm, r, 0x80);
        motor(vm, unit);
        int c = changed(vm, unit);
        if (c < 0)
            return done(vm, r, 0x80);
        if (c > 0)
            return done(vm, r, 0x06);
        u32 cyl = CH(r) | ((u32)(CL(r) & 0xC0) << 2), sec = CL(r) & 0x3F, head = DH(r);
        if (!count || count > 72 || !sec)
            return done(vm, r, 0x01);
        int e;
        if (fn == 0x04) {
            e = fd_verify_chs(unit, cyl, head, sec, count, fmt_of(vm, unit));
        } else {
            u8 *buf = kmalloc(count * 512);
            if (!buf)
                return done(vm, r, 0x20);
            u32 lin = LIN(ES(r), BX(r));
            if (fn == 0x03) {
                vm_read(vm, lin, buf, count * 512);
                e = fd_rw_chs(unit, cyl, head, sec, count, buf, true, fmt_of(vm, unit));
            } else {
                e = fd_rw_chs(unit, cyl, head, sec, count, buf, false, fmt_of(vm, unit));
                if (e == 0)
                    vm_write(vm, lin, buf, count * 512);
            }
            kfree(buf);
        }
        if (e == 0) {
            SET_AL(r, count);
            struct fd_geom g;
            if (fd_geometry(unit, &g) == 0)
                media_state(vm, unit, &g);
        }
        return done(vm, r, status_of(e));
    }
    case 0x05: {                    /* format a track: ES:BX = C,H,R,N per sector */
        if (!exists)
            return done(vm, r, 0x80);
        motor(vm, unit);
        int c = changed(vm, unit);
        if (c < 0)
            return done(vm, r, 0x80);
        if (c > 0)
            return done(vm, r, 0x06);
        u32 cyl = CH(r) | ((u32)(CL(r) & 0xC0) << 2), head = DH(r), spt = AL(r);
        if (!spt || spt > 36)
            return done(vm, r, 0x01);
        u32 lin = LIN(ES(r), BX(r));
        for (u32 s = 0; s < spt; s++)
            if (vm_rd8(vm, lin + s * 4 + 3) != 2)
                return done(vm, r, 0x01);   /* only 512-byte sectors */
        u32 dpt = vm_rd32(vm, 0x1E * 4);
        u8 fill = vm_rd8(vm, LIN(dpt >> 16, (dpt & 0xFFFF) + 8));
        return done(vm, r, status_of(fd_format_track(unit, cyl, head, spt, fill, fmt_of(vm, unit))));
    }
    case 0x08: {                    /* drive parameters */
        int n = nfloppies();
        SET_DL(r, n);
        if (!exists) {
            SET_AX(r, 0);
            SET_BX(r, 0);
            SET_CX(r, 0);
            SET_DH(r, 0);
            set_cf(r, false);
            return HLE_RET;
        }
        struct fd_geom g;
        fd_drive_geom(unit, &g);
        int t = fd_drive_type(unit);
        u32 maxc = g.cyls - 1;
        SET_BX(r, t);
        SET_CH(r, maxc & 0xFF);
        SET_CL(r, g.spt | ((maxc >> 2) & 0xC0));
        SET_DH(r, g.heads - 1);
        r->v86_es = ROM_SEG;
        SET_DI(r, dpt_off[t >= 1 && t <= 5 ? t : FDT_1440K]);
        SET_AX(r, 0);
        set_cf(r, false);
        vm_wr8(vm, BDA(0x41), 0);
        return HLE_RET;
    }
    case 0x15:                      /* drive type: a diskette drive with a change line */
        SET_AH(r, exists ? 0x02 : 0x00);
        set_cf(r, false);
        return HLE_RET;
    case 0x16: {                    /* change line status */
        if (!exists)
            return done(vm, r, 0x80);
        int c = changed(vm, unit);
        /* with no disk in the drive the line stays active */
        return done(vm, r, c != 0 ? 0x06 : 0x00);
    }
    case 0x17: {                    /* DASD type for format */
        if (!exists)
            return done(vm, r, 0x80);
        static const struct fd_geom f360 = { 40, 2, 9, 2, 0x2A, 0x50, 720 },
                                    f360hd = { 40, 2, 9, 1, 0x2A, 0x50, 720 },
                                    f1200 = { 80, 2, 15, 0, 0x1B, 0x54, 2400 },
                                    f720 = { 80, 2, 9, 2, 0x2A, 0x50, 1440 };
        const struct fd_geom *g = AL(r) == 1 ? &f360 : AL(r) == 2 ? &f360hd : AL(r) == 3 ? &f1200
                                : AL(r) == 4 ? &f720 : NULL;
        if (!g)
            return done(vm, r, 0x01);
        vm->fdb[unit].fmt = *g;
        vm->fdb[unit].fmt_set = true;
        return done(vm, r, 0);
    }
    case 0x18: {                    /* media type for format: CH/CL = tracks and sectors */
        if (!exists)
            return done(vm, r, 0x80);
        u32 maxc = CH(r) | ((u32)(CL(r) & 0xC0) << 2), spt = CL(r) & 0x3F;
        int t = fd_drive_type(unit);
        static const struct fd_geom fm[] = {
            { 80, 2, 18, 0, 0x1B, 0x6C, 2880 }, { 80, 2, 36, 3, 0x1B, 0x53, 5760 },
            { 80, 2, 9, 2, 0x2A, 0x50, 1440 }, { 80, 2, 15, 0, 0x1B, 0x54, 2400 },
            { 40, 2, 9, 1, 0x2A, 0x50, 720 },
        };
        const struct fd_geom *g = NULL;
        int dt = 0;
        for (u32 i = 0; i < sizeof fm / sizeof *fm && !g; i++)
            if (fm[i].spt == spt && fm[i].cyls == maxc + 1)
                g = &fm[i];
        if (g == &fm[0]) dt = FDT_1440K;
        else if (g == &fm[1]) dt = FDT_2880K;
        else if (g == &fm[2]) dt = FDT_720K;
        else if (g == &fm[3]) dt = FDT_1200K;
        else if (g == &fm[4]) dt = FDT_360K;
        /* the drive must take it: a 1.44 MB drive formats 720 KB and 1.44 MB, and so on */
        bool ok = g && ((t == FDT_1440K && (dt == FDT_1440K || dt == FDT_720K)) ||
                        (t == FDT_2880K && dt != FDT_1200K && dt != FDT_360K) ||
                        (t == FDT_1200K && (dt == FDT_1200K || dt == FDT_360K)) || t == dt);
        if (!ok)
            return done(vm, r, 0x0C);
        struct fd_geom gg = *g;
        if (t == FDT_360K)
            gg.rate = 2;
        vm->fdb[unit].fmt = gg;
        vm->fdb[unit].fmt_set = true;
        r->v86_es = ROM_SEG;
        SET_DI(r, dpt_off[dt]);
        return done(vm, r, 0);
    }
    default:
        return done(vm, r, 0x01);
    }
}

/* ------------------------------------------------------------------ INT 25h / 26h */
/* The absolute disk calls return with RETF, leaving the caller's flags on its
 * stack (the caller pops them); the result is in CF and AX: AH a BIOS-style
 * status, AL the critical error code. Only floppy drives are served. */
int dos_absdisk(struct vm *vm, struct regs *r, bool write)
{
    u32 entry_flags = vm_get_flags(vm, r);
    int unit = AL(r);
    u32 start, count, lin;
    if (CX(r) == 0xFFFF) {
        u32 pk = LIN(DS(r), BX(r));
        start = vm_rd32(vm, pk);
        count = vm_rd16(vm, pk + 4);
        u32 b = vm_rd32(vm, pk + 6);
        lin = LIN(b >> 16, b & 0xFFFF);
    } else {
        start = DX(r);
        count = CX(r);
        lin = LIN(DS(r), BX(r));
    }
    u16 ax = 0;
    if (unit > 1 || !fd_exists(unit) || fd_letter(unit) != 'A' + unit) {
        ax = 0x8002;                /* not a floppy: no absolute access */
    } else {
        u8 *buf = count ? kmalloc(MIN(count, 36u) * 512) : NULL;
        int e = count && !buf ? -ERROR_NOT_ENOUGH_MEMORY : 0;
        for (u32 done_n = 0; done_n < count && e == 0;) {
            u32 n = MIN(count - done_n, 36u);
            if (write) {
                vm_read(vm, lin + done_n * 512, buf, n * 512);
                e = fd_write(unit, start + done_n, n, buf);
            } else {
                e = fd_read(unit, start + done_n, n, buf);
                if (e == 0)
                    vm_write(vm, lin + done_n * 512, buf, n * 512);
            }
            done_n += n;
        }
        kfree(buf);
        if (e < 0) {
            u8 st = status_of(e);
            u8 code = st == 0x80 ? 0x02 : st == 0x03 ? 0x00 : st == 0x04 ? 0x08 : st == 0x10 ? 0x04
                    : st == 0x40 ? 0x06 : 0x0C;
            ax = ((u16)st << 8) | code;
        }
    }
    SET_AX(r, ax);
    set_cf(r, ax != 0);
    if (vm->hle_mode == MODE_STUB) {
        /* the caller's INT frame: return past it but keep its flags word on the stack */
        u16 ip = vpop16(vm, r);
        u16 cs = vpop16(vm, r);
        r->eip = ip;
        r->cs = cs;
    } else {
        vpush16(vm, r, (u16)entry_flags);
        r->eip = (u16)(IP(r) + vm->hle_len);
    }
    return HLE_NORET;
}
