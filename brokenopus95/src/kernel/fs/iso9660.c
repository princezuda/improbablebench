/*
 * ISO 9660 file system ("CDFS"), read only, with Joliet long Unicode names
 * and Rock Ridge (NM) names. One mount per disc; the VFS volume behind a CD
 * letter is permanent and finds the current disc's mount through its unit.
 *
 *   - volume descriptors from the last session (READ TOC format 1): the
 *     primary, and a Joliet supplementary descriptor (escape %/@ %/C %/E),
 *     which is preferred for names and the label, as Windows does;
 *   - the volume serial is the Windows 95 CDFS checksum of that descriptor;
 *   - directories may span many sectors (a record never crosses a sector);
 *     "." and ".." are reported in subdirectories like FAT does;
 *   - multi-extent files (records flagged "not final") are one file;
 *   - short names: a name that is already 8.3 is its own short name
 *     (upper-cased), anything else gets BASIS~N.EXT, numbered in directory
 *     order, and lookups accept either;
 *   - files are FILE_ATTRIBUTE_READONLY, directories READONLY | DIRECTORY;
 *     any attempt to write, create, delete or rename is ERROR_ACCESS_DENIED
 *     (ERROR_NOT_READY with no disc in the drive);
 *   - an open file remembers which disc it was opened on: with the disc out
 *     its reads fail with ERROR_NOT_READY, with another disc in with
 *     ERROR_WRONG_DISK, and with the same disc back in they work again.
 */
#include "drivers/cd_int.h"
#include "fat.h"

struct cdfs {
    struct cdrom *cd;
    u32 base;                   /* first sector of the session */
    bool joliet, rr;
    u8 rr_skip;
    u32 root_lba, root_len;     /* tree used for names (Joliet if present) */
    u32 proot_lba, proot_len;   /* primary tree */
    u32 blocks;
    u32 serial;
    u32 vd_crc;
    char label[33];
    u16 vdate, vtime;
};

#define MAX_EXT 32
struct ient {
    char name[256];
    char sname[14];
    u8 attr;
    u16 date, time;
    u32 size;
    u32 rec_off;
    int next;
    struct { u32 lba, len; } ext[MAX_EXT];
    bool dot, dotdot, needs_gen;
    u8 rawlen;
    u8 raw[256];
};

struct cdfile {
    u32 disc_id;
    int next;
    struct { u32 lba, len; } ext[];
};

static inline u32 le32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

/* ------------------------------------------------------------------ mount */
static u32 win95_serial(const u8 *vd)
{
    u8 p[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < 2048; i += 4) {
        p[3] += vd[i + 0];
        p[2] += vd[i + 1];
        p[1] += vd[i + 2];
        p[0] += vd[i + 3];
    }
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24);
}

static void trim(char *s)
{
    int n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == 0))
        s[--n] = 0;
}

static u16 dos_date_of(const u8 *d)
{
    u32 y = 1900 + d[0];
    if (y < 1980)
        y = 1980;
    if (y > 2107)
        y = 2107;
    u32 m = d[1] >= 1 && d[1] <= 12 ? d[1] : 1, day = d[2] >= 1 && d[2] <= 31 ? d[2] : 1;
    return ((y - 1980) << 9) | (m << 5) | day;
}

static u16 dos_time_of(const u8 *d) { return (MIN(d[3], 23) << 11) | (MIN(d[4], 59) << 5) | (MIN(d[5], 59) / 2); }

