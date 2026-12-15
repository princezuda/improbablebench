/* Compiler: symbols, labels, expressions, code emission, the declaration
 * pre-pass and the driver. Statements are in stmt.c.
 *
 * Errors never unwind with longjmp: once c->err is set the token stream reads
 * as end-of-line and emission stops, so every parse loop winds down on its own.
 */
#include "comp.h"

int vm_binop(int op, Val *a, Val *b, Val *r);
int vm_unop(int op, Val *a, Val *r);

/* ---------------------------------------------------------------- errors */
void cerr(Comp *c, const char *fmt, ...)
{
    if (c->err)
        return;
    c->err = 1;
    if (c->ce) {
        va_list ap;
        va_start(ap, fmt);
        qb_vsnprintf(c->ce->msg, sizeof c->ce->msg, fmt, ap);
        va_end(ap);
        c->ce->line = c->line;
        c->ce->col = c->tp < c->ntok ? c->toks[c->tp].col : 0;
    }
}

/* ---------------------------------------------------------------- tokens */
Tok *tk(Comp *c) { return c->err ? &c->eol : &c->toks[c->tp]; }
Tok *tkat(Comp *c, int ahead)
{
    if (c->err)
        return &c->eol;
    int i = c->tp + ahead;
    if (i >= c->ntok)
        i = c->ntok - 1;
    return &c->toks[i];
}
void adv(Comp *c)
{
    if (!c->err && c->toks[c->tp].k != TK_EOL)
        c->tp++;
}
int isop(Comp *c, int op) { Tok *t = tk(c); return t->k == TK_OP && t->op == op; }
int iskw(Comp *c, int kw) { Tok *t = tk(c); return t->k == TK_KW && t->kw == kw; }
int accept_op(Comp *c, int op)
{
    if (isop(c, op)) {
        adv(c);
        return 1;
    }
    return 0;
}
int accept_kw(Comp *c, int kw)
{
    if (iskw(c, kw)) {
        adv(c);
        return 1;
    }
    return 0;
}
void expect_op(Comp *c, int op)
{
    if (accept_op(c, op))
        return;
    if (op == OPC_LE)
        cerr(c, "Expected: <=");
    else
        cerr(c, "Expected: %c", op);
}
void expect_kw(Comp *c, int kw)
{
    if (!accept_kw(c, kw))
        cerr(c, "Expected: %s", kw_name(kw));
}
int at_end(Comp *c)
{
    Tok *t = tk(c);
    return t->k == TK_EOL || t->k == TK_REM || (t->k == TK_OP && t->op == ':') ||
           (c->sif && t->k == TK_KW && t->kw == KW_ELSE);
}

/* -------------------------------------------------------------- emission */
int emit(Comp *c, int w)
{
    if (c->err)
        return 0;
    VPUSH(c->p->code, c->p->ncode, c->p->capcode, w);
    return c->p->ncode - 1;
}
int pc_(Comp *c) { return c->p->ncode; }
void patch(Comp *c, int at, int value)
{
    if (!c->err && at >= 0 && at < c->p->ncode)
        c->p->code[at] = value;
}

void mark_stmt(Comp *c)
{
    if (c->sif || c->err)
        return;
    QStmt s;
    s.pc = pc_(c);
    s.line = c->line;
    s.basline = c->basline;
    s.next = -1;
    VPUSH(c->p->stmts, c->p->nstmts, c->p->capstmts, s);
    int idx = c->p->nstmts - 1;
    c->markpc = s.pc;
    if (c->laststmt >= 0)
        c->p->stmts[c->laststmt].next = idx;
    c->laststmt = idx;
    emit(c, OP_LINE);
    emit(c, idx);
}

void emit_push_num(Comp *c, double v, int t)
{
    if (t == T_INT || t == T_LNG) {
        emit(c, t == T_INT ? OP_PUSHI : OP_PUSHL);
        emit(c, (int32_t)v);
        return;
    }
    int idx = -1;
    for (int i = c->p->nnums - 1; i >= 0 && i >= c->p->nnums - 64; i--)
        if (c->p->nums[i] == v) {
            idx = i;
            break;
        }
    if (idx < 0) {
        VPUSH(c->p->nums, c->p->nnums, c->p->capnums, v);
        idx = c->p->nnums - 1;
    }
    emit(c, t == T_SNG ? OP_PUSHS : OP_PUSHD);
    emit(c, idx);
}

/* ---------------------------------------------------------------- types */
int sfx_type(int sfx)
{
    switch (sfx) {
    case '%': return T_INT;
    case '&': return T_LNG;
    case '!': return T_SNG;
    case '#': return T_DBL;
    case '$': return T_STR;
    }
    return 0;
}

int default_type(Comp *c, const char *name)
{
    int l = qb_toupper((unsigned char)name[0]) - 'A';
    if (l < 0 || l >= 26)
        return T_SNG;
    return c->deftype[l];
}

void upname(char *dst, const char *s, int n)
{
    if (n > NAMELEN - 1)
        n = NAMELEN - 1;
    for (int i = 0; i < n; i++)
        dst[i] = (char)qb_toupper((unsigned char)s[i]);
    dst[n] = 0;
}

int is_numeric(int t) { return t == T_INT || t == T_LNG || t == T_SNG || t == T_DBL; }
int is_string(int t) { return t == T_STR || t == T_FSTR; }

int find_udt(Comp *c, const char *name)
{
    for (int i = 0; i < c->p->nudts; i++) {
        int s = c->p->udts[i].name;
        if (qb_strieq(c->p->pool + c->p->strs[2 * s], name))
            return i;
    }
    return -1;
}

int find_proc(Comp *c, const char *name)
{
    for (int i = 0; i < c->npinfo; i++)
        if (!qb_strcmp(c->pinfo[i].name, name))
            return i;
    return -1;
}

/* AS <type>: returns 1 if a type was parsed */
int parse_type(Comp *c, int *t, int *rx)
{
    *rx = 0;
    Tok *k = tk(c);
    if (k->k == TK_KW) {
        switch (k->kw) {
        case KW_INTEGER: *t = T_INT; adv(c); return 1;
        case KW_LONG: *t = T_LNG; adv(c); return 1;
        case KW_SINGLE: *t = T_SNG; adv(c); return 1;
        case KW_DOUBLE: *t = T_DBL; adv(c); return 1;
        case KW_ANY: *t = T_NONE; adv(c); return 1;
        case KW_STRING:
            adv(c);
            if (accept_op(c, '*')) {
                Tok *n = tk(c);
                Val v;
                int len = 0;
                if (n->k == TK_NUM) {
                    len = (int)n->num;
                    adv(c);
                } else if (n->k == TK_ID) {
                    char nm[NAMELEN];
                    upname(nm, n->s, n->len - (n->suffix ? 1 : 0));
                    Sym *s = find_const(c, nm);
                    if (s && s->t != T_STR)
                        len = (int)s->cnum;
                    else
                        cerr(c, "Invalid constant");
                    adv(c);
                } else
                    cerr(c, "Expected: numeric constant");
                (void)v;
                if (len <= 0 || len > 32767)
                    cerr(c, "Illegal number");
                *t = T_FSTR;
                *rx = len;
            } else
                *t = T_STR;
            return 1;
        }
    }
    if (k->k == TK_ID) {
        char nm[NAMELEN];
        upname(nm, k->s, k->len);
        int u = find_udt(c, nm);
        if (u < 0 && c->checkonly) {
            adv(c);
            *t = T_SNG;
            return 1;
        }
        if (u < 0) {
            cerr(c, "Type not defined");
            return 0;
        }
        adv(c);
        *t = T_UDT;
        *rx = u;
        return 1;
    }
    cerr(c, "Expected: INTEGER or LONG or SINGLE or DOUBLE or STRING or type name");
    return 0;
}

/* --------------------------------------------------------------- symbols */
static unsigned hashname(const char *s)
{
    unsigned h = 5381;
    while (*s)
        h = h * 33 + (unsigned char)*s++;
    return h & (HASHSZ - 1);
}

Sym *new_sym(Comp *c, const char *name, int kind, int scope)
{
    Sym s;
    memset(&s, 0, sizeof s);
    qb_strlcpy(s.name, name, NAMELEN);
    s.kind = kind;
    s.scope = scope;
    s.line = c->line;
    unsigned h = hashname(name);
    s.next = c->hash[h];
    VPUSH(c->syms, c->nsyms, c->capsyms, s);
    c->hash[h] = c->nsyms - 1;
    return &c->syms[c->nsyms - 1];
}

