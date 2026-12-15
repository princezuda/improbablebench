/* NE (New Executable) loader: Win16 programs and DLLs.
 *
 * Every segment is loaded (preload/load-on-call and discardable are
 * treated alike), relocations of every kind are applied (internal
 * references to fixed and moveable entries, imported ordinals and names,
 * OS floating-point fixups, additive and chained), module references are
 * resolved to the built-in modules (built.c) or to NE DLLs loaded from
 * disk, and exported prologs are patched the way Windows did so exported
 * functions find their DGROUP. */
#include "w16.h"

struct module16 *modules;
char w16_task_dir[MAX_PATH];
struct module16 *task_module;
static int load_counter;

#define NE_W(o) (*(u16 *)(m->ne + (o)))
#define NE_B(o) (*(u8 *)(m->ne + (o)))

enum { RT_LOBYTE = 0, RT_SEGMENT = 2, RT_FARPTR = 3, RT_OFFSET = 5, RT_FARPTR48 = 11, RT_OFFSET32 = 13 };
enum { RF_INTERNAL = 0, RF_IMPORDINAL = 1, RF_IMPNAME = 2, RF_OSFIXUP = 3, RF_ADDITIVE = 4 };

static bool name_eq(const char *a, const u8 *pas)   /* C string vs length-prefixed */
{
    int n = pas[0];
    for (int i = 0; i < n; i++) {
        char x = a[i], y = pas[1 + i];
        if (!x)
            return false;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y)
            return false;
    }
    return a[n] == 0;
}

static void base_name(const char *path, char *out, int n)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            b = p + 1;
    int i = 0;
    for (; b[i] && b[i] != '.' && i < n - 1; i++)
        out[i] = (b[i] >= 'a' && b[i] <= 'z') ? b[i] - 32 : b[i];
    out[i] = 0;
}

struct module16 *module_by_name(const char *name)
{
    char bn[16];
    base_name(name, bn, sizeof bn);
    for (struct module16 *m = modules; m; m = m->next)
        if (!w16_stricmp(m->name, bn))
            return m;
    return NULL;
}

struct module16 *module_by_handle(u16 h)
{
    if (!h)
        return task_module;
    for (struct module16 *m = modules; m; m = m->next)
        if (m->hmodule == h || m->hinstance == h || (m->dgroup && m->dgroup == h) || (m->hmodule & ~1) == (h & ~1))
            return m;
    /* a selector inside the module's segments */
    return module_by_sel(h | 1);
}

struct module16 *module_by_sel(u16 sel)
{
    if (!sel)
        return NULL;
    for (struct module16 *m = modules; m; m = m->next) {
        if (m->stubsel == sel || m->hmodule == sel)
            return m;
        for (int i = 0; i < m->nseg; i++)
            if (m->seg[i].sel == sel)
                return m;
    }
    return NULL;
}

/* ------------------------------------------------------------------ file */
static u8 *read_file(const char *path, u32 *size)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == 0xFFFFFFFF || sz < 0x40 || sz > 64 * 1024 * 1024) {
        CloseHandle(f);
        return NULL;
    }
    u8 *buf = HeapAlloc(GetProcessHeap(), 0, sz + 16);
    DWORD got = 0;
    if (!buf || !ReadFile(f, buf, sz, &got, NULL) || got != sz) {
        CloseHandle(f);
        if (buf)
            HeapFree(GetProcessHeap(), 0, buf);
        return NULL;
    }
    CloseHandle(f);
    memset(buf + sz, 0, 16);
    *size = sz;
    return buf;
}

static bool exists(const char *p)
{
    return GetFileAttributesA(p) != 0xFFFFFFFF;
}

