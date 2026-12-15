/* The 16 -> 32 dispatcher and the 32 -> 16 call path. */
#include "w16.h"

u16 cur_ss, cur_sp;
u16 w16_ret_sp;
static u16 hostsel;                 /* host code segment: return stub, 16-bit thunks */
#define HOST_THUNK_BASE 16
#define HOST_MAX_THUNKS 4600
static const struct api16 **lookup[64];

void w16_log(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

void w16_fault_log(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    SYSCALL(SYS_DEBUG_PRINT, 1, (u32)b);
}

void w16_unimplemented(const char *mod, u16 ord, const char *name)
{
    /* once per API */
    static u32 seen[512];
    static int nseen;
    u32 key = ((u32)(mod[0] ^ (mod[1] << 5) ^ (mod[2] << 10)) << 16) | ord;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == key)
            return;
    if (nseen < 512)
        seen[nseen++] = key;
    w16_log("WIN16: unimplemented %s.%u%s%s", mod, ord, name ? " " : "", name ? name : "");
}

u16 ret_stub_off(void) { return 0; }

/* ------------------------------------------------------------------ host segment */
static int nthunks;

u16 host_thunk_alloc(u32 id, u16 *off_out)
{
    if (nthunks >= HOST_MAX_THUNKS)
        return 0;
    u16 off = HOST_THUNK_BASE + nthunks * 14;
    u8 *p = (u8 *)sel_lin(hostsel) + off;
    p[0] = 0x66;
    p[1] = 0x68;
    *(u32 *)(p + 2) = id;
    p[6] = 0x66;
    p[7] = 0xEA;
    *(u32 *)(p + 8) = (u32)w16_entry32;
    *(u16 *)(p + 12) = 0x1B;
    nthunks++;
    *off_out = off;
    return hostsel;
}

u16 host_sel(void) { return hostsel; }

/* unresolved imports: a stub that says which one when it is called */
struct unres { char mod[16]; u16 ord; char name[32]; };
struct unres unres_tab[256];
static int nunres;

SEGPTR unresolved_stub(struct module16 *m, const u8 *rec)
{
    char mod[16] = "?", name[32] = "";
    u16 ord = 0;
    u16 idx = *(u16 *)(rec + 4);
    if ((rec[1] & 3) != 0 && idx && idx <= m->nmodref) {
        u16 o = *(u16 *)(m->ne + *(u16 *)(m->ne + 0x28) + (idx - 1) * 2);
        u8 *nm = m->ne + *(u16 *)(m->ne + 0x2A) + o;
        int l = nm[0] < 15 ? nm[0] : 15;
        memcpy(mod, nm + 1, l);
        mod[l] = 0;
        if ((rec[1] & 3) == 1)
            ord = *(u16 *)(rec + 6);
        else {
            u8 *n2 = m->ne + *(u16 *)(m->ne + 0x2A) + *(u16 *)(rec + 6);
            int l2 = n2[0] < 31 ? n2[0] : 31;
            memcpy(name, n2 + 1, l2);
            name[l2] = 0;
        }
    }
    if (nunres >= 256)
        return MAKESEG(hostsel, 0);
    struct unres *u = &unres_tab[nunres];
    w16_strncpy(u->mod, mod, sizeof u->mod);
    u->ord = ord;
    w16_strncpy(u->name, name, sizeof u->name);
    u16 off;
    if (!host_thunk_alloc(0xFD0000 | nunres, &off))
        return 0;
    nunres++;
    return MAKESEG(hostsel, off);
}

void thunks_init(void)
{
    hostsel = alloc_segment(0x10000, true, 0);
    u8 *p = sel_lin(hostsel);
    /* offset 0: return from a call16 -> jmp far 001B:w16_ret32 */
    p[0] = 0x66;
    p[1] = 0xEA;
    *(u32 *)(p + 2) = (u32)w16_ret32;
    *(u16 *)(p + 6) = 0x1B;
    for (int i = 0; i < nbuiltin_modules && i < 64; i++) {
        const struct builtin16 *bi = &builtin_modules[i];
        const struct api16 **t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (bi->maxord + 1) * sizeof(void *));
        for (int k = 0; k < bi->napis; k++)
            if (bi->apis[k].ord <= bi->maxord)
                t[bi->apis[k].ord] = &bi->apis[k];
        lookup[i] = t;
    }
}