int alloc_storage(Comp *c, int t, int rx, int global)
{
    int sz = t == T_NONE ? SLOT : type_size(c->p, t, rx);
    if (sz <= 0)
        sz = SLOT;
    int al = sz >= 8 ? 8 : sz >= 4 ? 4 : 2;
    if (global) {
        c->p->gsize = (c->p->gsize + al - 1) & ~(al - 1);
        int off = c->p->gsize;
        c->p->gsize += sz;
        return off;
    }
    c->fsize = (c->fsize + al - 1) & ~(al - 1);
    int off = c->fsize;
    c->fsize += sz;
    return off;
}

/* storage for a new variable in the current scope */
void place_sym(Comp *c, Sym *s, int arrayslot)
{
    int global = s->scope < 0 || c->proc_static || s->isstatic;
    int t = arrayslot ? T_STR : s->t;       /* array slot is a pointer slot */
    s->off = alloc_storage(c, t, arrayslot ? 0 : s->rx, global);
    s->where = global ? 0 : 1;
    /* global pointer slots are released when the program is reset */
    if (global && (arrayslot || s->t == T_STR)) {
        QClean cl;
        cl.off = s->off;
        cl.kind = arrayslot ? CL_ARR : CL_STR;
        VPUSH(c->p->gcleans, c->p->ngcleans, c->p->capgcleans, cl);
    }
    /* locals needing cleanup at return */
    if (!global && c->inproc && c->scope >= 0 && (arrayslot || s->t == T_STR)) {
        QClean cl;
        cl.off = s->off;
        cl.kind = arrayslot ? CL_ARR : CL_STR;
        VPUSH(c->p->cleans, c->p->ncleans, c->p->capcleans, cl);
    }
}

static int type_match(Sym *s, int T, const char *name, Comp *c)
{
    if (T) {
        if (s->t == T)
            return 1;
        if (T == T_STR && s->t == T_FSTR)
            return 1;
        return 0;
    }
    if (s->asdecl)
        return 1;
    return s->t == default_type(c, name);
}

static Sym *search(Comp *c, const char *name, int T, int kind, int scope, int needshared)
{
    for (int i = c->hash[hashname(name)]; i >= 0; i = c->syms[i].next) {
        Sym *s = &c->syms[i];
        if (s->scope != scope || s->kind != kind || qb_strcmp(s->name, name))
            continue;
        if (needshared && !s->shared)
            continue;
        if (type_match(s, T, name, c))
            return s;
    }
    return 0;
}

Sym *find_var(Comp *c, const char *name, int sfx, int kind, int create)
{
    int T = sfx_type(sfx);
    Sym *s = 0;
    if (c->scope >= 0)
        s = search(c, name, T, kind, c->scope, 0);
    if (!s) {
        if (c->scope < 0 || c->deffn >= 0)
            s = search(c, name, T, kind, -1, 0);
        else
            s = search(c, name, T, kind, -1, 1);
    }
    if (s || !create)
        return s;
    int scope = c->deffn >= 0 ? -1 : c->scope;
    s = new_sym(c, name, kind, scope);
    s->t = T ? T : default_type(c, name);
    s->implicit = 1;
    if (kind == SY_VAR)
        place_sym(c, s, 0);
    return s;
}

Sym *find_const(Comp *c, const char *name)
{
    int scopes[2] = { c->scope, -1 };
    for (int k = 0; k < 2; k++) {
        if (k == 0 && c->scope < 0)
            continue;
        for (int i = c->hash[hashname(name)]; i >= 0; i = c->syms[i].next) {
            Sym *s = &c->syms[i];
            if (s->kind == SY_CONST && s->scope == scopes[k] && !qb_strcmp(s->name, name))
                return s;
        }
    }
    return 0;
}

Sym *hidden_var(Comp *c, int t, int rx)
{
    char nm[16];
    qb_snprintf(nm, sizeof nm, "~T%d", c->nhidden++);
    Sym *s = new_sym(c, nm, SY_VAR, c->deffn >= 0 ? -1 : c->scope);
    s->t = t;
    s->rx = rx;
    s->asdecl = 1;
    place_sym(c, s, 0);
    return s;
}

/* declares an array symbol (not its storage allocation at run time) */
Sym *declare_array(Comp *c, const char *name, int t, int rx, int asdecl, int shared, int stat)
{
    int scope = c->deffn >= 0 ? -1 : c->scope;
    if (shared)
        scope = -1;
    Sym *s = new_sym(c, name, SY_ARR, scope);
    s->t = t;
    s->rx = rx;
    s->asdecl = asdecl;
    s->shared = shared;
    s->isstatic = stat;
    s->ndims = -1;
    place_sym(c, s, 1);
    return s;
}

/* ---------------------------------------------------------------- labels */
static int label_scope(Comp *c) { return c->inproc && c->deffn < 0 ? c->scope : -1; }

static int label_find(Comp *c, const char *name, int scope, int create)
{
    for (int i = 0; i < c->nlabels; i++)
        if (c->labels[i].scope == scope && !qb_strcmp(c->labels[i].name, name))
            return i;
    if (!create)
        return -1;
    Label l;
    memset(&l, 0, sizeof l);
    qb_strlcpy(l.name, name, NAMELEN);
    l.scope = scope;
    VPUSH(c->labels, c->nlabels, c->caplabels, l);
    return c->nlabels - 1;
}

int label_define(Comp *c, const char *name, int n)
{
    char nm[NAMELEN];
    upname(nm, name, n);
    int i = label_find(c, nm, label_scope(c), 1);
    if (c->labels[i].defined) {
        cerr(c, "Duplicate label");
        return -1;
    }
    c->labels[i].defined = 1;
    c->labels[i].pc = pc_(c);
    c->labels[i].datapos = c->p->ndata;
    c->labels[i].line = c->line;
    return i;
}

int label_ref(Comp *c, const char *name, int n, int module, int kind)
{
    char nm[NAMELEN];
    upname(nm, name, n);
    int i = label_find(c, nm, module ? -1 : label_scope(c), 1);
    Fixup f;
    f.at = emit(c, 0);
    f.label = i;
    f.line = c->line;
    f.kind = kind;
    if (!c->err)
        VPUSH(c->fix, c->nfix, c->capfix, f);
    return i;
}

/* label or line number at the current token */
void label_ref_tok(Comp *c, int kind, int module)
{
    Tok *t = tk(c);
    if (t->k == TK_NUM) {
        char buf[24];
        int n = qb_itoa((long long)t->num, buf);
        label_ref(c, buf, n, module, kind);
        adv(c);
    } else if (t->k == TK_ID) {
        label_ref(c, t->s, t->len, module, kind);
        adv(c);
    } else
        cerr(c, "Expected: label or line number");
}

/* ------------------------------------------------------------ expressions */
Node *new_node(Comp *c, int k)
{
    static Node dummy;
    if (c->nnodes >= MAXNODES) {
        cerr(c, "Expression too complex");
        memset(&dummy, 0, sizeof dummy);
        dummy.k = N_NUM;
        dummy.t = T_INT;
        return &dummy;
    }
    Node *n = &c->nodes[c->nnodes++];
    memset(n, 0, sizeof *n);
    n->k = k;
    n->col = tk(c)->col;
    return n;
}

static Node **new_args(Comp *c, int n)
{
    static Node *dummy[16];
    if (c->nargpool + n > MAXNODES) {
        cerr(c, "Expression too complex");
        return dummy;
    }
    Node **a = &c->argpool[c->nargpool];
    c->nargpool += n;
    return a;
}

static Node *num_node(Comp *c, double v, int t)
{
    Node *n = new_node(c, N_NUM);
    n->num = v;
    n->t = t;
    return n;
}

static Node *str_node(Comp *c, const char *s, int len)
{
    Node *n = new_node(c, N_STR);
    n->sidx = prog_str(c->p, s, len);
    n->t = T_STR;
    return n;
}

int node_const(Comp *c, Node *n, Val *out)
{
    if (n->k == N_NUM) {
        out->t = (uint8_t)n->t;
        if (n->t == T_INT || n->t == T_LNG)
            out->i = (int32_t)n->num;
        else
            out->d = n->num;
        return 1;
    }
    if (n->k == N_STR) {
        out->t = T_STR;
        int o = c->p->strs[2 * n->sidx], l = c->p->strs[2 * n->sidx + 1];
        out->s = qs_make(c->p->pool + o, l);
        return 1;
    }
    return 0;
}

static Node *val_node(Comp *c, Val *v)
{
    if (v->t == T_STR) {
        Node *n = str_node(c, qs_ptr(v->s), qs_len(v->s));
        val_free(v);
        return n;
    }
    return num_node(c, val_num(v), v->t);
}