static bool find_module_file(const char *name, char *out)
{
    bool has_path = w16_strchr(name, '\\') || w16_strchr(name, ':') || w16_strchr(name, '/');
    bool has_ext = false;
    const char *dot = w16_strrchr(name, '.');
    const char *sl = w16_strrchr(name, '\\');
    if (dot && (!sl || dot > sl))
        has_ext = true;
    char cand[MAX_PATH];
    const char *exts[] = { "", ".DLL", ".EXE", ".DRV" };
    if (has_path) {
        for (int e = 0; e < 4; e++) {
            if (e && has_ext)
                break;
            rtl_snprintf(cand, sizeof cand, "%s%s", name, exts[e]);
            if (exists(cand)) {
                w16_strncpy(out, cand, MAX_PATH);
                return true;
            }
        }
        return false;
    }
    char dirs[5][MAX_PATH];
    int nd = 0;
    if (w16_task_dir[0])
        w16_strncpy(dirs[nd++], w16_task_dir, MAX_PATH);
    GetCurrentDirectoryA(MAX_PATH, dirs[nd++]);
    sys_dirs(dirs[nd], dirs[nd + 1]);
    nd += 2;
    for (int d = 0; d < nd; d++)
        for (int e = 0; e < 4; e++) {
            if (e && has_ext)
                break;
            rtl_snprintf(cand, sizeof cand, "%s\\%s%s", dirs[d], name, exts[e]);
            if (exists(cand)) {
                w16_strncpy(out, cand, MAX_PATH);
                return true;
            }
        }
    return false;
}

/* ------------------------------------------------------------------ entries */
static void parse_entries(struct module16 *m)
{
    u8 *p = m->ne + NE_W(0x04);
    u8 *end = p + NE_W(0x06);
    int cap = 64, n = 0;
    struct entry16 *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof *e);
    while (p < end || (NE_W(0x06) == 0 && p[0])) {
        u8 count = p[0];
        if (!count)
            break;
        u8 type = p[1];
        p += 2;
        for (int i = 0; i < count; i++) {
            if (n >= cap) {
                cap *= 2;
                e = HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, e, cap * sizeof *e);
            }
            struct entry16 *x = &e[n++];
            if (type == 0) {
                x->seg = 0;                         /* unused ordinal */
            } else if (type == 0xFF) {
                x->flags = p[0];
                x->seg = p[3];                      /* p[1..2] = INT 3Fh */
                x->off = *(u16 *)(p + 4);
                p += 6;
            } else {
                x->flags = p[0];
                x->seg = type;                      /* 0xFE: constant */
                x->off = *(u16 *)(p + 1);
                p += 3;
            }
        }
        if (p - m->ne > 0x10000)
            break;
    }
    m->entries = e;
    m->nentries = n;
}

static SEGPTR builtin_entry(struct module16 *m, u16 ord, bool *isconst, u32 *val);

SEGPTR module_entry(struct module16 *m, u16 ord)
{
    if (m->bi) {
        bool c;
        u32 v;
        return builtin_entry(m, ord, &c, &v);
    }
    if (!ord || ord > m->nentries)
        return 0;
    struct entry16 *e = &m->entries[ord - 1];
    if (!e->seg)
        return 0;
    if (e->seg == 0xFE)
        return e->off;
    if (e->seg > m->nseg)
        return 0;
    return MAKESEG(m->seg[e->seg - 1].sel, e->off);
}

static int ordinal_by_name(struct module16 *m, const char *name)
{
    /* resident names, then non-resident names (in the file) */
    u8 *p = m->ne + NE_W(0x26);
    p += 1 + p[0] + 2;                              /* skip the module name */
    for (int guard = 0; p[0] && guard < 10000; guard++) {
        if (name_eq(name, p))
            return *(u16 *)(p + 1 + p[0]);
        p += 1 + p[0] + 2;
    }
    u32 nr = *(u32 *)(m->ne + 0x2C);
    u16 nrsize = NE_W(0x20);
    if (nr && nr + nrsize <= m->fsize) {
        p = m->file + nr;
        u8 *end = p + nrsize;
        p += 1 + p[0] + 2;
        while (p < end && p[0]) {
            if (name_eq(name, p))
                return *(u16 *)(p + 1 + p[0]);
            p += 1 + p[0] + 2;
        }
    }
    return 0;
}

int builtin_ordinal_by_name(struct module16 *m, const char *name);

SEGPTR module_proc_by_name(struct module16 *m, const char *name)
{
    if (m->bi) {
        int o = builtin_ordinal_by_name(m, name);
        return o ? module_entry(m, o) : 0;
    }
    int o = ordinal_by_name(m, name);
    return o ? module_entry(m, o) : 0;
}

