/* Drive letters, path normalisation, open files and the public VFS API. */
#include "kernel.h"
#include "fat.h"
#include "fs.h"
#include "drivers/cd_int.h"

static inline bool is_cd(struct volume *v) { return v && v->cd; }

static struct volume *drives[26];
static bool ready;
static struct list open_files = LIST_INIT(open_files);
static struct kmutex_simple files_lock;
int ata_flush_cache(void);
void bcache_panic_flush(void);

int islower(int c) { return c >= 'a' && c <= 'z'; }

int vfs_ready(void) { return ready; }

void dos_now(u16 *date, u16 *time)
{
    struct datetime dt;
    rtc_now(&dt);
    if (dt.year < 1980)
        dt.year = 1980;
    if (date)
        *date = ((dt.year - 1980) << 9) | (dt.month << 5) | dt.day;
    if (time)
        *time = (dt.hour << 11) | (dt.minute << 5) | (dt.second / 2);
}

bool wildcard_match(const char *pat, const char *name)
{
    /* DOS semantics: "*.*" and "*" match everything, "*." matches names
     * without an extension */
    if (!strcmp(pat, "*.*") || !strcmp(pat, "*"))
        return true;
    const char *p = pat, *n = name, *star = NULL, *mark = NULL;
    while (*n) {
        if (*p == '?' || toupper(*p) == toupper(*n)) {
            p++;
            n++;
        } else if (*p == '*') {
            star = p++;
            mark = n;
        } else if (star) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (*p == '*' || *p == '?' || (*p == '.' && (p[1] == 0 || p[1] == '*')))
        p++;
    return *p == 0;
}

/* canonical form: "C:\DIR\FILE", root is "C:\" */
int vfs_normalize(const char *in, const char *cwd, char *out)
{
    char buf[MAX_PATH * 2];
    char drive = 0;
    const char *p = in;
    while (*p == ' ')
        p++;
    if (!*p)
        return -ERROR_INVALID_NAME;
    /* \\?\ and \\.\ prefixes */
    if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/') && (p[2] == '?' || p[2] == '.') &&
        (p[3] == '\\' || p[3] == '/'))
        p += 4;
    if (isalpha(p[0]) && p[1] == ':') {
        drive = toupper(p[0]);
        p += 2;
        if (*p == '\\' || *p == '/') {
            snprintf(buf, sizeof buf, "%c:%s", drive, p);
        } else if (cwd && toupper(cwd[0]) == drive) {
            snprintf(buf, sizeof buf, "%s\\%s", cwd, p);
        } else {
            snprintf(buf, sizeof buf, "%c:\\%s", drive, p);
        }
    } else if (*p == '\\' || *p == '/') {
        drive = cwd && cwd[0] ? toupper(cwd[0]) : 'C';
        snprintf(buf, sizeof buf, "%c:%s", drive, p);
    } else {
        if (!cwd || !cwd[0])
            cwd = "C:\\";
        drive = toupper(cwd[0]);
        snprintf(buf, sizeof buf, "%s\\%s", cwd, p);
    }
    /* now split and fold . and .. */
    char *comps[128];
    int nc = 0;
    char *s = buf + 2;
    for (char *q = s; *q; q++)
        if (*q == '/')
            *q = '\\';
    char *tok = s;
    while (*tok) {
        while (*tok == '\\')
            tok++;
        if (!*tok)
            break;
        char *end = strchr(tok, '\\');
        if (end)
            *end = 0;
        /* strip trailing spaces and dots (Win32 does), but keep . and .. */
        int l = strlen(tok);
        bool all_dots = true;
        for (int i = 0; i < l; i++)
            if (tok[i] != '.')
                all_dots = false;
        if (all_dots) {
            if (l == 1) {
                /* current directory: nothing */
            } else {
                /* ".." up one, "..." up two, and so on */
                for (int k = 1; k < l && nc > 0; k++)
                    nc--;
            }
        } else {
            while (l > 0 && (tok[l - 1] == ' ' || tok[l - 1] == '.'))
                tok[--l] = 0;
            for (int i = 0; i < l; i++)
                if (strchr("<>\"|", tok[i]) || (u8)tok[i] < 32)
                    return -ERROR_INVALID_NAME;
            if (l > 255)
                return -ERROR_FILENAME_EXCED_RANGE;
            if (nc >= 128)
                return -ERROR_BAD_PATHNAME;
            comps[nc++] = tok;
        }
        if (!end)
            break;
        tok = end + 1;
    }
    int k = 0;
    out[k++] = drive;
    out[k++] = ':';
    if (nc == 0)
        out[k++] = '\\';
    for (int i = 0; i < nc; i++) {
        int l = strlen(comps[i]);
        if (k + 1 + l >= MAX_PATH)
            return -ERROR_FILENAME_EXCED_RANGE;
        out[k++] = '\\';
        memcpy(out + k, comps[i], l);
        k += l;
    }
    out[k] = 0;
    return 0;
}

