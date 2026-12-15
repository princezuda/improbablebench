/*
 * FAT12 / FAT16 / FAT32 with VFAT long file names, read and write.
 *
 * Crash safety: FAT updates are written through to disk immediately (both
 * copies), file data is write-back and directory entries are updated when a
 * file is flushed or closed. The "clean shutdown" bit in FAT[1] is cleared
 * while a volume is mounted and set again at shutdown; if it is found clear at
 * mount time the volume was not shut down cleanly and fat_check() runs, which
 * does what ScanDisk did: walks every directory, repairs cross-linked and
 * truncated chains, fixes file sizes, recovers lost chains into
 * \FOUND.000\FILEnnnn.CHK and recounts free space.
 */
#include "kernel.h"
#include "fat.h"

#define DIRENT_SIZE 32
#define ATTR_LFN 0x0F

static inline bool is_eoc(struct volume *v, u32 c)
{
    if (v->fat_type == 12) return c >= 0xFF8;
    if (v->fat_type == 16) return c >= 0xFFF8;
    return c >= 0x0FFFFFF8;
}
static inline bool is_bad(struct volume *v, u32 c)
{
    if (v->fat_type == 12) return c == 0xFF7;
    if (v->fat_type == 16) return c == 0xFFF7;
    return c == 0x0FFFFFF7;
}
static inline bool valid_cluster(struct volume *v, u32 c) { return c >= 2 && c <= v->total_clusters + 1; }
static inline u32 clus_sector(struct volume *v, u32 c) { return v->data_start + (c - 2) * v->spc; }

/* ------------------------------------------------------------------ raw io */
static int vread(struct volume *v, u32 sector, u32 off, void *buf, u32 n)
{
    sector += off / 512;
    off %= 512;
    u8 *p = buf;
    if (off == 0 && (n % 512) == 0)
        return bcache_read(v->dev, sector, buf, n);
    u8 tmp[512];
    while (n) {
        int r = bcache_read(v->dev, sector, tmp, 512);
        if (r < 0)
            return r;
        u32 k = MIN(n, 512 - off);
        memcpy(p, tmp + off, k);
        p += k;
        n -= k;
        off = 0;
        sector++;
    }
    return 0;
}

static int vwrite(struct volume *v, u32 sector, u32 off, const void *buf, u32 n, bool sync)
{
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    sector += off / 512;
    off %= 512;
    const u8 *p = buf;
    if (off == 0 && (n % 512) == 0)
        return bcache_write(v->dev, sector, buf, n, sync);
    u8 tmp[512];
    while (n) {
        u32 k = MIN(n, 512 - off);
        if (k < 512) {
            int r = bcache_read(v->dev, sector, tmp, 512);
            if (r < 0)
                return r;
        }
        memcpy(tmp + off, p, k);
        int r = bcache_write(v->dev, sector, tmp, 512, sync);
        if (r < 0)
            return r;
        p += k;
        n -= k;
        off = 0;
        sector++;
    }
    return 0;
}

/* ------------------------------------------------------------------ FAT */
static u32 fat_get(struct volume *v, u32 c)
{
    if (!valid_cluster(v, c) && c > 1)
        return v->eoc;
    u32 val = 0;
    switch (v->fat_type) {
    case 12: {
        u16 w = 0;
        if (v->fat12)
            w = v->fat12[c + c / 2] | (v->fat12[c + c / 2 + 1] << 8);
        else
            vread(v, v->fat_start, c + c / 2, &w, 2);
        val = (c & 1) ? (w >> 4) : (w & 0xFFF);
        break;
    }
    case 16: {
        u16 w = 0;
        vread(v, v->fat_start, c * 2, &w, 2);
        val = w;
        break;
    }
    default:
        vread(v, v->fat_start, c * 4, &val, 4);
        val &= 0x0FFFFFFF;
        break;
    }
    return val;
}

/* Floppies: FAT12 changes go to the in-memory FAT and are written out at the end of
 * the call that made them (fat_flush_meta), so a file written cluster by cluster
 * does not move the head back to the FAT for every cluster. */
static int fat12_set_deferred(struct volume *v, u32 c, u32 val)
{
    u32 o = c + c / 2;
    u16 w = v->fat12[o] | (v->fat12[o + 1] << 8);
    if (c & 1)
        w = (w & 0x000F) | ((val & 0xFFF) << 4);
    else
        w = (w & 0xF000) | (val & 0xFFF);
    v->fat12[o] = (u8)w;
    v->fat12[o + 1] = (u8)(w >> 8);
    v->fat12_dirty |= 1u << (o / 512);
    v->fat12_dirty |= 1u << ((o + 1) / 512);
    return 0;
}

int fat_flush_meta(struct volume *v)
{
    if (!v->fat12_dirty || !v->fat12)
        return 0;
    kmutex_lock(&v->lock);
    int r = 0;
    for (u32 s = 0; s < v->fat_size && s < 32; s++) {
        if (!(v->fat12_dirty & (1u << s)))
            continue;
        for (u32 i = 0; i < v->nfats; i++)
            r |= vwrite(v, v->fat_start + i * v->fat_size + s, 0, v->fat12 + s * 512, 512, true);
    }
    v->fat12_dirty = 0;
    kmutex_unlock(&v->lock);
    return r;
}

static int fat_set(struct volume *v, u32 c, u32 val)
{
    int r = 0;
    if (v->fat_type == 12 && v->fat12 && v->removable)
        return fat12_set_deferred(v, c, val);
    for (u32 i = 0; i < v->nfats; i++) {
        u32 base = v->fat_start + i * v->fat_size;
        switch (v->fat_type) {
        case 12: {
            u16 w = 0;
            if (v->fat12)
                w = v->fat12[c + c / 2] | (v->fat12[c + c / 2 + 1] << 8);
            else
                vread(v, base, c + c / 2, &w, 2);
            if (c & 1)
                w = (w & 0x000F) | ((val & 0xFFF) << 4);
            else
                w = (w & 0xF000) | (val & 0xFFF);
            r |= vwrite(v, base, c + c / 2, &w, 2, true);
            if (v->fat12 && i == v->nfats - 1) {
                v->fat12[c + c / 2] = (u8)w;
                v->fat12[c + c / 2 + 1] = (u8)(w >> 8);
            }
            break;
        }
        case 16: {
            u16 w = (u16)val;
            r |= vwrite(v, base, c * 2, &w, 2, true);
            break;
        }
        default: {
            u32 old = 0;
            vread(v, base, c * 4, &old, 4);
            u32 w = (old & 0xF0000000) | (val & 0x0FFFFFFF);
            r |= vwrite(v, base, c * 4, &w, 4, true);
            break;
        }
        }
    }
    return r;
}

u32 fat_count_free(struct volume *v)
{
    u32 n = 0;
    for (u32 c = 2; c <= v->total_clusters + 1; c++)
        if (fat_get(v, c) == 0)
            n++;
    return n;
}

static void write_fsinfo(struct volume *v)
{
    if (v->fat_type != 32 || !v->fsinfo_sector || v->readonly)
        return;
    u8 s[512];
    if (vread(v, v->fsinfo_sector, 0, s, 512) < 0)
        return;
    if (*(u32 *)s != 0x41615252)
        return;
    *(u32 *)(s + 488) = v->free_valid ? v->free_count : 0xFFFFFFFF;
    *(u32 *)(s + 492) = v->next_free;
    vwrite(v, v->fsinfo_sector, 0, s, 512, true);
}