static int bin_type(int op, int a, int b)
{
    switch (op) {
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        return T_INT;
    case OP_DIV: case OP_POW:
        return (a == T_DBL || b == T_DBL) ? T_DBL : T_SNG;
    case OP_IDIV: case OP_MOD: case OP_AND: case OP_OR: case OP_XOR: case OP_EQV: case OP_IMP:
        return (a == T_INT && b == T_INT) ? T_INT : T_LNG;
    }
    if (a == T_STR)
        return T_STR;
    return a > b ? a : b;
}

static Node *bin(Comp *c, int op, Node *a, Node *b)
{
    int ta = a->t == T_FSTR ? T_STR : a->t, tb = b->t == T_FSTR ? T_STR : b->t;
    if (c->err)
        return a;
    if ((ta == T_STR) != (tb == T_STR) || (ta == T_STR && op != OP_ADD && !(op >= OP_EQ && op <= OP_GE))) {
        cerr(c, "Type mismatch");
        return a;
    }
    if (ta == T_UDT || tb == T_UDT) {
        cerr(c, "Type mismatch");
        return a;
    }
    Val va, vb, r;
    if (node_const(c, a, &va)) {
        if (node_const(c, b, &vb)) {
            int e = vm_binop(op, &va, &vb, &r);
            val_free(&va);
            val_free(&vb);
            if (!e)
                return val_node(c, &r);
        } else
            val_free(&va);
    }
    Node *n = new_node(c, N_BIN);
    n->op = op;
    n->a = a;
    n->b = b;
    n->t = bin_type(op, ta, tb);
    return n;
}

static Node *un(Comp *c, int op, Node *a)
{
    if (c->err)
        return a;
    if (!is_numeric(a->t)) {
        cerr(c, "Type mismatch");
        return a;
    }
    Val va, r;
    if (node_const(c, a, &va)) {
        if (!vm_unop(op, &va, &r))
            return val_node(c, &r);
    }
    Node *n = new_node(c, N_UN);
    n->op = op;
    n->a = a;
    n->t = op == OP_NOT ? (a->t == T_INT ? T_INT : T_LNG) : a->t;
    return n;
}

/* builtin function table */
enum { BF_NOPAREN = 1, BF_OPTPAREN = 2, BF_FILE1 = 4, BF_ARRAY = 8, BF_REF = 16, BF_FILE2 = 32 };
#define RT_SAME (-1)
#define RT_FLOAT (-2)
typedef struct { int kw, id, mina, maxa, rt, flags; } BiDef;
static const BiDef bidefs[] = {
    { KW_ABS, BI_ABS, 1, 1, RT_SAME, 0 }, { KW_ASC, BI_ASC, 1, 1, T_INT, 0 },
    { KW_ATN, BI_ATN, 1, 1, RT_FLOAT, 0 }, { KW_CDBL, BI_CDBL, 1, 1, T_DBL, 0 },
    { KW_CHR, BI_CHR, 1, 1, T_STR, 0 }, { KW_CINT, BI_CINT, 1, 1, T_INT, 0 },
    { KW_CLNG, BI_CLNG, 1, 1, T_LNG, 0 }, { KW_COS, BI_COS, 1, 1, RT_FLOAT, 0 },
    { KW_CSNG, BI_CSNG, 1, 1, T_SNG, 0 }, { KW_CSRLIN, BI_CSRLIN, 0, 0, T_INT, BF_NOPAREN },
    { KW_CVD, BI_CVD, 1, 1, T_DBL, 0 }, { KW_CVI, BI_CVI, 1, 1, T_INT, 0 },
    { KW_CVL, BI_CVL, 1, 1, T_LNG, 0 }, { KW_CVS, BI_CVS, 1, 1, T_SNG, 0 },
    { KW_CVDMBF, BI_CVDMBF, 1, 1, T_DBL, 0 }, { KW_CVSMBF, BI_CVSMBF, 1, 1, T_SNG, 0 },
    { KW_COMMAND, BI_COMMAND, 0, 0, T_STR, BF_NOPAREN }, { KW_DATE, BI_DATE, 0, 0, T_STR, BF_NOPAREN },
    { KW_ENVIRONS, BI_ENVIRON, 1, 1, T_STR, 0 }, { KW_EOF, BI_EOF, 1, 1, T_INT, BF_FILE1 },
    { KW_ERDEV, BI_ERDEV, 0, 0, T_INT, BF_NOPAREN }, { KW_ERDEVS, BI_ERDEVS, 0, 0, T_STR, BF_NOPAREN },
    { KW_ERL, BI_ERL, 0, 0, T_LNG, BF_NOPAREN }, { KW_ERR, BI_ERR, 0, 0, T_INT, BF_NOPAREN },
    { KW_EXP, BI_EXP, 1, 1, RT_FLOAT, 0 }, { KW_FILEATTR, BI_FILEATTR, 2, 2, T_LNG, BF_FILE1 },
    { KW_FIX, BI_FIX, 1, 1, RT_SAME, 0 }, { KW_FRE, BI_FRE, 1, 1, T_LNG, 0 },
    { KW_FREEFILE, BI_FREEFILE, 0, 0, T_INT, BF_NOPAREN }, { KW_HEX, BI_HEX, 1, 1, T_STR, 0 },
    { KW_INKEY, BI_INKEY, 0, 0, T_STR, BF_NOPAREN }, { KW_INP, BI_INP, 1, 1, T_INT, 0 },
    { KW_INPUTS, BI_INPUTS, 1, 2, T_STR, BF_FILE2 }, { KW_INSTR, BI_INSTR, 2, 3, T_INT, 0 },
    { KW_INT, BI_INT, 1, 1, RT_SAME, 0 }, { KW_IOCTLS, BI_IOCTLS, 1, 1, T_STR, BF_FILE1 },
    { KW_LBOUND, BI_LBOUND, 1, 2, T_INT, BF_ARRAY }, { KW_LCASE, BI_LCASE, 1, 1, T_STR, 0 },
    { KW_LEFT, BI_LEFT, 2, 2, T_STR, 0 }, { KW_LOC, BI_LOC, 1, 1, T_LNG, BF_FILE1 },
    { KW_LOF, BI_LOF, 1, 1, T_LNG, BF_FILE1 }, { KW_LOG, BI_LOG, 1, 1, RT_FLOAT, 0 },
    { KW_LPOS, BI_LPOS, 1, 1, T_INT, 0 }, { KW_LTRIM, BI_LTRIM, 1, 1, T_STR, 0 },
    { KW_MID, BI_MID, 2, 3, T_STR, 0 }, { KW_MKD, BI_MKD, 1, 1, T_STR, 0 },
    { KW_MKI, BI_MKI, 1, 1, T_STR, 0 }, { KW_MKL, BI_MKL, 1, 1, T_STR, 0 },
    { KW_MKS, BI_MKS, 1, 1, T_STR, 0 }, { KW_MKDMBF, BI_MKDMBF, 1, 1, T_STR, 0 },
    { KW_MKSMBF, BI_MKSMBF, 1, 1, T_STR, 0 }, { KW_OCT, BI_OCT, 1, 1, T_STR, 0 },
    { KW_PEEK, BI_PEEK, 1, 1, T_INT, 0 }, { KW_PEN, BI_PEN, 1, 1, T_INT, 0 },
    { KW_PLAY, BI_PLAY, 1, 1, T_INT, 0 }, { KW_PMAP, BI_PMAP, 2, 2, T_SNG, 0 },
    { KW_POINT, BI_POINT, 1, 2, T_INT, 0 }, { KW_POS, BI_POS, 1, 1, T_INT, 0 },
    { KW_RIGHT, BI_RIGHT, 2, 2, T_STR, 0 }, { KW_RND, BI_RND, 0, 1, T_SNG, BF_OPTPAREN },
    { KW_RTRIM, BI_RTRIM, 1, 1, T_STR, 0 }, { KW_SADD, BI_SADD, 1, 1, T_INT, BF_REF },
    { KW_SCREEN, BI_SCREEN, 2, 3, T_INT, 0 }, { KW_SEEK, BI_SEEK, 1, 1, T_LNG, BF_FILE1 },
    { KW_SETMEM, BI_SETMEM, 1, 1, T_LNG, 0 }, { KW_SGN, BI_SGN, 1, 1, T_INT, 0 },
    { KW_SIN, BI_SIN, 1, 1, RT_FLOAT, 0 }, { KW_SPACE, BI_SPACE, 1, 1, T_STR, 0 },
    { KW_SQR, BI_SQR, 1, 1, RT_FLOAT, 0 }, { KW_STICK, BI_STICK, 1, 1, T_INT, 0 },
    { KW_STR, BI_STR, 1, 1, T_STR, 0 }, { KW_STRIG, BI_STRIG, 1, 1, T_INT, 0 },
    { KW_STRINGS, BI_STRING, 2, 2, T_STR, 0 }, { KW_TAN, BI_TAN, 1, 1, RT_FLOAT, 0 },
    { KW_TIME, BI_TIME, 0, 0, T_STR, BF_NOPAREN }, { KW_TIMER, BI_TIMER, 0, 0, T_SNG, BF_NOPAREN },
    { KW_UBOUND, BI_UBOUND, 1, 2, T_INT, BF_ARRAY }, { KW_UCASE, BI_UCASE, 1, 1, T_STR, 0 },
    { KW_VAL, BI_VAL, 1, 1, T_DBL, 0 }, { KW_VARPTR, BI_VARPTR, 1, 1, T_INT, BF_REF },
    { KW_VARPTRS, BI_VARPTRS, 1, 1, T_STR, BF_REF }, { KW_VARSEG, BI_VARSEG, 1, 1, T_INT, BF_REF },
    { 0, 0, 0, 0, 0, 0 }
};

