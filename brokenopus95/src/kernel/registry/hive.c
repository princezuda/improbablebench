/*
 * Hive files and the lazy flusher.
 *
 * HKEY_LOCAL_MACHINE lives in C:\INFINITY\SYSTEM.DAT and HKEY_USERS in
 * C:\INFINITY\USER.DAT. File layout, all integers little endian:
 *
 *   header (64 bytes)
 *     0  magic "INF95HIV"          8  version (1)       12 header size (64)
 *     16 generation (+1 per save)  20 payload size      24 payload CRC-32
 *     28 key count                 32 value count       36 flags (0)
 *     40 save time, unix seconds (64 bit)
 *     48 label[12] ("SYSTEM", "USER", "SAVED")
 *     60 CRC-32 of bytes 0..59
 *   payload: the key tree in preorder. A key record is
 *     u16 name length, u16 flags, u32 value count, u32 subkey count,
 *     u64 last write time (FILETIME), name bytes (no terminator),
 *     then its values, each
 *       u16 name length, u16 reserved, u32 type, u32 data size, name, data
 *     then its subkey records.
 *   trailer: "HEND" and the payload CRC once more.
 *
 * Every length is checked against the buffer and both CRCs must match, so a
 * torn or truncated file is always recognised, never half-loaded.
 *
 * Saving is atomic in the Windows 95 manner: the new image goes to
 * SYSTEM.TMP and is read back and compared; then the current SYSTEM.DAT
 * becomes the backup SYSTEM.DA0 and SYSTEM.TMP is renamed to SYSTEM.DAT.
 * At every instant at least one complete, checksummed copy exists.
 *
 * Loading takes SYSTEM.DAT; a complete SYSTEM.TMP that is newer (the save was
 * cut off between the renames) wins over it; if SYSTEM.DAT is missing or
 * damaged the loader falls back to SYSTEM.TMP, then to the backup
 * SYSTEM.DA0, then to the built-in defaults, and says what happened in
 * FAULT.LOG. A damaged SYSTEM.DAT is kept as SYSTEM.BAD for inspection and
 * never rotated over the good backup.
 */
#include "regint.h"

#define HIVE_MAGIC      "INF95HIV"
#define HIVE_VERSION    1
#define HIVE_HDR        64
#define HIVE_TRAILER    0x444E4548u     /* "HEND" */
#define HIVE_MAX_FILE   (16u * 1024 * 1024)
#define FLUSH_DELAY_MS  3000            /* quiet time after the last change */
#define FLUSH_MAX_MS    15000           /* never hold changes longer than this */

struct hive_hdr {
    char magic[8];
    u32 version;
    u32 hdr_size;
    u32 generation;
    u32 payload_size;
    u32 payload_crc;
    u32 nkeys;
    u32 nvalues;
    u32 flags;
    u32 time_lo, time_hi;
    char label[12];
    u32 hdr_crc;
} PACKED;

static struct kmutex_simple save_lock;
static struct waitq flush_wq;
static bool flusher_started;
static volatile bool reg_frozen;

void reg_save_lock(void) { kmutex_lock(&save_lock); }
void reg_save_unlock(void) { kmutex_unlock(&save_lock); }

/* ------------------------------------------------------------------ writing */
struct wbuf {
    u8 *p;
    u32 len, cap;
    bool fail;
};

static void wput(struct wbuf *w, const void *d, u32 n)
{
    if (w->fail || !n)
        return;
    if (w->len + n > w->cap) {
        u32 nc = w->cap ? w->cap : 16384;
        while (nc < w->len + n)
            nc *= 2;
        if (nc > HIVE_MAX_FILE) {
            w->fail = true;
            return;
        }
        u8 *np = kmalloc(nc);
        if (!np) {
            w->fail = true;
            return;
        }
        if (w->len)
            memcpy(np, w->p, w->len);
        kfree(w->p);
        w->p = np;
        w->cap = nc;
    }
    memcpy(w->p + w->len, d, n);
    w->len += n;
}

