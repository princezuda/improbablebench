/*
 * DOS file services on top of the kernel VFS: drive letters map straight to
 * the system's FAT drives, names are DOS 8.3 names (the FAT short names; new
 * files are created with plain upper-case 8.3 names), handles go through the
 * PSP's job file table to a per-VM system file table, and searches use the
 * DTA layout DOS programs expect. Old style FCB calls are provided on the
 * same machinery for programs from the DOS 1 era.
 */
#include "vm.h"

#define FIND_MAGIC 0x46353949u      /* 'I95F' in the DTA reserved area */

/* ------------------------------------------------------------------ errors */
int dos_err(int e)
{
    if (e >= 0)
        return 0;
    e = -e;
    switch (e) {
    case ERROR_FILE_NOT_FOUND: return 2;
    case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME:
    case ERROR_FILENAME_EXCED_RANGE: case ERROR_DIRECTORY: return 3;
    case ERROR_TOO_MANY_OPEN_FILES: return 4;
    case ERROR_ACCESS_DENIED: case ERROR_DIR_NOT_EMPTY: return 5;
    case ERROR_INVALID_HANDLE: return 6;
    case ERROR_NOT_ENOUGH_MEMORY: return 8;
    case ERROR_INVALID_DRIVE: return 15;
    case ERROR_NOT_SAME_DEVICE: return 17;
    case ERROR_NO_MORE_FILES: return 18;
    case ERROR_WRITE_PROTECT: return 19;
    case ERROR_SHARING_VIOLATION: return 32;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return 80;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return 5;
    default: return e < 90 ? e : 31;
    }
}

static void fail(struct vm *vm, struct regs *r, int e)
{
    dos_set_error(vm, e);
    SET_AX(r, e);
    set_cf(r, true);
}

/* ------------------------------------------------------------------ paths */
static const char *devnames[] = { "CON", "NUL", "PRN", "AUX", "LPT1", "LPT2", "LPT3", "COM1", "COM2", "COM3",
                                  "COM4", "CLOCK$", "EMMXXXX0", "XMSXXXX0", NULL };
static const int devtypes[] = { DF_CON, DF_NUL, DF_PRN, DF_AUX, DF_PRN, DF_PRN, DF_PRN, DF_AUX, DF_AUX, DF_AUX,
                                DF_AUX, DF_CLOCK, DF_EMM, DF_XMS };

static void fix83(char *comp)
{
    /* DOS silently truncates names to 8.3 */
    char name[16], ext[8];
    char *dot = strchr(comp, '.');
    int n = 0, e = 0;
    for (char *p = comp; *p && p != dot && n < 8; p++)
        name[n++] = *p;
    name[n] = 0;
    if (dot) {
        for (char *p = dot + 1; *p && *p != '.' && e < 3; p++)
            ext[e++] = *p;
    }
    ext[e] = 0;
    if (e)
        snprintf(comp, 13, "%s.%s", name, ext);
    else
        strcpy(comp, name);
}

int dos_resolve(struct vm *vm, const char *in, char *out, bool *isdev, int *dev)
{
    char buf[160];
    int k = 0;
    *isdev = false;
    *dev = 0;
    while (*in == ' ')
        in++;
    for (; *in && k < 150; in++)
        buf[k++] = *in == '/' ? '\\' : toupper((u8)*in);
    while (k && (buf[k - 1] == ' '))
        k--;
    buf[k] = 0;
    if (!buf[0])
        return 3;
    int drive = vm->dos.drive;
    char *p = buf;
    if (p[0] && p[1] == ':') {
        if (p[0] < 'A' || p[0] > 'Z')
            return 15;
        drive = p[0] - 'A';
        p += 2;
    }
    if (!(vfs_drives() & (1u << drive)))
        return 15;
    vm->dos.crit_drive = drive;     /* for a critical error on this call */
    char full[200];
    if (*p == '\\')
        snprintf(full, sizeof full, "%s", p);
    else
        snprintf(full, sizeof full, "%s\\%s", vm->dos.cwd[drive], p);
    /* fold components */
    char *comps[40];
    int nc = 0;
    char *t = full;
    while (*t) {
        while (*t == '\\')
            t++;
        if (!*t)
            break;
        char *e = strchr(t, '\\');
        if (e)
            *e = 0;
        if (!strcmp(t, ".")) {
        } else if (!strcmp(t, "..")) {
            if (nc)
                nc--;
        } else if (nc < 40) {
            fix83(t);
            comps[nc++] = t;
        }
        if (!e)
            break;
        t = e + 1;
    }
    int o = snprintf(out, MAX_PATH, "%c:", 'A' + drive);
    for (int i = 0; i < nc; i++)
        o += snprintf(out + o, MAX_PATH - o, "\\%s", comps[i]);
    if (!nc)
        strcpy(out + o, "\\");
    if (nc) {
        char base[16];
        strlcpy(base, comps[nc - 1], sizeof base);
        char *dot = strchr(base, '.');
        if (dot)
            *dot = 0;
        for (int i = 0; devnames[i]; i++)
            if (!strcmp(base, devnames[i])) {
                *isdev = true;
                *dev = devtypes[i];
            }
    }
    return 0;
}

/* ------------------------------------------------------------------ SFT / JFT */
static u32 jft_lin(struct vm *vm, u16 psp, u16 *size)
{
    u32 p = vm_rd32(vm, LIN(psp, 0x34));
    *size = vm_rd16(vm, LIN(psp, 0x32));
    if (*size > 255)
        *size = 20;
    return LIN(p >> 16, p & 0xFFFF);
}

u16 dos_psp_handle(struct vm *vm, u16 h)
{
    u16 size;
    u32 j = jft_lin(vm, vm->dos.psp, &size);
    if (h >= size)
        return 0xFF;
    u8 idx = vm_rd8(vm, j + h);
    if (idx >= DOS_SFT_MAX || vm->dos.sft[idx].type == DF_FREE)
        return 0xFF;
    return idx;
}

static int sft_alloc(struct vm *vm)
{
    for (int i = 0; i < DOS_SFT_MAX; i++)
        if (vm->dos.sft[i].type == DF_FREE) {
            memset(&vm->dos.sft[i], 0, sizeof vm->dos.sft[i]);
            return i;
        }
    return -1;
}

static void sft_release(struct vm *vm, int idx)
{
    struct dosfile *f = &vm->dos.sft[idx];
    if (f->type == DF_FREE)
        return;
    if (--f->refs > 0)
        return;
    if (f->f)
        vfs_close(f->f);
    f->f = NULL;
    f->type = DF_FREE;
}

static int jft_alloc(struct vm *vm, int sftidx)
{
    u16 size;
    u32 j = jft_lin(vm, vm->dos.psp, &size);
    for (u16 h = 0; h < size; h++)
        if (vm_rd8(vm, j + h) == 0xFF) {
            vm_wr8(vm, j + h, sftidx);
            return h;
        }
    return -1;
}

