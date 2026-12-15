/*
 * DOS memory and processes: the MCB chain (INT 21h 48h/49h/4Ah/58h), the
 * program segment prefix, environments, EXEC (load and run .COM and MZ
 * .EXE files, load-only, overlays), termination and TSRs.
 *
 * The data structures live in the VM's memory in their documented DOS
 * layouts, so programs that walk the arena, read their PSP or patch the
 * environment see what they would under MS-DOS.
 */
#include "vm.h"

#define SYSVARS 0x0100              /* offset of the list of lists in DOS_SEG */
#define MCB_MAX_WALK 8192

/* ------------------------------------------------------------------ MCB helpers */
static u8 mt(struct vm *vm, u16 s) { return vm_rd8(vm, LIN(s, 0)); }
static u16 mo(struct vm *vm, u16 s) { return vm_rd16(vm, LIN(s, 1)); }
static u16 ms(struct vm *vm, u16 s) { return vm_rd16(vm, LIN(s, 3)); }

static void mset(struct vm *vm, u16 s, u8 type, u16 owner, u16 size)
{
    vm_wr8(vm, LIN(s, 0), type);
    vm_wr16(vm, LIN(s, 1), owner);
    vm_wr16(vm, LIN(s, 3), size);
}

static void mname(struct vm *vm, u16 s, const char *name)
{
    for (int i = 0; i < 8; i++) {
        char c = *name ? *name++ : 0;
        vm_wr8(vm, LIN(s, 8 + i), (u8)c);
    }
}

static u16 first_mcb(struct vm *vm) { return vm_rd16(vm, LIN(DOS_SEG, SYSVARS - 2)); }

void dos_set_error(struct vm *vm, u16 code)
{
    vm->dos.err = code;
    vm->dos.err_class = code == 8 ? 1 : code == 2 || code == 3 || code == 18 ? 8 : code == 5 ? 3 : 7;
    vm->dos.err_action = code == 8 ? 5 : 3;
    vm->dos.err_locus = code == 8 ? 5 : 2;
}

/* merge a free block with the free blocks that follow it */
static void coalesce(struct vm *vm, u16 s)
{
    for (int g = 0; g < MCB_MAX_WALK && mt(vm, s) == 'M'; g++) {
        u16 n = s + ms(vm, s) + 1;
        if ((mt(vm, n) != 'M' && mt(vm, n) != 'Z') || mo(vm, n))
            break;
        mset(vm, s, mt(vm, n), 0, ms(vm, s) + ms(vm, n) + 1);
    }
}

static int alloc_in_chain(struct vm *vm, u16 start, u16 paras, u16 owner, int fit, u16 *seg, u16 *largest)
{
    u16 best = 0, bestsz = 0xFFFF, big = 0;
    u16 s = start;
    for (int g = 0; g < MCB_MAX_WALK; g++) {
        u8 t = mt(vm, s);
        if (t != 'M' && t != 'Z')
            return 7;
        if (!mo(vm, s)) {
            coalesce(vm, s);
            t = mt(vm, s);
            u16 sz = ms(vm, s);
            if (sz > big)
                big = sz;
            if (sz >= paras) {
                if (fit == 0) {
                    best = s;
                    break;
                }
                if (fit == 1 && sz < bestsz) {
                    best = s;
                    bestsz = sz;
                }
                if (fit == 2)
                    best = s;
            }
        }
        if (t == 'Z')
            break;
        s = s + ms(vm, s) + 1;
    }
    if (!best) {
        *largest = big;
        return 8;
    }
    u16 sz = ms(vm, best);
    u8 t = mt(vm, best);
    if (fit == 2 && sz > paras) {
        /* last fit: take the top of the block */
        u16 ns = best + sz - paras;
        mset(vm, best, 'M', 0, sz - paras - 1);
        mset(vm, ns, t, owner, paras);
        mname(vm, ns, "");
        *seg = ns + 1;
        return 0;
    }
    if (sz > paras) {
        u16 ns = best + paras + 1;
        mset(vm, ns, t, 0, sz - paras - 1);
        mname(vm, ns, "");
        t = 'M';
    }
    mset(vm, best, t, owner, paras);
    mname(vm, best, "");
    *seg = best + 1;
    return 0;
}

int dos_umb_alloc(struct vm *vm, u16 paras, u16 *seg, u16 *largest)
{
    u16 l = 0;
    int e = alloc_in_chain(vm, UMB_SEG, paras, vm->dos.psp ? vm->dos.psp : 8, 1, seg, &l);
    if (largest)
        *largest = l;
    return e;
}