static void wput16(struct wbuf *w, u16 v) { wput(w, &v, 2); }
static void wput32(struct wbuf *w, u32 v) { wput(w, &v, 4); }
static void wput64(struct wbuf *w, u64 v) { wput(w, &v, 8); }

struct sctx {
    struct wbuf w;
    struct reg_key *root;
    struct hive *hive;
    u32 nkeys, nvals;
};

static bool saved_with(struct reg_key *k, struct hive *h)
{
    return !(k->flags & (RK_VOLATILE | RK_DELETED)) && k->hive == h;
}

static int ser_pre(struct reg_key *k, void *c, int depth)
{
    struct sctx *s = c;
    if (k != s->root && !saved_with(k, s->hive))
        return 1;
    u32 nsub = 0;
    for (u32 i = 0; i < k->nkids; i++)
        if (saved_with(k->kids[i], s->hive))
            nsub++;
    u32 nl = strlen(k->name);
    wput16(&s->w, nl);
    wput16(&s->w, 0);
    wput32(&s->w, k->nvals);
    wput32(&s->w, nsub);
    wput64(&s->w, k->last_write);
    wput(&s->w, k->name, nl);
    for (u32 i = 0; i < k->nvals; i++) {
        struct reg_value *v = k->vals[i];
        u32 vl = strlen(v->name);
        wput16(&s->w, vl);
        wput16(&s->w, 0);
        wput32(&s->w, v->type);
        wput32(&s->w, v->size);
        wput(&s->w, v->name, vl);
        wput(&s->w, v->data, v->size);
    }
    s->nkeys++;
    s->nvals += k->nvals;
    return s->w.fail ? -ERROR_NOT_ENOUGH_MEMORY : 0;
}