int cdfs_mount(struct cdrom *cd, u32 base, struct cdfs **out)
{
    u8 *s = kmalloc(CD_SECTOR);
    if (!s)
        return -ERROR_NOT_ENOUGH_MEMORY;
    struct cdfs *m = kzalloc(sizeof *m);
    if (!m) {
        kfree(s);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    m->cd = cd;
    m->base = base;
    bool have_pvd = false;
    u8 pvd_root[34], svd_root[34];
    u32 pvd_serial = 0, svd_serial = 0, crc = 0;
    char plabel[33] = "", jlabel[33] = "";
    int r = 0;
    for (u32 i = 0; i < 64; i++) {
        r = cd_read_cooked(cd, base + 16 + i, 1, s);
        if (r < 0)
            break;
        if (memcmp(s + 1, "CD001", 5)) {
            r = -ERROR_UNRECOGNIZED_VOLUME;
            break;
        }
        if (s[0] == 255)
            break;
        if (s[0] == 1 && !have_pvd) {
            have_pvd = true;
            memcpy(pvd_root, s + 156, 34);
            m->blocks = le32(s + 80);
            memcpy(plabel, s + 40, 32);
            plabel[32] = 0;
            trim(plabel);
            pvd_serial = win95_serial(s);
            crc = crc32(0, s, CD_SECTOR);
            m->vdate = 0;
            /* 17-byte creation date: "YYYYMMDDHHMMSScc" digits */
            const u8 *c = s + 813;
            u32 y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
            for (int k = 0; k < 4; k++) y = y * 10 + (c[k] - '0');
            mo = (c[4] - '0') * 10 + (c[5] - '0');
            d = (c[6] - '0') * 10 + (c[7] - '0');
            h = (c[8] - '0') * 10 + (c[9] - '0');
            mi = (c[10] - '0') * 10 + (c[11] - '0');
            se = (c[12] - '0') * 10 + (c[13] - '0');
            if (y >= 1980 && y < 2108 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31) {
                m->vdate = ((y - 1980) << 9) | (mo << 5) | d;
                m->vtime = (MIN(h, 23u) << 11) | (MIN(mi, 59u) << 5) | (MIN(se, 59u) / 2);
            }
        } else if (s[0] == 2 && !m->joliet && s[88] == '%' && s[89] == '/' &&
                   (s[90] == '@' || s[90] == 'C' || s[90] == 'E')) {
            m->joliet = true;
            memcpy(svd_root, s + 156, 34);
            int k = 0;
            for (int j = 0; j < 16; j++) {
                u16 ch = (s[40 + j * 2] << 8) | s[41 + j * 2];
                if (!ch)
                    break;
                jlabel[k++] = ch < 256 ? (char)ch : '_';
            }
            jlabel[k] = 0;
            trim(jlabel);
            svd_serial = win95_serial(s);
            crc = crc32(crc, s, CD_SECTOR);
        }
    }
    if (!have_pvd) {
        kfree(s);
        kfree(m);
        return r < 0 ? r : -ERROR_UNRECOGNIZED_VOLUME;
    }
    m->proot_lba = le32(pvd_root + 2);
    m->proot_len = le32(pvd_root + 10);
    if (m->joliet) {
        m->root_lba = le32(svd_root + 2);
        m->root_len = le32(svd_root + 10);
        m->serial = svd_serial;
        strlcpy(m->label, jlabel[0] ? jlabel : plabel, sizeof m->label);
    } else {
        m->root_lba = m->proot_lba;
        m->root_len = m->proot_len;
        m->serial = pvd_serial;
        strlcpy(m->label, plabel, sizeof m->label);
    }
    m->vd_crc = crc;
    /* Rock Ridge: the root's "." record starts its system use area with SP */
    if (!m->joliet && cd_read_cooked(cd, m->proot_lba, 1, s) == 0) {
        u8 rl = s[0], nl = s[32];
        u32 su = 33 + nl + (nl & 1 ? 0 : 1);
        if (rl >= su + 7 && s[su] == 'S' && s[su + 1] == 'P' && s[su + 4] == 0xBE && s[su + 5] == 0xEF) {
            m->rr = true;
            m->rr_skip = s[su + 6];
        }
    }
    kfree(s);
    *out = m;
    return 0;
}

void cdfs_free(struct cdfs *m) { kfree(m); }
u32 cdfs_serial(struct cdfs *m) { return m->serial; }
u32 cdfs_vd_crc(struct cdfs *m) { return m->vd_crc; }
const char *cdfs_label(struct cdfs *m) { return m->label; }
u32 cdfs_flags(struct cdfs *m) { return (m->joliet ? CDI_JOLIET : 0) | (m->rr ? CDI_ROCKRIDGE : 0); }
u32 cdfs_base(struct cdfs *m) { return m->base; }

/* ------------------------------------------------------------------ names */
static bool dos_char(char c)
{
    return isalnum(c) || strchr("$%'-_@~`!(){}^#&", c) || (u8)c >= 128;
}

/* is it already a valid 8.3 name? (then that, upper-cased, is the short name) */
static bool fits_83(const char *n, char *out)
{
    int base = 0, ext = -1, k = 0;
    if (!strcmp(n, ".") || !strcmp(n, "..")) {
        strcpy(out, n);
        return true;
    }
    for (const char *p = n; *p; p++) {
        if (*p == '.') {
            if (ext >= 0 || base == 0)
                return false;
            ext = 0;
            out[k++] = '.';
            continue;
        }
        if (!dos_char(*p))
            return false;
        if (ext >= 0) {
            if (++ext > 3)
                return false;
        } else if (++base > 8) {
            return false;
        }
        out[k++] = toupper(*p);
    }
    if (ext == 0)
        return false;
    out[k] = 0;
    return base > 0;
}

static void basis(const char *n, char *b, char *e)
{
    const char *dot = strrchr(n, '.');
    int k = 0;
    for (const char *p = n; *p && (!dot || p < dot) && k < 6; p++) {
        if (*p == ' ' || *p == '.')
            continue;
        b[k++] = dos_char(*p) ? toupper(*p) : '_';
    }
    if (!k)
        b[k++] = '_';
    b[k] = 0;
    k = 0;
    if (dot)
        for (const char *p = dot + 1; *p && k < 3; p++) {
            if (*p == ' ')
                continue;
            e[k++] = dos_char(*p) ? toupper(*p) : '_';
        }
    e[k] = 0;
}

static void gen_short(const char *b, const char *e, u32 num, char *out)
{
    char tail[12];
    snprintf(tail, sizeof tail, "~%u", num);
    int keep = 8 - (int)strlen(tail);
    if (keep < 1)
        keep = 1;
    snprintf(out, 14, "%.*s%s%s%s", keep, b, tail, e[0] ? "." : "", e);
}

/* short name numbering state for one pass over a directory */
struct snstate {
    u32 n, cap;
    struct { u32 h; u32 c; } *e;
};

static u32 sn_next(struct snstate *s, const char *b, const char *e)
{
    char key[12];
    snprintf(key, sizeof key, "%s.%s", b, e);
    u32 h = crc32(0, key, strlen(key));
    for (u32 i = 0; i < s->n; i++)
        if (s->e[i].h == h)
            return ++s->e[i].c;
    if (s->n == s->cap) {
        u32 nc = s->cap ? s->cap * 2 : 32;
        void *ne = krealloc(s->e, nc * sizeof *s->e);
        if (!ne)
            return 1;
        s->e = ne;
        s->cap = nc;
    }
    s->e[s->n].h = h;
    s->e[s->n].c = 1;
    s->n++;
    return 1;
}

/* ------------------------------------------------------------------ directories */
struct dcursor {
    struct cdfs *m;
    u32 lba, len;
    bool joliet;                /* names from UCS-2 */
    bool rr;
    u32 off;
    u8 *sec;
    u32 seclba;
    u8 *ce;                     /* Rock Ridge continuation area scratch */
};

static int cur_load(struct dcursor *c, u32 lba)
{
    if (c->seclba == lba)
        return 0;
    struct cdrom *cd = c->m->cd;
    kmutex_lock(&cd->lock);
    int r = cd_read_cooked(cd, lba, 1, c->sec);
    kmutex_unlock(&cd->lock);
    c->seclba = r == 0 ? lba : 0xFFFFFFFF;
    return r;
}

static void rr_name(struct dcursor *c, const u8 *su, u32 sulen, char *out)
{
    char nm[256];
    int k = 0, hops = 0;
    bool got = false;
    while (hops++ < 4) {
        u32 ce_blk = 0, ce_off = 0, ce_len = 0;
        for (u32 i = 0; i + 4 <= sulen;) {
            const u8 *e = su + i;
            u8 l = e[2];
            if (l < 4 || i + l > sulen)
                break;
            if (e[0] == 'N' && e[1] == 'M' && l >= 5) {
                u8 fl = e[4];
                if (fl & 6) {           /* "." or ".." */
                    i += l;
                    continue;
                }
                for (u32 j = 5; j < l && k < 255; j++)
                    nm[k++] = e[j];
                got = true;
            } else if (e[0] == 'C' && e[1] == 'E' && l >= 28) {
                ce_blk = le32(e + 4);
                ce_off = le32(e + 12);
                ce_len = le32(e + 20);
            } else if (e[0] == 'S' && e[1] == 'T') {
                break;
            }
            i += l;
        }
        if (!ce_blk || ce_off + ce_len > CD_SECTOR || !c->ce)
            break;
        struct cdrom *cd = c->m->cd;
        kmutex_lock(&cd->lock);
        int r = cd_read_cooked(cd, ce_blk, 1, c->ce);
        kmutex_unlock(&cd->lock);
        if (r < 0)
            break;
        su = c->ce + ce_off;
        sulen = ce_len;
    }
    if (got && k) {
        nm[k] = 0;
        strlcpy(out, nm, 256);
    }
}

/* next entry (all extents of a multi-extent file merged). 0, or -ERROR_NO_MORE_FILES */
static int dir_next(struct dcursor *c, struct ient *e)
{
    bool pending = false;
    for (int guard = 0; guard < 100000; guard++) {
        if (c->off >= c->len)
            return pending ? 0 : -ERROR_NO_MORE_FILES;
        u32 sl = c->lba + c->off / CD_SECTOR, within = c->off % CD_SECTOR;
        int r = cur_load(c, sl);
        if (r < 0)
            return r;
        const u8 *rec = c->sec + within;
        u8 rl = rec[0];
        if (rl == 0 || within + rl > CD_SECTOR || rl < 34) {
            c->off = (c->off / CD_SECTOR + 1) * CD_SECTOR;     /* rest of the sector is padding */
            continue;
        }
        u8 nl = rec[32];
        if (33 + nl > rl) {
            c->off += rl;
            continue;
        }
        u8 flags = rec[25];
        if (pending) {
            /* continuation of a multi-extent file */
            if (e->next < MAX_EXT) {
                e->ext[e->next].lba = le32(rec + 2) + rec[1];
                e->ext[e->next].len = le32(rec + 10);
                e->next++;
            }
            u64 tot = (u64)e->size + le32(rec + 10);
            e->size = tot > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)tot;
            c->off += rl;
            if (!(flags & 0x80))
                return 0;
            continue;
        }
        memset(e, 0, offsetof(struct ient, raw));
        e->rec_off = c->off;
        e->rawlen = rl;
        memcpy(e->raw, rec, rl);
        const u8 *nm = rec + 33;
        if (nl == 1 && nm[0] == 0) {
            strcpy(e->name, ".");
            e->dot = true;
        } else if (nl == 1 && nm[0] == 1) {
            strcpy(e->name, "..");
            e->dotdot = true;
        } else if (c->joliet) {
            int k = 0;
            for (u32 i = 0; i + 1 < nl && k < 255; i += 2) {
                u16 ch = (nm[i] << 8) | nm[i + 1];
                e->name[k++] = ch == 0 ? '_' : ch < 256 ? (char)ch : '_';
            }
            e->name[k] = 0;
        } else {
            int k = 0;
            for (u32 i = 0; i < nl && k < 255; i++)
                e->name[k++] = nm[i];
            e->name[k] = 0;
        }
        if (!e->dot && !e->dotdot) {
            /* strip ";1" and a lone trailing dot */
            char *semi = strrchr(e->name, ';');
            if (semi)
                *semi = 0;
            int k = strlen(e->name);
            if (k > 1 && e->name[k - 1] == '.')
                e->name[--k] = 0;
            if (c->rr) {
                u32 su = 33 + nl + (nl & 1 ? 0 : 1) + c->m->rr_skip;
                if (su < rl)
                    rr_name(c, rec + su, rl - su, e->name);
            }
            if (!e->name[0])
                strcpy(e->name, "_");
        }
        e->attr = FA_READONLY | ((flags & 2) ? FA_DIR : 0) | ((flags & 1) ? FA_HIDDEN : 0);
        e->date = dos_date_of(rec + 18);
        e->time = dos_time_of(rec + 18);
        e->ext[0].lba = le32(rec + 2) + rec[1];     /* skip an extended attribute record */
        e->ext[0].len = le32(rec + 10);
        e->next = 1;
        e->size = (flags & 2) ? 0 : le32(rec + 10);
        e->needs_gen = !fits_83(e->name, e->sname);
        c->off += rl;
        if ((flags & 0x80) && !(flags & 2)) {
            pending = true;
            continue;
        }
        return 0;
    }
    return -ERROR_NO_MORE_FILES;
}