/* a floppy letter: write what the call changed in the FAT */
static int vol_done(struct volume *v, int r)
{
    if (v && v->removable)
        fat_flush_meta(v);
    return r;
}

/* a floppy letter: look at the drive and mount the disk in it */
static int vol_ready(struct volume *v) { return v->removable ? fat_media_check(v) : 0; }

/* a handle on a floppy works only on the disk it was opened on */
static int file_ready(struct file *f)
{
    if (!f->vol || !f->vol->removable)
        return 0;
    int r = fat_media_check(f->vol);
    if (r < 0)
        return r;
    return f->disk_id == f->vol->disk_id ? 0 : -34 /* ERROR_WRONG_DISK */;
}

static struct volume *vol_for(const char *norm, const char **rest)
{
    int d = toupper(norm[0]) - 'A';
    if (d < 0 || d >= 26 || !drives[d])
        return NULL;
    *rest = norm + 2;
    return drives[d];
}

static bool is_device_name(const char *norm, int *dev)
{
    const char *base = strrchr(norm, '\\');
    base = base ? base + 1 : norm;
    char name[16];
    int i = 0;
    for (; base[i] && base[i] != '.' && i < 15; i++)
        name[i] = toupper(base[i]);
    name[i] = 0;
    if (!strcmp(name, "NUL")) { *dev = 1; return true; }
    if (!strcmp(name, "CON")) { *dev = 2; return true; }
    if (!strcmp(name, "PRN") || !strcmp(name, "LPT1") || !strcmp(name, "AUX") || !strcmp(name, "COM1")) {
        *dev = 1;
        return true;
    }
    return false;
}

int vfs_open(const char *path, int flags, struct file **out)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(path, NULL, norm);
    if (r < 0)
        return r;
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return -ERROR_NOT_ENOUGH_MEMORY;
    f->refs = 1;
    strlcpy(f->path, norm, sizeof f->path);
    int dev;
    if (is_device_name(norm, &dev)) {
        f->dev = dev;
        f->flags = flags;
        *out = f;
        return 0;
    }
    const char *rest;
    struct volume *v = vol_for(norm, &rest);
    if (!v) {
        kfree(f);
        return -ERROR_INVALID_DRIVE;
    }
    /* \\.\X: device paths are volumes, not files: not supported */
    if ((path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/') && path[2] == '.' &&
        (path[3] == '\\' || path[3] == '/')) {
        kfree(f);
        return -ERROR_ACCESS_DENIED;
    }
    if ((r = vol_ready(v)) < 0) {
        kfree(f);
        return r;
    }
    r = is_cd(v) ? cdfs_open(v, rest, flags, f) : vol_done(v, fat_open(v, rest, flags, f));
    if (r < 0) {
        kfree(f);
        return r;
    }
    f->disk_id = v->disk_id;
    kmutex_lock(&files_lock);
    list_add_tail(&open_files, &f->open_link);
    kmutex_unlock(&files_lock);
    *out = f;
    return 0;
}

/* other handles on the same file see size changes */
static void propagate_size(struct file *f)
{
    struct list *it;
    list_for_each(it, &open_files) {
        struct file *o = container_of(it, struct file, open_link);
        if (o != f && o->vol == f->vol && o->dirent_cluster == f->dirent_cluster &&
            o->dirent_index == f->dirent_index) {
            o->size = f->size;
            o->first_cluster = f->first_cluster;
            o->cache_cluster = 0;
        }
    }
}

int vfs_read(struct file *f, void *buf, u32 n)
{
    if (f->dev == 1)
        return 0;
    if (f->dev)
        return 0;
    if (!(f->flags & O_READ))
        return -ERROR_ACCESS_DENIED;
    if (is_cd(f->vol))
        return cdfs_read(f, buf, n);
    int r = file_ready(f);
    if (r < 0)
        return r;
    return fat_read(f, buf, n);
}