void dosf_inherit(struct vm *vm, u16 parent, u16 child, bool copy)
{
    u16 psize, csize;
    u32 pj = jft_lin(vm, parent, &psize), cj = jft_lin(vm, child, &csize);
    for (u16 h = 0; h < csize; h++) {
        u8 idx = 0xFF;
        if (copy && h < psize) {
            idx = vm_rd8(vm, pj + h);
            if (idx < DOS_SFT_MAX && vm->dos.sft[idx].type != DF_FREE && !(vm->dos.sft[idx].mode & 0x80))
                vm->dos.sft[idx].refs++;
            else
                idx = 0xFF;
        }
        vm_wr8(vm, cj + h, idx);
    }
}

void dosf_close_psp(struct vm *vm, u16 psp)
{
    u16 size;
    u32 j = jft_lin(vm, psp, &size);
    for (u16 h = 0; h < size; h++) {
        u8 idx = vm_rd8(vm, j + h);
        if (idx < DOS_SFT_MAX)
            sft_release(vm, idx);
        vm_wr8(vm, j + h, 0xFF);
    }
}

void dos_close_all(struct vm *vm)
{
    for (int i = 0; i < DOS_SFT_MAX; i++) {
        struct dosfile *f = &vm->dos.sft[i];
        if (f->f)
            vfs_close(f->f);
        f->f = NULL;
        f->type = DF_FREE;
    }
}

void dosf_init(struct vm *vm)
{
    struct vdos *d = &vm->dos;
    d->sft[0].type = DF_CON;
    d->sft[0].refs = 3;
    d->sft[0].mode = 2;
    d->sft[0].devinfo = 0x80D3;
    strcpy(d->sft[0].name, "CON");
    d->sft[1].type = DF_AUX;
    d->sft[1].refs = 1;
    d->sft[1].mode = 2;
    d->sft[1].devinfo = 0x80C0;
    strcpy(d->sft[1].name, "AUX");
    d->sft[2].type = DF_PRN;
    d->sft[2].refs = 1;
    d->sft[2].mode = 1;
    d->sft[2].devinfo = 0xA8C0;
    strcpy(d->sft[2].name, "PRN");
    u8 jft[20];
    memset(jft, 0xFF, sizeof jft);
    jft[0] = jft[1] = jft[2] = 0;
    jft[3] = 1;
    jft[4] = 2;
    vm_write(vm, LIN(ROOT_PSP, 0x18), jft, 20);
    for (int i = 0; i < 26; i++)
        d->cwd[i][0] = 0;
    d->drive = 2;
}

/* ------------------------------------------------------------------ open / create */
static u16 dev_info(int type)
{
    switch (type) {
    case DF_CON: return 0x80D3;
    case DF_NUL: return 0x8084;
    case DF_CLOCK: return 0x8088;
    case DF_EMM: case DF_XMS: return 0xC080;
    default: return 0x80C0;
    }
}

static int open_path(struct vm *vm, const char *dospath, int flags, u8 mode, int *out_sft)
{
    char path[MAX_PATH];
    bool isdev;
    int dev;
    int e = dos_resolve(vm, dospath, path, &isdev, &dev);
    if (e)
        return e;
    if (dev == DF_XMS)
        return 2;
    int idx = sft_alloc(vm);
    if (idx < 0)
        return 4;
    struct dosfile *f = &vm->dos.sft[idx];
    if (isdev) {
        f->type = dev;
        f->devinfo = dev_info(dev);
    } else {
        struct file *vf;
        int r = vfs_open(path, flags, &vf);
        if (r < 0)
            return dos_err(r);
        if (vf->is_dir) {
            vfs_close(vf);
            return 5;
        }
        f->type = DF_FILE;
        f->f = vf;
        f->devinfo = (path[0] - 'A') & 0x3F;
    }
    f->refs = 1;
    f->mode = mode;
    f->owner_psp = vm->dos.psp;
    strlcpy(f->path, path, sizeof f->path);
    const char *b = strrchr(path, '\\');
    strlcpy(f->name, b ? b + 1 : path, sizeof f->name);
    *out_sft = idx;
    return 0;
}

static int open_handle(struct vm *vm, struct regs *r, const char *name, int flags, u8 mode)
{
    int idx;
    int e = open_path(vm, name, flags, mode, &idx);
    if (e) {
        fail(vm, r, e);
        return e;
    }
    int h = jft_alloc(vm, idx);
    if (h < 0) {
        sft_release(vm, idx);
        fail(vm, r, 4);
        return 4;
    }
    vm_log(vm, "open %s -> handle %d", vm->dos.sft[idx].path, h);
    SET_AX(r, h);
    set_cf(r, false);
    return 0;
}

static int access_flags(u8 mode)
{
    switch (mode & 7) {
    case 0: return O_READ;
    case 1: return O_WRITE;
    default: return O_READ | O_WRITE;
    }
}

/* ------------------------------------------------------------------ read / write */
static int do_read(struct vm *vm, struct regs *r, u16 h, u32 dst, u32 n)
{
    u16 idx = dos_psp_handle(vm, h);
    if (idx == 0xFF) {
        fail(vm, r, 6);
        return HLE_RET;
    }
    struct dosfile *f = &vm->dos.sft[idx];
    if (f->type == DF_CON) {
        u8 *buf = kmalloc(n ? n : 1);
        u32 got = 0;
        int res = dos_con_read(vm, r, buf, n, &got);
        if (res == HLE_RET) {
            vm_write(vm, dst, buf, got);
            SET_AX(r, got);
            set_cf(r, false);
        }
        kfree(buf);
        return res;
    }
    if (f->type != DF_FILE) {
        SET_AX(r, 0);
        set_cf(r, false);
        return HLE_RET;
    }
    if ((f->mode & 7) == 1) {
        fail(vm, r, 5);
        return HLE_RET;
    }
    if (f->f && isalpha((u8)f->f->path[0]))
        vm->dos.crit_drive = toupper((u8)f->f->path[0]) - 'A';
    u32 total = 0;
    u32 chunk = MIN(n, 16384u);
    u8 *buf = chunk ? kmalloc(chunk) : NULL;
    while (total < n && buf) {
        u32 k = MIN(n - total, chunk);
        int got = vfs_read(f->f, buf, k);
        if (got < 0) {
            kfree(buf);
            fail(vm, r, dos_err(got));
            return HLE_RET;
        }
        vm_write(vm, dst + total, buf, got);
        total += got;
        if ((u32)got < k)
            break;
    }
    kfree(buf);
    SET_AX(r, total);
    set_cf(r, false);
    return HLE_RET;
}