/* ------------------------------------------------------------------ 16 -> 32 */
static int arg_size(char c) { return (c == 'w' || c == 's' || c == 'h') ? 2 : 4; }

static int args_bytes(const char *a)
{
    int n = 0;
    for (; a && *a; a++)
        n += arg_size(*a);
    return n;
}

static void parse_args(const struct api16 *api, u8 *args, u32 *out)
{
    const char *a = api->args;
    int total = args_bytes(a);
    int pos = (api->flags & AF_CDECL) ? 0 : total;
    for (int i = 0; a && a[i]; i++) {
        int sz = arg_size(a[i]);
        u8 *p;
        if (api->flags & AF_CDECL) {
            p = args + pos;
            pos += sz;
        } else {
            pos -= sz;
            p = args + pos;
        }
        switch (a[i]) {
        case 'w':
        case 'h':
            out[i] = *(u16 *)p;
            break;
        case 's':
            out[i] = (u32)(s32) * (s16 *)p;
            break;
        case 'p':
            out[i] = (u32)MapSL(*(u32 *)p);
            break;
        default:
            out[i] = *(u32 *)p;
            break;
        }
    }
}

/* after an API: a data segment register may hold a selector the API freed */
static void fix_segs(struct frame16 *f)
{
    u32 *r[4] = { &f->ds, &f->es, &f->fs, &f->gs };
    for (int i = 0; i < 4; i++) {
        u16 s = (u16)*r[i];
        if ((s & 4) && !sel_valid(s))
            *r[i] = 0;
    }
}

u32 w16_dispatch(struct frame16 *f, u32 ss)
{
    u16 sp = (u16)((u32)f - w16_selbase[(ss & 0xFFFF) >> 3]);
    u16 save_ss = cur_ss, save_sp = cur_sp;
    cur_ss = (u16)ss;
    cur_sp = sp;
    struct ctx16 c;
    c.f = f;
    c.args = (u8 *)f + sizeof(struct frame16);
    c.ss = (u16)ss;
    c.sp = sp;
    c.api = NULL;
    u32 id = f->id;
    u32 mod = id >> 16, ord = id & 0xFFFF;
    int argbytes = 0;
    u32 ret = 0;
    bool regs = false;
    if (mod == 0xFE) {
        ret = thunk16_dispatch(&c, ord);
        argbytes = 10;
    } else if (mod == 0xFD) {
        struct unres *u = &unres_tab[ord];
        w16_log("WIN16: call to unresolved import %s.%u%s%s from %04x:%04x", u->mod, u->ord, u->name[0] ? " " : "",
                u->name, f->cs, f->ip);
    } else if (mod >= 1 && mod <= (u32)nbuiltin_modules) {
        const struct builtin16 *bi = &builtin_modules[mod - 1];
        const struct api16 *api = ord <= (u32)bi->maxord ? lookup[mod - 1][ord] : NULL;
        if (!api || !api->fn) {
            if (!api || !(api->flags & AF_NOLOG))
                w16_unimplemented(bi->name, ord, api ? api->name : NULL);
            if (api && !(api->flags & AF_CDECL))
                argbytes = args_bytes(api->args);
        } else {
            u32 a[16];
            extern struct frame16 *cur_api_frame;
            extern const char *cur_api_module;
            struct frame16 *save_f = cur_api_frame;
            const char *save_m = cur_api_module;
            cur_api_frame = f;
            cur_api_module = bi->name;
            c.api = api;
            c.new_sp = 0;
            parse_args(api, c.args, a);
            bool gdi_dc = nshadows && (mod == 2 || mod == 3) && api->args && api->args[0] == 'w';
            if (gdi_dc) {
                shadow_to_gdi((HDC)H32((u16)a[0]));
                if (mod == 3 && (ord == 34 || ord == 35))
                    shadow_to_gdi((HDC)H32((u16)a[5]));
            }
            ret = api->fn(&c, a);
            if (gdi_dc)
                shadow_from_gdi((HDC)H32((u16)a[0]));
            cur_api_frame = save_f;
            cur_api_module = save_m;
            if (c.new_sp) {
                /* Throw: the handler built a frame of its own */
                cur_ss = save_ss;
                cur_sp = save_sp;
                return c.new_sp;
            }
            regs = (api->flags & AF_REGS) != 0;
            if (!(api->flags & AF_CDECL))
                argbytes = args_bytes(api->args);
        }
    }
    if (!regs) {
        f->eax = (f->eax & 0xFFFF0000) | (ret & 0xFFFF);
        f->edx = (f->edx & 0xFFFF0000) | (ret >> 16);
    }
    fix_segs(f);
    cur_ss = save_ss;
    cur_sp = save_sp;
    /* drop the id and the arguments: move the saved registers up */
    u16 ip = f->ip, cs = f->cs;
    u32 move = 4 + argbytes;
    memmove((u8 *)f + move, f, 52);
    u16 *ra = (u16 *)((u8 *)f + move + 52);
    ra[0] = ip;
    ra[1] = cs;
    return sp + move;
}