static u32 alloc_cluster(struct volume *v, u32 prev)
{
    u32 total = v->total_clusters;
    u32 start = v->next_free;
    if (start < 2 || start > total + 1)
        start = 2;
    /* prefer the cluster right after prev for contiguous files */
    if (prev && valid_cluster(v, prev + 1) && fat_get(v, prev + 1) == 0)
        start = prev + 1;
    u32 c = start;
    for (u32 i = 0; i < total; i++) {
        if (fat_get(v, c) == 0) {
            if (fat_set(v, c, v->eoc) < 0)
                return 0;
            if (prev)
                fat_set(v, prev, c);
            v->next_free = c + 1;
            if (v->free_valid && v->free_count)
                v->free_count--;
            return c;
        }
        if (++c > total + 1)
            c = 2;
    }
    return 0;
}

static void free_chain(struct volume *v, u32 c)
{
    for (u32 guard = 0; valid_cluster(v, c) && guard <= v->total_clusters; guard++) {
        u32 next = fat_get(v, c);
        fat_set(v, c, 0);
        if (v->free_valid)
            v->free_count++;
        if (c < v->next_free)
            v->next_free = c;
        if (is_eoc(v, next) || next == 0 || is_bad(v, next))
            break;
        c = next;
    }
}

static int zero_cluster(struct volume *v, u32 c)
{
    u8 *z = kzalloc(v->cluster_bytes);
    if (!z)
        return -ERROR_NOT_ENOUGH_MEMORY;
    int r = vwrite(v, clus_sector(v, c), 0, z, v->cluster_bytes, true);
    kfree(z);
    return r;
}

/* ------------------------------------------------------------------ directories */
static u32 root_first(struct volume *v) { return v->fat_type == 32 ? v->root_cluster : 0; }

/* locate directory entry `index` of directory `first`; allocate if extend */
static int dirent_loc(struct volume *v, u32 first, u32 index, u32 *sector, u32 *off, bool extend)
{
    if (first == 0) {
        if (index >= v->root_entries)
            return -ERROR_HANDLE_DISK_FULL;
        *sector = v->root_start + (index * DIRENT_SIZE) / 512;
        *off = (index * DIRENT_SIZE) % 512;
        return 0;
    }
    u32 epc = v->cluster_bytes / DIRENT_SIZE;
    u32 cidx = index / epc;
    u32 c = first;
    for (u32 i = 0; i < cidx; i++) {
        u32 n = fat_get(v, c);
        if (is_eoc(v, n) || !valid_cluster(v, n)) {
            if (!extend)
                return -ERROR_NO_MORE_FILES;
            n = alloc_cluster(v, c);
            if (!n)
                return -ERROR_DISK_FULL;
            zero_cluster(v, n);
        }
        c = n;
    }
    *sector = clus_sector(v, c) + ((index % epc) * DIRENT_SIZE) / 512;
    *off = ((index % epc) * DIRENT_SIZE) % 512;
    return 0;
}

static int dirent_read(struct volume *v, u32 first, u32 index, struct fat_dirent *de)
{
    u32 s, o;
    int r = dirent_loc(v, first, index, &s, &o, false);
    if (r < 0)
        return r;
    return vread(v, s, o, de, DIRENT_SIZE);
}

static int dirent_write(struct volume *v, u32 first, u32 index, const void *de)
{
    u32 s, o;
    int r = dirent_loc(v, first, index, &s, &o, true);
    if (r < 0)
        return r;
    return vwrite(v, s, o, de, DIRENT_SIZE, true);
}

static u8 lfn_checksum(const u8 *name)
{
    u8 s = 0;
    for (int i = 0; i < 11; i++)
        s = ((s & 1) << 7) + (s >> 1) + name[i];
    return s;
}

static void short_to_str(const u8 *n, char *out)
{
    int k = 0;
    for (int i = 0; i < 8 && n[i] != ' '; i++)
        out[k++] = (i == 0 && n[i] == 0x05) ? (char)0xE5 : n[i];
    if (n[8] != ' ') {
        out[k++] = '.';
        for (int i = 8; i < 11 && n[i] != ' '; i++)
            out[k++] = n[i];
    }
    out[k] = 0;
}

/* iterate: returns next entry at or after *index (skipping free/deleted),
 * with its long name. *lfn_start receives the index of its first LFN slot. */
static int dir_next(struct volume *v, u32 first, u32 *index, struct fat_dirent *de, char *longname, u32 *lfn_start,
                    bool include_volume)
{
    u16 lname[260];
    int lfn_seq = -1;
    u8 lfn_sum = 0;
    u32 lstart = 0;
    for (u32 guard = 0; guard < 65536 * 2; guard++) {
        int r = dirent_read(v, first, *index, de);
        if (r < 0)
            return -ERROR_NO_MORE_FILES;
        u32 cur = *index;
        (*index)++;
        u8 c0 = de->name[0];
        if (c0 == 0)
            return -ERROR_NO_MORE_FILES;
        if (c0 == 0xE5) {
            lfn_seq = -1;
            continue;
        }
        if (de->attr == ATTR_LFN) {
            u8 *e = (u8 *)de;
            int seq = e[0] & 0x1F;
            if (e[0] & 0x40) {
                memset(lname, 0, sizeof lname);
                lfn_seq = seq;
                lfn_sum = e[13];
                lstart = cur;
            } else if (lfn_seq < 0 || seq != lfn_seq - 1 || e[13] != lfn_sum) {
                lfn_seq = -1;
                continue;
            } else {
                lfn_seq = seq;
            }
            if (seq < 1 || seq > 20) {
                lfn_seq = -1;
                continue;
            }
            int base = (seq - 1) * 13;
            static const int offs[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int i = 0; i < 13 && base + i < 259; i++)
                lname[base + i] = e[offs[i]] | (e[offs[i] + 1] << 8);
            continue;
        }
        if ((de->attr & FA_VOLUME) && !include_volume) {
            lfn_seq = -1;
            continue;
        }
        bool have_lfn = lfn_seq == 1 && lfn_checksum(de->name) == lfn_sum;
        if (longname) {
            if (have_lfn) {
                int k = 0;
                for (; k < 259 && lname[k] && lname[k] != 0xFFFF; k++)
                    longname[k] = lname[k] < 256 ? (char)lname[k] : '_';
                longname[k] = 0;
            } else {
                short_to_str(de->name, longname);
                /* NT lower-case flags */
                if (de->ntres & 0x18) {
                    char *dot = strchr(longname, '.');
                    for (char *p = longname; *p; p++) {
                        bool inext = dot && p > dot;
                        if ((!inext && (de->ntres & 0x08)) || (inext && (de->ntres & 0x10)))
                            *p = tolower(*p);
                    }
                }
            }
        }
        if (lfn_start)
            *lfn_start = have_lfn ? lstart : cur;
        return (int)cur;
    }
    return -ERROR_NO_MORE_FILES;
}

static u32 de_cluster(struct volume *v, struct fat_dirent *de)
{
    u32 c = de->cluster_lo;
    if (v->fat_type == 32)
        c |= (u32)de->cluster_hi << 16;
    return c;
}

static void de_set_cluster(struct fat_dirent *de, u32 c)
{
    de->cluster_lo = c & 0xFFFF;
    de->cluster_hi = c >> 16;
}

/* find `name` in directory `first` */
static int dir_find(struct volume *v, u32 first, const char *name, struct fat_dirent *de, struct dirpos *pos,
                    char *longname)
{
    u32 idx = 0;
    char ln[260], sn[14];
    for (;;) {
        u32 ls;
        int r = dir_next(v, first, &idx, de, ln, &ls, false);
        if (r < 0)
            return -ERROR_FILE_NOT_FOUND;
        short_to_str(de->name, sn);
        if (!stricmp(ln, name) || !stricmp(sn, name)) {
            if (pos) {
                pos->dir_cluster = first;
                pos->index = r;
                pos->lfn_first = ls;
            }
            if (longname)
                strcpy(longname, ln);
            return 0;
        }
    }
}

/* walk `path` (volume relative, backslash separated) to the directory that
 * contains the last component; returns that directory's first cluster */
