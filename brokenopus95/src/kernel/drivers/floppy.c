/*
 * Floppy disk drives: the 82077AA / 8272A controller at 3F0h and virtual
 * drives that serve an image file.
 *
 * The controller is driven the way a PC BIOS drives it, but interrupt
 * driven: every command that ends with an interrupt (RECALIBRATE, SEEK,
 * READ / WRITE DATA, FORMAT TRACK, READ ID) puts the thread to sleep on an
 * event the IRQ 6 handler sets, and data moves by single-mode DMA on channel
 * 2 through a buffer below 16 MB that cannot cross a 64 KB boundary.
 *
 * Reads go a cylinder at a time (both heads, multi-track) into a small
 * cylinder cache, so a file read from a floppy costs one revolution per head
 * instead of one per sector; writes go straight to the disk and update the
 * cached copy. The cache belongs to one disk: a disk change drops it.
 *
 * Disk changes come from the disk-change line (DIR bit 7). It goes active
 * when the door opens and stays active until the head steps with a disk in
 * the drive, so finding it active means "the disk was changed (or is not
 * there)": the unit counts a change, steps to cylinder 1 and back to clear
 * the line, and if the line will not clear there is no disk. The format of a
 * new disk is found by reading sector 1 at each data rate the drive supports
 * and taking the geometry from its BIOS parameter block.
 *
 * The motor is switched on for an access (with the spin-up time before the
 * first transfer) and off again by the motor thread once the drive has been
 * idle for a few seconds.
 */
#include "kernel.h"
#include "fs.h"
#include "devices.h"
#include "floppy.h"
#include "infsys.h"
#include "proc.h"

#define FDC_BASE 0x3F0
#define FDC_IRQ 6
#define FDC_DMA 2

#define R_SRA 0
#define R_DOR 2
#define R_MSR 4
#define R_DSR 4
#define R_FIFO 5
#define R_DIR 7
#define R_CCR 7

#define MSR_RQM 0x80
#define MSR_DIO 0x40
#define MSR_NDMA 0x20
#define MSR_BUSY 0x10

#define DOR_RESET 0x04          /* 1 = normal operation */
#define DOR_DMA 0x08            /* DMA and IRQ enabled */

#define CMD_SPECIFY 0x03
#define CMD_SENSE_DRIVE 0x04
#define CMD_WRITE 0x05
#define CMD_READ 0x06
#define CMD_RECAL 0x07
#define CMD_SENSE_INT 0x08
#define CMD_READ_ID 0x0A
#define CMD_FORMAT 0x0D
#define CMD_SEEK 0x0F
#define CMD_VERSION 0x10
#define CMD_CONFIGURE 0x13
#define CMD_VERIFY 0x16
#define F_MT 0x80
#define F_MFM 0x40
#define F_SK 0x20

#define SPINUP_MS 300
#define MOTOR_IDLE_MS 2500
#define NCACHE 4

/* formats a PC drive can read, largest first per data rate */
static const struct fd_geom formats[] = {
    { 80, 2, 18, 0, 0x1B, 0x6C, 2880 },     /* 1.44 MB 3.5" */
    { 80, 2, 36, 3, 0x1B, 0x53, 5760 },     /* 2.88 MB 3.5" */
    { 80, 2, 9, 2, 0x2A, 0x50, 1440 },      /* 720 KB 3.5" */
    { 80, 2, 15, 0, 0x1B, 0x54, 2400 },     /* 1.2 MB 5.25" */
    { 40, 2, 9, 1, 0x2A, 0x50, 720 },       /* 360 KB 5.25" in a 1.2 MB drive (300 kb/s) */
    { 40, 2, 8, 1, 0x2A, 0x50, 640 },       /* 320 KB */
    { 40, 1, 9, 1, 0x2A, 0x50, 360 },       /* 180 KB */
    { 40, 1, 8, 1, 0x2A, 0x50, 320 },       /* 160 KB */
};

struct fdunit {
    bool exists, is_virtual;
    int unit;
    u8 type;                    /* FDT_* */
    char letter;
    struct kmutex_simple lock;  /* virtual drives; physical ones share the controller lock */
    bool present;
    volatile u32 gen;
    bool geom_ok;
    struct fd_geom g;
    bool wp;
    bool attached;
    int cyl;                    /* head position, -1 = recalibrate first */
    struct file *img;
    char image[MAX_PATH];
    bool img_ro;
    struct blockdev bd;
    int devid;
    u32 reads, writes, errors;
};

struct cyl_cache {
    int unit;                   /* -1 empty */
    u32 gen;
    u32 cyl;
    u64 used;
    u8 *data;                   /* heads * spt * 512 */
};

static struct {
    bool present;
    u8 version;
    u8 dor;
    int rate;                   /* programmed CCR value, -1 unknown */
    bool need_reset;
    struct kobj *irq_ev;
    volatile u32 irqs;
    struct kmutex_simple lock;
    u8 *dma;
    u32 dma_phys;
    u64 motor_on_at[2], last_use[2];
    int devid;
    struct cyl_cache cache[NCACHE];
} fdc;

static struct fdunit units[FD_UNITS];
static int vdev[FD_UNITS];      /* Device Manager entry of each virtual drive, + 1 */
static struct kmutex_simple mount_lock;
static bool started;

static u8 cmos_read(u8 reg)
{
    u32 f = irq_save();
    outb(0x70, reg | 0x80);
    u8 v = inb(0x71);
    outb(0x70, 0x0D);           /* leave register D selected, NMI on */
    inb(0x71);
    irq_restore(f);
    return v;
}

static struct fdunit *unit_of(int u)
{
    if (u < 0 || u >= FD_UNITS || !units[u].exists)
        return NULL;
    return &units[u];
}

static void ulock(struct fdunit *u) { kmutex_lock(u->is_virtual ? &u->lock : &fdc.lock); }
static void uunlock(struct fdunit *u) { kmutex_unlock(u->is_virtual ? &u->lock : &fdc.lock); }

