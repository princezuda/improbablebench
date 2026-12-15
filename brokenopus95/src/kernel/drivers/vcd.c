/*
 * Virtual CD-ROM drives: an image file on a hard disk served as a CD. The
 * drive is a small MMC target - it answers the same command blocks an ATAPI
 * drive does (TEST UNIT READY, REQUEST SENSE, INQUIRY, READ CAPACITY,
 * READ(10)/READ(12), READ CD, READ TOC formats 0/1, READ SUB-CHANNEL,
 * START STOP UNIT, PREVENT ALLOW MEDIUM REMOVAL), including UNIT ATTENTION
 * after a disc is inserted and "medium not present" while the tray is open -
 * so everything above it (the class driver, ISO 9660, CD audio) runs the
 * same code for an image as for a real drive.
 *
 * Images:
 *   .iso / anything else   one Mode 1 data track of 2048-byte sectors
 *   .cue                   a cue sheet: FILE "x.bin" BINARY, TRACK nn
 *                          MODE1/2048 | MODE1/2352 | MODE2/2352 | MODE2/2336 |
 *                          AUDIO, INDEX 00/01 mm:ss:ff, PREGAP, CATALOG;
 *                          one .bin for all tracks or one per track. Audio is
 *                          2352-byte frames of 16-bit little-endian stereo.
 * There is no analog output: CD audio from a virtual drive is always read
 * digitally (READ CD) and played through the mixer.
 */
#include "cd_int.h"

#define VCD_MAX CD_MAX_UNITS

enum { TM_AUDIO, TM_MODE1_2048, TM_MODE1_2352, TM_MODE2_2352, TM_MODE2_2336 };

struct vtrack {
    u8 num, mode;
    u32 start, length;          /* disc LBAs of index 1 .. next track */
    u32 gap;                    /* PREGAP frames before start that are not in the file (read as zeros) */
    int file;
    u32 off;                    /* byte offset of LBA `start` in the file */
    u32 ssize;                  /* bytes per sector in the file */
};

struct vdisc {
    int ntracks;
    struct vtrack t[99];
    int nfiles;
    struct file *files[99];
    u32 leadout;
    char catalog[14];
};

struct vcd {
    bool used;
    int unit;
    struct vdisc *disc;         /* in the drive */
    struct vdisc *tray;         /* ejected, kept for a close-tray */
    bool tray_open, attention, locked;
    u8 key, asc, ascq;
    struct kmutex_simple lock;
    u8 *scratch;
};

static struct vcd vcds[VCD_MAX];
static struct kmutex_simple mount_lock;
static bool mount_lock_ready;