/* ------------------------------------------------------------------ built-in modules */
static SEGPTR builtin_entry(struct module16 *m, u16 ord, bool *isconst, u32 *val)
{
    *isconst = false;
    const struct builtin16 *bi = m->bi;
    for (int i = 0; i < bi->napis; i++)
        if (bi->apis[i].ord == ord && (bi->apis[i].flags & AF_VAR)) {
            *isconst = true;
            *val = bi->apis[i].fn(NULL, NULL);
            return *val;
        }
    if (ord > bi->maxord)
        return MAKESEG(m->stubsel, 0);            /* ordinal 0 stub: logs and returns 0 */
    return MAKESEG(m->stubsel, ord * 14);
}

int builtin_ordinal_by_name(struct module16 *m, const char *name)
{
    for (int i = 0; i < m->bi->napis; i++)
        if (!w16_stricmp(m->bi->apis[i].name, name))
            return m->bi->apis[i].ord;
    return 0;
}

static bool builtin_is_const(struct module16 *m, u16 ord, u32 *val)
{
    bool c = false;
    builtin_entry(m, ord, &c, val);
    return c;
}

/* fake module database so GetModuleHandle/"NE" checks work */
static u16 make_moddb(const u8 *ne, u32 len, const char *name)
{
    u8 tmp[64];
    if (!ne) {
        memset(tmp, 0, sizeof tmp);
        tmp[0] = 'N';
        tmp[1] = 'E';
        ne = tmp;
        len = sizeof tmp;
    }
    if (len > 0xFFF0)
        len = 0xFFF0;
    u16 sel = alloc_segment(len + 16, false, 0);
    if (!sel)
        return 0;
    memcpy(sel_lin(sel), ne, len);
    (void)name;
    return sel;
}

static struct module16 *builtin_module(const char *bn)
{
    const char *alias = bn;
    if (!w16_stricmp(bn, "KRNL386") || !w16_stricmp(bn, "KRNL286") || !w16_stricmp(bn, "KERNEL32"))
        alias = "KERNEL";
    if (!w16_stricmp(bn, "WING32"))
        alias = "WING";
    for (int i = 0; i < nbuiltin_modules; i++) {
        const struct builtin16 *bi = &builtin_modules[i];
        if (w16_stricmp(bi->name, alias))
            continue;
        struct module16 *m = module_by_name(bi->name);
        if (m) {
            m->refs++;
            return m;
        }
        m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *m);
        w16_strncpy(m->name, bi->name, sizeof m->name);
        rtl_snprintf(m->path, sizeof m->path, "C:\\WINDOWS\\SYSTEM\\%s.%s", bi->name,
                     !w16_stricmp(bi->name, "KERNEL") || !w16_stricmp(bi->name, "USER") || !w16_stricmp(bi->name, "GDI")
                         ? "EXE" : !w16_stricmp(bi->name, "KEYBOARD") || !w16_stricmp(bi->name, "SOUND") ? "DRV" : "DLL");
        m->bi = bi;
        m->dll = true;
        m->refs = 1;
        m->initialized = true;
        /* the entry stubs: push dword id; jmp far 001B:w16_entry32 */
        u32 size = (bi->maxord + 1) * 14;
        m->stubsel = alloc_segment(size, true, 0);
        set_segment_code(m->stubsel, false);
        u8 *s = sel_lin(m->stubsel);
        for (int o = 0; o <= bi->maxord; o++) {
            u8 *p = s + o * 14;
            u32 id = ((u32)(i + 1) << 16) | o;
            p[0] = 0x66;
            p[1] = 0x68;
            *(u32 *)(p + 2) = id;
            p[6] = 0x66;
            p[7] = 0xEA;
            *(u32 *)(p + 8) = (u32)w16_entry32;
            *(u16 *)(p + 12) = 0x1B;
        }
        set_segment_code(m->stubsel, true);
        m->hmodule = make_moddb(NULL, 0, bi->name);
        /* USER and GDI have a DGROUP on Windows; programs sometimes ask for it */
        m->hinstance = m->hmodule;
        m->load_order = ++load_counter;
        m->next = modules;
        modules = m;
        return m;
    }
    return NULL;
}

