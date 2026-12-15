/*
 * CD-ROM class driver. Speaks MMC (the SCSI command set of CD drives) over a
 * packet function supplied by the transport: ATAPI (ata.c) or the virtual
 * image-file drive (vcd.c). It owns, per unit:
 *
 *   - the disc state: TEST UNIT READY / REQUEST SENSE interpretation, READ
 *     CAPACITY, READ TOC (formats 0 and 1), media change detection (UNIT
 *     ATTENTION, "medium not present") by a poll thread and on every
 *     file-system entry, and the remount of the ISO 9660 file system;
 *   - a sector cache (2048-byte sectors with read-ahead) for the file system;
 *   - CD audio: digital extraction (READ CD of CD-DA frames) streamed into the
 *     mixer on a kernel thread, or, on drives that cannot extract, the
 *     drive's own analog output (PLAY AUDIO MSF, PAUSE/RESUME, READ
 *     SUB-CHANNEL);
 *   - the tray (START STOP UNIT, PREVENT ALLOW MEDIUM REMOVAL);
 *   - the SYS_CD_* system calls.
 *
 * Every command has a timeout, and a transport timeout resets the device, so
 * a missing or bad disc makes calls fail instead of blocking.
 */
#include "cd_int.h"
#include "fs/fat.h"
#include "devices.h"
#include "proc.h"
#include "sound.h"
int snd_write_ex(int id, const void *src, u32 bytes, bool block, u32 timeout_ms, bool user);

static struct cdrom units[CD_MAX_UNITS];
static int nunits;
static bool started;

#define T_SHORT 4000
#define T_READ  10000

