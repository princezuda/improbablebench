/* Bytecode interpreter: values, arithmetic with BASIC's typing rules,
 * variables, arrays, calls, error trapping, events and the debugger hooks. */
#include "qb.h"
#include "vmint.h"

#define FSTACK_SIZE (4 * 1024 * 1024)
#define MAX_CALLS 20000

static const struct { int code; const char *msg; } errmsgs[] = {
    { 1, "NEXT without FOR" }, { 2, "Syntax error" }, { 3, "RETURN without GOSUB" },
    { 4, "Out of DATA" }, { 5, "Illegal function call" }, { 6, "Overflow" }, { 7, "Out of memory" },
    { 8, "Label not defined" }, { 9, "Subscript out of range" }, { 10, "Duplicate definition" },
    { 11, "Division by zero" }, { 12, "Illegal in direct mode" }, { 13, "Type mismatch" },
    { 14, "Out of string space" }, { 16, "String formula too complex" }, { 17, "Cannot continue" },
    { 18, "Function not defined" }, { 19, "No RESUME" }, { 20, "RESUME without error" },
    { 24, "Device timeout" }, { 25, "Device fault" }, { 26, "FOR without NEXT" }, { 27, "Out of paper" },
    { 28, "Out of stack space" }, { 29, "WHILE without WEND" }, { 30, "WEND without WHILE" },
    { 33, "Duplicate label" }, { 35, "Subprogram not defined" }, { 37, "Argument-count mismatch" },
    { 38, "Array not defined" }, { 40, "Variable required" }, { 50, "FIELD overflow" },
    { 51, "Internal error" }, { 52, "Bad file name or number" }, { 53, "File not found" },
    { 54, "Bad file mode" }, { 55, "File already open" }, { 56, "FIELD statement active" },
    { 57, "Device I/O error" }, { 58, "File already exists" }, { 59, "Bad record length" },
    { 61, "Disk full" }, { 62, "Input past end of file" }, { 63, "Bad record number" },
    { 64, "Bad file name" }, { 67, "Too many files" }, { 68, "Device unavailable" },
    { 69, "Communication-buffer overflow" }, { 70, "Permission denied" }, { 71, "Disk not ready" },
    { 72, "Disk-media error" }, { 73, "Advanced feature unavailable" }, { 74, "Rename across disks" },
    { 75, "Path/File access error" }, { 76, "Path not found" }, { 0, 0 }
};

const char *qb_errmsg(int code)
{
    for (int i = 0; errmsgs[i].msg; i++)
        if (errmsgs[i].code == code)
            return errmsgs[i].msg;
    return "Unprintable error";
}

void vm_raise(VM *vm, int code)
{
    if (!vm->err)
        vm->err = code;
}

/* ------------------------------------------------------------ conversions */
int to_int16(VM *vm, double x, int32_t *out)
{
    double r = qb_round_even(x);
    if (!(r >= -32768.0 && r <= 32767.0)) {
        vm_raise(vm, E_OVERFLOW);
        *out = 0;
        return 0;
    }
    *out = (int32_t)r;
    return 1;
}

int to_int32(VM *vm, double x, int32_t *out)
{
    double r = qb_round_even(x);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) {
        vm_raise(vm, E_OVERFLOW);
        *out = 0;
        return 0;
    }
    *out = (int32_t)r;
    return 1;
}

/* numeric conversion in place; strings raise Type mismatch */
void conv_val(VM *vm, Val *v, int t)
{
    if (v->t == t)
        return;
    if (v->t == T_STR || v->t == T_NONE || !(t >= T_INT && t <= T_DBL)) {
        if (t == T_STR && v->t == T_STR)
            return;
        vm_raise(vm, E_TYPEMISMATCH);
        return;
    }
    double x = val_num(v);
    switch (t) {
    case T_INT: {
        int32_t i;
        if (v->t == T_INT)
            return;
        to_int16(vm, x, &i);
        v->i = i;
        break;
    }
    case T_LNG: {
        int32_t i;
        if (v->t == T_INT) {
            v->t = T_LNG;
            return;
        }
        to_int32(vm, x, &i);
        v->i = i;
        break;
    }
    case T_SNG: {
        float f = qb_tosingle(x);
        if (qb_isinf(f) && !qb_isinf(x))
            vm_raise(vm, E_OVERFLOW);
        v->d = f;
        break;
    }
    case T_DBL:
        v->d = x;
        break;
    }
    v->t = (uint8_t)t;
}

/* --------------------------------------------------------------- storage */
void load_val(Val *v, const uint8_t *a, int t, int rx)
{
    switch (t) {
    case T_INT: { int16_t x; memcpy(&x, a, 2); v->t = T_INT; v->i = x; return; }
    case T_LNG: { int32_t x; memcpy(&x, a, 4); v->t = T_LNG; v->i = x; return; }
    case T_SNG: { float x; memcpy(&x, a, 4); v->t = T_SNG; v->d = x; return; }
    case T_DBL: { double x; memcpy(&x, a, 8); v->t = T_DBL; v->d = x; return; }
    case T_STR: { QStr *s; memcpy(&s, a, sizeof s); v->t = T_STR; v->s = qs_ref(s); return; }
    case T_FSTR: v->t = T_STR; v->s = qs_make((const char *)a, rx); return;
    }
    v->t = T_INT;
    v->i = 0;
}