/* ------------------------------------------------------------------ 32 -> 16 */
SEGPTR stack16_alloc(u32 size)
{
    size = (size + 1) & ~1u;
    if (cur_sp < size + 512)
        return 0;
    cur_sp -= size;
    return MAKESEG(cur_ss, cur_sp);
}

u32 call16(SEGPTR target, const struct regs16 *r, const u16 *args, int nwords)
{
    if (task.dead || !target)
        return 0;
    u16 ss = cur_ss;
    u32 sp = cur_sp;
    u8 *base = sel_lin(ss);
    u32 need = nwords * 2 + 8 + 32 + 8;
    if (!base || sp < need + 256) {
        w16_log("WIN16: 16-bit stack exhausted calling %04x:%04x (sp %04x)", SELOF(target), OFFOF(target), sp);
        return 0;
    }
    sp -= nwords * 2;
    for (int i = 0; i < nwords; i++)
        *(u16 *)(base + sp + 2 * (nwords - 1 - i)) = args[i];
    sp -= 4;
    *(u16 *)(base + sp) = 0;                    /* return stub offset */
    *(u16 *)(base + sp + 2) = hostsel;
    sp -= 4;
    *(u16 *)(base + sp) = OFFOF(target);
    *(u16 *)(base + sp + 2) = SELOF(target);
    sp -= 32;
    u32 *pa = (u32 *)(base + sp);               /* popad: edi esi ebp esp ebx edx ecx eax */
    pa[0] = r ? r->di : 0;
    pa[1] = r ? r->si : 0;
    pa[2] = r ? r->bp : 0;
    pa[3] = 0;
    pa[4] = r ? r->bx : 0;
    pa[5] = r ? r->dx : 0;
    pa[6] = r ? r->cx : 0;
    pa[7] = r ? r->ax : 0;
    sp -= 8;
    u16 ds = r ? r->ds : 0, es = r ? r->es : 0;
    *(u32 *)(base + sp) = sel_valid(es) ? es : 0;
    *(u32 *)(base + sp + 4) = sel_valid(ds) ? ds : 0;
#pragma pack(push, 1)
    struct { u32 sp; u16 ss; } fr = { sp, ss };
#pragma pack(pop)
    return w16_call16_asm(&fr);
}

u16 dgroup_for_proc(SEGPTR proc)
{
    struct module16 *m = module_by_sel(SELOF(proc));
    if (m && m->dgroup)
        return m->dgroup;
    return task.hinst;
}

u32 call16_proc(SEGPTR proc, const u16 *args, int nwords)
{
    struct regs16 r;
    memset(&r, 0, sizeof r);
    r.ds = r.ax = dgroup_for_proc(proc);
    return call16(proc, &r, args, nwords);
}