static inline u32 be32(const u8 *p) { return ((u32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline void put_be32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

struct cdrom *cd_unit(int unit)
{
    if (unit < 0 || unit >= CD_MAX_UNITS || !units[unit].used)
        return NULL;
    return &units[unit];
}

struct cdrom *cd_resolve(u32 x)
{
    if ((x >= 'A' && x <= 'Z') || (x >= 'a' && x <= 'z')) {
        char l = toupper((int)x);
        for (int i = 0; i < CD_MAX_UNITS; i++)
            if (units[i].used && units[i].letter == l)
                return &units[i];
        return NULL;
    }
    return cd_unit((int)x);
}

/* ------------------------------------------------------------------ commands */
int cd_cmd(struct cdrom *cd, const u8 *cdb, void *buf, u32 len, u32 *xfer, u32 timeout)
{
    u32 x = 0;
    cd->last_io = ticks;
    int r = cd->packet(cd->h, cdb, buf, len, &x, timeout);
    if (xfer)
        *xfer = x;
    if (r == 0)
        return 0;
    if (r < 0)
        return -ERROR_NOT_READY;
    u8 rs[12] = { 0x03, 0, 0, 0, 18, 0 };
    u8 sense[18];
    memset(sense, 0, sizeof sense);
    u32 sx = 0;
    if (cd->packet(cd->h, rs, sense, 18, &sx, T_SHORT) != 0 || sx < 14)
        return -ERROR_GEN_FAILURE;
    memcpy(cd->sense, sense, sizeof sense);
    u8 key = sense[2] & 0x0F, asc = sense[12], ascq = sense[13];
    switch (key) {
    case 0:
    case 1:                             /* no sense / recovered error */
        return 0;
    case 2:                             /* not ready */
        if (asc == 0x3A) {
            if (cd->media)
                cd->changed = true;
            cd->door_open = ascq == 0x02;
        }
        return -ERROR_NOT_READY;
    case 6:                             /* unit attention: disc changed, reset */
        cd->changed = true;
        return -ERROR_MEDIA_CHANGED;
    case 5:
        if (asc == 0x21)
            return -ERROR_SECTOR_NOT_FOUND;
        return -ERROR_INVALID_FUNCTION;
    case 3:
    case 4:
        return -ERROR_READ_FAULT;
    default:
        return -ERROR_GEN_FAILURE;
    }
}

static int cmd_tur(struct cdrom *cd)
{
    u8 c[12] = { 0x00 };
    return cd_cmd(cd, c, NULL, 0, NULL, T_SHORT);
}

static int cmd_read10(struct cdrom *cd, u32 lba, u32 n, void *buf)
{
    u8 c[12] = { 0x28 };
    put_be32(c + 2, lba);
    c[7] = n >> 8;
    c[8] = n;
    u32 x;
    int r = cd_cmd(cd, c, buf, n * CD_SECTOR, &x, T_READ);
    if (r == 0 && x < n * CD_SECTOR)
        r = -ERROR_READ_FAULT;
    return r;
}

/* READ CD: type 0 any, 1 CD-DA; flags 0x10 user data, 0xF8 everything */
static int cmd_readcd(struct cdrom *cd, u32 lba, u32 n, void *buf, u8 type, u8 flags, u32 bps)
{
    u8 c[12] = { 0xBE };
    c[1] = type << 2;
    put_be32(c + 2, lba);
    c[6] = n >> 16;
    c[7] = n >> 8;
    c[8] = n;
    c[9] = flags;
    u32 x;
    int r = cd_cmd(cd, c, buf, n * bps, &x, T_READ);
    if (r == 0 && x < n * bps)
        r = -ERROR_READ_FAULT;
    return r;
}

static int read_retry(struct cdrom *cd, u32 lba, u32 n, void *buf, bool raw, bool audio)
{
    int r = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (raw)
            r = cmd_readcd(cd, lba, n, buf, audio ? 1 : 0, audio ? 0x10 : 0xF8, CD_RAW_SECTOR);
        else
            r = cmd_read10(cd, lba, n, buf);
        if (r == 0 || r == -ERROR_MEDIA_CHANGED || r == -ERROR_NOT_READY || r == -ERROR_SECTOR_NOT_FOUND ||
            r == -ERROR_INVALID_FUNCTION)
            break;
    }
    return r;
}

/* ------------------------------------------------------------------ sector cache */
#define CC_ENTRIES 256
#define CC_RA 8
struct cc_ent {
    struct cdrom *cd;
    u32 gen, lba;
    u64 used;
    u8 *data;
};
static struct cc_ent cc[CC_ENTRIES];
static struct kmutex_simple cc_lock;
static u64 cc_clock;

static struct cc_ent *cc_find(struct cdrom *cd, u32 lba)
{
    for (int i = 0; i < CC_ENTRIES; i++)
        if (cc[i].cd == cd && cc[i].lba == lba && cc[i].gen == cd->media_gen && cc[i].data)
            return &cc[i];
    return NULL;
}

static void cc_put(struct cdrom *cd, u32 lba, const u8 *data)
{
    struct cc_ent *e = cc_find(cd, lba);
    if (!e) {
        e = &cc[0];
        for (int i = 0; i < CC_ENTRIES; i++) {
            if (!cc[i].data || !cc[i].cd) {
                e = &cc[i];
                break;
            }
            if (cc[i].used < e->used)
                e = &cc[i];
        }
        if (!e->data)
            e->data = kmalloc(CD_SECTOR);
        if (!e->data)
            return;
    }
    e->cd = cd;
    e->lba = lba;
    e->gen = cd->media_gen;
    e->used = ++cc_clock;
    memcpy(e->data, data, CD_SECTOR);
}

static void cc_flush(struct cdrom *cd)
{
    kmutex_lock(&cc_lock);
    for (int i = 0; i < CC_ENTRIES; i++)
        if (cc[i].cd == cd)
            cc[i].cd = NULL;
    kmutex_unlock(&cc_lock);
}

int cd_read_cooked(struct cdrom *cd, u32 lba, u32 count, void *buf)
{
    u8 *p = buf;
    if (!cd->media)
        return -ERROR_NOT_READY;
    if (cd->changed)
        return -ERROR_MEDIA_CHANGED;
    if (lba >= cd->capacity || count > cd->capacity - lba)
        return -ERROR_SECTOR_NOT_FOUND;
    while (count) {
        if (count >= 8) {
            /* bulk file data: straight into the caller's buffer */
            u32 n = MIN(count, 32u);
            int r = read_retry(cd, lba, n, p, false, false);
            if (r < 0)
                return r;
            p += n * CD_SECTOR;
            lba += n;
            count -= n;
            continue;
        }
        kmutex_lock(&cc_lock);
        struct cc_ent *e = cc_find(cd, lba);
        if (e) {
            e->used = ++cc_clock;
            memcpy(p, e->data, CD_SECTOR);
            kmutex_unlock(&cc_lock);
        } else {
            kmutex_unlock(&cc_lock);
            u32 n = MIN((u32)CC_RA, cd->capacity - lba);
            u8 *tmp = kmalloc(n * CD_SECTOR);
            if (!tmp)
                return -ERROR_NOT_ENOUGH_MEMORY;
            int r = read_retry(cd, lba, n, tmp, false, false);
            if (r < 0 && n > 1) {
                n = 1;              /* read-ahead ran into a bad or non-data sector */
                r = read_retry(cd, lba, 1, tmp, false, false);
            }
            if (r < 0) {
                kfree(tmp);
                return r;
            }
            kmutex_lock(&cc_lock);
            for (u32 i = 0; i < n; i++)
                cc_put(cd, lba + i, tmp + i * CD_SECTOR);
            kmutex_unlock(&cc_lock);
            memcpy(p, tmp, CD_SECTOR);
            kfree(tmp);
        }
        p += CD_SECTOR;
        lba++;
        count--;
    }
    return 0;
}

static int bd_read(struct blockdev *b, u32 lba, u32 count, void *buf)
{
    struct cdrom *cd = b->priv;
    kmutex_lock(&cd->lock);
    int r = cd_read_cooked(cd, lba, count, buf);
    kmutex_unlock(&cd->lock);
    return r;
}

static int bd_write(struct blockdev *b, u32 lba, u32 count, const void *buf) { return -ERROR_WRITE_PROTECT; }

/* ------------------------------------------------------------------ disc scan */
static int read_toc(struct cdrom *cd, struct cd_toc *t)
{
    u8 *buf = kzalloc(4 + 8 * 101);
    if (!buf)
        return -ERROR_NOT_ENOUGH_MEMORY;
    u8 c[12] = { 0x43, 0, 0, 0, 0, 0, 1, (4 + 8 * 101) >> 8, (4 + 8 * 101) & 0xFF, 0 };
    u32 x;
    int r = cd_cmd(cd, c, buf, 4 + 8 * 101, &x, T_SHORT);
    memset(t, 0, sizeof *t);
    if (r == 0 && x >= 12) {
        u32 len = MIN((u32)((buf[0] << 8 | buf[1]) + 2), x);
        t->first = buf[2];
        t->last = buf[3];
        for (u32 o = 4; o + 8 <= len; o += 8) {
            u8 *d = buf + o;
            if (d[2] == 0xAA) {
                t->leadout = be32(d + 4);
                continue;
            }
            if (d[2] < 1 || d[2] > 99 || t->ntracks >= 99)
                continue;
            struct cd_track *k = &t->t[t->ntracks++];
            k->number = d[2];
            k->control = d[1] & 0x0F;
            k->is_data = (k->control & 4) != 0;
            k->start = be32(d + 4);
            k->session = 1;
        }
        for (int i = 0; i < t->ntracks; i++) {
            u32 end = i + 1 < t->ntracks ? t->t[i + 1].start : t->leadout;
            t->t[i].length = end > t->t[i].start ? end - t->t[i].start : 0;
        }
        if (!t->ntracks)
            r = -ERROR_READ_FAULT;
    } else if (r == 0) {
        r = -ERROR_READ_FAULT;
    }
    /* session info: where the last session's file system starts */
    t->sessions = 1;
    if (r == 0) {
        u8 s[12];
        memset(s, 0, sizeof s);
        u8 c1[12] = { 0x43, 0, 1, 0, 0, 0, 0, 0, 12, 0x40 };
        if (cd_cmd(cd, c1, s, 12, &x, T_SHORT) == 0 && x >= 12) {
            t->sessions = s[3] ? s[3] : 1;
            t->last_session_start = be32(s + 8);
            if (t->last_session_start >= t->leadout)
                t->last_session_start = 0;
        }
    }
    kfree(buf);
    return r;
}

static void read_upc(struct cdrom *cd)
{
    u8 b[24];
    memset(b, 0, sizeof b);
    memset(cd->upc, 0, sizeof cd->upc);
    u8 c[12] = { 0x42, 0, 0x40, 0x02, 0, 0, 0, 0, 24, 0 };
    u32 x;
    if (cd_cmd(cd, c, b, 24, &x, T_SHORT) == 0 && x >= 22 && (b[8] & 0x80)) {
        memcpy(cd->upc, b + 9, 13);
        cd->upc[13] = 0;
    }
}

static void media_gone(struct cdrom *cd, const char *why)
{
    if (cd->media)
        klog(LOG_DRV, "cd%d (%c:): %s", cd->unit, cd->letter ? cd->letter : '-', why);
    cd_audio_stop_now(cd);
    if (cd->fs) {
        cdfs_free(cd->fs);
        cd->fs = NULL;
    }
    if (cd->media)
        cd->media_gen++;
    cd->media = false;
    cd->has_audio = cd->has_data = cd->dae = false;
    cd->capacity = 0;
    memset(&cd->toc, 0, sizeof cd->toc);
    cc_flush(cd);
}

/* called with the volume lock (if any) and the unit lock held */
static void rescan_locked(struct cdrom *cd)
{
    int r = 0;
    for (int i = 0; i < 4; i++) {
        r = cmd_tur(cd);
        if (r != -ERROR_MEDIA_CHANGED)
            break;
    }
    bool was = cd->media;
    u32 old_id = cd->disc_id;
    cd->changed = false;
    if (r < 0) {
        media_gone(cd, cd->door_open ? "tray opened, disc removed" : "disc removed");
        return;
    }
    cd->door_open = false;
    /* a new disc (or the same one again): throw away everything cached */
    if (cd->fs) {
        cdfs_free(cd->fs);
        cd->fs = NULL;
    }
    cc_flush(cd);
    cd_audio_stop_now(cd);
    struct cd_toc t;
    r = read_toc(cd, &t);
    if (r < 0) {
        if (r == -ERROR_MEDIA_CHANGED)
            cd->changed = true;
        media_gone(cd, "disc unreadable (no table of contents)");
        return;
    }
    u8 cap[8];
    u32 x;
    u8 c[12] = { 0x25 };
    u32 capacity = t.leadout;
    if (cd_cmd(cd, c, cap, 8, &x, T_SHORT) == 0 && x >= 8 && be32(cap) + 1 >= capacity)
        capacity = be32(cap) + 1;
    cd->toc = t;
    cd->capacity = capacity;
    cd->has_audio = cd->has_data = false;
    for (int i = 0; i < t.ntracks; i++) {
        if (t.t[i].is_data)
            cd->has_data = true;
        else
            cd->has_audio = true;
    }
    cd->media = true;
    cd->media_gen++;
    read_upc(cd);
    /* can the drive hand us the audio digitally? */
    cd->dae = false;
    if (cd->has_audio) {
        u8 *tmp = kmalloc(CD_RAW_SECTOR);
        for (int i = 0; tmp && i < t.ntracks; i++)
            if (!t.t[i].is_data) {
                cd->dae = cmd_readcd(cd, t.t[i].start, 1, tmp, 1, 0x10, CD_RAW_SECTOR) == 0;
                break;
            }
        kfree(tmp);
    }
    u32 crc = crc32(0, &t, sizeof t);
    if (cd->has_data) {
        struct cdfs *m;
        u32 base = t.last_session_start;
        if (cdfs_mount(cd, base, &m) == 0 || (base && cdfs_mount(cd, 0, &m) == 0)) {
            cd->fs = m;
            crc = crc32(crc, &(u32){ cdfs_vd_crc(m) }, 4);
        }
    }
    cd->disc_id = crc;
    klog(LOG_DRV, "cd%d (%c:): %s disc, tracks %u-%u, %u sectors%s%s%s%s%s", cd->unit, cd->letter ? cd->letter : '-',
         was && old_id == crc ? "same" : "new", t.first, t.last, capacity,
         cd->fs ? ", ISO 9660 \"" : cd->has_data ? ", data track without a file system" : ", audio only",
         cd->fs ? cdfs_label(cd->fs) : "", cd->fs ? "\"" : "", cd->has_audio ? (cd->dae ? ", digital audio" : ", analog audio") : "",
         cd->upc[0] ? ", catalog number present" : "");
}

void cd_rescan(struct cdrom *cd)
{
    struct volume *v = cd->vol;
    if (v)
        kmutex_lock(&v->lock);
    kmutex_lock(&cd->lock);
    rescan_locked(cd);
    kmutex_unlock(&cd->lock);
    if (v)
        kmutex_unlock(&v->lock);
}

/* ------------------------------------------------------------------ units and letters */
int cdrom_register(const char *model, int devid, bool is_virtual, cd_packet_fn fn, void *h)
{
    int u = -1;
    u32 f = irq_save();
    for (int i = 0; i < CD_MAX_UNITS; i++)
        if (!units[i].used && !(units[i].vol && !is_virtual)) {
            /* virtual drives reuse any free slot; a slot keeps its volume forever */
            u = i;
            break;
        }
    if (u < 0) {
        irq_restore(f);
        return -ERROR_TOO_MANY_OPEN_FILES;
    }
    struct cdrom *cd = &units[u];
    /* a slot keeps its volume, its player thread and that thread's event */
    struct volume *keep = cd->vol;
    struct thread *pt = cd->pl.t;
    struct kobj *pw = cd->pl.wake;
    memset(cd, 0, sizeof *cd);
    cd->vol = keep;
    cd->pl.t = pt;
    cd->pl.wake = pw;
    cd->used = true;
    irq_restore(f);
    cd->unit = u;
    cd->is_virtual = is_virtual;
    strlcpy(cd->model, model && model[0] ? model : "CD-ROM drive", sizeof cd->model);
    cd->devid = devid;
    cd->packet = fn;
    cd->h = h;
    kmutex_init(&cd->lock, "cdrom");
    snprintf(cd->bd.name, sizeof cd->bd.name, "cd%d", u);
    cd->bd.sector_size = CD_SECTOR;
    cd->bd.read = bd_read;
    cd->bd.write = bd_write;
    cd->bd.priv = cd;
    cd->bd.removable = true;
    cd->bd.readonly = true;
    cd->bd.devid = devid;
    cd->pl.stream = -1;
    cd->pl.vol_l = cd->pl.vol_r = 65535;
    cd->pl.state = CD_STOPPED;
    if (u >= nunits)
        nunits = u + 1;
    klog(LOG_DRV, "cd%d: %s%s", u, cd->model, is_virtual ? " (virtual)" : "");
    return u;
}

void cdrom_unregister(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return;
    cd_detach_letter(cd);
    cd->used = false;
}

int cd_attach_letter(struct cdrom *cd, char want)
{
    if (!cd->vol) {
        struct volume *v = kzalloc(sizeof *v);
        if (!v)
            return -ERROR_NOT_ENOUGH_MEMORY;
        kmutex_init(&v->lock, "cdvol");
        list_init(&v->open_files);
        v->cluster_bytes = CD_SECTOR;
        v->readonly = true;
        strcpy(v->fstype, "CDFS");
        cd->vol = v;
    }
    cd->vol->dev = &cd->bd;
    cd->vol->cd = cd;
    int r = vfs_attach_volume(cd->vol, want);
    if (r < 0)
        return r;
    cd->letter = (char)r;
    cd->vol->letter = (char)r;
    return r;
}

void cd_detach_letter(struct cdrom *cd)
{
    if (cd->letter)
        vfs_detach_volume(cd->letter);
    cd->letter = 0;
}

static void poll_thread(void *arg)
{
    for (;;) {
        thread_sleep(1000);
        for (int i = 0; i < CD_MAX_UNITS; i++) {
            struct cdrom *cd = cd_unit(i);
            if (!cd || !cd->letter)
                continue;
            /* while audio is streaming its reads notice a removal themselves */
            if (cd->pl.state == CD_PLAYING && !cd->pl.analog && ticks - cd->last_io < 1000)
                continue;
            kmutex_lock(&cd->lock);
            int r = cmd_tur(cd);
            bool need = cd->changed || (cd->media && r == -ERROR_NOT_READY) || (!cd->media && r == 0);
            kmutex_unlock(&cd->lock);
            if (need)
                cd_rescan(cd);
        }
    }
}

void cdrom_start(void)
{
    kmutex_init(&cc_lock, "cdcache");
    started = true;
    for (int i = 0; i < CD_MAX_UNITS; i++) {
        struct cdrom *cd = cd_unit(i);
        if (!cd)
            continue;
        int r = cd_attach_letter(cd, 0);
        if (r < 0) {
            klog(LOG_FAULT, "cd%d: no drive letter free", i);
            continue;
        }
        klog(LOG_DRV, "cd%d: drive %c:", i, cd->letter);
        /* the first look is bounded: a drive still spinning up is picked up by the poll thread */
        cd_rescan(cd);
    }
    thread_create_kernel("cdpoll", poll_thread, NULL, 14);
}

char cdrom_letter_for_devid(int devid)
{
    for (int i = 0; i < CD_MAX_UNITS; i++)
        if (units[i].used && !units[i].is_virtual && units[i].devid == devid)
            return units[i].letter;
    return 0;
}

bool cdrom_started(void) { return started; }

/* ------------------------------------------------------------------ audio */
#define PLAY_CHUNK 12   /* frames per read: 160 ms */

static u32 track_of(struct cdrom *cd, u32 lba, u32 *rel)
{
    for (int i = cd->toc.ntracks - 1; i >= 0; i--)
        if (lba >= cd->toc.t[i].start) {
            if (rel)
                *rel = lba - cd->toc.t[i].start;
            return cd->toc.t[i].number;
        }
    if (rel)
        *rel = 0;
    return 0;
}

static bool is_audio_lba(struct cdrom *cd, u32 lba)
{
    for (int i = cd->toc.ntracks - 1; i >= 0; i--)
        if (lba >= cd->toc.t[i].start)
            return !cd->toc.t[i].is_data && lba < cd->toc.t[i].start + cd->toc.t[i].length;
    return false;
}

static void msf3(u8 *p, u32 lba) { cd_lba_to_msf(lba, &p[0], &p[1], &p[2]); }

static int analog_cmd(struct cdrom *cd, int what, u32 a, u32 b)
{
    u8 c[12] = { 0 };
    if (what == 0) {            /* play a..b */
        c[0] = 0x47;
        msf3(c + 3, a);
        msf3(c + 6, b);
    } else if (what == 1 || what == 2) {
        c[0] = 0x4B;            /* pause (0) / resume (1) */
        c[8] = what == 2;
    } else {
        c[0] = 0x4E;            /* stop play/scan */
    }
    kmutex_lock(&cd->lock);
    int r = cd_cmd(cd, c, NULL, 0, NULL, T_SHORT);
    kmutex_unlock(&cd->lock);
    return r;
}

/* the drive's own play position; returns the audio status byte */
static int analog_position(struct cdrom *cd, u32 *lba)
{
    u8 b[16];
    memset(b, 0, sizeof b);
    u8 c[12] = { 0x42, 0, 0x40, 0x01, 0, 0, 0, 0, 16, 0 };
    u32 x;
    kmutex_lock(&cd->lock);
    int r = cd_cmd(cd, c, b, 16, &x, T_SHORT);
    kmutex_unlock(&cd->lock);
    if (r < 0 || x < 12)
        return -1;
    *lba = be32(b + 8);
    return b[1];
}

static void player_thread(void *arg)
{
    struct cdrom *cd = arg;
    struct cd_player *p = &cd->pl;
    u8 *buf = kmalloc(PLAY_CHUNK * CD_RAW_SECTOR);
    for (;;) {
        kwait_one(p->wake, 500);
        if (!buf || (p->state != CD_PLAYING && p->state != CD_PAUSED))
            continue;
        u32 gen = p->req - 1;       /* forces the setup below */
        int st = -1;
        u32 base = 0, next = 0;
        u64 base_played = 0, t0 = 0, silent_ms = 0;
        bool paused = false;
        while (p->state == CD_PLAYING || p->state == CD_PAUSED) {
            if (p->req != gen) {
                gen = p->req;
                base = next = p->from;
                p->pos = base;
                paused = false;
                if (p->analog) {
                    if (st >= 0) {
                        snd_close(st);
                        st = -1;
                    }
                } else {
                    if (st < 0) {
                        st = snd_open(44100, 2, 16);
                        if (st >= 0)
                            snd_volume(st, p->vol_l, p->vol_r);
                    }
                    if (st >= 0) {
                        snd_reset(st);
                        snd_pause(st, false);
                        base_played = snd_played(st);
                    }
                }
                p->stream = st;
                t0 = ticks;
                silent_ms = 0;
            }
            if (p->analog) {
                /* the drive plays; follow its position */
                u32 lba;
                int as = analog_position(cd, &lba);
                if (as == 0x11 || as == 0x12)
                    p->pos = lba;
                if (as == 0x13 || (as == 0x15 && p->state == CD_PLAYING && ticks - t0 > 2000)) {
                    p->pos = p->to;
                    p->flags |= CDSF_COMPLETED;
                    p->plays_done++;
                    p->state = CD_STOPPED;
                    break;
                }
                if (as == 0x14 || as < 0) {
                    p->flags |= CDSF_ERROR;
                    p->state = CD_STOPPED;
                    break;
                }
                kwait_one(p->wake, 200);
                continue;
            }
            if (p->state == CD_PAUSED) {
                if (!paused) {
                    if (st >= 0)
                        snd_pause(st, true);
                    else
                        silent_ms += ticks - t0;
                    paused = true;
                }
                kwait_one(p->wake, 100);
                continue;
            }
            if (paused) {
                if (st >= 0)
                    snd_pause(st, false);
                t0 = ticks;
                paused = false;
            }
            /* what is being heard now */
            u32 heard;
            if (st >= 0)
                heard = base + (u32)udiv64(snd_played(st) - base_played, CD_RAW_SECTOR, NULL);
            else
                heard = base + (u32)((silent_ms + (ticks - t0)) * CD_FPS / 1000);
            p->pos = MIN(heard, p->to);
            if (st < 0) {
                /* no sound output: keep time without reading */
                if (heard >= p->to) {
                    p->pos = p->to;
                    p->flags |= CDSF_COMPLETED;
                    p->plays_done++;
                    p->state = CD_STOPPED;
                    break;
                }
                kwait_one(p->wake, 20);
                continue;
            }
            if (next < p->to) {
                u32 n = MIN((u32)PLAY_CHUNK, p->to - next);
                if (snd_free(st) < n * CD_RAW_SECTOR) {
                    kwait_one(p->wake, 20);
                    continue;
                }
                kmutex_lock(&cd->lock);
                int r = cd->media && !cd->changed ? read_retry(cd, next, n, buf, true, true) : -ERROR_NOT_READY;
                kmutex_unlock(&cd->lock);
                if (p->req != gen)
                    continue;
                if (r < 0) {
                    klog(LOG_DRV, "cd%d: audio read at %u failed (%d), playback stopped", cd->unit, next, -r);
                    p->flags |= CDSF_ERROR;
                    p->state = CD_STOPPED;
                    break;
                }
                snd_write_ex(st, buf, n * CD_RAW_SECTOR, true, 500, false);
                next += n;
            } else {
                if (snd_queued(st) == 0) {
                    p->pos = p->to;
                    p->flags |= CDSF_COMPLETED;
                    p->plays_done++;
                    p->state = CD_STOPPED;
                    break;
                }
                kwait_one(p->wake, 20);
            }
        }
        if (st >= 0) {
            snd_reset(st);
            snd_close(st);
        }
        p->stream = -1;
    }
}

static void ensure_player(struct cdrom *cd)
{
    if (cd->pl.t)
        return;
    cd->pl.wake = event_create(false, false);
    char name[16];
    snprintf(name, sizeof name, "cdaudio%d", cd->unit);
    cd->pl.t = thread_create_kernel(name, player_thread, cd, 14);
}

void cd_audio_stop_now(struct cdrom *cd)
{
    struct cd_player *p = &cd->pl;
    if (p->state == CD_PLAYING || p->state == CD_PAUSED) {
        p->state = CD_STOPPED;
        p->req++;
        if (p->wake)
            event_set(p->wake);
    }
}

static int ready_unit(int unit, struct cdrom **out)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->changed)
        cd_rescan(cd);
    *out = cd;
    return cd->media ? 0 : -ERROR_NOT_READY;
}