int dos_umb_free(struct vm *vm, u16 seg)
{
    if (seg <= UMB_SEG || seg >= UMB_SEG + UMB_PARAS)
        return 9;
    return dos_mcb_free(vm, seg);
}

u32 dos_umb_free_paras(struct vm *vm)
{
    u16 s = UMB_SEG, big = 0;
    for (int g = 0; g < MCB_MAX_WALK; g++) {
        u8 t = mt(vm, s);
        if (t != 'M' && t != 'Z')
            break;
        if (!mo(vm, s)) {
            coalesce(vm, s);
            if (ms(vm, s) > big)
                big = ms(vm, s);
        }
        if (mt(vm, s) == 'Z')
            break;
        s += ms(vm, s) + 1;
    }
    return big;
}

int dos_mcb_alloc(struct vm *vm, u16 paras, u16 owner, u16 *seg, u16 *largest)
{
    u8 st = vm->dos.strategy;
    int fit = st & 3;
    if (fit == 3)
        fit = 0;
    u16 l1 = 0, l2 = 0;
    int e;
    if ((st & 0xC0) && vm->dos.umb_link) {
        e = alloc_in_chain(vm, UMB_SEG, paras, owner, fit, seg, &l2);
        if (!e || (st & 0x80)) {
            if (e && largest)
                *largest = l2;
            return e;
        }
    }
    e = alloc_in_chain(vm, first_mcb(vm), paras, owner, fit, seg, &l1);
    if (e && largest)
        *largest = MAX(l1, l2);
    return e;
}

int dos_mcb_free(struct vm *vm, u16 seg)
{
    u16 m = seg - 1;
    u8 t = mt(vm, m);
    if (t != 'M' && t != 'Z')
        return 9;
    vm_wr16(vm, LIN(m, 1), 0);
    return 0;
}

int dos_mcb_resize(struct vm *vm, u16 seg, u16 paras, u16 *largest)
{
    u16 m = seg - 1;
    u8 t = mt(vm, m);
    if (t != 'M' && t != 'Z')
        return 9;
    u16 sz = ms(vm, m);
    if (paras <= sz) {
        if (paras < sz) {
            u16 ns = m + paras + 1;
            mset(vm, ns, t, 0, sz - paras - 1);
            mname(vm, ns, "");
            mset(vm, m, 'M', mo(vm, m), paras);
            coalesce(vm, ns);
        }
        return 0;
    }
    /* grow into the free blocks that follow */
    u16 owner = mo(vm, m);
    vm_wr16(vm, LIN(m, 1), 0);
    coalesce(vm, m);
    vm_wr16(vm, LIN(m, 1), owner);
    sz = ms(vm, m);
    t = mt(vm, m);
    if (paras > sz) {
        if (largest)
            *largest = sz;
        return 8;
    }
    if (paras < sz) {
        u16 ns = m + paras + 1;
        mset(vm, ns, t, 0, sz - paras - 1);
        mname(vm, ns, "");
        mset(vm, m, 'M', owner, paras);
    }
    return 0;
}

void dos_mcb_free_owner(struct vm *vm, u16 owner)
{
    u16 starts[2] = { first_mcb(vm), UMB_SEG };
    for (int c = 0; c < 2; c++) {
        u16 s = starts[c];
        for (int g = 0; g < MCB_MAX_WALK; g++) {
            u8 t = mt(vm, s);
            if (t != 'M' && t != 'Z')
                break;
            if (mo(vm, s) == owner)
                vm_wr16(vm, LIN(s, 1), 0);
            if (t == 'Z')
                break;
            s += ms(vm, s) + 1;
        }
    }
}

static u16 largest_free(struct vm *vm)
{
    u16 s = first_mcb(vm), big = 0;
    for (int g = 0; g < MCB_MAX_WALK; g++) {
        u8 t = mt(vm, s);
        if (t != 'M' && t != 'Z')
            break;
        if (!mo(vm, s)) {
            coalesce(vm, s);
            t = mt(vm, s);
            if (ms(vm, s) > big)
                big = ms(vm, s);
        }
        if (t == 'Z')
            break;
        s += ms(vm, s) + 1;
    }
    return big;
}

/* ------------------------------------------------------------------ environment */
static u32 env_len(struct vm *vm, u16 seg)
{
    /* strings up to the double NUL */
    u32 lin = LIN(seg, 0);
    for (u32 i = 0; i < 32768; i++)
        if (vm_rd8(vm, lin + i) == 0 && (i == 0 || vm_rd8(vm, lin + i + 1) == 0))
            return i == 0 ? 1 : i + 2;
    return 0;
}