static bool cur_init(struct dcursor *c, struct cdfs *m, u32 lba, u32 len, bool primary)
{
    memset(c, 0, sizeof *c);
    c->m = m;
    c->lba = lba;
    c->len = len;
    c->joliet = m->joliet && !primary;
    c->rr = m->rr && !c->joliet;
    c->seclba = 0xFFFFFFFF;
    c->sec = kmalloc(CD_SECTOR);
    c->ce = c->rr ? kmalloc(CD_SECTOR) : NULL;
    return c->sec != NULL;
}

static void cur_done(struct dcursor *c)
{
    kfree(c->sec);
    kfree(c->ce);
}

/* find `name` in a directory: long name or short name */
static int dir_find(struct cdfs *m, u32 lba, u32 len, const char *name, bool primary, struct ient *out)
{
    struct dcursor c;
    if (!cur_init(&c, m, lba, len, primary))
        return -ERROR_NOT_ENOUGH_MEMORY;
    struct snstate sn = { 0, 0, NULL };
    int r;
    for (;;) {
        r = dir_next(&c, out);
        if (r < 0)
            break;
        if (out->dot || out->dotdot)
            continue;
        if (out->needs_gen) {
            char b[8], e[4];
            basis(out->name, b, e);
            gen_short(b, e, sn_next(&sn, b, e), out->sname);
        }
        if (!stricmp(out->name, name) || !stricmp(out->sname, name)) {
            r = 0;
            break;
        }
    }
    kfree(sn.e);
    cur_done(&c);
    return r == -ERROR_NO_MORE_FILES ? -ERROR_FILE_NOT_FOUND : r;
}