int cdrom_play(int unit, u32 from, u32 to)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    if (!cd->has_audio)
        return -ERROR_INVALID_FUNCTION;
    if (!to || to > cd->toc.leadout)
        to = cd->toc.leadout;
    /* start on audio: skip a data track at the start */
    while (from < to && !is_audio_lba(cd, from)) {
        u32 nx = to;
        for (int i = 0; i < cd->toc.ntracks; i++)
            if (cd->toc.t[i].start > from) {
                nx = cd->toc.t[i].start;
                break;
            }
        from = nx;
    }
    if (from >= to)
        return -ERROR_SECTOR_NOT_FOUND;
    /* and end where the audio ends */
    for (int i = 0; i < cd->toc.ntracks; i++) {
        struct cd_track *t = &cd->toc.t[i];
        if (t->start > from && t->start < to && t->is_data) {
            to = t->start;
            break;
        }
        if (!t->is_data && from >= t->start && from < t->start + t->length && i + 1 == cd->toc.ntracks)
            to = MIN(to, t->start + t->length);
    }
    ensure_player(cd);
    struct cd_player *p = &cd->pl;
    p->analog = !cd->dae;
    if (p->analog) {
        r = analog_cmd(cd, 0, from, to);
        if (r < 0)
            return r;
    }
    u32 f = irq_save();
    p->from = from;
    p->to = to;
    p->pos = from;
    p->flags = cd->dae ? CDSF_DIGITAL : 0;
    p->state = CD_PLAYING;
    p->req++;
    irq_restore(f);
    event_set(p->wake);
    return 0;
}