static const struct fd_geom *drive_max(u8 type)
{
    switch (type) {
    case FDT_360K: return &formats[4];
    case FDT_1200K: return &formats[3];
    case FDT_720K: return &formats[2];
    case FDT_2880K: return &formats[1];
    default: return &formats[0];
    }
}

static const char *type_name(u8 t)
{
    switch (t) {
    case FDT_360K: return "5.25\" 360 KB";
    case FDT_1200K: return "5.25\" 1.2 MB";
    case FDT_720K: return "3.5\" 720 KB";
    case FDT_2880K: return "3.5\" 2.88 MB";
    default: return "3.5\" 1.44 MB";
    }
}

/* ------------------------------------------------------------------ cylinder cache */
static void cache_drop(int unit)
{
    for (int i = 0; i < NCACHE; i++)
        if (fdc.cache[i].unit == unit)
            fdc.cache[i].unit = -1;
}

static struct cyl_cache *cache_find(struct fdunit *u, u32 cyl)
{
    for (int i = 0; i < NCACHE; i++) {
        struct cyl_cache *c = &fdc.cache[i];
        if (c->unit == u->unit && c->gen == u->gen && c->cyl == cyl) {
            c->used = ticks;
            return c;
        }
    }
    return NULL;
}

static struct cyl_cache *cache_slot(void)
{
    struct cyl_cache *best = &fdc.cache[0];
    for (int i = 0; i < NCACHE; i++) {
        struct cyl_cache *c = &fdc.cache[i];
        if (c->unit < 0)
            return c;
        if (c->used < best->used)
            best = c;
    }
    return best;
}

/* ------------------------------------------------------------------ controller */
static void fdc_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    fdc.irqs++;
    event_set(fdc.irq_ev);
}

static int fifo_put(u8 b)
{
    u64 end = ticks + 500;
    for (u32 i = 0;; i++) {
        u8 m = inb(FDC_BASE + R_MSR);
        if ((m & (MSR_RQM | MSR_DIO)) == MSR_RQM) {
            outb(FDC_BASE + R_FIFO, b);
            return 0;
        }
        if (ticks > end)
            return -1;
        if (i > 200)
            thread_sleep(1);
        else
            udelay(5);
    }
}

static int fifo_get(u8 *b)
{
    u64 end = ticks + 500;
    for (u32 i = 0;; i++) {
        u8 m = inb(FDC_BASE + R_MSR);
        if ((m & (MSR_RQM | MSR_DIO)) == (MSR_RQM | MSR_DIO)) {
            *b = inb(FDC_BASE + R_FIFO);
            return 0;
        }
        if ((m & (MSR_RQM | MSR_DIO)) == MSR_RQM)
            return -1;          /* the controller wants a command byte: no more results */
        if (ticks > end)
            return -1;
        if (i > 200)
            thread_sleep(1);
        else
            udelay(5);
    }
}

static int send(const u8 *cmd, int n)
{
    for (int i = 0; i < n; i++)
        if (fifo_put(cmd[i]) < 0)
            return -1;
    return 0;
}

static int results(u8 *res, int max)
{
    int n = 0;
    while (n < max && fifo_get(&res[n]) == 0)
        n++;
    return n;
}

static bool wait_irq(u32 ms) { return kwait_one(fdc.irq_ev, ms) != WAIT_TIMEOUT; }

static int sense_int(u8 *st0, u8 *pcn)
{
    u8 c = CMD_SENSE_INT, r[2] = { 0x80, 0 };
    if (send(&c, 1) < 0 || results(r, 2) < 1)
        return -1;
    *st0 = r[0];
    *pcn = r[1];
    return 0;
}

static void set_rate(int rate)
{
    if (fdc.rate == rate)
        return;
    outb(FDC_BASE + R_CCR, (u8)rate);
    fdc.rate = rate;
}

static void select_drive(int drive)
{
    u8 motor = 0x10 << drive;
    if (!(fdc.dor & motor))
        fdc.motor_on_at[drive] = ticks;
    fdc.dor = (fdc.dor & 0xF0) | motor | DOR_RESET | DOR_DMA | drive;
    outb(FDC_BASE + R_DOR, fdc.dor);
    fdc.last_use[drive] = ticks;
}

static void spin_up(int drive)
{
    while (ticks < fdc.motor_on_at[drive] + SPINUP_MS)
        thread_sleep(MAX(1, (int)(fdc.motor_on_at[drive] + SPINUP_MS - ticks)));
}

static int fdc_reset(void)
{
    event_reset(fdc.irq_ev);
    outb(FDC_BASE + R_DOR, fdc.dor & ~DOR_RESET);
    udelay(20);
    outb(FDC_BASE + R_DOR, (fdc.dor & 0xF3) | DOR_RESET | DOR_DMA);
    fdc.dor = (fdc.dor & 0xF3) | DOR_RESET | DOR_DMA;
    bool got = wait_irq(1000);
    /* polling mode after a reset: one interrupt status per drive */
    for (int i = 0; i < 4; i++) {
        u8 st0, pcn;
        if (sense_int(&st0, &pcn) < 0)
            break;
    }
    fdc.rate = -1;
    if (fdc.version == 0x90) {
        /* implied seek off, FIFO on, drive polling off, threshold 8 */
        u8 cfg[4] = { CMD_CONFIGURE, 0x00, 0x17, 0x00 };
        send(cfg, 4);
    }
    /* step rate 3 ms, head unload 240 ms, head load 4 ms, DMA */
    u8 spec[3] = { CMD_SPECIFY, 0xDF, 0x02 };
    send(spec, 3);
    for (int i = 0; i < FD_UNITS; i++)
        if (units[i].exists && !units[i].is_virtual)
            units[i].cyl = -1;
    fdc.need_reset = false;
    return got ? 0 : -1;
}

static int recalibrate(struct fdunit *u)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        event_reset(fdc.irq_ev);
        u8 cmd[2] = { CMD_RECAL, (u8)u->unit };
        if (send(cmd, 2) < 0) {
            fdc.need_reset = true;
            return -ERROR_NOT_READY;
        }
        if (!wait_irq(3000)) {
            fdc.need_reset = true;
            return -ERROR_NOT_READY;
        }
        u8 st0, pcn;
        if (sense_int(&st0, &pcn) < 0)
            return -ERROR_NOT_READY;
        if ((st0 & 0x20) && pcn == 0 && !(st0 & 0x10)) {
            u->cyl = 0;
            return 0;
        }
        /* an 80-track drive may need a second recalibrate (77 steps at most per command) */
    }
    return -ERROR_SEEK;
}

