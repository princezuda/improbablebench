/*
 * Portable Executable loader.
 *
 * An image is assembled in a kernel buffer (headers + sections), relocated if
 * it cannot sit at its preferred base, has its imports bound, and is then
 * copied into the target address space in one pass. KERNEL32, USER32 and
 * GDI32 (and anything else flagged shared) live once in the shared arena like
 * Windows 95's system DLLs; every other DLL gets a private copy per process.
 *
 * Imports that name a function no DLL exports are bound to a small stub that
 * logs the missing API and returns 0, so an application that merely links to
 * something unimplemented still starts, and FAULT.LOG says what it wanted.
 */
#include "kernel.h"
#include "proc.h"
#include "fs.h"
#include "infsys.h"

struct list shared_modules = LIST_INIT(shared_modules);
int vm_map_image_pages(struct process *p, u32 base, u32 size, bool shared_arena);
int vm_write_remote(struct process *p, u32 va, const void *src, u32 n);
int vm_read_remote(struct process *p, u32 va, void *dst, u32 n);
extern struct process shared_space;

#define DIR_EXPORT 0
#define DIR_IMPORT 1
#define DIR_RESOURCE 2
#define DIR_RELOC 5
#define DIR_TLS 9

struct exports {
    u32 base_ordinal;
    u32 nfuncs, nnames;
    u32 *funcs;             /* rva by ordinal - base */
    char **names;           /* sorted by name */
    u16 *name_ord;          /* index into funcs */
    u32 dir_rva, dir_size;
    char **forwarders;      /* per function, forwarder string or NULL */
};

static const char *shared_dlls[] = { "KERNEL32.DLL", "GDI32.DLL", "USER32.DLL", NULL };

static bool is_shared_name(const char *n)
{
    for (int i = 0; shared_dlls[i]; i++)
        if (!stricmp(n, shared_dlls[i]))
            return true;
    return false;
}

static const char *basename(const char *p)
{
    const char *b = strrchr(p, '\\');
    return b ? b + 1 : p;
}

static bool name_eq_module(const char *want, const char *have)
{
    /* "kernel32" matches "KERNEL32.DLL" */
    if (!stricmp(want, have))
        return true;
    u32 wl = strlen(want);
    if (!strchr(want, '.') && !strnicmp(want, have, wl) && !stricmp(have + wl, ".DLL"))
        return true;
    return false;
}

struct module *module_find(struct process *p, const char *name)
{
    const char *b = basename(name);
    struct list *it;
    if (p) {
        list_for_each(it, &p->modules) {
            struct module *m = container_of(it, struct module, link);
            if (name_eq_module(b, m->name))
                return m;
        }
    }
    list_for_each(it, &shared_modules) {
        struct module *m = container_of(it, struct module, link);
        if (name_eq_module(b, m->name))
            return m;
    }
    return NULL;
}

static void free_exports(struct exports *e);

static bool has_nul(const u8 *p, u32 n)
{
    for (u32 i = 0; i < n; i++)
        if (!p[i])
            return true;
    return false;
}

/* a string inside the image, cut at the image's end if it is not terminated */
static char *bounded_strdup(const u8 *img, u32 size, u32 off)
{
    u32 n = 0;
    while (off + n < size && img[off + n] && n < 255)
        n++;
    char *d = kmalloc(n + 1);
    if (d) {
        memcpy(d, img + off, n);
        d[n] = 0;
    }
    return d;
}

static struct exports *parse_exports(const u8 *img, u32 size, u32 dir_rva, u32 dir_size)
{
    if (!dir_rva || (u64)dir_rva + 40 > size)
        return NULL;
    const u32 *ed = (const u32 *)(img + dir_rva);
    struct exports *e = kzalloc(sizeof *e);
    if (!e)
        return NULL;
    e->base_ordinal = ed[4];
    e->nfuncs = ed[5];
    e->nnames = ed[6];
    u32 af = ed[7], an = ed[8], ao = ed[9];
    e->dir_rva = dir_rva;
    e->dir_size = dir_size;
    if (e->nfuncs > 65536 || e->nnames > 65536 || (u64)af + e->nfuncs * 4 > size ||
        (u64)an + e->nnames * 4 > size || (u64)ao + e->nnames * 2 > size) {
        kfree(e);
        return NULL;
    }
    /* a malformed image must cost an error, never a kernel fault: every
     * allocation is checked and every string is bounded by the image */
    u32 nf = e->nfuncs, nn = e->nnames;
    e->nfuncs = e->nnames = 0;      /* free_exports frees only what was filled */
    e->funcs = kmalloc(nf * 4 + 4);
    e->forwarders = kzalloc(nf * sizeof(char *) + 4);
    e->names = kzalloc(nn * sizeof(char *) + 4);
    e->name_ord = kmalloc(nn * 2 + 2);
    if (!e->funcs || !e->forwarders || !e->names || !e->name_ord) {
        free_exports(e);
        return NULL;
    }
    memcpy(e->funcs, img + af, nf * 4);
    e->nfuncs = nf;
    for (u32 i = 0; i < nf; i++) {
        u32 rva = e->funcs[i];
        if (rva >= dir_rva && (u64)rva < (u64)dir_rva + dir_size && rva < size)
            e->forwarders[i] = bounded_strdup(img, size, rva);
    }
    e->nnames = nn;
    for (u32 i = 0; i < nn; i++) {
        u32 nr = ((const u32 *)(img + an))[i];
        e->names[i] = nr < size ? bounded_strdup(img, size, nr) : kstrdup("?");
        e->name_ord[i] = ((const u16 *)(img + ao))[i];
    }
    return e;
}