int cdrom_stop(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->pl.analog && (cd->pl.state == CD_PLAYING || cd->pl.state == CD_PAUSED))
        if (analog_cmd(cd, 3, 0, 0) < 0)
            analog_cmd(cd, 1, 0, 0);
    cd_audio_stop_now(cd);
    return 0;
}

int cdrom_pause(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->pl.state != CD_PLAYING)
        return cd->pl.state == CD_PAUSED ? 0 : -ERROR_INVALID_FUNCTION;
    if (cd->pl.analog)
        analog_cmd(cd, 1, 0, 0);
    cd->pl.state = CD_PAUSED;
    event_set(cd->pl.wake);
    return 0;
}

int cdrom_resume(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->pl.state != CD_PAUSED)
        return cd->pl.state == CD_PLAYING ? 0 : -ERROR_INVALID_FUNCTION;
    if (cd->pl.analog)
        analog_cmd(cd, 2, 0, 0);
    cd->pl.state = CD_PLAYING;
    event_set(cd->pl.wake);
    return 0;
}

int cdrom_seek(int unit, u32 lba)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    cdrom_stop(unit);
    if (lba > cd->toc.leadout)
        return -ERROR_SECTOR_NOT_FOUND;
    cd->pl.pos = lba;
    return 0;
}

int cdrom_status(int unit, struct cd_status *st)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->changed)
        cd_rescan(cd);
    memset(st, 0, sizeof *st);
    struct cd_player *p = &cd->pl;
    st->mode = !cd->media ? (cd->door_open ? CD_OPEN : CD_NO_DISC) : p->state;
    st->position = p->pos;
    st->track = track_of(cd, p->pos, &st->track_pos);
    st->index = st->track ? 1 : 0;
    st->play_from = p->from;
    st->play_to = p->to;
    st->media_gen = cd->media_gen;
    st->flags = p->flags | (cd->dae ? CDSF_DIGITAL : 0);
    st->plays_done = p->plays_done;
    st->vol_l = p->vol_l;
    st->vol_r = p->vol_r;
    return 0;
}