/* the short name of the entry at `rec_off`: count earlier entries with the same basis */
static void short_of(struct cdfs *m, u32 lba, u32 len, struct ient *target)
{
    char b[8], e[4];
    basis(target->name, b, e);
    struct dcursor c;
    u32 num = 1;
    struct ient *t = kmalloc(sizeof *t);
    if (t && cur_init(&c, m, lba, len, false)) {
        while (dir_next(&c, t) == 0 && t->rec_off < target->rec_off) {
            if (!t->needs_gen || t->dot || t->dotdot)
                continue;
            char b2[8], e2[4];
            basis(t->name, b2, e2);
            if (!strcmp(b, b2) && !strcmp(e, e2))
                num++;
        }
        cur_done(&c);
    }
    kfree(t);
    gen_short(b, e, num, target->sname);
}

static void root_ent(struct cdfs *m, bool primary, struct ient *e)
{
    memset(e, 0, offsetof(struct ient, raw));
    strcpy(e->name, "\\");
    strcpy(e->sname, "\\");
    e->attr = FA_DIR | FA_READONLY;
    e->ext[0].lba = primary ? m->proot_lba : m->root_lba;
    e->ext[0].len = primary ? m->proot_len : m->root_len;
    e->next = 1;
    e->date = m->vdate;
    e->time = m->vtime;
    e->rawlen = 0;
}