static const BiDef *find_bi(int kw)
{
    for (int i = 0; bidefs[i].kw; i++)
        if (bidefs[i].kw == kw)
            return &bidefs[i];
    return 0;
}

static Node *parse_atom(Comp *c);
static Node *parse_varref(Comp *c, int for_lvalue);

/* array name with optional () for LBOUND/UBOUND and procedure arguments */
static Node *parse_array_name(Comp *c)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: array name");
        return new_node(c, N_NONE);
    }
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
    Sym *s = find_var(c, nm, t->suffix, SY_ARR, 0);
    if (!s) {
        cerr(c, "Array not defined");
        return new_node(c, N_NONE);
    }
    adv(c);
    if (accept_op(c, '('))
        expect_op(c, ')');
    Node *n = new_node(c, N_AREF);
    n->sym = s;
    n->where = s->where;
    n->off = s->off;
    n->t = s->t;
    n->rx = s->rx;
    return n;
}

static Node *parse_builtin(Comp *c, const BiDef *b)
{
    Node *n = new_node(c, N_BI);
    n->id = b->id;
    Node *args[4];
    int na = 0;
    adv(c);
    if (b->flags & BF_NOPAREN) {
        n->t = b->rt;
        return n;
    }
    if (!isop(c, '(')) {
        if (b->flags & BF_OPTPAREN) {
            n->t = b->rt;
            return n;
        }
        cerr(c, "Expected: (");
        return n;
    }
    adv(c);
    if (b->id == BI_LEN) {
        /* not reached: LEN handled separately */
    }
    if (b->flags & BF_ARRAY) {
        args[na++] = parse_array_name(c);
        if (accept_op(c, ','))
            args[na++] = expr(c);
    } else if (b->flags & BF_REF) {
        Node *v = parse_varref(c, 1);
        if (!is_lvalue(v) && v->k != N_AREF)
            cerr(c, "Expected: variable");
        args[na++] = v;
    } else {
        for (;;) {
            if ((b->flags & BF_FILE1) && na == 0)
                accept_op(c, '#');
            if ((b->flags & BF_FILE2) && na == 1)
                accept_op(c, '#');
            if (na >= 4) {
                cerr(c, "Argument-count mismatch");
                break;
            }
            args[na++] = expr(c);
            if (!accept_op(c, ','))
                break;
        }
    }
    expect_op(c, ')');
    if (na < b->mina || na > b->maxa) {
        cerr(c, "Argument-count mismatch");
        return n;
    }
    n->nargs = na;
    n->args = new_args(c, na);
    for (int i = 0; i < na; i++)
        n->args[i] = args[i];
    /* argument types */
    for (int i = 0; i < na && !c->err; i++) {
        int at = args[i]->t;
        int wantstr = 0;
        switch (b->id) {
        case BI_ASC: case BI_CVD: case BI_CVI: case BI_CVL: case BI_CVS: case BI_CVDMBF: case BI_CVSMBF:
        case BI_ENVIRON: case BI_LCASE: case BI_UCASE: case BI_LTRIM: case BI_RTRIM: case BI_VAL:
        case BI_IOCTLS:
            wantstr = 1;
            break;
        case BI_LEFT: case BI_RIGHT: case BI_MID:
            wantstr = i == 0;
            break;
        case BI_INSTR:
            wantstr = na == 3 ? i > 0 : 1;
            break;
        case BI_STRING:
            wantstr = i == 1 ? -1 : 0;
            break;
        case BI_ENVIRON + 1000:
            break;
        default:
            wantstr = (b->flags & (BF_REF | BF_ARRAY)) ? -1 : 0;
        }
        if (b->id == BI_ENVIRON)
            wantstr = -1;
        if (b->id == BI_FRE)
            wantstr = -1;
        if (wantstr == 1 && !is_string(at))
            cerr(c, "Type mismatch");
        else if (wantstr == 0 && !is_numeric(at))
            cerr(c, "Type mismatch");
    }
    if (b->rt == RT_SAME)
        n->t = na ? (args[0]->t == T_INT || args[0]->t == T_LNG || args[0]->t == T_DBL ? args[0]->t : T_SNG) : T_SNG;
    else if (b->rt == RT_FLOAT)
        n->t = na && args[0]->t == T_DBL ? T_DBL : T_SNG;
    else
        n->t = b->rt;
    if (b->id == BI_POINT && na == 1)
        n->t = T_SNG;
    return n;
}

static Node *parse_len(Comp *c)
{
    adv(c);
    expect_op(c, '(');
    Node *a = expr(c);
    expect_op(c, ')');
    Node *n;
    if (a->k == N_STR || is_string(a->t)) {
        if (a->t == T_FSTR && (a->k == N_VAR || a->k == N_ARR || a->k == N_FIELD))
            return num_node(c, a->rx, T_INT);
        n = new_node(c, N_BI);
        n->id = BI_LEN;
        n->nargs = 1;
        n->args = new_args(c, 1);
        n->args[0] = a;
        n->t = T_INT;
        return n;
    }
    if (a->t == T_UDT)
        return num_node(c, c->p->udts[a->rx].size, T_INT);
    if (a->k == N_VAR || a->k == N_ARR || a->k == N_FIELD)
        return num_node(c, type_size(c->p, a->t, a->rx), T_INT);
    cerr(c, "Expected: variable or string expression");
    return a;
}

/* procedure call arguments */
static Node *parse_call(Comp *c, int proc, int parens_required)
{
    QProc *pr = &c->p->procs[proc];
    Node *n = new_node(c, N_CALL);
    n->id = proc;
    n->t = pr->rettype;
    n->rx = pr->retrx;
    Node *args[64];
    int na = 0;
    if (accept_op(c, '(')) {
        if (!isop(c, ')')) {
            for (;;) {
                if (na >= 64) {
                    cerr(c, "Too many arguments");
                    break;
                }
                int pi = pr->param0 + na;
                if (na < pr->nparams && c->p->params[pi].mode == PM_ARRAY)
                    args[na++] = parse_array_name(c);
                else
                    args[na++] = expr(c);
                if (!accept_op(c, ','))
                    break;
            }
        }
        expect_op(c, ')');
    } else if (parens_required && pr->nparams) {
        cerr(c, "Argument-count mismatch");
    }
    if (na != pr->nparams && !c->err)
        cerr(c, "Argument-count mismatch");
    n->nargs = na;
    n->args = new_args(c, na);
    for (int i = 0; i < na; i++)
        n->args[i] = args[i];
    return n;
}