/* ------------------------------------------------------------------ segments and relocations */
static bool load_segment(struct module16 *m, int i)
{
    struct seg16 *s = &m->seg[i];
    u8 *e = m->ne + NE_W(0x22) + i * 8;
    u16 sector = *(u16 *)e, flen = *(u16 *)(e + 2), flags = *(u16 *)(e + 4), minalloc = *(u16 *)(e + 6);
    u32 shift = NE_W(0x32);
    if (!shift)
        shift = 9;
    s->flags = flags;
    s->foff = (u32)sector << shift;
    s->flen = sector ? (flen ? flen : 0x10000) : 0;
    s->minalloc = minalloc ? minalloc : 0x10000;
    u32 size = s->minalloc;
    if (s->flen > size)
        size = s->flen;
    bool data = (flags & 7) == 1;
    bool dgroup = (i + 1) == NE_W(0x0E);
    if (dgroup) {
        u32 extra = NE_W(0x10);
        if (NE_W(0x1A) == NE_W(0x0E) && NE_W(0x18) == 0)
            extra += NE_W(0x12);
        size += extra;
        if (size > 0x10000)
            size = 0x10000;
    }
    s->sel = alloc_segment(size, false, 0);
    if (!s->sel)
        return false;
    u8 *dst = sel_lin(s->sel);
    if (s->flen) {
        if (s->foff + s->flen > m->fsize) {
            w16_log("WIN16: %s segment %d extends past the end of the file", m->name, i + 1);
            return false;
        }
        const u8 *src = m->file + s->foff;
        if (flags & 0x0008) {
            /* iterated data: {WORD count, WORD len, BYTE data[len]}* */
            const u8 *p = src, *end = src + s->flen;
            u32 o = 0;
            while (p + 4 <= end) {
                u16 cnt = *(u16 *)p, len = *(u16 *)(p + 2);
                p += 4;
                if (p + len > end)
                    break;
                for (u16 k = 0; k < cnt && o + len <= size; k++, o += len)
                    memcpy(dst + o, p, len);
                p += len;
            }
        } else {
            memcpy(dst, src, s->flen > size ? size : s->flen);
        }
    }
    (void)data;
    return true;
}

static bool resolve_target(struct module16 *m, const u8 *r, u32 *seg_out, u32 *off_out, bool *is_const)
{
    u8 flags = r[1] & 3;
    *is_const = false;
    if (flags == RF_INTERNAL) {
        u8 segnum = r[4];
        if (segnum == 0xFF) {
            u16 ord = *(u16 *)(r + 6);
            if (!ord || ord > m->nentries)
                return false;
            struct entry16 *e = &m->entries[ord - 1];
            if (e->seg == 0xFE) {
                *is_const = true;
                *off_out = e->off;
                *seg_out = e->off;
                return true;
            }
            if (!e->seg || e->seg > m->nseg)
                return false;
            *seg_out = m->seg[e->seg - 1].sel;
            *off_out = e->off;
            return true;
        }
        if (!segnum || segnum > m->nseg)
            return false;
        *seg_out = m->seg[segnum - 1].sel;
        *off_out = *(u16 *)(r + 6);
        return true;
    }
    u16 modidx = *(u16 *)(r + 4);
    if (!modidx || modidx > m->nmodref || !m->modref[modidx - 1])
        return false;
    struct module16 *t = m->modref[modidx - 1];
    SEGPTR p;
    u16 ord;
    if (flags == RF_IMPORDINAL) {
        ord = *(u16 *)(r + 6);
    } else {
        u8 *nm = m->ne + NE_W(0x2A) + *(u16 *)(r + 6);
        char name[256];
        memcpy(name, nm + 1, nm[0]);
        name[nm[0]] = 0;
        ord = t->bi ? builtin_ordinal_by_name(t, name) : ordinal_by_name(t, name);
        if (!ord) {
            w16_log("WIN16: %s imports %s.%s which does not exist", m->name, t->name, name);
            return false;
        }
    }
    if (t->bi) {
        u32 v;
        if (builtin_is_const(t, ord, &v)) {
            *is_const = true;
            *seg_out = v;
            *off_out = v;
            return true;
        }
        p = module_entry(t, ord);
    } else {
        if (ord && ord <= t->nentries && t->entries[ord - 1].seg == 0xFE) {
            *is_const = true;
            *seg_out = *off_out = t->entries[ord - 1].off;
            return true;
        }
        p = module_entry(t, ord);
    }
    if (!p) {
        w16_log("WIN16: %s imports %s.%u which does not exist", m->name, t->name, ord);
        return false;
    }
    *seg_out = SELOF(p);
    *off_out = OFFOF(p);
    return true;
}

