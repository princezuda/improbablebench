/*
 * ATA/IDE disk driver. PIO transfers, interrupt driven: after each command
 * the requesting thread sleeps on an event that the IRQ 14/15 handler sets,
 * so a disk read never spins the CPU. During a crash dump (bcache_panic_mode)
 * the driver falls back to polling because interrupts are off.
 *
 * ATAPI devices (CD-ROM drives) get the PACKET protocol (ata_packet) and are
 * handed to the CD-ROM class driver (cdrom.c), which speaks MMC over it.
 */
#include "kernel.h"
#include "fs.h"
#include "devices.h"
#include "cdrom.h"

struct ata_chan {
    u16 io, ctl;
    int irq;
    struct kobj *done;
    volatile u8 last_status;
    struct kmutex_simple lock;
    int devid;
};

struct ata_disk {
    struct ata_chan *ch;
    int slave;
    bool lba48;
    bool atapi;
    bool packet16;              /* ATAPI: 16-byte command packets */
    u32 sectors;
    char model[41];
    char serial[21];
    struct blockdev bd;
};

static struct ata_chan chans[2] = {
    { 0x1F0, 0x3F6, 14, NULL, 0, { 0 }, -1 },
    { 0x170, 0x376, 15, NULL, 0, { 0 }, -1 },
};
static struct ata_disk disks[4];
static int ndisks;

#define REG_DATA 0
#define REG_ERR 1
#define REG_COUNT 2
#define REG_LBA0 3
#define REG_LBA1 4
#define REG_LBA2 5
#define REG_DRIVE 6
#define REG_CMD 7
#define REG_STATUS 7
#define ST_BSY 0x80
#define ST_DRDY 0x40
#define ST_DF 0x20
#define ST_DRQ 0x08
#define ST_ERR 0x01

static void ata_irq(int irq, void *ctx)
{
    struct ata_chan *c = ctx;
    c->last_status = inb(c->io + REG_STATUS);   /* reading status acknowledges the interrupt */
    if (c->done)
        event_set(c->done);
}

static int wait_not_busy(struct ata_chan *c, u32 ms)
{
    u64 end = ticks + ms;
    for (u32 spins = 0;; spins++) {
        u8 s = inb(c->io + REG_STATUS);
        if (!(s & ST_BSY))
            return s;
        if (spins > 1000 && ticks > end)
            return -1;
        if (spins > 100000 && bcache_panic_mode)
            return -1;
    }
}

/* wait for the device to raise its interrupt, then return status */
static int wait_irq(struct ata_chan *c, u32 ms)
{
    if (bcache_panic_mode || !(read_eflags() & EFLAGS_IF)) {
        int s = wait_not_busy(c, ms);
        return s;
    }
    if (kwait_one(c->done, ms) == WAIT_TIMEOUT) {
        u8 s = inb(c->io + REG_STATUS);
        if (!(s & ST_BSY))
            return s;       /* interrupt lost but the device finished */
        return -1;
    }
    return wait_not_busy(c, ms);
}

static void select_lba(struct ata_disk *d, u32 lba, u32 count)
{
    struct ata_chan *c = d->ch;
    if (d->lba48) {
        outb(c->io + REG_DRIVE, 0x40 | (d->slave << 4));
        outb(c->io + REG_COUNT, (count >> 8) & 0xFF);
        outb(c->io + REG_LBA0, (lba >> 24) & 0xFF);
        outb(c->io + REG_LBA1, 0);
        outb(c->io + REG_LBA2, 0);
        outb(c->io + REG_COUNT, count & 0xFF);
        outb(c->io + REG_LBA0, lba & 0xFF);
        outb(c->io + REG_LBA1, (lba >> 8) & 0xFF);
        outb(c->io + REG_LBA2, (lba >> 16) & 0xFF);
    } else {
        outb(c->io + REG_DRIVE, 0xE0 | (d->slave << 4) | ((lba >> 24) & 0x0F));
        outb(c->io + REG_COUNT, count & 0xFF);
        outb(c->io + REG_LBA0, lba & 0xFF);
        outb(c->io + REG_LBA1, (lba >> 8) & 0xFF);
        outb(c->io + REG_LBA2, (lba >> 16) & 0xFF);
    }
}