static int do_write(struct vm *vm, struct regs *r, u16 h, u32 src, u32 n)
{
    u16 idx = dos_psp_handle(vm, h);
    if (idx == 0xFF) {
        fail(vm, r, 6);
        return HLE_RET;
    }
    struct dosfile *f = &vm->dos.sft[idx];
    if (f->type == DF_FILE && f->f && isalpha((u8)f->f->path[0]))
        vm->dos.crit_drive = toupper((u8)f->f->path[0]) - 'A';
    if (f->type != DF_FILE) {
        if (f->type == DF_CON && n) {
            u8 *buf = kmalloc(n);
            if (buf) {
                vm_read(vm, src, buf, n);
                dos_con_write(vm, buf, n);
                kfree(buf);
            }
        }
        SET_AX(r, n);
        set_cf(r, false);
        return HLE_RET;
    }
    if ((f->mode & 7) == 0) {
        fail(vm, r, 5);
        return HLE_RET;
    }
    if (n == 0) {
        int e = vfs_truncate(f->f, f->f->pos);
        if (e < 0) {
            fail(vm, r, dos_err(e));
            return HLE_RET;
        }
        SET_AX(r, 0);
        set_cf(r, false);
        return HLE_RET;
    }
    u32 total = 0, chunk = MIN(n, 16384u);
    u8 *buf = kmalloc(chunk);
    while (total < n && buf) {
        u32 k = MIN(n - total, chunk);
        vm_read(vm, src + total, buf, k);
        int w = vfs_write(f->f, buf, k);
        if (w < 0) {
            if (!total) {
                kfree(buf);
                fail(vm, r, dos_err(w));
                return HLE_RET;
            }
            break;
        }
        total += w;
        if ((u32)w < k)
            break;
    }
    kfree(buf);
    SET_AX(r, total);
    set_cf(r, false);
    return HLE_RET;
}

/* ------------------------------------------------------------------ find first / next */
static void to_fcbname(const char *name, char *out11)
{
    memset(out11, ' ', 11);
    if (!strcmp(name, ".") || !strcmp(name, "..")) {
        memcpy(out11, name, strlen(name));
        return;
    }
    int i = 0;
    const char *p = name;
    while (*p && *p != '.' && i < 8) {
        if (*p == '*') {
            while (i < 8) out11[i++] = '?';
            break;
        }
        out11[i++] = toupper((u8)*p++);
    }
    while (*p && *p != '.')
        p++;
    if (*p == '.') {
        p++;
        i = 0;
        while (*p && i < 3) {
            if (*p == '*') {
                while (i < 3) out11[8 + i++] = '?';
                break;
            }
            out11[8 + i++] = toupper((u8)*p++);
        }
    }
}

static bool fcb_match(const char *pat, const char *name11)
{
    for (int i = 0; i < 11; i++)
        if (pat[i] != '?' && toupper((u8)pat[i]) != toupper((u8)name11[i]))
            return false;
    return true;
}

static struct dosfind *find_new(struct vm *vm)
{
    struct vdos *d = &vm->dos;
    struct dosfind *best = &d->find[0];
    for (int i = 0; i < DOS_FIND_MAX; i++) {
        if (!d->find[i].used) {
            best = &d->find[i];
            break;
        }
        if (d->find[i].lru < best->lru)
            best = &d->find[i];
    }
    memset(best, 0, sizeof *best);
    best->used = true;
    best->id = (++d->find_seq * DOS_FIND_MAX) + (best - d->find);
    best->lru = ++d->find_lru;
    return best;
}

/* next match of a search; fills st and the 8.3 name */
static int find_step(struct vm *vm, struct dosfind *s, struct vfs_stat *st, char *name83)
{
    for (;;) {
        int e = vfs_readdir(&s->d, st);
        if (e < 0)
            return 18;
        const char *sn = st->short_name[0] ? st->short_name : st->name;
        if (strlen(sn) > 12)
            continue;
        char n11[11];
        to_fcbname(sn, n11);
        if (!fcb_match(s->pat, n11))
            continue;
        u8 a = st->attr;
        if (a & FA_VOLUME)
            continue;
        if ((a & (FA_HIDDEN | FA_SYSTEM | FA_DIR)) & ~s->attr)
            continue;
        strlcpy(name83, sn, 13);
        return 0;
    }
}

static void fill_dta(struct vm *vm, struct dosfind *s, struct vfs_stat *st, const char *name83)
{
    u8 dta[43];
    memset(dta, 0, sizeof dta);
    dta[0] = vm->dos.drive + 1;
    memcpy(dta + 1, s->pat, 11);
    dta[12] = s->attr;
    *(u32 *)(dta + 13) = s->id;
    *(u32 *)(dta + 17) = FIND_MAGIC;
    dta[21] = st->attr;
    *(u16 *)(dta + 22) = st->wtime;
    *(u16 *)(dta + 24) = st->wdate;
    *(u32 *)(dta + 26) = st->size;
    strlcpy((char *)dta + 30, name83, 13);
    vm_write(vm, LIN(vm->dos.dta_seg, vm->dos.dta_off), dta, 43);
}

static int split_search(struct vm *vm, const char *spec, char *dir, char *pat11, bool *isdev)
{
    char path[MAX_PATH];
    int dev;
    int e = dos_resolve(vm, spec, path, isdev, &dev);
    if (e)
        return e;
    char *last = strrchr(path, '\\');
    if (!last)
        return 3;
    const char *pat = last + 1;
    if (!*pat)
        pat = "*.*";
    to_fcbname(pat, pat11);
    int l = last - path;
    memcpy(dir, path, l);
    dir[l] = 0;
    if (l == 2)
        strcat(dir, "\\");
    return 0;
}