static int make_env(struct vm *vm, u16 src_seg, const char *progpath, u16 owner, u16 *out)
{
    u32 len = src_seg ? env_len(vm, src_seg) : 0;
    u32 plen = strlen(progpath) + 1;
    u32 total = len + 2 + plen;
    u16 paras = (total + 15) >> 4;
    u16 seg, big;
    int e = dos_mcb_alloc(vm, paras, owner, &seg, &big);
    if (e)
        return e;
    u8 *buf = kmalloc(total + 16);
    if (!buf)
        return 8;
    if (len)
        vm_read(vm, LIN(src_seg, 0), buf, len);
    else {
        buf[0] = 0;
        len = 1;
        total = len + 2 + plen;
    }
    buf[len] = 1;
    buf[len + 1] = 0;
    memcpy(buf + len + 2, progpath, plen);
    vm_write(vm, LIN(seg, 0), buf, total);
    kfree(buf);
    *out = seg;
    return 0;
}

/* ------------------------------------------------------------------ PSP */
static void make_psp(struct vm *vm, u16 psp, u16 memend, u16 parent, u16 env)
{
    u8 p[256];
    memset(p, 0, sizeof p);
    p[0] = 0xCD;
    p[1] = 0x20;
    *(u16 *)(p + 2) = memend;
    p[5] = 0x9A;                                        /* CALL FAR to the CP/M entry */
    *(u16 *)(p + 6) = STUB_OFF + SV_CALL5 * 4;
    *(u16 *)(p + 8) = ROM_SEG;
    *(u32 *)(p + 0x0A) = vm_rd32(vm, 0x22 * 4);
    *(u32 *)(p + 0x0E) = vm_rd32(vm, 0x23 * 4);
    *(u32 *)(p + 0x12) = vm_rd32(vm, 0x24 * 4);
    *(u16 *)(p + 0x16) = parent;
    memset(p + 0x18, 0xFF, 20);
    *(u16 *)(p + 0x2C) = env;
    *(u16 *)(p + 0x32) = 20;
    *(u32 *)(p + 0x34) = ((u32)psp << 16) | 0x18;
    *(u32 *)(p + 0x38) = 0xFFFFFFFF;
    *(u16 *)(p + 0x40) = 0x1606;
    p[0x50] = 0xCD;
    p[0x51] = 0x21;
    p[0x52] = 0xCB;
    memset(p + 0x5C + 1, ' ', 11);
    memset(p + 0x6C + 1, ' ', 11);
    p[0x81] = 0x0D;
    vm_write(vm, LIN(psp, 0), p, 256);
}

static void fcb_from_arg(struct vm *vm, u32 dst, const char *s)
{
    u8 f[16];
    memset(f, 0, sizeof f);
    memset(f + 1, ' ', 11);
    while (*s == ' ' || *s == '\t' || *s == ',' || *s == ';' || *s == '=')
        s++;
    if (s[0] && s[1] == ':') {
        f[0] = toupper(s[0]) - 'A' + 1;
        s += 2;
    }
    int i = 0;
    while (*s && *s != '.' && *s != ' ' && *s != '/' && *s != '\\' && i < 8) {
        f[1 + i++] = *s == '*' ? '?' : toupper(*s);
        if (*s == '*')
            while (i < 8) f[1 + i++] = '?';
        s++;
    }
    while (*s && *s != '.' && *s != ' ')
        s++;
    if (*s == '.') {
        s++;
        i = 0;
        while (*s && *s != ' ' && i < 3) {
            f[9 + i++] = *s == '*' ? '?' : toupper(*s);
            if (*s == '*')
                while (i < 3) f[9 + i++] = '?';
            s++;
        }
    }
    vm_write(vm, dst, f, 16);
}

/* ------------------------------------------------------------------ program loading */
struct loaded {
    u16 psp, cs, ip, ss, sp;
};

static int read_program(const char *path, u8 **data, u32 *len)
{
    void *d;
    int r = vfs_read_file(path, &d, len);
    if (r < 0)
        return dos_err(r);
    *data = d;
    return 0;
}

static bool is_mz(const u8 *d, u32 len) { return len >= 0x1C && ((d[0] == 'M' && d[1] == 'Z') || (d[0] == 'Z' && d[1] == 'M')); }