/* field access chain after a UDT reference */
static Node *parse_fields(Comp *c, Node *base, const char *chain, int chainlen)
{
    /* chain holds ".a.b" text from a dotted identifier, or is empty when the
     * dots come as separate tokens after ")" */
    Node *cur = base;
    int i = 0;
    for (;;) {
        char fname[NAMELEN];
        if (i < chainlen) {
            if (chain[i] != '.')
                break;
            i++;
            int j = i;
            while (j < chainlen && chain[j] != '.')
                j++;
            upname(fname, chain + i, j - i);
            i = j;
        } else if (isop(c, '.') && tkat(c, 1)->k == TK_ID) {
            adv(c);
            Tok *t = tk(c);
            int n = t->len - (t->suffix ? 1 : 0);
            /* a following token may itself be dotted */
            int j = 0;
            while (j < n && t->s[j] != '.')
                j++;
            upname(fname, t->s, j);
            adv(c);
            if (j < n) {
                /* process the rest of this token as a chain */
                if (cur->t != T_UDT) {
                    cerr(c, "Element not defined");
                    return cur;
                }
                Node *f = 0;
                QUdt *u = &c->p->udts[cur->rx];
                for (int k = 0; k < u->nfields; k++) {
                    QField *fd = &c->p->fields[u->field0 + k];
                    if (qb_strieq(c->p->pool + c->p->strs[2 * fd->name], fname)) {
                        f = new_node(c, N_FIELD);
                        f->a = cur;
                        f->off = fd->off;
                        f->t = fd->t;
                        f->rx = fd->rx;
                    }
                }
                if (!f) {
                    cerr(c, "Element not defined");
                    return cur;
                }
                return parse_fields(c, f, t->s + j, n - j);
            }
        } else
            break;
        if (cur->t != T_UDT) {
            cerr(c, "Element not defined");
            return cur;
        }
        QUdt *u = &c->p->udts[cur->rx];
        Node *f = 0;
        for (int k = 0; k < u->nfields; k++) {
            QField *fd = &c->p->fields[u->field0 + k];
            if (qb_strieq(c->p->pool + c->p->strs[2 * fd->name], fname)) {
                f = new_node(c, N_FIELD);
                f->a = cur;
                f->off = fd->off;
                f->t = fd->t;
                f->rx = fd->rx;
                break;
            }
        }
        if (!f) {
            cerr(c, "Element not defined");
            return cur;
        }
        cur = f;
    }
    return cur;
}

static Node *make_var_node(Comp *c, Sym *s)
{
    Node *n = new_node(c, N_VAR);
    n->sym = s;
    n->where = s->where;
    n->off = s->off;
    n->t = s->t;
    n->rx = s->rx;
    return n;
}

/* identifiers: constants, variables, arrays, fields, FUNCTION calls */
static Node *parse_varref(Comp *c, int for_lvalue)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: variable");
        return new_node(c, N_NONE);
    }
    int sfx = t->suffix;
    int nlen = t->len - (sfx ? 1 : 0);
    char full[NAMELEN];
    upname(full, t->s, nlen);
    /* dotted names: a.b where a is a record variable */
    int dot = -1;
    for (int i = 0; i < nlen; i++)
        if (t->s[i] == '.') {
            dot = i;
            break;
        }
    if (dot > 0) {
        char base[NAMELEN];
        upname(base, t->s, dot);
        Sym *s = find_var(c, base, 0, SY_VAR, 0);
        if (s && s->t == T_UDT) {
            adv(c);
            Node *b = make_var_node(c, s);
            return parse_fields(c, b, t->s + dot, nlen - dot);
        }
        if (isop(c, '(') || tkat(c, 1)->k == TK_OP) {
            /* array of records: a(i).b handled below when "(" follows the base */
        }
    }
    /* procedures */
    int proc = find_proc(c, full);
    if (proc >= 0 && c->p->procs[proc].kind != PK_SUB) {
        QProc *pr = &c->p->procs[proc];
        /* inside the function itself its name is the return value */
        if (for_lvalue == 1 && c->inproc && c->scope == proc && !isop(c, '(') ) {
            adv(c);
            Node *n = new_node(c, N_RETVAL);
            n->t = pr->rettype;
            n->rx = pr->retrx;
            n->where = 1;
            n->off = pr->retoff;
            return n;
        }
        if (c->deffn == proc && for_lvalue == 1 && !isop(c, '(')) {
            adv(c);
            Node *n = new_node(c, N_RETVAL);
            n->t = pr->rettype;
            n->where = 1;
            n->off = pr->retoff;
            return n;
        }
        adv(c);
        return parse_call(c, proc, 0);
    }
    if (proc >= 0 && c->p->procs[proc].kind == PK_SUB) {
        cerr(c, "Duplicate definition");
        return new_node(c, N_NONE);
    }
    if (nlen >= 2 && full[0] == 'F' && full[1] == 'N') {
        cerr(c, "Function not defined");
        return new_node(c, N_NONE);
    }
    adv(c);
    if (isop(c, '(')) {
        /* array element or empty parens */
        if (tkat(c, 1)->k == TK_OP && tkat(c, 1)->op == ')') {
            c->tp--;
            return parse_array_name(c);
        }
        adv(c);
        Node *idx[MAXDIMS];
        int ni = 0;
        for (;;) {
            if (ni >= MAXDIMS) {
                cerr(c, "Too many dimensions");
                break;
            }
            idx[ni] = expr(c);
            if (!is_numeric(idx[ni]->t))
                cerr(c, "Type mismatch");
            ni++;
            if (!accept_op(c, ','))
                break;
        }
        expect_op(c, ')');
        Sym *s = find_var(c, full, sfx, SY_ARR, 0);
        if (!s) {
            /* implicit array: 0..10 in each dimension */
            s = declare_array(c, full, sfx ? sfx_type(sfx) : default_type(c, full), 0, 0, 0, 0);
            s->implicit = 1;
            s->ndims = ni;
            for (int i = 0; i < ni; i++) {
                s->lb[i] = c->option_base;
                s->ub[i] = 10;
            }
            if (s->where == 0) {
                VPUSH(c->initarr, c->ninit, c->capinit, (int)(s - c->syms));
            } else {
                VPUSH(c->procarr, c->nprocarr, c->capprocarr, (int)(s - c->syms));
            }
        } else if (s->ndims >= 0 && s->ndims != ni) {
            cerr(c, "Wrong number of dimensions");
        } else if (s->ndims < 0)
            s->ndims = ni;
        Node *n = new_node(c, N_ARR);
        n->sym = s;
        n->where = s->where;
        n->off = s->off;
        n->t = s->t;
        n->rx = s->rx;
        n->nargs = ni;
        n->args = new_args(c, ni);
        for (int i = 0; i < ni; i++)
            n->args[i] = idx[i];
        if (isop(c, '.'))
            return parse_fields(c, n, "", 0);
        return n;
    }
    Sym *k = sfx == 0 || 1 ? find_const(c, full) : 0;
    if (k && (!sfx || sfx_type(sfx) == k->t || (is_numeric(sfx_type(sfx)) && is_numeric(k->t)))) {
        if (for_lvalue == 1) {
            cerr(c, "Duplicate definition");
            return new_node(c, N_NONE);
        }
        if (k->t == T_STR) {
            Node *n = new_node(c, N_STR);
            n->sidx = k->cstr;
            n->t = T_STR;
            return n;
        }
        return num_node(c, k->cnum, k->t);
    }
    Sym *s = find_var(c, full, sfx, SY_VAR, 1);
    Node *n = make_var_node(c, s);
    return n;
}

int is_lvalue(Node *n)
{
    return n->k == N_VAR || n->k == N_ARR || n->k == N_FIELD || n->k == N_RETVAL;
}

Node *parse_lvalue(Comp *c)
{
    Node *n = parse_varref(c, 1);
    if (!c->err && !is_lvalue(n))
        cerr(c, "Expected: variable");
    return n;
}

static Node *parse_atom(Comp *c)
{
    Tok *t = tk(c);
    switch (t->k) {
    case TK_NUM: {
        if ((t->ntype == T_INT && (t->num < -32768 || t->num > 32767)) ||
            (t->ntype == T_LNG && (t->num < -2147483648.0 || t->num > 2147483647.0))) {
            cerr(c, "Overflow");
            return num_node(c, 0, T_INT);
        }
        Node *n = num_node(c, t->num, t->ntype);
        if (t->ntype == T_SNG)
            n->num = qb_tosingle(t->num);
        adv(c);
        return n;
    }
    case TK_STR: {
        Node *n = str_node(c, t->s, t->len);
        adv(c);
        return n;
    }
    case TK_ID:
        return parse_varref(c, 0);
    case TK_KW: {
        if (t->kw == KW_LEN)
            return parse_len(c);
        const BiDef *b = find_bi(t->kw);
        if (b)
            return parse_builtin(c, b);
        cerr(c, "Expected: expression");
        return new_node(c, N_NONE);
    }
    case TK_OP:
        if (t->op == '(') {
            adv(c);
            Node *n = expr(c);
            expect_op(c, ')');
            if (is_lvalue(n)) {
                /* parenthesised variables are values (BYVAL) */
                Node *w = new_node(c, N_UN);
                w->op = OP_NOP;
                w->a = n;
                w->t = n->t == T_FSTR ? T_STR : n->t;
                w->rx = n->rx;
                return w;
            }
            return n;
        }
        break;
    }
    cerr(c, "Expected: expression");
    return new_node(c, N_NONE);
}

static Node *parse_unary(Comp *c);

