/* Block devices, MBR partitions and the sector cache. */
#include "kernel.h"
#include "fs.h"

#define MAX_BDEV 16
static struct blockdev *bdevs[MAX_BDEV];
static int nbdev;

int blockdev_register(struct blockdev *d)
{
    if (nbdev >= MAX_BDEV)
        return -1;
    bdevs[nbdev++] = d;
    return nbdev - 1;
}

struct blockdev *blockdev_get(int i) { return (i >= 0 && i < nbdev) ? bdevs[i] : NULL; }
int blockdev_count(void) { return nbdev; }

static int part_read(struct blockdev *d, u32 lba, u32 count, void *buf)
{
    if (lba + count > d->sectors)
        return -ERROR_SEEK;
    return d->parent->read(d->parent, d->offset + lba, count, buf);
}

static int part_write(struct blockdev *d, u32 lba, u32 count, const void *buf)
{
    if (lba + count > d->sectors)
        return -ERROR_SEEK;
    if (d->readonly)
        return -ERROR_WRITE_PROTECT;
    return d->parent->write(d->parent, d->offset + lba, count, buf);
}

int blk_read(struct blockdev *d, u32 lba, u32 count, void *buf) { return d->read(d, lba, count, buf); }
int blk_write(struct blockdev *d, u32 lba, u32 count, const void *buf) { return d->write(d, lba, count, buf); }

static void add_part(struct blockdev *disk, int n, u8 type, u32 start, u32 count)
{
    struct blockdev *p = kzalloc(sizeof *p);
    snprintf(p->name, sizeof p->name, "%s%d", disk->name, n);
    p->sectors = count;
    p->sector_size = 512;
    p->read = part_read;
    p->write = part_write;
    p->parent = disk;
    p->offset = start;
    p->priv = (void *)(u32)type;
    p->devid = disk->devid;
    blockdev_register(p);
    klog(LOG_DRV, "partition %s: type %02x start %u size %u MB", p->name, type, start, count / 2048);
}