/* stores v (consumed) into storage of type t */
void store_val(VM *vm, uint8_t *a, int t, int rx, Val *v)
{
    if (t == T_STR || t == T_FSTR) {
        if (v->t != T_STR) {
            vm_raise(vm, E_TYPEMISMATCH);
            val_free(v);
            return;
        }
        if (t == T_STR) {
            QStr *old;
            memcpy(&old, a, sizeof old);
            memcpy(a, &v->s, sizeof v->s);
            qs_unref(old);
        } else {
            int n = qs_len(v->s);
            if (n > rx)
                n = rx;
            if (n)
                memcpy(a, v->s->d, n);
            if (n < rx)
                memset(a + n, ' ', rx - n);
            qs_unref(v->s);
        }
        v->t = T_NONE;
        return;
    }
    if (v->t == T_STR || v->t == T_NONE) {
        vm_raise(vm, E_TYPEMISMATCH);
        val_free(v);
        return;
    }
    switch (t) {
    case T_INT: {
        int32_t i;
        if (v->t == T_INT)
            i = v->i;
        else
            to_int16(vm, val_num(v), &i);
        int16_t s = (int16_t)i;
        memcpy(a, &s, 2);
        return;
    }
    case T_LNG: {
        int32_t i;
        if (v->t == T_INT || v->t == T_LNG)
            i = v->i;
        else
            to_int32(vm, val_num(v), &i);
        memcpy(a, &i, 4);
        return;
    }
    case T_SNG: {
        double x = val_num(v);
        float f = qb_tosingle(x);
        if (qb_isinf(f) && !qb_isinf(x))
            vm_raise(vm, E_OVERFLOW);
        memcpy(a, &f, 4);
        return;
    }
    case T_DBL: {
        double x = val_num(v);
        memcpy(a, &x, 8);
        return;
    }
    }
    vm_raise(vm, E_TYPEMISMATCH);
}

uint8_t *slot_addr(VM *vm, int where, int off)
{
    if (where == 0)
        return vm->g + off;
    if (where == 1)
        return vm->fp + off;
    uint8_t *p;
    memcpy(&p, vm->fp + off, sizeof p);
    return p;
}

/* ----------------------------------------------------------------- arrays */
QArray *arr_new(VM *vm, int t, int rx, int nd, const int32_t *lb, const int32_t *ub, int dyn)
{
    long long count = 1;
    for (int i = 0; i < nd; i++) {
        if (ub[i] < lb[i]) {
            vm_raise(vm, E_SUBSCRIPT);
            return 0;
        }
        count *= (long long)ub[i] - lb[i] + 1;
        if (count > 64 * 1024 * 1024) {
            vm_raise(vm, E_OUTOFMEM);
            return 0;
        }
    }
    int esz = t == T_STR ? SLOT : type_size(vm->p, t, rx);
    if (esz <= 0)
        esz = 1;
    if (count * esz > 256LL * 1024 * 1024) {
        vm_raise(vm, E_OUTOFMEM);
        return 0;
    }
    QArray *a = qb_alloc(sizeof(QArray));
    a->t = t;
    a->rx = rx;
    a->esz = esz;
    a->nd = nd;
    a->count = (int)count;
    a->dyn = dyn;
    for (int i = 0; i < nd; i++) {
        a->lb[i] = lb[i];
        a->ext[i] = ub[i] - lb[i] + 1;
    }
    a->data = qb_alloc((size_t)count * esz + 8);
    if (!a->data) {
        qb_free(a);
        vm_raise(vm, E_OUTOFMEM);
        return 0;
    }
    if (t == T_FSTR)
        memset(a->data, 0, (size_t)count * esz);
    return a;
}

void arr_clear(QArray *a)
{
    if (a->t == T_STR) {
        for (int i = 0; i < a->count; i++) {
            QStr *s;
            memcpy(&s, a->data + (size_t)i * a->esz, sizeof s);
            qs_unref(s);
        }
    }
    memset(a->data, 0, (size_t)a->count * a->esz);
}

void arr_free(QArray *a)
{
    if (!a)
        return;
    arr_clear(a);
    qb_free(a->data);
    qb_free(a);
}

/* ------------------------------------------------------------- arithmetic */
static int rank(int t) { return t == T_INT ? 1 : t == T_LNG ? 2 : t == T_SNG ? 3 : 4; }

static int int_operands(VM *vm, Val *a, Val *b, int32_t *x, int32_t *y, int *is16)
{
    *is16 = a->t == T_INT && b->t == T_INT;
    if (*is16) {
        *x = a->i;
        *y = b->i;
        return 1;
    }
    if (a->t == T_INT || a->t == T_LNG)
        *x = a->i;
    else if (!to_int32(vm, a->d, x))
        return 0;
    if (b->t == T_INT || b->t == T_LNG)
        *y = b->i;
    else if (!to_int32(vm, b->d, y))
        return 0;
    return 1;
}

static int set_float(Val *r, double v, int t)
{
    if (t == T_SNG) {
        float f = qb_tosingle(v);
        r->t = T_SNG;
        r->d = f;
        if (qb_isinf(f) || qb_isnan(f))
            return E_OVERFLOW;
        return 0;
    }
    r->t = T_DBL;
    r->d = v;
    if (qb_isinf(v) || qb_isnan(v))
        return E_OVERFLOW;
    return 0;
}