/* place an MZ image at seg with the given relocation factor */
static int place_exe(struct vm *vm, const u8 *d, u32 len, u16 seg, u16 reloc, u32 *image_size)
{
    u16 cblp = *(u16 *)(d + 2), cp = *(u16 *)(d + 4), crlc = *(u16 *)(d + 6), hdr = *(u16 *)(d + 8);
    u16 lfarlc = *(u16 *)(d + 0x18);
    u32 size = (u32)cp * 512;
    if (cblp && cblp < 512)
        size -= 512 - cblp;
    u32 hbytes = (u32)hdr * 16;
    if (hbytes > len)
        return 11;
    if (size < hbytes || size > len)
        size = len;
    size -= hbytes;
    if (size > 0xA0000)
        return 11;
    vm_write(vm, LIN(seg, 0), d + hbytes, size);
    for (u32 i = 0; i < crlc; i++) {
        u32 at = lfarlc + i * 4;
        if (at + 4 > len)
            break;
        u16 off = *(u16 *)(d + at), rs = *(u16 *)(d + at + 2);
        u32 lin = LIN(seg + rs, off);
        vm_wr16(vm, lin, vm_rd16(vm, lin) + reloc);
    }
    *image_size = size;
    return 0;
}

/* allocate, build the PSP and environment, and load; the child is not
 * started yet */
static int load_program(struct vm *vm, const char *path, u16 env_src, u32 tail_lin, u32 fcb1, u32 fcb2,
                        u16 parent, const char *argtail, struct loaded *out)
{
    u8 *d = NULL;
    u32 len = 0;
    int e = read_program(path, &d, &len);
    if (e)
        return e;
    bool exe = is_mz(d, len);
    u16 hdr_min = 0, hdr_max = 0xFFFF;
    u32 image;
    if (exe) {
        u16 cblp = *(u16 *)(d + 2), cp = *(u16 *)(d + 4), hdr = *(u16 *)(d + 8);
        image = (u32)cp * 512 - ((cblp && cblp < 512) ? 512 - cblp : 0);
        if (image > len)
            image = len;
        image -= MIN(image, (u32)hdr * 16);
        hdr_min = *(u16 *)(d + 0x0A);
        hdr_max = *(u16 *)(d + 0x0C);
    } else {
        if (len > 0xFF00) {
            kfree(d);
            return 11;
        }
        image = len;
    }
    u16 load_paras = (image + 15) >> 4;
    /* environment first (below the program, as DOS does) */
    u16 env;
    char envpath[MAX_PATH];
    strlcpy(envpath, path, sizeof envpath);
    e = make_env(vm, env_src, envpath, 0xFFFF, &env);
    if (e) {
        kfree(d);
        return e;
    }
    u16 big = largest_free(vm);
    u32 need = 0x10 + load_paras + (exe ? hdr_min : 0x1000);
    if (!exe)
        need = 0x10 + load_paras + 0x10;
    if (big < need) {
        dos_mcb_free(vm, env);
        kfree(d);
        return 8;
    }
    u32 want = exe ? MIN((u32)0x10 + load_paras + hdr_max, (u32)0xFFFF) : 0xFFFF;
    u16 paras = (u16)MIN((u32)big, MAX(want, need));
    u16 block, dummy;
    e = dos_mcb_alloc(vm, paras, 0xFFFF, &block, &dummy);
    if (e) {
        dos_mcb_free(vm, env);
        kfree(d);
        return e;
    }
    u16 psp = block;
    vm_wr16(vm, LIN(block - 1, 1), psp);
    vm_wr16(vm, LIN(env - 1, 1), psp);
    /* MCB name: program base name */
    const char *base = strrchr(path, '\\');
    base = base ? base + 1 : path;
    char nm[9];
    int k = 0;
    while (base[k] && base[k] != '.' && k < 8) {
        nm[k] = toupper(base[k]);
        k++;
    }
    nm[k] = 0;
    mname(vm, block - 1, nm);
    make_psp(vm, psp, psp + paras, parent, env);
    /* command tail */
    u8 tail[128];
    memset(tail, 0, sizeof tail);
    if (tail_lin) {
        vm_read(vm, tail_lin, tail, 128);
        if (tail[0] > 126)
            tail[0] = 126;
        tail[tail[0] + 1] = 0x0D;
    } else {
        u32 l = strlen(argtail);
        if (l > 126)
            l = 126;
        tail[0] = l;
        memcpy(tail + 1, argtail, l);
        tail[l + 1] = 0x0D;
    }
    vm_write(vm, LIN(psp, 0x80), tail, 128);
    if (fcb1 && fcb2) {
        u8 f[16];
        vm_read(vm, fcb1, f, 16);
        vm_write(vm, LIN(psp, 0x5C), f, 16);
        vm_read(vm, fcb2, f, 16);
        vm_write(vm, LIN(psp, 0x6C), f, 16);
    } else {
        char a1[64] = "", a2[64] = "";
        char t[128];
        memcpy(t, tail + 1, tail[0]);
        t[tail[0]] = 0;
        const char *p = t;
        while (*p == ' ') p++;
        int n = 0;
        while (*p && *p != ' ' && n < 63) a1[n++] = *p++;
        a1[n] = 0;
        while (*p == ' ') p++;
        n = 0;
        while (*p && *p != ' ' && n < 63) a2[n++] = *p++;
        a2[n] = 0;
        fcb_from_arg(vm, LIN(psp, 0x5C), a1);
        fcb_from_arg(vm, LIN(psp, 0x6C), a2);
    }
    dosf_inherit(vm, parent, psp, true);
    if (exe) {
        u16 load_seg = psp + 0x10;
        if (hdr_min == 0 && hdr_max == 0)
            load_seg = psp + paras - load_paras;
        u32 sz;
        e = place_exe(vm, d, len, load_seg, load_seg, &sz);
        if (e) {
            kfree(d);
            dos_mcb_free_owner(vm, psp);
            return e;
        }
        out->cs = load_seg + *(u16 *)(d + 0x16);
        out->ip = *(u16 *)(d + 0x14);
        out->ss = load_seg + *(u16 *)(d + 0x0E);
        out->sp = *(u16 *)(d + 0x10);
    } else {
        vm_write(vm, LIN(psp, 0x100), d, len);
        out->cs = psp;
        out->ip = 0x100;
        out->ss = psp;
        u32 top = (u32)paras * 16;
        out->sp = top >= 0x10000 ? 0xFFFE : (u16)(top - 2);
        vm_wr16(vm, LIN(psp, out->sp), 0);
    }
    out->psp = psp;
    kfree(d);
    return 0;
}