static void set_vol(struct cdrom *cd, u32 l, u32 r)
{
    cd->pl.vol_l = MIN(l, 65535u);
    cd->pl.vol_r = MIN(r, 65535u);
    int st = cd->pl.stream;
    if (st >= 0)
        snd_volume(st, cd->pl.vol_l, cd->pl.vol_r);
}

int cdrom_set_volume(int unit, const u8 vol[4])
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    set_vol(cd, vol[0] * 257u, vol[1] * 257u);
    return 0;
}

int cdrom_get_volume(int unit, u8 vol[4])
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    vol[0] = cd->pl.vol_l >> 8;
    vol[1] = cd->pl.vol_r >> 8;
    vol[2] = vol[3] = 0;
    return 0;
}

/* ------------------------------------------------------------------ tray */
static int start_stop(struct cdrom *cd, bool loej, bool start)
{
    u8 c[12] = { 0x1B, 0, 0, 0, (loej ? 2 : 0) | (start ? 1 : 0), 0 };
    kmutex_lock(&cd->lock);
    int r = cd_cmd(cd, c, NULL, 0, NULL, 15000);
    kmutex_unlock(&cd->lock);
    return r;
}

int cdrom_eject(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->locked)
        return -ERROR_ACCESS_DENIED;
    cdrom_stop(unit);
    int r = start_stop(cd, true, false);
    if (r == -ERROR_MEDIA_CHANGED)
        r = start_stop(cd, true, false);
    cd->door_open = r == 0;
    cd->changed = true;
    cd_rescan(cd);
    return r;
}