int vfs_write(struct file *f, const void *buf, u32 n)
{
    if (f->dev)
        return n;
    if (!(f->flags & O_WRITE) || is_cd(f->vol))
        return -ERROR_ACCESS_DENIED;
    int r = file_ready(f);
    if (r < 0)
        return r;
    u32 old = f->size, oldc = f->first_cluster;
    r = vol_done(f->vol, fat_write(f, buf, n));
    if (f->size != old || f->first_cluster != oldc) {
        kmutex_lock(&files_lock);
        propagate_size(f);
        kmutex_unlock(&files_lock);
    }
    return r;
}

s64 vfs_seek(struct file *f, s64 off, int whence)
{
    s64 base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (s64)f->pos : (s64)f->size;
    s64 np = base + off;
    if (np < 0)
        return -ERROR_SEEK;
    if (np > 0xFFFFFFFFLL)
        return -ERROR_SEEK;
    f->pos = (u32)np;
    return np;
}

int vfs_truncate(struct file *f, u32 size)
{
    if (f->dev)
        return 0;
    if (!(f->flags & O_WRITE) || is_cd(f->vol))
        return -ERROR_ACCESS_DENIED;
    int r = file_ready(f);
    if (r < 0)
        return r;
    r = vol_done(f->vol, fat_truncate(f, size));
    kmutex_lock(&files_lock);
    propagate_size(f);
    kmutex_unlock(&files_lock);
    return r;
}

int vfs_flush(struct file *f)
{
    if (f->dev || is_cd(f->vol))
        return 0;
    return fat_flush_file(f);
}

int vfs_close(struct file *f)
{
    if (!f)
        return -ERROR_INVALID_HANDLE;
    if (--f->refs > 0)
        return 0;
    if (!f->dev) {
        if (is_cd(f->vol))
            cdfs_close(f);
        else
            fat_flush_file(f);
        kmutex_lock(&files_lock);
        list_del(&f->open_link);
        kmutex_unlock(&files_lock);
    }
    kfree(f);
    return 0;
}

int vfs_fstat(struct file *f, struct vfs_stat *st)
{
    memset(st, 0, sizeof *st);
    st->size = f->size;
    st->attr = f->attr;
    st->is_dir = f->is_dir;
    st->wdate = f->wdate;
    st->wtime = f->wtime;
    st->cdate = f->cdate;
    st->ctime = f->ctime;
    st->adate = f->wdate;
    const char *b = strrchr(f->path, '\\');
    strlcpy(st->name, b ? b + 1 : f->path, sizeof st->name);
    return 0;
}

int vfs_set_times(struct file *f, u16 cdate, u16 ctime, u16 adate, u16 wdate, u16 wtime)
{
    (void)adate;
    if (f->dev)
        return 0;
    if (is_cd(f->vol))
        return -ERROR_ACCESS_DENIED;
    if (wdate) {
        f->wdate = wdate;
        f->wtime = wtime;
    }
    if (cdate) {
        f->cdate = cdate;
        f->ctime = ctime;
    }
    f->dirty = true;
    return fat_flush_file(f);
}

int vfs_stat(const char *path, struct vfs_stat *st)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(path, NULL, norm);
    if (r < 0)
        return r;
    const char *rest;
    struct volume *v = vol_for(norm, &rest);
    if (!v)
        return -ERROR_INVALID_DRIVE;
    if (is_cd(v))
        return cdfs_stat(v, rest, st);
    if ((r = vol_ready(v)) < 0)
        return r;
    struct fat_dirent de;
    char ln[260];
    kmutex_lock(&v->lock);
    r = fat_lookup(v, rest, &de, NULL, ln);
    kmutex_unlock(&v->lock);
    if (r < 0)
        return r;
    fat_stat_from_dirent(&de, ln, st);
    return 0;
}