/* walk a volume-relative path ("\DIR\FILE") */
static int lookup(struct cdfs *m, const char *path, bool primary, struct ient *e)
{
    root_ent(m, primary, e);
    const char *p = path;
    while (*p == '\\')
        p++;
    while (*p) {
        const char *sep = strchr(p, '\\');
        u32 n = sep ? (u32)(sep - p) : strlen(p);
        char comp[256];
        if (n == 0 || n >= sizeof comp)
            return -ERROR_PATH_NOT_FOUND;
        memcpy(comp, p, n);
        comp[n] = 0;
        if (!(e->attr & FA_DIR))
            return -ERROR_PATH_NOT_FOUND;
        int r = dir_find(m, e->ext[0].lba, e->ext[0].len, comp, primary, e);
        if (r < 0)
            return (r == -ERROR_FILE_NOT_FOUND && sep) ? -ERROR_PATH_NOT_FOUND : r;
        p = sep ? sep + 1 : p + n;
        while (*p == '\\')
            p++;
    }
    return 0;
}

/* ------------------------------------------------------------------ VFS entry points */
static struct cdfs *enter(struct volume *v, int *err)
{
    struct cdrom *cd = v->cd;
    kmutex_lock(&v->lock);
    if (cd->changed)
        cd_rescan(cd);
    if (!cd->media) {
        *err = -ERROR_NOT_READY;
        kmutex_unlock(&v->lock);
        return NULL;
    }
    if (!cd->fs) {
        *err = -ERROR_UNRECOGNIZED_VOLUME;
        kmutex_unlock(&v->lock);
        return NULL;
    }
    return cd->fs;
}