static void free_exports(struct exports *e);

/* a module of a process that is going away: the export table is a tree of
 * allocations (name strings, name and ordinal arrays, functions,
 * forwarders), not one block */
void module_free(struct module *m)
{
    free_exports(m->exports);
    m->exports = NULL;
    kfree(m);
}

static void free_exports(struct exports *e)
{
    if (!e)
        return;
    for (u32 i = 0; e->names && i < e->nnames; i++)
        kfree(e->names[i]);
    for (u32 i = 0; e->forwarders && i < e->nfuncs; i++)
        kfree(e->forwarders[i]);
    kfree(e->names);
    kfree(e->name_ord);
    kfree(e->funcs);
    kfree(e->forwarders);
    kfree(e);
}

static struct module *load_module(struct process *p, const char *name, const char *exedir, int depth);

/* resolve name or ordinal to an absolute address; follows forwarders */
static u32 export_lookup(struct process *p, struct module *m, const char *name, u32 ordinal, int depth)
{
    struct exports *e = m->exports;
    if (!e || depth > 8)
        return 0;
    int idx = -1;
    if (name) {
        /* names are sorted: binary search, then linear fallback */
        int lo = 0, hi = (int)e->nnames - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            int c = strcmp(name, e->names[mid]);
            if (!c) {
                idx = e->name_ord[mid];
                break;
            }
            if (c < 0)
                hi = mid - 1;
            else
                lo = mid + 1;
        }
        if (idx < 0)
            for (u32 i = 0; i < e->nnames; i++)
                if (!strcmp(name, e->names[i])) {
                    idx = e->name_ord[i];
                    break;
                }
    } else {
        idx = (int)(ordinal - e->base_ordinal);
    }
    if (idx < 0 || (u32)idx >= e->nfuncs || !e->funcs[idx])
        return 0;
    if (e->forwarders[idx]) {
        char dll[64];
        const char *fw = e->forwarders[idx];
        const char *dot = strchr(fw, '.');
        if (!dot || dot - fw >= 60)
            return 0;
        memcpy(dll, fw, dot - fw);
        strcpy(dll + (dot - fw), ".DLL");
        struct module *t = load_module(p, dll, NULL, depth + 1);
        if (!t)
            return 0;
        if (t != m && (!m->shared || t->shared)) {   /* a shared module cannot point at per-process ones */
            int have = 0;
            for (int i = 0; i < m->nfwdeps; i++)
                have |= m->fwdeps[i] == t;
            if (!have && m->nfwdeps < 8)
                m->fwdeps[m->nfwdeps++] = t;
        }
        if (dot[1] == '#')
            return export_lookup(p, t, NULL, atoi(dot + 2), depth + 1);
        return export_lookup(p, t, dot + 1, 0, depth + 1);
    }
    return m->base + e->funcs[idx];
}

u32 module_proc_address(struct process *p, struct module *m, const char *name, u32 ordinal)
{
    return export_lookup(p, m, name, ordinal, 0);
}

bool module_export_near(struct module *m, u32 addr, char *buf, size_t n)
{
    struct exports *e = m->exports;
    if (!e)
        return false;
    u32 rva = addr - m->base, best = 0;
    int bi = -1;
    for (u32 i = 0; i < e->nnames; i++) {
        u32 f = e->funcs[e->name_ord[i]];
        if (f <= rva && f >= best) {
            best = f;
            bi = i;
        }
    }
    if (bi < 0 || rva - best > 0x10000)
        return false;
    snprintf(buf, n, "%s+0x%x", e->names[bi], rva - best);
    return true;
}

/* ------------------------------------------------------------------ stubs */
struct stubpage {
    u32 base;
    u32 used;
};