/* r = a op b; returns an error code (0 = ok). Operands are not freed. */
int vm_binop(int op, Val *a, Val *b, Val *r)
{
    if (a->t == T_STR || b->t == T_STR) {
        if (a->t != T_STR || b->t != T_STR)
            return E_TYPEMISMATCH;
        int c;
        switch (op) {
        case OP_ADD:
            r->t = T_STR;
            r->s = qs_cat(a->s, b->s);
            return 0;
        case OP_EQ: c = qs_cmp(a->s, b->s) == 0; break;
        case OP_NE: c = qs_cmp(a->s, b->s) != 0; break;
        case OP_LT: c = qs_cmp(a->s, b->s) < 0; break;
        case OP_GT: c = qs_cmp(a->s, b->s) > 0; break;
        case OP_LE: c = qs_cmp(a->s, b->s) <= 0; break;
        case OP_GE: c = qs_cmp(a->s, b->s) >= 0; break;
        default: return E_TYPEMISMATCH;
        }
        r->t = T_INT;
        r->i = c ? -1 : 0;
        return 0;
    }
    if (a->t < T_INT || a->t > T_DBL || b->t < T_INT || b->t > T_DBL)
        return E_TYPEMISMATCH;
    int rt = rank(a->t) > rank(b->t) ? a->t : b->t;
    switch (op) {
    case OP_ADD: case OP_SUB: case OP_MUL:
        if (rt == T_INT || rt == T_LNG) {
            long long x = a->i, y = b->i, v;
            v = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
            if (rt == T_INT && (v < -32768 || v > 32767))
                return E_OVERFLOW;
            if (v < -2147483648LL || v > 2147483647LL)
                return E_OVERFLOW;
            r->t = (uint8_t)rt;
            r->i = (int32_t)v;
            return 0;
        } else {
            double x = val_num(a), y = val_num(b);
            double v = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
            return set_float(r, v, rt);
        }
    case OP_DIV: {
        double x = val_num(a), y = val_num(b);
        if (y == 0)
            return E_DIVZERO;
        return set_float(r, x / y, rt == T_DBL ? T_DBL : T_SNG);
    }
    case OP_POW: {
        int e;
        double v = qb_pow(val_num(a), val_num(b), &e);
        if (e)
            return e;
        return set_float(r, v, rt == T_DBL ? T_DBL : T_SNG);
    }
    case OP_IDIV: case OP_MOD: {
        VM dummy;
        memset(&dummy, 0, sizeof dummy);
        int32_t x, y;
        int is16;
        if (!int_operands(&dummy, a, b, &x, &y, &is16))
            return dummy.err;
        if (y == 0)
            return E_DIVZERO;
        long long v = op == OP_IDIV ? (long long)x / y : (long long)x % y;
        if (is16 && (v < -32768 || v > 32767))
            return E_OVERFLOW;
        if (v > 2147483647LL)
            return E_OVERFLOW;
        r->t = is16 ? T_INT : T_LNG;
        r->i = (int32_t)v;
        return 0;
    }
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE: {
        int c;
        if ((a->t == T_INT || a->t == T_LNG) && (b->t == T_INT || b->t == T_LNG)) {
            int32_t x = a->i, y = b->i;
            c = op == OP_EQ ? x == y : op == OP_NE ? x != y : op == OP_LT ? x < y : op == OP_GT ? x > y
              : op == OP_LE ? x <= y : x >= y;
        } else {
            double x = val_num(a), y = val_num(b);
            if (a->t == T_SNG && b->t != T_DBL)
                y = qb_tosingle(y);
            if (b->t == T_SNG && a->t != T_DBL)
                x = qb_tosingle(x);
            c = op == OP_EQ ? x == y : op == OP_NE ? x != y : op == OP_LT ? x < y : op == OP_GT ? x > y
              : op == OP_LE ? x <= y : x >= y;
        }
        r->t = T_INT;
        r->i = c ? -1 : 0;
        return 0;
    }
    case OP_AND: case OP_OR: case OP_XOR: case OP_EQV: case OP_IMP: {
        VM dummy;
        memset(&dummy, 0, sizeof dummy);
        int32_t x, y, v;
        int is16;
        if (!int_operands(&dummy, a, b, &x, &y, &is16))
            return dummy.err;
        switch (op) {
        case OP_AND: v = x & y; break;
        case OP_OR: v = x | y; break;
        case OP_XOR: v = x ^ y; break;
        case OP_EQV: v = ~(x ^ y); break;
        default: v = (~x) | y; break;
        }
        if (is16)
            v = (int16_t)v;
        r->t = is16 ? T_INT : T_LNG;
        r->i = v;
        return 0;
    }
    }
    return E_SYNTAX;
}

int vm_unop(int op, Val *a, Val *r)
{
    if (a->t < T_INT || a->t > T_DBL)
        return E_TYPEMISMATCH;
    if (op == OP_NEG) {
        switch (a->t) {
        case T_INT:
            if (a->i == -32768)
                return E_OVERFLOW;
            r->t = T_INT;
            r->i = -a->i;
            return 0;
        case T_LNG:
            if (a->i == (int32_t)0x80000000)
                return E_OVERFLOW;
            r->t = T_LNG;
            r->i = -a->i;
            return 0;
        default:
            r->t = a->t;
            r->d = -a->d;
            return 0;
        }
    }
    if (op == OP_NOT) {
        if (a->t == T_INT) {
            r->t = T_INT;
            r->i = (int16_t)~a->i;
            return 0;
        }
        int32_t x;
        if (a->t == T_LNG)
            x = a->i;
        else {
            VM d;
            memset(&d, 0, sizeof d);
            if (!to_int32(&d, a->d, &x))
                return d.err;
        }
        r->t = T_LNG;
        r->i = ~x;
        return 0;
    }
    return E_SYNTAX;
}

/* -------------------------------------------------------------- lifecycle */
VM *vm_new(Prog *p, Screen *scr)
{
    VM *vm = qb_alloc(sizeof(VM));
    vm->scr = scr;
    vm->stcap = 1024;
    vm->st = qb_alloc(vm->stcap * sizeof(Val));
    vm->cscap = 256;
    vm->cs = qb_alloc(vm->cscap * sizeof(CallFrame));
    vm->gscap = 256;
    vm->gs = qb_alloc(vm->gscap * sizeof(GosubEnt));
    vm->fscap = FSTACK_SIZE;
    vm->fstack = qb_alloc(vm->fscap);
    vm->rnd_seed = 0x50000;
    vm_set_prog(vm, p);
    return vm;
}

static void free_globals(VM *vm)
{
    Prog *p = vm->p;
    if (!vm->g || !p)
        return;
    for (int i = 0; i < p->ngcleans; i++) {
        uint8_t *a = vm->g + p->gcleans[i].off;
        if (p->gcleans[i].kind == CL_STR) {
            QStr *s;
            memcpy(&s, a, sizeof s);
            qs_unref(s);
        } else {
            QArray *arr;
            memcpy(&arr, a, sizeof arr);
            arr_free(arr);
        }
        memset(a, 0, SLOT);
    }
}

void vm_set_prog(VM *vm, Prog *p)
{
    free_globals(vm);
    vm->p = p;
    qb_free(vm->g);
    vm->g = 0;
    if (!p)
        return;
    vm->gcap = p->gsize + 16;
    vm->g = qb_alloc(vm->gcap);
    vm_reset(vm);
}