static int seek(struct fdunit *u, u32 cyl, u32 head)
{
    if (u->cyl < 0) {
        int r = recalibrate(u);
        if (r < 0)
            return r;
    }
    if ((u32)u->cyl == cyl)
        return 0;
    event_reset(fdc.irq_ev);
    u8 cmd[3] = { CMD_SEEK, (u8)((head << 2) | u->unit), (u8)cyl };
    if (send(cmd, 3) < 0 || !wait_irq(3000)) {
        fdc.need_reset = true;
        return -ERROR_NOT_READY;
    }
    u8 st0, pcn;
    if (sense_int(&st0, &pcn) < 0)
        return -ERROR_NOT_READY;
    if (!(st0 & 0x20) || pcn != cyl) {
        u->cyl = -1;
        return -ERROR_SEEK;
    }
    u->cyl = cyl;
    thread_sleep(15);           /* head settle */
    return 0;
}

static void dma_setup(bool to_memory, u32 phys, u32 len)
{
    u32 f = irq_save();
    outb(0x0A, 0x04 | FDC_DMA);                     /* mask channel 2 */
    outb(0x0C, 0xFF);                               /* clear the byte flip-flop */
    outb(0x0B, (to_memory ? 0x44 : 0x48) | FDC_DMA);/* single, increment, write / read transfer */
    outb(0x04, phys & 0xFF);
    outb(0x04, (phys >> 8) & 0xFF);
    outb(0x81, (phys >> 16) & 0xFF);
    outb(0x0C, 0xFF);
    outb(0x05, (len - 1) & 0xFF);
    outb(0x05, ((len - 1) >> 8) & 0xFF);
    outb(0x0A, FDC_DMA);                            /* unmask */
    irq_restore(f);
}

static int st_error(const u8 *res, bool write)
{
    u8 st0 = res[0], st1 = res[1], st2 = res[2];
    if (st0 & 0x08)
        return -ERROR_NOT_READY;
    if (st1 & 0x02)
        return -ERROR_WRITE_PROTECT;
    if ((st1 & 0x20) || (st2 & 0x20))
        return -ERROR_CRC;
    if ((st1 & 0x05) || (st2 & 0x01) || (st2 & 0x10))
        return -ERROR_SECTOR_NOT_FOUND;
    if (st1 & 0x10)
        return -ERROR_READ_FAULT;   /* overrun: the DMA was too slow */
    return write ? -ERROR_WRITE_FAULT : -ERROR_READ_FAULT;
}

/* one READ DATA / WRITE DATA / VERIFY of `n` sectors starting at (cyl, head, sec) on one
 * cylinder, multi-track, data in fdc.dma; caller holds fdc.lock and has selected the drive */
static int xfer_once(struct fdunit *u, const struct fd_geom *g, int op, u32 cyl, u32 head, u32 sec, u32 n)
{
    if (fdc.need_reset)
        fdc_reset();
    set_rate(g->rate);
    int r = seek(u, cyl, head);
    if (r < 0)
        return r;
    spin_up(u->unit);
    if (op != CMD_VERIFY)
        dma_setup(op == CMD_READ, fdc.dma_phys, n * 512);
    event_reset(fdc.irq_ev);
    u8 c0 = (u8)op | F_MFM | (g->heads > 1 ? F_MT : 0) | (op != CMD_WRITE ? F_SK : 0);
    u8 cmd[9] = { c0, (u8)((head << 2) | u->unit), (u8)cyl, (u8)head, (u8)sec, 2, g->spt, g->gap, 0xFF };
    if (op == CMD_VERIFY) {
        /* the 82077AA verify: EC = 0, EOT bounds the sectors checked */
        cmd[6] = (u8)MIN((u32)g->spt, sec + n - 1);
    }
    if (send(cmd, 9) < 0) {
        fdc.need_reset = true;
        return -ERROR_NOT_READY;
    }
    if (!wait_irq(3000)) {
        fdc.need_reset = true;
        return -ERROR_NOT_READY;       /* no index pulses: no disk, or a dead drive */
    }
    u8 res[7];
    if (results(res, 7) < 7) {
        fdc.need_reset = true;
        return -ERROR_NOT_READY;
    }
    if ((res[0] & 0xC0) == 0)
        return 0;
    /* ran into the end of the cylinder exactly as the transfer completed */
    if ((res[0] & 0xC0) == 0x40 && res[1] == 0x80 && !res[2])
        return 0;
    return st_error(res, op == CMD_WRITE);
}

static int xfer(struct fdunit *u, const struct fd_geom *g, int op, u32 cyl, u32 head, u32 sec, u32 n)
{
    int r = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        r = xfer_once(u, g, op, cyl, head, sec, n);
        if (r == 0 || r == -ERROR_WRITE_PROTECT)
            return r;
        if (attempt == 0)
            u->cyl = -1;            /* recalibrate */
        else
            fdc.need_reset = true;
    }
    u->errors++;
    return r;
}

/* the disk-change line: true when the disk may have been changed (or is not there) */
static bool change_line(struct fdunit *u)
{
    select_drive(u->unit);
    return (inb(FDC_BASE + R_DIR) & 0x80) != 0;
}

static void media_changed(struct fdunit *u)
{
    u->gen++;
    u->geom_ok = false;
    if (!u->is_virtual)
        cache_drop(u->unit);
}

/* caller holds the unit lock */
static bool poll_media(struct fdunit *u)
{
    if (u->is_virtual)
        return u->present;
    if (fdc.need_reset)
        fdc_reset();
    if (!change_line(u)) {
        if (!u->present) {
            u->present = true;
            media_changed(u);
        }
        return true;
    }
    if (u->present) {
        u->present = false;
        media_changed(u);
    }
    /* step with the door shut: the line clears if a disk is there */
    set_rate(drive_max(u->type)->rate);
    if (u->cyl < 0)
        recalibrate(u);
    seek(u, u->cyl == 1 ? 2 : 1, 0);
    recalibrate(u);
    if (!change_line(u)) {
        u->present = true;
        media_changed(u);
    }
    return u->present;
}