static u32 missing_stub(struct process *p, struct stubpage *sp, const char *dll, const char *fn, u32 ord)
{
    char label[96];
    if (fn)
        snprintf(label, sizeof label, "%s!%s", dll, fn);
    else
        snprintf(label, sizeof label, "%s!#%u", dll, ord);
    klog(LOG_FAULT, "loader: %s imports %s, which is not implemented; bound to a logging stub", p->name, label);
    u32 need = 16 + strlen(label) + 1;
    if (!sp->base || sp->used + need > PAGE_SIZE) {
        sp->base = vm_alloc(p, 0, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        sp->used = 0;
        if (!sp->base)
            return 0;
    }
    u32 at = sp->base + sp->used;
    u32 str = at + 16;
    /* mov eax, SYS_UNIMPL ; mov edx, str ; int 2Eh ; ret */
    u8 code[16] = { 0xB8, 0, 0, 0, 0, 0xBA, 0, 0, 0, 0, 0xCD, 0x2E, 0xC3, 0x90, 0x90, 0x90 };
    u32 num = SYS_MAX - 1;
    memcpy(code + 1, &num, 4);
    memcpy(code + 6, &str, 4);
    vm_write_remote(p, at, code, 16);
    vm_write_remote(p, str, label, strlen(label) + 1);
    sp->used += ALIGN_UP(need, 16);
    return at;
}

/* ------------------------------------------------------------------ loading */
static int find_dll(const char *name, const char *exedir, char *out)
{
    const char *dirs[5];
    int nd = 0;
    if (exedir)
        dirs[nd++] = exedir;
    dirs[nd++] = "C:\\INFINITY\\SYSTEM";
    dirs[nd++] = "C:\\INFINITY";
    dirs[nd++] = "C:\\INFINITY\\DESKTOP\\WINAPPS";   /* the desktop's winapps folder */
    struct vfs_stat st;
    if (strchr(name, '\\') || strchr(name, ':')) {
        if (vfs_stat(name, &st) == 0) {
            vfs_normalize(name, NULL, out);
            return 0;
        }
        name = basename(name);
    }
    char nm[80];
    strlcpy(nm, name, sizeof nm);
    if (!strchr(nm, '.'))
        strlcat(nm, ".DLL", sizeof nm);
    for (int i = 0; i < nd; i++) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\%s", dirs[i], nm);
        if (vfs_stat(path, &st) == 0 && !st.is_dir) {
            vfs_normalize(path, NULL, out);
            return 0;
        }
    }
    return -ERROR_FILE_NOT_FOUND;
}

struct pe_info {
    u32 nt;             /* offset of PE header */
    u32 nsec;
    u32 opt;            /* offset of optional header */
    u32 sec;            /* offset of section table */
    u32 image_base, image_size, headers_size, entry, subsystem;
    u32 stack_reserve, stack_commit;
    u32 dirs_rva[16], dirs_size[16];
    u16 characteristics;
};

static int parse_headers(const u8 *f, u32 len, struct pe_info *pi)
{
    if (len < 0x40 || f[0] != 'M' || f[1] != 'Z')
        return -ERROR_BAD_FORMAT_PE;
    u32 nt = *(const u32 *)(f + 0x3C);
    if ((u64)nt + 0xF8 > len || memcmp(f + nt, "PE\0\0", 4))
        return -ERROR_BAD_FORMAT_PE;
    const u8 *coff = f + nt + 4;
    if (*(const u16 *)coff != 0x14C)
        return -ERROR_BAD_FORMAT_PE;
    pi->nt = nt;
    pi->nsec = *(const u16 *)(coff + 2);
    pi->characteristics = *(const u16 *)(coff + 18);
    u16 optsz = *(const u16 *)(coff + 16);
    pi->opt = nt + 24;
    pi->sec = pi->opt + optsz;
    if ((u64)pi->opt + 96 + 16 * 8 > len)
        return -ERROR_BAD_FORMAT_PE;
    const u8 *o = f + pi->opt;
    if (*(const u16 *)o != 0x10B)
        return -ERROR_BAD_FORMAT_PE;
    pi->entry = *(const u32 *)(o + 16);
    pi->image_base = *(const u32 *)(o + 28);
    pi->image_size = *(const u32 *)(o + 56);
    pi->headers_size = *(const u32 *)(o + 60);
    pi->subsystem = *(const u16 *)(o + 68);
    pi->stack_reserve = *(const u32 *)(o + 72);
    pi->stack_commit = *(const u32 *)(o + 76);
    u32 ndirs = *(const u32 *)(o + 92);
    for (u32 i = 0; i < 16; i++) {
        pi->dirs_rva[i] = i < ndirs ? *(const u32 *)(o + 96 + i * 8) : 0;
        pi->dirs_size[i] = i < ndirs ? *(const u32 *)(o + 100 + i * 8) : 0;
    }
    if ((u64)pi->sec + (u64)pi->nsec * 40 > len || !pi->image_size || pi->image_size > 256 * 1024 * 1024 ||
        ndirs > 16 + 0x10000)
        return -ERROR_BAD_FORMAT_PE;
    return 0;
}

static int build_image(const u8 *f, u32 len, struct pe_info *pi, u8 **out)
{
    u32 size = ALIGN_UP(pi->image_size, PAGE_SIZE);
    u8 *img = vmalloc(size);
    if (!img)
        return -ERROR_NOT_ENOUGH_MEMORY;
    memset(img, 0, size);
    memcpy(img, f, MIN(MIN(pi->headers_size, len), size));
    for (u32 i = 0; i < pi->nsec; i++) {
        const u8 *s = f + pi->sec + i * 40;
        u32 vsize = *(const u32 *)(s + 8), va = *(const u32 *)(s + 12);
        u32 rawsz = *(const u32 *)(s + 16), rawptr = *(const u32 *)(s + 20);
        u32 n = rawsz;
        if (vsize && n > vsize)
            n = vsize;
        if (rawptr >= len)
            n = 0;
        else if ((u64)rawptr + n > len)
            n = len - rawptr;
        if (va >= size)
            continue;
        if ((u64)va + n > size)
            n = size - va;
        memcpy(img + va, f + rawptr, n);
    }
    *out = img;
    return 0;
}