static int find_first(struct vm *vm, struct regs *r, const char *spec, u8 attr)
{
    char dir[MAX_PATH], pat[11];
    bool isdev;
    int e = split_search(vm, spec, dir, pat, &isdev);
    if (e) {
        fail(vm, r, e);
        return HLE_RET;
    }
    struct dosfind *s = find_new(vm);
    memcpy(s->pat, pat, 11);
    s->attr = attr;
    if (attr == FA_VOLUME) {
        char label[16] = "";
        vfs_statfs(dir[0], NULL, NULL, NULL, label, NULL);
        struct vfs_stat st;
        memset(&st, 0, sizeof st);
        st.attr = FA_VOLUME;
        char nm[13];
        strlcpy(nm, label[0] ? label : "NO NAME", 12);
        fill_dta(vm, s, &st, nm);
        s->used = false;
        set_cf(r, false);
        SET_AX(r, 0);
        return HLE_RET;
    }
    char pattern[MAX_PATH + 4];
    snprintf(pattern, sizeof pattern, "%s%s*", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\");
    if (vfs_opendir(pattern, &s->d) < 0) {
        s->used = false;
        fail(vm, r, 3);
        return HLE_RET;
    }
    struct vfs_stat st;
    char nm[13];
    if (find_step(vm, s, &st, nm)) {
        s->used = false;
        fail(vm, r, 2);
        return HLE_RET;
    }
    fill_dta(vm, s, &st, nm);
    SET_AX(r, 0);
    set_cf(r, false);
    return HLE_RET;
}

static int find_next(struct vm *vm, struct regs *r)
{
    u32 dta = LIN(vm->dos.dta_seg, vm->dos.dta_off);
    u32 id = vm_rd32(vm, dta + 13);
    if (vm_rd32(vm, dta + 17) != FIND_MAGIC) {
        fail(vm, r, 18);
        return HLE_RET;
    }
    struct dosfind *s = &vm->dos.find[id % DOS_FIND_MAX];
    if (!s->used || s->id != id) {
        fail(vm, r, 18);
        return HLE_RET;
    }
    s->lru = ++vm->dos.find_lru;
    struct vfs_stat st;
    char nm[13];
    if (find_step(vm, s, &st, nm)) {
        s->used = false;
        fail(vm, r, 18);
        return HLE_RET;
    }
    fill_dta(vm, s, &st, nm);
    SET_AX(r, 0);
    set_cf(r, false);
    return HLE_RET;
}

/* ------------------------------------------------------------------ FCBs */
struct fcbref {
    u32 lin;                        /* start of the standard FCB */
    u32 ext;                        /* extended FCB header or 0 */
    u8 attr;
};

static struct fcbref fcb_at(struct vm *vm, u32 lin)
{
    struct fcbref f = { lin, 0, 0 };
    if (vm_rd8(vm, lin) == 0xFF) {
        f.ext = lin;
        f.attr = vm_rd8(vm, lin + 6);
        f.lin = lin + 7;
    }
    return f;
}

static void fcb_path(struct vm *vm, struct fcbref *f, char *out, u32 off)
{
    u8 drv = vm_rd8(vm, f->lin);
    char n[16];
    int k = 0;
    if (drv) {
        n[k++] = 'A' + drv - 1;
        n[k++] = ':';
    }
    for (int i = 0; i < 8; i++) {
        char c = vm_rd8(vm, f->lin + off + 1 + i);
        if (c == ' ')
            break;
        n[k++] = c;
    }
    char ext[4];
    int e = 0;
    for (int i = 0; i < 3; i++) {
        char c = vm_rd8(vm, f->lin + off + 9 + i);
        if (c == ' ')
            break;
        ext[e++] = c;
    }
    if (e) {
        n[k++] = '.';
        memcpy(n + k, ext, e);
        k += e;
    }
    n[k] = 0;
    strcpy(out, n);
}

static int fcb_sft(struct vm *vm, struct fcbref *f)
{
    u8 idx = vm_rd8(vm, f->lin + 0x18);
    if (vm_rd8(vm, f->lin + 0x19) != 0xF5 || idx >= DOS_SFT_MAX || vm->dos.sft[idx].type != DF_FILE)
        return -1;
    return idx;
}

static int fcb_open(struct vm *vm, struct fcbref *f, bool create)
{
    char name[20];
    fcb_path(vm, f, name, 0);
    int idx;
    int e = open_path(vm, name, create ? (O_READ | O_WRITE | O_CREATE | O_TRUNC) : (O_READ | O_WRITE), 2, &idx);
    if (e && !create)
        e = open_path(vm, name, O_READ, 0, &idx);
    if (e)
        return e;
    struct dosfile *s = &vm->dos.sft[idx];
    if (!vm_rd8(vm, f->lin))
        vm_wr8(vm, f->lin, vm->dos.drive + 1);
    vm_wr16(vm, f->lin + 0x0C, 0);
    vm_wr16(vm, f->lin + 0x0E, 128);
    vm_wr32(vm, f->lin + 0x10, s->f ? s->f->size : 0);
    vm_wr16(vm, f->lin + 0x14, s->f ? s->f->wdate : 0);
    vm_wr16(vm, f->lin + 0x16, s->f ? s->f->wtime : 0);
    vm_wr8(vm, f->lin + 0x18, idx);
    vm_wr8(vm, f->lin + 0x19, 0xF5);
    vm_wr8(vm, f->lin + 0x20, 0);
    return 0;
}

static u32 fcb_recsize(struct vm *vm, struct fcbref *f)
{
    u16 rs = vm_rd16(vm, f->lin + 0x0E);
    if (!rs) {
        rs = 128;
        vm_wr16(vm, f->lin + 0x0E, rs);
    }
    return rs;
}

/* one record at file record number rec: 0 ok, 1 eof, 3 partial */
static u8 fcb_rw(struct vm *vm, struct fcbref *f, u32 rec, u32 count, bool wr, u32 *done)
{
    int idx = fcb_sft(vm, f);
    *done = 0;
    if (idx < 0)
        return 1;
    struct dosfile *s = &vm->dos.sft[idx];
    u32 rs = fcb_recsize(vm, f);
    u32 dta = LIN(vm->dos.dta_seg, vm->dos.dta_off);
    u8 *buf = kmalloc(rs);
    if (!buf)
        return 1;
    u8 res = 0;
    for (u32 i = 0; i < count; i++) {
        vfs_seek(s->f, (s64)(rec + i) * rs, SEEK_SET);
        if (wr) {
            vm_read(vm, dta + i * rs, buf, rs);
            if (vfs_write(s->f, buf, rs) != (int)rs) {
                res = 1;
                break;
            }
        } else {
            int got = vfs_read(s->f, buf, rs);
            if (got <= 0) {
                res = 1;
                break;
            }
            if ((u32)got < rs) {
                memset(buf + got, 0, rs - got);
                vm_write(vm, dta + i * rs, buf, rs);
                (*done)++;
                res = 3;
                break;
            }
            vm_write(vm, dta + i * rs, buf, rs);
        }
        (*done)++;
    }
    kfree(buf);
    vm_wr32(vm, f->lin + 0x10, s->f->size);
    return res;
}

static u8 fcb_find(struct vm *vm, struct regs *r, bool first)
{
    struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
    struct dosfind *s;
    if (first) {
        char name[20];
        fcb_path(vm, &f, name, 0);
        char dir[MAX_PATH], pat[11];
        bool isdev;
        if (split_search(vm, name[0] ? name : "????????.???", dir, pat, &isdev))
            return 0xFF;
        for (int i = 0; i < 11; i++)
            pat[i] = vm_rd8(vm, f.lin + 1 + i);
        s = find_new(vm);
        memcpy(s->pat, pat, 11);
        s->attr = f.ext ? f.attr : 0;
        s->fcb = true;
        char pattern[MAX_PATH + 4];
        snprintf(pattern, sizeof pattern, "%s%s*", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\");
        if (vfs_opendir(pattern, &s->d) < 0) {
            s->used = false;
            return 0xFF;
        }
        vm_wr32(vm, f.lin + 0x0C, s->id);
    } else {
        u32 id = vm_rd32(vm, f.lin + 0x0C);
        s = &vm->dos.find[id % DOS_FIND_MAX];
        if (!s->used || s->id != id)
            return 0xFF;
    }
    struct vfs_stat st;
    char nm[13];
    if (find_step(vm, s, &st, nm)) {
        s->used = false;
        return 0xFF;
    }
    u8 out[40];
    memset(out, 0, sizeof out);
    int o = 0;
    if (f.ext) {
        out[0] = 0xFF;
        out[6] = st.attr;
        o = 7;
    }
    u8 drv = vm_rd8(vm, f.lin);
    out[o] = drv ? drv : vm->dos.drive + 1;
    to_fcbname(nm, (char *)out + o + 1);
    out[o + 12] = st.attr;
    *(u16 *)(out + o + 23) = st.wtime;
    *(u16 *)(out + o + 25) = st.wdate;
    *(u32 *)(out + o + 29) = st.size;
    vm_write(vm, LIN(vm->dos.dta_seg, vm->dos.dta_off), out, o + 33);
    return 0;
}

static int parse_name(struct vm *vm, struct regs *r)
{
    u32 src = LIN(DS(r), SI(r));
    u32 dst = LIN(ES(r), DI(r));
    u8 fl = AL(r);
    u16 si = SI(r);
    u8 c = vm_rd8(vm, LIN(DS(r), si));
    if (fl & 1)
        while (c == ' ' || c == '\t' || c == ':' || c == ';' || c == '.' || c == ',' || c == '=' || c == '+') {
            si++;
            c = vm_rd8(vm, LIN(DS(r), si));
        }
    else
        while (c == ' ' || c == '\t') {
            si++;
            c = vm_rd8(vm, LIN(DS(r), si));
        }
    (void)src;
    u8 res = 0;
    u8 drv = 0;
    if (vm_rd8(vm, LIN(DS(r), si + 1)) == ':' && isalpha(c)) {
        drv = toupper(c) - 'A' + 1;
        if (!(vfs_drives() & (1u << (drv - 1))))
            res = 0xFF;
        si += 2;
    }
    if (drv || !(fl & 2))
        vm_wr8(vm, dst, drv);
    char name[8], ext[3];
    bool gotn = false, gote = false;
    memset(name, ' ', 8);
    memset(ext, ' ', 3);
    static const char *term = "\"/\\[]<>|+=;, \t\r:.";
    int i = 0;
    for (;;) {
        c = vm_rd8(vm, LIN(DS(r), si));
        if (c < 0x20 || strchr(term, c))
            break;
        gotn = true;
        if (c == '*') {
            while (i < 8) name[i++] = '?';
        } else if (i < 8) {
            name[i++] = toupper(c);
        }
        if (c == '?' || c == '*')
            res = res == 0xFF ? res : 1;
        si++;
    }
    if (vm_rd8(vm, LIN(DS(r), si)) == '.') {
        si++;
        i = 0;
        for (;;) {
            c = vm_rd8(vm, LIN(DS(r), si));
            if (c < 0x20 || strchr(term, c))
                break;
            gote = true;
            if (c == '*') {
                while (i < 3) ext[i++] = '?';
            } else if (i < 3) {
                ext[i++] = toupper(c);
            }
            if (c == '?' || c == '*')
                res = res == 0xFF ? res : 1;
            si++;
        }
    }
    if (gotn || !(fl & 4))
        vm_write(vm, dst + 1, name, 8);
    if (gote || !(fl & 8))
        vm_write(vm, dst + 9, ext, 3);
    SET_SI(r, si);
    SET_AL(r, res);
    return HLE_RET;
}

/* ------------------------------------------------------------------ IOCTL */
static int ioctl(struct vm *vm, struct regs *r)
{
    u8 fn = AL(r);
    if (fn <= 7 || fn == 0x0A || fn == 0x0C || fn == 0x10) {
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF) {
            fail(vm, r, 6);
            return HLE_RET;
        }
        struct dosfile *f = &vm->dos.sft[idx];
        switch (fn) {
        case 0x00:
            if (f->type == DF_FILE)
                SET_DX(r, f->devinfo | (f->f->pos < f->f->size || true ? 0 : 0x40));
            else
                SET_DX(r, f->devinfo);
            SET_AX(r, DX(r));
            break;
        case 0x01:
            if (f->type != DF_FILE) {
                f->devinfo = (f->devinfo & 0xFF00) | DL(r) | 0x80;
                if (f->type == DF_CON)
                    vm->dos.raw_con = (DL(r) & 0x20) != 0;
            }
            break;
        case 0x02:
        case 0x03:
        case 0x04:
        case 0x05:
            SET_AX(r, 0);
            break;
        case 0x06:
            if (f->type == DF_FILE)
                SET_AL(r, f->f->pos < f->f->size ? 0xFF : 0x00);
            else if (f->type == DF_CON)
                SET_AL(r, (bios_key_peek(vm, false) || vm->dos.lp_pos < vm->dos.lp_len) ? 0xFF : 0x00);
            else
                SET_AL(r, 0xFF);
            break;
        case 0x07:
            SET_AL(r, 0xFF);
            break;
        case 0x0A:
            SET_DX(r, 0);
            break;
        default:
            break;
        }
        set_cf(r, false);
        return HLE_RET;
    }
    u8 drv = BL(r) ? BL(r) - 1 : vm->dos.drive;
    bool ok = vfs_drives() & (1u << drv);
    switch (fn) {
    case 0x08:
        if (!ok) { fail(vm, r, 15); return HLE_RET; }
        SET_AX(r, vfs_drive_type('A' + drv) == 2 ? 0 : 1);
        break;
    case 0x09:
        if (!ok) { fail(vm, r, 15); return HLE_RET; }
        /* MSCDEX drives are network redirector drives: bit 12 = remote */
        SET_DX(r, vfs_drive_type('A' + drv) == 5 ? 0x1000 : 0x0000);
        break;
    case 0x0B:
        break;
    case 0x0D:
        if (!ok) { fail(vm, r, 15); return HLE_RET; }
        if (CL(r) == 0x66) {
            char label[16] = "", fst[16] = "";
            vfs_statfs('A' + drv, NULL, NULL, NULL, label, fst);
            u8 info[25];
            memset(info, ' ', sizeof info);
            info[0] = info[1] = 0;
            *(u32 *)(info + 2) = 0x19951995 + drv;
            for (int i = 0; i < 11 && label[i]; i++) info[6 + i] = label[i];
            for (int i = 0; i < 8 && fst[i]; i++) info[17 + i] = fst[i];
            vm_write(vm, LIN(DS(r), DX(r)), info, 25);
        } else if (CL(r) != 0x46) {
            fail(vm, r, 1);
            return HLE_RET;
        }
        break;
    case 0x0E:
    case 0x0F:
        SET_AL(r, 0);
        break;
    default:
        fail(vm, r, 1);
        return HLE_RET;
    }
    set_cf(r, false);
    return HLE_RET;
}

/* ------------------------------------------------------------------ disk info */
static void disk_geometry(char drive, u16 *spc, u16 *bps, u16 *total, u16 *freec)
{
    u32 t = 0, f = 0, cb = 4096;
    vfs_statfs(drive, &t, &f, &cb, NULL, NULL);
    u32 s = cb / 512;
    /* keep the counts in 16 bits, as DOS does for big FAT32 volumes */
    while ((t > 65525 || f > 65525) && s < 128) {
        s *= 2;
        t /= 2;
        f /= 2;
    }
    if (t > 65525) t = 65525;
    if (f > 65525) f = 65525;
    *spc = s;
    *bps = 512;
    *total = t;
    *freec = f;
}

/* ------------------------------------------------------------------ INT 21h: files */
int dosf_int21(struct vm *vm, struct regs *r, bool *handled)
{
    *handled = true;
    char name[160], path[MAX_PATH];
    bool isdev;
    int dev, e;
    u8 fn = AH(r);
    switch (fn) {
    case 0x0E:
        if (DL(r) < 26 && (vfs_drives() & (1u << DL(r))))
            vm->dos.drive = DL(r);
        SET_AL(r, 26);
        return HLE_RET;
    case 0x19:
        SET_AL(r, vm->dos.drive);
        return HLE_RET;
    case 0x1A:
        vm->dos.dta_seg = DS(r);
        vm->dos.dta_off = DX(r);
        return HLE_RET;
    case 0x2F:
        r->v86_es = vm->dos.dta_seg;
        SET_BX(r, vm->dos.dta_off);
        return HLE_RET;
    case 0x1B:
    case 0x1C:
    case 0x36: {
        u8 d = (fn == 0x1B || DL(r) == 0) ? vm->dos.drive : DL(r) - 1;
        if (d >= 26 || !(vfs_drives() & (1u << d))) {
            if (fn == 0x36) SET_AX(r, 0xFFFF);
            else SET_AL(r, 0xFF);
            return HLE_RET;
        }
        u16 spc, bps, tot, fr;
        disk_geometry('A' + d, &spc, &bps, &tot, &fr);
        if (fn == 0x36) {
            SET_AX(r, spc);
            SET_BX(r, fr);
            SET_CX(r, bps);
            SET_DX(r, tot);
        } else {
            SET_AL(r, spc);
            SET_CX(r, bps);
            SET_DX(r, tot);
            r->v86_ds = DOS_SEG;
            SET_BX(r, 0x0200 + d * 0x30 + 0x16);
        }
        return HLE_RET;
    }
    case 0x1F:
    case 0x32: {
        u8 d = (fn == 0x1F || DL(r) == 0) ? vm->dos.drive : DL(r) - 1;
        if (d >= 26 || !(vfs_drives() & (1u << d))) {
            SET_AL(r, 0xFF);
            return HLE_RET;
        }
        r->v86_ds = DOS_SEG;
        SET_BX(r, 0x0200 + (d == 2 ? 0 : 0x30));
        SET_AL(r, 0);
        return HLE_RET;
    }
    case 0x39:
    case 0x3A:
    case 0x3B: {
        vm_strget(vm, LIN(DS(r), DX(r)), name, sizeof name);
        e = dos_resolve(vm, name, path, &isdev, &dev);
        if (!e && isdev)
            e = 3;
        if (!e) {
            if (fn == 0x39) {
                e = dos_err(vfs_mkdir(path));
                if (e == 80 || e == 2)
                    e = 5;
            } else if (fn == 0x3A) {
                if (!stricmp(path + 2, vm->dos.cwd[path[0] - 'A']))
                    e = 16;
                else
                    e = dos_err(vfs_rmdir(path));
            } else {
                struct vfs_stat st;
                if (vfs_stat(path, &st) < 0 || !(st.attr & FA_DIR))
                    e = strlen(path) == 3 ? 0 : 3;
                if (!e) {
                    char sp[MAX_PATH];
                    if (vfs_short_name(path, sp, sizeof sp) == 0)
                        strlcpy(path, sp, sizeof path);
                    strlcpy(vm->dos.cwd[toupper(path[0]) - 'A'], strlen(path) > 3 ? path + 2 : "", 68);
                }
            }
        }
        if (e) {
            if (e == 2)
                e = 3;
            fail(vm, r, e);
        } else {
            set_cf(r, false);
        }
        return HLE_RET;
    }
    case 0x3C:
    case 0x5B: {
        vm_strget(vm, LIN(DS(r), DX(r)), name, sizeof name);
        int fl = O_READ | O_WRITE | O_CREATE | (fn == 0x3C ? O_TRUNC : O_EXCL);
        if (open_handle(vm, r, name, fl, 2) == 0) {
            u8 attr = CL(r) & 0x27;
            if (attr & ~FA_ARCHIVE) {
                u16 idx = dos_psp_handle(vm, AX(r));
                vfs_setattr(vm->dos.sft[idx].path, attr);
            }
        }
        return HLE_RET;
    }
    case 0x5A: {
        u32 lin = LIN(DS(r), DX(r));
        vm_strget(vm, lin, name, sizeof name - 14);
        u32 l = strlen(name);
        if (l && name[l - 1] != '\\')
            name[l++] = '\\';
        for (int tries = 0; tries < 50; tries++) {
            u32 v = (u32)(ticks * 7 + tries * 131) & 0xFFFFFF;
            snprintf(name + l, 14, "T%07X.TMP", v);
            char full[160];
            strcpy(full, name);
            if (open_handle(vm, r, full, O_READ | O_WRITE | O_CREATE | O_EXCL, 2) == 0) {
                vm_write(vm, lin, name, strlen(name) + 1);
                return HLE_RET;
            }
        }
        return HLE_RET;
    }
    case 0x3D:
        vm_strget(vm, LIN(DS(r), DX(r)), name, sizeof name);
        open_handle(vm, r, name, access_flags(AL(r)), AL(r));
        return HLE_RET;
    case 0x6C: {
        vm_strget(vm, LIN(DS(r), SI(r)), name, sizeof name);
        u8 act = DL(r);
        e = dos_resolve(vm, name, path, &isdev, &dev);
        if (e) {
            fail(vm, r, e);
            return HLE_RET;
        }
        struct vfs_stat st;
        bool exists = isdev || vfs_stat(path, &st) == 0;
        u16 taken;
        int fl = access_flags(BL(r));
        if (exists) {
            if ((act & 0xF) == 0) {
                fail(vm, r, 80);
                return HLE_RET;
            }
            if ((act & 0xF) == 2) {
                fl |= O_WRITE | O_TRUNC;
                taken = 3;
            } else {
                taken = 1;
            }
        } else {
            if (!(act & 0xF0)) {
                fail(vm, r, 2);
                return HLE_RET;
            }
            fl |= O_CREATE | O_WRITE;
            taken = 2;
        }
        if (open_handle(vm, r, name, fl, BL(r)) == 0)
            SET_CX(r, taken);
        return HLE_RET;
    }
    case 0x3E: {
        u16 size;
        u32 j = jft_lin(vm, vm->dos.psp, &size);
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF) {
            fail(vm, r, 6);
            return HLE_RET;
        }
        vm_wr8(vm, j + BX(r), 0xFF);
        sft_release(vm, idx);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x3F:
        return do_read(vm, r, BX(r), LIN(DS(r), DX(r)), CX(r));
    case 0x40:
        return do_write(vm, r, BX(r), LIN(DS(r), DX(r)), CX(r));
    case 0x41:
    case 0x43:
    case 0x56: {
        vm_strget(vm, LIN(DS(r), DX(r)), name, sizeof name);
        e = dos_resolve(vm, name, path, &isdev, &dev);
        if (!e && isdev)
            e = 5;
        if (!e && fn == 0x41) {
            struct vfs_stat st;
            if (vfs_stat(path, &st) == 0 && (st.attr & (FA_DIR | FA_READONLY)))
                e = 5;
            else
                e = dos_err(vfs_unlink(path));
        } else if (!e && fn == 0x43) {
            struct vfs_stat st;
            if (AL(r) == 0) {
                e = dos_err(vfs_stat(path, &st));
                if (!e)
                    SET_CX(r, st.attr);
            } else {
                e = dos_err(vfs_setattr(path, CL(r) & 0x27));
            }
        } else if (!e) {
            char nn[160], np[MAX_PATH];
            vm_strget(vm, LIN(ES(r), DI(r)), nn, sizeof nn);
            e = dos_resolve(vm, nn, np, &isdev, &dev);
            if (!e) {
                struct vfs_stat st;
                if (vfs_stat(np, &st) == 0)
                    e = 5;
                else
                    e = dos_err(vfs_rename(path, np));
            }
        }
        if (e)
            fail(vm, r, e);
        else
            set_cf(r, false);
        return HLE_RET;
    }
    case 0x42: {
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF) {
            fail(vm, r, 6);
            return HLE_RET;
        }
        struct dosfile *f = &vm->dos.sft[idx];
        if (AL(r) > 2) {
            fail(vm, r, 1);
            return HLE_RET;
        }
        if (f->type != DF_FILE) {
            SET_AX(r, 0);
            SET_DX(r, 0);
            set_cf(r, false);
            return HLE_RET;
        }
        s32 off = (s32)(((u32)CX(r) << 16) | DX(r));
        s64 np = vfs_seek(f->f, off, AL(r));
        if (np < 0) {
            fail(vm, r, 25);
            return HLE_RET;
        }
        SET_AX(r, (u32)np & 0xFFFF);
        SET_DX(r, (u32)np >> 16);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x44:
        return ioctl(vm, r);
    case 0x45:
    case 0x46: {
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF) {
            fail(vm, r, 6);
            return HLE_RET;
        }
        u16 size;
        u32 j = jft_lin(vm, vm->dos.psp, &size);
        if (fn == 0x45) {
            int h = jft_alloc(vm, idx);
            if (h < 0) {
                fail(vm, r, 4);
                return HLE_RET;
            }
            vm->dos.sft[idx].refs++;
            SET_AX(r, h);
        } else {
            if (CX(r) >= size) {
                fail(vm, r, 6);
                return HLE_RET;
            }
            u8 old = vm_rd8(vm, j + CX(r));
            if (old < DOS_SFT_MAX && old != idx)
                sft_release(vm, old);
            if (old != idx) {
                vm_wr8(vm, j + CX(r), idx);
                vm->dos.sft[idx].refs++;
            }
        }
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x47: {
        u8 d = DL(r) ? DL(r) - 1 : vm->dos.drive;
        if (d >= 26 || !(vfs_drives() & (1u << d))) {
            fail(vm, r, 15);
            return HLE_RET;
        }
        const char *c = vm->dos.cwd[d];
        if (*c == '\\')
            c++;
        vm_write(vm, LIN(DS(r), SI(r)), c, strlen(c) + 1);
        SET_AX(r, 0x0100);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x4E:
        vm_strget(vm, LIN(DS(r), DX(r)), name, sizeof name);
        return find_first(vm, r, name, CL(r));
    case 0x4F:
        return find_next(vm, r);
    case 0x57: {
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF || vm->dos.sft[idx].type != DF_FILE) {
            if (idx != 0xFF && AL(r) == 0) {
                u16 dt, tm;
                dos_now(&dt, &tm);
                SET_CX(r, tm);
                SET_DX(r, dt);
                set_cf(r, false);
                return HLE_RET;
            }
            fail(vm, r, idx == 0xFF ? 6 : 1);
            return HLE_RET;
        }
        struct file *f = vm->dos.sft[idx].f;
        if (AL(r) == 0) {
            SET_CX(r, f->wtime);
            SET_DX(r, f->wdate);
        } else if (AL(r) == 1) {
            vfs_set_times(f, 0, 0, 0, DX(r), CX(r));
        }
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x5C:
        SET_AX(r, 0);
        set_cf(r, false);
        return HLE_RET;
    case 0x60: {
        vm_strget(vm, LIN(DS(r), SI(r)), name, sizeof name);
        e = dos_resolve(vm, name, path, &isdev, &dev);
        if (e) {
            fail(vm, r, e);
            return HLE_RET;
        }
        if (isdev) {
            const char *b = strrchr(path, '\\');
            snprintf(path, sizeof path, "%c:/%s", name[1] == ':' ? toupper(name[0]) : 'A' + vm->dos.drive,
                     b ? b + 1 : "");
        }
        vm_write(vm, LIN(ES(r), DI(r)), path, strlen(path) + 1);
        SET_AX(r, 0);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x67: {
        u16 n = BX(r);
        u16 size;
        u32 oj = jft_lin(vm, vm->dos.psp, &size);
        if (n <= size) {
            set_cf(r, false);
            return HLE_RET;
        }
        if (n > 255)
            n = 255;
        u16 seg, big;
        e = dos_mcb_alloc(vm, (n + 15) / 16, vm->dos.psp, &seg, &big);
        if (e) {
            fail(vm, r, 8);
            return HLE_RET;
        }
        for (u16 i = 0; i < n; i++)
            vm_wr8(vm, LIN(seg, i), i < size ? vm_rd8(vm, oj + i) : 0xFF);
        vm_wr16(vm, LIN(vm->dos.psp, 0x32), n);
        vm_wr32(vm, LIN(vm->dos.psp, 0x34), (u32)seg << 16);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x68:
    case 0x6A: {
        u16 idx = dos_psp_handle(vm, BX(r));
        if (idx == 0xFF) {
            fail(vm, r, 6);
            return HLE_RET;
        }
        if (vm->dos.sft[idx].f)
            vfs_flush(vm->dos.sft[idx].f);
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x69: {
        u8 d = BL(r) ? BL(r) - 1 : vm->dos.drive;
        if (d >= 26 || !(vfs_drives() & (1u << d))) {
            fail(vm, r, 15);
            return HLE_RET;
        }
        if (AL(r) == 0) {
            char label[16] = "", fst[16] = "";
            vfs_statfs('A' + d, NULL, NULL, NULL, label, fst);
            u8 info[24];
            memset(info, ' ', sizeof info);
            info[0] = info[1] = 0;
            *(u32 *)(info + 2) = 0x19951995 + d;
            for (int i = 0; i < 11 && label[i]; i++) info[6 + i] = label[i];
            for (int i = 0; i < 8 && fst[i]; i++) info[17 + i] = fst[i];
            vm_write(vm, LIN(DS(r), DX(r)), info, 24);
        }
        set_cf(r, false);
        return HLE_RET;
    }
    /* ---------------- FCB functions ---------------- */
    case 0x0F:
    case 0x16: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        SET_AL(r, fcb_open(vm, &f, fn == 0x16) ? 0xFF : 0);
        return HLE_RET;
    }
    case 0x10: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        int idx = fcb_sft(vm, &f);
        if (idx >= 0) {
            vm->dos.sft[idx].refs = 1;
            sft_release(vm, idx);
            vm_wr8(vm, f.lin + 0x19, 0);
        }
        SET_AL(r, 0);
        return HLE_RET;
    }
    case 0x11:
    case 0x12:
        SET_AL(r, fcb_find(vm, r, fn == 0x11));
        return HLE_RET;
    case 0x13: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        char nm[20], dir[MAX_PATH], pat[11];
        fcb_path(vm, &f, nm, 0);
        if (split_search(vm, nm, dir, pat, &isdev)) {
            SET_AL(r, 0xFF);
            return HLE_RET;
        }
        for (int i = 0; i < 11; i++)
            pat[i] = vm_rd8(vm, f.lin + 1 + i);
        struct vfs_dir d;
        char pattern[MAX_PATH + 4];
        snprintf(pattern, sizeof pattern, "%s%s*", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\");
        int n = 0;
        if (vfs_opendir(pattern, &d) == 0) {
            struct vfs_stat st;
            char victims[16][13];
            int nv = 0;
            while (vfs_readdir(&d, &st) == 0 && nv < 16) {
                const char *sn = st.short_name[0] ? st.short_name : st.name;
                char n11[11];
                to_fcbname(sn, n11);
                if (!(st.attr & (FA_DIR | FA_VOLUME | FA_READONLY)) && fcb_match(pat, n11))
                    strlcpy(victims[nv++], sn, 13);
            }
            for (int i = 0; i < nv; i++) {
                char full[MAX_PATH];
                snprintf(full, sizeof full, "%s%s%s", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\", victims[i]);
                if (vfs_unlink(full) == 0)
                    n++;
            }
        }
        SET_AL(r, n ? 0 : 0xFF);
        return HLE_RET;
    }
    case 0x14:
    case 0x15: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        u32 rec = vm_rd16(vm, f.lin + 0x0C) * 128 + vm_rd8(vm, f.lin + 0x20);
        u32 done;
        u8 res = fcb_rw(vm, &f, rec, 1, fn == 0x15, &done);
        if (done) {
            rec++;
            vm_wr16(vm, f.lin + 0x0C, rec / 128);
            vm_wr8(vm, f.lin + 0x20, rec % 128);
        }
        SET_AL(r, res);
        return HLE_RET;
    }
    case 0x17: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        char a[20], b[20], dir[MAX_PATH], pat[11];
        fcb_path(vm, &f, a, 0);
        if (split_search(vm, a, dir, pat, &isdev)) {
            SET_AL(r, 0xFF);
            return HLE_RET;
        }
        char newn[11];
        for (int i = 0; i < 11; i++)
            newn[i] = vm_rd8(vm, f.lin + 0x11 + i);
        for (int i = 0; i < 11; i++)
            pat[i] = vm_rd8(vm, f.lin + 1 + i);
        struct vfs_dir d;
        char pattern[MAX_PATH + 4];
        snprintf(pattern, sizeof pattern, "%s%s*", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\");
        int n = 0;
        if (vfs_opendir(pattern, &d) == 0) {
            struct vfs_stat st;
            while (vfs_readdir(&d, &st) == 0) {
                const char *sn = st.short_name[0] ? st.short_name : st.name;
                char n11[11];
                to_fcbname(sn, n11);
                if ((st.attr & (FA_DIR | FA_VOLUME)) || !fcb_match(pat, n11))
                    continue;
                char t11[11];
                for (int i = 0; i < 11; i++)
                    t11[i] = newn[i] == '?' ? n11[i] : newn[i];
                char nm[13];
                int k = 0;
                for (int i = 0; i < 8 && t11[i] != ' '; i++) nm[k++] = t11[i];
                if (t11[8] != ' ') {
                    nm[k++] = '.';
                    for (int i = 8; i < 11 && t11[i] != ' '; i++) nm[k++] = t11[i];
                }
                nm[k] = 0;
                char from[MAX_PATH], to[MAX_PATH];
                const char *sep = dir[strlen(dir) - 1] == '\\' ? "" : "\\";
                snprintf(from, sizeof from, "%s%s%s", dir, sep, sn);
                snprintf(to, sizeof to, "%s%s%s", dir, sep, nm);
                if (vfs_rename(from, to) == 0)
                    n++;
                break;
            }
        }
        (void)b;
        SET_AL(r, n ? 0 : 0xFF);
        return HLE_RET;
    }
    case 0x21:
    case 0x22: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        u32 rec = vm_rd32(vm, f.lin + 0x21);
        if (fcb_recsize(vm, &f) >= 64)
            rec &= 0xFFFFFF;
        vm_wr16(vm, f.lin + 0x0C, rec / 128);
        vm_wr8(vm, f.lin + 0x20, rec % 128);
        u32 done;
        SET_AL(r, fcb_rw(vm, &f, rec, 1, fn == 0x22, &done));
        return HLE_RET;
    }
    case 0x23: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        char nm[20];
        fcb_path(vm, &f, nm, 0);
        e = dos_resolve(vm, nm, path, &isdev, &dev);
        struct vfs_stat st;
        if (e || vfs_stat(path, &st) < 0) {
            SET_AL(r, 0xFF);
            return HLE_RET;
        }
        u32 rs = fcb_recsize(vm, &f);
        vm_wr32(vm, f.lin + 0x21, (st.size + rs - 1) / rs);
        SET_AL(r, 0);
        return HLE_RET;
    }
    case 0x24: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        vm_wr32(vm, f.lin + 0x21, vm_rd16(vm, f.lin + 0x0C) * 128 + vm_rd8(vm, f.lin + 0x20));
        return HLE_RET;
    }
    case 0x27:
    case 0x28: {
        struct fcbref f = fcb_at(vm, LIN(DS(r), DX(r)));
        u32 rec = vm_rd32(vm, f.lin + 0x21);
        if (fcb_recsize(vm, &f) >= 64)
            rec &= 0xFFFFFF;
        u32 done = 0;
        u8 res = 0;
        if (fn == 0x28 && CX(r) == 0) {
            int idx = fcb_sft(vm, &f);
            if (idx >= 0)
                vfs_truncate(vm->dos.sft[idx].f, rec * fcb_recsize(vm, &f));
        } else {
            res = fcb_rw(vm, &f, rec, CX(r), fn == 0x28, &done);
        }
        rec += done;
        vm_wr32(vm, f.lin + 0x21, rec);
        vm_wr16(vm, f.lin + 0x0C, rec / 128);
        vm_wr8(vm, f.lin + 0x20, rec % 128);
        SET_CX(r, done);
        SET_AL(r, res);
        return HLE_RET;
    }
    case 0x29:
        return parse_name(vm, r);
    default:
        *handled = false;
        return HLE_RET;
    }
}