#define VOLOP(fn, ...)                                                                                              \
    char norm[MAX_PATH];                                                                                            \
    int r = vfs_normalize(path, NULL, norm);                                                                        \
    if (r < 0)                                                                                                      \
        return r;                                                                                                   \
    const char *rest;                                                                                               \
    struct volume *v = vol_for(norm, &rest);                                                                        \
    if (!v)                                                                                                         \
        return -ERROR_INVALID_DRIVE;                                                                                \
    if (is_cd(v))                                                                                                   \
        return cdfs_readonly_op(v);                                                                                 \
    if ((r = vol_ready(v)) < 0)                                                                                     \
        return r;                                                                                                   \
    return vol_done(v, fn(v, rest, ##__VA_ARGS__));

int vfs_unlink(const char *path) { VOLOP(fat_unlink) }
int vfs_mkdir(const char *path) { VOLOP(fat_mkdir) }
int vfs_rmdir(const char *path) { VOLOP(fat_rmdir) }
int vfs_setattr(const char *path, u8 attr) { VOLOP(fat_setattr, attr) }

int vfs_rename(const char *from, const char *to)
{
    char a[MAX_PATH], b[MAX_PATH];
    int r = vfs_normalize(from, NULL, a);
    if (r < 0)
        return r;
    r = vfs_normalize(to, NULL, b);
    if (r < 0)
        return r;
    if (toupper(a[0]) != toupper(b[0]))
        return -ERROR_NOT_SAME_DEVICE;
    const char *ra, *rb;
    struct volume *v = vol_for(a, &ra);
    if (!v)
        return -ERROR_INVALID_DRIVE;
    vol_for(b, &rb);
    if (is_cd(v))
        return cdfs_readonly_op(v);
    if ((r = vol_ready(v)) < 0)
        return r;
    return vol_done(v, fat_rename(v, ra, rb));
}

int vfs_opendir(const char *pattern, struct vfs_dir *d)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(pattern, NULL, norm);
    if (r < 0)
        return r;
    memset(d, 0, sizeof *d);
    /* split directory and wildcard pattern */
    char *last = strrchr(norm, '\\');
    char dir[MAX_PATH];
    if (last && (strchr(last, '*') || strchr(last, '?'))) {
        strlcpy(d->pattern, last + 1, sizeof d->pattern);
        u32 l = last - norm;
        memcpy(dir, norm, l);
        dir[l] = 0;
        if (l == 2)
            strcat(dir, "\\");
    } else {
        strcpy(dir, norm);
        d->pattern[0] = 0;
    }
    strlcpy(d->dirpath, dir, sizeof d->dirpath);
    const char *rest;
    struct volume *v = vol_for(dir, &rest);
    if (!v)
        return -ERROR_INVALID_DRIVE;
    if (is_cd(v))
        return cdfs_opendir(v, rest, d);
    if ((r = vol_ready(v)) < 0)
        return r;
    d->cd_disc = v->disk_id;
    return fat_opendir(v, rest, d);
}

int vfs_readdir(struct vfs_dir *d, struct vfs_stat *st)
{
    if (!d->vol)
        return -ERROR_NO_MORE_FILES;
    if (is_cd(d->vol))
        return cdfs_readdir(d->vol, d, st);
    if (d->vol->removable) {
        int r = vol_ready(d->vol);
        if (r < 0)
            return r;
        if (d->cd_disc != d->vol->disk_id)
            return -34 /* ERROR_WRONG_DISK */;
    }
    return fat_readdir(d->vol, d, st);
}

void vfs_closedir(struct vfs_dir *d) { d->vol = NULL; }

int vfs_append(const char *path, const void *data, u32 len)
{
    struct file *f;
    int r = vfs_open(path, O_WRITE | O_CREATE | O_APPEND, &f);
    if (r < 0)
        return r;
    r = vfs_write(f, data, len);
    vfs_close(f);
    return r;
}

int vfs_read_file(const char *path, void **data, u32 *len)
{
    struct file *f;
    int r = vfs_open(path, O_READ, &f);
    if (r < 0)
        return r;
    if (f->is_dir) {
        vfs_close(f);
        return -ERROR_ACCESS_DENIED;
    }
    u32 n = f->size;
    u8 *buf = kmalloc(n + 1);       /* freed with kfree: kmalloc keeps the heap count right */
    if (!buf) {
        vfs_close(f);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    r = n ? vfs_read(f, buf, n) : 0;
    vfs_close(f);
    if (r < 0 || (u32)r != n) {
        kfree(buf);
        return r < 0 ? r : -ERROR_READ_FAULT;
    }
    buf[n] = 0;
    *data = buf;
    *len = n;
    return 0;
}

int vfs_write_file(const char *path, const void *data, u32 len)
{
    struct file *f;
    int r = vfs_open(path, O_WRITE | O_CREATE | O_TRUNC, &f);
    if (r < 0)
        return r;
    r = len ? vfs_write(f, data, len) : 0;
    vfs_close(f);
    return r < 0 ? r : 0;
}

int vfs_statfs(char drive, u32 *total, u32 *freec, u32 *cbytes, char *label, char *fstype)
{
    int d = toupper(drive) - 'A';
    if (d < 0 || d >= 26 || !drives[d])
        return -ERROR_INVALID_DRIVE;
    struct volume *v = drives[d];
    if (is_cd(v))
        return cdfs_statfs(v, total, freec, cbytes, label, fstype);
    int r = vol_ready(v);
    if (r < 0)
        return r;
    if (total) *total = v->total_clusters;
    if (freec) *freec = v->free_count;
    if (cbytes) *cbytes = v->cluster_bytes;
    if (label) strcpy(label, v->label);
    if (fstype) strcpy(fstype, v->fstype);
    return 0;
}

u32 vfs_drives(void)
{
    u32 m = 0;
    for (int i = 0; i < 26; i++)
        if (drives[i])
            m |= 1u << i;
    return m;
}

int vfs_drive_type(char drive)
{
    int d = toupper(drive) - 'A';
    if (d < 0 || d >= 26 || !drives[d])
        return 1;   /* DRIVE_NO_ROOT_DIR */
    if (is_cd(drives[d]))
        return 5;   /* DRIVE_CDROM */
    return drives[d]->dev->removable ? 2 : 3;   /* removable / fixed */
}

int vfs_short_name(const char *path, char *out, int n)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(path, NULL, norm);
    if (r < 0)
        return r;
    /* rebuild component by component */
    char acc[MAX_PATH] = { norm[0], ':', 0 };
    char *p = norm + 3;
    while (*p) {
        char *e = strchr(p, '\\');
        char comp[260];
        u32 l = e ? (u32)(e - p) : strlen(p);
        memcpy(comp, p, l);
        comp[l] = 0;
        char probe[MAX_PATH];
        snprintf(probe, sizeof probe, "%s\\%s", acc, comp);
        struct vfs_stat st;
        if (vfs_stat(probe, &st) < 0)
            return -ERROR_FILE_NOT_FOUND;
        strlcat(acc, "\\", sizeof acc);
        strlcat(acc, st.short_name, sizeof acc);
        if (!e)
            break;
        p = e + 1;
    }
    if (strlen(acc) == 2)
        strcat(acc, "\\");
    strlcpy(out, acc, n);
    return 0;
}

int vfs_long_name(const char *path, char *out, int n)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(path, NULL, norm);
    if (r < 0)
        return r;
    char acc[MAX_PATH] = { norm[0], ':', 0 };
    char *p = norm + 3;
    while (*p) {
        char *e = strchr(p, '\\');
        char comp[260];
        u32 l = e ? (u32)(e - p) : strlen(p);
        memcpy(comp, p, l);
        comp[l] = 0;
        char probe[MAX_PATH];
        snprintf(probe, sizeof probe, "%s\\%s", acc, comp);
        struct vfs_stat st;
        if (vfs_stat(probe, &st) < 0)
            return -ERROR_FILE_NOT_FOUND;
        strlcat(acc, "\\", sizeof acc);
        strlcat(acc, st.name, sizeof acc);
        if (!e)
            break;
        p = e + 1;
    }
    if (strlen(acc) == 2)
        strcat(acc, "\\");
    strlcpy(out, acc, n);
    return 0;
}