static int relocate(u8 *img, struct pe_info *pi, u32 newbase)
{
    s32 delta = (s32)(newbase - pi->image_base);
    if (!delta)
        return 0;
    u32 rva = pi->dirs_rva[DIR_RELOC], sz = pi->dirs_size[DIR_RELOC];
    if (!rva || !sz)
        return -ERROR_BAD_FORMAT_PE;    /* relocations stripped */
    u32 size = ALIGN_UP(pi->image_size, PAGE_SIZE);
    if (rva >= size || sz > size - rva)
        return -ERROR_BAD_FORMAT_PE;    /* the directory lies outside the image */
    u32 off = 0;
    while (off + 8 <= sz) {
        u32 page = *(u32 *)(img + rva + off), bsz = *(u32 *)(img + rva + off + 4);
        if (bsz < 8 || bsz > sz - off)
            break;
        u16 *e = (u16 *)(img + rva + off + 8);
        for (u32 i = 0; i < (bsz - 8) / 2; i++) {
            u32 type = e[i] >> 12, at = page + (e[i] & 0xFFF);
            if ((u64)at + 4 > size)
                continue;
            switch (type) {
            case 0:
                break;
            case 3:
                *(u32 *)(img + at) += delta;
                break;
            case 1:
                *(u16 *)(img + at) += (u16)(delta >> 16);
                break;
            case 2:
                *(u16 *)(img + at) += (u16)delta;
                break;
            case 4: {
                /* HIGHADJ: next entry holds the low half */
                if (i + 1 >= (bsz - 8) / 2)
                    break;
                u32 v = (*(u16 *)(img + at) << 16) + (s16)e[i + 1] + delta + 0x8000;
                *(u16 *)(img + at) = (u16)(v >> 16);
                i++;
                break;
            }
            default:
                break;
            }
        }
        off += bsz;
    }
    return 0;
}

static int bind_imports(struct process *p, u8 *img, struct pe_info *pi, u32 base, const char *exedir, int depth,
                        struct stubpage *stubs, const char *selfname)
{
    u32 rva = pi->dirs_rva[DIR_IMPORT];
    u32 size = ALIGN_UP(pi->image_size, PAGE_SIZE);
    if (!rva)
        return 0;
    for (u32 d = rva; (u64)d + 20 <= size; d += 20) {
        u32 *desc = (u32 *)(img + d);
        u32 oft = desc[0], namerva = desc[3], ft = desc[4];
        if (!namerva && !ft)
            break;
        if (namerva >= size || ft >= size || (oft && oft >= size))
            return -ERROR_BAD_FORMAT_PE;
        if (!has_nul(img + namerva, size - namerva))
            return -ERROR_BAD_FORMAT_PE;    /* the DLL name runs off the image */
        const char *dll = (const char *)img + namerva;
        struct module *m = load_module(p, dll, exedir, depth + 1);
        if (!m) {
            klog(LOG_FAULT, "loader: %s needs %s, which could not be found or loaded", selfname, dll);
            return -ERROR_DLL_NOT_FOUND;
        }
        u32 *lookup = (u32 *)(img + (oft ? oft : ft));
        u32 *iat = (u32 *)(img + ft);
        /* both tables stay inside the image: the IAT is written to */
        for (u32 i = 0; (u8 *)&lookup[i] + 4 <= img + size && (u8 *)&iat[i] + 4 <= img + size && lookup[i]; i++) {
            u32 addr;
            const char *fn = NULL;
            u32 ord = 0;
            if (lookup[i] & 0x80000000u)
                ord = lookup[i] & 0xFFFF;
            else if ((lookup[i] & 0x7FFFFFFF) + 2 < size &&
                     has_nul(img + (lookup[i] & 0x7FFFFFFF) + 2, size - (lookup[i] & 0x7FFFFFFF) - 2))
                fn = (const char *)img + (lookup[i] & 0x7FFFFFFF) + 2;
            else
                return -ERROR_BAD_FORMAT_PE;
            addr = export_lookup(p, m, fn, ord, 0);
            if (!addr)
                addr = missing_stub(p, stubs, m->name, fn, ord);
            iat[i] = addr;
        }
    }
    (void)base;
    return 0;
}

/* page protections from the section table: code and constant data become
 * read-only once the image is in place (imports and relocations were
 * applied to the copy before it went in), writable sections stay writable */
static void apply_section_prot(struct process *p, const u8 *img, struct pe_info *pi, u32 base, u32 size,
                               bool shared)
{
    u32 npages = size / PAGE_SIZE;
    u8 *prot = kzalloc(npages ? npages : 1);
    if (!prot)
        return;
    if ((u64)pi->sec + (u64)pi->nsec * 40 > size) {
        kfree(prot);
        return;
    }
    for (u32 i = 0; i < pi->nsec; i++) {
        const u8 *sh = img + pi->sec + i * 40;
        u32 vsize = *(const u32 *)(sh + 8), va = *(const u32 *)(sh + 12), raw = *(const u32 *)(sh + 16);
        u32 ch = *(const u32 *)(sh + 36);
        u32 len = vsize ? vsize : raw;
        if (va >= size || !len)
            continue;
        if (len > size - va)
            len = size - va;
        u8 bits = ((ch & 0x80000000u) ? 1 : 0) | ((ch & 0x20000020u) ? 2 : 0);
        for (u32 pg = va / PAGE_SIZE; pg < npages && pg * PAGE_SIZE < va + len; pg++)
            prot[pg] |= bits;
    }
    vm_set_image_prot(p, base, npages, prot, shared);
    kfree(prot);
}