static bool valid_bpb(const u8 *bs, struct fd_geom *out, const struct fd_geom *rate_fmt)
{
    u16 bps = bs[11] | (bs[12] << 8);
    u16 spt = bs[24] | (bs[25] << 8);
    u16 heads = bs[26] | (bs[27] << 8);
    u32 total = bs[19] | (bs[20] << 8);
    if (!total)
        total = bs[32] | (bs[33] << 8) | (bs[34] << 16) | ((u32)bs[35] << 24);
    if (bps != 512 || spt < 8 || spt > 36 || heads < 1 || heads > 2 || !total || total % (spt * heads))
        return false;
    u32 cyls = total / (spt * heads);
    if (cyls < 40 || cyls > 83)
        return false;
    out->cyls = (u16)cyls;
    out->heads = (u8)heads;
    out->spt = (u8)spt;
    out->sectors = total;
    out->rate = rate_fmt->rate;
    out->gap = rate_fmt->gap;
    out->fmt_gap = rate_fmt->fmt_gap;
    return true;
}

/* find the format of the disk in a physical drive; caller holds fdc.lock */
static int probe(struct fdunit *u)
{
    if (u->geom_ok)
        return 0;
    /* the formats the drive takes, one per data rate, most likely first */
    static const struct fd_geom f360_250 = { 40, 2, 9, 2, 0x2A, 0x50, 720 };
    const struct fd_geom *cand[3];
    int nr = 0;
    switch (u->type) {
    case FDT_2880K: cand[nr++] = &formats[1]; cand[nr++] = &formats[0]; cand[nr++] = &formats[2]; break;
    case FDT_1200K: cand[nr++] = &formats[3]; cand[nr++] = &formats[4]; break;
    case FDT_720K: cand[nr++] = &formats[2]; break;
    case FDT_360K: cand[nr++] = &f360_250; break;
    default: cand[nr++] = &formats[0]; cand[nr++] = &formats[2]; break;
    }
    int last = -ERROR_UNRECOGNIZED_MEDIA;
    for (int i = 0; i < nr; i++) {
        struct fd_geom g = *cand[i];
        int r = xfer_once(u, &g, CMD_READ, 0, 0, 1, 1);
        if (r == -ERROR_NOT_READY)
            return r;
        if (r < 0) {
            last = r == -ERROR_SECTOR_NOT_FOUND || r == -ERROR_CRC ? -ERROR_UNRECOGNIZED_MEDIA : r;
            continue;
        }
        struct fd_geom bg;
        if (valid_bpb(fdc.dma, &bg, &g)) {
            u->g = bg;
        } else {
            u->g = g;           /* not a DOS disk: the drive's format at this rate */
        }
        u->geom_ok = true;
        /* the write-protect tab: SENSE DRIVE STATUS, ST3 bit 6 */
        u8 sd[2] = { CMD_SENSE_DRIVE, (u8)u->unit }, st3 = 0;
        if (send(sd, 2) == 0 && results(&st3, 1) == 1)
            u->wp = (st3 & 0x40) != 0;
        klog(LOG_DRV, "fd%d: %u KB disk (%u cylinders, %u heads, %u sectors)%s", u->unit, u->g.sectors / 2,
             u->g.cyls, u->g.heads, u->g.spt, u->wp ? ", write protected" : "");
        return 0;
    }
    return last;
}