static void start_regs(struct vm *vm, struct regs *r, struct loaded *l)
{
    r->cs = l->cs;
    r->eip = l->ip;
    r->ss = l->ss;
    r->useresp = l->sp;
    r->v86_ds = r->v86_es = l->psp;
    r->eax = 0;
    r->ebx = 0;
    r->ecx = 0x00FF;
    r->edx = l->psp;
    r->esi = l->ip;
    r->edi = l->sp;
    r->ebp = 0x091C;
    r->eflags = (r->eflags & ~(ARITH_FLAGS | EFLAGS_DF | EFLAGS_TF)) | EFLAGS_VM | EFLAGS_IF | 2;
    vm->vif = true;
    vm->dos.psp = l->psp;
    vm->dos.dta_seg = l->psp;
    vm->dos.dta_off = 0x80;
}

/* the shell asks for the first program */
int dos_exec_root(struct vm *vm, struct regs *r, const char *path, const char *tail)
{
    struct loaded l;
    u16 env = vm_rd16(vm, LIN(ROOT_PSP, 0x2C));
    char t[130];
    t[0] = 0;
    if (tail && *tail) {
        if (tail[0] != ' ')
            strcpy(t, " ");
        strlcat(t, tail, sizeof t);
    }
    int e = load_program(vm, path, env, 0, 0, 0, ROOT_PSP, t, &l);
    if (e)
        return e;
    strlcpy(vm->dos.prog_path, path, sizeof vm->dos.prog_path);
    start_regs(vm, r, &l);
    return 0;
}