static int resolve_parent(struct volume *v, const char *path, u32 *dirc, const char **last)
{
    u32 c = root_first(v);
    const char *p = path;
    while (*p == '\\')
        p++;
    for (;;) {
        const char *sep = strchr(p, '\\');
        if (!sep) {
            *dirc = c;
            *last = p;
            return 0;
        }
        char comp[260];
        u32 n = sep - p;
        if (n == 0 || n >= sizeof comp)
            return -ERROR_PATH_NOT_FOUND;
        memcpy(comp, p, n);
        comp[n] = 0;
        struct fat_dirent de;
        if (dir_find(v, c, comp, &de, NULL, NULL) < 0 || !(de.attr & FA_DIR))
            return -ERROR_PATH_NOT_FOUND;
        c = de_cluster(v, &de);
        if (c == 0)
            c = root_first(v);
        p = sep + 1;
    }
}

int fat_lookup(struct volume *v, const char *path, struct fat_dirent *de, struct dirpos *pos, char *longname)
{
    const char *p = path;
    while (*p == '\\')
        p++;
    if (!*p) {
        /* the root directory itself */
        memset(de, 0, sizeof *de);
        memcpy(de->name, "\\          ", 11);
        de->attr = FA_DIR;
        de_set_cluster(de, root_first(v));
        if (pos) {
            pos->dir_cluster = 0xFFFFFFFF;
            pos->index = 0;
        }
        if (longname)
            strcpy(longname, "\\");
        return 0;
    }
    u32 dirc;
    const char *last;
    int r = resolve_parent(v, path, &dirc, &last);
    if (r < 0)
        return r;
    return dir_find(v, dirc, last, de, pos, longname);
}

/* ------------------------------------------------------------------ names */
static bool valid_long_char(char c)
{
    return c >= 32 && !strchr("\"*/:<>?\\|", c);
}

static bool short_char(char c)
{
    return isalnum(c) || strchr("$%'-_@~`!(){}^#&", c) || (u8)c >= 128;
}