/* MS floating point emulator fixups: with a real FPU the INT 34h..3Dh
 * emulator calls become the real instructions */
static void os_fixup(u8 *code, u32 lim, u16 off, u16 type)
{
    static const u16 fi[7] = { 0, 0xFE32, 0x0632, 0x0E32, 0x1632, 0x5C32, 0xA23D };
    static const u16 fj[4] = { 0, 0x4000, 0x8000, 0xC000 };
    if (type < 1 || type > 6 || off + 3u > lim + 1)
        return;
    *(u16 *)(code + off) -= fi[type];
    if (type <= 3)
        *(u16 *)(code + off + 1) -= fj[type];
}

static bool apply_relocs(struct module16 *m, int i)
{
    struct seg16 *s = &m->seg[i];
    if (!(s->flags & 0x0100) || !s->flen)
        return true;
    const u8 *p = m->file + s->foff + s->flen;
    if (p + 2 > m->file + m->fsize)
        return false;
    u16 n = *(u16 *)p;
    p += 2;
    if (p + n * 8 > m->file + m->fsize)
        return false;
    u8 *code = sel_lin(s->sel);
    u32 lim = sel_get_limit(s->sel);
    int bad = 0;
    for (int k = 0; k < n; k++, p += 8) {
        u8 stype = p[0], rflags = p[1];
        u16 off = *(u16 *)(p + 2);
        if ((rflags & 3) == RF_OSFIXUP) {
            os_fixup(code, lim, off, *(u16 *)(p + 4));
            continue;
        }
        u32 tseg = 0, toff = 0;
        bool isconst = false;
        if (!resolve_target(m, p, &tseg, &toff, &isconst)) {
            /* unresolved: point at a stub that reports it when called */
            extern SEGPTR unresolved_stub(struct module16 * m, const u8 *rec);
            SEGPTR st = unresolved_stub(m, p);
            tseg = SELOF(st);
            toff = OFFOF(st);
            bad++;
        }
        bool additive = rflags & RF_ADDITIVE;
        for (int guard = 0; guard < 0x8000; guard++) {
            if (off + 1u > lim)
                break;
            u16 next = *(u16 *)(code + off);
            switch (stype) {
            case RT_LOBYTE:
                if (additive)
                    code[off] += (u8)toff;
                else
                    code[off] = (u8)toff;
                next = 0xFFFF;
                break;
            case RT_SEGMENT:
                if (additive)
                    *(u16 *)(code + off) += (u16)tseg;
                else
                    *(u16 *)(code + off) = (u16)tseg;
                break;
            case RT_FARPTR:
                if (off + 3u > lim)
                    goto done;
                if (additive)
                    *(u16 *)(code + off) += (u16)toff;
                else
                    *(u16 *)(code + off) = (u16)toff;
                *(u16 *)(code + off + 2) = isconst ? 0 : (u16)tseg;
                break;
            case RT_OFFSET:
                if (additive)
                    *(u16 *)(code + off) += (u16)toff;
                else
                    *(u16 *)(code + off) = (u16)toff;
                break;
            case RT_FARPTR48:
                if (off + 5u > lim)
                    goto done;
                if (additive)
                    *(u32 *)(code + off) += toff;
                else
                    *(u32 *)(code + off) = toff;
                *(u16 *)(code + off + 4) = (u16)tseg;
                break;
            case RT_OFFSET32:
                if (off + 3u > lim)
                    goto done;
                if (additive)
                    *(u32 *)(code + off) += toff;
                else
                    *(u32 *)(code + off) = toff;
                break;
            default:
                w16_log("WIN16: %s segment %d: unknown relocation type %u", m->name, i + 1, stype);
                goto done;
            }
            if (additive || next == 0xFFFF || next == off)
                break;
            off = next;
        }
    done:;
    }
    if (bad)
        w16_log("WIN16: %s segment %d: %d unresolved relocations", m->name, i + 1, bad);
    return true;
}