void vm_reset(VM *vm)
{
    while (vm->sp > 0)
        val_free(&vm->st[--vm->sp]);
    /* unwind frames */
    while (vm->csp > 0) {
        CallFrame *f = &vm->cs[vm->csp - 1];
        vm_frame_cleanup(vm, f->proc);
        vm->fp = f->fp;
        vm->csp--;
    }
    free_globals(vm);
    if (vm->g)
        memset(vm->g, 0, vm->gcap);
    rt_close_all(vm);
    vm->fp = vm->fstack;
    vm->fsp = 0;
    vm->gsp = 0;
    vm->pc = vm->p ? vm->p->entry : 0;
    vm->stmt = 0;
    vm->stmt_sp = 0;
    vm->err = 0;
    vm->errnum = 0;
    vm->erl = 0;
    vm->onerr_pc = 0;
    vm->in_handler = 0;
    vm->outch = 0;
    vm->dataptr = 0;
    vm->timer_state = 0;
    vm->timer_busy = 0;
    vm->timer_pc = 0;
    vm->key_busy = 0;
    memset(vm->key_pc, 0, sizeof vm->key_pc);
    memset(vm->key_state, 0, sizeof vm->key_state);
    vm->status = VM_RUNNING;
    vm->defseg = 0;
    vm->play_octave = 4;
    vm->play_len = 4;
    vm->play_tempo = 120;
    vm->play_mode = 1;
    vm->soundbg = 0;
    vm->using_active = 0;
    if (vm->using_fmt) {
        qs_unref(vm->using_fmt);
        vm->using_fmt = 0;
    }
    vm->resume_skip_bp = 0;
    vm->ptrs_n = 0;
    vm->vref_n = 0;
    vm->last_arr = 0;
    vm->exit_system = 0;
    vm->key_any = 0;
    vm->play_state = 0;
    vm->play_busy = 0;
}

void vm_free(VM *vm)
{
    if (!vm)
        return;
    vm_reset(vm);
    free_globals(vm);
    qb_free(vm->g);
    qb_free(vm->st);
    qb_free(vm->cs);
    qb_free(vm->gs);
    qb_free(vm->fstack);
    qb_free(vm->mem);
    qb_free(vm->bp);
    qb_free(vm);
}

int vm_cur_line(VM *vm)
{
    if (!vm->p || vm->stmt < 0 || vm->stmt >= vm->p->nstmts)
        return -1;
    return vm->p->stmts[vm->stmt].line;
}

/* --------------------------------------------------------------- frames */
void vm_frame_cleanup(VM *vm, int proc)
{
    QProc *pr = &vm->p->procs[proc];
    for (int i = 0; i < pr->ncleanup; i++) {
        QClean *c = &vm->p->cleans[pr->cleanup0 + i];
        uint8_t *a = vm->fp + c->off;
        if (c->kind == CL_STR) {
            QStr *s;
            memcpy(&s, a, sizeof s);
            qs_unref(s);
        } else {
            QArray *arr;
            memcpy(&arr, a, sizeof arr);
            arr_free(arr);
        }
        memset(a, 0, SLOT);
    }
}

/* ---------------------------------------------------------------- stack */
static inline Val *push(VM *vm)
{
    if (vm->sp >= vm->stcap) {
        vm->stcap *= 2;
        vm->st = qb_realloc(vm->st, vm->stcap * sizeof(Val));
    }
    return &vm->st[vm->sp++];
}

Val *vm_push(VM *vm) { return push(vm); }

void vm_push_int(VM *vm, int t, int32_t v)
{
    Val *r = push(vm);
    r->t = (uint8_t)t;
    r->i = v;
}

void vm_push_num(VM *vm, int t, double v)
{
    Val *r = push(vm);
    r->t = (uint8_t)t;
    if (t == T_INT || t == T_LNG)
        r->i = (int32_t)v;
    else
        r->d = t == T_SNG ? qb_tosingle(v) : v;
}

void vm_push_str(VM *vm, QStr *s)
{
    Val *r = push(vm);
    r->t = T_STR;
    r->s = s;
}

static void gosub_push(VM *vm, int retpc, int event)
{
    if (vm->gsp >= vm->gscap) {
        if (vm->gscap >= 65536) {
            vm_raise(vm, 28);
            return;
        }
        vm->gscap *= 2;
        vm->gs = qb_realloc(vm->gs, vm->gscap * sizeof(GosubEnt));
    }
    GosubEnt *g = &vm->gs[vm->gsp++];
    g->retpc = retpc;
    g->csp = vm->csp;
    g->event = event;
    g->stmt = vm->stmt;
}

static int gosub_pop(VM *vm)
{
    if (vm->gsp == 0 || vm->gs[vm->gsp - 1].csp != vm->csp) {
        vm_raise(vm, E_RETWOGOSUB);
        return -1;
    }
    GosubEnt *g = &vm->gs[--vm->gsp];
    if (g->event == 1)
        vm->timer_busy = 0;
    else if (g->event == 2)
        vm->key_busy = 0;
    else if (g->event == 3)
        vm->play_busy = 0;
    vm->stmt = g->stmt;
    return g->retpc;
}

/* ---------------------------------------------------------------- events */
static int check_events(VM *vm, int pc)
{
    if (vm->timer_state == 1 && !vm->timer_busy && vm->timer_pc) {
        double now = plat_timer();
        if (now < vm->timer_next - 43200)
            now += 86400;
        if (now >= vm->timer_next) {
            vm->timer_next = now + vm->timer_interval;
            vm->timer_busy = 1;
            gosub_push(vm, pc, 1);
            return vm->timer_pc;
        }
    }
    if (vm->key_any && !vm->key_busy) {
        int k = plat_key_peek();
        if (k > 0) {
            int n = rt_key_trap(vm, k);
            if (n > 0 && vm->key_state[n] == 1 && vm->key_pc[n]) {
                plat_key_poll();
                vm->key_busy = 1;
                gosub_push(vm, pc, 2);
                return vm->key_pc[n];
            }
        }
    }
    if (vm->play_state == 1 && vm->play_pc && !vm->play_busy) {
        if (plat_sound_queued_notes() < vm->play_count) {
            vm->play_busy = 1;
            gosub_push(vm, pc, 3);
            return vm->play_pc;
        }
    }
    return -1;
}

/* ---------------------------------------------------------- error trap */
static int stmt_next_pc(VM *vm, int stmt)
{
    Prog *p = vm->p;
    if (stmt < 0 || stmt >= p->nstmts)
        return -1;
    int n = p->stmts[stmt].next;
    if (n < 0)
        return -1;
    return p->stmts[n].pc;
}

