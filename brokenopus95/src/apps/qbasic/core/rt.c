/* Runtime library: builtin functions (OP_BI), builtin statements (OP_SC),
 * the emulated PC memory map for PEEK/POKE and the I/O ports. */
#include "qb.h"
#include "vmint.h"

void rt_open(VM *vm, Val *a);
QFile *get_file(VM *vm, Val *v);
void rt_fgetput(VM *vm, Val *a, int put);
void rt_field(VM *vm, Val *a, int n);
int rt_file_eof(VM *vm, Val *v);
QStr *rt_input_chars(VM *vm, int n, Val *fv);

/* ------------------------------------------------------------- arguments */
int has(Val *v) { return v->t != T_NONE; }

double arg_num(VM *vm, Val *v)
{
    if (v->t == T_STR || v->t == T_NONE) {
        vm_raise(vm, E_TYPEMISMATCH);
        return 0;
    }
    return val_num(v);
}

int arg_int(VM *vm, Val *v, int32_t *out)
{
    *out = 0;
    if (v->t == T_INT) {
        *out = v->i;
        return 1;
    }
    if (v->t == T_STR || v->t == T_NONE) {
        vm_raise(vm, E_TYPEMISMATCH);
        return 0;
    }
    return to_int16(vm, val_num(v), out);
}

int arg_long(VM *vm, Val *v, int32_t *out)
{
    *out = 0;
    if (v->t == T_INT || v->t == T_LNG) {
        *out = v->i;
        return 1;
    }
    if (v->t == T_STR || v->t == T_NONE) {
        vm_raise(vm, E_TYPEMISMATCH);
        return 0;
    }
    return to_int32(vm, val_num(v), out);
}

static QStr *arg_str(VM *vm, Val *v)
{
    if (v->t != T_STR) {
        vm_raise(vm, E_TYPEMISMATCH);
        return 0;
    }
    return v->s;
}

static double float_result(VM *vm, Val *arg, double r, int *t)
{
    *t = arg->t == T_DBL ? T_DBL : T_SNG;
    if (qb_isinf(r) || qb_isnan(r))
        vm_raise(vm, E_OVERFLOW);
    return r;
}