/* exported far functions start with "push ds; pop ax; nop" (or "mov ax,ds;
 * nop"): a DLL's become "mov ax, DGROUP", a program's become nops (the
 * caller or the instance thunk loads AX), as the Windows loader did */
static void patch_prologs(struct module16 *m)
{
    for (int k = 0; k < m->nentries; k++) {
        struct entry16 *e = &m->entries[k];
        if (!e->seg || e->seg == 0xFE || e->seg > m->nseg || !(e->flags & 1))
            continue;
        struct seg16 *s = &m->seg[e->seg - 1];
        if ((s->flags & 7) != 0)
            continue;
        u8 *c = sel_lin(s->sel);
        if (e->off + 3u > sel_get_limit(s->sel))
            continue;
        u8 *p = c + e->off;
        bool std = (p[0] == 0x1E && p[1] == 0x58 && p[2] == 0x90) || (p[0] == 0x8C && p[1] == 0xD8 && p[2] == 0x90);
        if (!std)
            continue;
        if (m->dll && m->dgroup) {
            p[0] = 0xB8;
            *(u16 *)(p + 1) = m->dgroup;
        } else if (!m->dll) {
            p[0] = p[1] = p[2] = 0x90;
        }
    }
}

void module_free(struct module16 *m)
{
    if (!m || --m->refs > 0)
        return;
    if (m->bi)
        return;                         /* built-ins stay */
    if (m->dll && m->initialized && !task.dead) {
        SEGPTR wep = module_proc_by_name(m, "WEP");
        if (wep) {
            u16 arg = 0;                /* WEP_FREE_DLL */
            call16_proc(wep, &arg, 1);
        }
    }
    for (int i = 0; i < m->nmodref; i++)
        if (m->modref[i])
            module_free(m->modref[i]);
    for (int i = 0; i < m->nseg; i++)
        if (m->seg[i].sel)
            GlobalFree16(m->seg[i].sel);
    if (m->hmodule)
        GlobalFree16(m->hmodule);
    struct module16 **pp = &modules;
    while (*pp && *pp != m)
        pp = &(*pp)->next;
    if (*pp)
        *pp = m->next;
    HeapFree(GetProcessHeap(), 0, m->file);
    HeapFree(GetProcessHeap(), 0, m->seg);
    HeapFree(GetProcessHeap(), 0, m->modref);
    HeapFree(GetProcessHeap(), 0, m->entries);
    HeapFree(GetProcessHeap(), 0, m);
}

static void init_heap_and_instance(struct module16 *m)
{
    if (!m->dgroup)
        return;
    u8 *d = sel_lin(m->dgroup);
    int di = NE_W(0x0E) - 1;
    u32 datasize = m->seg[di].minalloc;
    if (m->seg[di].flen > datasize)
        datasize = m->seg[di].flen;
    u32 stack = 0;
    if (NE_W(0x1A) == NE_W(0x0E) && NE_W(0x18) == 0)
        stack = NE_W(0x12);
    u32 heap_start = datasize + stack;
    u32 heap = NE_W(0x10);
    if (heap && heap_start + 64 < 0x10000) {
        u32 end = heap_start + heap;
        if (end > 0xFFF0)
            end = 0xFFF0;
        if (end < heap_start + 64)
            end = heap_start + 64;
        if (!LocalInit16(m->dgroup, (u16)heap_start, (u16)(end - 1)))
            w16_log("WIN16: %s: cannot create the local heap", m->name);
    }
    (void)d;
}