static int ata_rw(struct ata_disk *d, u32 lba, u32 count, void *buf, bool write)
{
    struct ata_chan *c = d->ch;
    u8 *p = buf;
    int result = 0;
    if (lba + count > d->sectors || lba + count < lba)
        return -ERROR_SEEK;
    if (!bcache_panic_mode)
        kmutex_lock(&c->lock);
    while (count && result == 0) {
        u32 n = MIN(count, d->lba48 ? 256u : 255u);
        for (int attempt = 0; attempt < 3; attempt++) {
            if (wait_not_busy(c, 2000) < 0) {
                result = -ERROR_NOT_READY;
                continue;
            }
            event_reset(c->done);
            select_lba(d, lba, n == 256 ? 0 : n);
            if (write)
                outb(c->io + REG_CMD, d->lba48 ? 0x34 : 0x30);
            else
                outb(c->io + REG_CMD, d->lba48 ? 0x24 : 0x20);
            result = 0;
            u8 *q = p;
            for (u32 s = 0; s < n; s++) {
                int st;
                if (write) {
                    /* the first DRQ after a write command raises no interrupt */
                    st = s == 0 ? wait_not_busy(c, 2000) : wait_irq(c, 5000);
                } else {
                    st = wait_irq(c, 5000);
                }
                if (st < 0 || (st & (ST_ERR | ST_DF)) || !(st & ST_DRQ)) {
                    klog(LOG_FAULT, "ATA %s: %s error at LBA %u status %02x error %02x (attempt %d)", d->bd.name,
                         write ? "write" : "read", lba + s, st & 0xFF, inb(c->io + REG_ERR), attempt + 1);
                    result = -(write ? ERROR_WRITE_FAULT : ERROR_READ_FAULT);
                    /* software reset of the channel */
                    outb(c->ctl, 0x04);
                    udelay(10);
                    outb(c->ctl, 0x00);
                    wait_not_busy(c, 1000);
                    break;
                }
                event_reset(c->done);
                if (write)
                    outsw(c->io + REG_DATA, q, 256);
                else
                    insw(c->io + REG_DATA, q, 256);
                q += 512;
            }
            if (write && result == 0) {
                int st = wait_irq(c, 5000);
                if (st < 0 || (st & (ST_ERR | ST_DF)))
                    result = -ERROR_WRITE_FAULT;
            }
            if (result == 0)
                break;
        }
        p += n * 512;
        lba += n;
        count -= n;
    }
    if (!bcache_panic_mode)
        kmutex_unlock(&c->lock);
    if (result)
        d->bd.errors++;
    return result;
}

static int bd_read(struct blockdev *b, u32 lba, u32 count, void *buf)
{
    b->reads += count;
    return ata_rw(b->priv, lba, count, buf, false);
}

static int bd_write(struct blockdev *b, u32 lba, u32 count, const void *buf)
{
    b->writes += count;
    return ata_rw(b->priv, lba, count, (void *)buf, true);
}

/* ------------------------------------------------------------------ ATAPI */
/* poll the alternate status (no interrupt acknowledge) until BSY clears,
 * sleeping between looks once the first few microseconds have passed */
static int atapi_wait_bsy(struct ata_chan *c, u32 ms)
{
    u64 end = ticks + ms;
    bool can_sleep = !bcache_panic_mode && (read_eflags() & EFLAGS_IF) && current;
    for (u32 i = 0;; i++) {
        u8 s = inb(c->ctl);
        if (s == 0xFF)
            return -1;
        if (!(s & ST_BSY))
            return s;
        if (ticks > end)
            return -1;
        if (i > 64 && can_sleep)
            thread_sleep(1);
        else
            udelay(5);
    }
}

static void atapi_device_reset(struct ata_disk *d)
{
    struct ata_chan *c = d->ch;
    outb(c->io + REG_DRIVE, 0xA0 | (d->slave << 4));
    udelay(1);
    outb(c->io + REG_CMD, 0x08);        /* DEVICE RESET: allowed even while BSY */
    udelay(10);
    if (atapi_wait_bsy(c, 3000) < 0) {
        /* still wedged: software reset of the whole channel */
        klog(LOG_FAULT, "ATAPI %s: device reset did not complete, resetting the channel", d->bd.name);
        outb(c->ctl, 0x04);
        udelay(10);
        outb(c->ctl, 0x00);
        atapi_wait_bsy(c, 3000);
    }
    inb(c->io + REG_STATUS);
}