/* caller holds reg_lock */
int hive_serialize(struct reg_key *root, const char *label, u32 generation, u8 **out, u32 *outlen)
{
    struct sctx s;
    memset(&s, 0, sizeof s);
    s.root = root;
    s.hive = root->hive;
    struct hive_hdr hdr;
    memset(&hdr, 0, sizeof hdr);
    wput(&s.w, &hdr, sizeof hdr);      /* placeholder */
    int r = key_walk(root, ser_pre, NULL, &s);
    if (r < 0 || s.w.fail) {
        kfree(s.w.p);
        return r < 0 ? r : -ERROR_NOT_ENOUGH_MEMORY;
    }
    u32 psize = s.w.len - HIVE_HDR;
    u32 pcrc = crc32(0, s.w.p + HIVE_HDR, psize);
    wput32(&s.w, HIVE_TRAILER);
    wput32(&s.w, pcrc);
    if (s.w.fail) {
        kfree(s.w.p);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(hdr.magic, HIVE_MAGIC, 8);
    hdr.version = HIVE_VERSION;
    hdr.hdr_size = HIVE_HDR;
    hdr.generation = generation;
    hdr.payload_size = psize;
    hdr.payload_crc = pcrc;
    hdr.nkeys = s.nkeys;
    hdr.nvalues = s.nvals;
    u64 now = time_unix();
    hdr.time_lo = (u32)now;
    hdr.time_hi = (u32)(now >> 32);
    strlcpy(hdr.label, label, sizeof hdr.label);
    hdr.hdr_crc = crc32(0, &hdr, offsetof(struct hive_hdr, hdr_crc));
    memcpy(s.w.p, &hdr, sizeof hdr);
    *out = s.w.p;
    *outlen = s.w.len;
    return 0;
}

/* ------------------------------------------------------------------ reading */
struct rbuf {
    const u8 *p;
    u32 len, pos;
};

static bool rget(struct rbuf *r, void *d, u32 n)
{
    if (n > r->len - r->pos)
        return false;
    memcpy(d, r->p + r->pos, n);
    r->pos += n;
    return true;
}

static const u8 *rskip(struct rbuf *r, u32 n)
{
    if (n > r->len - r->pos)
        return NULL;
    const u8 *p = r->p + r->pos;
    r->pos += n;
    return p;
}

static struct reg_key *read_key(struct rbuf *r, struct hive *h, u32 *nsub, u32 *nvals, const char **why)
{
    u16 nl, fl;
    u32 nv, ns;
    u64 lw;
    if (!rget(r, &nl, 2) || !rget(r, &fl, 2) || !rget(r, &nv, 4) || !rget(r, &ns, 4) || !rget(r, &lw, 8)) {
        *why = "is truncated inside a key record";
        return NULL;
    }
    const u8 *name = rskip(r, nl);
    if (!name || !nl || !reg_name_ok((const char *)name, nl, REG_MAX_KEY_NAME)) {
        *why = "has an invalid key name";
        return NULL;
    }
    for (u32 i = 0; i < nl; i++)
        if (name[i] == '\\') {
            *why = "has an invalid key name";
            return NULL;
        }
    if (nv > 1000000 || ns > 1000000) {
        *why = "has an impossible key record";
        return NULL;
    }
    struct reg_key *k = key_new((const char *)name, nl, h, 0);
    if (!k) {
        *why = "cannot be loaded: out of memory";
        return NULL;
    }
    k->last_write = lw;
    for (u32 i = 0; i < nv; i++) {
        u16 vnl, rsv;
        u32 type, size;
        if (!rget(r, &vnl, 2) || !rget(r, &rsv, 2) || !rget(r, &type, 4) || !rget(r, &size, 4)) {
            *why = "is truncated inside a value record";
            goto bad;
        }
        const u8 *vn = rskip(r, vnl);
        if (!vn || !reg_name_ok((const char *)vn, vnl, REG_MAX_VALUE_NAME)) {
            *why = "has an invalid value name";
            goto bad;
        }
        if (size > REG_MAX_DATA) {
            *why = "has an oversized value";
            goto bad;
        }
        const u8 *data = rskip(r, size);
        if (!data) {
            *why = "is truncated inside value data";
            goto bad;
        }
        if (key_append_value_raw(k, (const char *)vn, vnl, type, data, size) < 0) {
            *why = "cannot be loaded: out of memory";
            goto bad;
        }
    }
    *nsub = ns;
    *nvals += nv;
    return k;
bad:
    key_free(k);
    return NULL;
}

struct pframe { struct reg_key *k; u32 rem; };

int hive_parse(const u8 *buf, u32 len, const char *expect_label, struct hive *h, struct reg_key **root, u32 *gen,
               u64 *saved, const char **why)
{
    struct hive_hdr hdr;
    *root = NULL;
    *why = "is damaged";
    if (len < HIVE_HDR + 8) {
        *why = len ? "is truncated (shorter than its header)" : "is empty";
        return -ERROR_BADDB;
    }
    memcpy(&hdr, buf, sizeof hdr);
    if (memcmp(hdr.magic, HIVE_MAGIC, 8)) {
        *why = "is not a registry file";
        return -ERROR_NOT_REGISTRY_FILE;
    }
    if (hdr.hdr_crc != crc32(0, &hdr, offsetof(struct hive_hdr, hdr_crc))) {
        *why = "has a bad header checksum";
        return -ERROR_BADDB;
    }
    if (hdr.version != HIVE_VERSION || hdr.hdr_size != HIVE_HDR) {
        *why = "was written by an unknown registry version";
        return -ERROR_BADDB;
    }
    if (hdr.payload_size > len - HIVE_HDR - 8) {
        *why = "is truncated";
        return -ERROR_BADDB;
    }
    u32 trailer[2];
    memcpy(trailer, buf + HIVE_HDR + hdr.payload_size, 8);
    if (trailer[0] != HIVE_TRAILER || trailer[1] != hdr.payload_crc) {
        *why = "is truncated (no end marker)";
        return -ERROR_BADDB;
    }
    if (crc32(0, buf + HIVE_HDR, hdr.payload_size) != hdr.payload_crc) {
        *why = "has a bad data checksum";
        return -ERROR_BADDB;
    }
    char label[13];
    memcpy(label, hdr.label, 12);
    label[12] = 0;
    if (expect_label && stricmp(label, expect_label)) {
        *why = "belongs to a different hive";
        return -ERROR_BADDB;
    }
    struct rbuf r = { buf + HIVE_HDR, hdr.payload_size, 0 };
    u32 nsub = 0, nvals = 0, nkeys = 1;
    struct reg_key *top = read_key(&r, h, &nsub, &nvals, why);
    if (!top)
        return -ERROR_BADDB;
    struct pframe *st = kmalloc(sizeof *st * (REG_MAX_DEPTH + 2));
    if (!st) {
        key_destroy_detached(top);
        *why = "cannot be loaded: out of memory";
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    int sp = 0;
    st[0].k = top;
    st[0].rem = nsub;
    while (sp >= 0) {
        if (!st[sp].rem) {
            sp--;
            continue;
        }
        st[sp].rem--;
        u32 ns = 0;
        struct reg_key *k = read_key(&r, h, &ns, &nvals, why);
        if (!k)
            goto fail;
        if (key_add_child(st[sp].k, k) < 0) {
            key_free(k);
            *why = "cannot be loaded: out of memory";
            goto fail;
        }
        nkeys++;
        if (ns) {
            if (sp + 1 >= REG_MAX_DEPTH) {
                *why = "is nested too deeply";
                goto fail;
            }
            sp++;
            st[sp].k = k;
            st[sp].rem = ns;
        }
    }
    kfree(st);
    if (r.pos != r.len || nkeys != hdr.nkeys || nvals != hdr.nvalues) {
        *why = "does not match its own key and value counts";
        key_destroy_detached(top);
        return -ERROR_BADDB;
    }
    *root = top;
    if (gen)
        *gen = hdr.generation;
    if (saved)
        *saved = ((u64)hdr.time_hi << 32) | hdr.time_lo;
    *why = "";
    return 0;
fail:
    kfree(st);
    key_destroy_detached(top);
    return -ERROR_BADDB;
}

/* ------------------------------------------------------------------ files */
static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '\\');
    return s ? s + 1 : path;
}