static int exec(struct vm *vm, struct regs *r)
{
    char in[128], path[MAX_PATH];
    vm_strget(vm, LIN(DS(r), DX(r)), in, sizeof in);
    bool isdev;
    int dev;
    int e = dos_resolve(vm, in, path, &isdev, &dev);
    if (!e && isdev)
        e = 2;
    if (e) {
        dos_set_error(vm, e);
        SET_AX(r, e);
        set_cf(r, true);
        return HLE_RET;
    }
    /* COMMAND.COM /C prog: run the program directly (there is no shell) */
    const char *base = strrchr(path, '\\');
    base = base ? base + 1 : path;
    u32 pb = LIN(ES(r), BX(r));
    u8 mode = AL(r);
    struct vfs_stat st;
    if (!stricmp(base, "COMMAND.COM") && vfs_stat(path, &st) < 0 && mode == 0) {
        u32 tp = vm_rd32(vm, pb + 2);
        u8 tail[130];
        vm_read(vm, LIN(tp >> 16, tp & 0xFFFF), tail, 128);
        tail[tail[0] + 1 < 128 ? tail[0] + 1 : 127] = 0;
        char *p = (char *)tail + 1;
        while (*p == ' ') p++;
        if ((p[0] == '/' || p[0] == '-') && toupper(p[1]) == 'C') {
            p += 2;
            while (*p == ' ') p++;
            char prog[128];
            int n = 0;
            while (*p && *p != ' ' && *p != '\r' && n < 120) prog[n++] = *p++;
            prog[n] = 0;
            char *cr = strchr(p, '\r');
            if (cr) *cr = 0;
            char cand[MAX_PATH];
            static const char *exts[] = { ".COM", ".EXE", "" };
            bool found = false;
            bool has_ext = strchr(prog, '.') != NULL;
            for (int i = has_ext ? 2 : 0; i < 3 && !found; i++) {
                char try[140];
                snprintf(try, sizeof try, "%s%s", prog, exts[i]);
                if (dos_resolve(vm, try, cand, &isdev, &dev) == 0 && !isdev && vfs_stat(cand, &st) == 0)
                    found = true;
            }
            if (found) {
                vm_log(vm, "COMMAND.COM /C %s%s: running it directly", prog, p);
                u8 nt[128];
                u32 l = strlen(p);
                if (l > 125) l = 125;
                nt[0] = l;
                memcpy(nt + 1, p, l);
                nt[l + 1] = 0x0D;
                /* use a scratch area in the DOS segment for the new tail */
                vm_write(vm, LIN(DOS_SEG, 0x1F00), nt, l + 2);
                strlcpy(path, cand, sizeof path);
                vm_wr32(vm, pb + 2, ((u32)DOS_SEG << 16) | 0x1F00);
            }
        }
    }
    if (mode == 3) {
        u8 *d = NULL;
        u32 len = 0;
        e = read_program(path, &d, &len);
        if (!e) {
            u16 seg = vm_rd16(vm, pb), rel = vm_rd16(vm, pb + 2);
            u32 sz;
            if (is_mz(d, len))
                e = place_exe(vm, d, len, seg, rel, &sz);
            else
                vm_write(vm, LIN(seg, 0), d, len);
            kfree(d);
        }
        if (e) {
            dos_set_error(vm, e);
            SET_AX(r, e);
            set_cf(r, true);
        } else {
            set_cf(r, false);
        }
        return HLE_RET;
    }
    if (mode != 0 && mode != 1) {
        SET_AX(r, 1);
        set_cf(r, true);
        return HLE_RET;
    }
    u16 envseg = vm_rd16(vm, pb);
    u32 tp = vm_rd32(vm, pb + 2), f1 = vm_rd32(vm, pb + 6), f2 = vm_rd32(vm, pb + 10);
    u16 parent = vm->dos.psp;
    if (!envseg)
        envseg = vm_rd16(vm, LIN(parent, 0x2C));
    struct loaded l;
    e = load_program(vm, path, envseg, LIN(tp >> 16, tp & 0xFFFF), LIN(f1 >> 16, f1 & 0xFFFF),
                     LIN(f2 >> 16, f2 & 0xFFFF), parent, "", &l);
    if (e) {
        vm_log(vm, "EXEC %s failed: DOS error %d", path, e);
        dos_set_error(vm, e);
        SET_AX(r, e);
        set_cf(r, true);
        return HLE_RET;
    }
    vm_log(vm, "EXEC %s (PSP %04x, entry %04x:%04x)", path, l.psp, l.cs, l.ip);
    if (mode == 1) {
        /* load only: the initial AX goes on the child's stack */
        u16 sp = l.sp - 2;
        vm_wr16(vm, LIN(l.ss, sp), 0);
        vm_wr16(vm, pb + 0x0E, sp);
        vm_wr16(vm, pb + 0x10, l.ss);
        vm_wr16(vm, pb + 0x12, l.ip);
        vm_wr16(vm, pb + 0x14, l.cs);
        vm->dos.psp = l.psp;
        vm->dos.dta_seg = l.psp;
        vm->dos.dta_off = 0x80;
        set_cf(r, false);
        return HLE_RET;
    }
    /* the parent resumes from its interrupt frame when the child ends */
    set_cf(r, false);
    vm_make_frame(vm, r);
    u16 ip = vpop16(vm, r), cs = vpop16(vm, r), fl = vpop16(vm, r);
    vpush16(vm, r, fl & ~EFLAGS_CF);
    vpush16(vm, r, cs);
    vpush16(vm, r, ip);
    vm_wr32(vm, LIN(l.psp, 0x0A), ((u32)cs << 16) | ip);
    vm_wr32(vm, 0x22 * 4, ((u32)cs << 16) | ip);
    vm_wr16(vm, LIN(parent, 0x2E), SP(r));
    vm_wr16(vm, LIN(parent, 0x30), SS(r));
    vm->dos.exec_depth++;
    start_regs(vm, r, &l);
    return HLE_NORET;
}