static int atapi_packet_locked(struct ata_disk *d, const u8 *cdb, void *buf, u32 len, u32 *xfer, u32 timeout)
{
    struct ata_chan *c = d->ch;
    u8 *out = buf;
    u32 got = 0;
    *xfer = 0;
    if (atapi_wait_bsy(c, 2000) < 0)
        return -ERROR_TIMEOUT;
    outb(c->io + REG_DRIVE, 0xA0 | (d->slave << 4));
    for (int i = 0; i < 4; i++)
        inb(c->ctl);                    /* 400 ns for the select to settle */
    int s = atapi_wait_bsy(c, 1000);
    if (s < 0)
        return -ERROR_TIMEOUT;
    u32 bc = len ? MIN(len, 0xF800u) : 0xF800u;   /* byte count limit per DRQ block */
    bc &= ~1u;
    if (!bc)
        bc = 2;
    outb(c->io + REG_ERR, 0);           /* features: PIO, no overlap */
    outb(c->io + REG_LBA1, bc & 0xFF);
    outb(c->io + REG_LBA2, bc >> 8);
    event_reset(c->done);
    outb(c->io + REG_CMD, 0xA0);        /* PACKET */
    /* the device asks for the command packet with DRQ (some raise an interrupt too) */
    u64 end = ticks + 1000;
    for (u32 i = 0;; i++) {
        u8 st = inb(c->ctl);
        if (!(st & ST_BSY) && (st & ST_ERR)) {
            inb(c->io + REG_STATUS);
            return 1;
        }
        if (!(st & ST_BSY) && (st & ST_DRQ))
            break;
        if (ticks > end)
            return -ERROR_TIMEOUT;
        if (i > 64 && !bcache_panic_mode && (read_eflags() & EFLAGS_IF))
            thread_sleep(1);
        else
            udelay(5);
    }
    u16 pkt[8];
    memset(pkt, 0, sizeof pkt);
    memcpy(pkt, cdb, 12);
    event_reset(c->done);
    outsw(c->io + REG_DATA, pkt, d->packet16 ? 8 : 6);
    for (int guard = 0; guard < 4096; guard++) {
        int st = wait_irq(c, timeout);
        if (st < 0)
            return -ERROR_TIMEOUT;
        if (st & ST_ERR) {
            *xfer = got;
            return 1;
        }
        if (!(st & ST_DRQ)) {
            *xfer = got;
            return 0;                   /* command complete */
        }
        u32 n = inb(c->io + REG_LBA1) | (inb(c->io + REG_LBA2) << 8);
        if (!n)
            n = bc;
        event_reset(c->done);
        u32 room = len - got;
        u32 take = MIN(n, room) & ~1u;
        if (take)
            insw(c->io + REG_DATA, out + got, take / 2);
        u32 left = n - take;
        if (left && room > take) {
            u16 w = inw(c->io + REG_DATA);  /* odd tail of the buffer */
            out[got + take] = w & 0xFF;
            take++;
            left = left >= 2 ? left - 2 : 0;
        }
        for (u32 k = 0; k < (left + 1) / 2; k++)
            inw(c->io + REG_DATA);          /* more than the caller asked for: discard */
        got += take;
    }
    return -ERROR_GEN_FAILURE;
}

/* one MMC command block over the PACKET protocol, PIO data-in or no data.
 * 0 = good, 1 = CHECK CONDITION (the caller asks REQUEST SENSE), negative =
 * the device did not answer in time and has been reset */
int ata_packet(void *h, const u8 cdb[12], void *buf, u32 len, u32 *xfer, u32 timeout_ms)
{
    struct ata_disk *d = h;
    struct ata_chan *c = d->ch;
    if (!bcache_panic_mode)
        kmutex_lock(&c->lock);
    int r = atapi_packet_locked(d, cdb, buf, len, xfer, timeout_ms);
    if (r < 0) {
        klog(LOG_FAULT, "ATAPI %s: command %02x timed out, resetting the device", d->bd.name, cdb[0]);
        atapi_device_reset(d);
        d->bd.errors++;
    }
    if (!bcache_panic_mode)
        kmutex_unlock(&c->lock);
    return r;
}

int ata_flush_cache(void)
{
    for (int i = 0; i < ndisks; i++) {
        struct ata_disk *d = &disks[i];
        if (d->atapi)
            continue;
        struct ata_chan *c = d->ch;
        if (wait_not_busy(c, 1000) < 0)
            continue;
        outb(c->io + REG_DRIVE, 0xE0 | (d->slave << 4));
        outb(c->io + REG_CMD, d->lba48 ? 0xEA : 0xE7);
        wait_not_busy(c, 5000);
    }
    return 0;
}

static void fix_string(char *dst, const u16 *src, int words)
{
    for (int i = 0; i < words; i++) {
        dst[i * 2] = src[i] >> 8;
        dst[i * 2 + 1] = src[i] & 0xFF;
    }
    dst[words * 2] = 0;
    for (int i = words * 2 - 1; i >= 0 && dst[i] == ' '; i--)
        dst[i] = 0;
}