int cdrom_load(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    int r = start_stop(cd, true, true);
    if (r == -ERROR_MEDIA_CHANGED)
        r = 0;
    cd->changed = true;
    cd_rescan(cd);
    return r == -ERROR_NOT_READY ? 0 : r;
}

int cdrom_lock(int unit, bool lock)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    u8 c[12] = { 0x1E, 0, 0, 0, lock ? 1 : 0, 0 };
    kmutex_lock(&cd->lock);
    int r = cd_cmd(cd, c, NULL, 0, NULL, T_SHORT);
    kmutex_unlock(&cd->lock);
    if (r == 0 || r == -ERROR_NOT_READY)
        cd->locked = lock;
    return r == -ERROR_NOT_READY ? 0 : r;
}

int cdrom_reset(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    cdrom_stop(unit);
    cd->changed = true;
    cd_rescan(cd);
    return 0;
}

/* ------------------------------------------------------------------ public queries and reads */
int cdrom_units(void)
{
    int n = 0;
    for (int i = 0; i < CD_MAX_UNITS; i++)
        if (units[i].used)
            n++;
    return n;
}

int cdrom_unit_of_letter(char letter)
{
    struct cdrom *cd = cd_resolve((u8)letter);
    return cd && cd->letter ? cd->unit : -ERROR_INVALID_DRIVE;
}