static void upper(char *s)
{
    for (; *s; s++)
        *s = toupper(*s);
}

static struct module *load_image(struct process *p, const char *path, bool is_exe, const char *exedir, int depth,
                                 int *err)
{
    void *data;
    u32 len;
    *err = vfs_read_file(path, &data, &len);
    if (*err < 0)
        return NULL;
    struct pe_info pi;
    memset(&pi, 0, sizeof pi);
    if ((*err = parse_headers(data, len, &pi)) < 0) {
        kfree(data);
        return NULL;
    }
    bool isdll = (pi.characteristics & 0x2000) != 0;
    bool shared = isdll && is_shared_name(basename(path));
    u32 size = ALIGN_UP(pi.image_size, PAGE_SIZE);
    u8 *img;
    if ((*err = build_image(data, len, &pi, &img)) < 0) {
        kfree(data);
        return NULL;
    }
    kfree(data);
    /* choose an address */
    struct process *space = shared ? &shared_space : p;
    u32 base = pi.image_base;
    bool ok = (base & 0xFFFF) == 0 && (shared ? (base >= SHARED_BASE && base + size <= SHARED_END)
                                             : (base >= 0x10000 && base + size <= USER_END));
    if (ok && vm_map_image_pages(p, base, size, shared) == 0) {
        /* mapped at the preferred base */
    } else {
        base = shared ? vm_find_free(space, size, 0xB0000000u, 0xBFF00000u)
                      : vm_find_free(space, size, isdll ? 0x10000000u : 0x00400000u, 0x7FF00000u);
        if (!base || relocate(img, &pi, base) < 0 || vm_map_image_pages(p, base, size, shared) < 0) {
            klog(LOG_FAULT, "loader: cannot place %s (preferred base %08x, %s)", path, pi.image_base,
                 pi.dirs_rva[DIR_RELOC] ? "relocatable" : "no relocations");
            vfree(img);
            *err = -ERROR_NOT_ENOUGH_MEMORY;
            return NULL;
        }
        klog(LOG_APP, "loader: %s relocated from %08x to %08x", basename(path), pi.image_base, base);
    }
    struct module *m = kzalloc(sizeof *m);
    strlcpy(m->path, path, sizeof m->path);
    strlcpy(m->name, basename(path), sizeof m->name);
    upper(m->name);
    m->base = base;
    m->size = size;
    m->entry = pi.entry ? base + pi.entry : 0;
    m->is_dll = isdll;
    m->shared = shared;
    m->refs = 1;
    m->tls_index = pi.dirs_rva[DIR_TLS] ? base + pi.dirs_rva[DIR_TLS] : 0;
    m->exports = parse_exports(img, size, pi.dirs_rva[DIR_EXPORT], pi.dirs_size[DIR_EXPORT]);
    /* register before binding so circular imports terminate */
    list_add_tail(shared ? &shared_modules : &p->modules, &m->link);
    struct stubpage stubs = { 0, 0 };
    *err = bind_imports(p, img, &pi, base, exedir, depth, &stubs, m->name);
    if (*err < 0) {
        list_del(&m->link);
        free_exports(m->exports);
        kfree(m);
        vfree(img);
        return NULL;
    }
    /* copy into the address space */
    if (shared) {
        memcpy((void *)base, img, size);
    } else {
        vm_write_remote(p, base, img, size);
    }
    apply_section_prot(p, img, &pi, base, size, shared);
    vfree(img);
    klog(LOG_APP, "loader: %s at %08x-%08x entry %08x%s", m->name, base, base + size, m->entry,
         shared ? " (shared)" : "");
    (void)is_exe;
    return m;
}

static struct module *load_module(struct process *p, const char *name, const char *exedir, int depth)
{
    if (depth > 24)
        return NULL;
    struct module *m = module_find(p, name);
    if (m)
        return m;
    char path[MAX_PATH];
    if (find_dll(name, exedir, path) < 0)
        return NULL;
    int err;
    return load_image(p, path, false, exedir, depth, &err);
}

/* dependency-first initialisation order */
static void init_order(struct process *p, struct module *m, struct module **out, int *n, int max, int depth)
{
    for (int i = 0; i < *n; i++)
        if (out[i] == m)
            return;
    if (depth > 32 || *n >= max)
        return;
    /* walk this module's import table in memory */
    u32 base = m->base;
    u8 hdr[1024];
    if (vm_read_remote(p, base, hdr, sizeof hdr) == 0 && hdr[0] == 'M') {
        u32 nt = *(u32 *)(hdr + 0x3C);
        if ((u64)nt + 0x100 <= sizeof hdr) {
            u32 imp = *(u32 *)(hdr + nt + 24 + 96 + 8);
            for (u32 d = imp; imp && d < m->size; d += 20) {
                u32 desc[5];
                if (vm_read_remote(p, base + d, desc, 20) < 0 || (!desc[3] && !desc[4]))
                    break;
                char dll[64];
                memset(dll, 0, sizeof dll);
                vm_read_remote(p, base + desc[3], dll, 63);
                struct module *dm = module_find(p, dll);
                if (dm && dm != m)
                    init_order(p, dm, out, n, max, depth + 1);
            }
        }
    }
    /* a DLL reached only through an export forwarder still initialises first */
    for (int i = 0; i < m->nfwdeps; i++)
        if (m->fwdeps[i] != m)
            init_order(p, m->fwdeps[i], out, n, max, depth + 1);
    for (int i = 0; i < *n; i++)
        if (out[i] == m)
            return;
    if (*n < max)
        out[(*n)++] = m;
}