void vfs_sync_all(void)
{
    kmutex_lock(&files_lock);
    struct list *it;
    list_for_each(it, &open_files) {
        struct file *f = container_of(it, struct file, open_link);
        if (f->dirty)
            fat_flush_file(f);
    }
    kmutex_unlock(&files_lock);
    for (int i = 0; i < 26; i++)
        if (drives[i] && !is_cd(drives[i]) && !drives[i]->removable)
            fat_sync(drives[i]);
    bcache_flush(NULL);
}

void vfs_shutdown(void)
{
    log_flush_now();
    vfs_sync_all();
    for (int i = 0; i < 26; i++)
        if (drives[i] && !is_cd(drives[i]) && !drives[i]->removable)
            fat_unmount(drives[i], true);
    bcache_flush(NULL);
    ata_flush_cache();
    ready = false;
    klog(LOG_SYS, "file systems unmounted cleanly");
}

void fs_panic_flush(void)
{
    if (!ready)
        return;
    /* crash path: push cached blocks out with polled I/O; the volumes stay
     * marked dirty so ScanDisk runs on the next boot */
    bcache_panic_flush();
}

static void sync_thread(void *arg)
{
    (void)arg;
    for (;;) {
        thread_sleep(2000);
        vfs_sync_all();
    }
}