static Node *parse_pow(Comp *c)
{
    Node *l = parse_atom(c);
    while (isop(c, '^')) {
        adv(c);
        Node *r;
        if (isop(c, '-')) {
            adv(c);
            r = un(c, OP_NEG, parse_pow(c));
        } else if (isop(c, '+')) {
            adv(c);
            r = parse_atom(c);
        } else
            r = parse_atom(c);
        l = bin(c, OP_POW, l, r);
    }
    return l;
}

static Node *parse_unary(Comp *c)
{
    if (isop(c, '-')) {
        adv(c);
        Node *a = parse_unary(c);
        return un(c, OP_NEG, a);
    }
    if (isop(c, '+')) {
        adv(c);
        return parse_unary(c);
    }
    return parse_pow(c);
}

static Node *parse_mul(Comp *c)
{
    Node *l = parse_unary(c);
    for (;;) {
        if (isop(c, '*')) {
            adv(c);
            l = bin(c, OP_MUL, l, parse_unary(c));
        } else if (isop(c, '/')) {
            adv(c);
            l = bin(c, OP_DIV, l, parse_unary(c));
        } else
            return l;
    }
}

static Node *parse_idiv(Comp *c)
{
    Node *l = parse_mul(c);
    while (isop(c, '\\')) {
        adv(c);
        l = bin(c, OP_IDIV, l, parse_mul(c));
    }
    return l;
}

static Node *parse_mod(Comp *c)
{
    Node *l = parse_idiv(c);
    while (iskw(c, KW_MOD)) {
        adv(c);
        l = bin(c, OP_MOD, l, parse_idiv(c));
    }
    return l;
}

static Node *parse_add(Comp *c)
{
    Node *l = parse_mod(c);
    for (;;) {
        if (isop(c, '+')) {
            adv(c);
            l = bin(c, OP_ADD, l, parse_mod(c));
        } else if (isop(c, '-')) {
            adv(c);
            l = bin(c, OP_SUB, l, parse_mod(c));
        } else
            return l;
    }
}

static Node *parse_rel(Comp *c)
{
    Node *l = parse_add(c);
    for (;;) {
        Tok *t = tk(c);
        if (t->k != TK_OP)
            return l;
        int op;
        switch (t->op) {
        case '=': op = OP_EQ; break;
        case '<': op = OP_LT; break;
        case '>': op = OP_GT; break;
        case OPC_LE: op = OP_LE; break;
        case OPC_GE: op = OP_GE; break;
        case OPC_NE: op = OP_NE; break;
        default: return l;
        }
        adv(c);
        l = bin(c, op, l, parse_add(c));
    }
}

static Node *parse_not(Comp *c)
{
    if (iskw(c, KW_NOT)) {
        adv(c);
        return un(c, OP_NOT, parse_not(c));
    }
    return parse_rel(c);
}

static Node *parse_and(Comp *c)
{
    Node *l = parse_not(c);
    while (iskw(c, KW_AND)) {
        adv(c);
        l = bin(c, OP_AND, l, parse_not(c));
    }
    return l;
}

static Node *parse_or(Comp *c)
{
    Node *l = parse_and(c);
    while (iskw(c, KW_OR)) {
        adv(c);
        l = bin(c, OP_OR, l, parse_and(c));
    }
    return l;
}

static Node *parse_xor(Comp *c)
{
    Node *l = parse_or(c);
    while (iskw(c, KW_XOR)) {
        adv(c);
        l = bin(c, OP_XOR, l, parse_or(c));
    }
    return l;
}

static Node *parse_eqv(Comp *c)
{
    Node *l = parse_xor(c);
    while (iskw(c, KW_EQV)) {
        adv(c);
        l = bin(c, OP_EQV, l, parse_xor(c));
    }
    return l;
}

Node *expr(Comp *c)
{
    Node *l = parse_eqv(c);
    while (iskw(c, KW_IMP)) {
        adv(c);
        l = bin(c, OP_IMP, l, parse_eqv(c));
    }
    if (l->k == N_NONE && !c->err)
        cerr(c, "Expected: expression");
    return l;
}

/* -------------------------------------------------------------- emitters */
void emit_conv(Comp *c, int t)
{
    if (is_numeric(t)) {
        emit(c, OP_CONV);
        emit(c, t);
    }
}

void emit_ref(Comp *c, Node *n)
{
    switch (n->k) {
    case N_VAR:
    case N_RETVAL:
        emit(c, OP_REF);
        emit(c, n->where);
        emit(c, n->off);
        emit(c, n->t);
        emit(c, n->rx);
        return;
    case N_ARR:
        for (int i = 0; i < n->nargs; i++)
            emit_val(c, n->args[i]);
        emit(c, OP_ARR);
        emit(c, n->where);
        emit(c, n->off);
        emit(c, n->nargs);
        return;
    case N_FIELD:
        emit_ref(c, n->a);
        emit(c, OP_FIELD);
        emit(c, n->off);
        emit(c, n->t);
        emit(c, n->rx);
        return;
    case N_AREF:
        emit(c, OP_AREF);
        emit(c, n->where);
        emit(c, n->off);
        return;
    }
    cerr(c, "Expected: variable");
}

void emit_args_call(Comp *c, int proc, Node **args, int nargs)
{
    QProc *pr = &c->p->procs[proc];
    if (!pr->defined && !c->checkonly) {
        /* resolved at the end: procedures may be defined later in the file */
    }
    for (int i = 0; i < nargs && !c->err; i++) {
        QParam *pm = &c->p->params[pr->param0 + i];
        Node *a = args[i];
        if (pm->mode == PM_ARRAY) {
            if (a->k != N_AREF) {
                cerr(c, "Parameter type mismatch");
                return;
            }
            if (pm->t != T_NONE && (a->t != pm->t || (pm->t == T_UDT && a->rx != pm->rx))) {
                cerr(c, "Parameter type mismatch");
                return;
            }
            emit_ref(c, a);
            continue;
        }
        if (a->k == N_AREF) {
            cerr(c, "Parameter type mismatch");
            return;
        }
        if (pm->t == T_UDT) {
            if (!is_lvalue(a) || a->t != T_UDT || a->rx != pm->rx) {
                cerr(c, "Parameter type mismatch");
                return;
            }
            emit_ref(c, a);
            continue;
        }
        if (pm->t == T_NONE) {
            /* AS ANY: pass the reference whatever it is */
            if (is_lvalue(a))
                emit_ref(c, a);
            else
                emit_val(c, a);
            continue;
        }
        if (is_string(pm->t) != is_string(a->t)) {
            cerr(c, "Parameter type mismatch");
            return;
        }
        if (pm->mode == PM_REF && is_lvalue(a) && a->t == pm->t && a->k != N_RETVAL)
            emit_ref(c, a);
        else {
            emit_val(c, a);
            emit_conv(c, pm->t);
        }
    }
    emit(c, OP_CALL);
    emit(c, proc);
    emit(c, nargs);
}

void emit_val(Comp *c, Node *n)
{
    if (c->err)
        return;
    switch (n->k) {
    case N_NUM:
        emit_push_num(c, n->num, n->t);
        return;
    case N_STR:
        emit(c, OP_PUSHSTR);
        emit(c, n->sidx);
        return;
    case N_NONE:
        emit(c, OP_PUSHNONE);
        return;
    case N_VAR:
    case N_RETVAL:
        if (n->t == T_UDT) {
            cerr(c, "Type mismatch");
            return;
        }
        emit(c, OP_LD);
        emit(c, n->where);
        emit(c, n->off);
        emit(c, n->t);
        emit(c, n->rx);
        return;
    case N_ARR:
    case N_FIELD:
        if (n->t == T_UDT) {
            cerr(c, "Type mismatch");
            return;
        }
        emit_ref(c, n);
        emit(c, OP_LDREF);
        return;
    case N_BIN:
        emit_val(c, n->a);
        emit_val(c, n->b);
        emit(c, n->op);
        return;
    case N_UN:
        emit_val(c, n->a);
        if (n->op != OP_NOP)
            emit(c, n->op);
        return;
    case N_BI:
        for (int i = 0; i < n->nargs; i++) {
            Node *a = n->args[i];
            if (a->k == N_AREF || ((n->id == BI_VARPTR || n->id == BI_VARSEG || n->id == BI_SADD ||
                                    n->id == BI_VARPTRS) && is_lvalue(a)))
                emit_ref(c, a);
            else
                emit_val(c, a);
        }
        emit(c, OP_BI);
        emit(c, n->id);
        emit(c, n->nargs);
        return;
    case N_CALL:
        emit_args_call(c, n->id, n->args, n->nargs);
        return;
    case N_AREF:
        cerr(c, "Type mismatch");
        return;
    }
    cerr(c, "Expected: expression");
}