/* ------------------------------------------------------------- MBF format */
static float mbf_to_single(const uint8_t *b)
{
    if (b[3] == 0)
        return 0;
    uint32_t sign = (b[2] & 0x80) ? 0x80000000u : 0;
    int e = b[3] - 2;
    if (e <= 0)
        return 0;
    uint32_t bits = sign | ((uint32_t)e << 23) | ((uint32_t)(b[2] & 0x7F) << 16) | ((uint32_t)b[1] << 8) | b[0];
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static void single_to_mbf(float f, uint8_t *b)
{
    uint32_t bits;
    memcpy(&bits, &f, 4);
    int e = (bits >> 23) & 0xFF;
    memset(b, 0, 4);
    if (e == 0)
        return;
    e += 2;
    if (e > 255)
        e = 255;
    b[3] = (uint8_t)e;
    b[2] = (uint8_t)(((bits >> 16) & 0x7F) | ((bits >> 24) & 0x80));
    b[1] = (uint8_t)(bits >> 8);
    b[0] = (uint8_t)bits;
}

static double mbf_to_double(const uint8_t *b)
{
    if (b[7] == 0)
        return 0;
    uint64_t m = 0;
    for (int i = 6; i >= 0; i--)
        m = (m << 8) | (i == 6 ? (b[6] & 0x7F) : b[i]);
    /* m holds 55 mantissa bits; IEEE keeps 52 */
    uint64_t bits = ((uint64_t)(b[6] & 0x80) << 56) | ((uint64_t)(b[7] + 894) << 52) | (m >> 3);
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

static void double_to_mbf(double d, uint8_t *b)
{
    uint64_t bits;
    memcpy(&bits, &d, 8);
    int e = (int)((bits >> 52) & 0x7FF);
    memset(b, 0, 8);
    if (e == 0)
        return;
    e -= 894;
    if (e <= 0)
        return;
    if (e > 255)
        e = 255;
    uint64_t m = (bits & 0xFFFFFFFFFFFFFULL) << 3;
    for (int i = 0; i < 7; i++)
        b[i] = (uint8_t)(m >> (8 * i));
    b[6] = (uint8_t)((b[6] & 0x7F) | ((bits >> 56) & 0x80));
    b[7] = (uint8_t)e;
}

/* ---------------------------------------------------------- random numbers */
static double rnd_next(VM *vm)
{
    vm->rnd_seed = (vm->rnd_seed * 0xFD43FDu + 0xC39EC3u) & 0xFFFFFFu;
    vm->rnd_last = (double)qb_tosingle(vm->rnd_seed / 16777216.0);
    return vm->rnd_last;
}

static void randomize(VM *vm, double n)
{
    uint64_t bits;
    memcpy(&bits, &n, 8);
    uint32_t hi = (uint32_t)(bits >> 32);
    uint32_t mix = (hi ^ (hi >> 16)) & 0xFFFF;
    vm->rnd_seed = (vm->rnd_seed & 0xFF) | (mix << 8);
}

/* ------------------------------------------------------ memory emulation */
static int cells_of(Screen *s, int page, uint8_t **ch, uint8_t **at)
{
    if (page >= s->npages)
        return 0;
    *ch = s->chars[page];
    *at = s->attrs[page];
    return s->cols * s->rows;
}

uint8_t *mem_ptr(VM *vm, uint32_t linear, int write)
{
    /* VARSEG regions */
    for (int k = 0; k < vm->ptrs_n; k++) {
        uint32_t base = 0x10000u * (k + 1);
        if (linear >= base && linear < base + 0x10000u) {
            uint32_t off = linear - base;
            if ((int)off < vm->ptrs[k].size)
                return vm->ptrs[k].p + off;
            return 0;
        }
    }
    if (!vm->mem)
        vm->mem = qb_alloc(0x100000);
    return vm->mem + (linear & 0xFFFFF);
}

int mem_peek(VM *vm, uint32_t linear)
{
    Screen *s = vm->scr;
    linear &= 0xFFFFF;
    if (linear >= 0xA0000 && linear < 0xB0000 && s->mode == 13) {
        uint32_t o = linear - 0xA0000;
        return o < 64000 ? s->pix[s->apage][o] : 0;
    }
    if (linear >= 0xB8000 && linear < 0xC0000 && s->mode == 0) {
        uint32_t o = linear - 0xB8000;
        int page = o / 4096, cell = (o % 4096) / 2;
        uint8_t *ch, *at;
        int n = cells_of(s, page, &ch, &at);
        if (cell >= n)
            return 0;
        return (o & 1) ? at[cell] : ch[cell];
    }
    switch (linear) {
    case 0x417: return plat_shift_state() & 0xFF;
    case 0x418: return 0;
    case 0x449: return s->mode == 0 ? 3 : s->mode == 13 ? 0x13 : s->mode == 12 ? 0x12 : s->mode;
    case 0x44A: return s->cols;
    case 0x46C: case 0x46D: case 0x46E: case 0x46F: {
        uint32_t ticks = (uint32_t)(plat_timer() * 18.2065);
        return (ticks >> (8 * (linear - 0x46C))) & 0xFF;
    }
    }
    uint8_t *p = mem_ptr(vm, linear, 0);
    return p ? *p : 0;
}

void mem_poke(VM *vm, uint32_t linear, int v)
{
    Screen *s = vm->scr;
    linear &= 0xFFFFF;
    if (linear >= 0xA0000 && linear < 0xB0000 && s->mode == 13) {
        uint32_t o = linear - 0xA0000;
        if (o < 64000) {
            s->pix[s->apage][o] = (uint8_t)v;
            s->dirty++;
        }
        return;
    }
    if (linear >= 0xB8000 && linear < 0xC0000 && s->mode == 0) {
        uint32_t o = linear - 0xB8000;
        int page = o / 4096, cell = (o % 4096) / 2;
        uint8_t *ch, *at;
        int n = cells_of(s, page, &ch, &at);
        if (cell < n) {
            if (o & 1)
                at[cell] = (uint8_t)v;
            else
                ch[cell] = (uint8_t)v;
            s->dirty++;
        }
        return;
    }
    uint8_t *p = mem_ptr(vm, linear, 1);
    if (p)
        *p = (uint8_t)v;
}

/* register a memory block for VARSEG/VARPTR; returns its index */
static int region_for(VM *vm, uint8_t *p, int size)
{
    for (int k = 0; k < vm->ptrs_n; k++)
        if (p >= vm->ptrs[k].p && p < vm->ptrs[k].p + vm->ptrs[k].size)
            return k;
    int k;
    if (vm->ptrs_n < 9)
        k = vm->ptrs_n++;
    else {
        k = vm->ptrs_next;
        vm->ptrs_next = (vm->ptrs_next + 1) % 9;
    }
    vm->ptrs[k].p = p;
    vm->ptrs[k].size = size > 0x10000 ? 0x10000 : size;
    return k;
}

static int ref_region(VM *vm, Val *r, int *off)
{
    uint8_t *p = r->p;
    uint8_t *base = p;
    int size = type_size(vm->p, r->rt, r->rx);
    if (r->t == T_AREF) {
        QArray *a;
        memcpy(&a, r->p, sizeof a);
        if (!a) {
            vm_raise(vm, E_SUBSCRIPT);
            return 0;
        }
        p = base = a->data;
        size = a->count * a->esz;
    } else {
        QArray *a = vm->last_arr;
        if (a && p >= a->data && p < a->data + (size_t)a->count * a->esz) {
            base = a->data;
            size = a->count * a->esz;
        }
    }
    int k = region_for(vm, base, size);
    *off = (int)(p - vm->ptrs[k].p);
    return k;
}

/* ----------------------------------------------------------------- ports */
static double retrace_phase(void)
{
    double t = plat_timer() * 70.0;
    return t - qb_floor(t);
}

int port_in(VM *vm, int port)
{
    Screen *s = vm->scr;
    switch (port) {
    case 0x3DA: {
        double ph = retrace_phase();
        return (ph > 0.9 ? 8 : 0) | (ph > 0.9 || (int)(ph * 400) % 2 ? 1 : 0);
    }
    case 0x60:
        return plat_last_scancode();
    case 0x3C9: {
        int32_t v = s->palval[vm->port3c7 & 255];
        int comp;
        if (s->ega64) {
            uint32_t rgb = scr_ega_rgb(v);
            comp = vm->dacidx == 0 ? (rgb >> 18) & 63 : vm->dacidx == 1 ? (rgb >> 10) & 63 : (rgb >> 2) & 63;
        } else
            comp = vm->dacidx == 0 ? v & 63 : vm->dacidx == 1 ? (v >> 8) & 63 : (v >> 16) & 63;
        if (++vm->dacidx == 3) {
            vm->dacidx = 0;
            vm->port3c7++;
        }
        return comp;
    }
    case 0x201:
        return 0xF0;
    case 0x61:
        return 0x20;
    }
    return 0xFF;
}

void port_out(VM *vm, int port, int v)
{
    Screen *s = vm->scr;
    switch (port) {
    case 0x3C8:
        vm->port3c8 = v & 255;
        vm->dacidx = 0;
        break;
    case 0x3C7:
        vm->port3c7 = v & 255;
        vm->dacidx = 0;
        break;
    case 0x3C9: {
        int i = vm->port3c8 & 255;
        int32_t cur = s->ega64 ? 0 : s->palval[i];
        int comp = v & 63;
        if (s->ega64) {
            /* switch the palette to direct colours for this entry */
            uint32_t rgb = s->pal[i];
            int r = (rgb >> 18) & 63, g = (rgb >> 10) & 63, b = (rgb >> 2) & 63;
            if (vm->dacidx == 0) r = comp;
            else if (vm->dacidx == 1) g = comp;
            else b = comp;
            s->pal[i] = scr_vga_rgb((b << 16) | (g << 8) | r);
            s->dirty++;
        } else {
            if (vm->dacidx == 0) cur = (cur & ~0x3F) | comp;
            else if (vm->dacidx == 1) cur = (cur & ~0x3F00) | (comp << 8);
            else cur = (cur & ~0x3F0000) | (comp << 16);
            scr_set_palette(s, i, cur);
        }
        if (++vm->dacidx == 3) {
            vm->dacidx = 0;
            vm->port3c8++;
        }
        break;
    }
    }
}

/* ---------------------------------------------------------------- events */
int rt_key_trap(VM *vm, int key)
{
    if (key < 0x100)
        return 0;
    int scan = key & 0xFF;
    if (scan >= 59 && scan <= 68)
        return scan - 58;
    switch (scan) {
    case 72: return 11;
    case 75: return 12;
    case 77: return 13;
    case 80: return 14;
    case 133: return 30;
    case 134: return 31;
    }
    for (int n = 15; n <= 25; n++)
        if (vm->key_defs[n] == key)
            return n;
    return 0;
}

static void update_key_any(VM *vm)
{
    vm->key_any = 0;
    for (int i = 1; i < 32; i++)
        if (vm->key_state[i] == 1 && vm->key_pc[i])
            vm->key_any = 1;
}

/* ------------------------------------------------------------ restarting */
void rt_restart(VM *vm, int target)
{
    Screen *s = vm->scr;
    (void)s;
    vm_reset(vm);
    if (target > 0) {
        /* run the initialisation block, then continue at the target */
        GosubEnt *g = &vm->gs[vm->gsp++];
        g->retpc = target;
        g->csp = 0;
        g->event = 0;
        g->stmt = 0;
        vm->pc = vm->p->code[1];
    } else
        vm->pc = 0;
}

/* ----------------------------------------------------------- string utils */
static QStr *str_upper(QStr *s, int up)
{
    int n = qs_len(s);
    if (!n)
        return 0;
    QStr *r = qs_new(n);
    for (int i = 0; i < n; i++)
        r->d[i] = (char)(up ? qb_toupper((unsigned char)s->d[i]) : qb_tolower((unsigned char)s->d[i]));
    return r;
}

static QStr *radix_str(uint32_t v, int base)
{
    char tmp[40];
    int n = 0;
    do {
        tmp[n++] = "0123456789ABCDEF"[v % base];
        v /= base;
    } while (v);
    QStr *r = qs_new(n);
    for (int i = 0; i < n; i++)
        r->d[i] = tmp[n - 1 - i];
    return r;
}

static QStr *two_digits(int a, int b, int c, char sep, int yyyy)
{
    char buf[16];
    int n;
    if (yyyy)
        n = qb_snprintf(buf, sizeof buf, "%02d%c%02d%c%04d", a, sep, b, sep, c);
    else
        n = qb_snprintf(buf, sizeof buf, "%02d%c%02d%c%02d", a, sep, b, sep, c);
    return qs_make(buf, n);
}

/* --------------------------------------------------------------- builtins */
#define RET_INT(v) do { res.t = T_INT; res.i = (v); } while (0)
#define RET_LNG(v) do { res.t = T_LNG; res.i = (v); } while (0)
#define RET_SNG(v) do { res.t = T_SNG; res.d = qb_tosingle(v); } while (0)
#define RET_DBL(v) do { res.t = T_DBL; res.d = (v); } while (0)
#define RET_STR(x) do { res.t = T_STR; res.s = (x); } while (0)

void rt_bi(VM *vm, int id, int n)
{
    Val *a = &vm->st[vm->sp - n];
    Val res;
    res.t = T_INT;
    res.i = 0;
    int32_t i1 = 0, i2 = 0;
    switch (id) {
    case BI_ABS:
        switch (a[0].t) {
        case T_INT:
            if (a[0].i == -32768) vm_raise(vm, E_OVERFLOW);
            RET_INT(a[0].i < 0 ? -a[0].i : a[0].i);
            break;
        case T_LNG:
            if (a[0].i == (int32_t)0x80000000) vm_raise(vm, E_OVERFLOW);
            RET_LNG(a[0].i < 0 ? -a[0].i : a[0].i);
            break;
        default:
            res.t = a[0].t;
            res.d = qb_fabs(arg_num(vm, &a[0]));
        }
        break;
    case BI_SGN: {
        double x = arg_num(vm, &a[0]);
        RET_INT(x > 0 ? 1 : x < 0 ? -1 : 0);
        break;
    }
    case BI_INT: case BI_FIX:
        if (a[0].t == T_INT || a[0].t == T_LNG)
            res = a[0];
        else {
            double x = arg_num(vm, &a[0]);
            res.t = a[0].t == T_DBL ? T_DBL : T_SNG;
            res.d = id == BI_INT ? qb_floor(x) : qb_trunc(x);
        }
        break;
    case BI_CINT:
        if (arg_int(vm, &a[0], &i1))
            RET_INT(i1);
        break;
    case BI_CLNG:
        if (arg_long(vm, &a[0], &i1))
            RET_LNG(i1);
        break;
    case BI_CSNG: {
        double x = arg_num(vm, &a[0]);
        float f = qb_tosingle(x);
        if (qb_isinf(f) && !qb_isinf(x))
            vm_raise(vm, E_OVERFLOW);
        RET_SNG(x);
        break;
    }
    case BI_CDBL:
        RET_DBL(arg_num(vm, &a[0]));
        break;
    case BI_SQR: case BI_SIN: case BI_COS: case BI_TAN: case BI_ATN: case BI_EXP: case BI_LOG: {
        double x = arg_num(vm, &a[0]), r = 0;
        int t;
        switch (id) {
        case BI_SQR:
            if (x < 0) { vm_raise(vm, E_ILLFUNC); break; }
            r = qb_sqrt(x);
            break;
        case BI_SIN: r = qb_sin(x); break;
        case BI_COS: r = qb_cos(x); break;
        case BI_TAN: r = qb_tan(x); break;
        case BI_ATN: r = qb_atan(x); break;
        case BI_EXP:
            if (x > 88.72 && a[0].t != T_DBL) { vm_raise(vm, E_OVERFLOW); break; }
            if (x > 709.7) { vm_raise(vm, E_OVERFLOW); break; }
            r = qb_exp(x);
            break;
        case BI_LOG:
            if (x <= 0) { vm_raise(vm, E_ILLFUNC); break; }
            r = qb_log(x);
            break;
        }
        r = float_result(vm, &a[0], r, &t);
        if (t == T_DBL)
            RET_DBL(r);
        else
            RET_SNG(r);
        break;
    }
    case BI_ASC: {
        QStr *s = arg_str(vm, &a[0]);
        if (!vm->err && !qs_len(s)) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        RET_INT(s ? (unsigned char)s->d[0] : 0);
        break;
    }
    case BI_CHR:
        if (arg_int(vm, &a[0], &i1)) {
            if (i1 < 0 || i1 > 255) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            char c = (char)i1;
            RET_STR(qs_make(&c, 1));
        }
        break;
    case BI_CSRLIN:
        RET_INT(vm->scr->crow);
        break;
    case BI_POS:
        RET_INT(vm->scr->ccol > vm->scr->wrap ? vm->scr->wrap : vm->scr->ccol);
        break;
    case BI_CVI: case BI_CVL: case BI_CVS: case BI_CVD: case BI_CVSMBF: case BI_CVDMBF: {
        QStr *s = arg_str(vm, &a[0]);
        int need = id == BI_CVI ? 2 : (id == BI_CVD || id == BI_CVDMBF) ? 8 : 4;
        if (vm->err)
            break;
        if (qs_len(s) < need) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        const uint8_t *b = (const uint8_t *)s->d;
        switch (id) {
        case BI_CVI: { int16_t v; memcpy(&v, b, 2); RET_INT(v); break; }
        case BI_CVL: { int32_t v; memcpy(&v, b, 4); RET_LNG(v); break; }
        case BI_CVS: { float v; memcpy(&v, b, 4); RET_SNG(v); break; }
        case BI_CVD: { double v; memcpy(&v, b, 8); RET_DBL(v); break; }
        case BI_CVSMBF: RET_SNG(mbf_to_single(b)); break;
        case BI_CVDMBF: RET_DBL(mbf_to_double(b)); break;
        }
        break;
    }
    case BI_MKI: case BI_MKL: case BI_MKS: case BI_MKD: case BI_MKSMBF: case BI_MKDMBF: {
        uint8_t b[8];
        int len = 0;
        switch (id) {
        case BI_MKI: if (arg_int(vm, &a[0], &i1)) { int16_t v = (int16_t)i1; memcpy(b, &v, 2); } len = 2; break;
        case BI_MKL: if (arg_long(vm, &a[0], &i1)) memcpy(b, &i1, 4); len = 4; break;
        case BI_MKS: { float f = qb_tosingle(arg_num(vm, &a[0])); memcpy(b, &f, 4); len = 4; break; }
        case BI_MKD: { double d = arg_num(vm, &a[0]); memcpy(b, &d, 8); len = 8; break; }
        case BI_MKSMBF: single_to_mbf(qb_tosingle(arg_num(vm, &a[0])), b); len = 4; break;
        case BI_MKDMBF: double_to_mbf(arg_num(vm, &a[0]), b); len = 8; break;
        }
        if (!vm->err)
            RET_STR(qs_make((char *)b, len));
        break;
    }
    case BI_COMMAND: {
        const char *c = plat_command_line();
        QStr *s = qs_cstr(c ? c : "");
        QStr *u = str_upper(s, 1);
        qs_unref(s);
        RET_STR(u);
        break;
    }
    case BI_DATE: {
        int y, m, d;
        plat_date(&y, &m, &d);
        RET_STR(two_digits(m, d, y, '-', 1));
        break;
    }
    case BI_TIME: {
        int h, m, s;
        plat_time(&h, &m, &s);
        RET_STR(two_digits(h, m, s, ':', 0));
        break;
    }
    case BI_TIMER:
        RET_SNG(plat_timer());
        break;
    case BI_ENVIRON: {
        const char *v;
        if (a[0].t == T_STR) {
            char name[128];
            int l = qs_len(a[0].s);
            if (l > 127) l = 127;
            memcpy(name, qs_ptr(a[0].s), l);
            name[l] = 0;
            v = plat_getenv(name);
        } else {
            if (!arg_int(vm, &a[0], &i1))
                break;
            if (i1 < 1 || i1 > 255) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            v = plat_getenv_index(i1);
        }
        RET_STR(v ? qs_cstr(v) : 0);
        break;
    }
    case BI_EOF:
        RET_INT(rt_file_eof(vm, &a[0]));
        break;
    case BI_ERDEV:
        RET_INT(0);
        break;
    case BI_ERDEVS:
        RET_STR(0);
        break;
    case BI_ERL:
        RET_LNG(vm->erl);
        break;
    case BI_ERR:
        RET_INT(vm->errnum);
        break;
    case BI_FILEATTR: {
        QFile *f = get_file(vm, &a[0]);
        if (!f)
            break;
        arg_int(vm, &a[1], &i1);
        RET_LNG(i1 == 1 ? f->mode : i1 == 2 ? (int32_t)(f - vm->files) : 0);
        break;
    }
    case BI_FRE:
        if (a[0].t == T_STR)
            RET_LNG(58000);
        else {
            arg_long(vm, &a[0], &i1);
            RET_LNG(i1 == -2 ? 2000 : i1 == -1 ? 350000 : 58000);
        }
        break;
    case BI_FREEFILE: {
        int k = 1;
        while (k < QB_MAXFILES && vm->files[k].open)
            k++;
        if (k >= QB_MAXFILES)
            vm_raise(vm, E_TOOMANY);
        RET_INT(k);
        break;
    }
    case BI_HEX: case BI_OCT:
        if (arg_long(vm, &a[0], &i1)) {
            uint32_t v = (uint32_t)i1;
            if (i1 >= -32768 && i1 < 0 && a[0].t == T_INT)
                v &= 0xFFFF;
            else if (i1 >= -32768 && i1 < 0 && a[0].t != T_LNG)
                v &= 0xFFFF;
            RET_STR(radix_str(v, id == BI_HEX ? 16 : 8));
        }
        break;
    case BI_INKEY: {
        int k = plat_key_poll();
        if (k == KEY_BREAK) {
            vm_raise(vm, E_BREAK);
            break;
        }
        if (k < 0) {
            if (++vm->inkey_idle >= 256) {
                vm->inkey_idle = 0;
                plat_sleep(0.001);
            }
            RET_STR(0);
            break;
        }
        vm->inkey_idle = 0;
        if (k >= 0x100) {
            char b[2] = { 0, (char)(k & 0xFF) };
            RET_STR(qs_make(b, 2));
        } else {
            char c = (char)k;
            RET_STR(qs_make(&c, 1));
        }
        break;
    }
    case BI_INP:
        if (arg_long(vm, &a[0], &i1))
            RET_INT(port_in(vm, i1 & 0xFFFF));
        break;
    case BI_INPUTS:
        if (arg_int(vm, &a[0], &i1)) {
            QStr *s = rt_input_chars(vm, i1, n > 1 ? &a[1] : 0);
            RET_STR(s);
        }
        break;
    case BI_INSTR: {
        int start = 1;
        Val *s1 = &a[0], *s2 = &a[1];
        if (n == 3) {
            if (!arg_long(vm, &a[0], &i1))
                break;
            if (i1 < 1 || i1 > 32767) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            start = i1;
            s1 = &a[1];
            s2 = &a[2];
        }
        QStr *h = arg_str(vm, s1), *nd = arg_str(vm, s2);
        if (vm->err)
            break;
        int hl = qs_len(h), nl = qs_len(nd);
        int r = 0;
        if (start > hl)
            r = 0;
        else if (nl == 0)
            r = start;
        else {
            for (int i = start - 1; i + nl <= hl; i++)
                if (!memcmp(h->d + i, nd->d, nl)) {
                    r = i + 1;
                    break;
                }
        }
        RET_INT(r);
        break;
    }
    case BI_LBOUND: case BI_UBOUND: {
        QArray *arr;
        memcpy(&arr, a[0].p, sizeof arr);
        int dim = 1;
        if (n > 1) {
            if (!arg_int(vm, &a[1], &i1))
                break;
            dim = i1;
        }
        if (!arr || dim < 1 || dim > arr->nd) {
            vm_raise(vm, E_SUBSCRIPT);
            break;
        }
        int lb = arr->lb[dim - 1];
        RET_INT(id == BI_LBOUND ? lb : lb + arr->ext[dim - 1] - 1);
        break;
    }
    case BI_LCASE: case BI_UCASE: {
        QStr *s = arg_str(vm, &a[0]);
        if (!vm->err)
            RET_STR(str_upper(s, id == BI_UCASE));
        break;
    }
    case BI_LEFT: case BI_RIGHT: {
        QStr *s = arg_str(vm, &a[0]);
        if (!arg_long(vm, &a[1], &i1) || vm->err)
            break;
        if (i1 < 0) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        int l = qs_len(s);
        if (i1 >= l)
            RET_STR(qs_ref(s));
        else
            RET_STR(qs_make(s->d + (id == BI_LEFT ? 0 : l - i1), i1));
        break;
    }
    case BI_MID: {
        QStr *s = arg_str(vm, &a[0]);
        if (!arg_long(vm, &a[1], &i1) || vm->err)
            break;
        int32_t len = 0x7FFFFFFF;
        if (n > 2 && !arg_long(vm, &a[2], &len))
            break;
        if (i1 < 1 || len < 0) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        int l = qs_len(s);
        if (i1 > l) {
            RET_STR(0);
            break;
        }
        if (len > l - i1 + 1)
            len = l - i1 + 1;
        RET_STR(qs_make(s->d + i1 - 1, len));
        break;
    }
    case BI_LTRIM: case BI_RTRIM: {
        QStr *s = arg_str(vm, &a[0]);
        if (vm->err)
            break;
        int l = qs_len(s), b = 0, e = l;
        if (id == BI_LTRIM)
            while (b < l && s->d[b] == ' ')
                b++;
        else
            while (e > 0 && s->d[e - 1] == ' ')
                e--;
        RET_STR(qs_make(qs_ptr(s) + b, e - b));
        break;
    }
    case BI_LEN:
        RET_INT(qs_len(a[0].s));
        break;
    case BI_LOC: case BI_LOF: case BI_SEEK: {
        QFile *f = get_file(vm, &a[0]);
        if (!f)
            break;
        if (id == BI_LOF)
            RET_LNG((int32_t)plat_fsize(f->h));
        else if (id == BI_SEEK)
            RET_LNG(f->mode == FM_RANDOM ? (int32_t)(f->pos / f->reclen + 1) : (int32_t)(f->pos + 1));
        else
            RET_LNG(f->mode == FM_RANDOM ? (int32_t)f->lastrec
                    : f->mode == FM_BINARY ? (int32_t)f->pos : (int32_t)(f->pos / 128));
        break;
    }
    case BI_LPOS:
        RET_INT(1);
        break;
    case BI_PEEK:
        if (arg_long(vm, &a[0], &i1))
            RET_INT(mem_peek(vm, (uint32_t)(vm->defseg * 16 + (i1 & 0xFFFF))));
        break;
    case BI_PEN: case BI_STICK: case BI_STRIG:
        RET_INT(0);
        break;
    case BI_PLAY:
        RET_INT(vm->soundbg ? plat_sound_queued_notes() : 0);
        break;
    case BI_PMAP:
        if (arg_int(vm, &a[1], &i1))
            RET_SNG(gfx_pmap(vm, arg_num(vm, &a[0]), i1));
        break;
    case BI_POINT: {
        double v = gfx_point(vm, a, n);
        if (n == 1)
            RET_SNG(v);
        else
            RET_INT((int)v);
        break;
    }
    case BI_RND: {
        double x = n ? arg_num(vm, &a[0]) : 1;
        if (x < 0) {
            float f = qb_tosingle(x);
            uint32_t bits;
            memcpy(&bits, &f, 4);
            vm->rnd_seed = (bits + (bits >> 24)) & 0xFFFFFF;
        }
        if (x == 0)
            RET_SNG(vm->rnd_last);
        else
            RET_SNG(rnd_next(vm));
        break;
    }
    case BI_SCREEN: {
        int32_t r, c, z = 0;
        if (!arg_int(vm, &a[0], &r) || !arg_int(vm, &a[1], &c))
            break;
        if (n > 2 && !arg_int(vm, &a[2], &z))
            break;
        Screen *s = vm->scr;
        if (r < 1 || r > s->rows || c < 1 || c > s->cols) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        int i = (r - 1) * s->cols + c - 1;
        RET_INT(z ? s->attrs[s->apage][i] : s->chars[s->apage][i]);
        break;
    }
    case BI_SETMEM:
        RET_LNG(350000);
        break;
    case BI_SPACE: case BI_STRING: {
        if (!arg_long(vm, &a[0], &i1))
            break;
        if (i1 < 0 || i1 > 32767) {
            vm_raise(vm, E_ILLFUNC);
            break;
        }
        int c = ' ';
        if (id == BI_STRING) {
            if (a[1].t == T_STR) {
                if (!qs_len(a[1].s)) {
                    vm_raise(vm, E_ILLFUNC);
                    break;
                }
                c = (unsigned char)a[1].s->d[0];
            } else {
                if (!arg_int(vm, &a[1], &i2))
                    break;
                if (i2 < 0 || i2 > 255) {
                    vm_raise(vm, E_ILLFUNC);
                    break;
                }
                c = i2;
            }
        }
        if (!i1) {
            RET_STR(0);
            break;
        }
        QStr *s = qs_new(i1);
        memset(s->d, c, i1);
        RET_STR(s);
        break;
    }
    case BI_STR: {
        char buf[64];
        if (a[0].t == T_STR) {
            vm_raise(vm, E_TYPEMISMATCH);
            break;
        }
        int l = fmt_number(val_num(&a[0]), a[0].t, buf, 0);
        RET_STR(qs_make(buf, l));
        break;
    }
    case BI_VAL: {
        QStr *s = arg_str(vm, &a[0]);
        if (vm->err)
            break;
        int used, ty;
        double v = parse_number(qs_ptr(s), qs_len(s), &used, &ty);
        RET_DBL(v);
        break;
    }
    case BI_VARPTR: case BI_VARSEG: case BI_SADD: {
        int off = 0;
        if (id == BI_SADD) {
            QStr *s;
            memcpy(&s, a[0].p, sizeof s);
            if (!s) {
                RET_INT(0);
                break;
            }
            int k = region_for(vm, (uint8_t *)s->d, s->len);
            RET_INT((int)((uint8_t *)s->d - vm->ptrs[k].p));
            break;
        }
        int k = ref_region(vm, &a[0], &off);
        if (vm->err)
            break;
        if (id == BI_VARSEG)
            RET_INT(0x1000 * (k + 1));
        else
            RET_INT((int16_t)off);
        break;
    }
    case BI_VARPTRS: {
        int k = vm->vref_n;
        for (int i = 0; i < vm->vref_n; i++)
            if (vm->vref[i].p == a[0].p) {
                k = i;
                break;
            }
        if (k == vm->vref_n) {
            if (vm->vref_n >= 64) {
                vm_raise(vm, E_OUTOFMEM);
                break;
            }
            vm->vref_n++;
        }
        vm->vref[k].p = a[0].p;
        vm->vref[k].t = a[0].rt;
        char b[3] = { 3, (char)k, 0 };
        RET_STR(qs_make(b, 3));
        break;
    }
    case BI_IOCTLS:
        RET_STR(0);
        break;
    default:
        vm_raise(vm, E_ILLFUNC);
        break;
    }
    for (int i = 0; i < n; i++)
        val_free(&a[i]);
    vm->sp -= n;
    *vm_push(vm) = res;
}

/* -------------------------------------------------------------- statements */
static void do_screen(VM *vm, Val *a)
{
    Screen *s = vm->scr;
    int32_t mode = s->mode, ap = -1, vp = -1;
    if (has(&a[0]) && !arg_int(vm, &a[0], &mode))
        return;
    if (has(&a[2]) && !arg_int(vm, &a[2], &ap))
        return;
    if (has(&a[3]) && !arg_int(vm, &a[3], &vp))
        return;
    if (ap < 0)
        ap = mode == s->mode ? s->apage : 0;
    if (vp < 0)
        vp = has(&a[2]) ? ap : (mode == s->mode ? s->vpage : 0);
    int e = scr_set_mode(s, mode, ap, vp);
    if (e)
        vm_raise(vm, e);
}

static void do_color(VM *vm, Val *a)
{
    Screen *s = vm->scr;
    int32_t fg = -1, bg = -1, bd = -1;
    if (has(&a[0]) && !arg_long(vm, &a[0], &fg))
        return;
    if (has(&a[1]) && !arg_long(vm, &a[1], &bg))
        return;
    if (has(&a[2]) && !arg_long(vm, &a[2], &bd))
        return;
    switch (s->mode) {
    case 0:
        if ((fg != -1 && (fg < 0 || fg > 31)) || (bg != -1 && (bg < 0 || bg > 15))) {
            vm_raise(vm, E_ILLFUNC);
            return;
        }
        if (fg >= 0)
            s->fg = fg;
        if (bg >= 0)
            s->bg = bg;
        break;
    case 1:
        /* COLOR background, palette */
        if (fg >= 0) {
            s->border = fg & 15;
            scr_set_palette(s, 0, (int32_t)((fg & 7) | ((fg & 8) ? 56 : 0)));
        }
        if (bg >= 0) {
            s->cga_pal = bg & 1;
            static const uint8_t p1[4] = { 0, 59, 61, 63 }, p0[4] = { 0, 58, 60, 62 };
            for (int i = 1; i < 4; i++)
                scr_set_palette(s, i, s->cga_pal ? p1[i] : p0[i]);
        }
        break;
    case 2: case 11:
        vm_raise(vm, E_ILLFUNC);
        break;
    case 13:
        if (fg >= 0) {
            if (fg > 255) { vm_raise(vm, E_ILLFUNC); return; }
            s->fg = fg;
        }
        if (bg >= 0)
            vm_raise(vm, E_ILLFUNC);
        break;
    case 12:
        if (fg >= 0) {
            if (fg > 15) { vm_raise(vm, E_ILLFUNC); return; }
            s->fg = fg;
        }
        if (bg >= 0)
            vm_raise(vm, E_ILLFUNC);
        break;
    default:
        if (fg >= 0) {
            if (fg > s->maxattr) { vm_raise(vm, E_ILLFUNC); return; }
            s->fg = fg;
        }
        if (bg >= 0) {
            if (bg > 63) { vm_raise(vm, E_ILLFUNC); return; }
            scr_set_palette(s, 0, s->mode == 9 ? bg : (int32_t)((bg & 7) | ((bg & 8) ? 56 : 0)));
        }
        break;
    }
    s->dirty++;
}

static void do_locate(VM *vm, Val *a)
{
    Screen *s = vm->scr;
    int32_t row = s->crow, col = s->ccol, cur, st, sp;
    if (has(&a[0]) && !arg_int(vm, &a[0], &row))
        return;
    if (has(&a[1]) && !arg_int(vm, &a[1], &col))
        return;
    if (row < 1 || row > s->rows || col < 1 || col > s->cols + 1) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    if (col > s->cols)
        col = s->cols;
    if (has(&a[2])) {
        if (!arg_int(vm, &a[2], &cur))
            return;
        s->cursor_on = cur != 0;
        vm->cursor_user = cur != 0;
    }
    if (has(&a[3]) && arg_int(vm, &a[3], &st))
        s->cur_start = st < 0 ? 0 : st > s->ch - 1 ? s->ch - 1 : st;
    if (has(&a[4]) && arg_int(vm, &a[4], &sp))
        s->cur_stop = sp < 0 ? 0 : sp > s->ch - 1 ? s->ch - 1 : sp;
    s->crow = row;
    s->ccol = col;
    s->dirty++;
}

static void do_palette(VM *vm, Val *a, int n)
{
    Screen *s = vm->scr;
    if (s->mode == 2 && n) {
        /* SCREEN 2 accepts PALETTE on its two attributes */
    }
    if (n == 0) {
        scr_default_palette(s);
        return;
    }
    int32_t attr, col;
    if (!arg_int(vm, &a[0], &attr) || !arg_long(vm, &a[1], &col))
        return;
    int maxa = s->mode == 0 ? 15 : s->maxattr;
    if (attr < 0 || attr > maxa) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    if (col == -1)
        return;
    if (s->ega64 ? (col < 0 || col > 63) : (col < 0 || (col & ~0x3F3F3F))) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    scr_set_palette(s, attr, col);
}

static void do_palette_using(VM *vm, Val *a, int n)
{
    Screen *s = vm->scr;
    QArray *arr;
    memcpy(&arr, a[0].p, sizeof arr);
    if (!arr) {
        vm_raise(vm, E_SUBSCRIPT);
        return;
    }
    long long lin = 0, mul = 1;
    for (int d = 0; d < n - 1 && d < arr->nd; d++) {
        int32_t k;
        if (!arg_long(vm, &a[1 + d], &k))
            return;
        k -= arr->lb[d];
        if (k < 0 || k >= arr->ext[d]) {
            vm_raise(vm, E_SUBSCRIPT);
            return;
        }
        lin += k * mul;
        mul *= arr->ext[d];
    }
    int cnt = s->mode == 0 ? 16 : s->ncolors;
    for (int i = 0; i < cnt && lin + i < arr->count; i++) {
        Val v;
        load_val(&v, arr->data + (lin + i) * arr->esz, arr->t, arr->rx);
        if (v.t == T_STR) {
            val_free(&v);
            vm_raise(vm, E_TYPEMISMATCH);
            return;
        }
        double c = val_num(&v);
        if (c >= 0)
            scr_set_palette(s, i, (int32_t)c);
    }
}

static int str_to_cname(QStr *s, char *out, int max)
{
    int l = qs_len(s);
    if (l <= 0 || l >= max)
        return 0;
    memcpy(out, qs_ptr(s), l);
    out[l] = 0;
    while (l > 0 && out[l - 1] == ' ')
        out[--l] = 0;
    return l > 0;
}

static void do_files(VM *vm, Val *a)
{
    char pat[260] = "*.*";
    if (has(&a[0]) && !str_to_cname(a[0].s, pat, sizeof pat)) {
        vm_raise(vm, E_BADNAME);
        return;
    }
    char cwd[260];
    if (plat_curdir(cwd, sizeof cwd)) {
        rt_print_str(vm, cwd, (int)strlen(cwd));
        rt_print_nl(vm);
    }
    PlatDirEnt *ents = qb_alloc(512 * sizeof(PlatDirEnt));
    int k = plat_list_dir(pat, ents, 512);
    if (k <= 0) {
        qb_free(ents);
        vm_raise(vm, E_FILENOTFOUND);
        return;
    }
    Screen *s = vm->scr;
    int per = s->cols / 18;
    if (per < 1)
        per = 1;
    for (int i = 0; i < k; i++) {
        char buf[32];
        int n = qb_snprintf(buf, sizeof buf, "%-12s%s", ents[i].name, ents[i].isdir ? "<DIR> " : "      ");
        rt_print_str(vm, buf, n);
        if ((i + 1) % per == 0)
            rt_print_nl(vm);
    }
    if (k % per)
        rt_print_nl(vm);
    rt_print_str(vm, " 1048576 Bytes free", 19);
    rt_print_nl(vm);
    qb_free(ents);
}

static void lrset(VM *vm, Val *a, int right)
{
    Val *r = &a[0];
    QStr *src = a[1].s;
    int len;
    if (r->rt == T_FSTR)
        len = r->rx;
    else {
        QStr *cur;
        memcpy(&cur, r->p, sizeof cur);
        len = qs_len(cur);
    }
    QStr *d = qs_new(len);
    memset(d->d, ' ', len);
    int sl = qs_len(src);
    int c = sl < len ? sl : len;
    if (c)
        memcpy(d->d + (right ? len - c : 0), src->d, c);
    Val v;
    v.t = T_STR;
    v.s = len ? d : (qs_unref(d), (QStr *)0);
    store_val(vm, r->p, r->rt, r->rx, &v);
}

static void midstmt(VM *vm, Val *a)
{
    Val *r = &a[0];
    int32_t start, len = 0x7FFFFFFF;
    if (!arg_long(vm, &a[1], &start))
        return;
    if (has(&a[2]) && !arg_long(vm, &a[2], &len))
        return;
    if (start < 1 || len < 0) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    QStr *src = a[3].s;
    if (r->rt == T_FSTR) {
        int l = r->rx;
        if (start > l) {
            vm_raise(vm, E_ILLFUNC);
            return;
        }
        int c = qs_len(src);
        if (c > len) c = len;
        if (c > l - start + 1) c = l - start + 1;
        if (c > 0)
            memcpy((uint8_t *)r->p + start - 1, src->d, c);
        return;
    }
    QStr *cur;
    memcpy(&cur, r->p, sizeof cur);
    int l = qs_len(cur);
    if (start > l) {
        vm_raise(vm, E_ILLFUNC);
        return;
    }
    int c = qs_len(src);
    if (c > len) c = len;
    if (c > l - start + 1) c = l - start + 1;
    if (c <= 0)
        return;
    QStr *nw = qs_make(cur->d, l);
    memcpy(nw->d + start - 1, src->d, c);
    Val v;
    v.t = T_STR;
    v.s = nw;
    store_val(vm, r->p, T_STR, 0, &v);
}

static void bload_bsave(VM *vm, Val *a, int save)
{
    char name[260];
    if (!str_to_cname(a[0].s, name, sizeof name)) {
        vm_raise(vm, E_BADNAME);
        return;
    }
    int32_t off = 0, len = 0;
    int err = 0;
    if (save) {
        if (!arg_long(vm, &a[1], &off) || !arg_long(vm, &a[2], &len))
            return;
        void *h = plat_fopen(name, PF_WRITE | PF_CREATE, &err);
        if (!h) {
            vm_raise(vm, err ? err : E_PATHACCESS);
            return;
        }
        uint8_t hdr[7] = { 0xFD, (uint8_t)vm->defseg, (uint8_t)(vm->defseg >> 8), (uint8_t)off, (uint8_t)(off >> 8),
                           (uint8_t)len, (uint8_t)(len >> 8) };
        plat_fwrite(h, hdr, 7);
        for (int i = 0; i < (len & 0xFFFF); i++) {
            uint8_t b = (uint8_t)mem_peek(vm, (uint32_t)(vm->defseg * 16 + ((off + i) & 0xFFFF)));
            plat_fwrite(h, &b, 1);
        }
        plat_fclose(h);
        return;
    }
    void *h = plat_fopen(name, PF_READ, &err);
    if (!h) {
        vm_raise(vm, err ? err : E_FILENOTFOUND);
        return;
    }
    uint8_t hdr[7];
    if (plat_fread(h, hdr, 7) != 7 || hdr[0] != 0xFD) {
        plat_fclose(h);
        vm_raise(vm, E_BADMODE);
        return;
    }
    int seg = vm->defseg;
    off = hdr[3] | (hdr[4] << 8);
    if (has(&a[1]))
        arg_long(vm, &a[1], &off);
    else
        seg = hdr[1] | (hdr[2] << 8);
    len = hdr[5] | (hdr[6] << 8);
    uint8_t *buf = qb_alloc(len + 1);
    int got = plat_fread(h, buf, len);
    plat_fclose(h);
    for (int i = 0; i < got; i++)
        mem_poke(vm, (uint32_t)(seg * 16 + ((off + i) & 0xFFFF)), buf[i]);
    qb_free(buf);
}

void rt_sc(VM *vm, int id, int n)
{
    Val *a = &vm->st[vm->sp - n];
    Screen *s = vm->scr;
    int32_t i1 = 0, i2 = 0;
    int keep_args = 0;
    switch (id) {
    case QBS_CLS: {
        int what = -1;
        if (has(&a[0])) {
            if (!arg_int(vm, &a[0], &i1))
                break;
            if (i1 < 0 || i1 > 2) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            what = i1;
        }
        if (what < 0)
            what = s->view_on && s->mode != 0 ? 1 : (s->vtop != 1 || s->vbot != s->rows - 1) ? 2 : 0;
        if (what == 1 && s->mode == 0)
            what = 0;
        scr_cls(s, what);
        if (what != 2) {
            s->lastx = s->win_on ? (s->wx1 + s->wx2) / 2 : (s->view_on && !s->vscreen ? (s->vx2 - s->vx1) / 2
                                                                               : (s->vx1 + s->vx2) / 2);
            s->lasty = s->win_on ? (s->wy1 + s->wy2) / 2 : (s->view_on && !s->vscreen ? (s->vy2 - s->vy1) / 2
                                                                               : (s->vy1 + s->vy2) / 2);
        }
        if (what == 1) {
            s->crow = s->vtop;
            s->ccol = 1;
        }
        break;
    }
    case QBS_LOCATE: do_locate(vm, a); break;
    case QBS_COLOR: do_color(vm, a); break;
    case QBS_SCREEN: do_screen(vm, a); break;
    case QBS_WIDTH: {
        int32_t c = 0, r = 0;
        if (has(&a[0]) && !arg_int(vm, &a[0], &c))
            break;
        if (has(&a[1]) && !arg_int(vm, &a[1], &r))
            break;
        int e = scr_set_width(s, c, r);
        if (e)
            vm_raise(vm, e);
        break;
    }
    case QBS_VIEWPRINT:
        if (n == 0) {
            s->vtop = 1;
            s->vbot = s->rows > 1 ? s->rows - 1 : 1;
        } else {
            if (!arg_int(vm, &a[0], &i1) || !arg_int(vm, &a[1], &i2))
                break;
            if (i1 < 1 || i2 > s->rows || i1 > i2) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            s->vtop = i1;
            s->vbot = i2;
        }
        s->crow = s->vtop;
        s->ccol = 1;
        break;
    case QBS_VIEW: gfx_view(vm, a, n); break;
    case QBS_WINDOW: gfx_window(vm, a, n); break;
    case QBS_PSET: gfx_pset(vm, a, n, 0); break;
    case QBS_PRESET: gfx_pset(vm, a, n, 1); break;
    case QBS_LINE: gfx_line(vm, a, n); break;
    case QBS_CIRCLE: gfx_circle(vm, a, n); break;
    case QBS_PAINT: gfx_paint(vm, a, n); break;
    case QBS_DRAW: gfx_draw(vm, a[0].s); break;
    case QBS_GGET: gfx_get(vm, a, n); break;
    case QBS_GPUT: gfx_put(vm, a, n); break;
    case QBS_PALETTE: do_palette(vm, a, n); break;
    case QBS_PALUSING: do_palette_using(vm, a, n); break;
    case QBS_PCOPY:
        if (arg_int(vm, &a[0], &i1) && arg_int(vm, &a[1], &i2)) {
            if (i1 < 0 || i2 < 0 || i1 >= s->npages || i2 >= s->npages) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            if (i1 != i2) {
                memcpy(s->chars[i2], s->chars[i1], (size_t)s->cols * s->rows);
                memcpy(s->attrs[i2], s->attrs[i1], (size_t)s->cols * s->rows);
                if (s->pix[i1])
                    memcpy(s->pix[i2], s->pix[i1], (size_t)s->w * s->h);
            }
            s->dirty++;
        }
        break;
    case QBS_BEEP: snd_beep(vm); break;
    case QBS_SOUND:
        snd_sound(vm, arg_num(vm, &a[0]), arg_num(vm, &a[1]));
        break;
    case QBS_PLAY: snd_play(vm, qs_ptr(a[0].s), qs_len(a[0].s)); break;
    case QBS_PLAYEV:
        if (n == 2) {
            arg_int(vm, &a[0], &i1);
            vm->play_count = i1;
            vm->play_pc = a[1].i;
        } else {
            arg_int(vm, &a[0], &i1);
            vm->play_state = i1;
        }
        break;
    case QBS_RANDOMIZE:
        if (n == 0) {
            /* ask for a seed, as the original does */
            for (;;) {
                rt_print_str(vm, "Random-number seed (-32768 to 32767)? ", 38);
                Val *ref = vm_push(vm);
                double seed = 0;
                (void)ref;
                vm->sp--;
                QStr *line = 0;
                /* reuse the INPUT line editor through a temporary variable */
                uint8_t slot[SLOT];
                memset(slot, 0, sizeof slot);
                Val *pr = vm_push(vm);
                pr->t = T_NONE;
                Val *rv = vm_push(vm);
                rv->t = T_REF;
                rv->rt = T_STR;
                rv->rx = 0;
                rv->p = slot;
                rt_line_input(vm, 0, 0, 0);
                if (vm->status == VM_BREAK) {
                    keep_args = 1;
                    return;
                }
                memcpy(&line, slot, sizeof line);
                int used, ty;
                seed = parse_number(qs_ptr(line), qs_len(line), &used, &ty);
                qs_unref(line);
                randomize(vm, seed);
                break;
            }
        } else
            randomize(vm, arg_num(vm, &a[0]));
        break;
    case QBS_SLEEP: {
        double t = 0;
        if (has(&a[0]))
            t = arg_num(vm, &a[0]);
        if (vm->err)
            break;
        if (t <= 0)
            plat_sleep_key(-1);
        else
            plat_sleep_key(t);
        if (plat_break_requested())
            vm_raise(vm, E_BREAK);
        break;
    }
    case QBS_OPEN: rt_open(vm, a); break;
    case QBS_CLOSE:
        if (n == 0)
            rt_close_all(vm);
        for (int i = 0; i < n; i++) {
            if (!arg_int(vm, &a[i], &i1))
                break;
            if (i1 < 1 || i1 >= QB_MAXFILES) {
                vm_raise(vm, E_BADFILE);
                break;
            }
            file_close(vm, i1);
        }
        break;
    case QBS_RESET: rt_close_all(vm); break;
    case QBS_FGET: rt_fgetput(vm, a, 0); break;
    case QBS_FPUT: rt_fgetput(vm, a, 1); break;
    case QBS_SEEK: {
        QFile *f = get_file(vm, &a[0]);
        if (!f)
            break;
        double p = arg_num(vm, &a[1]);
        if (p < 1) {
            vm_raise(vm, E_BADRECNUM);
            break;
        }
        if (f->mode == FM_RANDOM) {
            f->lastrec = (int64_t)p - 1;
            f->pos = (int64_t)(p - 1) * f->reclen;
        } else
            f->pos = (int64_t)p - 1;
        f->bufn = f->bufp = 0;
        f->eofhit = 0;
        break;
    }
    case QBS_FIELD: rt_field(vm, a, n); break;
    case QBS_LSET: case QBS_RSET: lrset(vm, a, id == QBS_RSET); break;
    case QBS_MIDSTMT: midstmt(vm, a); break;
    case QBS_KILL: {
        char name[260];
        if (!str_to_cname(a[0].s, name, sizeof name)) {
            vm_raise(vm, E_BADNAME);
            break;
        }
        int wild = 0;
        for (char *p = name; *p; p++)
            if (*p == '*' || *p == '?')
                wild = 1;
        if (wild) {
            PlatDirEnt *ents = qb_alloc(256 * sizeof(PlatDirEnt));
            int k = plat_list_dir(name, ents, 256);
            if (k <= 0)
                vm_raise(vm, E_FILENOTFOUND);
            /* keep the directory part of the pattern */
            char dir[260];
            int dl = 0;
            for (int i = 0; name[i]; i++)
                if (name[i] == '\\' || name[i] == '/' || name[i] == ':')
                    dl = i + 1;
            for (int i = 0; i < k; i++) {
                if (ents[i].isdir)
                    continue;
                qb_snprintf(dir, sizeof dir, "%.*s%s", dl, name, ents[i].name);
                plat_remove(dir);
            }
            qb_free(ents);
        } else {
            int e = plat_remove(name);
            if (e)
                vm_raise(vm, e);
        }
        break;
    }
    case QBS_NAME: {
        char from[260], to[260];
        if (!str_to_cname(a[0].s, from, sizeof from) || !str_to_cname(a[1].s, to, sizeof to)) {
            vm_raise(vm, E_BADNAME);
            break;
        }
        int e = plat_rename(from, to);
        if (e)
            vm_raise(vm, e);
        break;
    }
    case QBS_MKDIR: case QBS_RMDIR: case QBS_CHDIR: {
        char name[260];
        if (!str_to_cname(a[0].s, name, sizeof name)) {
            vm_raise(vm, E_BADNAME);
            break;
        }
        int e = id == QBS_MKDIR ? plat_mkdir(name) : id == QBS_RMDIR ? plat_rmdir(name) : plat_chdir(name);
        if (e)
            vm_raise(vm, e);
        break;
    }
    case QBS_FILES: do_files(vm, a); break;
    case QBS_POKE:
        if (arg_long(vm, &a[0], &i1) && arg_int(vm, &a[1], &i2)) {
            if (i2 < 0 || i2 > 255) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            mem_poke(vm, (uint32_t)(vm->defseg * 16 + (i1 & 0xFFFF)), i2);
        }
        break;
    case QBS_DEFSEG:
        if (!has(&a[0]))
            vm->defseg = 0;
        else if (arg_long(vm, &a[0], &i1))
            vm->defseg = i1 & 0xFFFF;
        break;
    case QBS_OUT:
        if (arg_long(vm, &a[0], &i1) && arg_int(vm, &a[1], &i2))
            port_out(vm, i1 & 0xFFFF, i2 & 0xFF);
        break;
    case QBS_WAIT: {
        int32_t port, andm, xorm = 0;
        if (!arg_long(vm, &a[0], &port) || !arg_int(vm, &a[1], &andm))
            break;
        if (has(&a[2]) && !arg_int(vm, &a[2], &xorm))
            break;
        port &= 0xFFFF;
        if (port == 0x3DA && (andm & 8)) {
            if (!(xorm & 8))
                plat_vsync();
            break;
        }
        for (int i = 0; i < 100000; i++) {
            if (((port_in(vm, port) ^ xorm) & andm) != 0)
                break;
            if ((i & 1023) == 1023) {
                plat_sleep(0.001);
                if (plat_break_requested()) {
                    vm_raise(vm, E_BREAK);
                    break;
                }
            }
        }
        break;
    }
    case QBS_SHELL: {
        char cmd[512] = "";
        if (has(&a[0])) {
            int l = qs_len(a[0].s);
            if (l > 511)
                l = 511;
            memcpy(cmd, qs_ptr(a[0].s), l);
            cmd[l] = 0;
        }
        int e = plat_shell(cmd);
        if (e)
            vm_raise(vm, e);
        break;
    }
    case QBS_ERROR:
        if (arg_int(vm, &a[0], &i1)) {
            if (i1 < 1 || i1 > 255)
                vm_raise(vm, E_ILLFUNC);
            else
                vm_raise(vm, i1);
        }
        break;
    case QBS_ONTIMER:
        if (arg_long(vm, &a[0], &i1)) {
            if (i1 < 1 || i1 > 86400) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            vm->timer_interval = i1;
            vm->timer_pc = a[1].i;
            vm->timer_next = plat_timer() + i1;
        }
        break;
    case QBS_TIMERON:
        if (vm->timer_state != 2)
            vm->timer_next = plat_timer() + vm->timer_interval;
        vm->timer_state = 1;
        break;
    case QBS_TIMEROFF: vm->timer_state = 0; break;
    case QBS_TIMERSTOP: vm->timer_state = 2; break;
    case QBS_ONKEY:
        if (arg_int(vm, &a[0], &i1)) {
            if (i1 < 1 || i1 > 31) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            vm->key_pc[i1] = a[1].i;
            update_key_any(vm);
        }
        break;
    case QBS_KEYON: case QBS_KEYOFF: case QBS_KEYSTOP:
        if (arg_int(vm, &a[0], &i1)) {
            int st = id == QBS_KEYON ? 1 : id == QBS_KEYOFF ? 0 : 2;
            if (i1 == 0) {
                for (int k = 1; k < 32; k++)
                    vm->key_state[k] = st;
            } else if (i1 >= 1 && i1 < 32)
                vm->key_state[i1] = st;
            else
                vm_raise(vm, E_ILLFUNC);
            update_key_any(vm);
        }
        break;
    case QBS_KEYSET:
        if (arg_int(vm, &a[0], &i1)) {
            if (i1 >= 15 && i1 <= 25) {
                QStr *k = a[1].s;
                if (qs_len(k) >= 2)
                    vm->key_defs[i1] = KEY_EXT((unsigned char)k->d[1]);
            } else if (i1 < 1 || i1 > 31)
                vm_raise(vm, E_ILLFUNC);
        }
        break;
    case QBS_KEYLIST: case QBS_KEYDISP: case QBS_STRIGON: case QBS_PENON: case QBS_LOCK: case QBS_UNLOCK:
    case QBS_TRON: case QBS_TROFF:
        break;
    case QBS_CLEAR: {
        /* clear variables and files, then rerun the array initialisation */
        int pc = vm->pc;
        for (int i = 0; i < n; i++)
            val_free(&a[i]);
        vm->sp -= n;
        n = 0;
        keep_args = 1;
        Prog *p = vm->p;
        for (int i = 0; i < p->ngcleans; i++) {
            uint8_t *slot = vm->g + p->gcleans[i].off;
            if (p->gcleans[i].kind == CL_STR) {
                QStr *q;
                memcpy(&q, slot, sizeof q);
                qs_unref(q);
            } else {
                QArray *q;
                memcpy(&q, slot, sizeof q);
                arr_free(q);
            }
        }
        memset(vm->g, 0, vm->gcap);
        rt_close_all(vm);
        vm->gsp = 0;
        GosubEnt *g = &vm->gs[vm->gsp++];
        g->retpc = pc;
        g->csp = vm->csp;
        g->event = 0;
        g->stmt = vm->stmt;
        vm->pc = p->code[1];
        vm->timer_state = 0;
        vm->onerr_pc = 0;
        break;
    }
    case QBS_ENVIRON: {
        char buf[512];
        int l = qs_len(a[0].s);
        if (l > 511)
            l = 511;
        memcpy(buf, qs_ptr(a[0].s), l);
        buf[l] = 0;
        if (!plat_setenv(buf))
            vm_raise(vm, E_ILLFUNC);
        break;
    }
    case QBS_CALLABS:
        qb_strlcpy(vm->errmsg, "CALL ABSOLUTE (machine code) is not supported", sizeof vm->errmsg);
        vm_raise(vm, E_ADVANCED);
        break;
    case QBS_INTERRUPT:
        vm_raise(vm, E_ADVANCED);
        break;
    case QBS_CHAIN:
        vm_raise(vm, E_ADVANCED);
        break;
    case QBS_RUN:
        if (a[0].t == T_STR) {
            vm_raise(vm, E_ADVANCED);
            break;
        }
        val_free(&a[0]);
        vm->sp -= n;
        keep_args = 1;
        rt_restart(vm, has(&a[0]) ? a[0].i : 0);
        break;
    case QBS_BLOAD: bload_bsave(vm, a, 0); break;
    case QBS_BSAVE: bload_bsave(vm, a, 1); break;
    case QBS_SYSTEM:
        vm->exit_system = 1;
        vm->status = VM_END;
        break;
    default:
        vm_raise(vm, E_ILLFUNC);
        break;
    }
    if (!keep_args) {
        for (int i = 0; i < n; i++)
            val_free(&a[i]);
        vm->sp -= n;
    }
}