struct module16 *module_load(const char *name, int *err)
{
    *err = 0;
    char bn[16];
    base_name(name, bn, sizeof bn);
    bool has_path = w16_strchr(name, '\\') || w16_strchr(name, ':');
    struct module16 *m = module_by_name(bn);
    if (m) {
        m->refs++;
        return m;
    }
    if (!has_path) {
        m = builtin_module(bn);
        if (m)
            return m;
    }
    char path[MAX_PATH];
    if (!find_module_file(name, path)) {
        /* a module we implement ourselves, asked for with a path */
        m = builtin_module(bn);
        if (m)
            return m;
        *err = 2;
        return NULL;
    }
    u32 fsize = 0;
    u8 *file = read_file(path, &fsize);
    if (!file) {
        *err = 2;
        return NULL;
    }
    u32 lfanew = *(u32 *)(file + 0x3C);
    if (file[0] != 'M' || file[1] != 'Z' || lfanew + 0x40 > fsize || file[lfanew] != 'N' || file[lfanew + 1] != 'E') {
        HeapFree(GetProcessHeap(), 0, file);
        *err = 11;          /* ERROR_BAD_FORMAT */
        return NULL;
    }
    m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *m);
    m->file = file;
    m->fsize = fsize;
    m->ne = file + lfanew;
    w16_strncpy(m->path, path, sizeof m->path);
    m->neflags = NE_W(0x0C);
    m->dll = (m->neflags & 0x8000) != 0;
    m->heap = NE_W(0x10);
    m->stack = NE_W(0x12);
    if (m->neflags & 0x0800) {
        w16_log("WIN16: %s is a self-loading application, which is not supported", path);
        HeapFree(GetProcessHeap(), 0, file);
        HeapFree(GetProcessHeap(), 0, m);
        *err = 11;
        return NULL;
    }
    u8 *rn = m->ne + NE_W(0x26);
    int nl = rn[0] < 15 ? rn[0] : 15;
    for (int i = 0; i < nl; i++)
        m->name[i] = (rn[1 + i] >= 'a' && rn[1 + i] <= 'z') ? rn[1 + i] - 32 : rn[1 + i];
    m->name[nl] = 0;
    if (!m->name[0])
        w16_strncpy(m->name, bn, sizeof m->name);
    m->refs = 1;
    m->load_order = ++load_counter;
    m->next = modules;
    modules = m;

    /* module database: a copy of the header area */
    u32 dblen = fsize - lfanew;
    u32 nrtab = *(u32 *)(m->ne + 0x2C);
    if (nrtab > lfanew && nrtab - lfanew < dblen)
        dblen = nrtab - lfanew;
    m->hmodule = make_moddb(m->ne, dblen > 0x8000 ? 0x8000 : dblen, m->name);

    m->nseg = NE_W(0x1C);
    m->seg = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (m->nseg + 1) * sizeof *m->seg);
    parse_entries(m);
    for (int i = 0; i < m->nseg; i++)
        if (!load_segment(m, i)) {
            w16_log("WIN16: %s: cannot load segment %d", m->name, i + 1);
            *err = 8;
            module_free(m);
            return NULL;
        }
    if (NE_W(0x0E) && NE_W(0x0E) <= m->nseg)
        m->dgroup = m->seg[NE_W(0x0E) - 1].sel;
    m->hinstance = m->dgroup ? m->dgroup : m->hmodule;

    m->nmodref = NE_W(0x1E);
    m->modref = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (m->nmodref + 1) * sizeof(void *));
    for (int i = 0; i < m->nmodref; i++) {
        u16 o = *(u16 *)(m->ne + NE_W(0x28) + i * 2);
        u8 *nm = m->ne + NE_W(0x2A) + o;
        char mn[64];
        int l = nm[0] < 63 ? nm[0] : 63;
        memcpy(mn, nm + 1, l);
        mn[l] = 0;
        int e2 = 0;
        m->modref[i] = module_load(mn, &e2);
        if (!m->modref[i])
            w16_log("WIN16: %s needs module %s, which cannot be loaded (error %d)", m->name, mn, e2);
    }
    for (int i = 0; i < m->nseg; i++)
        apply_relocs(m, i);
    patch_prologs(m);
    for (int i = 0; i < m->nseg; i++)
        if ((m->seg[i].flags & 7) == 0)
            set_segment_code(m->seg[i].sel, true);
    init_heap_and_instance(m);
    w16_log("WIN16: loaded %s (%s) %d segments, %d entries, DGROUP %04x", m->name, m->path, m->nseg, m->nentries,
            m->dgroup);
    if (m->dll && !module_init_dll(m)) {
        w16_log("WIN16: %s: LibMain failed", m->name);
        *err = 1157;        /* ERROR_DLL_INIT_FAILED */
        m->refs = 1;
        module_free(m);
        return NULL;
    }
    return m;
}