/* lv = val */
void emit_store(Comp *c, Node *lv, Node *val)
{
    if (c->err)
        return;
    int lt = lv->t, vt = val->t;
    if (lt == T_UDT || vt == T_UDT) {
        if (lt != T_UDT || vt != T_UDT || lv->rx != val->rx || !is_lvalue(val)) {
            cerr(c, "Type mismatch");
            return;
        }
        emit_ref(c, lv);
        emit_ref(c, val);
        emit(c, OP_COPYREC);
        emit(c, c->p->udts[lv->rx].size);
        return;
    }
    if (is_string(lt) != is_string(vt)) {
        cerr(c, "Type mismatch");
        return;
    }
    if (lv->k == N_VAR || lv->k == N_RETVAL) {
        emit_val(c, val);
        emit(c, OP_ST);
        emit(c, lv->where);
        emit(c, lv->off);
        emit(c, lv->t);
        emit(c, lv->rx);
        return;
    }
    emit_ref(c, lv);
    emit_val(c, val);
    emit(c, OP_STREF);
}

/* ------------------------------------------------------ declaration pass */
static void p1_params(Comp *c, QProc *pr, int isdeffn)
{
    pr->param0 = c->p->nparams;
    pr->nparams = 0;
    if (!accept_op(c, '('))
        return;
    if (accept_op(c, ')'))
        return;
    for (;;) {
        QParam pm;
        memset(&pm, 0, sizeof pm);
        pm.mode = isdeffn ? PM_VAL : PM_REF;
        if (accept_kw(c, KW_BYVAL))
            pm.mode = PM_VAL;
        Tok *t = tk(c);
        if (t->k != TK_ID) {
            cerr(c, "Expected: parameter name");
            return;
        }
        char nm[NAMELEN];
        upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
        pm.t = t->suffix ? sfx_type(t->suffix) : default_type(c, nm);
        adv(c);
        if (accept_op(c, '(')) {
            expect_op(c, ')');
            pm.mode = PM_ARRAY;
        }
        if (accept_kw(c, KW_AS)) {
            int ty, rx;
            if (parse_type(c, &ty, &rx)) {
                if (ty == T_FSTR)
                    cerr(c, "Fixed-length string illegal");
                pm.t = ty;
                pm.rx = rx;
            }
        }
        if (pm.t == T_UDT && pm.mode == PM_VAL)
            cerr(c, "BYVAL allowed only with numeric arguments");
        VPUSH(c->p->params, c->p->nparams, c->p->capparams, pm);
        pr->nparams++;
        if (!accept_op(c, ','))
            break;
    }
    expect_op(c, ')');
}

static int p1_proc(Comp *c, int kind, int declare)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: identifier");
        return -1;
    }
    char nm[NAMELEN];
    int sfx = t->suffix;
    upname(nm, t->s, t->len - (sfx ? 1 : 0));
    if (kind == PK_DEFFN && !(nm[0] == 'F' && nm[1] == 'N')) {
        cerr(c, "Expected: FN name");
        return -1;
    }
    adv(c);
    int idx = find_proc(c, nm);
    QProc *pr;
    if (idx >= 0) {
        pr = &c->p->procs[idx];
        if (pr->kind != kind) {
            cerr(c, "Duplicate definition");
            return -1;
        }
        if (!declare && c->pinfo[idx].declared == 2) {
            cerr(c, "Duplicate definition");
            return -1;
        }
    } else {
        QProc np;
        memset(&np, 0, sizeof np);
        VPUSH(c->p->procs, c->p->nprocs, c->p->capprocs, np);
        ProcInfo pi;
        memset(&pi, 0, sizeof pi);
        qb_strlcpy(pi.name, nm, NAMELEN);
        VPUSH(c->pinfo, c->npinfo, c->cappinfo, pi);
        idx = c->p->nprocs - 1;
        pr = &c->p->procs[idx];
        pr->name = prog_str(c->p, nm, (int)strlen(nm));
    }
    pr->kind = kind;
    if (kind != PK_SUB) {
        pr->rettype = sfx ? sfx_type(sfx) : default_type(c, nm);
        pr->retrx = 0;
    }
    if (declare) {
        accept_kw(c, KW_CDECL);
        if (accept_kw(c, KW_ALIAS))
            adv(c);
    }
    int save = c->p->nparams;
    p1_params(c, pr, kind == PK_DEFFN);
    /* a definition after a declaration replaces the declared parameter list */
    (void)save;
    if (kind == PK_FUNC && accept_kw(c, KW_AS)) {
        int ty, rx;
        if (parse_type(c, &ty, &rx)) {
            if (ty == T_UDT || ty == T_FSTR)
                cerr(c, "Type mismatch");
            pr->rettype = ty;
        }
    }
    if (!declare) {
        c->pinfo[idx].declared = 2;
        c->pinfo[idx].line = c->line;
        if (accept_kw(c, KW_STATIC))
            pr->isstatic = 1;
    } else if (!c->pinfo[idx].declared)
        c->pinfo[idx].declared = 1;
    c->pinfo[idx].sfx = sfx;
    return idx;
}

static void p1_deftype(Comp *c, int t)
{
    for (;;) {
        Tok *a = tk(c);
        if (a->k != TK_ID || a->len < 1) {
            cerr(c, "Expected: letter range");
            return;
        }
        int l1 = qb_toupper((unsigned char)a->s[0]) - 'A', l2 = l1;
        int len = a->len;
        adv(c);
        if (len == 1 && accept_op(c, '-')) {
            Tok *b = tk(c);
            if (b->k != TK_ID || b->len != 1) {
                cerr(c, "Expected: letter");
                return;
            }
            l2 = qb_toupper((unsigned char)b->s[0]) - 'A';
            adv(c);
        }
        if (l1 < 0 || l2 > 25 || l1 > l2) {
            cerr(c, "Expected: letter range");
            return;
        }
        for (int i = l1; i <= l2; i++)
            c->deftype[i] = (char)t;
        if (!accept_op(c, ','))
            break;
    }
}

int deftype_kw(int kw)
{
    switch (kw) {
    case KW_DEFINT: return T_INT;
    case KW_DEFLNG: return T_LNG;
    case KW_DEFSNG: return T_SNG;
    case KW_DEFDBL: return T_DBL;
    case KW_DEFSTR: return T_STR;
    }
    return 0;
}

static int load_line(Comp *c, int ln)
{
    char err[64];
    c->line = ln;
    c->ntok = lex_line(c->src + c->linestart[ln], c->linelen[ln], c->toks, MAXTOK, err, sizeof err);
    c->tp = 0;
    if (err[0]) {
        cerr(c, "%s", err);
        return 0;
    }
    return 1;
}