static void probe(struct ata_chan *c, int slave)
{
    outb(c->io + REG_DRIVE, 0xA0 | (slave << 4));
    udelay(400);
    if (inb(c->io + REG_STATUS) == 0xFF)
        return;     /* floating bus */
    outb(c->io + REG_COUNT, 0);
    outb(c->io + REG_LBA0, 0);
    outb(c->io + REG_LBA1, 0);
    outb(c->io + REG_LBA2, 0);
    outb(c->io + REG_CMD, 0xEC);    /* IDENTIFY */
    udelay(100);
    u8 st = inb(c->io + REG_STATUS);
    if (st == 0)
        return;
    bool atapi = false;
    int s = wait_not_busy(c, 1000);
    if (s < 0)
        return;
    u8 l1 = inb(c->io + REG_LBA1), l2 = inb(c->io + REG_LBA2);
    if ((l1 == 0x14 && l2 == 0xEB) || (l1 == 0x69 && l2 == 0x96)) {
        atapi = true;
        outb(c->io + REG_CMD, 0xA1);    /* IDENTIFY PACKET */
        udelay(100);
        s = wait_not_busy(c, 1000);
    } else if (l1 || l2) {
        return;
    }
    for (int i = 0; i < 100000; i++) {
        s = inb(c->io + REG_STATUS);
        if (s & (ST_DRQ | ST_ERR))
            break;
    }
    if (!(s & ST_DRQ))
        return;
    u16 id[256];
    insw(c->io + REG_DATA, id, 256);
    if (ndisks >= 4)
        return;
    struct ata_disk *d = &disks[ndisks];
    memset(d, 0, sizeof *d);
    d->ch = c;
    d->slave = slave;
    d->atapi = atapi;
    fix_string(d->model, id + 27, 20);
    fix_string(d->serial, id + 10, 10);
    if (atapi)
        d->packet16 = (id[0] & 3) == 1;
    if (!atapi) {
        d->lba48 = (id[83] & (1 << 10)) != 0;
        u32 s28 = id[60] | ((u32)id[61] << 16);
        u32 s48 = id[100] | ((u32)id[101] << 16);
        d->sectors = (d->lba48 && s48) ? s48 : s28;
    }
    int idx = (c == &chans[1] ? 2 : 0) + slave;
    snprintf(d->bd.name, sizeof d->bd.name, "hd%c", 'a' + idx);
    d->bd.sectors = d->sectors;
    d->bd.sector_size = atapi ? 2048 : 512;
    d->bd.read = bd_read;
    d->bd.write = bd_write;
    d->bd.priv = d;
    char desc[96];
    snprintf(desc, sizeof desc, "%s %s", atapi ? "CD-ROM" : "Disk", d->model[0] ? d->model : "IDE device");
    d->bd.devid = device_add(atapi ? "atapi" : "ata", desc, atapi ? DEVCLASS_CDROM : DEVCLASS_DISK, c->irq, 0, c->io, 8,
                             0, 0);
    struct device *dv = device_get(d->bd.devid);
    if (dv) {
        dv->io2_base = c->ctl;
        dv->io2_len = 1;
    }
    klog(LOG_DRV, "ATA %s: %s \"%s\" %u sectors (%u MB)%s", d->bd.name, atapi ? "ATAPI" : "ATA", d->model,
         d->sectors, d->sectors / 2048, d->lba48 ? " LBA48" : " LBA28");
    ndisks++;
    if (!atapi) {
        blockdev_register(&d->bd);
        partitions_scan(&d->bd);
    } else {
        char fw[9];
        fix_string(fw, id + 23, 4);
        klog(LOG_DRV, "ATAPI %s: device type %02x, %d-byte packets, DRQ type %u, firmware %s", d->bd.name,
             (id[0] >> 8) & 0x1F, d->packet16 ? 16 : 12, (id[0] >> 5) & 3, fw);
        cdrom_register(d->model, d->bd.devid, false, ata_packet, d);
    }
}

void ata_init(void)
{
    for (int i = 0; i < 2; i++) {
        struct ata_chan *c = &chans[i];
        kmutex_init(&c->lock, i ? "ata1" : "ata0");
        c->done = event_create(false, false);
        if (inb(c->io + REG_STATUS) == 0xFF)
            continue;
        outb(c->ctl, 0x00);     /* nIEN = 0: interrupts on */
        irq_register(c->irq, ata_irq, c, i ? "secondary IDE" : "primary IDE");
        c->devid = device_add("ata", i ? "Secondary IDE controller (dual fifo)" : "Primary IDE controller (dual fifo)",
                              DEVCLASS_HDC, c->irq, 0, c->io, 8, 0, 0);
        probe(c, 0);
        probe(c, 1);
        inb(c->io + REG_STATUS);
    }
}