/* ------------------------------------------------------------------ strings */
char *w16_strncpy(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return d;
    for (; i + 1 < n && s && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
    return d;
}
char *w16_strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++))
        ;
    return r;
}
char *w16_strcat(char *d, const char *s)
{
    w16_strcpy(d + strlen(d), s);
    return d;
}
char *w16_strchr(const char *s, int c)
{
    for (; *s; s++)
        if (*s == (char)c)
            return (char *)s;
    return c ? NULL : (char *)s;
}
char *w16_strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (; *s; s++)
        if (*s == (char)c)
            r = s;
    return (char *)r;
}
int w16_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (u8)*a - (u8)*b;
}
static int up(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int w16_stricmp(const char *a, const char *b)
{
    while (*a && up((u8)*a) == up((u8)*b))
        a++, b++;
    return up((u8)*a) - up((u8)*b);
}
int w16_strnicmp(const char *a, const char *b, int n)
{
    for (; n > 0; n--, a++, b++) {
        int x = up((u8)*a), y = up((u8)*b);
        if (x != y)
            return x - y;
        if (!x)
            return 0;
    }
    return 0;
}
u16 far_strlen(SEGPTR p)
{
    const char *s = MapSL(p);
    return s ? (u16)strlen(s) : 0;
}

void sys_dirs(char *windir, char *sysdir)
{
    GetWindowsDirectoryA(windir, MAX_PATH);
    GetSystemDirectoryA(sysdir, MAX_PATH);
}

/* wsprintf with 16-bit arguments: %d/%i/%u/%x/%X/%c take a WORD unless 'l'
 * is given, %s takes a far pointer */
int w16_sprintf16(char *out, int max, const char *fmt, const u8 *args, bool va_ptr)
{
    (void)va_ptr;
    int o = 0;
    const u8 *ap = args;
    if (!fmt) {
        if (max)
            out[0] = 0;
        return 0;
    }
    for (const char *f = fmt; *f && o < max - 1; f++) {
        if (*f != '%') {
            out[o++] = *f;
            continue;
        }
        f++;
        if (*f == '%') {
            out[o++] = '%';
            continue;
        }
        bool left = false, zero = false, lng = false, prefix = false;
        for (;; f++) {
            if (*f == '-') left = true;
            else if (*f == '0') zero = true;
            else if (*f == '#') prefix = true;
            else break;
        }
        int width = 0, prec = -1;
        while (*f >= '0' && *f <= '9')
            width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++;
            prec = 0;
            while (*f >= '0' && *f <= '9')
                prec = prec * 10 + (*f++ - '0');
        }
        if (*f == 'l' || *f == 'L') {
            lng = true;
            f++;
        } else if (*f == 'h')
            f++;
        char tmp[64];
        const char *s = tmp;
        int len = 0;
        char c = *f;
        if (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X') {
            u32 v;
            if (lng) {
                v = *(u32 *)ap;
                ap += 4;
            } else {
                v = *(u16 *)ap;
                ap += 2;
                if (c == 'd' || c == 'i')
                    v = (u32)(s32)(s16)v;
            }
            bool neg = (c == 'd' || c == 'i') && (s32)v < 0;
            if (neg)
                v = (u32)(-(s32)v);
            char d[16];
            int n = 0;
            int base = (c == 'x' || c == 'X') ? 16 : 10;
            const char *dig = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            do {
                d[n++] = dig[v % base];
                v /= base;
            } while (v);
            while (prec > n && n < 15)
                d[n++] = '0';
            if (prefix && base == 16) {
                d[n++] = c;
                d[n++] = '0';
            }
            if (neg)
                d[n++] = '-';
            for (int k = 0; k < n; k++)
                tmp[k] = d[n - 1 - k];
            len = n;
        } else if (c == 'c') {
            tmp[0] = (char)*(u16 *)ap;
            ap += 2;
            len = 1;
        } else if (c == 's') {
            SEGPTR p = *(u32 *)ap;
            ap += 4;
            s = MapSL(p);
            if (!s)
                s = "(null)";
            len = (int)strlen(s);
            if (prec >= 0 && len > prec)
                len = prec;
        } else {
            continue;
        }
        int padn = width > len ? width - len : 0;
        if (!left)
            for (; padn > 0 && o < max - 1; padn--)
                out[o++] = zero ? '0' : ' ';
        for (int k = 0; k < len && o < max - 1; k++)
            out[o++] = s[k];
        for (; padn > 0 && o < max - 1; padn--)
            out[o++] = ' ';
    }
    out[o] = 0;
    return o;
}