static u32 alloc_teb(struct process *p, struct thread *t, u32 stack_top, u32 stack_base)
{
    /* TEBs of threads that ended are released, so their slots come back:
     * search down from the top instead of only ever moving downwards */
    u32 teb = INF_TEB_TOP;
    bool got = false;
    for (int tries = 0; tries < 8192 && teb > 0x00400000u; tries++, teb -= PAGE_SIZE) {
        /* vm_alloc checks the range under the VM lock; a used page just fails */
        if (vm_alloc(p, teb, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT | 0x40000000u, PAGE_READWRITE)) {
            got = true;
            break;
        }
    }
    if (!got)
        return 0;
    p->teb_next = teb - PAGE_SIZE;
    u32 w[16];
    memset(w, 0, sizeof w);
    w[0] = 0xFFFFFFFF;          /* SEH chain end */
    w[1] = stack_top;
    w[2] = stack_base;
    w[6] = teb;                 /* self */
    w[8] = p->pid;
    w[9] = t ? t->tid : 0;
    w[12] = INF_PEB_ADDR;
    vm_write_remote(p, teb, w, sizeof w);
    return teb;
}

struct thread *thread_create_frame(struct process *p, const struct regs *frame, int prio, bool suspended,
                                   const char *name);

/* create a Win32 thread with its own stack and TEB; starts at `entry` with
 * `args` pushed (stdcall style) */
struct thread *win32_thread_create(struct process *p, u32 entry, const u32 *args, int nargs, u32 stack_size,
                                   bool suspended)
{
    if (stack_size < 64 * 1024)
        stack_size = 64 * 1024;
    if (stack_size > 64 * 1024 * 1024)
        stack_size = 64 * 1024 * 1024;
    stack_size = ALIGN_UP(stack_size, 0x10000);
    if (p->nthreads >= PROC_MAX_THREADS || thread_count_all() >= SYS_MAX_THREADS) {
        klog(LOG_FAULT, "%s: thread quota reached (%d in the process), CreateThread refused", p->name, p->nthreads);
        return NULL;
    }
    /* the stack is reserved whole; only the top is committed, the rest
     * commits itself as the thread goes deeper (vm_fault) */
    u32 stack = vm_alloc(p, 0, stack_size, MEM_RESERVE, PAGE_READWRITE);
    if (!stack)
        return NULL;
    u32 commit = MIN(stack_size - PAGE_SIZE, 64u * 1024);
    if (!vm_alloc(p, stack + stack_size - commit, commit, MEM_COMMIT, PAGE_READWRITE)) {
        vm_free(p, stack, 0, 0x8000);
        return NULL;
    }
    vm_mark_stack(p, stack);
    u32 top = stack + stack_size - 16;
    u32 frame[8];
    frame[0] = 0;               /* return address: thread must not return */
    for (int i = 0; i < nargs && i < 7; i++)
        frame[1 + i] = args[i];
    top -= 4 * (nargs + 1);
    vm_write_remote(p, top, frame, 4 * (nargs + 1));
    struct regs r;
    memset(&r, 0, sizeof r);
    r.cs = SEL_UCODE;
    r.ds = r.es = r.gs = SEL_UDATA;
    r.fs = SEL_TEB;
    r.ss = SEL_UDATA;
    r.useresp = top;
    r.eip = entry;
    r.eflags = 0x202;
    u32 teb = alloc_teb(p, NULL, stack + stack_size, stack);
    if (!teb) {
        klog(LOG_FAULT, "%s: no address space left for a thread environment block", p->name);
        vm_free(p, stack, 0, 0x8000);
        return NULL;
    }
    struct thread *t = thread_create_frame(p, &r, 8 + (p->priority_class == 0x80 ? 5 : 0), true, p->name);
    if (!t) {
        vm_free(p, teb, 0, 0x8000);
        vm_free(p, stack, 0, 0x8000);
        return NULL;
    }
    t->ustack = stack;
    t->teb = teb;
    t->fs_base = teb;
    u32 tid = t->tid;
    vm_write_remote(p, teb + 9 * 4, &tid, 4);   /* TEB thread id, now that there is one */
    if (!suspended)
        thread_resume(t);
    return t;
}

int pe_load_shared_dll(const char *path)
{
    int err;
    struct module *m = load_image(kernel_process, path, false, NULL, 0, &err);
    return m ? 0 : err;
}

void shared_modules_init(void)
{
    for (int i = 0; shared_dlls[i]; i++) {
        char path[MAX_PATH];
        snprintf(path, sizeof path, "C:\\INFINITY\\SYSTEM\\%s", shared_dlls[i]);
        struct vfs_stat st;
        if (module_find(NULL, shared_dlls[i]) || vfs_stat(path, &st) < 0)
            continue;
        int r = pe_load_shared_dll(path);
        if (r < 0)
            klog(LOG_FAULT, "cannot load shared system DLL %s: error %d", path, -r);
    }
}