static void leave(struct volume *v) { kmutex_unlock(&v->lock); }

static void stat_of(struct ient *e, struct vfs_stat *st)
{
    memset(st, 0, sizeof *st);
    st->size = e->size;
    st->attr = e->attr;
    st->wdate = st->cdate = st->adate = e->date;
    st->wtime = st->ctime = e->time;
    st->is_dir = (e->attr & FA_DIR) != 0;
    strlcpy(st->name, e->name, sizeof st->name);
    strlcpy(st->short_name, e->sname, sizeof st->short_name);
}

int cdfs_readonly_op(struct volume *v)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err == -ERROR_NOT_READY ? err : -ERROR_ACCESS_DENIED;
    leave(v);
    return -ERROR_ACCESS_DENIED;
}

int cdfs_stat(struct volume *v, const char *path, struct vfs_stat *st)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    struct ient *e = kmalloc(sizeof *e);
    int r = e ? lookup(m, path, false, e) : -ERROR_NOT_ENOUGH_MEMORY;
    if (r == 0)
        stat_of(e, st);
    kfree(e);
    leave(v);
    return r;
}

int cdfs_open(struct volume *v, const char *path, int flags, struct file *f)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    struct ient *e = kmalloc(sizeof *e);
    int r = e ? lookup(m, path, false, e) : -ERROR_NOT_ENOUGH_MEMORY;
    if (r == -ERROR_FILE_NOT_FOUND && (flags & O_CREATE))
        r = -ERROR_ACCESS_DENIED;
    else if (r == 0 && (flags & (O_WRITE | O_TRUNC | O_APPEND)))
        r = -ERROR_ACCESS_DENIED;
    else if (r == 0 && (flags & O_EXCL) && (flags & O_CREATE))
        r = -ERROR_FILE_EXISTS;
    struct cdfile *cf = NULL;
    if (r == 0) {
        cf = kmalloc(sizeof *cf + e->next * sizeof cf->ext[0]);
        if (!cf)
            r = -ERROR_NOT_ENOUGH_MEMORY;
    }
    if (r == 0) {
        cf->disc_id = m->cd->disc_id;
        cf->next = e->next;
        for (int i = 0; i < e->next; i++) {
            cf->ext[i].lba = e->ext[i].lba;
            cf->ext[i].len = e->ext[i].len;
        }
        f->vol = v;
        f->devdata = cf;
        f->first_cluster = e->ext[0].lba;
        f->size = e->size;
        f->pos = 0;
        f->flags = flags;
        f->attr = e->attr;
        f->is_dir = (e->attr & FA_DIR) != 0;
        f->wdate = f->cdate = e->date;
        f->wtime = f->ctime = e->time;
        f->dirty = false;
    }
    kfree(e);
    leave(v);
    return r;
}