/* is `name` exactly representable as an upper-case 8.3 name? */
static bool fits_83(const char *name, u8 *out)
{
    memset(out, ' ', 11);
    const char *dot = strrchr(name, '.');
    int bl = dot ? (int)(dot - name) : (int)strlen(name);
    int el = dot ? (int)strlen(dot + 1) : 0;
    if (bl < 1 || bl > 8 || el > 3 || (dot && el == 0))
        return false;
    if (!strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (int i = 0; i < bl; i++) {
        if (!short_char(name[i]) || islower(name[i]))
            return false;
        out[i] = name[i];
    }
    for (int i = 0; i < el; i++) {
        if (!short_char(dot[1 + i]) || islower(dot[1 + i]))
            return false;
        out[8 + i] = dot[1 + i];
    }
    if (out[0] == 0xE5)
        out[0] = 0x05;
    return true;
}

static bool short_exists(struct volume *v, u32 dirc, const u8 *sn)
{
    u32 idx = 0;
    struct fat_dirent de;
    for (;;) {
        if (dir_next(v, dirc, &idx, &de, NULL, NULL, true) < 0)
            return false;
        if (!memcmp(de.name, sn, 11))
            return true;
    }
}

static void make_basis(const char *name, u8 *sn)
{
    memset(sn, ' ', 11);
    const char *dot = strrchr(name, '.');
    if (dot == name)
        dot = NULL;
    int k = 0;
    for (const char *p = name; *p && p != dot && k < 8; p++) {
        char c = toupper(*p);
        if (c == ' ' || c == '.')
            continue;
        sn[k++] = short_char(c) ? c : '_';
    }
    if (k == 0)
        sn[k++] = '_';
    if (dot) {
        k = 0;
        for (const char *p = dot + 1; *p && k < 3; p++) {
            char c = toupper(*p);
            if (c == ' ' || c == '.')
                continue;
            sn[8 + k++] = short_char(c) ? c : '_';
        }
    }
}

static int gen_short(struct volume *v, u32 dirc, const char *name, u8 *sn, bool *need_lfn)
{
    if (fits_83(name, sn)) {
        *need_lfn = false;
        return short_exists(v, dirc, sn) ? -ERROR_FILE_EXISTS : 0;
    }
    *need_lfn = true;
    /* an 8.3 name in lower or mixed case: its own letters, upper-cased, are
     * the short name (TOWN.ZZT for town.zzt, as Windows 95 makes it), so DOS
     * programs see the name they expect; the long entry keeps the case */
    char up[16];
    u32 nl = strlen(name);
    if (nl < sizeof up) {
        for (u32 i = 0; i <= nl; i++)
            up[i] = toupper(name[i]);
        if (fits_83(up, sn) && !short_exists(v, dirc, sn))
            return 0;
    }
    u8 basis[11];
    make_basis(name, basis);
    for (u32 n = 1; n < 1000000; n++) {
        char tail[10];
        int tl = snprintf(tail, sizeof tail, "~%u", n);
        int bl = 0;
        while (bl < 8 && basis[bl] != ' ')
            bl++;
        if (bl > 8 - tl)
            bl = 8 - tl;
        memcpy(sn, basis, 11);
        memset(sn, ' ', 8);
        memcpy(sn, basis, bl);
        memcpy(sn + bl, tail, tl);
        if (!short_exists(v, dirc, sn))
            return 0;
    }
    return -ERROR_FILE_EXISTS;
}

/* find `count` consecutive free slots in a directory, extending it if needed */
static int find_free_slots(struct volume *v, u32 dirc, u32 count, u32 *start)
{
    u32 run = 0, run_start = 0;
    for (u32 idx = 0; idx < 65536; idx++) {
        struct fat_dirent de;
        int r = dirent_read(v, dirc, idx, &de);
        if (r < 0) {
            /* past the end of a cluster chain: extend */
            if (dirc == 0)
                return -ERROR_HANDLE_DISK_FULL;
            u32 s, o;
            r = dirent_loc(v, dirc, idx, &s, &o, true);
            if (r < 0)
                return r;
            if (run == 0)
                run_start = idx;
            *start = run_start;
            return 0;   /* the new cluster is zeroed: all slots free */
        }
        if (de.name[0] == 0xE5 || de.name[0] == 0) {
            if (run == 0)
                run_start = idx;
            if (++run >= count) {
                *start = run_start;
                return 0;
            }
            if (de.name[0] == 0) {
                /* everything after the end marker is free too */
                *start = run_start;
                u32 needed_end = run_start + count - 1, s, o;
                if (dirc == 0 && needed_end >= v->root_entries)
                    return -ERROR_HANDLE_DISK_FULL;
                if (dirc)
                    if ((r = dirent_loc(v, dirc, needed_end, &s, &o, true)) < 0)
                        return r;
                return 0;
            }
        } else {
            run = 0;
        }
    }
    return -ERROR_HANDLE_DISK_FULL;
}

static int create_entry(struct volume *v, u32 dirc, const char *name, u8 attr, u32 cluster, u32 size,
                        struct dirpos *pos, struct fat_dirent *out)
{
    int nl = strlen(name);
    if (nl == 0 || nl > 255)
        return -ERROR_INVALID_NAME;
    for (int i = 0; i < nl; i++)
        if (!valid_long_char(name[i]))
            return -ERROR_INVALID_NAME;
    u8 sn[11];
    bool need_lfn;
    int r = gen_short(v, dirc, name, sn, &need_lfn);
    if (r < 0)
        return r;
    u32 nlfn = need_lfn ? (nl + 12) / 13 : 0;
    u32 start;
    r = find_free_slots(v, dirc, nlfn + 1, &start);
    if (r < 0)
        return r;
    u8 sum = lfn_checksum(sn);
    for (u32 i = 0; i < nlfn; i++) {
        u32 seq = nlfn - i;
        u8 e[32];
        memset(e, 0, 32);
        e[0] = seq | (i == 0 ? 0x40 : 0);
        e[11] = ATTR_LFN;
        e[13] = sum;
        static const int offs[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (int k = 0; k < 13; k++) {
            int ci = (seq - 1) * 13 + k;
            u16 ch = ci < nl ? (u8)name[ci] : (ci == nl ? 0 : 0xFFFF);
            e[offs[k]] = ch & 0xFF;
            e[offs[k] + 1] = ch >> 8;
        }
        if ((r = dirent_write(v, dirc, start + i, e)) < 0)
            return r;
    }
    struct fat_dirent de;
    memset(&de, 0, sizeof de);
    memcpy(de.name, sn, 11);
    de.attr = attr;
    dos_now(&de.cdate, &de.ctime);
    de.wdate = de.adate = de.cdate;
    de.wtime = de.ctime;
    de_set_cluster(&de, cluster);
    de.size = size;
    if ((r = dirent_write(v, dirc, start + nlfn, &de)) < 0)
        return r;
    if (pos) {
        pos->dir_cluster = dirc;
        pos->index = start + nlfn;
        pos->lfn_first = start;
    }
    if (out)
        *out = de;
    return 0;
}

static int delete_entry(struct volume *v, struct dirpos *pos)
{
    for (u32 i = pos->lfn_first; i <= pos->index; i++) {
        struct fat_dirent de;
        if (dirent_read(v, pos->dir_cluster, i, &de) < 0)
            break;
        de.name[0] = 0xE5;
        dirent_write(v, pos->dir_cluster, i, &de);
    }
    return 0;
}

/* ------------------------------------------------------------------ files */
static void update_dirent(struct file *f)
{
    struct volume *v = f->vol;
    struct fat_dirent de;
    if (f->dirent_cluster == 0xFFFFFFFF)
        return;
    if (dirent_read(v, f->dirent_cluster, f->dirent_index, &de) < 0)
        return;
    de.size = f->is_dir ? 0 : f->size;
    de_set_cluster(&de, f->first_cluster);
    de.attr = f->attr;
    de.wdate = f->wdate;
    de.wtime = f->wtime;
    de.adate = f->wdate;
    dirent_write(v, f->dirent_cluster, f->dirent_index, &de);
    f->dirty = false;
}

int fat_flush_file(struct file *f)
{
    if (f->dirty && f->vol->removable) {
        /* never write a file's directory entry onto a different disk */
        if (fat_media_check(f->vol) < 0 || f->disk_id != f->vol->disk_id) {
            f->dirty = false;
            return -34;     /* ERROR_WRONG_DISK */
        }
    }
    fat_flush_meta(f->vol);         /* the FAT before the directory entry that points into it */
    if (f->dirty) {
        kmutex_lock(&f->vol->lock);
        update_dirent(f);
        kmutex_unlock(&f->vol->lock);
    }
    return 0;
}

int fat_open(struct volume *v, const char *path, int flags, struct file *f)
{
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    struct dirpos pos;
    char ln[260];
    int r = fat_lookup(v, path, &de, &pos, ln);
    if (r == -ERROR_FILE_NOT_FOUND && (flags & O_CREATE)) {
        u32 dirc;
        const char *last;
        r = resolve_parent(v, path, &dirc, &last);
        if (r == 0) {
            if (v->readonly)
                r = -ERROR_WRITE_PROTECT;
            else
                r = create_entry(v, dirc, last, FA_ARCHIVE, 0, 0, &pos, &de);
        }
    } else if (r == 0 && (flags & O_EXCL) && (flags & O_CREATE)) {
        r = -ERROR_FILE_EXISTS;
    }
    if (r < 0) {
        kmutex_unlock(&v->lock);
        return r;
    }
    bool isdir = (de.attr & FA_DIR) != 0;
    if (isdir && (flags & (O_WRITE | O_TRUNC))) {
        kmutex_unlock(&v->lock);
        return -ERROR_ACCESS_DENIED;
    }
    if ((de.attr & FA_READONLY) && (flags & (O_WRITE | O_TRUNC)) && !isdir) {
        kmutex_unlock(&v->lock);
        return -ERROR_ACCESS_DENIED;
    }
    if ((flags & O_WRITE) && v->readonly) {
        kmutex_unlock(&v->lock);
        return -ERROR_WRITE_PROTECT;
    }
    f->vol = v;
    f->first_cluster = de_cluster(v, &de);
    if (isdir && f->first_cluster == 0)
        f->first_cluster = root_first(v);
    f->size = isdir ? 0 : de.size;
    f->pos = 0;
    f->flags = flags;
    f->attr = de.attr;
    f->is_dir = isdir;
    f->dirent_cluster = pos.dir_cluster;
    f->dirent_index = pos.index;
    f->cache_cluster = 0;
    f->cache_index = 0;
    f->wdate = de.wdate;
    f->wtime = de.wtime;
    f->cdate = de.cdate;
    f->ctime = de.ctime;
    f->dirty = false;
    kmutex_unlock(&v->lock);
    if ((flags & O_TRUNC) && f->size)
        fat_truncate(f, 0);
    if (flags & O_APPEND)
        f->pos = f->size;
    return 0;
}

/* cluster number holding cluster-index `ci` of the file; extend if asked */
static u32 file_cluster(struct file *f, u32 ci, bool extend)
{
    struct volume *v = f->vol;
    if (!f->first_cluster) {
        if (!extend)
            return 0;
        u32 c = alloc_cluster(v, 0);
        if (!c)
            return 0;
        f->first_cluster = c;
        f->dirty = true;
    }
    u32 c, i;
    if (f->cache_cluster && f->cache_index <= ci) {
        c = f->cache_cluster;
        i = f->cache_index;
    } else {
        c = f->first_cluster;
        i = 0;
    }
    while (i < ci) {
        u32 n = fat_get(v, c);
        if (is_eoc(v, n) || !valid_cluster(v, n)) {
            if (!extend)
                return 0;
            n = alloc_cluster(v, c);
            if (!n)
                return 0;
        }
        c = n;
        i++;
    }
    f->cache_cluster = c;
    f->cache_index = ci;
    return c;
}

int fat_read(struct file *f, void *buf, u32 n)
{
    struct volume *v = f->vol;
    if (f->is_dir)
        return -ERROR_ACCESS_DENIED;
    if (f->pos >= f->size)
        return 0;
    if (n > f->size - f->pos)
        n = f->size - f->pos;
    kmutex_lock(&v->lock);
    u8 *p = buf;
    u32 done = 0;
    int err = 0;
    while (done < n) {
        u32 ci = f->pos / v->cluster_bytes, off = f->pos % v->cluster_bytes;
        u32 c = file_cluster(f, ci, false);
        if (!c) {
            err = -ERROR_READ_FAULT;
            break;
        }
        /* coalesce physically contiguous clusters into one request */
        u32 chunk = MIN(n - done, v->cluster_bytes - off);
        u32 c2 = c, ci2 = ci;
        while (done + chunk < n && chunk % 512 == 0 && off == 0) {
            u32 nx = fat_get(v, c2);
            if (nx != c2 + 1 || chunk >= 64 * 1024)
                break;
            c2 = nx;
            ci2++;
            chunk += MIN(n - done - chunk, v->cluster_bytes);
        }
        int r = vread(v, clus_sector(v, c), off, p, chunk);
        if (r < 0) {
            err = r;
            break;
        }
        if (ci2 != ci) {
            f->cache_cluster = c2;
            f->cache_index = ci2;
        }
        p += chunk;
        done += chunk;
        f->pos += chunk;
    }
    kmutex_unlock(&v->lock);
    return done ? (int)done : err;
}

int fat_write(struct file *f, const void *buf, u32 n)
{
    struct volume *v = f->vol;
    if (f->is_dir)
        return -ERROR_ACCESS_DENIED;
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    kmutex_lock(&v->lock);
    if (f->flags & O_APPEND)
        f->pos = f->size;
    /* writing past EOF: zero-fill the gap */
    if (f->pos > f->size) {
        u32 gap_start = f->size;
        u32 target = f->pos;
        f->pos = gap_start;
        u8 z[512];
        memset(z, 0, sizeof z);
        kmutex_unlock(&v->lock);
        while (f->pos < target) {
            u32 k = MIN(target - f->pos, 512u);
            if (fat_write(f, z, k) <= 0)
                return -ERROR_DISK_FULL;
        }
        kmutex_lock(&v->lock);
    }
    const u8 *p = buf;
    u32 done = 0;
    int err = 0;
    while (done < n) {
        u32 ci = f->pos / v->cluster_bytes, off = f->pos % v->cluster_bytes;
        u32 c = file_cluster(f, ci, true);
        if (!c) {
            err = -ERROR_DISK_FULL;
            break;
        }
        u32 chunk = MIN(n - done, v->cluster_bytes - off);
        int r = vwrite(v, clus_sector(v, c), off, p, chunk, false);
        if (r < 0) {
            err = r;
            break;
        }
        p += chunk;
        done += chunk;
        f->pos += chunk;
        if (f->pos > f->size)
            f->size = f->pos;
    }
    dos_now(&f->wdate, &f->wtime);
    f->attr |= FA_ARCHIVE;
    f->dirty = true;
    kmutex_unlock(&v->lock);
    return done ? (int)done : err;
}

int fat_truncate(struct file *f, u32 size)
{
    struct volume *v = f->vol;
    if (size > f->size) {
        u32 save = f->pos;
        f->pos = size;
        u8 dummy;
        (void)dummy;
        /* extend by writing zeros through the gap logic */
        f->pos = size;
        int r = fat_write(f, "", 0);
        f->pos = save;
        (void)r;
        /* fat_write with n=0 fills the gap up to pos */
        return f->size >= size ? 0 : -ERROR_DISK_FULL;
    }
    kmutex_lock(&v->lock);
    if (size == 0) {
        if (f->first_cluster)
            free_chain(v, f->first_cluster);
        f->first_cluster = 0;
    } else {
        u32 keep = (size + v->cluster_bytes - 1) / v->cluster_bytes;
        u32 last = file_cluster(f, keep - 1, false);
        if (last) {
            u32 next = fat_get(v, last);
            if (!is_eoc(v, next) && valid_cluster(v, next)) {
                fat_set(v, last, v->eoc);
                free_chain(v, next);
            }
        }
    }
    f->size = size;
    f->cache_cluster = 0;
    f->cache_index = 0;
    if (f->pos > size)
        f->pos = size;
    dos_now(&f->wdate, &f->wtime);
    f->dirty = true;
    update_dirent(f);
    kmutex_unlock(&v->lock);
    write_fsinfo(v);
    return 0;
}

/* ------------------------------------------------------------------ namespace ops */
int fat_unlink(struct volume *v, const char *path)
{
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    struct dirpos pos;
    int r = fat_lookup(v, path, &de, &pos, NULL);
    if (r == 0 && (de.attr & FA_DIR))
        r = -ERROR_ACCESS_DENIED;
    if (r == 0 && (de.attr & FA_READONLY))
        r = -ERROR_ACCESS_DENIED;
    if (r == 0) {
        delete_entry(v, &pos);
        u32 c = de_cluster(v, &de);
        if (c)
            free_chain(v, c);
    }
    kmutex_unlock(&v->lock);
    write_fsinfo(v);
    return r;
}

static bool dir_is_empty(struct volume *v, u32 c)
{
    u32 idx = 0;
    struct fat_dirent de;
    char ln[260];
    for (;;) {
        if (dir_next(v, c, &idx, &de, ln, NULL, false) < 0)
            return true;
        if (!strcmp(ln, ".") || !strcmp(ln, ".."))
            continue;
        return false;
    }
}

int fat_rmdir(struct volume *v, const char *path)
{
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    struct dirpos pos;
    int r = fat_lookup(v, path, &de, &pos, NULL);
    if (r == 0 && !(de.attr & FA_DIR))
        r = -ERROR_DIRECTORY;
    if (r == 0 && pos.dir_cluster == 0xFFFFFFFF)
        r = -ERROR_ACCESS_DENIED;
    u32 c = r == 0 ? de_cluster(v, &de) : 0;
    if (r == 0 && !dir_is_empty(v, c))
        r = -ERROR_DIR_NOT_EMPTY;
    if (r == 0) {
        delete_entry(v, &pos);
        if (c)
            free_chain(v, c);
    }
    kmutex_unlock(&v->lock);
    return r;
}

int fat_mkdir(struct volume *v, const char *path)
{
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    int r = fat_lookup(v, path, &de, NULL, NULL);
    if (r == 0) {
        kmutex_unlock(&v->lock);
        return -ERROR_ALREADY_EXISTS;
    }
    u32 dirc;
    const char *last;
    r = resolve_parent(v, path, &dirc, &last);
    if (r < 0) {
        kmutex_unlock(&v->lock);
        return r;
    }
    u32 c = alloc_cluster(v, 0);
    if (!c) {
        kmutex_unlock(&v->lock);
        return -ERROR_DISK_FULL;
    }
    zero_cluster(v, c);
    struct fat_dirent dot;
    memset(&dot, 0, sizeof dot);
    memcpy(dot.name, ".          ", 11);
    dot.attr = FA_DIR;
    dos_now(&dot.cdate, &dot.ctime);
    dot.wdate = dot.adate = dot.cdate;
    dot.wtime = dot.ctime;
    de_set_cluster(&dot, c);
    dirent_write(v, c, 0, &dot);
    memcpy(dot.name, "..         ", 11);
    de_set_cluster(&dot, dirc == root_first(v) ? 0 : dirc);
    dirent_write(v, c, 1, &dot);
    r = create_entry(v, dirc, last, FA_DIR, c, 0, NULL, NULL);
    if (r < 0)
        free_chain(v, c);
    kmutex_unlock(&v->lock);
    return r;
}

int fat_rename(struct volume *v, const char *from, const char *to)
{
    if (v->readonly)
        return -ERROR_WRITE_PROTECT;
    kmutex_lock(&v->lock);
    struct fat_dirent de, tde;
    struct dirpos pos;
    int r = fat_lookup(v, from, &de, &pos, NULL);
    if (r < 0) {
        kmutex_unlock(&v->lock);
        return r;
    }
    struct dirpos tpos;
    if (fat_lookup(v, to, &tde, &tpos, NULL) == 0) {
        /* renaming to itself with different case is allowed */
        if (!(tpos.dir_cluster == pos.dir_cluster && tpos.index == pos.index)) {
            kmutex_unlock(&v->lock);
            return -ERROR_ALREADY_EXISTS;
        }
    }
    u32 dirc;
    const char *last;
    r = resolve_parent(v, to, &dirc, &last);
    if (r < 0) {
        kmutex_unlock(&v->lock);
        return r;
    }
    u32 c = de_cluster(v, &de);
    /* refuse moving a directory into itself */
    if ((de.attr & FA_DIR) && c) {
        u32 walk = dirc;
        for (int guard = 0; guard < 64 && walk && walk != root_first(v); guard++) {
            if (walk == c) {
                kmutex_unlock(&v->lock);
                return -ERROR_ACCESS_DENIED;
            }
            struct fat_dirent dd;
            if (dirent_read(v, walk, 1, &dd) < 0)
                break;
            walk = de_cluster(v, &dd);
        }
    }
    delete_entry(v, &pos);
    struct fat_dirent nde;
    struct dirpos npos;
    r = create_entry(v, dirc, last, de.attr, c, de.size, &npos, &nde);
    if (r == 0) {
        /* a rename or move keeps the file's times, as on Windows */
        nde.ctime_ms = de.ctime_ms;
        nde.ctime = de.ctime;
        nde.cdate = de.cdate;
        nde.adate = de.adate;
        nde.wtime = de.wtime;
        nde.wdate = de.wdate;
        nde.ntres = de.ntres;
        dirent_write(v, npos.dir_cluster, npos.index, &nde);
    }
    if (r < 0) {
        /* put the old entry back */
        u32 dc2;
        const char *l2;
        if (resolve_parent(v, from, &dc2, &l2) == 0)
            create_entry(v, dc2, l2, de.attr, c, de.size, NULL, NULL);
        kmutex_unlock(&v->lock);
        return r;
    }
    if ((de.attr & FA_DIR) && c && dirc != pos.dir_cluster) {
        struct fat_dirent dd;
        if (dirent_read(v, c, 1, &dd) == 0 && dd.name[0] == '.' && dd.name[1] == '.') {
            de_set_cluster(&dd, dirc == root_first(v) ? 0 : dirc);
            dirent_write(v, c, 1, &dd);
        }
    }
    kmutex_unlock(&v->lock);
    return 0;
}

int fat_setattr(struct volume *v, const char *path, u8 attr)
{
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    struct dirpos pos;
    int r = fat_lookup(v, path, &de, &pos, NULL);
    if (r == 0 && pos.dir_cluster != 0xFFFFFFFF) {
        de.attr = (de.attr & (FA_DIR | FA_VOLUME)) | (attr & (FA_READONLY | FA_HIDDEN | FA_SYSTEM | FA_ARCHIVE));
        r = dirent_write(v, pos.dir_cluster, pos.index, &de);
    }
    kmutex_unlock(&v->lock);
    return r;
}

void fat_stat_from_dirent(struct fat_dirent *de, const char *longname, struct vfs_stat *st)
{
    memset(st, 0, sizeof *st);
    st->size = de->size;
    st->attr = de->attr;
    st->wdate = de->wdate;
    st->wtime = de->wtime;
    st->cdate = de->cdate;
    st->ctime = de->ctime;
    st->adate = de->adate;
    st->ctime_ms = de->ctime_ms;
    st->is_dir = (de->attr & FA_DIR) != 0;
    if (longname)
        strlcpy(st->name, longname, sizeof st->name);
    short_to_str(de->name, st->short_name);
}

int fat_opendir(struct volume *v, const char *dirpath, struct vfs_dir *d)
{
    kmutex_lock(&v->lock);
    struct fat_dirent de;
    int r = fat_lookup(v, dirpath, &de, NULL, NULL);
    if (r == 0 && !(de.attr & FA_DIR))
        r = -ERROR_DIRECTORY;
    if (r == 0) {
        d->vol = v;
        d->cluster = de_cluster(v, &de);
        if (d->cluster == 0)
            d->cluster = root_first(v);
        d->index = 0;
        d->root_fixed = d->cluster == 0;
    }
    kmutex_unlock(&v->lock);
    return r;
}

int fat_readdir(struct volume *v, struct vfs_dir *d, struct vfs_stat *st)
{
    kmutex_lock(&v->lock);
    int r;
    for (;;) {
        struct fat_dirent de;
        char ln[260];
        r = dir_next(v, d->cluster, &d->index, &de, ln, NULL, false);
        if (r < 0)
            break;
        fat_stat_from_dirent(&de, ln, st);
        if (!d->pattern[0] || wildcard_match(d->pattern, st->name) || wildcard_match(d->pattern, st->short_name)) {
            r = 0;
            break;
        }
    }
    kmutex_unlock(&v->lock);
    return r;
}

/* ------------------------------------------------------------------ check / repair */
struct checker {
    struct volume *v;
    u32 *used;              /* bitmap of clusters referenced by the tree */
    int repairs;
    int files, dirs;
    bool repair;
};

static bool bm_test(u32 *bm, u32 c) { return bm[c >> 5] & (1u << (c & 31)); }
static void bm_set(u32 *bm, u32 c) { bm[c >> 5] |= 1u << (c & 31); }

/* follow a chain marking clusters; returns number of clusters, truncating on
 * cross links or invalid entries */
static u32 check_chain(struct checker *k, u32 first, const char *what, u32 *last_out)
{
    struct volume *v = k->v;
    u32 c = first, prev = 0, n = 0;
    while (valid_cluster(v, c)) {
        if (bm_test(k->used, c)) {
            klog(LOG_FAULT, "scandisk %c: %s is cross-linked at cluster %u, truncated", v->letter, what, c);
            k->repairs++;
            if (k->repair) {
                if (prev)
                    fat_set(v, prev, v->eoc);
            }
            break;
        }
        bm_set(k->used, c);
        n++;
        u32 next = fat_get(v, c);
        if (is_eoc(v, next))
            break;
        if (next == 0 || is_bad(v, next) || !valid_cluster(v, next)) {
            klog(LOG_FAULT, "scandisk %c: %s has an invalid FAT entry %x at cluster %u, chain ended", v->letter, what,
                 next, c);
            k->repairs++;
            if (k->repair)
                fat_set(v, c, v->eoc);
            break;
        }
        prev = c;
        c = next;
    }
    if (last_out)
        *last_out = prev;
    return n;
}

static void check_dir(struct checker *k, u32 dirc, int depth, const char *path)
{
    struct volume *v = k->v;
    if (depth > 32)
        return;
    u32 idx = 0;
    for (;;) {
        struct fat_dirent de;
        char ln[260];
        int ei = dir_next(v, dirc, &idx, &de, ln, NULL, false);
        if (ei < 0)
            break;
        if (!strcmp(ln, ".") || !strcmp(ln, ".."))
            continue;
        char full[260];
        snprintf(full, sizeof full, "%s\\%s", path, ln);
        u32 c = de_cluster(v, &de);
        if (c && !valid_cluster(v, c)) {
            klog(LOG_FAULT, "scandisk %c: %s points outside the volume, entry cleared", v->letter, full);
            k->repairs++;
            if (k->repair) {
                de_set_cluster(&de, 0);
                de.size = 0;
                dirent_write(v, dirc, ei, &de);
            }
            continue;
        }
        if (de.attr & FA_DIR) {
            k->dirs++;
            if (!c)
                continue;
            if (bm_test(k->used, c)) {
                klog(LOG_FAULT, "scandisk %c: directory %s is cross-linked, entry removed", v->letter, full);
                k->repairs++;
                if (k->repair) {
                    de.name[0] = 0xE5;
                    dirent_write(v, dirc, ei, &de);
                }
                continue;
            }
            check_chain(k, c, full, NULL);
            check_dir(k, c, depth + 1, full);
            continue;
        }
        k->files++;
        u32 need = (de.size + v->cluster_bytes - 1) / v->cluster_bytes;
        u32 have = c ? check_chain(k, c, full, NULL) : 0;
        if (have < need) {
            u32 nsize = have * v->cluster_bytes;
            klog(LOG_FAULT, "scandisk %c: %s is %u bytes but only %u clusters are allocated; size set to %u",
                 v->letter, full, de.size, have, nsize);
            k->repairs++;
            if (k->repair) {
                de.size = nsize;
                if (!have)
                    de_set_cluster(&de, 0);
                dirent_write(v, dirc, ei, &de);
            }
        } else if (have > need) {
            klog(LOG_FAULT, "scandisk %c: %s has %u extra clusters past its end, freed", v->letter, full,
                 have - need);
            k->repairs++;
            if (k->repair) {
                if (need == 0) {
                    /* unmark and free the whole chain */
                    u32 cc = c;
                    while (valid_cluster(v, cc)) {
                        k->used[cc >> 5] &= ~(1u << (cc & 31));
                        u32 nx = fat_get(v, cc);
                        if (is_eoc(v, nx) || !valid_cluster(v, nx))
                            break;
                        cc = nx;
                    }
                    free_chain(v, c);
                    de_set_cluster(&de, 0);
                    dirent_write(v, dirc, ei, &de);
                } else {
                    u32 cc = c;
                    for (u32 i = 1; i < need; i++)
                        cc = fat_get(v, cc);
                    u32 rest = fat_get(v, cc);
                    fat_set(v, cc, v->eoc);
                    u32 r2 = rest;
                    while (valid_cluster(v, r2)) {
                        k->used[r2 >> 5] &= ~(1u << (r2 & 31));
                        u32 nx = fat_get(v, r2);
                        if (is_eoc(v, nx) || !valid_cluster(v, nx))
                            break;
                        r2 = nx;
                    }
                    free_chain(v, rest);
                }
            }
        }
    }
}

int fat_check(struct volume *v, bool repair)
{
    struct checker k;
    memset(&k, 0, sizeof k);
    k.v = v;
    k.repair = repair && !v->readonly;
    u32 words = (v->total_clusters + 2 + 31) / 32;
    k.used = vmalloc(words * 4);
    if (!k.used)
        return -ERROR_NOT_ENOUGH_MEMORY;
    memset(k.used, 0, words * 4);
    klog(LOG_FAULT, "scandisk %c: checking %s volume (%u clusters)", v->letter, v->fstype, v->total_clusters);
    kmutex_lock(&v->lock);
    if (v->fat_type == 32)
        check_chain(&k, v->root_cluster, "root directory", NULL);
    check_dir(&k, root_first(v), 0, "");
    /* lost chains: allocated in the FAT, referenced by nothing */
    u32 lost = 0, recovered = 0;
    u32 *is_target = vmalloc(words * 4);
    if (is_target) {
        memset(is_target, 0, words * 4);
        for (u32 c = 2; c <= v->total_clusters + 1; c++) {
            if (bm_test(k.used, c))
                continue;
            u32 n = fat_get(v, c);
            if (n && !is_bad(v, n) && valid_cluster(v, n))
                bm_set(is_target, n);
        }
        u32 found_dir = 0;
        for (u32 c = 2; c <= v->total_clusters + 1; c++) {
            if (bm_test(k.used, c))
                continue;
            u32 n = fat_get(v, c);
            if (n == 0 || is_bad(v, n))
                continue;
            lost++;
            if (bm_test(is_target, c))
                continue;       /* not a chain head */
            /* chain head: recover it as a .CHK file */
            u32 len = check_chain(&k, c, "lost chain", NULL);
            k.repairs++;
            if (!k.repair)
                continue;
            if (!found_dir) {
                kmutex_unlock(&v->lock);
                fat_mkdir(v, "\\FOUND.000");
                kmutex_lock(&v->lock);
                struct fat_dirent fd;
                if (fat_lookup(v, "\\FOUND.000", &fd, NULL, NULL) == 0)
                    found_dir = de_cluster(v, &fd);
            }
            if (found_dir) {
                char name[16];
                snprintf(name, sizeof name, "FILE%04u.CHK", recovered);
                if (create_entry(v, found_dir, name, FA_ARCHIVE, c, len * v->cluster_bytes, NULL, NULL) == 0)
                    recovered++;
            }
        }
        vfree(is_target);
    }
    if (lost)
        klog(LOG_FAULT, "scandisk %c: %u lost clusters, %u chains recovered into \\FOUND.000", v->letter, lost,
             recovered);
    /* anything still allocated but unreferenced (cycles etc.) is freed */
    if (k.repair) {
        u32 freed = 0;
        for (u32 c = 2; c <= v->total_clusters + 1; c++) {
            if (bm_test(k.used, c))
                continue;
            u32 n = fat_get(v, c);
            if (n && !is_bad(v, n)) {
                fat_set(v, c, 0);
                freed++;
            }
        }
        if (freed)
            klog(LOG_FAULT, "scandisk %c: freed %u orphaned clusters", v->letter, freed);
    }
    v->free_count = fat_count_free(v);
    v->free_valid = true;
    kmutex_unlock(&v->lock);
    write_fsinfo(v);
    klog(LOG_FAULT, "scandisk %c: %d files, %d folders, %d problems %s, %u KB free", v->letter, k.files, k.dirs,
         k.repairs, k.repair ? "repaired" : "found", v->free_count * (v->cluster_bytes / 1024));
    vfree(k.used);
    return k.repairs;
}

/* ------------------------------------------------------------------ mount */
static void set_clean_bit(struct volume *v, bool clean)
{
    if (v->readonly || v->fat_type == 12)
        return;
    u32 f1 = fat_get(v, 1);
    u32 bit = v->fat_type == 32 ? 0x08000000 : 0x8000;
    u32 nv = clean ? (f1 | bit) : (f1 & ~bit);
    if (v->fat_type == 32) {
        /* fat_get masks the top nibble; write the raw word */
        for (u32 i = 0; i < v->nfats; i++) {
            u32 raw = 0;
            vread(v, v->fat_start + i * v->fat_size, 4, &raw, 4);
            raw = clean ? (raw | bit) : (raw & ~bit);
            vwrite(v, v->fat_start + i * v->fat_size, 4, &raw, 4, true);
        }
    } else if (nv != f1) {
        fat_set(v, 1, nv);
    }
}

/* the boot sector's parameters into v; -ERROR_NOT_SUPPORTED if it is not FAT */
static int load_bpb(struct volume *v, const u8 *bs)
{
    u16 bps = bs[11] | (bs[12] << 8);
    u8 spc = bs[13];
    u16 reserved = bs[14] | (bs[15] << 8);
    u8 nfats = bs[16];
    u16 rootents = bs[17] | (bs[18] << 8);
    u32 total = bs[19] | (bs[20] << 8);
    u32 fatsz = bs[22] | (bs[23] << 8);
    if (!total)
        total = *(u32 *)(bs + 32);
    if (!fatsz)
        fatsz = *(u32 *)(bs + 36);
    if (bps != 512 || !spc || (spc & (spc - 1)) || !nfats || !reserved || !fatsz || bs[510] != 0x55)
        return -ERROR_NOT_SUPPORTED;
    u32 rds = (rootents * 32 + 511) / 512;
    if (total <= reserved + nfats * fatsz + rds)
        return -ERROR_NOT_SUPPORTED;
    v->spc = spc;
    v->cluster_bytes = spc * 512;
    v->reserved = reserved;
    v->nfats = nfats;
    v->fat_size = fatsz;
    v->root_entries = rootents;
    v->root_dir_sectors = rds;
    v->fat_start = reserved;
    v->root_start = reserved + nfats * fatsz;
    v->data_start = v->root_start + v->root_dir_sectors;
    v->total_clusters = (total - v->data_start) / spc;
    if (v->total_clusters < 4085)
        v->fat_type = 12;
    else if (v->total_clusters < 65525)
        v->fat_type = 16;
    else
        v->fat_type = 32;
    v->eoc = v->fat_type == 12 ? 0xFFF : v->fat_type == 16 ? 0xFFFF : 0x0FFFFFFF;
    const u8 *lbl;
    v->root_cluster = 0;
    v->fsinfo_sector = 0;
    if (v->fat_type == 32) {
        v->root_cluster = *(u32 *)(bs + 44);
        v->fsinfo_sector = bs[48] | (bs[49] << 8);
        v->serial = *(u32 *)(bs + 67);
        lbl = bs + 71;
    } else if (bs[38] == 0x29 || bs[38] == 0x28) {
        v->serial = *(u32 *)(bs + 39);
        lbl = bs + 43;
    } else {
        v->serial = 0;      /* DOS 3.x and older: no extended boot record */
        lbl = (const u8 *)"NO NAME    ";
    }
    memcpy(v->label, lbl, 11);
    v->label[11] = 0;
    for (int i = 10; i >= 0 && v->label[i] == ' '; i--)
        v->label[i] = 0;
    if (!strcmp(v->label, "NO NAME"))
        v->label[0] = 0;
    snprintf(v->fstype, sizeof v->fstype, "FAT%d", v->fat_type);
    v->next_free = 2;
    v->free_valid = false;
    return 0;
}

/* label from the root directory overrides the boot sector copy */
static void read_root_label(struct volume *v)
{
    u32 idx = 0;
    struct fat_dirent de;
    for (int i = 0; i < 64; i++) {
        if (dir_next(v, root_first(v), &idx, &de, NULL, NULL, true) < 0)
            break;
        if ((de.attr & FA_VOLUME) && de.attr != ATTR_LFN) {
            memcpy(v->label, de.name, 11);
            v->label[11] = 0;
            for (int k = 10; k >= 0 && v->label[k] == ' '; k--)
                v->label[k] = 0;
            break;
        }
    }
}

/* FAT12 volumes keep their first FAT in memory */
static void load_fat12(struct volume *v)
{
    if (v->fat12) {
        kfree(v->fat12);
        v->fat12 = NULL;
    }
    if (v->fat_type != 12 || v->fat_size > 24)
        return;
    u8 *f = kmalloc(v->fat_size * 512 + 2);
    if (!f)
        return;
    if (vread(v, v->fat_start, 0, f, v->fat_size * 512) < 0) {
        kfree(f);
        return;
    }
    f[v->fat_size * 512] = f[v->fat_size * 512 + 1] = 0;
    v->fat12 = f;
}

int fat_mount(struct blockdev *dev, char letter, struct volume **out)
{
    u8 *bs = kmalloc(512);
    if (!bs)
        return -ERROR_NOT_ENOUGH_MEMORY;
    if (dev->read(dev, 0, 1, bs) < 0) {
        kfree(bs);
        return -ERROR_NOT_READY;
    }
    struct volume *v = kzalloc(sizeof *v);
    if (!v || load_bpb(v, bs) < 0) {
        kfree(v);
        kfree(bs);
        return -ERROR_NOT_SUPPORTED;
    }
    v->letter = letter;
    v->dev = dev;
    list_init(&v->open_files);
    kmutex_init(&v->lock, "fatvol");
    kfree(bs);
    read_root_label(v);
    load_fat12(v);

    /* was it shut down cleanly? */
    u32 f1 = 0;
    if (v->fat_type == 32)
        vread(v, v->fat_start, 4, &f1, 4);
    else if (v->fat_type == 16)
        f1 = fat_get(v, 1);
    bool clean = v->fat_type == 12 || (v->fat_type == 32 ? (f1 & 0x08000000) : (f1 & 0x8000));
    v->was_dirty = !clean;
    if (v->fat_type == 32 && v->fsinfo_sector) {
        u8 s[512];
        if (vread(v, v->fsinfo_sector, 0, s, 512) == 0 && *(u32 *)s == 0x41615252 &&
            *(u32 *)(s + 484) == 0x61417272) {
            u32 fc = *(u32 *)(s + 488), nf = *(u32 *)(s + 492);
            if (fc != 0xFFFFFFFF && fc <= v->total_clusters && clean) {
                v->free_count = fc;
                v->free_valid = true;
            }
            if (nf >= 2 && nf <= v->total_clusters + 1)
                v->next_free = nf;
        }
    }
    klog(LOG_SYS, "%c: %s \"%s\" serial %04X-%04X, %u clusters of %u bytes, %s", letter, v->fstype, v->label,
         v->serial >> 16, v->serial & 0xFFFF, v->total_clusters, v->cluster_bytes,
         clean ? "clean" : "NOT SHUT DOWN CLEANLY");
    if (!clean) {
        klog(LOG_FAULT, "%c: was not shut down properly; running ScanDisk", letter);
        fat_check(v, true);
    }
    if (!v->free_valid) {
        v->free_count = fat_count_free(v);
        v->free_valid = true;
    }
    set_clean_bit(v, false);    /* mounted: dirty until clean shutdown */
    *out = v;
    return 0;
}

/* a floppy drive's letter: nothing is read until the first access */
int fat_mount_removable(struct blockdev *dev, char letter, struct volume **out)
{
    struct volume *v = kzalloc(sizeof *v);
    if (!v)
        return -ERROR_NOT_ENOUGH_MEMORY;
    v->letter = letter;
    v->dev = dev;
    v->removable = true;
    v->fat_type = 12;
    strcpy(v->fstype, "FAT12");
    list_init(&v->open_files);
    kmutex_init(&v->lock, "fatvol");
    *out = v;
    return 0;
}

/* Look at the drive behind a removable volume and mount whatever disk is in it. Every disk
 * has an identity (disk_id: its serial number, or a CRC of its boot sector and first root
 * directory sector for disks without one); a handle works only while the disk it was
 * opened on is in the drive and fails with ERROR_WRONG_DISK otherwise, rather than read
 * the other disk's clusters - and works again when that disk comes back, as in DOS. */
int fat_media_check(struct volume *v)
{
    if (!v->removable || !v->dev->media)
        return 0;
    kmutex_lock(&v->lock);
    u32 gen = 0;
    int p = v->dev->media(v->dev, &gen);
    if (p <= 0) {
        if (v->mounted)
            klog(LOG_SYS, "%c: disk removed", v->letter);
        v->mounted = false;
        kmutex_unlock(&v->lock);
        return p < 0 ? p : -ERROR_NOT_READY;
    }
    if (v->mounted && gen == v->media_gen) {
        kmutex_unlock(&v->lock);
        return 0;
    }
    if (v->fat12_dirty)
        klog(LOG_FAULT, "%c: the disk was changed before its FAT was written", v->letter);
    v->fat12_dirty = 0;
    v->mounted = false;
    u8 *bs = kmalloc(1024);
    if (!bs) {
        kmutex_unlock(&v->lock);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    int r = v->dev->read(v->dev, 0, 1, bs);
    if (r == 0)
        r = load_bpb(v, bs) < 0 ? -ERROR_UNRECOGNIZED_MEDIA : 0;
    if (r == 0 && v->fat_type == 32)
        r = -ERROR_UNRECOGNIZED_MEDIA;
    if (r == 0)
        r = v->dev->read(v->dev, v->root_start, 1, bs + 512);
    if (r < 0) {
        kfree(bs);
        kmutex_unlock(&v->lock);
        if (r == -27 || r == -ERROR_CRC)      /* ERROR_SECTOR_NOT_FOUND */
            r = -ERROR_UNRECOGNIZED_MEDIA;
        return r;
    }
    u32 id = v->serial ? v->serial : crc32(0, bs, 1024);
    kfree(bs);
    v->readonly = false;
    read_root_label(v);
    load_fat12(v);
    v->free_count = fat_count_free(v);
    v->free_valid = true;
    if (id != v->disk_id || !v->disk_gen) {
        v->disk_id = id;
        v->disk_gen++;
    }
    v->media_gen = gen;
    v->mounted = true;
    klog(LOG_SYS, "%c: %s \"%s\" serial %04X-%04X, %u clusters of %u bytes, %u KB free", v->letter, v->fstype,
         v->label, v->serial >> 16, v->serial & 0xFFFF, v->total_clusters, v->cluster_bytes,
         v->free_count * v->cluster_bytes / 1024);
    kmutex_unlock(&v->lock);
    return 0;
}

void fat_sync(struct volume *v)
{
    write_fsinfo(v);
}

void fat_unmount(struct volume *v, bool clean)
{
    write_fsinfo(v);
    if (clean)
        set_clean_bit(v, true);
    bcache_flush(v->dev);
}