static u32 build_env(struct process *p, const char *env, u32 envlen)
{
    static const char defenv[] = "COMSPEC=C:\\INFINITY\\PROMPT.EXE\0PATH=C:\\INFINITY;C:\\INFINITY\\SYSTEM;"
                                 "C:\\INFINITY\\COMMAND;C:\\APPS\0PROMPT=$p$g\0TEMP=C:\\INFINITY\\TEMP\0"
                                 "TMP=C:\\INFINITY\\TEMP\0windir=C:\\INFINITY\0winbootdir=C:\\INFINITY\0"
                                 "BLASTER=A220 I5 D1 H5 T6\0\0";
    if (!env) {
        env = defenv;
        envlen = sizeof defenv;
    }
    u32 a = vm_alloc(p, 0, ALIGN_UP(envlen, PAGE_SIZE), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (a)
        vm_write_remote(p, a, env, envlen);
    return a;
}


__attribute__((weak)) void console_process_created(struct process *p, u32 flags) { (void)p; (void)flags; }

int pe_create_process(const char *path, const char *cmdline, u32 flags, const char *cwd, const char *env,
                      u32 envlen, u32 show, u32 parent, struct process **out, u32 *main_tid)
{
    char norm[MAX_PATH];
    int r = vfs_normalize(path, NULL, norm);
    if (r < 0)
        return r;
    /* peek at the header to route DOS / Win16 programs elsewhere */
    struct file *f;
    if ((r = vfs_open(norm, O_READ, &f)) < 0)
        return r;
    u8 hdr[0x40];
    u32 lfanew = 0;
    u8 sig[4] = { 0 };
    int n = vfs_read(f, hdr, sizeof hdr);
    if (n >= 0x40 && hdr[0] == 'M' && hdr[1] == 'Z') {
        lfanew = *(u32 *)(hdr + 0x3C);
        /* e_lfarlc >= 0x40 marks a "new" executable */
        if (*(u16 *)(hdr + 0x18) >= 0x40 && lfanew && lfanew < f->size) {
            vfs_seek(f, lfanew, SEEK_SET);
            vfs_read(f, sig, 4);
        }
    }
    vfs_close(f);
    if (n < 2 || !((hdr[0] == 'M' && hdr[1] == 'Z') || (hdr[0] == 'Z' && hdr[1] == 'M'))) {
        /* a .COM file is a flat image with no header at all: the DOS machine runs it */
        size_t nl = strlen(norm);
        if (nl > 4 && !stricmp(norm + nl - 4, ".COM"))
            return -ERROR_DOS_APP;
        return -ERROR_BAD_FORMAT_PE;
    }
    if (sig[0] == 'N' && sig[1] == 'E')
        return -ERROR_WIN16_APP;
    if (memcmp(sig, "PE\0\0", 4))
        return -ERROR_DOS_APP;

    const char *bn = basename(norm);
    struct process *p = proc_create(bn, PROC_WIN32);
    if (!p)
        return -ERROR_NOT_ENOUGH_MEMORY;
    strlcpy(p->path, norm, sizeof p->path);
    p->parent_pid = parent;
    p->show_cmd = show;
    char exedir[MAX_PATH];
    strlcpy(exedir, norm, sizeof exedir);
    char *sl = strrchr(exedir, '\\');
    if (sl)
        *(sl == exedir + 2 ? sl + 1 : sl) = 0;

    int err;
    struct module *exe = load_image(p, norm, true, exedir, 0, &err);
    if (!exe) {
        proc_discard(p);
        return err;
    }
    /* kernel32 is always present so the runtime can start */
    struct module *k32 = load_module(p, "KERNEL32.DLL", exedir, 1);
    if (!k32) {
        proc_discard(p);
        return -ERROR_DLL_NOT_FOUND;
    }
    u32 startup = export_lookup(p, k32, "InfProcessStartup", 0, 0);
    if (!startup) {
        klog(LOG_FAULT, "KERNEL32.DLL has no InfProcessStartup");
        proc_discard(p);
        return -ERROR_BAD_FORMAT_PE;
    }
    p->image_base = exe->base;

    /* initialisation order: every DLL before the modules that import it */
    struct module *order[32];
    int norder = 0;
    init_order(p, exe, order, &norder, 32, 0);

    /* PEB */
    if (!vm_alloc(p, INF_PEB_ADDR, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
        proc_discard(p);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    struct inf_peb *peb = kzalloc(sizeof *peb);
    peb->image_base = exe->base;
    peb->magic = PEB_MAGIC;
    peb->pid = p->pid;
    peb->parent_pid = parent;
    peb->exe_entry = exe->entry;
    {
        u8 h[0x200];
        vm_read_remote(p, exe->base, h, sizeof h);
        u32 nt = *(u32 *)(h + 0x3C);
        peb->subsystem = (u64)nt + 0x5C + 24 < sizeof h ? *(u16 *)(h + nt + 24 + 68) : 2;
        p->subsystem = peb->subsystem;
    }
    int k = 0;
    for (int i = 0; i < norder && k < 32; i++) {
        struct module *m = order[i];
        if (m == exe)
            continue;
        peb->init[k].base = m->base;
        peb->init[k].entry = m->entry;
        peb->init[k].flags = 1 | (m->shared ? 2 : 0) | (m->tls_index ? 4 : 0);
        peb->init[k].tls_dir = m->tls_index;
        k++;
    }
    if (exe->tls_index && k < 32) {
        peb->init[k].base = exe->base;
        peb->init[k].entry = 0;
        peb->init[k].flags = 4;
        peb->init[k].tls_dir = exe->tls_index;
        k++;
    }
    peb->ninit = k;
    peb->init_list = INF_PEB_ADDR + offsetof(struct inf_peb, init);
    char cl[1024];
    if (cmdline && *cmdline)
        strlcpy(cl, cmdline, sizeof cl);
    else if (strchr(norm, ' '))
        snprintf(cl, sizeof cl, "\"%s\"", norm);
    else
        strlcpy(cl, norm, sizeof cl);
    strlcpy(peb->cmdline_buf, cl, sizeof peb->cmdline_buf);
    strlcpy(p->cmdline, cl, sizeof p->cmdline);
    strlcpy(peb->image_path_buf, norm, sizeof peb->image_path_buf);
    char cw[MAX_PATH];
    if (cwd && *cwd)
        vfs_normalize(cwd, NULL, cw);
    else
        strlcpy(cw, exedir, sizeof cw);
    strlcpy(peb->cwd_buf, cw, sizeof peb->cwd_buf);
    strlcpy(p->curdir, cw, sizeof p->curdir);
    peb->cmdline = INF_PEB_ADDR + offsetof(struct inf_peb, cmdline_buf);
    peb->image_path = INF_PEB_ADDR + offsetof(struct inf_peb, image_path_buf);
    peb->cwd = INF_PEB_ADDR + offsetof(struct inf_peb, cwd_buf);
    peb->env = build_env(p, env, envlen);
    peb->show_cmd = show;
    peb->std_in = peb->std_out = peb->std_err = 0;
    vm_write_remote(p, INF_PEB_ADDR, peb, sizeof *peb);
    kfree(peb);
    p->peb = INF_PEB_ADDR;
    /* console: share the creator's, get a new one or none; std handle inheritance */
    console_process_created(p, flags);

    /* main thread */
    u32 reserve = 0;
    {
        u8 h[0x200];
        vm_read_remote(p, exe->base, h, sizeof h);
        u32 nt = *(u32 *)(h + 0x3C);
        if ((u64)nt + 24 + 76 < sizeof h)
            reserve = *(u32 *)(h + nt + 24 + 72);
    }
    if (reserve < 256 * 1024)
        reserve = 1024 * 1024;
    if (reserve > 64 * 1024 * 1024)
        reserve = 64 * 1024 * 1024;
    struct thread *t = win32_thread_create(p, startup, NULL, 0, reserve, true);
    if (!t) {
        proc_discard(p);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    klog(LOG_APP, "process %u created: %s \"%s\" (%s subsystem, %d DLLs to initialise)", p->pid, norm, cl,
         p->subsystem == 3 ? "console" : "GUI", k);
    if (out)
        *out = p;
    if (main_tid)
        *main_tid = t->tid;
    if (!(flags & 4))       /* CREATE_SUSPENDED */
        thread_resume(t);
    return 0;
}

/* LoadLibrary at run time: load and report modules still to initialise */
int pe_load_library(struct process *p, const char *name, u32 *base, struct inf_init_entry *newmods, int max,
                    int *nnew)
{
    *nnew = 0;
    struct module *m = module_find(p, name);
    if (m) {
        m->refs++;
        *base = m->base;
        return 0;
    }
    /* remember what was loaded before */
    struct module *before[64];
    int nb = 0;
    struct list *it;
    list_for_each(it, &p->modules) {
        if (nb < 64)
            before[nb++] = container_of(it, struct module, link);
    }
    char exedir[MAX_PATH];
    strlcpy(exedir, p->path, sizeof exedir);
    char *sl = strrchr(exedir, '\\');
    if (sl)
        *sl = 0;
    char path[MAX_PATH];
    if (find_dll(name, exedir, path) < 0) {
        /* a plain relative path from the current directory */
        char cand[MAX_PATH];
        if (vfs_normalize(name, p->curdir, cand) < 0 || find_dll(cand, NULL, path) < 0)
            return -ERROR_MOD_NOT_FOUND;
    }
    int err;
    m = load_image(p, path, false, exedir, 0, &err);
    if (!m)
        return err;
    *base = m->base;
    struct module *order[32];
    int n = 0;
    init_order(p, m, order, &n, 32, 0);
    for (int i = 0; i < n && *nnew < max; i++) {
        bool old = false;
        for (int k = 0; k < nb; k++)
            if (before[k] == order[i])
                old = true;
        if (old || order[i]->shared)
            continue;
        newmods[*nnew].base = order[i]->base;
        newmods[*nnew].entry = order[i]->entry;
        newmods[*nnew].flags = 1 | (order[i]->tls_index ? 4 : 0);
        newmods[*nnew].tls_dir = order[i]->tls_index;
        (*nnew)++;
    }
    return 0;
}

int pe_load_process(const char *path, const char *cmdline, u32 flags, struct process **out, u32 *main_tid)
{
    return pe_create_process(path, cmdline, flags, NULL, NULL, 0, 1, 0, out, main_tid);
}