/* ------------------------------------------------------------------ physical I/O */
static int phys_read(struct fdunit *u, u32 lba, u32 count, u8 *buf)
{
    const struct fd_geom *g = &u->g;
    u32 per_cyl = g->spt * g->heads;
    while (count) {
        u32 cyl = lba / per_cyl, off = lba % per_cyl, n = MIN(count, per_cyl - off);
        struct cyl_cache *c = cache_find(u, cyl);
        if (!c) {
            int r = xfer(u, g, CMD_READ, cyl, 0, 1, per_cyl);
            if (r == 0) {
                c = cache_slot();
                if (!c->data)
                    c->data = kmalloc(2 * 36 * 512);
                if (c->data) {
                    memcpy(c->data, fdc.dma, per_cyl * 512);
                    c->unit = u->unit;
                    c->gen = u->gen;
                    c->cyl = cyl;
                    c->used = ticks;
                }
            } else if (r == -ERROR_NOT_READY) {
                return r;
            } else {
                /* a bad sector somewhere on the cylinder: read just what was asked */
                u32 head = off / g->spt, sec = off % g->spt + 1;
                r = xfer(u, g, CMD_READ, cyl, head, sec, n);
                if (r < 0)
                    return r;
                memcpy(buf, fdc.dma, n * 512);
                goto next;
            }
            if (!c || !c->data) {
                memcpy(buf, fdc.dma + off * 512, n * 512);
                goto next;
            }
        }
        memcpy(buf, c->data + off * 512, n * 512);
    next:
        u->reads += n;
        buf += n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

static int phys_write(struct fdunit *u, u32 lba, u32 count, const u8 *buf)
{
    const struct fd_geom *g = &u->g;
    u32 per_cyl = g->spt * g->heads;
    if (u->wp)
        return -ERROR_WRITE_PROTECT;
    while (count) {
        u32 cyl = lba / per_cyl, off = lba % per_cyl, n = MIN(count, per_cyl - off);
        memcpy(fdc.dma, buf, n * 512);
        int r = xfer(u, g, CMD_WRITE, cyl, off / g->spt, off % g->spt + 1, n);
        if (r == -ERROR_WRITE_PROTECT)
            u->wp = true;
        if (r < 0)
            return r;
        struct cyl_cache *c = cache_find(u, cyl);
        if (c)
            memcpy(c->data + off * 512, buf, n * 512);
        u->writes += n;
        buf += n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

/* ------------------------------------------------------------------ virtual I/O */
static int virt_rw(struct fdunit *u, u32 lba, u32 count, void *buf, bool write)
{
    if (!u->img)
        return -ERROR_NOT_READY;
    if (lba + count > u->g.sectors || lba + count < lba)
        return -ERROR_SECTOR_NOT_FOUND;
    if (write && u->img_ro)
        return -ERROR_WRITE_PROTECT;
    if (vfs_seek(u->img, (s64)lba * 512, SEEK_SET) < 0)
        return -ERROR_SEEK;
    int r = write ? vfs_write(u->img, buf, count * 512) : vfs_read(u->img, buf, count * 512);
    if (r < 0)
        return r;
    if ((u32)r != count * 512) {
        if (!write) {
            /* an image shorter than its format reads as unformatted sectors */
            memset((u8 *)buf + r, 0xF6, count * 512 - r);
            return 0;
        }
        return -ERROR_WRITE_FAULT;
    }
    if (write)
        u->writes += count;
    else
        u->reads += count;
    return 0;
}

/* ------------------------------------------------------------------ public */
bool fd_exists(int unit) { return unit_of(unit) != NULL; }
bool fd_is_virtual(int unit) { struct fdunit *u = unit_of(unit); return u && u->is_virtual; }
int fd_drive_type(int unit) { struct fdunit *u = unit_of(unit); return u ? u->type : FDT_NONE; }
char fd_letter(int unit) { struct fdunit *u = unit_of(unit); return u && u->attached ? u->letter : 0; }
struct blockdev *fd_blockdev(int unit) { struct fdunit *u = unit_of(unit); return u ? &u->bd : NULL; }

int fd_unit_of_letter(char letter)
{
    for (int i = 0; i < FD_UNITS; i++)
        if (units[i].exists && units[i].attached && units[i].letter == toupper(letter))
            return i;
    return -ERROR_INVALID_DRIVE;
}

void fd_drive_geom(int unit, struct fd_geom *g)
{
    struct fdunit *u = unit_of(unit);
    *g = *drive_max(u ? u->type : FDT_1440K);
    if (u && u->is_virtual && u->present)
        *g = u->g;
}

int fd_media(int unit, u32 *gen)
{
    struct fdunit *u = unit_of(unit);
    if (!u)
        return -ERROR_INVALID_DRIVE;
    ulock(u);
    bool p = poll_media(u);
    if (gen)
        *gen = u->gen;
    uunlock(u);
    return p ? 1 : 0;
}

static int ready(struct fdunit *u)
{
    if (!poll_media(u))
        return -ERROR_NOT_READY;
    if (!u->is_virtual)
        return probe(u);
    return 0;
}

int fd_geometry(int unit, struct fd_geom *g)
{
    struct fdunit *u = unit_of(unit);
    if (!u)
        return -ERROR_INVALID_DRIVE;
    ulock(u);
    int r = ready(u);
    if (r == 0)
        *g = u->g;
    uunlock(u);
    return r;
}

bool fd_write_protected(int unit)
{
    struct fdunit *u = unit_of(unit);
    if (!u)
        return false;
    ulock(u);
    bool wp = u->is_virtual ? u->img_ro : (ready(u) == 0 && u->wp);
    uunlock(u);
    return wp;
}

static int rw(struct fdunit *u, u32 lba, u32 count, void *buf, bool write)
{
    ulock(u);
    int r = ready(u);
    if (r == 0 && (lba + count > u->g.sectors || lba + count < lba))
        r = -ERROR_SECTOR_NOT_FOUND;
    if (r == 0) {
        if (u->is_virtual)
            r = virt_rw(u, lba, count, buf, write);
        else
            r = write ? phys_write(u, lba, count, buf) : phys_read(u, lba, count, buf);
    }
    uunlock(u);
    return r;
}

int fd_read(int unit, u32 lba, u32 count, void *buf)
{
    struct fdunit *u = unit_of(unit);
    return u ? rw(u, lba, count, buf, false) : -ERROR_INVALID_DRIVE;
}

int fd_write(int unit, u32 lba, u32 count, const void *buf)
{
    struct fdunit *u = unit_of(unit);
    return u ? rw(u, lba, count, (void *)buf, true) : -ERROR_INVALID_DRIVE;
}

/* the format a BIOS call addresses: the one INT 13h set, else the disk's, else the drive's */
static void chs_format(struct fdunit *u, const struct fd_geom *want, struct fd_geom *g)
{
    if (want && want->spt)
        *g = *want;
    else if (u->geom_ok || u->is_virtual)
        *g = u->g;
    else
        *g = *drive_max(u->type);
}

int fd_rw_chs(int unit, u32 cyl, u32 head, u32 sec, u32 count, void *buf, bool write, const struct fd_geom *want)
{
    struct fdunit *u = unit_of(unit);
    if (!u)
        return -ERROR_INVALID_DRIVE;
    if (!count)
        return 0;
    ulock(u);
    int r = poll_media(u) ? 0 : -ERROR_NOT_READY;
    if (r == 0 && !u->is_virtual && !u->geom_ok)
        probe(u);               /* an unformatted disk can still be addressed by CHS */
    struct fd_geom g;
    chs_format(u, want, &g);
    if (r == 0 && (!sec || sec > g.spt || head >= g.heads || cyl >= g.cyls || sec - 1 + count > g.spt * (g.heads - head)))
        r = -ERROR_SECTOR_NOT_FOUND;
    if (r == 0) {
        u32 lba = (cyl * g.heads + head) * g.spt + sec - 1;
        bool same = (u->geom_ok || u->is_virtual) && g.spt == u->g.spt && g.heads == u->g.heads;
        if (u->is_virtual) {
            r = same ? virt_rw(u, lba, count, buf, write) : -ERROR_SECTOR_NOT_FOUND;
        } else if (same) {
            r = write ? phys_write(u, lba, count, buf) : phys_read(u, lba, count, buf);
        } else {
            /* a format other than the disk's (formatting a new one): uncached */
            cache_drop(u->unit);
            if (write)
                memcpy(fdc.dma, buf, count * 512);
            r = xfer(u, &g, write ? CMD_WRITE : CMD_READ, cyl, head, sec, count);
            if (r == 0 && !write)
                memcpy(buf, fdc.dma, count * 512);
        }
    }
    uunlock(u);
    return r;
}

int fd_verify_chs(int unit, u32 cyl, u32 head, u32 sec, u32 count, const struct fd_geom *want)
{
    u8 *tmp = kmalloc(36 * 2 * 512);
    if (!tmp)
        return -ERROR_NOT_ENOUGH_MEMORY;
    int r = fd_rw_chs(unit, cyl, head, sec, count, tmp, false, want);
    kfree(tmp);
    return r;
}

int fd_format_track(int unit, u32 cyl, u32 head, u32 spt, u8 fill, const struct fd_geom *want)
{
    struct fdunit *u = unit_of(unit);
    if (!u)
        return -ERROR_INVALID_DRIVE;
    ulock(u);
    int r = poll_media(u) ? 0 : -ERROR_NOT_READY;
    struct fd_geom g;
    chs_format(u, want, &g);
    if (spt)
        g.spt = (u8)spt;
    if (r == 0 && (cyl >= g.cyls || head >= g.heads || !g.spt || g.spt > 36))
        r = -ERROR_SECTOR_NOT_FOUND;
    if (r == 0 && u->is_virtual) {
        if (u->img_ro)
            r = -ERROR_WRITE_PROTECT;
        else if (g.spt != u->g.spt || g.heads != u->g.heads)
            r = -ERROR_SECTOR_NOT_FOUND;    /* an image keeps the format it was made with */
        else {
            u8 *t = kmalloc(g.spt * 512);
            if (!t)
                r = -ERROR_NOT_ENOUGH_MEMORY;
            else {
                memset(t, fill, g.spt * 512);
                r = virt_rw(u, (cyl * g.heads + head) * g.spt, g.spt, t, true);
                kfree(t);
            }
        }
    } else if (r == 0) {
        if (fdc.need_reset)
            fdc_reset();
        cache_drop(u->unit);
        set_rate(g.rate);
        r = seek(u, cyl, head);
        if (r == 0) {
            spin_up(u->unit);
            for (u32 s = 0; s < g.spt; s++) {
                fdc.dma[s * 4] = (u8)cyl;
                fdc.dma[s * 4 + 1] = (u8)head;
                fdc.dma[s * 4 + 2] = (u8)(s + 1);
                fdc.dma[s * 4 + 3] = 2;
            }
            dma_setup(false, fdc.dma_phys, g.spt * 4);
            event_reset(fdc.irq_ev);
            u8 cmd[6] = { CMD_FORMAT | F_MFM, (u8)((head << 2) | u->unit), 2, g.spt, g.fmt_gap, fill };
            u8 res[7];
            if (send(cmd, 6) < 0 || !wait_irq(3000) || results(res, 7) < 7) {
                fdc.need_reset = true;
                r = -ERROR_NOT_READY;
            } else if (res[0] & 0xC0) {
                r = st_error(res, true);
            }
        }
        /* the disk's format may have changed */
        u->geom_ok = false;
    }
    uunlock(u);
    return r;
}

void fd_reset(int unit)
{
    struct fdunit *u = unit_of(unit);
    if (!u || u->is_virtual)
        return;
    ulock(u);
    u->cyl = -1;
    uunlock(u);
}

/* ------------------------------------------------------------------ block device */
static int bd_read(struct blockdev *d, u32 lba, u32 count, void *buf)
{
    d->reads += count;
    return rw(d->priv, lba, count, buf, false);
}

static int bd_write(struct blockdev *d, u32 lba, u32 count, const void *buf)
{
    d->writes += count;
    return rw(d->priv, lba, count, (void *)buf, true);
}

static int bd_media(struct blockdev *d, u32 *gen)
{
    struct fdunit *u = d->priv;
    return fd_media(u->unit, gen);
}

static void init_unit(struct fdunit *u, int unit, bool virt)
{
    memset(u, 0, sizeof *u);
    u->exists = true;
    u->is_virtual = virt;
    u->unit = unit;
    u->letter = 'A' + unit;
    u->cyl = -1;
    u->devid = -1;
    kmutex_init(&u->lock, virt ? "vfd" : "fd");
    snprintf(u->bd.name, sizeof u->bd.name, "%s%d", virt ? "vfd" : "fd", unit);
    u->bd.sectors = 2880;
    u->bd.sector_size = 512;
    u->bd.read = bd_read;
    u->bd.write = bd_write;
    u->bd.media = bd_media;
    u->bd.priv = u;
    u->bd.removable = true;
    u->bd.nocache = true;
}

/* motor off after a while without access */
static void motor_thread(void *arg)
{
    (void)arg;
    for (;;) {
        thread_sleep(500);
        if (!(fdc.dor & 0x30))
            continue;
        kmutex_lock(&fdc.lock);
        for (int d = 0; d < 2; d++) {
            u8 m = 0x10 << d;
            if ((fdc.dor & m) && ticks > fdc.last_use[d] + MOTOR_IDLE_MS) {
                fdc.dor &= ~m;
                outb(FDC_BASE + R_DOR, fdc.dor);
            }
        }
        kmutex_unlock(&fdc.lock);
    }
}

void fd_init(void)
{
    kmutex_init(&mount_lock, "fdmount");
    kmutex_init(&fdc.lock, "fdc");
    for (int i = 0; i < NCACHE; i++)
        fdc.cache[i].unit = -1;
    u8 types = cmos_read(0x10);
    u8 msr = inb(FDC_BASE + R_MSR);
    if (msr == 0xFF || !types) {
        klog(LOG_DRV, "floppy: no controller or no drives (CMOS %02x, MSR %02x)", types, msr);
        return;
    }
    fdc.irq_ev = event_create(false, false);
    /* the controller's DMA buffer: below 16 MB and aligned to its size, so a transfer
     * never crosses a 64 KB boundary */
    fdc.dma_phys = pmm_alloc_contig(16, 16, 16u << 20);
    if (!fdc.dma_phys) {
        klog(LOG_FAULT, "floppy: no DMA memory below 16 MB");
        return;
    }
    fdc.dma = PHYS2VIRT(fdc.dma_phys);
    irq_register(FDC_IRQ, fdc_irq, NULL, "floppy");
    fdc.dor = DOR_RESET | DOR_DMA;
    kmutex_lock(&fdc.lock);
    fdc_reset();
    u8 v = CMD_VERSION;
    u8 ver = 0;
    if (send(&v, 1) == 0)
        results(&ver, 1);
    fdc.version = ver;
    if (ver == 0x90)
        fdc_reset();            /* again, now that CONFIGURE is known to be there */
    kmutex_unlock(&fdc.lock);
    fdc.present = true;
    fdc.devid = device_add("fdc", ver == 0x90 ? "Standard Floppy Disk Controller (82077AA)"
                                              : "Standard Floppy Disk Controller",
                           DEVCLASS_FLOPPY, FDC_IRQ, FDC_DMA, FDC_BASE, 6, 0, 0);
    struct device *dv = device_get(fdc.devid);
    if (dv) {
        dv->io2_base = FDC_BASE + 7;
        dv->io2_len = 1;
    }
    for (int d = 0; d < 2; d++) {
        u8 t = d == 0 ? types >> 4 : types & 0x0F;
        if (!t || t > FDT_2880K)
            continue;
        struct fdunit *u = &units[d];
        init_unit(u, d, false);
        u->type = t;
        u->g = *drive_max(t);
        char desc[96];
        snprintf(desc, sizeof desc, "GENERIC NEC FLOPPY DISK (%s, drive %c:)", type_name(t), 'A' + d);
        u->devid = device_add("fd", desc, DEVCLASS_DISK, 0, 0, 0, 0, 0, 0);
        u->bd.devid = u->devid;
        struct device *dd = device_get(u->devid);
        if (dd)
            dd->parent = fdc.devid;
        klog(LOG_DRV, "fd%d: %s drive %c:", d, type_name(t), 'A' + d);
    }
    klog(LOG_DRV, "floppy: controller version %02x at %03x, IRQ %d, DMA %d, buffer %08x", ver, FDC_BASE, FDC_IRQ,
         FDC_DMA, fdc.dma_phys);
    thread_create_kernel("fdmotor", motor_thread, NULL, 14);
}

void fd_start(void)
{
    started = true;
    for (int i = 0; i < FD_UNITS; i++) {
        struct fdunit *u = &units[i];
        if (!u->exists || u->attached)
            continue;
        if (vfs_attach_removable(&u->bd, u->letter) == 0)
            u->attached = true;
    }
}

/* ------------------------------------------------------------------ virtual drives */
static int image_format(u32 size, struct file *f, struct fd_geom *g)
{
    for (u32 k = 0; k < sizeof formats / sizeof *formats; k++)
        if ((u32)formats[k].sectors * 512 == size) {
            *g = formats[k];
            return 0;
        }
    /* odd sizes: believe the boot sector if it describes the image */
    u8 bs[512];
    if (size < 512 || size % 512 || vfs_seek(f, 0, SEEK_SET) < 0 || vfs_read(f, bs, 512) != 512)
        return -ERROR_BAD_FORMAT;
    struct fd_geom bg;
    if (!valid_bpb(bs, &bg, &formats[0]) || bg.sectors * 512 > size)
        return -ERROR_BAD_FORMAT;
    *g = bg;
    return 0;
}

static u8 type_for(const struct fd_geom *g)
{
    if (g->spt > 18) return FDT_2880K;
    if (g->spt == 15) return FDT_1200K;
    if (g->cyls <= 42) return FDT_360K;
    if (g->spt == 18) return FDT_1440K;
    return FDT_720K;
}

int fd_mount_image(const char *path, char letter, u32 flags)
{
    kmutex_lock(&mount_lock);
    letter = letter ? toupper(letter) : 0;
    int want = -1;
    if (letter) {
        if (letter != 'A' && letter != 'B') {
            kmutex_unlock(&mount_lock);
            return -ERROR_INVALID_DRIVE;
        }
        want = letter - 'A';
        if (units[want].exists && !units[want].is_virtual) {
            kmutex_unlock(&mount_lock);
            return -ERROR_ALREADY_EXISTS;   /* a real drive has that letter */
        }
    } else {
        /* the first virtual drive with no disk, else the first free letter */
        for (int i = 0; i < FD_UNITS && want < 0; i++)
            if (units[i].exists && units[i].is_virtual && !units[i].present)
                want = i;
        for (int i = 0; i < FD_UNITS && want < 0; i++)
            if (!units[i].exists)
                want = i;
        if (want < 0) {
            kmutex_unlock(&mount_lock);
            return -ERROR_TOO_MANY_OPEN_FILES;
        }
    }
    struct file *f;
    bool ro = flags & FDM_READONLY;
    int r = ro ? -ERROR_ACCESS_DENIED : vfs_open(path, O_READ | O_WRITE, &f);
    if (r < 0) {
        ro = true;
        r = vfs_open(path, O_READ, &f);
    }
    if (r < 0) {
        kmutex_unlock(&mount_lock);
        return r;
    }
    struct fd_geom g;
    if (f->is_dir || (r = image_format(f->size, f, &g)) < 0) {
        vfs_close(f);
        kmutex_unlock(&mount_lock);
        return f->is_dir ? -ERROR_ACCESS_DENIED : r;
    }
    struct fdunit *u = &units[want];
    bool fresh = !u->exists;
    if (fresh) {
        init_unit(u, want, true);
        u->type = type_for(&g);
    }
    ulock(u);
    struct file *old = u->img;
    u->img = f;
    u->img_ro = ro;
    u->g = g;
    u->bd.sectors = g.sectors;
    strlcpy(u->image, path, sizeof u->image);
    u->present = true;
    media_changed(u);
    u->geom_ok = true;
    uunlock(u);
    if (old)
        vfs_close(old);
    if (!vdev[want]) {
        char desc[96];
        snprintf(desc, sizeof desc, "Infinity Virtual Floppy Drive (%c:)", u->letter);
        vdev[want] = device_add("vfd", desc, DEVCLASS_DISK, 0, 0, 0, 0, 0, 0) + 1;
    } else if (fresh) {
        device_set_status(vdev[want] - 1, true, 0, "This device is working properly.");
    }
    u->devid = u->bd.devid = vdev[want] - 1;
    if (!u->attached && started) {
        r = vfs_attach_removable(&u->bd, u->letter);
        if (r < 0) {
            klog(LOG_FAULT, "vfd: %c: is in use", u->letter);
            ulock(u);
            u->img = NULL;
            u->present = false;
            uunlock(u);
            vfs_close(f);
            if (fresh)
                u->exists = false;
            kmutex_unlock(&mount_lock);
            return r;
        }
        u->attached = true;
    }
    klog(LOG_DRV, "vfd: %s %s %c: (%u KB%s)", path, old ? "swapped into" : "mounted as", u->letter, g.sectors / 2,
         ro ? ", write protected" : "");
    kmutex_unlock(&mount_lock);
    return u->letter;
}

static struct fdunit *virtual_by_letter(char letter)
{
    int i = fd_unit_of_letter(letter);
    if (i < 0 || !units[i].is_virtual)
        return NULL;
    return &units[i];
}

int fd_eject(char letter)
{
    kmutex_lock(&mount_lock);
    struct fdunit *u = virtual_by_letter(letter);
    if (!u) {
        kmutex_unlock(&mount_lock);
        return -ERROR_INVALID_DRIVE;
    }
    ulock(u);
    struct file *old = u->img;
    u->img = NULL;
    if (u->present) {
        u->present = false;
        media_changed(u);
    }
    uunlock(u);
    if (old)
        vfs_close(old);
    klog(LOG_DRV, "vfd: %c: disk ejected (%s)", u->letter, u->image);
    u->image[0] = 0;
    kmutex_unlock(&mount_lock);
    return 0;
}

int fd_unmount(char letter)
{
    int r = fd_eject(letter);
    if (r < 0)
        return r;
    kmutex_lock(&mount_lock);
    struct fdunit *u = virtual_by_letter(letter);
    if (u) {
        vfs_detach_removable(u->letter);
        u->attached = false;
        u->exists = false;
        if (u->devid >= 0)
            device_set_status(u->devid, false, 24, "This device is not present (the virtual drive was removed).");
        klog(LOG_DRV, "vfd: %c: removed", u->letter);
    }
    kmutex_unlock(&mount_lock);
    return 0;
}

/* ------------------------------------------------------------------ system calls */
#define ARG(i) (a[i])
#define E(x) ((u32)-(x))

static int unit_arg(u32 x)
{
    if (x < FD_UNITS)
        return units[x].exists ? (int)x : -ERROR_INVALID_DRIVE;
    if (x < 256 && isalpha((int)x))
        return fd_unit_of_letter((char)x);
    return -ERROR_INVALID_DRIVE;
}

u32 sys_floppy(u32 n, u32 *a)
{
    switch (n) {
    case SYS_FD_INFO: {
        u32 sz = 0;
        if (copy_from_user(&sz, ARG(1), 4) < 0 || sz < 32)
            return E(ERROR_INVALID_PARAMETER);
        if (ARG(0) == FD_UNITS)
            return E(ERROR_NO_MORE_ITEMS);
        int i = unit_arg(ARG(0));
        if (i < 0)
            return (u32)i;
        struct fdunit *u = &units[i];
        struct inf_fdinfo o;
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.unit = i;
        o.letter = u->attached ? (u8)u->letter : 0;
        u32 gen = 0;
        int m = fd_media(i, &gen);
        o.media_gen = gen;
        o.type = u->type;
        o.flags = (u->is_virtual ? FDI_VIRTUAL : 0) | (m > 0 ? FDI_MEDIA : 0);
        if (m > 0) {
            struct fd_geom g;
            if (fd_geometry(i, &g) == 0) {
                o.flags |= FDI_FORMATTED;
                o.cyls = g.cyls;
                o.heads = g.heads;
                o.spt = g.spt;
                o.sectors = g.sectors;
            }
            if (fd_write_protected(i))
                o.flags |= FDI_READONLY;
        }
        strlcpy(o.image, u->image, sizeof o.image);
        if (copy_to_user(ARG(1), &o, MIN(sz, (u32)sizeof o)) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    case SYS_FD_MOUNT: {
        char tmp[MAX_PATH], path[MAX_PATH];
        if (strncpy_from_user(tmp, ARG(0), sizeof tmp) < 0)
            return E(ERROR_INVALID_PARAMETER);
        struct process *p = current->proc;
        int r = vfs_normalize(tmp, p && p->curdir[0] ? p->curdir : "C:\\", path);
        if (r < 0)
            return (u32)r;
        if (toupper(path[0]) == 'A' || toupper(path[0]) == 'B')
            return E(ERROR_NOT_SUPPORTED);      /* an image on a floppy */
        return (u32)fd_mount_image(path, (char)ARG(1), ARG(2));
    }
    case SYS_FD_EJECT:
        return (u32)fd_eject((char)ARG(0));
    case SYS_FD_UNMOUNT:
        return (u32)fd_unmount((char)ARG(0));
    case SYS_FD_SECTOR: {
        int i = unit_arg(ARG(0));
        if (i < 0)
            return (u32)i;
        u32 cnt = ARG(2);
        if (!cnt || cnt > 36)
            return E(ERROR_INVALID_PARAMETER);
        u8 *kb = kmalloc(cnt * 512);
        if (!kb)
            return E(ERROR_NOT_ENOUGH_MEMORY);
        int r;
        if (ARG(4)) {
            r = copy_from_user(kb, ARG(3), cnt * 512) < 0 ? -ERROR_INVALID_PARAMETER : fd_write(i, ARG(1), cnt, kb);
        } else {
            r = fd_read(i, ARG(1), cnt, kb);
            if (r == 0 && copy_to_user(ARG(3), kb, cnt * 512) < 0)
                r = -ERROR_INVALID_PARAMETER;
        }
        kfree(kb);
        return r < 0 ? (u32)r : cnt;
    }
    }
    return E(ERROR_INVALID_FUNCTION);
}