int dos_terminate(struct vm *vm, struct regs *r, u8 code, u8 type, u16 keep)
{
    u16 psp = vm->dos.psp;
    if (vm->dpmi)
        dpmi_psp_exit(vm, psp);             /* a DPMI client ends with its program */
    u16 parent = vm_rd16(vm, LIN(psp, 0x16));
    u32 ret = vm_rd32(vm, LIN(psp, 0x0A));
    vm->dos.ret_code = code;
    vm->dos.ret_type = type;
    vm_wr32(vm, 0x22 * 4, ret);
    vm_wr32(vm, 0x23 * 4, vm_rd32(vm, LIN(psp, 0x0E)));
    vm_wr32(vm, 0x24 * 4, vm_rd32(vm, LIN(psp, 0x12)));
    if (type == 3) {
        u16 dummy;
        dos_mcb_resize(vm, psp, keep < 6 ? 6 : keep, &dummy);
        vm_log(vm, "program stays resident: PSP %04x, %u paragraphs", psp, keep);
    } else {
        dosf_close_psp(vm, psp);
        dos_mcb_free_owner(vm, psp);
    }
    vm->dos.line_active = false;
    if (parent == psp || parent == 0 || parent == ROOT_PSP ||
        ret == (((u32)ROM_SEG << 16) | (STUB_OFF + SV_EXIT_VM * 4))) {
        vm->exit_code = code;
        vm->dos.psp = ROOT_PSP;
        vm_terminate(vm, code, NULL);
        return HLE_NORET;
    }
    vm->dos.psp = parent;
    vm->dos.dta_seg = parent;
    vm->dos.dta_off = 0x80;
    if (vm->dos.exec_depth)
        vm->dos.exec_depth--;
    r->useresp = (r->useresp & 0xFFFF0000u) | vm_rd16(vm, LIN(parent, 0x2E));
    r->ss = vm_rd16(vm, LIN(parent, 0x30));
    /* return through the parent's EXEC frame, to its INT 22h address */
    vpop16(vm, r);
    vpop16(vm, r);
    u16 fl = vpop16(vm, r);
    r->eip = ret & 0xFFFF;
    r->cs = ret >> 16;
    vm_set_flags(vm, r, fl & ~EFLAGS_CF, false);
    vm->vif = true;
    return HLE_NORET;
}

int dos_exit_vm(struct vm *vm, struct regs *r)
{
    (void)r;
    vm_terminate(vm, vm->dos.ret_code, NULL);
    return HLE_NORET;
}

/* CP/M style CALL 5: CL is the function; return straight to the caller */
int dos_call5(struct vm *vm, struct regs *r)
{
    vpop16(vm, r);                  /* far return into the PSP */
    u16 cs = vpop16(vm, r);
    u16 ip = vpop16(vm, r);         /* the near CALL 5 */
    u8 fn = CL(r);
    if (fn <= 0x24) {
        SET_AH(r, fn);
        vm->hle_mode = MODE_DIRECT;
        dos_int21(vm, r);
    }
    r->cs = cs;
    r->eip = ip;
    return HLE_NORET;
}