static void unlink_quiet(const char *path)
{
    struct vfs_stat st;
    if (vfs_stat(path, &st) == 0)
        vfs_unlink(path);
}

/* write, flush to disk and read back */
static int write_verified(const char *path, const u8 *buf, u32 len)
{
    int r = vfs_write_file(path, buf, len);
    if (r < 0)
        return r;
    vfs_sync_all();
    void *back = NULL;
    u32 blen = 0;
    r = vfs_read_file(path, &back, &blen);
    if (r < 0)
        return r;
    bool same = blen == len && !memcmp(back, buf, len);
    kfree(back);
    return same ? 0 : -ERROR_WRITE_FAULT;
}

/* SYSTEM.TMP -> verify -> SYSTEM.DAT becomes SYSTEM.DA0 -> SYSTEM.TMP becomes SYSTEM.DAT */
static int write_main(const char *base, const u8 *buf, u32 len)
{
    char dat[MAX_PATH], tmp[MAX_PATH], da0[MAX_PATH];
    snprintf(dat, sizeof dat, "%s.DAT", base);
    snprintf(tmp, sizeof tmp, "%s.TMP", base);
    snprintf(da0, sizeof da0, "%s.DA0", base);
    int r = write_verified(tmp, buf, len);
    if (r < 0) {
        unlink_quiet(tmp);
        return r;
    }
    struct vfs_stat st;
    if (vfs_stat(dat, &st) == 0) {
        unlink_quiet(da0);
        if (vfs_rename(dat, da0) < 0)
            vfs_unlink(dat);        /* the verified .TMP is the copy that matters */
    }
    r = vfs_rename(tmp, dat);
    vfs_sync_all();
    return r;
}