static void pass1(Comp *c)
{
    int intype = -1;
    for (int ln = 0; ln < c->nlines && !c->err; ln++) {
        if (!load_line(c, ln))
            break;
        /* skip a leading line number / label */
        if (tk(c)->k == TK_NUM)
            adv(c);
        else if (tk(c)->k == TK_ID && tkat(c, 1)->k == TK_OP && tkat(c, 1)->op == ':' && !tk(c)->suffix)
            adv(c), adv(c);
        if (intype >= 0) {
            if (iskw(c, KW_END) && tkat(c, 1)->k == TK_KW && tkat(c, 1)->kw == KW_TYPE) {
                QUdt *u = &c->p->udts[intype];
                if (!u->nfields)
                    cerr(c, "Element not defined");
                intype = -1;
                continue;
            }
            if (tk(c)->k == TK_EOL || tk(c)->k == TK_REM)
                continue;
            Tok *f = tk(c);
            if (f->k != TK_ID && f->k != TK_KW) {
                cerr(c, "Expected: element name");
                break;
            }
            char nm[NAMELEN];
            upname(nm, f->s, f->len - (f->k == TK_ID && f->suffix ? 1 : 0));
            adv(c);
            expect_kw(c, KW_AS);
            int ty, rx;
            if (!parse_type(c, &ty, &rx))
                break;
            if (ty == T_STR) {
                cerr(c, "Expected: STRING * n");
                break;
            }
            if (ty == T_UDT && rx == intype) {
                cerr(c, "Type not defined");
                break;
            }
            QUdt *u = &c->p->udts[intype];
            QField fd;
            fd.t = ty;
            fd.rx = rx;
            fd.off = u->size;
            fd.name = prog_str(c->p, nm, (int)strlen(nm));
            fd.udt = intype;
            VPUSH(c->p->fields, c->p->nfields, c->p->capfields, fd);
            u = &c->p->udts[intype];
            if (!u->nfields)
                u->field0 = c->p->nfields - 1;
            u->nfields++;
            u->size += type_size(c->p, ty, rx);
            continue;
        }
        for (;;) {
            Tok *t = tk(c);
            if (t->k == TK_KW) {
                int dt = deftype_kw(t->kw);
                if (dt) {
                    adv(c);
                    p1_deftype(c, dt);
                } else if (t->kw == KW_TYPE && tkat(c, 1)->k == TK_ID) {
                    adv(c);
                    char nm[NAMELEN];
                    Tok *n = tk(c);
                    upname(nm, n->s, n->len);
                    if (find_udt(c, nm) >= 0) {
                        cerr(c, "Duplicate definition");
                        break;
                    }
                    QUdt u;
                    memset(&u, 0, sizeof u);
                    u.name = prog_str(c->p, nm, (int)strlen(nm));
                    VPUSH(c->p->udts, c->p->nudts, c->p->capudts, u);
                    intype = c->p->nudts - 1;
                    adv(c);
                    break;
                } else if (t->kw == KW_SUB || t->kw == KW_FUNCTION) {
                    if (c->tp > 0 && c->toks[c->tp - 1].k == TK_KW &&
                        (c->toks[c->tp - 1].kw == KW_END || c->toks[c->tp - 1].kw == KW_EXIT))
                        break;
                    int kind = t->kw == KW_SUB ? PK_SUB : PK_FUNC;
                    adv(c);
                    p1_proc(c, kind, 0);
                    break;
                } else if (t->kw == KW_DECLARE) {
                    adv(c);
                    int kind = 0;
                    if (accept_kw(c, KW_SUB))
                        kind = PK_SUB;
                    else if (accept_kw(c, KW_FUNCTION))
                        kind = PK_FUNC;
                    else
                        cerr(c, "Expected: SUB or FUNCTION");
                    if (kind) {
                        /* declarations only establish the name; the definition supplies the signature */
                        Tok *n = tk(c);
                        char nm[NAMELEN];
                        if (n->k == TK_ID) {
                            upname(nm, n->s, n->len - (n->suffix ? 1 : 0));
                            if (find_proc(c, nm) < 0)
                                p1_proc(c, kind, 1);
                        }
                    }
                    break;
                } else if (t->kw == KW_DEF && tkat(c, 1)->k == TK_ID) {
                    adv(c);
                    Tok *n = tk(c);
                    if (n->len >= 2 && qb_toupper(n->s[0]) == 'F' && qb_toupper(n->s[1]) == 'N')
                        p1_proc(c, PK_DEFFN, 0);
                    break;
                }
            }
            /* next statement on the line */
            int q = 0;
            while (tk(c)->k != TK_EOL && tk(c)->k != TK_REM && !(tk(c)->k == TK_OP && tk(c)->op == ':'))
                adv(c), q++;
            if (!accept_op(c, ':'))
                break;
            (void)q;
        }
    }
    if (intype >= 0 && !c->err)
        cerr(c, "TYPE without END TYPE");
    /* the definition's parameter list wins over DECLARE: re-read definitions */
}

/* ------------------------------------------------------------------ driver */
static void split_lines(Comp *c)
{
    int cap = 64;
    c->linestart = qb_alloc(cap * sizeof(int));
    c->linelen = qb_alloc(cap * sizeof(int));
    int i = 0, n = 0;
    while (i <= c->srclen) {
        int s = i;
        while (i < c->srclen && c->src[i] != '\n')
            i++;
        int e = i;
        if (e > s && c->src[e - 1] == '\r')
            e--;
        if (n >= cap) {
            cap *= 2;
            c->linestart = qb_realloc(c->linestart, cap * sizeof(int));
            c->linelen = qb_realloc(c->linelen, cap * sizeof(int));
        }
        c->linestart[n] = s;
        c->linelen[n] = e - s;
        n++;
        if (i >= c->srclen)
            break;
        i++;
    }
    c->nlines = n;
}

static Comp *comp_new(const char *src, int len, CompErr *err)
{
    Comp *c = qb_alloc(sizeof(Comp));
    c->p = prog_new();
    c->src = src;
    c->srclen = len;
    c->ce = err;
    c->scope = -1;
    c->deffn = -1;
    c->laststmt = -1;
    c->eol.k = TK_EOL;
    c->eol.s = "";
    for (int i = 0; i < HASHSZ; i++)
        c->hash[i] = -1;
    for (int i = 0; i < 26; i++)
        c->deftype[i] = T_SNG;
    if (err) {
        err->line = -1;
        err->msg[0] = 0;
    }
    return c;
}

static void comp_free(Comp *c)
{
    qb_free(c->linestart);
    qb_free(c->linelen);
    qb_free(c->syms);
    qb_free(c->pinfo);
    qb_free(c->labels);
    qb_free(c->fix);
    qb_free(c->initarr);
    qb_free(c->procarr);
    qb_free(c);
}

void emit_array_alloc(Comp *c, Sym *s, int implicit_dims);

Prog *qb_compile(const char *src, int len, CompErr *err)
{
    Comp *c = comp_new(src, len, err);
    split_lines(c);
    c->pass = 1;
    pass1(c);
    if (c->err) {
        prog_free(c->p);
        comp_free(c);
        return 0;
    }
    /* reset the per-pass state */
    for (int i = 0; i < 26; i++)
        c->deftype[i] = T_SNG;
    c->pass = 2;
    /* entry: GOSUB init block, then the module code */
    emit(c, OP_GOSUB);
    int initfix = emit(c, 0);
    for (int ln = 0; ln < c->nlines && !c->err; ln++) {
        if (!load_line(c, ln))
            break;
        c->nnodes = 0;
        c->nargpool = 0;
        compile_line(c);
    }
    if (!c->err && c->nblocks) {
        Block *b = &c->blocks[c->nblocks - 1];
        c->line = b->line;
        c->tp = 0;
        c->ntok = 0;
        switch (b->kind) {
        case B_IF: cerr(c, "Block IF without END IF"); break;
        case B_SELECT: cerr(c, "SELECT without END SELECT"); break;
        case B_FOR: cerr(c, "FOR without NEXT"); break;
        case B_DO: cerr(c, "DO without LOOP"); break;
        case B_WHILE: cerr(c, "WHILE without WEND"); break;
        case B_SUB: cerr(c, "SUB without END SUB"); break;
        case B_FUNC: cerr(c, "FUNCTION without END FUNCTION"); break;
        case B_DEFFN: cerr(c, "DEF without END DEF"); break;
        default: cerr(c, "Block without end"); break;
        }
    }
    int endpc = pc_(c);
    emit(c, OP_END);
    /* init block */
    patch(c, initfix, pc_(c));
    for (int i = 0; i < c->ninit && !c->err; i++)
        emit_array_alloc(c, &c->syms[c->initarr[i]], 1);
    emit(c, OP_RETURN);
    /* resolve labels */
    for (int i = 0; i < c->nfix && !c->err; i++) {
        Fixup *f = &c->fix[i];
        Label *l = &c->labels[f->label];
        if (!l->defined) {
            c->line = f->line;
            c->tp = 0;
            c->ntok = 0;
            cerr(c, "Label not defined");
            break;
        }
        c->p->code[f->at] = f->kind == 1 ? l->datapos : l->pc;
    }
    /* procedures called but never defined */
    for (int i = 0; i < c->p->nprocs && !c->err; i++) {
        if (c->pinfo[i].declared != 2 && c->p->procs[i].defined == 0) {
            /* only an error if actually used: scan calls */
            for (int k = 0; k < c->p->ncode; k++) {
                (void)k;
            }
        }
    }
    for (int i = 0; i < c->p->nstmts; i++)
        if (c->p->stmts[i].next < 0)
            c->p->stmts[i].next = -1;
    c->p->entry = 0;
    (void)endpc;
    Prog *p = c->p;
    int failed = c->err;
    comp_free(c);
    if (failed) {
        prog_free(p);
        return 0;
    }
    return p;
}

/* Syntax check of one line in isolation (the editor runs this when the
 * cursor leaves a line). Block structure and names are not checked. */
int qb_check_line(const char *line, int len, CompErr *err)
{
    Comp *c = comp_new(line, len, err);
    c->checkonly = 1;
    split_lines(c);
    for (int ln = 0; ln < c->nlines && !c->err; ln++) {
        if (!load_line(c, ln))
            break;
        compile_line(c);
    }
    int bad = c->err;
    prog_free(c->p);
    comp_free(c);
    return bad ? 0 : 1;
}