void cdfs_close(struct file *f)
{
    kfree(f->devdata);
    f->devdata = NULL;
}

/* is the disc this file was opened on still (or again) in the drive? */
static int same_disc(struct volume *v, struct cdfile *cf)
{
    struct cdrom *cd = v->cd;
    if (cd->changed)
        cd_rescan(cd);
    if (!cd->media)
        return -ERROR_NOT_READY;
    if (cd->disc_id != cf->disc_id || !cd->fs)
        return -ERROR_WRONG_DISK;
    return 0;
}

int cdfs_read(struct file *f, void *buf, u32 n)
{
    struct volume *v = f->vol;
    struct cdfile *cf = f->devdata;
    if (f->is_dir)
        return -ERROR_ACCESS_DENIED;
    if (!cf)
        return -ERROR_INVALID_HANDLE;
    kmutex_lock(&v->lock);
    int r = same_disc(v, cf);
    if (r < 0) {
        kmutex_unlock(&v->lock);
        return r;
    }
    if (f->pos >= f->size) {
        kmutex_unlock(&v->lock);
        return 0;
    }
    n = MIN(n, f->size - f->pos);
    struct cdrom *cd = v->cd;
    u8 *p = buf;
    u32 done = 0;
    u8 *tmp = NULL;
    int err = 0;
    bool retried = false;
    while (done < n) {
        /* locate the extent */
        u32 pos = f->pos, base = 0;
        int x = 0;
        for (; x < cf->next; x++) {
            if (pos < base + cf->ext[x].len)
                break;
            base += cf->ext[x].len;
        }
        if (x == cf->next) {
            err = -ERROR_READ_FAULT;
            break;
        }
        u32 in = pos - base;
        u32 lba = cf->ext[x].lba + in / CD_SECTOR, off = in % CD_SECTOR;
        u32 left_ext = cf->ext[x].len - in;
        u32 want = MIN(n - done, left_ext);
        kmutex_lock(&cd->lock);
        if (off == 0 && want >= CD_SECTOR) {
            u32 cnt = MIN(want / CD_SECTOR, 32u);
            r = cd_read_cooked(cd, lba, cnt, p);
            want = cnt * CD_SECTOR;
        } else {
            if (!tmp)
                tmp = kmalloc(CD_SECTOR);
            r = tmp ? cd_read_cooked(cd, lba, 1, tmp) : -ERROR_NOT_ENOUGH_MEMORY;
            want = MIN(want, CD_SECTOR - off);
            if (r == 0)
                memcpy(p, tmp + off, want);
        }
        kmutex_unlock(&cd->lock);
        if (r == -ERROR_MEDIA_CHANGED && !retried) {
            /* a disc change seen by this read: if it is the same disc again, carry on */
            retried = true;
            r = same_disc(v, cf);
            if (r == 0)
                continue;
        }
        if (r < 0) {
            err = r == -ERROR_MEDIA_CHANGED ? -ERROR_WRONG_DISK : r;
            if (err == -ERROR_WRONG_DISK && !cd->media)
                err = -ERROR_NOT_READY;
            break;
        }
        p += want;
        done += want;
        f->pos += want;
    }
    kfree(tmp);
    kmutex_unlock(&v->lock);
    return done ? (int)done : err;
}