char cdrom_letter(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    return cd ? cd->letter : 0;
}

int cdrom_info(int unit, struct cd_info *o)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->changed)
        cd_rescan(cd);
    memset(o, 0, sizeof *o);
    o->letter = cd->letter;
    o->is_virtual = cd->is_virtual;
    o->media = cd->media;
    o->door_open = cd->door_open;
    o->locked = cd->locked;
    o->has_audio = cd->has_audio;
    o->has_fs = cd->fs != NULL;
    o->dae = cd->dae;
    o->media_gen = cd->media_gen;
    o->sectors = cd->capacity;
    o->disc_id = cd->disc_id;
    kmutex_lock(&cd->lock);
    if (cd->fs) {
        u32 fl = cdfs_flags(cd->fs);
        o->joliet = (fl & CDI_JOLIET) != 0;
        o->rockridge = (fl & CDI_ROCKRIDGE) != 0;
        o->serial = cdfs_serial(cd->fs);
        strlcpy(o->label, cdfs_label(cd->fs), sizeof o->label);
    }
    kmutex_unlock(&cd->lock);
    strlcpy(o->model, cd->model, sizeof o->model);
    memcpy(o->upc, cd->upc, sizeof o->upc);
    strlcpy(o->image, cd->image, sizeof o->image);
    return 0;
}

int cdrom_media_changed(int unit, u32 *gen)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return -ERROR_INVALID_DRIVE;
    if (cd->changed)
        cd_rescan(cd);
    if (*gen == cd->media_gen && cd->media)
        return 1;
    *gen = cd->media_gen;
    return 0xFF;
}

u32 cdrom_device_status(int unit)
{
    struct cdrom *cd = cd_unit(unit);
    if (!cd)
        return CDDS_NO_DISC;
    u32 s = CDDS_COOKED_RAW | CDDS_DATA_AUDIO | CDDS_HSG_REDBOOK | CDDS_AUDIO_CHANNEL | CDDS_PREFETCH;
    if (!cd->locked)
        s |= CDDS_DOOR_UNLOCKED;
    if (cd->door_open)
        s |= CDDS_DOOR_OPEN;
    if (!cd->media)
        s |= CDDS_NO_DISC;
    return s;
}

int cdrom_read(int unit, u32 lba, u32 count, void *buf)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    kmutex_lock(&cd->lock);
    r = cd_read_cooked(cd, lba, count, buf);
    kmutex_unlock(&cd->lock);
    return r;
}

int cdrom_read_raw(int unit, u32 lba, u32 count, void *buf)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    if (lba >= cd->capacity || count > cd->capacity - lba)
        return -ERROR_SECTOR_NOT_FOUND;
    u8 *p = buf;
    kmutex_lock(&cd->lock);
    while (count && r == 0) {
        u32 n = MIN(count, 16u);
        r = read_retry(cd, lba, n, p, true, false);
        p += n * CD_RAW_SECTOR;
        lba += n;
        count -= n;
    }
    kmutex_unlock(&cd->lock);
    return r;
}

int cdrom_read_vtoc(int unit, u32 index, void *buf, u8 *type)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    kmutex_lock(&cd->lock);
    u32 base = cd->fs ? cdfs_base(cd->fs) : cd->toc.last_session_start;
    r = cd_read_cooked(cd, base + 16 + index, 1, buf);
    kmutex_unlock(&cd->lock);
    if (r == 0 && type)
        *type = ((u8 *)buf)[0];
    return r;
}

int cdrom_dirent(int unit, const char *path, void *rec, u32 size)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    return cdfs_raw_dirent(cd, path, rec, size);
}

int cdrom_toc(int unit, struct cd_toc *out)
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    *out = cd->toc;
    return 0;
}

int cdrom_upc(int unit, char out[14])
{
    struct cdrom *cd;
    int r = ready_unit(unit, &cd);
    if (r < 0)
        return r;
    if (!cd->upc[0])
        return -ERROR_INVALID_FUNCTION;
    memcpy(out, cd->upc, 14);
    return 0;
}

/* ------------------------------------------------------------------ system calls */
#define ARG(i) (a[i])
#define E(x) ((u32)-(x))

static struct cdrom *sys_unit(u32 x)
{
    struct cdrom *cd = cd_resolve(x);
    return cd;
}