/* returns 1 to continue at vm->pc, 0 to stop */
static int handle_error(VM *vm)
{
    int code = vm->err;
    vm->err = 0;
    if (code == E_BREAK) {
        vm->status = VM_BREAK;
        return 0;
    }
    Prog *p = vm->p;
    if (vm->onerr_pc && !vm->in_handler) {
        vm->errnum = code;
        vm->erl = vm->stmt >= 0 && vm->stmt < p->nstmts ? p->stmts[vm->stmt].basline : 0;
        vm->err_stmt = vm->stmt;
        vm->err_csp = vm->csp;
        while (vm->sp > vm->stmt_sp)
            val_free(&vm->st[--vm->sp]);
        vm->outch = 0;
        if (vm->onerr_pc == -1) {
            int n = stmt_next_pc(vm, vm->stmt);
            if (n < 0) {
                vm->status = VM_END;
                return 0;
            }
            vm->pc = n;
            return 1;
        }
        vm->in_handler = 1;
        vm->pc = vm->onerr_pc;
        return 1;
    }
    vm->errnum = code;
    vm->errline = vm_cur_line(vm);
    qb_strlcpy(vm->errmsg, qb_errmsg(code), sizeof vm->errmsg);
    vm->status = VM_ERROR;
    return 0;
}

/* ------------------------------------------------------------ main loop */
#define POP() (&vm->st[--vm->sp])
#define TOP() (&vm->st[vm->sp - 1])