/* a loaded or saved hive at an exact path: write aside, then replace */
static int write_single(const char *path, const u8 *buf, u32 len)
{
    char tmp[MAX_PATH];
    if (strlen(path) + 5 >= sizeof tmp)
        return -ERROR_FILENAME_EXCED_RANGE;
    snprintf(tmp, sizeof tmp, "%s.TMP", path);
    int r = write_verified(tmp, buf, len);
    if (r < 0) {
        unlink_quiet(tmp);
        return r;
    }
    unlink_quiet(path);
    r = vfs_rename(tmp, path);
    vfs_sync_all();
    return r;
}

int hive_save(struct hive *h)
{
    kmutex_lock(&save_lock);
    REG_LOCK();
    if (!h->persistent || !h->dirty || reg_frozen) {
        REG_UNLOCK();
        kmutex_unlock(&save_lock);
        return 0;
    }
    u32 gen = h->generation + 1;
    u8 *buf = NULL;
    u32 len = 0;
    int r = hive_serialize(h->root, h->label, gen, &buf, &len);
    if (r == 0) {
        h->dirty = false;
        h->generation = gen;
    }
    REG_UNLOCK();
    if (r == 0) {
        r = h->main ? write_main(h->base, buf, len) : write_single(h->base, buf, len);
        kfree(buf);
    }
    REG_LOCK();
    if (r < 0) {
        h->fails++;
        if (!h->dirty) {
            h->dirty = true;
            h->first_dirty = ticks;
        }
        h->last_change = ticks;
        u32 backoff = MIN(h->fails, 6u) * 5000;
        h->retry_at = ticks + backoff;
        klog(LOG_FAULT, "registry: saving %s failed (error %d); retrying in %u s", h->label, -r, backoff / 1000);
    } else {
        h->fails = 0;
        h->retry_at = 0;
        h->saves++;
        h->saved_at = ticks;
        klog(LOG_SYS, "registry: %s saved to %s%s (generation %u, %u bytes)", h->label, base_name(h->base),
             h->main ? ".DAT" : "", gen, len);
    }
    REG_UNLOCK();
    kmutex_unlock(&save_lock);
    return r;
}

int hive_save_file(struct reg_key *k, const char *path, bool must_not_exist)
{
    struct vfs_stat st;
    if (must_not_exist && vfs_stat(path, &st) == 0)
        return -ERROR_ALREADY_EXISTS;
    u8 *buf = NULL;
    u32 len = 0;
    REG_LOCK();
    int r = (k->flags & RK_DELETED) ? -ERROR_KEY_DELETED : hive_serialize(k, "SAVED", 1, &buf, &len);
    REG_UNLOCK();
    if (r < 0)
        return r;
    r = write_single(path, buf, len);
    kfree(buf);
    return r;
}

int hive_load_file(const char *path, struct hive *h, struct reg_key **root)
{
    void *data = NULL;
    u32 len = 0;
    int r = vfs_read_file(path, &data, &len);
    if (r < 0)
        return r;
    const char *why;
    r = hive_parse(data, len, NULL, h, root, NULL, NULL, &why);
    kfree(data);
    if (r < 0)
        klog(LOG_APP, "registry: %s %s", path, why);
    return r;
}

/* ------------------------------------------------------------------ boot load with fallback */
struct cand {
    char path[MAX_PATH];
    bool exists;
    const char *why;
    struct reg_key *root;
    u32 gen;
    u64 saved;
};

static void try_load(struct cand *c, struct hive *h)
{
    void *data = NULL;
    u32 len = 0;
    c->root = NULL;
    c->why = "is missing";
    int r = vfs_read_file(c->path, &data, &len);
    if (r == -ERROR_FILE_NOT_FOUND || r == -ERROR_PATH_NOT_FOUND) {
        c->exists = false;
        return;
    }
    c->exists = true;
    if (r < 0) {
        c->why = "cannot be read";
        return;
    }
    if (len > HIVE_MAX_FILE) {
        c->why = "is too large";
        kfree(data);
        return;
    }
    hive_parse(data, len, h->label, h, &c->root, &c->gen, &c->saved, &c->why);
    kfree(data);
}