int cdfs_opendir(struct volume *v, const char *path, struct vfs_dir *d)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    struct ient *e = kmalloc(sizeof *e);
    int r = e ? lookup(m, path, false, e) : -ERROR_NOT_ENOUGH_MEMORY;
    if (r == 0 && !(e->attr & FA_DIR))
        r = -ERROR_DIRECTORY;
    if (r == 0) {
        d->vol = v;
        d->cluster = e->ext[0].lba;
        d->cd_len = e->ext[0].len;
        d->cd_disc = m->cd->disc_id;
        d->index = 0;
        d->root_fixed = e->ext[0].lba == m->root_lba;
    }
    kfree(e);
    leave(v);
    return r;
}

int cdfs_readdir(struct volume *v, struct vfs_dir *d, struct vfs_stat *st)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err == -ERROR_NOT_READY ? err : -ERROR_NO_MORE_FILES;
    if (m->cd->disc_id != d->cd_disc) {
        leave(v);
        return -ERROR_WRONG_DISK;
    }
    struct dcursor c;
    struct ient *e = kmalloc(sizeof *e);
    int r = -ERROR_NOT_ENOUGH_MEMORY;
    if (e && cur_init(&c, m, d->cluster, d->cd_len, false)) {
        c.off = d->index;
        for (;;) {
            r = dir_next(&c, e);
            if (r < 0)
                break;
            d->index = c.off;
            if ((e->dot || e->dotdot) && d->root_fixed)
                continue;
            if (e->needs_gen)
                short_of(m, d->cluster, d->cd_len, e);
            stat_of(e, st);
            if (!d->pattern[0] || wildcard_match(d->pattern, st->name) || wildcard_match(d->pattern, st->short_name)) {
                r = 0;
                break;
            }
        }
        cur_done(&c);
    }
    kfree(e);
    leave(v);
    return r < 0 && r != -ERROR_NOT_READY ? -ERROR_NO_MORE_FILES : r;
}

int cdfs_statfs(struct volume *v, u32 *total, u32 *freec, u32 *cbytes, char *label, char *fstype)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    if (total) *total = m->blocks;
    if (freec) *freec = 0;
    if (cbytes) *cbytes = CD_SECTOR;
    if (label) strlcpy(label, m->label, 12);
    if (fstype) strcpy(fstype, "CDFS");
    leave(v);
    return 0;
}

int cdfs_volinfo(struct volume *v, u32 *serial, char *label, u32 n, u32 *maxcomp, u32 *fsflags)
{
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    if (serial) *serial = m->serial;
    if (label) strlcpy(label, m->label, n);
    if (maxcomp) *maxcomp = m->joliet ? 110 : m->rr ? 255 : 221;
    /* FS_CASE_IS_PRESERVED, FS_UNICODE_STORED_ON_DISK (Joliet), FILE_READ_ONLY_VOLUME */
    if (fsflags) *fsflags = 0x2 | (m->joliet ? 0x4 : 0) | 0x80000;
    leave(v);
    return 0;
}

/* the raw primary-tree directory record of a path (MSCDEX 150Fh) */
int cdfs_raw_dirent(struct cdrom *cd, const char *path, void *rec, u32 size)
{
    struct volume *v = cd->vol;
    if (!v)
        return -ERROR_INVALID_DRIVE;
    int err;
    struct cdfs *m = enter(v, &err);
    if (!m)
        return err;
    struct ient *e = kmalloc(sizeof *e);
    const char *p = path;
    if (isalpha(p[0]) && p[1] == ':')
        p += 2;
    int r = e ? lookup(m, p, true, e) : -ERROR_NOT_ENOUGH_MEMORY;
    if (r == 0) {
        if (!e->rawlen) {
            /* the root: its "." record */
            struct dcursor c;
            if (cur_init(&c, m, m->proot_lba, m->proot_len, true)) {
                struct ient *t = kmalloc(sizeof *t);
                if (t && dir_next(&c, t) == 0) {
                    e->rawlen = t->rawlen;
                    memcpy(e->raw, t->raw, t->rawlen);
                }
                kfree(t);
                cur_done(&c);
            }
        }
        u32 k = MIN(size, (u32)e->rawlen);
        memcpy(rec, e->raw, k);
        r = (int)k;
    }
    kfree(e);
    leave(v);
    return r;
}