/* ------------------------------------------------------------------ INT 21h: memory & process */
int dosp_int21(struct vm *vm, struct regs *r, bool *handled)
{
    *handled = true;
    u16 largest = 0, seg;
    int e;
    switch (AH(r)) {
    case 0x48:
        e = dos_mcb_alloc(vm, BX(r), vm->dos.psp, &seg, &largest);
        if (e) {
            dos_set_error(vm, e);
            SET_AX(r, e);
            SET_BX(r, largest);
            set_cf(r, true);
        } else {
            SET_AX(r, seg);
            set_cf(r, false);
        }
        return HLE_RET;
    case 0x49:
        e = dos_mcb_free(vm, ES(r));
        if (e) {
            dos_set_error(vm, e);
            SET_AX(r, e);
        }
        set_cf(r, e != 0);
        return HLE_RET;
    case 0x4A:
        e = dos_mcb_resize(vm, ES(r), BX(r), &largest);
        if (e) {
            dos_set_error(vm, e);
            SET_AX(r, e);
            SET_BX(r, largest);
        }
        set_cf(r, e != 0);
        return HLE_RET;
    case 0x4B:
        return exec(vm, r);
    case 0x4C:
        if (vm->hle_mode == MODE_STUB) {
            vpop16(vm, r);
            vpop16(vm, r);
            vpop16(vm, r);
        }
        return dos_terminate(vm, r, AL(r), 0, 0);
    case 0x00:
        if (vm->hle_mode == MODE_STUB) {
            vpop16(vm, r);
            vpop16(vm, r);
            vpop16(vm, r);
        }
        return dos_terminate(vm, r, 0, 0, 0);
    case 0x31:
        if (vm->hle_mode == MODE_STUB) {
            vpop16(vm, r);
            vpop16(vm, r);
            vpop16(vm, r);
        }
        return dos_terminate(vm, r, AL(r), 3, DX(r));
    case 0x4D:
        SET_AX(r, (vm->dos.ret_type << 8) | vm->dos.ret_code);
        vm->dos.ret_code = 0;
        vm->dos.ret_type = 0;
        set_cf(r, false);
        return HLE_RET;
    case 0x50:
        vm->dos.psp = BX(r);
        return HLE_RET;
    case 0x51:
    case 0x62:
        SET_BX(r, vm->dos.psp);
        return HLE_RET;
    case 0x26: {
        u8 p[256];
        vm_read(vm, LIN(vm->dos.psp, 0), p, 256);
        vm_write(vm, LIN(DX(r), 0), p, 256);
        vm_wr32(vm, LIN(DX(r), 0x0A), vm_rd32(vm, 0x22 * 4));
        vm_wr32(vm, LIN(DX(r), 0x0E), vm_rd32(vm, 0x23 * 4));
        vm_wr32(vm, LIN(DX(r), 0x12), vm_rd32(vm, 0x24 * 4));
        return HLE_RET;
    }
    case 0x55: {
        u16 np = DX(r);
        make_psp(vm, np, SI(r), vm->dos.psp, vm_rd16(vm, LIN(vm->dos.psp, 0x2C)));
        dosf_inherit(vm, vm->dos.psp, np, true);
        vm->dos.psp = np;
        return HLE_RET;
    }
    case 0x58:
        switch (AL(r)) {
        case 0:
            SET_AX(r, vm->dos.strategy);
            set_cf(r, false);
            break;
        case 1:
            vm->dos.strategy = BL(r);
            set_cf(r, false);
            break;
        case 2:
            SET_AL(r, vm->dos.umb_link);
            set_cf(r, false);
            break;
        case 3:
            vm->dos.umb_link = BX(r) & 1;
            set_cf(r, false);
            break;
        default:
            SET_AX(r, 1);
            set_cf(r, true);
            break;
        }
        return HLE_RET;
    default:
        *handled = false;
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ setup */
void dosp_init(struct vm *vm)
{
    vm_wr16(vm, LIN(DOS_SEG, SYSVARS - 2), FIRST_MCB);
    /* shell PSP + master environment + free memory */
    mset(vm, FIRST_MCB, 'M', ROOT_PSP, 0x20);
    mname(vm, FIRST_MCB, "COMMAND");
    u16 envmcb = FIRST_MCB + 0x21;
    mset(vm, envmcb, 'M', ROOT_PSP, 0x20);
    mname(vm, envmcb, "");
    u16 freemcb = envmcb + 0x21;
    mset(vm, freemcb, 'Z', 0, 0xA000 - freemcb - 1);
    mname(vm, freemcb, "");
    /* upper memory: one free block */
    mset(vm, UMB_SEG, 'Z', 0, UMB_PARAS - 1);
    mname(vm, UMB_SEG, "");
    u16 env = envmcb + 1;
    static const char envtxt[] = "COMSPEC=C:\\COMMAND.COM\0PATH=C:\\;C:\\INFINITY\0PROMPT=$P$G\0"
                                 "BLASTER=A220 I5 D1 H5 P330 T6\0TEMP=C:\\\0";
    vm_write(vm, LIN(env, 0), envtxt, sizeof envtxt);   /* ends with the double NUL */
    make_psp(vm, ROOT_PSP, 0xA000, ROOT_PSP, env);
    vm_wr32(vm, LIN(ROOT_PSP, 0x0A), ((u32)ROM_SEG << 16) | (STUB_OFF + SV_EXIT_VM * 4));
    vm_wr32(vm, 0x22 * 4, ((u32)ROM_SEG << 16) | (STUB_OFF + SV_EXIT_VM * 4));
    vm->dos.psp = ROOT_PSP;
    vm->dos.dta_seg = ROOT_PSP;
    vm->dos.dta_off = 0x80;
}