void partitions_scan(struct blockdev *d)
{
    u8 *mbr = kmalloc(512);
    if (!mbr)
        return;
    if (d->read(d, 0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA) {
        kfree(mbr);
        return;
    }
    /* a bare FAT volume with no partition table (superfloppy) */
    if ((mbr[0] == 0xEB || mbr[0] == 0xE9) && (mbr[0x0B] | (mbr[0x0C] << 8)) == 512 &&
        !memcmp(mbr + 0x36, "FAT", 3)) {
        add_part(d, 0, 0x06, 0, d->sectors);
        kfree(mbr);
        return;
    }
    int n = 1;
    for (int i = 0; i < 4; i++) {
        u8 *e = mbr + 446 + i * 16;
        u8 type = e[4];
        u32 start = e[8] | (e[9] << 8) | (e[10] << 16) | ((u32)e[11] << 24);
        u32 count = e[12] | (e[13] << 8) | (e[14] << 16) | ((u32)e[15] << 24);
        if (!type || !count || start + count > d->sectors)
            continue;
        if (type == 0x05 || type == 0x0F) {
            /* extended partition chain */
            u32 ext = start, cur = start;
            u8 *ebr = kmalloc(512);
            for (int guard = 0; guard < 24 && ebr; guard++) {
                if (d->read(d, cur, 1, ebr) < 0 || ebr[510] != 0x55)
                    break;
                u8 *l = ebr + 446;
                u32 ls = l[8] | (l[9] << 8) | (l[10] << 16) | ((u32)l[11] << 24);
                u32 lc = l[12] | (l[13] << 8) | (l[14] << 16) | ((u32)l[15] << 24);
                if (l[4] && lc)
                    add_part(d, 4 + guard + 1, l[4], cur + ls, lc);
                u8 *nx = ebr + 446 + 16;
                u32 ns = nx[8] | (nx[9] << 8) | (nx[10] << 16) | ((u32)nx[11] << 24);
                if (!nx[4] || !ns)
                    break;
                cur = ext + ns;
            }
            kfree(ebr);
            continue;
        }
        add_part(d, n++, type, start, count);
    }
    kfree(mbr);
}

/* ------------------------------------------------------------------ cache */
#define BLK 4096
#define SPB (BLK / 512)
#define NBUCKETS 256
#define MAX_BLOCKS 1024        /* 4 MB of cache */

struct cblock {
    struct blockdev *dev;
    u32 blkno;
    u8 *data;
    u8 valid;           /* per-sector bitmap */
    u8 dirty;           /* per-sector bitmap */
    struct cblock *hnext;
    struct list lru;
    u64 dirty_since;
};

static struct cblock *buckets[NBUCKETS];
static struct list lru = LIST_INIT(lru);
static int nblocks;
static struct kmutex_simple cache_lock;
volatile bool bcache_panic_mode;
static bool cache_ready;

static u32 hash(struct blockdev *d, u32 b) { return ((u32)d * 31 + b * 2654435761u) % NBUCKETS; }

static struct cblock *lookup(struct blockdev *d, u32 b)
{
    for (struct cblock *c = buckets[hash(d, b)]; c; c = c->hnext)
        if (c->dev == d && c->blkno == b)
            return c;
    return NULL;
}

static void unhash(struct cblock *c)
{
    struct cblock **pp = &buckets[hash(c->dev, c->blkno)];
    while (*pp && *pp != c)
        pp = &(*pp)->hnext;
    if (*pp)
        *pp = c->hnext;
}

static int write_dirty(struct cblock *c)
{
    if (!c->dirty)
        return 0;
    u32 base = c->blkno * SPB;
    int r = 0;
    /* write contiguous runs of dirty sectors */
    for (int s = 0; s < SPB;) {
        if (!(c->dirty & (1 << s))) {
            s++;
            continue;
        }
        int e = s;
        while (e < SPB && (c->dirty & (1 << e)))
            e++;
        int rr = c->dev->write(c->dev, base + s, e - s, c->data + s * 512);
        if (rr < 0)
            r = rr;
        s = e;
    }
    if (r == 0)
        c->dirty = 0;
    return r;
}

static struct cblock *get_block(struct blockdev *d, u32 b)
{
    struct cblock *c = lookup(d, b);
    if (c) {
        list_del(&c->lru);
        list_add_head(&lru, &c->lru);
        return c;
    }
    if (nblocks < MAX_BLOCKS) {
        c = kzalloc(sizeof *c);
        c->data = kmalloc(BLK);
        if (!c || !c->data)
            return NULL;
        nblocks++;
    } else {
        /* evict least recently used clean block (flush if needed) */
        struct list *it = lru.prev;
        c = container_of(it, struct cblock, lru);
        if (c->dirty)
            write_dirty(c);
        list_del(&c->lru);
        unhash(c);
    }
    c->dev = d;
    c->blkno = b;
    c->valid = 0;
    c->dirty = 0;
    u32 h = hash(d, b);
    c->hnext = buckets[h];
    buckets[h] = c;
    list_add_head(&lru, &c->lru);
    return c;
}

static int fill(struct cblock *c, u8 need)
{
    if ((c->valid & need) == need)
        return 0;
    u32 base = c->blkno * SPB;
    u32 n = SPB;
    if (base + n > c->dev->sectors)
        n = c->dev->sectors - base;
    /* read the whole block, keeping any dirty sectors we already hold */
    u8 *tmp = c->valid ? kmalloc(BLK) : c->data;
    int r = c->dev->read(c->dev, base, n, tmp);
    if (r < 0) {
        if (tmp != c->data)
            kfree(tmp);
        return r;
    }
    if (tmp != c->data) {
        for (u32 s = 0; s < n; s++)
            if (!(c->valid & (1 << s)))
                memcpy(c->data + s * 512, tmp + s * 512, 512);
        kfree(tmp);
    }
    c->valid = (u8)((1u << n) - 1);
    return 0;
}

int bcache_read(struct blockdev *d, u32 lba, void *buf, u32 bytes)
{
    u8 *p = buf;
    if (!cache_ready || bcache_panic_mode || d->nocache)
        return d->read(d, lba, (bytes + 511) / 512, buf);
    kmutex_lock(&cache_lock);
    int r = 0;
    while (bytes) {
        u32 b = lba / SPB, s = lba % SPB;
        u32 nsec = MIN((bytes + 511) / 512, SPB - s);
        struct cblock *c = get_block(d, b);
        if (!c) {
            r = -ERROR_NOT_ENOUGH_MEMORY;
            break;
        }
        u8 need = 0;
        for (u32 k = s; k < s + nsec; k++)
            need |= 1 << k;
        if ((r = fill(c, need)) < 0)
            break;
        u32 n = MIN(bytes, nsec * 512);
        memcpy(p, c->data + s * 512, n);
        p += n;
        bytes -= n;
        lba += nsec;
    }
    kmutex_unlock(&cache_lock);
    return r;
}

int bcache_write(struct blockdev *d, u32 lba, const void *buf, u32 bytes, bool sync)
{
    const u8 *p = buf;
    if (!cache_ready || bcache_panic_mode || d->nocache)
        return d->write(d, lba, (bytes + 511) / 512, buf);
    kmutex_lock(&cache_lock);
    int r = 0;
    while (bytes) {
        u32 b = lba / SPB, s = lba % SPB;
        u32 nsec = MIN((bytes + 511) / 512, SPB - s);
        struct cblock *c = get_block(d, b);
        if (!c) {
            r = -ERROR_NOT_ENOUGH_MEMORY;
            break;
        }
        u32 n = MIN(bytes, nsec * 512);
        if (n % 512) {
            /* partial sector: make sure it is loaded first */
            u8 need = 1 << (s + nsec - 1);
            if ((r = fill(c, need)) < 0)
                break;
        }
        memcpy(c->data + s * 512, p, n);
        for (u32 k = s; k < s + nsec; k++) {
            c->valid |= 1 << k;
            c->dirty |= 1 << k;
        }
        if (!c->dirty_since)
            c->dirty_since = ticks;
        if (sync) {
            r = write_dirty(c);
            if (r < 0)
                break;
        }
        p += n;
        bytes -= n;
        lba += nsec;
    }
    kmutex_unlock(&cache_lock);
    return r;
}

void bcache_flush(struct blockdev *d)
{
    if (!cache_ready)
        return;
    kmutex_lock(&cache_lock);
    struct list *it;
    list_for_each(it, &lru) {
        struct cblock *c = container_of(it, struct cblock, lru);
        if ((!d || c->dev == d) && c->dirty) {
            write_dirty(c);
            c->dirty_since = 0;
        }
    }
    kmutex_unlock(&cache_lock);
}

void bcache_invalidate(struct blockdev *d)
{
    kmutex_lock(&cache_lock);
    struct list *it;
    list_for_each(it, &lru) {
        struct cblock *c = container_of(it, struct cblock, lru);
        if (c->dev == d && !c->dirty)
            c->valid = 0;
    }
    kmutex_unlock(&cache_lock);
}

/* crash path: no locks, polled I/O */
void bcache_panic_flush(void)
{
    bcache_panic_mode = true;
    struct list *it;
    for (it = lru.next; it && it != &lru; it = it->next) {
        struct cblock *c = container_of(it, struct cblock, lru);
        if (c->dirty)
            write_dirty(c);
    }
}

static void flusher(void *arg)
{
    (void)arg;
    for (;;) {
        thread_sleep(1000);
        bcache_flush(NULL);
    }
}

void bcache_init(void)
{
    kmutex_init(&cache_lock, "bcache");
    cache_ready = true;
    thread_create_kernel("bflush", flusher, NULL, 14);
}