static inline void put_be32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static inline u32 be32(const u8 *p) { return ((u32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline u8 bcd(u32 v) { return (u8)(((v / 10) << 4) | (v % 10)); }

static void free_disc(struct vdisc *d)
{
    if (!d)
        return;
    for (int i = 0; i < d->nfiles; i++)
        if (d->files[i])
            vfs_close(d->files[i]);
    kfree(d);
}

/* ------------------------------------------------------------------ images */
static int add_file(struct vdisc *d, const char *path)
{
    if (d->nfiles >= 99)
        return -ERROR_TOO_MANY_OPEN_FILES;
    struct file *f;
    int r = vfs_open(path, O_READ, &f);
    if (r < 0)
        return r;
    if (f->is_dir) {
        vfs_close(f);
        return -ERROR_ACCESS_DENIED;
    }
    d->files[d->nfiles] = f;
    return d->nfiles++;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static bool word(const char **pp, const char *w)
{
    const char *p = skip_ws(*pp);
    size_t n = strlen(w);
    if (strnicmp(p, w, n) || (p[n] && p[n] != ' ' && p[n] != '\t' && p[n] != '\r' && p[n] != '\n'))
        return false;
    *pp = p + n;
    return true;
}

static bool msf_arg(const char **pp, u32 *frames)
{
    const char *p = skip_ws(*pp);
    char *e;
    u32 m = strtoul(p, &e, 10);
    if (*e != ':')
        return false;
    u32 s = strtoul(e + 1, &e, 10);
    if (*e != ':')
        return false;
    u32 f = strtoul(e + 1, &e, 10);
    *frames = (m * 60 + s) * 75 + f;
    *pp = e;
    return true;
}

static int parse_cue(struct vdisc *d, const char *cuepath, char *text)
{
    char dir[MAX_PATH];
    strlcpy(dir, cuepath, sizeof dir);
    char *bs = strrchr(dir, '\\');
    if (bs)
        bs[1] = 0;
    int cur_file = -1;
    u32 file_base = 0;           /* disc LBA where the current file's frame 0 lies */
    u32 gaps = 0;                /* PREGAP frames so far in this file (not stored) */
    u32 idx1[99];
    int nt = 0;
    struct vtrack *t = NULL;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        const char *p = line;
        if (word(&p, "FILE")) {
            p = skip_ws(p);
            char name[MAX_PATH];
            int k = 0;
            if (*p == '"') {
                p++;
                while (*p && *p != '"' && k < MAX_PATH - 1)
                    name[k++] = *p++;
            } else {
                while (*p && *p != ' ' && *p != '\t' && k < MAX_PATH - 1)
                    name[k++] = *p++;
            }
            name[k] = 0;
            char full[MAX_PATH];
            if (strchr(name, ':'))
                strlcpy(full, name, sizeof full);
            else
                snprintf(full, sizeof full, "%s%s", dir, name);
            /* the file before ends where its data ends */
            if (cur_file >= 0 && nt) {
                struct vtrack *lt = &d->t[nt - 1];
                u32 fsz = d->files[lt->file]->size;
                lt->length = fsz > lt->off ? (fsz - lt->off) / lt->ssize : 0;
                file_base = lt->start + lt->length;
            }
            cur_file = add_file(d, full);
            if (cur_file < 0) {
                klog(LOG_DRV, "vcd: cue sheet names %s, which cannot be opened (%d)", full, -cur_file);
                return cur_file;
            }
            gaps = 0;
        } else if (word(&p, "TRACK")) {
            if (cur_file < 0 || nt >= 99)
                return -ERROR_BAD_FORMAT;
            char *e;
            u32 num = strtoul(skip_ws(p), &e, 10);
            p = e;
            t = &d->t[nt];
            memset(t, 0, sizeof *t);
            t->num = num;
            t->file = cur_file;
            if (word(&p, "AUDIO")) {
                t->mode = TM_AUDIO;
                t->ssize = 2352;
            } else if (word(&p, "MODE1/2048")) {
                t->mode = TM_MODE1_2048;
                t->ssize = 2048;
            } else if (word(&p, "MODE1/2352")) {
                t->mode = TM_MODE1_2352;
                t->ssize = 2352;
            } else if (word(&p, "MODE2/2352")) {
                t->mode = TM_MODE2_2352;
                t->ssize = 2352;
            } else if (word(&p, "MODE2/2336")) {
                t->mode = TM_MODE2_2336;
                t->ssize = 2336;
            } else {
                klog(LOG_DRV, "vcd: unsupported track type in \"%s\"", line);
                return -ERROR_BAD_FORMAT;
            }
            idx1[nt] = 0xFFFFFFFF;
            nt++;
        } else if (word(&p, "INDEX")) {
            if (!t)
                return -ERROR_BAD_FORMAT;
            char *e;
            u32 which = strtoul(skip_ws(p), &e, 10);
            p = e;
            u32 fr;
            if (!msf_arg(&p, &fr))
                return -ERROR_BAD_FORMAT;
            if (which == 1) {
                idx1[nt - 1] = fr;
                /* byte offset: from the previous track of the same file, in its sector size */
                if (nt >= 2 && d->t[nt - 2].file == cur_file)
                    t->off = d->t[nt - 2].off + (fr - idx1[nt - 2]) * d->t[nt - 2].ssize;
                else
                    t->off = fr * t->ssize;
                t->start = file_base + gaps + fr;
            }
        } else if (word(&p, "PREGAP")) {
            u32 fr;
            if (!t || !msf_arg(&p, &fr))
                return -ERROR_BAD_FORMAT;
            t->gap = fr;
            gaps += fr;
        } else if (word(&p, "CATALOG")) {
            p = skip_ws(p);
            int k = 0;
            while (isdigit(*p) && k < 13)
                d->catalog[k++] = *p++;
            d->catalog[k] = 0;
        }
        line = nl ? nl + 1 : NULL;
    }
    if (!nt)
        return -ERROR_BAD_FORMAT;
    for (int i = 0; i < nt; i++)
        if (idx1[i] == 0xFFFFFFFF)
            return -ERROR_BAD_FORMAT;
    for (int i = 0; i < nt; i++) {
        struct vtrack *ct = &d->t[i], *nx = i + 1 < nt ? &d->t[i + 1] : NULL;
        if (nx && nx->file == ct->file) {
            /* up to the next track, including its index 0 part (heard as the end of this one) */
            u32 end = nx->start - nx->gap;
            ct->length = end > ct->start ? end - ct->start : 0;
        } else {
            u32 fsz = d->files[ct->file]->size;
            ct->length = fsz > ct->off ? (fsz - ct->off) / ct->ssize : 0;
        }
    }
    struct vtrack *lt = &d->t[nt - 1];
    d->ntracks = nt;
    d->leadout = lt->start + lt->length;
    return 0;
}

static int load_image(const char *path, struct vdisc **out)
{
    struct vdisc *d = kzalloc(sizeof *d);
    if (!d)
        return -ERROR_NOT_ENOUGH_MEMORY;
    const char *dot = strrchr(path, '.');
    int r;
    if (dot && !stricmp(dot, ".cue")) {
        void *text;
        u32 len;
        r = vfs_read_file(path, &text, &len);
        if (r == 0) {
            if (len > 64 * 1024)
                r = -ERROR_BAD_FORMAT;
            else
                r = parse_cue(d, path, text);
            kfree(text);
        }
    } else {
        r = add_file(d, path);
        if (r >= 0) {
            struct vtrack *t = &d->t[0];
            t->num = 1;
            t->mode = TM_MODE1_2048;
            t->ssize = 2048;
            t->file = 0;
            t->start = 0;
            t->length = d->files[0]->size / 2048;
            d->ntracks = 1;
            d->leadout = t->length;
            r = t->length >= 17 ? 0 : -ERROR_BAD_FORMAT;
        }
    }
    if (r < 0) {
        free_disc(d);
        return r;
    }
    *out = d;
    return 0;
}

/* ------------------------------------------------------------------ the target */
static struct vtrack *track_at(struct vdisc *d, u32 lba, bool *in_gap)
{
    *in_gap = false;
    for (int i = d->ntracks - 1; i >= 0; i--) {
        struct vtrack *t = &d->t[i];
        if (lba >= t->start)
            return lba < t->start + t->length ? t : NULL;
        if (t->gap && lba >= t->start - t->gap) {
            *in_gap = true;
            return t;
        }
    }
    return NULL;
}

static int file_read(struct vdisc *d, int fi, u32 off, void *buf, u32 n)
{
    struct file *f = d->files[fi];
    if (vfs_seek(f, off, SEEK_SET) < 0)
        return -1;
    int r = vfs_read(f, buf, n);
    if (r < 0)
        return -1;
    if ((u32)r < n)
        memset((u8 *)buf + r, 0, n - r);
    return 0;
}

/* CD-ROM EDC: CRC-32 with polynomial 0xD8018001, reflected */
static u32 edc(const u8 *p, u32 n)
{
    u32 c = 0;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ ((c & 1) ? 0xD8018001u : 0);
    }
    return c;
}

/* one sector: want 0 = 2048 user data (data tracks only), 1 = 2352 raw */
static int sector(struct vcd *v, struct vdisc *d, u32 lba, u8 *out, int want, bool audio_only, bool data_only)
{
    bool gap;
    struct vtrack *t = track_at(d, lba, &gap);
    if (!t) {
        v->key = 5; v->asc = 0x21; v->ascq = 0;         /* LBA out of range */
        return -1;
    }
    bool audio = t->mode == TM_AUDIO;
    if ((audio && (data_only || want == 0)) || (!audio && audio_only)) {
        v->key = 5; v->asc = 0x64; v->ascq = 0;         /* illegal mode for this track */
        return -1;
    }
    if (gap) {
        memset(out, 0, want ? 2352 : 2048);
        return 0;
    }
    u32 off = t->off + (lba - t->start) * t->ssize;
    if (audio)
        return file_read(d, t->file, off, out, 2352) < 0 ? (v->key = 3, v->asc = 0x11, -1) : 0;
    u32 dataoff = t->mode == TM_MODE1_2352 ? 16 : t->mode == TM_MODE2_2352 ? 24 : t->mode == TM_MODE2_2336 ? 8 : 0;
    if (want == 0)
        return file_read(d, t->file, off + dataoff, out, 2048) < 0 ? (v->key = 3, v->asc = 0x11, -1) : 0;
    if (t->ssize == 2352)
        return file_read(d, t->file, off, out, 2352) < 0 ? (v->key = 3, v->asc = 0x11, -1) : 0;
    /* build the raw sector around 2048 bytes of user data */
    memset(out, 0, 2352);
    memset(out + 1, 0xFF, 10);
    u8 m, s, f;
    cd_lba_to_msf(lba, &m, &s, &f);
    out[12] = bcd(m);
    out[13] = bcd(s);
    out[14] = bcd(f);
    out[15] = t->mode == TM_MODE2_2336 ? 2 : 1;
    if (t->mode == TM_MODE2_2336) {
        if (file_read(d, t->file, off, out + 16, 2336) < 0)
            return v->key = 3, v->asc = 0x11, -1;
        return 0;
    }
    if (file_read(d, t->file, off, out + 16, 2048) < 0)
        return v->key = 3, v->asc = 0x11, -1;
    u32 e = edc(out, 2064);
    out[2064] = e;
    out[2065] = e >> 8;
    out[2066] = e >> 16;
    out[2067] = e >> 24;
    return 0;
}

static void addr(u8 *p, u32 lba, bool msf)
{
    if (msf) {
        p[0] = 0;
        cd_lba_to_msf(lba, &p[1], &p[2], &p[3]);
    } else {
        put_be32(p, lba);
    }
}

static int check(struct vcd *v, u8 key, u8 asc, u8 ascq)
{
    v->key = key;
    v->asc = asc;
    v->ascq = ascq;
    return 1;
}

int vcd_packet(void *h, const u8 cdb[12], void *buf, u32 len, u32 *xfer, u32 timeout_ms)
{
    struct vcd *v = h;
    u8 *out = buf;
    *xfer = 0;
    kmutex_lock(&v->lock);
    int r = 0;
    u8 op = cdb[0];
    struct vdisc *d = v->disc;
    if (op == 0x03) {                               /* REQUEST SENSE */
        u8 s[18] = { 0x70, 0, v->key, 0, 0, 0, 0, 10, 0, 0, 0, 0, v->asc, v->ascq };
        u32 n = MIN(len, 18u);
        memcpy(out, s, n);
        *xfer = n;
        v->key = v->asc = v->ascq = 0;
        goto done;
    }
    if (op == 0x12) {                               /* INQUIRY */
        u8 q[36];
        memset(q, 0, sizeof q);
        q[0] = 5;
        q[1] = 0x80;
        q[2] = 2;
        q[3] = 2;
        q[4] = 31;
        memcpy(q + 8, "INFINITY", 8);
        memcpy(q + 16, "Virtual CD-ROM  ", 16);
        memcpy(q + 32, "1.00", 4);
        u32 n = MIN(len, 36u);
        memcpy(out, q, n);
        *xfer = n;
        goto done;
    }
    if (op == 0x1E) {                               /* PREVENT ALLOW MEDIUM REMOVAL */
        v->locked = cdb[4] & 1;
        goto done;
    }
    if (op == 0x1B) {                               /* START STOP UNIT */
        bool loej = cdb[4] & 2, start = cdb[4] & 1;
        if (loej && !start) {
            if (v->locked) {
                r = check(v, 5, 0x53, 0x02);
                goto done;
            }
            if (v->disc) {
                v->tray = v->disc;
                v->disc = NULL;
            }
            v->tray_open = true;
        } else if (loej && start) {
            if (v->tray_open) {
                v->tray_open = false;
                if (v->tray) {
                    v->disc = v->tray;
                    v->tray = NULL;
                    v->attention = true;
                }
            }
        }
        goto done;
    }
    if (v->attention) {
        v->attention = false;
        r = check(v, 6, 0x28, 0);                   /* not ready to ready change, medium may have changed */
        goto done;
    }
    if (op == 0x4A) {                               /* GET EVENT STATUS NOTIFICATION: nothing to report */
        u8 e[8] = { 0, 6, 0x04, 0x10, 0, v->tray_open ? 1 : d ? 2 : 0, 0, 0 };
        u32 n = MIN(len, 8u);
        memcpy(out, e, n);
        *xfer = n;
        goto done;
    }
    if (!d) {
        r = check(v, 2, 0x3A, v->tray_open ? 2 : 1);
        goto done;
    }
    switch (op) {
    case 0x00:                                      /* TEST UNIT READY */
        break;
    case 0x25: {                                    /* READ CAPACITY */
        u8 c[8];
        put_be32(c, d->leadout ? d->leadout - 1 : 0);
        put_be32(c + 4, 2048);
        u32 n = MIN(len, 8u);
        memcpy(out, c, n);
        *xfer = n;
        break;
    }
    case 0x28:
    case 0xA8: {                                    /* READ(10) / READ(12) */
        u32 lba = be32(cdb + 2);
        u32 cnt = op == 0x28 ? (u32)(cdb[7] << 8 | cdb[8]) : be32(cdb + 6);
        if (cnt * 2048 > len)
            cnt = len / 2048;
        for (u32 i = 0; i < cnt; i++) {
            if (sector(v, d, lba + i, out + i * 2048, 0, false, true) < 0) {
                r = 1;
                break;
            }
            *xfer += 2048;
        }
        break;
    }
    case 0xBE: {                                    /* READ CD */
        u32 type = (cdb[1] >> 2) & 7;
        u32 lba = be32(cdb + 2);
        u32 cnt = (cdb[6] << 16) | (cdb[7] << 8) | cdb[8];
        u8 fl = cdb[9];
        bool raw = (fl & 0x80) || (fl & 0x60) || type == 1;
        bool audio_only = type == 1, data_only = type >= 2;
        u32 bps = raw ? 2352 : 2048;
        if (!(fl & 0x10) && !raw) {
            r = check(v, 5, 0x24, 0);
            break;
        }
        for (u32 i = 0; i < cnt && (i + 1) * bps <= len; i++) {
            bool gap;
            struct vtrack *t = track_at(d, lba + i, &gap);
            bool audio = t && t->mode == TM_AUDIO;
            /* user data of an audio frame is the whole 2352 bytes */
            u32 b = (audio || raw) ? 2352 : 2048;
            if (sector(v, d, lba + i, out + *xfer, b == 2352, audio_only, data_only) < 0) {
                r = 1;
                break;
            }
            *xfer += b;
        }
        break;
    }
    case 0x43: {                                    /* READ TOC */
        bool msf = cdb[1] & 2;
        u32 fmt = cdb[2] & 0x0F;
        if (!fmt && (cdb[9] >> 6))
            fmt = cdb[9] >> 6;
        u8 *t = v->scratch;
        memset(t, 0, 4 + 8 * 101);
        u32 k = 4;
        if (fmt == 0) {
            u32 st = cdb[6];
            for (int i = 0; i < d->ntracks; i++) {
                if (d->t[i].num < st)
                    continue;
                u8 *e = t + k;
                e[1] = 0x10 | (d->t[i].mode == TM_AUDIO ? 0 : 4);
                e[2] = d->t[i].num;
                addr(e + 4, d->t[i].start, msf);
                k += 8;
            }
            u8 *e = t + k;
            e[1] = 0x10 | (d->t[d->ntracks - 1].mode == TM_AUDIO ? 0 : 4);
            e[2] = 0xAA;
            addr(e + 4, d->leadout, msf);
            k += 8;
            t[2] = d->t[0].num;
            t[3] = d->t[d->ntracks - 1].num;
        } else if (fmt == 1) {
            u8 *e = t + k;
            e[1] = 0x10 | (d->t[0].mode == TM_AUDIO ? 0 : 4);
            e[2] = d->t[0].num;
            addr(e + 4, d->t[0].start, msf);
            k += 8;
            t[2] = t[3] = 1;
        } else {
            r = check(v, 5, 0x24, 0);
            break;
        }
        t[0] = (k - 2) >> 8;
        t[1] = (k - 2) & 0xFF;
        u32 n = MIN(len, k);
        memcpy(out, t, n);
        *xfer = n;
        break;
    }
    case 0x42: {                                    /* READ SUB-CHANNEL */
        u8 s[24];
        memset(s, 0, sizeof s);
        s[1] = 0x15;                                /* no current audio status (no analog output) */
        u32 fmt = cdb[3];
        u32 n = 4;
        if (cdb[2] & 0x40) {
            if (fmt == 1) {
                s[4] = 1;
                s[5] = 0x10;
                s[6] = 1;
                s[7] = 1;
                n = 16;
            } else if (fmt == 2) {
                s[4] = 2;
                if (d->catalog[0]) {
                    s[8] = 0x80;
                    memcpy(s + 9, d->catalog, 13);
                }
                n = 24;
            } else {
                r = check(v, 5, 0x24, 0);
                break;
            }
        }
        s[3] = n - 4;
        n = MIN(n, len);
        memcpy(out, s, n);
        *xfer = n;
        break;
    }
    default:                                        /* includes PLAY AUDIO: there is no analog output */
        r = check(v, 5, 0x20, 0);
        break;
    }
done:
    kmutex_unlock(&v->lock);
    return r;
}

/* ------------------------------------------------------------------ mount / unmount */
static void mount_lock_init(void)
{
    u32 f = irq_save();
    if (!mount_lock_ready) {
        kmutex_init(&mount_lock, "vcdmount");
        mount_lock_ready = true;
    }
    irq_restore(f);
}

int vcd_mount(const char *path, char letter)
{
    mount_lock_init();
    kmutex_lock(&mount_lock);
    struct vdisc *d;
    int r = load_image(path, &d);
    if (r < 0) {
        kmutex_unlock(&mount_lock);
        klog(LOG_DRV, "vcd: %s is not a usable CD image (%d)", path, -r);
        return r;
    }
    struct vcd *v = NULL;
    for (int i = 0; i < VCD_MAX; i++)
        if (!vcds[i].used) {
            v = &vcds[i];
            break;
        }
    if (!v) {
        free_disc(d);
        kmutex_unlock(&mount_lock);
        return -ERROR_TOO_MANY_OPEN_FILES;
    }
    if (!v->scratch) {
        kmutex_init(&v->lock, "vcd");
        v->scratch = kmalloc(4 + 8 * 101);
    }
    kmutex_lock(&v->lock);
    v->used = true;
    v->disc = d;
    v->tray = NULL;
    v->tray_open = false;
    v->locked = false;
    v->attention = true;
    v->key = v->asc = v->ascq = 0;
    kmutex_unlock(&v->lock);
    int u = cdrom_register("Infinity Virtual CD-ROM", -1, true, vcd_packet, v);
    if (u < 0) {
        v->used = false;
        free_disc(d);
        v->disc = NULL;
        kmutex_unlock(&mount_lock);
        return u;
    }
    v->unit = u;
    struct cdrom *cd = cd_unit(u);
    strlcpy(cd->image, path, sizeof cd->image);
    r = cd_attach_letter(cd, letter ? toupper(letter) : 0);
    if (r < 0) {
        cdrom_unregister(u);
        kmutex_lock(&v->lock);
        free_disc(v->disc);
        v->disc = NULL;
        v->used = false;
        kmutex_unlock(&v->lock);
        kmutex_unlock(&mount_lock);
        return r;
    }
    klog(LOG_DRV, "vcd: %s mounted as %c: (%d tracks, %u sectors)", path, cd->letter, d->ntracks, d->leadout);
    cd_rescan(cd);
    kmutex_unlock(&mount_lock);
    return cd->letter;
}

int vcd_unmount(char letter)
{
    mount_lock_init();
    kmutex_lock(&mount_lock);
    struct cdrom *cd = cd_resolve((u8)letter);
    if (!cd || !cd->is_virtual) {
        kmutex_unlock(&mount_lock);
        return -ERROR_INVALID_DRIVE;
    }
    struct vcd *v = cd->h;
    cdrom_stop(cd->unit);
    kmutex_lock(&v->lock);
    free_disc(v->disc);
    free_disc(v->tray);
    v->disc = v->tray = NULL;
    v->locked = false;
    kmutex_unlock(&v->lock);
    cd->changed = true;
    cd_rescan(cd);
    klog(LOG_DRV, "vcd: %c: unmounted (%s)", cd->letter, cd->image);
    cdrom_unregister(cd->unit);
    v->used = false;
    kmutex_unlock(&mount_lock);
    return 0;
}