bool module_init_dll(struct module16 *m)
{
    if (m->initialized || m->bi)
        return true;
    m->initialized = true;
    u16 ip = NE_W(0x14), cs = NE_W(0x16);
    if (!cs || cs > m->nseg)
        return true;                    /* no LibMain */
    struct regs16 r;
    memset(&r, 0, sizeof r);
    r.ds = r.ax = m->dgroup;
    r.di = m->hinstance;
    r.cx = m->heap;
    r.es = 0;
    r.si = 0;
    /* LibMain(hInst, wDataSeg, cbHeap, lpCmdLine) - Pascal, 10 bytes */
    u16 args[5] = { m->hinstance, m->dgroup, m->heap, 0, 0 };
    u32 ret = call16(MAKESEG(m->seg[cs - 1].sel, ip), &r, args, 5);
    return (ret & 0xFFFF) != 0;
}

void modules_exit(void)
{
    /* WEP for DLLs, most recently loaded first */
    for (;;) {
        struct module16 *best = NULL;
        for (struct module16 *m = modules; m; m = m->next)
            if (m->dll && !m->bi && m->initialized && (!best || m->load_order > best->load_order))
                best = m;
        if (!best)
            break;
        best->initialized = false;
        SEGPTR wep = task.dead ? 0 : module_proc_by_name(best, "WEP");
        if (wep) {
            u16 arg = 1;                /* WEP_SYSTEM_EXIT */
            call16_proc(wep, &arg, 1);
        }
    }
}

/* ------------------------------------------------------------------ resources */
static bool res_match(struct module16 *m, u8 *rt, u16 id, const char *want)
{
    if (IS_INTRES(want))
        return (id & 0x8000) && (id & 0x7FFF) == (u16)(u32)want;
    if (want[0] == '#') {
        u16 v = 0;
        for (const char *p = want + 1; *p >= '0' && *p <= '9'; p++)
            v = v * 10 + (*p - '0');
        return (id & 0x8000) && (id & 0x7FFF) == v;
    }
    if (id & 0x8000)
        return false;
    return name_eq(want, rt + id);
}

bool res_find(struct module16 *m, const char *type, const char *name, struct res16 *out)
{
    if (!m || m->bi || !NE_W(0x24) || NE_W(0x24) == NE_W(0x26))
        return false;
    u8 *rt = m->ne + NE_W(0x24);
    u16 shift = *(u16 *)rt;
    u8 *p = rt + 2;
    for (int guard = 0; guard < 1000; guard++) {
        u16 tid = *(u16 *)p;
        if (!tid)
            break;
        u16 count = *(u16 *)(p + 2);
        u8 *ni = p + 8;
        if (res_match(m, rt, tid, type)) {
            for (int k = 0; k < count; k++, ni += 12) {
                u16 rid = *(u16 *)(ni + 6);
                if (res_match(m, rt, rid, name)) {
                    out->type = tid;
                    out->id = rid;
                    out->off = (u32) * (u16 *)ni << shift;
                    out->len = (u32) * (u16 *)(ni + 2) << shift;
                    out->flags = *(u16 *)(ni + 4);
                    if (out->off + out->len > m->fsize) {
                        if (out->off >= m->fsize)
                            return false;
                        out->len = m->fsize - out->off;
                    }
                    return true;
                }
            }
        }
        p = ni + count * 12;
    }
    return false;
}

void *res_data(struct module16 *m, const char *type, const char *name, u32 *len)
{
    struct res16 r;
    if (!res_find(m, type, name, &r))
        return NULL;
    if (len)
        *len = r.len;
    return m->file + r.off;
}

u16 res_load(struct module16 *m, const struct res16 *r)
{
    u16 h = GlobalAlloc16(GM_MOVEABLE, r->len ? r->len : 1, m->hinstance);
    if (!h)
        return 0;
    memcpy(sel_lin(h | 1), m->file + r->off, r->len);
    return h;
}

const char *res_name16(SEGPTR p, char *buf, int n)
{
    if (!SELOF(p))
        return RES_INT(OFFOF(p));
    const char *s = MapSL(p);
    if (!s)
        return RES_INT(0);
    w16_strncpy(buf, s, n);
    return buf;
}