u32 sys_cdrom(u32 n, u32 *a)
{
    switch (n) {
    case SYS_CD_INFO: {
        struct inf_cdinfo o;
        u32 sz = 0;
        if (copy_from_user(&sz, ARG(1), 4) < 0 || sz < 16)
            return E(ERROR_INVALID_PARAMETER);
        struct cdrom *cd = sys_unit(ARG(0));
        if (!cd) {
            if (ARG(0) < CD_MAX_UNITS) {
                /* enumeration: skip holes left by unmounted virtual drives */
                for (u32 i = ARG(0) + 1; i < CD_MAX_UNITS; i++)
                    if (cd_unit(i))
                        return E(ERROR_INVALID_DRIVE);
                return E(ERROR_NO_MORE_ITEMS);
            }
            return E(ERROR_INVALID_DRIVE);
        }
        struct cd_info ci;
        cdrom_info(cd->unit, &ci);
        memset(&o, 0, sizeof o);
        o.size = sizeof o;
        o.unit = cd->unit;
        o.letter = (u8)ci.letter;
        o.flags = (ci.media ? CDI_MEDIA : 0) | (ci.is_virtual ? CDI_VIRTUAL : 0) | (ci.door_open ? CDI_DOOR_OPEN : 0) |
                  (ci.locked ? CDI_LOCKED : 0) | (ci.has_audio ? CDI_AUDIO : 0) | (ci.has_fs ? CDI_DATA : 0) |
                  (ci.joliet ? CDI_JOLIET : 0) | (ci.dae ? CDI_DAE : 0) | (ci.rockridge ? CDI_ROCKRIDGE : 0);
        o.media_gen = ci.media_gen;
        o.sectors = ci.sectors;
        o.serial = ci.serial;
        o.first_track = cd->toc.first;
        o.last_track = cd->toc.last;
        o.leadout = cd->toc.leadout;
        o.disc_id = ci.disc_id;
        strlcpy(o.model, ci.model, sizeof o.model);
        strlcpy(o.label, ci.label, sizeof o.label);
        strlcpy(o.upc, ci.upc, sizeof o.upc);
        strlcpy(o.image, ci.image, sizeof o.image);
        if (copy_to_user(ARG(1), &o, MIN(sz, (u32)sizeof o)) < 0)
            return E(ERROR_INVALID_PARAMETER);
        return 0;
    }
    case SYS_CD_TOC: {
        struct cdrom *cd = sys_unit(ARG(0));
        if (!cd)
            return E(ERROR_INVALID_DRIVE);
        struct cd_toc *t = kmalloc(sizeof *t);
        if (!t)
            return E(ERROR_NOT_ENOUGH_MEMORY);
        int r = cdrom_toc(cd->unit, t);
        if (r < 0) {
            kfree(t);
            return (u32)r;
        }
        u32 cnt = MIN((u32)t->ntracks, ARG(2));
        for (u32 i = 0; i < cnt; i++) {
            struct inf_cdtrack k = { t->t[i].number, t->t[i].control, t->t[i].is_data, 0, t->t[i].start,
                                     t->t[i].length };
            if (copy_to_user(ARG(1) + i * sizeof k, &k, sizeof k) < 0) {
                kfree(t);
                return E(ERROR_INVALID_PARAMETER);
            }
        }
        r = t->ntracks;
        kfree(t);
        return r;
    }
    case SYS_CD_STATUS: {
        struct cdrom *cd = sys_unit(ARG(0));
        if (!cd)
            return E(ERROR_INVALID_DRIVE);
        struct cd_status s;
        cdrom_status(cd->unit, &s);
        struct inf_cdstatus o = { s.mode, s.position, s.track, s.index, s.track_pos, s.play_from, s.play_to,
                                  s.media_gen, s.vol_l | ((u32)s.vol_r << 16), s.flags, s.plays_done };
        return copy_to_user(ARG(1), &o, sizeof o) < 0 ? E(ERROR_INVALID_PARAMETER) : 0;
    }
    case SYS_CD_CONTROL: {
        struct cdrom *cd = sys_unit(ARG(0));
        if (!cd)
            return E(ERROR_INVALID_DRIVE);
        int u = cd->unit;
        switch (ARG(1)) {
        case CDC_PLAY: return (u32)cdrom_play(u, ARG(2), ARG(3));
        case CDC_STOP: return (u32)cdrom_stop(u);
        case CDC_PAUSE: return (u32)cdrom_pause(u);
        case CDC_RESUME: return (u32)cdrom_resume(u);
        case CDC_SEEK: return (u32)cdrom_seek(u, ARG(2));
        case CDC_VOLUME: set_vol(cd, ARG(2), ARG(3)); return 0;
        case CDC_EJECT: return (u32)cdrom_eject(u);
        case CDC_LOAD: return (u32)cdrom_load(u);
        case CDC_LOCK: return (u32)cdrom_lock(u, ARG(2) != 0);
        case CDC_RESET: return (u32)cdrom_reset(u);
        }
        return E(ERROR_INVALID_FUNCTION);
    }
    case SYS_CD_READ: {
        struct cdrom *cd = sys_unit(ARG(0));
        if (!cd)
            return E(ERROR_INVALID_DRIVE);
        u32 cnt = ARG(2);
        if (cnt < 1 || cnt > 32)
            return E(ERROR_INVALID_PARAMETER);
        u32 bps = ARG(4) ? CD_RAW_SECTOR : CD_SECTOR;
        u8 *kb = vmalloc(cnt * bps);
        if (!kb)
            return E(ERROR_NOT_ENOUGH_MEMORY);
        int r = ARG(4) ? cdrom_read_raw(cd->unit, ARG(1), cnt, kb) : cdrom_read(cd->unit, ARG(1), cnt, kb);
        if (r == 0 && copy_to_user(ARG(3), kb, cnt * bps) < 0)
            r = -ERROR_INVALID_PARAMETER;
        vfree(kb);
        return r < 0 ? (u32)r : cnt;
    }
    case SYS_CD_MOUNT: {
        char tmp[MAX_PATH], path[MAX_PATH];
        if (strncpy_from_user(tmp, ARG(0), sizeof tmp) < 0)
            return E(ERROR_INVALID_PARAMETER);
        struct process *p = current->proc;
        int r = vfs_normalize(tmp, p && p->curdir[0] ? p->curdir : "C:\\", path);
        if (r < 0)
            return (u32)r;
        return (u32)vcd_mount(path, (char)ARG(1));
    }
    case SYS_CD_UNMOUNT:
        return (u32)vcd_unmount((char)ARG(0));
    }
    return E(ERROR_INVALID_FUNCTION);
}