void fs_init(void)
{
    kmutex_init(&files_lock, "files");
    bcache_init();
    char next = 'C';
    /* boot partition first */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < blockdev_count(); i++) {
            struct blockdev *d = blockdev_get(i);
            if (!d->parent)
                continue;
            bool isboot = d->parent == blockdev_get(0) && d->offset == bootinfo->part_lba;
            if ((pass == 0) != isboot)
                continue;
            u8 type = (u8)(u32)d->priv;
            if (!(type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0B || type == 0x0C || type == 0x0E))
                continue;
            if (next > 'Z')
                break;
            struct volume *v;
            if (fat_mount(d, next, &v) == 0) {
                drives[next - 'A'] = v;
                next++;
            }
        }
    }
    ready = drives['C' - 'A'] != NULL;
    if (!ready)
        klog(LOG_FAULT, "no C: drive could be mounted");
    thread_create_kernel("fssync", sync_thread, NULL, 14);
}

int vfs_mount_removable(struct blockdev *d, char letter)
{
    struct volume *v;
    int idx = toupper(letter) - 'A';
    if (drives[idx])
        return -ERROR_ALREADY_EXISTS;
    int r = fat_mount(d, toupper(letter), &v);
    if (r == 0)
        drives[idx] = v;
    return r;
}

/* ------------------------------------------------------------------ floppy letters */
int vfs_attach_removable(struct blockdev *d, char letter)
{
    int idx = toupper(letter) - 'A';
    if (idx < 0 || idx >= 26)
        return -ERROR_INVALID_DRIVE;
    struct volume *v;
    int r = fat_mount_removable(d, toupper(letter), &v);
    if (r < 0)
        return r;
    u32 f = irq_save();
    if (drives[idx]) {
        irq_restore(f);
        kfree(v);
        return -ERROR_ALREADY_EXISTS;
    }
    drives[idx] = v;
    irq_restore(f);
    return 0;
}

void vfs_detach_removable(char letter)
{
    int idx = toupper(letter) - 'A';
    /* the volume itself stays allocated: handles still open on it fail as "not ready" */
    if (idx >= 0 && idx < 26 && drives[idx] && drives[idx]->removable)
        drives[idx] = NULL;
}

/* ------------------------------------------------------------------ non-FAT letters (CD-ROM) */
int vfs_attach_volume(struct volume *v, char letter)
{
    u32 f = irq_save();
    int idx = -1;
    if (letter) {
        idx = toupper(letter) - 'A';
        if (idx < 0 || idx >= 26 || drives[idx]) {
            irq_restore(f);
            return -ERROR_ALREADY_EXISTS;
        }
    } else {
        /* the first free letter after the hard-disk partitions */
        int last = 'C' - 'A' - 1;
        for (int i = 2; i < 26; i++)
            if (drives[i] && !is_cd(drives[i]))
                last = i;
        for (int i = last + 1; i < 26; i++)
            if (!drives[i]) {
                idx = i;
                break;
            }
        if (idx < 0) {
            irq_restore(f);
            return -ERROR_TOO_MANY_OPEN_FILES;
        }
    }
    drives[idx] = v;
    v->letter = 'A' + idx;
    irq_restore(f);
    return 'A' + idx;
}

void vfs_detach_volume(char letter)
{
    int idx = toupper(letter) - 'A';
    if (idx >= 0 && idx < 26 && drives[idx] && is_cd(drives[idx]))
        drives[idx] = NULL;
}

int vfs_volinfo(char drive, u32 *serial, char *label, u32 n, u32 *maxcomp, u32 *fsflags)
{
    int d = toupper(drive) - 'A';
    if (d < 0 || d >= 26 || !drives[d])
        return -ERROR_INVALID_DRIVE;
    if (is_cd(drives[d]))
        return cdfs_volinfo(drives[d], serial, label, n, maxcomp, fsflags);
    int r = vol_ready(drives[d]);
    if (r < 0)
        return r;
    if (serial) *serial = drives[d]->removable ? drives[d]->serial : 0;  /* fixed FAT: kernel32 derives one */
    if (label) strlcpy(label, drives[d]->label, n);
    if (maxcomp) *maxcomp = 255;
    if (fsflags) *fsflags = 0x6;
    return 0;
}