int vm_run(VM *vm)
{
    Prog *p = vm->p;
    if (!p) {
        vm->status = VM_END;
        return VM_END;
    }
    int32_t *code = p->code;
    int pc = vm->pc;
    vm->status = VM_RUNNING;
    for (;;) {
        if (vm->err) {
            vm->pc = pc;
            if (!handle_error(vm))
                return vm->status;
            pc = vm->pc;
            continue;
        }
        int op = code[pc++];
        switch (op) {
        case OP_NOP:
            break;
        case OP_LINE: {
            int idx = code[pc++];
            vm->stmt = idx;
            vm->stmt_sp = vm->sp;
            if (++vm->icount >= 512) {
                vm->icount = 0;
                if (plat_break_requested() || vm->break_req) {
                    vm->break_req = 0;
                    vm->pc = pc - 2;
                    vm->status = VM_BREAK;
                    vm->resume_skip_bp = 1;
                    return VM_BREAK;
                }
            }
            if (vm->timer_state == 1 || vm->key_any || vm->play_state == 1) {
                int t = check_events(vm, pc - 2);
                if (t >= 0) {
                    pc = t;
                    break;
                }
            }
            if (vm->step || vm->bp) {
                int line = p->stmts[idx].line;
                int stop = 0;
                if (vm->step == 1)
                    stop = 1;
                else if (vm->step == 2 && vm->csp <= vm->step_depth)
                    stop = 1;
                if (vm->bp && line >= 0 && line < vm->nbp && vm->bp[line])
                    stop = 1;
                if (stop) {
                    if (vm->resume_skip_bp) {
                        vm->resume_skip_bp = 0;
                    } else {
                        vm->pc = pc - 2;
                        vm->pause_line = line;
                        vm->status = VM_PAUSED;
                        vm->resume_skip_bp = 1;
                        return VM_PAUSED;
                    }
                }
            } else
                vm->resume_skip_bp = 0;
            break;
        }
        case OP_PUSHI: case OP_PUSHL: {
            Val *v = push(vm);
            v->t = op == OP_PUSHI ? T_INT : T_LNG;
            v->i = code[pc++];
            break;
        }
        case OP_PUSHS: case OP_PUSHD: {
            Val *v = push(vm);
            v->t = op == OP_PUSHS ? T_SNG : T_DBL;
            v->d = p->nums[code[pc++]];
            break;
        }
        case OP_PUSHSTR: {
            int i = code[pc++];
            Val *v = push(vm);
            v->t = T_STR;
            v->s = qs_make(p->pool + p->strs[2 * i], p->strs[2 * i + 1]);
            break;
        }
        case OP_PUSHNONE: {
            Val *v = push(vm);
            v->t = T_NONE;
            break;
        }
        case OP_POP:
            val_free(POP());
            break;
        case OP_DUP: {
            Val v = *TOP();
            if (v.t == T_STR)
                qs_ref(v.s);
            *push(vm) = v;
            break;
        }
        case OP_LD: {
            int where = code[pc], off = code[pc + 1], t = code[pc + 2], rx = code[pc + 3];
            pc += 4;
            load_val(push(vm), slot_addr(vm, where, off), t, rx);
            break;
        }
        case OP_ST: {
            int where = code[pc], off = code[pc + 1], t = code[pc + 2], rx = code[pc + 3];
            pc += 4;
            Val *v = POP();
            store_val(vm, slot_addr(vm, where, off), t, rx, v);
            break;
        }
        case OP_REF: {
            int where = code[pc], off = code[pc + 1], t = code[pc + 2], rx = code[pc + 3];
            pc += 4;
            Val *v = push(vm);
            v->t = T_REF;
            v->rt = (uint8_t)t;
            v->rx = rx;
            v->p = slot_addr(vm, where, off);
            break;
        }
        case OP_AREF: {
            int where = code[pc], off = code[pc + 1];
            pc += 2;
            Val *v = push(vm);
            v->t = T_AREF;
            v->p = slot_addr(vm, where, off);
            break;
        }
        case OP_ARR: {
            int where = code[pc], off = code[pc + 1], ni = code[pc + 2];
            pc += 3;
            QArray *a;
            memcpy(&a, slot_addr(vm, where, off), sizeof a);
            Val *ix = &vm->st[vm->sp - ni];
            if (!a || a->nd != ni) {
                vm->sp -= ni;
                vm_raise(vm, E_SUBSCRIPT);
                break;
            }
            long long lin = 0, mul = 1;
            int bad = 0;
            for (int d = 0; d < ni; d++) {
                int32_t k;
                if (ix[d].t == T_INT || ix[d].t == T_LNG)
                    k = ix[d].i;
                else if (!to_int32(vm, val_num(&ix[d]), &k)) {
                    bad = 1;
                    break;
                }
                k -= a->lb[d];
                if (k < 0 || k >= a->ext[d]) {
                    bad = 1;
                    break;
                }
                lin += k * mul;
                mul *= a->ext[d];
            }
            vm->sp -= ni;
            if (bad) {
                vm_raise(vm, E_SUBSCRIPT);
                break;
            }
            Val *v = push(vm);
            v->t = T_REF;
            v->rt = (uint8_t)a->t;
            v->rx = a->rx;
            v->p = a->data + lin * a->esz;
            vm->last_arr = a;
            break;
        }
        case OP_FIELD: {
            int off = code[pc], t = code[pc + 1], rx = code[pc + 2];
            pc += 3;
            Val *v = TOP();
            v->p = (uint8_t *)v->p + off;
            v->rt = (uint8_t)t;
            v->rx = rx;
            break;
        }
        case OP_LDREF: {
            Val *v = TOP();
            uint8_t *a = v->p;
            load_val(v, a, v->rt, v->rx);
            break;
        }
        case OP_STREF: {
            Val *v = POP();
            Val *r = POP();
            store_val(vm, r->p, r->rt, r->rx, v);
            break;
        }
        case OP_COPYREC: {
            int size = code[pc++];
            Val *src = POP();
            Val *dst = POP();
            if (size < 0) {
                int a = type_size(p, dst->rt, dst->rx), b = type_size(p, src->rt, src->rx);
                size = a < b ? a : b;
                memset(dst->p, ' ', a);
            }
            memmove(dst->p, src->p, size);
            break;
        }
        case OP_CONV:
            conv_val(vm, TOP(), code[pc++]);
            break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_IDIV: case OP_MOD: case OP_POW:
        case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        case OP_AND: case OP_OR: case OP_XOR: case OP_EQV: case OP_IMP: {
            Val *b = POP();
            Val *a = TOP();
            /* fast integer paths */
            if (a->t == T_INT && b->t == T_INT) {
                int32_t x = a->i, y = b->i, r;
                switch (op) {
                case OP_ADD: r = x + y; if (r < -32768 || r > 32767) goto slow; a->i = r; continue;
                case OP_SUB: r = x - y; if (r < -32768 || r > 32767) goto slow; a->i = r; continue;
                case OP_EQ: a->i = x == y ? -1 : 0; continue;
                case OP_NE: a->i = x != y ? -1 : 0; continue;
                case OP_LT: a->i = x < y ? -1 : 0; continue;
                case OP_GT: a->i = x > y ? -1 : 0; continue;
                case OP_LE: a->i = x <= y ? -1 : 0; continue;
                case OP_GE: a->i = x >= y ? -1 : 0; continue;
                case OP_AND: a->i = x & y; continue;
                case OP_OR: a->i = x | y; continue;
                }
            }
        slow:;
            Val r;
            int e = vm_binop(op, a, b, &r);
            val_free(a);
            val_free(b);
            if (e) {
                a->t = T_INT;
                a->i = 0;
                vm_raise(vm, e);
            } else
                *a = r;
            break;
        }
        case OP_NEG: case OP_NOT: {
            Val *a = TOP();
            Val r;
            int e = vm_unop(op, a, &r);
            if (e) {
                val_free(a);
                a->t = T_INT;
                a->i = 0;
                vm_raise(vm, e);
            } else
                *a = r;
            break;
        }
        case OP_JMP:
            pc = code[pc];
            break;
        case OP_JZ: case OP_JNZ: {
            Val *v = POP();
            int z;
            if (v->t == T_INT || v->t == T_LNG)
                z = v->i == 0;
            else if (v->t == T_SNG || v->t == T_DBL)
                z = v->d == 0;
            else {
                val_free(v);
                vm_raise(vm, E_TYPEMISMATCH);
                pc++;
                break;
            }
            if ((op == OP_JZ) == z)
                pc = code[pc];
            else
                pc++;
            break;
        }
        case OP_GOSUB:
            gosub_push(vm, pc + 1, 0);
            pc = code[pc];
            break;
        case OP_RETURN: {
            int r = gosub_pop(vm);
            if (r >= 0)
                pc = r;
            break;
        }
        case OP_RETURNTO: {
            int target = code[pc++];
            if (gosub_pop(vm) >= 0)
                pc = target;
            break;
        }
        case OP_ONGOTO: case OP_ONGOSUB: {
            int n = code[pc];
            Val *v = POP();
            int32_t k;
            if (v->t == T_STR) {
                val_free(v);
                vm_raise(vm, E_TYPEMISMATCH);
                break;
            }
            if (!to_int32(vm, val_num(v), &k))
                break;
            if (k < 0 || k > 255) {
                vm_raise(vm, E_ILLFUNC);
                break;
            }
            int after = pc + 1 + n;
            if (k >= 1 && k <= n) {
                if (op == OP_ONGOSUB)
                    gosub_push(vm, after, 0);
                pc = code[pc + k];
            } else
                pc = after;
            break;
        }
        case OP_CALL: {
            int proc = code[pc], nargs = code[pc + 1];
            pc += 2;
            QProc *pr = &p->procs[proc];
            if (!pr->defined) {
                vm->sp -= nargs;
                vm_raise(vm, E_SUBUNDEF);
                break;
            }
            int fsz = (pr->frame + 15) & ~15;
            if (vm->fsp + fsz > vm->fscap || vm->csp >= MAX_CALLS) {
                vm_raise(vm, 28);
                break;
            }
            uint8_t *nfp = vm->fstack + vm->fsp;
            memset(nfp, 0, fsz);
            Val *args = &vm->st[vm->sp - nargs];
            for (int i = 0; i < nargs; i++) {
                QParam *pm = &p->params[pr->param0 + i];
                Val *a = &args[i];
                if (pm->mode == PM_ARRAY || pm->t == T_UDT || (pm->mode == PM_REF && a->t == T_REF) ||
                    (pm->t == T_NONE && (a->t == T_REF || a->t == T_AREF))) {
                    memcpy(nfp + pm->off, &a->p, sizeof a->p);
                } else if (pm->mode == PM_REF) {
                    uint8_t *tmp = nfp + pm->tmpoff;
                    store_val(vm, tmp, pm->t, pm->rx, a);
                    memcpy(nfp + pm->off, &tmp, sizeof tmp);
                } else {
                    store_val(vm, nfp + pm->off, pm->t, pm->rx, a);
                }
            }
            vm->sp -= nargs;
            if (vm->csp >= vm->cscap) {
                vm->cscap *= 2;
                vm->cs = qb_realloc(vm->cs, vm->cscap * sizeof(CallFrame));
            }
            CallFrame *f = &vm->cs[vm->csp++];
            f->proc = proc;
            f->retpc = pc;
            f->gsp0 = vm->gsp;
            f->fp = vm->fp;
            f->fsp = vm->fsp;
            f->stmt = vm->stmt;
            f->stmt_sp = vm->stmt_sp;
            f->outch = vm->outch;
            vm->outch = 0;      /* PRINT inside the procedure goes to the screen */
            vm->fp = nfp;
            vm->fsp += fsz;
            vm->stmt_sp = vm->sp;
            pc = pr->pc;
            break;
        }
        case OP_RET: {
            if (vm->csp <= 0) {
                vm->status = VM_END;
                vm->pc = pc;
                return VM_END;
            }
            CallFrame *f = &vm->cs[vm->csp - 1];
            QProc *pr = &p->procs[f->proc];
            if (pr->kind != PK_SUB)
                load_val(push(vm), vm->fp + pr->retoff, pr->rettype, pr->retrx);
            vm_frame_cleanup(vm, f->proc);
            vm->gsp = f->gsp0;
            vm->fp = f->fp;
            vm->fsp = f->fsp;
            vm->stmt = f->stmt;
            vm->stmt_sp = f->stmt_sp;
            vm->outch = f->outch;
            pc = f->retpc;
            vm->csp--;
            break;
        }
        case OP_FORCHK: case OP_FORNEXT: {
            int vw = code[pc], voff = code[pc + 1], vt = code[pc + 2];
            uint8_t *va = slot_addr(vm, vw, voff);
            uint8_t *la = slot_addr(vm, code[pc + 3], code[pc + 4]);
            int sw = code[pc + 5];
            uint8_t *sa = sw >= 0 ? slot_addr(vm, sw, code[pc + 6]) : 0;
            int target = code[pc + 7];
            int cont;
            switch (vt) {
            case T_INT: {
                int16_t v, l, s = 1;
                memcpy(&v, va, 2);
                memcpy(&l, la, 2);
                if (sa)
                    memcpy(&s, sa, 2);
                if (op == OP_FORNEXT) {
                    int32_t nv = v + s;
                    if (nv < -32768 || nv > 32767) {
                        vm_raise(vm, E_OVERFLOW);
                        cont = 0;
                        pc += 8;
                        goto fordone;
                    }
                    v = (int16_t)nv;
                    memcpy(va, &v, 2);
                }
                cont = s >= 0 ? v <= l : v >= l;
                break;
            }
            case T_LNG: {
                int32_t v, l, s = 1;
                memcpy(&v, va, 4);
                memcpy(&l, la, 4);
                if (sa)
                    memcpy(&s, sa, 4);
                if (op == OP_FORNEXT) {
                    long long nv = (long long)v + s;
                    if (nv < -2147483648LL || nv > 2147483647LL) {
                        vm_raise(vm, E_OVERFLOW);
                        cont = 0;
                        pc += 8;
                        goto fordone;
                    }
                    v = (int32_t)nv;
                    memcpy(va, &v, 4);
                }
                cont = s >= 0 ? v <= l : v >= l;
                break;
            }
            case T_SNG: {
                float v, l, s = 1;
                memcpy(&v, va, 4);
                memcpy(&l, la, 4);
                if (sa)
                    memcpy(&s, sa, 4);
                if (op == OP_FORNEXT) {
                    v = qb_tosingle((double)v + s);
                    memcpy(va, &v, 4);
                }
                cont = s >= 0 ? v <= l : v >= l;
                break;
            }
            default: {
                double v, l, s = 1;
                memcpy(&v, va, 8);
                memcpy(&l, la, 8);
                if (sa)
                    memcpy(&s, sa, 8);
                if (op == OP_FORNEXT) {
                    v += s;
                    memcpy(va, &v, 8);
                }
                cont = s >= 0 ? v <= l : v >= l;
                break;
            }
            }
            if (op == OP_FORCHK)
                pc = cont ? pc + 8 : target;
            else
                pc = cont ? target : pc + 8;
        fordone:
            break;
        }
        case OP_END:
            vm->pc = pc - 1;
            vm->status = VM_END;
            return VM_END;
        case OP_STOP:
            vm->pc = pc;
            vm->status = VM_STOPPED;
            vm->pause_line = vm_cur_line(vm);
            return VM_STOPPED;
        case OP_IMMEND:
            vm->pc = pc;
            vm->status = VM_IMMDONE;
            return VM_IMMDONE;
        case OP_BI: {
            int id = code[pc], n = code[pc + 1];
            pc += 2;
            vm->pc = pc;
            rt_bi(vm, id, n);
            break;
        }
        case OP_SC: {
            int id = code[pc], n = code[pc + 1];
            pc += 2;
            vm->pc = pc;
            vm->status = VM_RUNNING;
            rt_sc(vm, id, n);
            if (vm->status != VM_RUNNING) {
                /* END-like statements (SYSTEM) or a restart (RUN) */
                if (vm->status == VM_END)
                    return VM_END;
                vm->status = VM_RUNNING;
            }
            pc = vm->pc;
            break;
        }
        case OP_PRINT: {
            Val *v = POP();
            rt_print_val(vm, v);
            val_free(v);
            break;
        }
        case OP_PRCOMMA:
            rt_print_comma(vm);
            break;
        case OP_PRTAB: case OP_PRSPC: {
            Val *v = POP();
            int32_t n = 0;
            if (v->t == T_STR) {
                val_free(v);
                vm_raise(vm, E_TYPEMISMATCH);
                break;
            }
            to_int16(vm, val_num(v), &n);
            if (op == OP_PRTAB)
                rt_print_tab(vm, n);
            else
                rt_print_spc(vm, n);
            break;
        }
        case OP_PRNL:
            rt_print_nl(vm);
            break;
        case OP_SETOUT: {
            Val *v = POP();
            int32_t n = 0;
            if (v->t == T_STR) {
                val_free(v);
                vm_raise(vm, E_TYPEMISMATCH);
                break;
            }
            to_int16(vm, val_num(v), &n);
            if (n > 0 && (n >= QB_MAXFILES || !vm->files[n].open)) {
                vm_raise(vm, E_BADFILE);
                break;
            }
            if (n > 0 && vm->files[n].mode == FM_INPUT) {
                vm_raise(vm, E_BADMODE);
                break;
            }
            vm->outch = n;
            break;
        }
        case OP_USING: {
            Val *v = POP();
            rt_using_begin(vm, v->s);
            v->t = T_NONE;
            break;
        }
        case OP_USINGITEM: {
            Val *v = POP();
            rt_using_item(vm, v);
            val_free(v);
            break;
        }
        case OP_USINGEND:
            rt_using_end(vm, code[pc++]);
            break;
        case OP_WRITE: {
            Val *v = POP();
            rt_write_val(vm, v);
            val_free(v);
            break;
        }
        case OP_WRITESEP:
            rt_write_sep(vm);
            break;
        case OP_WRITEEND:
            rt_write_end(vm);
            break;
        case OP_INPUT: {
            int flags = code[pc], n = code[pc + 1];
            pc += 2;
            vm->pc = pc;
            rt_input(vm, flags, n, 0, 0);
            if (vm->status == VM_BREAK)
                return VM_BREAK;
            break;
        }
        case OP_LINPUT: {
            int flags = code[pc++];
            vm->pc = pc;
            rt_line_input(vm, flags, 0, 0);
            if (vm->status == VM_BREAK)
                return VM_BREAK;
            break;
        }
        case OP_READ:
            rt_read(vm);
            break;
        case OP_RESTORE:
            vm->dataptr = code[pc++];
            break;
        case OP_SWAP: {
            Val *b = POP();
            Val *a = POP();
            if (a->rt == b->rt && a->rt != T_FSTR) {
                int sz = type_size(p, a->rt, a->rx);
                uint8_t tmp[256];
                uint8_t *t = sz <= 256 ? tmp : qb_alloc(sz);
                memcpy(t, a->p, sz);
                memcpy(a->p, b->p, sz);
                memcpy(b->p, t, sz);
                if (t != tmp)
                    qb_free(t);
            } else {
                Val va, vb;
                load_val(&va, a->p, a->rt, a->rx);
                load_val(&vb, b->p, b->rt, b->rx);
                store_val(vm, a->p, a->rt, a->rx, &vb);
                store_val(vm, b->p, b->rt, b->rx, &va);
            }
            break;
        }
        case OP_ONERR: {
            int addr = code[pc++];
            vm->onerr_pc = addr;
            if (addr == 0 && vm->in_handler) {
                /* ON ERROR GOTO 0 inside a handler: report the error */
                vm->in_handler = 0;
                vm->stmt = vm->err_stmt;
                vm->err = vm->errnum;
            }
            break;
        }
        case OP_RESUME: {
            int kind = code[pc], addr = code[pc + 1];
            pc += 2;
            if (!vm->in_handler) {
                vm_raise(vm, E_RESUMEWOERR);
                break;
            }
            vm->in_handler = 0;
            vm->errnum = 0;
            if (kind == 0) {
                pc = p->stmts[vm->err_stmt].pc;
            } else if (kind == 1) {
                int n = stmt_next_pc(vm, vm->err_stmt);
                if (n < 0) {
                    vm->status = VM_END;
                    vm->pc = pc;
                    return VM_END;
                }
                pc = n;
            } else {
                /* back to module level */
                while (vm->csp > 0) {
                    CallFrame *f = &vm->cs[vm->csp - 1];
                    vm_frame_cleanup(vm, f->proc);
                    vm->gsp = f->gsp0;
                    vm->fp = f->fp;
                    vm->fsp = f->fsp;
                    vm->csp--;
                }
                while (vm->sp > 0)
                    val_free(&vm->st[--vm->sp]);
                pc = addr;
            }
            break;
        }
        case OP_DIM: case OP_REDIM: {
            int where = code[pc], off = code[pc + 1], t = code[pc + 2], rx = code[pc + 3], nd = code[pc + 4],
                flags = code[pc + 5];
            pc += 6;
            int32_t lb[MAXDIMS], ub[MAXDIMS];
            Val *b = &vm->st[vm->sp - 2 * nd];
            int bad = 0;
            for (int i = 0; i < nd; i++) {
                if (b[2 * i].t == T_STR || b[2 * i + 1].t == T_STR)
                    bad = 1;
                else {
                    to_int32(vm, val_num(&b[2 * i]), &lb[i]);
                    to_int32(vm, val_num(&b[2 * i + 1]), &ub[i]);
                }
            }
            for (int i = 0; i < 2 * nd; i++)
                val_free(&b[i]);
            vm->sp -= 2 * nd;
            if (bad) {
                vm_raise(vm, E_TYPEMISMATCH);
                break;
            }
            if (vm->err)
                break;
            uint8_t *slot = slot_addr(vm, where, off);
            QArray *a;
            memcpy(&a, slot, sizeof a);
            if (a) {
                if (op == OP_DIM && (flags & 1)) {
                    vm_raise(vm, E_DUPDEF);
                    break;
                }
                arr_free(a);
                a = 0;
                memcpy(slot, &a, sizeof a);
            }
            a = arr_new(vm, t, rx, nd, lb, ub, flags & 1 || op == OP_REDIM);
            memcpy(slot, &a, sizeof a);
            break;
        }
        case OP_ERASE: {
            int where = code[pc], off = code[pc + 1];
            pc += 2;
            uint8_t *slot = slot_addr(vm, where, off);
            QArray *a;
            memcpy(&a, slot, sizeof a);
            if (!a)
                break;
            if (a->dyn) {
                arr_free(a);
                a = 0;
                memcpy(slot, &a, sizeof a);
            } else
                arr_clear(a);
            break;
        }
        case OP_CASERANGE: {
            Val *hi = POP();
            Val *lo = POP();
            Val *v = TOP();
            Val r1, r2;
            int e1 = vm_binop(OP_GE, v, lo, &r1);
            int e2 = vm_binop(OP_LE, v, hi, &r2);
            val_free(v);
            val_free(lo);
            val_free(hi);
            v->t = T_INT;
            v->i = (!e1 && !e2 && r1.i && r2.i) ? -1 : 0;
            if (e1 || e2)
                vm_raise(vm, e1 ? e1 : e2);
            break;
        }
        default:
            vm_raise(vm, E_INTERNAL);
            break;
        }
    }
}