static void fmt_time(u64 t, char *out, u32 n)
{
    struct datetime dt;
    unix_to_datetime(t, &dt);
    snprintf(out, n, "%04u-%02u-%02u %02u:%02u:%02u", dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
}

struct countctx { u32 keys, vals; };
static int count_pre(struct reg_key *k, void *c, int d)
{
    struct countctx *x = c;
    x->keys++;
    x->vals += k->nvals;
    return 0;
}

void hive_load_main(struct hive *h)
{
    static struct cand dat, tmp, da0;     /* boot time only; keeps the stack small */
    char bad[MAX_PATH], when[24];
    snprintf(dat.path, sizeof dat.path, "%s.DAT", h->base);
    snprintf(tmp.path, sizeof tmp.path, "%s.TMP", h->base);
    snprintf(da0.path, sizeof da0.path, "%s.DA0", h->base);
    snprintf(bad, sizeof bad, "%s.BAD", h->base);
    const char *hn = h == &hive_system ? "HKEY_LOCAL_MACHINE" : h == &hive_user ? "HKEY_USERS" : h->label;
    const char *fd = base_name(dat.path), *ft = base_name(tmp.path), *fb = base_name(da0.path);

    try_load(&dat, h);
    try_load(&tmp, h);
    try_load(&da0, h);

    struct cand *pick = NULL;
    if (dat.root) {
        pick = &dat;
        if (tmp.root && tmp.gen > dat.gen) {
            pick = &tmp;
            klog(LOG_FAULT, "registry: the last save of %s was interrupted before it was renamed; using %s "
                 "(generation %u) over %s (generation %u)", h->label, ft, tmp.gen, fd, dat.gen);
        }
    } else if (tmp.root) {
        pick = &tmp;
        klog(LOG_FAULT, "registry: %s %s; recovered %s from %s, a complete save that was interrupted "
             "before it was renamed (generation %u)", fd, dat.why, hn, ft, tmp.gen);
    } else if (da0.root) {
        pick = &da0;
        fmt_time(da0.saved, when, sizeof when);
        klog(LOG_FAULT, "registry: %s %s; restored %s from the backup %s (generation %u, saved %s). "
             "Changes made after that save are lost.", fd, dat.why, hn, fb, da0.gen, when);
    } else if (dat.exists || da0.exists || tmp.exists) {
        klog(LOG_FAULT, "registry: %s %s and the backup %s %s; rebuilding %s from the defaults", fd, dat.why, fb,
             da0.why, hn);
    } else {
        klog(LOG_SYS, "registry: no %s yet; creating %s from the defaults", fd, hn);
    }
    if (pick == &dat && da0.exists && !da0.root)
        klog(LOG_SYS, "registry: the backup %s %s; it is replaced at the next save", fb, da0.why);

    /* never let the next save rotate a damaged file over the good backup */
    if (dat.exists && !dat.root) {
        unlink_quiet(bad);
        if (vfs_rename(dat.path, bad) < 0)
            vfs_unlink(dat.path);
        else
            klog(LOG_FAULT, "registry: the damaged %s was kept as %s", fd, base_name(bad));
    }
    if (tmp.exists && pick != &tmp)
        unlink_quiet(tmp.path);

    REG_LOCK();
    struct reg_key *early = NULL;
    if (h->root->nkids || h->root->nvals)
        early = key_take_contents(h->root);     /* written by kernel code before the hive was loaded */
    if (pick) {
        key_graft(h->root, pick->root);
        pick->root = NULL;
        h->generation = pick->gen;
    }
    h->persistent = true;
    if (early) {
        key_merge(h->root, early);
        key_destroy_detached(early);
    }
    struct countctx cc = { 0, 0 };
    key_walk(h->root, count_pre, NULL, &cc);
    if (pick) {
        fmt_time(pick->saved, when, sizeof when);
        snprintf(h->source, sizeof h->source, "%s%s, generation %u, saved %s", base_name(pick->path),
                 pick == &da0 ? " (backup)" : pick == &tmp ? " (interrupted save)" : "", pick->gen, when);
        if (pick == &dat)
            klog(LOG_SYS, "registry: %s loaded from %s (generation %u, %u keys, %u values)", hn, fd, dat.gen,
                 cc.keys, cc.vals);
    } else {
        strlcpy(h->source, "defaults", sizeof h->source);
    }
    if (pick != &dat) {
        h->dirty = false;
        hive_mark_dirty(h);     /* write a fresh .DAT right away */
    }
    REG_UNLOCK();
    struct cand *all[3] = { &dat, &tmp, &da0 };
    for (int i = 0; i < 3; i++)
        if (all[i]->root) {
            key_destroy_detached(all[i]->root);
            all[i]->root = NULL;
        }
}

/* ------------------------------------------------------------------ flusher */
void reg_wake_flusher(void)
{
    if (flusher_started)
        waitq_wake_all(&flush_wq);
}

static bool hive_due(struct hive *h, u64 now)
{
    if (!h->dirty || !h->persistent)
        return false;
    if (h->retry_at && now < h->retry_at)
        return false;
    return now - h->last_change >= FLUSH_DELAY_MS || now - h->first_dirty >= FLUSH_MAX_MS;
}

static void flusher(void *arg)
{
    (void)arg;
    for (;;) {
        waitq_wait(&flush_wq, 1000);
        reg_sample_perf();
        if (reg_frozen)
            continue;
        kmutex_lock(&save_lock);
        for (int guard = 0; guard < 16; guard++) {
            struct hive *due = NULL;
            REG_LOCK();
            struct list *it;
            list_for_each(it, &reg_hives) {
                struct hive *h = container_of(it, struct hive, link);
                if (hive_due(h, ticks)) {
                    due = h;
                    break;
                }
            }
            REG_UNLOCK();
            if (!due)
                break;
            hive_save(due);
        }
        kmutex_unlock(&save_lock);
    }
}

int registry_flush_all(void)
{
    if (!reg_ready || reg_frozen)
        return 0;
    int first = 0;
    kmutex_lock(&save_lock);
    struct list *it;
    list_for_each(it, &reg_hives) {
        struct hive *h = container_of(it, struct hive, link);
        if (h->dirty && h->persistent) {
            h->retry_at = 0;
            int r = hive_save(h);
            if (r < 0 && !first)
                first = r;
        }
    }
    if (system_state == 2) {
        reg_frozen = true;
        klog(LOG_SYS, "registry: saved for shutdown");
    }
    kmutex_unlock(&save_lock);
    return first;
}

void registry_flush(void)
{
    registry_flush_all();
}

void registry_init(void)
{
    reg_init_memory();
    kmutex_init(&save_lock, "regsave");
    waitq_init(&flush_wq);
    if (!vfs_ready()) {
        klog(LOG_FAULT, "registry: no C: drive; the registry runs from defaults in memory only");
        REG_LOCK();
        reg_apply_defaults();
        REG_UNLOCK();
        reg_build_volatile();
        return;
    }
    u64 t0 = ticks;
    hive_load_main(&hive_system);
    hive_load_main(&hive_user);
    REG_LOCK();
    reg_apply_defaults();
    REG_UNLOCK();
    reg_build_volatile();
    registry_sync_devices();
    reg_publish_status();
    registry_flush_all();      /* first boot or a recovery: get a good .DAT on disk now */
    flusher_started = true;
    thread_create_kernel("regflush", flusher, NULL, 14);
    klog(LOG_SYS, "registry: ready in %u ms (HKLM from %s; HKU from %s)", (u32)(ticks - t0), hive_system.source,
         hive_user.source);
}
