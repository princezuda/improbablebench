/* Statement compiler. */
#include "comp.h"

static Block *top_block(Comp *c) { return c->nblocks ? &c->blocks[c->nblocks - 1] : 0; }

static Block *push_block(Comp *c, int kind)
{
    static Block dummy;
    if (c->nblocks >= 48) {
        cerr(c, "Blocks nested too deeply");
        return &dummy;
    }
    Block *b = &c->blocks[c->nblocks++];
    memset(b, 0, sizeof *b);
    b->kind = kind;
    b->line = c->line;
    b->next = -1;
    return b;
}

static void add_fix(Comp *c, int *arr, int *n, int at)
{
    if (*n < 64)
        arr[(*n)++] = at;
    else
        cerr(c, "Too many branches");
}

static int jump(Comp *c, int op)
{
    emit(c, op);
    return emit(c, 0);
}

static void num_expr(Comp *c)
{
    Node *n = expr(c);
    if (!c->err && !is_numeric(n->t))
        cerr(c, "Type mismatch");
    emit_val(c, n);
}

static void str_expr(Comp *c)
{
    Node *n = expr(c);
    if (!c->err && !is_string(n->t))
        cerr(c, "Type mismatch");
    emit_val(c, n);
}

static void any_expr(Comp *c)
{
    Node *n = expr(c);
    emit_val(c, n);
}

static int arg_missing(Comp *c) { return at_end(c) || isop(c, ',') || isop(c, ')'); }

static void opt_num(Comp *c)
{
    if (arg_missing(c))
        emit(c, OP_PUSHNONE);
    else
        num_expr(c);
}

static void push_int(Comp *c, int v)
{
    emit(c, OP_PUSHI);
    emit(c, v);
}

static void none(Comp *c) { emit(c, OP_PUSHNONE); }

static void sc(Comp *c, int id, int nargs)
{
    emit(c, OP_SC);
    emit(c, id);
    emit(c, nargs);
}

/* optional arguments separated by commas: up to max, missing ones become NONE */
static void opt_list(Comp *c, int max)
{
    int n = 0;
    if (!at_end(c)) {
        for (;;) {
            if (n >= max) {
                cerr(c, "Expected: end-of-statement");
                return;
            }
            opt_num(c);
            n++;
            if (!accept_op(c, ','))
                break;
        }
    }
    while (n < max) {
        none(c);
        n++;
    }
}

/* (x, y) with an optional STEP prefix; returns the STEP flag */
static int coord(Comp *c)
{
    int step = accept_kw(c, KW_STEP);
    expect_op(c, '(');
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    expect_op(c, ')');
    return step;
}

static void file_num(Comp *c)
{
    accept_op(c, '#');
    num_expr(c);
}

/* ------------------------------------------------------------------ PRINT */
static void st_print(Comp *c, int lprint)
{
    int redirect = 0;
    if (lprint) {
        push_int(c, -1);
        emit(c, OP_SETOUT);
        redirect = 1;
    } else if (accept_op(c, '#')) {
        num_expr(c);
        expect_op(c, ',');
        emit(c, OP_SETOUT);
        redirect = 1;
    }
    if (accept_kw(c, KW_USING)) {
        str_expr(c);
        if (!accept_op(c, ';'))
            expect_op(c, ',');
        emit(c, OP_USING);
        int nl = 1;
        while (!at_end(c)) {
            if (accept_op(c, ';') || accept_op(c, ',')) {
                nl = 0;
                continue;
            }
            Node *n = expr(c);
            emit_val(c, n);
            emit(c, OP_USINGITEM);
            nl = 1;
        }
        emit(c, OP_USINGEND);
        emit(c, nl);
    } else {
        int nl = 1;
        while (!at_end(c)) {
            if (accept_op(c, ';')) {
                nl = 0;
                continue;
            }
            if (accept_op(c, ',')) {
                emit(c, OP_PRCOMMA);
                nl = 0;
                continue;
            }
            if (iskw(c, KW_TAB) || iskw(c, KW_SPC)) {
                int tab = iskw(c, KW_TAB);
                adv(c);
                expect_op(c, '(');
                num_expr(c);
                expect_op(c, ')');
                emit(c, tab ? OP_PRTAB : OP_PRSPC);
                nl = 1;
                continue;
            }
            Node *n = expr(c);
            emit_val(c, n);
            emit(c, OP_PRINT);
            nl = 1;
        }
        if (nl)
            emit(c, OP_PRNL);
    }
    if (redirect) {
        push_int(c, 0);
        emit(c, OP_SETOUT);
    }
}

static void st_write(Comp *c)
{
    int redirect = 0;
    if (accept_op(c, '#')) {
        num_expr(c);
        expect_op(c, ',');
        emit(c, OP_SETOUT);
        redirect = 1;
    }
    int first = 1;
    while (!at_end(c)) {
        if (!first) {
            if (!accept_op(c, ',') && !accept_op(c, ';')) {
                cerr(c, "Expected: , or end-of-statement");
                return;
            }
            emit(c, OP_WRITESEP);
        }
        first = 0;
        Node *n = expr(c);
        emit_val(c, n);
        emit(c, OP_WRITE);
    }
    emit(c, OP_WRITEEND);
    if (redirect) {
        push_int(c, 0);
        emit(c, OP_SETOUT);
    }
}

/* ------------------------------------------------------------------ INPUT */
static int input_vars(Comp *c)
{
    int n = 0;
    for (;;) {
        Node *v = parse_lvalue(c);
        if (v->t == T_UDT)
            cerr(c, "Type mismatch");
        emit_ref(c, v);
        n++;
        if (!accept_op(c, ','))
            break;
    }
    return n;
}

static void st_input(Comp *c)
{
    if (accept_op(c, '#')) {
        num_expr(c);
        expect_op(c, ',');
        none(c);
        int n = input_vars(c);
        emit(c, OP_INPUT);
        emit(c, 4);
        emit(c, n);
        return;
    }
    int flags = 0;
    if (accept_op(c, ';'))
        flags |= 1;
    if (tk(c)->k == TK_STR) {
        Tok *t = tk(c);
        emit(c, OP_PUSHSTR);
        emit(c, prog_str(c->p, t->s, t->len));
        adv(c);
        if (accept_op(c, ','))
            flags |= 2;
        else
            expect_op(c, ';');
    } else
        none(c);
    int n = input_vars(c);
    emit(c, OP_INPUT);
    emit(c, flags);
    emit(c, n);
}

static void st_line_input(Comp *c)
{
    if (accept_op(c, '#')) {
        num_expr(c);
        expect_op(c, ',');
        none(c);
        Node *v = parse_lvalue(c);
        if (!c->err && !is_string(v->t))
            cerr(c, "Type mismatch");
        emit_ref(c, v);
        emit(c, OP_LINPUT);
        emit(c, 4);
        return;
    }
    int flags = 0;
    if (accept_op(c, ';'))
        flags |= 1;
    if (tk(c)->k == TK_STR) {
        Tok *t = tk(c);
        emit(c, OP_PUSHSTR);
        emit(c, prog_str(c->p, t->s, t->len));
        adv(c);
        if (!accept_op(c, ';'))
            expect_op(c, ',');
    } else
        none(c);
    Node *v = parse_lvalue(c);
    if (!c->err && !is_string(v->t))
        cerr(c, "Type mismatch");
    emit_ref(c, v);
    emit(c, OP_LINPUT);
    emit(c, flags);
}

/* ------------------------------------------------------------------- DATA */
static void st_data(Comp *c)
{
    Tok *t = tk(c);
    if (t->k != TK_DATA) {
        QData d = { prog_str(c->p, "", 0), 0, 0 };
        if (!c->checkonly)
            VPUSH(c->p->data, c->p->ndata, c->p->capdata, d);
        return;
    }
    const char *s = t->s;
    int n = t->len, i = 0;
    for (;;) {
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        QData d;
        if (i < n && s[i] == '"') {
            int j = i + 1;
            while (j < n && s[j] != '"')
                j++;
            d.str = prog_str(c->p, s + i + 1, j - i - 1);
            d.len = j - i - 1;
            d.quoted = 1;
            i = j < n ? j + 1 : j;
            while (i < n && s[i] != ',')
                i++;
        } else {
            int j = i;
            while (j < n && s[j] != ',')
                j++;
            int e = j;
            while (e > i && (s[e - 1] == ' ' || s[e - 1] == '\t'))
                e--;
            d.str = prog_str(c->p, s + i, e - i);
            d.len = e - i;
            d.quoted = 0;
            i = j;
        }
        if (!c->checkonly)
            VPUSH(c->p->data, c->p->ndata, c->p->capdata, d);
        if (i < n && s[i] == ',') {
            i++;
            continue;
        }
        break;
    }
    adv(c);
}

/* --------------------------------------------------------------- DIM etc */
void emit_array_alloc(Comp *c, Sym *s, int unused)
{
    int nd = s->ndims < 1 ? 1 : s->ndims;
    for (int i = 0; i < nd; i++) {
        emit(c, OP_PUSHL);
        emit(c, s->lb[i]);
        emit(c, OP_PUSHL);
        emit(c, s->ub[i]);
    }
    emit(c, OP_DIM);
    emit(c, s->where);
    emit(c, s->off);
    emit(c, s->t);
    emit(c, s->rx);
    emit(c, nd);
    emit(c, 0);
    (void)unused;
}

static Sym *find_scope_sym(Comp *c, const char *name, int kind, int scope)
{
    for (int i = 0; i < c->nsyms; i++) {
        Sym *s = &c->syms[i];
        if (s->kind == kind && s->scope == scope && !qb_strcmp(s->name, name))
            return s;
    }
    return 0;
}

/* one DIM / REDIM / STATIC / SHARED / COMMON item */
static void dim_item(Comp *c, int kw, int shared)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: identifier");
        return;
    }
    int sfx = t->suffix;
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (sfx ? 1 : 0));
    adv(c);
    int isarr = 0, nd = 0, isconst = 1;
    Node *bl[MAXDIMS], *bu[MAXDIMS];
    int emptyparens = 0;
    if (accept_op(c, '(')) {
        isarr = 1;
        if (accept_op(c, ')'))
            emptyparens = 1;
        else {
            for (;;) {
                if (nd >= MAXDIMS) {
                    cerr(c, "Too many dimensions");
                    return;
                }
                Node *a = expr(c);
                Node *b = 0;
                if (accept_kw(c, KW_TO))
                    b = expr(c);
                if (!b) {
                    b = a;
                    a = 0;
                }
                if ((a && !is_numeric(a->t)) || !is_numeric(b->t))
                    cerr(c, "Type mismatch");
                bl[nd] = a;
                bu[nd] = b;
                if ((a && a->k != N_NUM) || b->k != N_NUM)
                    isconst = 0;
                nd++;
                if (!accept_op(c, ','))
                    break;
            }
            expect_op(c, ')');
        }
    }
    int ty = sfx ? sfx_type(sfx) : default_type(c, nm), rx = 0, asdecl = 0;
    if (accept_kw(c, KW_AS)) {
        if (sfx) {
            cerr(c, "Identifier cannot end with %%, &, !, # or $");
            return;
        }
        if (!parse_type(c, &ty, &rx))
            return;
        asdecl = 1;
        if (ty == T_NONE)
            cerr(c, "Expected: type");
    }
    if (c->err)
        return;
    if (kw == KW_SHARED) {
        /* inside a procedure: make a module variable visible here */
        if (!c->inproc) {
            cerr(c, "SHARED only allowed in procedures");
            return;
        }
        int saved = c->scope;
        c->scope = -1;
        Sym *m = 0;
        if (isarr) {
            m = find_var(c, nm, sfx, SY_ARR, 0);
            if (!m) {
                int sd = c->deffn;
                c->deffn = -1;
                m = declare_array(c, nm, ty, rx, asdecl, 0, 0);
                c->deffn = sd;
            }
        } else {
            m = find_var(c, nm, asdecl ? 0 : sfx, SY_VAR, 0);
            if (!m) {
                m = new_sym(c, nm, SY_VAR, -1);
                m->t = ty;
                m->rx = rx;
                m->asdecl = asdecl;
                place_sym(c, m, 0);
            }
        }
        c->scope = saved;
        Sym *a = new_sym(c, nm, m->kind, c->scope);
        int line = a->line;
        memcpy(a, m, sizeof *a - sizeof a->lb - sizeof a->ub);
        a->scope = c->scope;
        a->line = line;
        a->next = c->syms[c->nsyms - 1].next;
        /* keep the hash chain of the alias intact */
        a->shared = 0;
        return;
    }
    if (isarr) {
        Sym *s = 0;
        int scope = shared ? -1 : (c->deffn >= 0 ? -1 : c->scope);
        s = find_scope_sym(c, nm, SY_ARR, scope);
        if (s && s->t != ty && !(sfx == 0 && !asdecl && s->asdecl))
            s = 0;
        if (kw == KW_STATIC) {
            if (!s) {
                int sv = c->proc_static;
                s = declare_array(c, nm, ty, rx, asdecl, 0, 1);
                c->proc_static = sv;
            }
            if (!emptyparens && nd) {
                /* STATIC a(10): declare and size */
            } else
                return;
        } else if (kw == KW_COMMON) {
            if (!s)
                s = declare_array(c, nm, ty, rx, asdecl, 1, 0);
            s->shared = 1;
            if (emptyparens)
                return;
        } else if (!s) {
            s = declare_array(c, nm, ty, rx, asdecl, shared, 0);
        } else if (s->implicit && kw != KW_REDIM) {
            cerr(c, "Array already dimensioned");
            return;
        }
        if (shared)
            s->shared = 1;
        if (emptyparens) {
            cerr(c, "Expected: subscript");
            return;
        }
        if (s->ndims >= 0 && s->ndims != nd && !s->dynamic && kw != KW_REDIM && s->allocated) {
            cerr(c, "Wrong number of dimensions");
            return;
        }
        int dynamic = kw == KW_REDIM || !isconst || c->dynamic || s->where == 2;
        if (!dynamic && s->allocated) {
            cerr(c, "Array already dimensioned");
            return;
        }
        s->ndims = nd;
        if (!dynamic) {
            for (int i = 0; i < nd; i++) {
                s->lb[i] = bl[i] ? (int)bl[i]->num : c->option_base;
                s->ub[i] = (int)bu[i]->num;
                if (s->ub[i] < s->lb[i]) {
                    cerr(c, "Subscript out of range");
                    return;
                }
            }
            s->allocated = 1;
            if (s->where == 0) {
                VPUSH(c->initarr, c->ninit, c->capinit, (int)(s - c->syms));
            } else {
                VPUSH(c->procarr, c->nprocarr, c->capprocarr, (int)(s - c->syms));
            }
            return;
        }
        s->dynamic = 1;
        for (int i = 0; i < nd; i++) {
            if (bl[i])
                emit_val(c, bl[i]);
            else
                push_int(c, c->option_base);
            emit_val(c, bu[i]);
        }
        emit(c, kw == KW_REDIM ? OP_REDIM : OP_DIM);
        emit(c, s->where);
        emit(c, s->off);
        emit(c, s->t);
        emit(c, s->rx);
        emit(c, nd);
        emit(c, 1);
        return;
    }
    if (kw == KW_REDIM) {
        cerr(c, "Expected: array");
        return;
    }
    /* scalar declaration */
    int scope = shared ? -1 : (c->deffn >= 0 ? -1 : c->scope);
    if (kw == KW_COMMON)
        scope = -1;
    Sym *old = find_scope_sym(c, nm, SY_VAR, scope);
    if (old && (old->asdecl || asdecl)) {
        if (old->t == ty && old->rx == rx) {
            if (shared)
                old->shared = 1;
            return;
        }
        if (asdecl || old->asdecl) {
            cerr(c, "Duplicate definition");
            return;
        }
    }
    if (old && !asdecl && old->t == ty) {
        if (shared || kw == KW_COMMON)
            old->shared = 1;
        return;
    }
    Sym *s = new_sym(c, nm, SY_VAR, scope);
    s->t = ty;
    s->rx = rx;
    s->asdecl = asdecl;
    s->shared = shared || kw == KW_COMMON;
    s->isstatic = kw == KW_STATIC;
    place_sym(c, s, 0);
}

static void st_dim(Comp *c, int kw)
{
    int shared = 0;
    if (kw == KW_DIM || kw == KW_REDIM || kw == KW_COMMON) {
        if (kw == KW_COMMON && isop(c, '/')) {
            adv(c);
            adv(c);
            expect_op(c, '/');
        }
        if (accept_kw(c, KW_SHARED))
            shared = 1;
        if (shared && c->inproc && kw != KW_REDIM) {
            cerr(c, "SHARED not allowed here");
            return;
        }
        if (kw == KW_COMMON)
            shared = 1;
    }
    if (kw == KW_STATIC && !c->inproc) {
        cerr(c, "STATIC only allowed in procedures");
        return;
    }
    for (;;) {
        dim_item(c, kw, shared);
        if (!accept_op(c, ','))
            break;
    }
}

static void st_erase(Comp *c)
{
    for (;;) {
        Tok *t = tk(c);
        if (t->k != TK_ID) {
            cerr(c, "Expected: array name");
            return;
        }
        char nm[NAMELEN];
        upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
        Sym *s = find_var(c, nm, t->suffix, SY_ARR, 0);
        if (!s) {
            cerr(c, "Array not defined");
            return;
        }
        adv(c);
        emit(c, OP_ERASE);
        emit(c, s->where);
        emit(c, s->off);
        if (!accept_op(c, ','))
            break;
    }
}

static void st_const(Comp *c)
{
    for (;;) {
        Tok *t = tk(c);
        if (t->k != TK_ID) {
            cerr(c, "Expected: identifier");
            return;
        }
        int sfx = t->suffix;
        char nm[NAMELEN];
        upname(nm, t->s, t->len - (sfx ? 1 : 0));
        adv(c);
        expect_op(c, '=');
        Node *n = expr(c);
        if (c->err)
            return;
        if (n->k != N_NUM && n->k != N_STR && c->checkonly) {
            if (!accept_op(c, ','))
                break;
            continue;
        }
        if (n->k != N_NUM && n->k != N_STR) {
            cerr(c, "Invalid constant");
            return;
        }
        int scope = c->deffn >= 0 ? -1 : c->scope;
        for (int i = 0; i < c->nsyms; i++)
            if (c->syms[i].kind == SY_CONST && c->syms[i].scope == scope && !qb_strcmp(c->syms[i].name, nm)) {
                cerr(c, "Duplicate definition");
                return;
            }
        Sym *s = new_sym(c, nm, SY_CONST, scope);
        if (n->k == N_STR) {
            if (sfx && sfx != '$') {
                cerr(c, "Type mismatch");
                return;
            }
            s->t = T_STR;
            s->cstr = n->sidx;
        } else {
            if (sfx == '$') {
                cerr(c, "Type mismatch");
                return;
            }
            s->t = sfx ? sfx_type(sfx) : n->t;
            double v = n->num;
            if (s->t == T_INT || s->t == T_LNG)
                v = qb_round_even(v);
            else if (s->t == T_SNG)
                v = qb_tosingle(v);
            s->cnum = v;
        }
        if (!accept_op(c, ','))
            break;
    }
}

/* --------------------------------------------------------------- blocks */
static void st_if(Comp *c)
{
    Node *cond = expr(c);
    if (!c->err && !is_numeric(cond->t)) {
        cerr(c, "Type mismatch");
        return;
    }
    emit_val(c, cond);
    int gotoform = 0;
    if (iskw(c, KW_GOTO))
        gotoform = 1;
    else
        expect_kw(c, KW_THEN);
    if (!gotoform && (tk(c)->k == TK_EOL || tk(c)->k == TK_REM)) {
        Block *b = push_block(c, B_IF);
        b->next = jump(c, OP_JZ);
        return;
    }
    /* single-line IF */
    int fix = jump(c, OP_JZ);
    c->sif++;
    if (gotoform) {
        adv(c);
        emit(c, OP_JMP);
        label_ref_tok(c, 0, 0);
    } else if (tk(c)->k == TK_NUM) {
        emit(c, OP_JMP);
        label_ref_tok(c, 0, 0);
    } else {
        for (;;) {
            compile_statement(c);
            if (c->err)
                break;
            if (accept_op(c, ':')) {
                if (at_end(c))
                    break;
                continue;
            }
            break;
        }
    }
    if (accept_kw(c, KW_ELSE)) {
        int endfix = jump(c, OP_JMP);
        patch(c, fix, pc_(c));
        if (tk(c)->k == TK_NUM) {
            emit(c, OP_JMP);
            label_ref_tok(c, 0, 0);
        } else {
            for (;;) {
                compile_statement(c);
                if (c->err)
                    break;
                if (accept_op(c, ':')) {
                    if (at_end(c))
                        break;
                    continue;
                }
                break;
            }
        }
        patch(c, endfix, pc_(c));
    } else
        patch(c, fix, pc_(c));
    c->sif--;
}

static void st_elseif(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_IF) {
        if (c->checkonly) {
            Node *n = expr(c);
            (void)n;
            expect_kw(c, KW_THEN);
            return;
        }
        cerr(c, "ELSEIF without IF");
        return;
    }
    if (b->next < 0) {
        cerr(c, "ELSEIF without IF");
        return;
    }
    add_fix(c, b->ends, &b->nends, jump(c, OP_JMP));
    patch(c, b->next, pc_(c));
    mark_stmt(c);
    Node *cond = expr(c);
    if (!c->err && !is_numeric(cond->t))
        cerr(c, "Type mismatch");
    emit_val(c, cond);
    expect_kw(c, KW_THEN);
    b->next = jump(c, OP_JZ);
}

static void st_else_block(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_IF || b->next < 0) {
        if (c->checkonly)
            return;
        cerr(c, "ELSE without IF");
        return;
    }
    add_fix(c, b->ends, &b->nends, jump(c, OP_JMP));
    patch(c, b->next, pc_(c));
    b->next = -1;
    /* statements may follow on the same line */
    while (!c->err && !at_end(c)) {
        compile_statement(c);
        if (!accept_op(c, ':'))
            break;
    }
}

static void end_if(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_IF) {
        if (!c->checkonly)
            cerr(c, "END IF without block IF");
        return;
    }
    if (b->next >= 0)
        patch(c, b->next, pc_(c));
    for (int i = 0; i < b->nends; i++)
        patch(c, b->ends[i], pc_(c));
    c->nblocks--;
}

static void st_select(Comp *c)
{
    expect_kw(c, KW_CASE);
    Node *e = expr(c);
    if (c->err)
        return;
    int t = is_string(e->t) ? T_STR : e->t;
    if (c->checkonly)
        return;
    Sym *tmp = hidden_var(c, t, 0);
    emit_val(c, e);
    emit(c, OP_ST);
    emit(c, tmp->where);
    emit(c, tmp->off);
    emit(c, tmp->t);
    emit(c, 0);
    Block *b = push_block(c, B_SELECT);
    b->twhere = tmp->where;
    b->toff = tmp->off;
    b->tt = t;
}

static void load_temp(Comp *c, Block *b)
{
    emit(c, OP_LD);
    emit(c, b->twhere);
    emit(c, b->toff);
    emit(c, b->tt);
    emit(c, 0);
}

static void case_value(Comp *c, Block *b)
{
    Node *n = expr(c);
    if (!c->err && (is_string(n->t) != is_string(b->tt)))
        cerr(c, "Type mismatch");
    emit_val(c, n);
}

static void st_case(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_SELECT) {
        if (c->checkonly) {
            while (!at_end(c))
                adv(c);
            return;
        }
        cerr(c, "CASE without SELECT");
        return;
    }
    if (b->haselse) {
        cerr(c, "CASE ELSE must be the last CASE");
        return;
    }
    if (b->ncase > 0)
        add_fix(c, b->ends, &b->nends, jump(c, OP_JMP));
    if (b->next >= 0)
        patch(c, b->next, pc_(c));
    b->next = -1;
    mark_stmt(c);
    b->ncase++;
    if (accept_kw(c, KW_ELSE)) {
        b->haselse = 1;
        return;
    }
    int body[64], nbody = 0;
    for (;;) {
        int relop = 0;
        if (accept_kw(c, KW_IS) || (tk(c)->k == TK_OP && (tk(c)->op == '<' || tk(c)->op == '>' || tk(c)->op == '=' ||
                                                           tk(c)->op >= OPC_LE))) {
            Tok *t = tk(c);
            if (t->k != TK_OP) {
                cerr(c, "Expected: relational operator");
                return;
            }
            switch (t->op) {
            case '=': relop = OP_EQ; break;
            case '<': relop = OP_LT; break;
            case '>': relop = OP_GT; break;
            case OPC_LE: relop = OP_LE; break;
            case OPC_GE: relop = OP_GE; break;
            case OPC_NE: relop = OP_NE; break;
            default: cerr(c, "Expected: relational operator"); return;
            }
            adv(c);
            load_temp(c, b);
            case_value(c, b);
            emit(c, relop);
        } else {
            load_temp(c, b);
            case_value(c, b);
            if (accept_kw(c, KW_TO)) {
                case_value(c, b);
                emit(c, OP_CASERANGE);
            } else
                emit(c, OP_EQ);
        }
        add_fix(c, body, &nbody, jump(c, OP_JNZ));
        if (!accept_op(c, ','))
            break;
    }
    b->next = jump(c, OP_JMP);
    for (int i = 0; i < nbody; i++)
        patch(c, body[i], pc_(c));
}

static void end_select(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_SELECT) {
        if (!c->checkonly)
            cerr(c, "END SELECT without SELECT");
        return;
    }
    if (b->next >= 0)
        patch(c, b->next, pc_(c));
    for (int i = 0; i < b->nends; i++)
        patch(c, b->ends[i], pc_(c));
    c->nblocks--;
}

static void st_for(Comp *c)
{
    Node *v = parse_lvalue(c);
    if (c->err)
        return;
    if (v->k != N_VAR || !is_numeric(v->t)) {
        cerr(c, "Expected: numeric variable");
        return;
    }
    expect_op(c, '=');
    Node *start = expr(c);
    if (!c->err && !is_numeric(start->t))
        cerr(c, "Type mismatch");
    emit_val(c, start);
    emit(c, OP_ST);
    emit(c, v->where);
    emit(c, v->off);
    emit(c, v->t);
    emit(c, 0);
    expect_kw(c, KW_TO);
    if (c->err || c->checkonly) {
        Node *n = expr(c);
        (void)n;
        if (accept_kw(c, KW_STEP))
            n = expr(c);
        return;
    }
    Sym *lim = hidden_var(c, v->t, 0);
    num_expr(c);
    emit(c, OP_ST);
    emit(c, lim->where);
    emit(c, lim->off);
    emit(c, lim->t);
    emit(c, 0);
    Sym *step = 0;
    if (accept_kw(c, KW_STEP)) {
        step = hidden_var(c, v->t, 0);
        num_expr(c);
        emit(c, OP_ST);
        emit(c, step->where);
        emit(c, step->off);
        emit(c, step->t);
        emit(c, 0);
    }
    Block *b = push_block(c, B_FOR);
    b->var = v->sym;
    b->vwhere = v->where;
    b->voff = v->off;
    b->vt = v->t;
    b->lwhere = lim->where;
    b->loff = lim->off;
    b->swhere = step ? step->where : -1;
    b->soff = step ? step->off : 0;
    emit(c, OP_FORCHK);
    emit(c, b->vwhere);
    emit(c, b->voff);
    emit(c, b->vt);
    emit(c, b->lwhere);
    emit(c, b->loff);
    emit(c, b->swhere);
    emit(c, b->soff);
    add_fix(c, b->exits, &b->nexits, emit(c, 0));
    b->bodypc = pc_(c);
}

static void close_for(Comp *c, Block *b)
{
    emit(c, OP_FORNEXT);
    emit(c, b->vwhere);
    emit(c, b->voff);
    emit(c, b->vt);
    emit(c, b->lwhere);
    emit(c, b->loff);
    emit(c, b->swhere);
    emit(c, b->soff);
    emit(c, b->bodypc);
    for (int i = 0; i < b->nexits; i++)
        patch(c, b->exits[i], pc_(c));
    c->nblocks--;
}

static void st_next(Comp *c)
{
    if (at_end(c)) {
        Block *b = top_block(c);
        if (!b || b->kind != B_FOR) {
            if (!c->checkonly)
                cerr(c, "NEXT without FOR");
            return;
        }
        close_for(c, b);
        return;
    }
    for (;;) {
        Tok *t = tk(c);
        if (t->k != TK_ID) {
            cerr(c, "Expected: variable");
            return;
        }
        if (c->checkonly) {
            adv(c);
            if (!accept_op(c, ','))
                break;
            continue;
        }
        Node *v = parse_lvalue(c);
        Block *b = top_block(c);
        if (!b || b->kind != B_FOR) {
            cerr(c, "NEXT without FOR");
            return;
        }
        if (v->k != N_VAR || v->sym != b->var) {
            cerr(c, "NEXT without FOR");
            return;
        }
        close_for(c, b);
        if (!accept_op(c, ','))
            break;
    }
}

static void st_do(Comp *c)
{
    int top = c->sif ? pc_(c) : c->markpc;
    Block *b = push_block(c, B_DO);
    b->top = top;
    if (accept_kw(c, KW_WHILE)) {
        num_expr(c);
        add_fix(c, b->exits, &b->nexits, jump(c, OP_JZ));
    } else if (accept_kw(c, KW_UNTIL)) {
        num_expr(c);
        add_fix(c, b->exits, &b->nexits, jump(c, OP_JNZ));
    }
    if (c->checkonly)
        c->nblocks--;
}

static void st_loop(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_DO) {
        if (c->checkonly) {
            if (accept_kw(c, KW_WHILE) || accept_kw(c, KW_UNTIL))
                num_expr(c);
            return;
        }
        cerr(c, "LOOP without DO");
        return;
    }
    if (accept_kw(c, KW_WHILE)) {
        num_expr(c);
        emit(c, OP_JNZ);
        emit(c, b->top);
    } else if (accept_kw(c, KW_UNTIL)) {
        num_expr(c);
        emit(c, OP_JZ);
        emit(c, b->top);
    } else {
        emit(c, OP_JMP);
        emit(c, b->top);
    }
    for (int i = 0; i < b->nexits; i++)
        patch(c, b->exits[i], pc_(c));
    c->nblocks--;
}

static void st_while(Comp *c)
{
    int top = c->sif ? pc_(c) : c->markpc;
    num_expr(c);
    if (c->checkonly)
        return;
    Block *b = push_block(c, B_WHILE);
    b->top = top;
    add_fix(c, b->exits, &b->nexits, jump(c, OP_JZ));
}

static void st_wend(Comp *c)
{
    Block *b = top_block(c);
    if (!b || b->kind != B_WHILE) {
        if (!c->checkonly)
            cerr(c, "WEND without WHILE");
        return;
    }
    emit(c, OP_JMP);
    emit(c, b->top);
    for (int i = 0; i < b->nexits; i++)
        patch(c, b->exits[i], pc_(c));
    c->nblocks--;
}

static Block *find_block(Comp *c, int kind)
{
    for (int i = c->nblocks - 1; i >= 0; i--)
        if (c->blocks[i].kind == kind)
            return &c->blocks[i];
    return 0;
}

static void st_exit(Comp *c)
{
    Tok *t = tk(c);
    if (t->k != TK_KW) {
        cerr(c, "Expected: DEF or DO or FOR or FUNCTION or SUB");
        return;
    }
    int kind = 0;
    switch (t->kw) {
    case KW_FOR: kind = B_FOR; break;
    case KW_DO: kind = B_DO; break;
    case KW_SUB: kind = B_SUB; break;
    case KW_FUNCTION: kind = B_FUNC; break;
    case KW_DEF: kind = B_DEFFN; break;
    default:
        cerr(c, "Expected: DEF or DO or FOR or FUNCTION or SUB");
        return;
    }
    adv(c);
    if (c->checkonly)
        return;
    Block *b = find_block(c, kind);
    if (!b) {
        switch (kind) {
        case B_FOR: cerr(c, "EXIT FOR not within FOR...NEXT"); break;
        case B_DO: cerr(c, "EXIT DO not within DO...LOOP"); break;
        default: cerr(c, "EXIT not within SUB/FUNCTION/DEF"); break;
        }
        return;
    }
    add_fix(c, b->exits, &b->nexits, jump(c, OP_JMP));
}

/* ------------------------------------------------------------- procedures */
static void enter_proc(Comp *c, int proc, int kind)
{
    c->scope = proc;
    c->inproc = 1;
    c->fsize = 0;
    c->nprocarr = 0;
    c->proc_static = c->p->procs[proc].isstatic;
    c->p->procs[proc].cleanup0 = c->p->ncleans;
    (void)kind;
}

/* declares the parameters of the procedure whose header is being parsed */
static void declare_params(Comp *c, int proc)
{
    QProc *pr = &c->p->procs[proc];
    int i = 0;
    if (!accept_op(c, '('))
        return;
    if (accept_op(c, ')'))
        return;
    for (;;) {
        accept_kw(c, KW_BYVAL);
        Tok *t = tk(c);
        if (t->k != TK_ID) {
            cerr(c, "Expected: parameter");
            return;
        }
        char nm[NAMELEN];
        upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
        int sfx = t->suffix;
        adv(c);
        if (accept_op(c, '('))
            expect_op(c, ')');
        int asdecl = 0;
        if (accept_kw(c, KW_AS)) {
            int ty, rx;
            parse_type(c, &ty, &rx);
            asdecl = 1;
        }
        if (c->err || i >= pr->nparams)
            return;
        QParam *pm = &c->p->params[pr->param0 + i];
        Sym *s = new_sym(c, nm, pm->mode == PM_ARRAY ? SY_ARR : SY_VAR, proc);
        s->t = pm->t;
        s->rx = pm->rx;
        s->asdecl = asdecl || !sfx;
        if (!asdecl && !sfx)
            s->asdecl = 0;
        if (pm->mode == PM_ARRAY) {
            c->fsize = (c->fsize + 7) & ~7;
            s->where = 2;
            s->off = c->fsize;
            c->fsize += SLOT;
            s->ndims = -1;
            s->dynamic = 1;
            s->allocated = 1;
        } else if (pm->mode == PM_REF) {
            c->fsize = (c->fsize + 7) & ~7;
            s->where = 2;
            s->off = c->fsize;
            c->fsize += SLOT;
            if (pm->t != T_UDT && pm->t != T_NONE) {
                pm->tmpoff = alloc_storage(c, pm->t, pm->rx, 0);
                if (pm->t == T_STR) {
                    QClean cl = { pm->tmpoff, CL_STR };
                    VPUSH(c->p->cleans, c->p->ncleans, c->p->capcleans, cl);
                }
            }
        } else {
            s->where = 1;
            s->off = alloc_storage(c, pm->t, pm->rx, 0);
            if (pm->t == T_STR) {
                QClean cl = { s->off, CL_STR };
                VPUSH(c->p->cleans, c->p->ncleans, c->p->capcleans, cl);
            }
        }
        pm = &c->p->params[pr->param0 + i];
        pm->off = s->off;
        i++;
        if (!accept_op(c, ','))
            break;
    }
    expect_op(c, ')');
}

static void st_sub(Comp *c, int kind)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: name");
        return;
    }
    if (c->checkonly) {
        while (!at_end(c))
            adv(c);
        return;
    }
    if (c->nblocks) {
        cerr(c, "SUB or FUNCTION not allowed in control statement");
        return;
    }
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
    int proc = find_proc(c, nm);
    if (proc < 0) {
        cerr(c, "Internal error: procedure not found");
        return;
    }
    adv(c);
    Block *b = push_block(c, kind == PK_SUB ? B_SUB : B_FUNC);
    b->proc = proc;
    b->skipjmp = jump(c, OP_JMP);
    c->p->procs[proc].pc = pc_(c);
    b->entryjmp = jump(c, OP_JMP);
    b->top = pc_(c);
    enter_proc(c, proc, kind);
    declare_params(c, proc);
    QProc *pr = &c->p->procs[proc];
    if (kind == PK_FUNC) {
        if (accept_kw(c, KW_AS)) {
            int ty, rx;
            parse_type(c, &ty, &rx);
        }
        pr = &c->p->procs[proc];
        pr->retoff = alloc_storage(c, pr->rettype, 0, 0);
        if (pr->rettype == T_STR) {
            QClean cl = { pr->retoff, CL_STR };
            VPUSH(c->p->cleans, c->p->ncleans, c->p->capcleans, cl);
        }
    }
    accept_kw(c, KW_STATIC);
}

void finish_proc(Comp *c, Block *b)
{
    for (int i = 0; i < b->nexits; i++)
        patch(c, b->exits[i], pc_(c));
    mark_stmt(c);
    emit(c, OP_RET);
    QProc *pr = &c->p->procs[b->proc];
    if (b->kind != B_DEFFN) {
        patch(c, b->entryjmp, pc_(c));
        for (int i = 0; i < c->nprocarr; i++)
            emit_array_alloc(c, &c->syms[c->procarr[i]], 1);
        emit(c, OP_JMP);
        emit(c, b->top);
    }
    patch(c, b->skipjmp, pc_(c));
    pr = &c->p->procs[b->proc];
    pr->frame = (c->fsize + 7) & ~7;
    pr->ncleanup = c->p->ncleans - pr->cleanup0;
    pr->defined = 1;
    c->scope = -1;
    c->inproc = 0;
    c->deffn = -1;
    c->proc_static = 0;
    c->nprocarr = 0;
    c->nblocks--;
}

static void end_proc(Comp *c, int kind)
{
    Block *b = top_block(c);
    if (!b || b->kind != kind) {
        if (c->checkonly)
            return;
        if (b && (b->kind == B_SUB || b->kind == B_FUNC || b->kind == B_DEFFN) && b->kind != kind)
            cerr(c, "Expected: END %s", b->kind == B_SUB ? "SUB" : b->kind == B_FUNC ? "FUNCTION" : "DEF");
        else if (b)
            cerr(c, "Block not closed");
        else
            cerr(c, "END %s without %s", kind == B_SUB ? "SUB" : kind == B_FUNC ? "FUNCTION" : "DEF",
                 kind == B_SUB ? "SUB" : kind == B_FUNC ? "FUNCTION" : "DEF");
        return;
    }
    finish_proc(c, b);
}

static void st_def(Comp *c)
{
    if (accept_kw(c, KW_SEG)) {
        if (accept_op(c, '='))
            num_expr(c);
        else
            none(c);
        sc(c, QBS_DEFSEG, 1);
        return;
    }
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: FN name or SEG");
        return;
    }
    if (c->checkonly) {
        while (!at_end(c))
            adv(c);
        return;
    }
    if (c->inproc) {
        cerr(c, "DEF FN not allowed in procedures");
        return;
    }
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
    int proc = find_proc(c, nm);
    if (proc < 0) {
        cerr(c, "Internal error: DEF FN");
        return;
    }
    adv(c);
    Block *b = push_block(c, B_DEFFN);
    b->proc = proc;
    b->skipjmp = jump(c, OP_JMP);
    c->p->procs[proc].pc = pc_(c);
    enter_proc(c, proc, PK_DEFFN);
    c->deffn = proc;
    declare_params(c, proc);
    QProc *pr = &c->p->procs[proc];
    pr->retoff = alloc_storage(c, pr->rettype, 0, 0);
    if (pr->rettype == T_STR) {
        QClean cl = { pr->retoff, CL_STR };
        VPUSH(c->p->cleans, c->p->ncleans, c->p->capcleans, cl);
    }
    if (accept_op(c, '=')) {
        pr = &c->p->procs[proc];
        Node *e = expr(c);
        if (!c->err && is_string(e->t) != is_string(pr->rettype))
            cerr(c, "Type mismatch");
        emit_val(c, e);
        emit(c, OP_ST);
        emit(c, 1);
        emit(c, pr->retoff);
        emit(c, pr->rettype);
        emit(c, 0);
        c->sif++;
        finish_proc(c, b);
        c->sif--;
    }
}

static void st_call(Comp *c, int explicit)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        if (explicit && t->k == TK_KW && (t->kw == KW_ABSOLUTE || t->kw == KW_INTERRUPT)) {
            adv(c);
            int n = 0;
            if (accept_op(c, '(')) {
                while (!isop(c, ')') && !at_end(c)) {
                    if (iskw(c, KW_SEG) || iskw(c, KW_BYVAL))
                        adv(c);
                    Node *e = expr(c);
                    emit_val(c, e);
                    n++;
                    if (!accept_op(c, ','))
                        break;
                }
                expect_op(c, ')');
            }
            sc(c, t->kw == KW_ABSOLUTE ? QBS_CALLABS : QBS_INTERRUPT, n);
            return;
        }
        cerr(c, "Expected: name");
        return;
    }
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
    if (explicit && (!qb_strcmp(nm, "INTERRUPTX") || !qb_strcmp(nm, "INT86OLD") || !qb_strcmp(nm, "INT86XOLD"))) {
        adv(c);
        int n = 0;
        if (accept_op(c, '(')) {
            while (!isop(c, ')') && !at_end(c)) {
                Node *e = expr(c);
                if (is_lvalue(e))
                    emit_ref(c, e);
                else
                    emit_val(c, e);
                n++;
                if (!accept_op(c, ','))
                    break;
            }
            expect_op(c, ')');
        }
        sc(c, QBS_INTERRUPT, n);
        return;
    }
    int proc = find_proc(c, nm);
    if (proc < 0 || c->p->procs[proc].kind != PK_SUB) {
        if (c->checkonly) {
            adv(c);
            while (!at_end(c))
                adv(c);
            return;
        }
        cerr(c, "Subprogram not defined");
        return;
    }
    adv(c);
    QProc *pr = &c->p->procs[proc];
    Node *args[64];
    int na = 0;
    int paren = explicit ? accept_op(c, '(') : 0;
    if (!(paren ? isop(c, ')') : at_end(c))) {
        for (;;) {
            if (na >= 64) {
                cerr(c, "Too many arguments");
                return;
            }
            int pi = pr->param0 + na;
            if (na < pr->nparams && c->p->params[pi].mode == PM_ARRAY && tk(c)->k == TK_ID &&
                tkat(c, 1)->k == TK_OP && tkat(c, 1)->op == '(' && tkat(c, 2)->k == TK_OP && tkat(c, 2)->op == ')') {
                args[na++] = expr(c);
            } else
                args[na++] = expr(c);
            if (!accept_op(c, ','))
                break;
        }
    }
    if (paren)
        expect_op(c, ')');
    if (c->err)
        return;
    pr = &c->p->procs[proc];
    if (na != pr->nparams) {
        cerr(c, "Argument-count mismatch");
        return;
    }
    emit_args_call(c, proc, args, na);
}

/* --------------------------------------------------------------- graphics */
static void st_pset(Comp *c, int preset)
{
    int step = 0;
    int save = pc_(c);
    (void)save;
    /* STEP flag must be pushed first: parse coordinates after pushing a placeholder */
    int flagat;
    emit(c, OP_PUSHI);
    flagat = emit(c, 0);
    step = coord(c);
    patch(c, flagat, step);
    if (accept_op(c, ','))
        opt_num(c);
    else
        none(c);
    sc(c, preset ? QBS_PRESET : QBS_PSET, 4);
}

static void st_line(Comp *c)
{
    if (accept_kw(c, KW_INPUT)) {
        st_line_input(c);
        return;
    }
    int flags = 0;
    emit(c, OP_PUSHI);
    int flagat = emit(c, 0);
    if (isop(c, '(') || iskw(c, KW_STEP)) {
        flags |= 1;
        if (coord(c))
            flags |= 2;
    } else {
        none(c);
        none(c);
    }
    expect_op(c, '-');
    if (coord(c))
        flags |= 4;
    int style = 0;
    if (accept_op(c, ',')) {
        opt_num(c);
        if (accept_op(c, ',')) {
            Tok *t = tk(c);
            if (t->k == TK_ID && (t->len == 1 || t->len == 2) && qb_toupper(t->s[0]) == 'B') {
                if (t->len == 1)
                    flags |= 8;
                else if (qb_toupper(t->s[1]) == 'F')
                    flags |= 16;
                else
                    cerr(c, "Expected: B or BF");
                adv(c);
            }
            if (accept_op(c, ',')) {
                num_expr(c);
                style = 1;
            }
        }
    } else
        none(c);
    if (!style)
        none(c);
    patch(c, flagat, flags);
    sc(c, QBS_LINE, 7);
}

static void st_circle(Comp *c)
{
    emit(c, OP_PUSHI);
    int flagat = emit(c, 0);
    patch(c, flagat, coord(c));
    expect_op(c, ',');
    num_expr(c);
    int n = 0;
    while (accept_op(c, ',') && n < 4) {
        opt_num(c);
        n++;
    }
    while (n < 4) {
        none(c);
        n++;
    }
    sc(c, QBS_CIRCLE, 8);
}

static void st_paint(Comp *c)
{
    emit(c, OP_PUSHI);
    int flagat = emit(c, 0);
    patch(c, flagat, coord(c));
    int n = 0;
    while (accept_op(c, ',') && n < 3) {
        if (arg_missing(c))
            none(c);
        else
            any_expr(c);
        n++;
    }
    while (n < 3) {
        none(c);
        n++;
    }
    sc(c, QBS_PAINT, 6);
}

/* array argument for graphics GET/PUT and PALETTE USING */
static int array_arg(Comp *c)
{
    Tok *t = tk(c);
    if (t->k != TK_ID) {
        cerr(c, "Expected: array");
        return 0;
    }
    char nm[NAMELEN];
    upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
    Sym *s = find_var(c, nm, t->suffix, SY_ARR, 0);
    if (!s) {
        if (c->checkonly) {
            adv(c);
            if (accept_op(c, '(')) {
                while (!isop(c, ')') && !at_end(c))
                    adv(c);
                expect_op(c, ')');
            }
            return 0;
        }
        cerr(c, "Array not defined");
        return 0;
    }
    adv(c);
    emit(c, OP_AREF);
    emit(c, s->where);
    emit(c, s->off);
    int n = 0;
    if (accept_op(c, '(')) {
        if (!isop(c, ')')) {
            for (;;) {
                num_expr(c);
                n++;
                if (!accept_op(c, ','))
                    break;
            }
        }
        expect_op(c, ')');
    }
    return n;
}

static void st_gget(Comp *c)
{
    emit(c, OP_PUSHI);
    int flagat = emit(c, 0);
    int f = coord(c);
    expect_op(c, '-');
    if (coord(c))
        f |= 2;
    patch(c, flagat, f);
    expect_op(c, ',');
    int n = array_arg(c);
    sc(c, QBS_GGET, 6 + n);
}

static void st_gput(Comp *c)
{
    emit(c, OP_PUSHI);
    int flagat = emit(c, 0);
    patch(c, flagat, coord(c));
    expect_op(c, ',');
    /* action is parsed after the array but pushed before it: reserve a slot */
    emit(c, OP_PUSHI);
    int actat = emit(c, 0);
    int n = array_arg(c);
    int act = 0;
    if (accept_op(c, ',')) {
        Tok *t = tk(c);
        if (t->k == TK_KW) {
            switch (t->kw) {
            case KW_PSET: act = 1; break;
            case KW_PRESET: act = 2; break;
            case KW_AND: act = 3; break;
            case KW_OR: act = 4; break;
            case KW_XOR: act = 5; break;
            }
        }
        if (!act)
            cerr(c, "Expected: PSET or PRESET or AND or OR or XOR");
        adv(c);
    }
    patch(c, actat, act);
    sc(c, QBS_GPUT, 5 + n);
}

static void st_view(Comp *c)
{
    if (accept_kw(c, KW_PRINT)) {
        if (at_end(c)) {
            sc(c, QBS_VIEWPRINT, 0);
            return;
        }
        num_expr(c);
        expect_kw(c, KW_TO);
        num_expr(c);
        sc(c, QBS_VIEWPRINT, 2);
        return;
    }
    if (at_end(c)) {
        sc(c, QBS_VIEW, 0);
        return;
    }
    push_int(c, accept_kw(c, KW_SCREEN));
    expect_op(c, '(');
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    expect_op(c, ')');
    expect_op(c, '-');
    expect_op(c, '(');
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    expect_op(c, ')');
    int n = 0;
    while (accept_op(c, ',') && n < 2) {
        opt_num(c);
        n++;
    }
    while (n < 2) {
        none(c);
        n++;
    }
    sc(c, QBS_VIEW, 7);
}

static void st_window(Comp *c)
{
    if (at_end(c)) {
        sc(c, QBS_WINDOW, 0);
        return;
    }
    push_int(c, accept_kw(c, KW_SCREEN));
    expect_op(c, '(');
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    expect_op(c, ')');
    expect_op(c, '-');
    expect_op(c, '(');
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    expect_op(c, ')');
    sc(c, QBS_WINDOW, 5);
}

static void st_palette(Comp *c)
{
    if (accept_kw(c, KW_USING)) {
        int n = array_arg(c);
        sc(c, QBS_PALUSING, 1 + n);
        return;
    }
    if (at_end(c)) {
        sc(c, QBS_PALETTE, 0);
        return;
    }
    num_expr(c);
    expect_op(c, ',');
    num_expr(c);
    sc(c, QBS_PALETTE, 2);
}

/* -------------------------------------------------------------- files */
static void st_open(Comp *c)
{
    /* the classic form: OPEN mode$, #n, file$[, reclen] */
    int save = c->tp;
    Node *first = expr(c);
    if (c->err)
        return;
    if (!is_string(first->t)) {
        cerr(c, "Type mismatch");
        return;
    }
    if (accept_op(c, ',')) {
        accept_op(c, '#');
        Node *num = expr(c);
        expect_op(c, ',');
        Node *file = expr(c);
        Node *len = 0;
        if (accept_op(c, ','))
            len = expr(c);
        if (c->err)
            return;
        emit_val(c, file);
        emit_val(c, first);
        emit_val(c, num);
        if (len)
            emit_val(c, len);
        else
            none(c);
        sc(c, QBS_OPEN, 4);
        return;
    }
    (void)save;
    emit_val(c, first);
    int mode = FM_RANDOM;
    if (accept_kw(c, KW_FOR)) {
        Tok *t = tk(c);
        if (t->k == TK_KW) {
            switch (t->kw) {
            case KW_INPUT: mode = FM_INPUT; break;
            case KW_OUTPUT: mode = FM_OUTPUT; break;
            case KW_APPEND: mode = FM_APPEND; break;
            case KW_RANDOM: mode = FM_RANDOM; break;
            case KW_BINARY: mode = FM_BINARY; break;
            default: mode = 0;
            }
        } else
            mode = 0;
        if (!mode) {
            cerr(c, "Expected: INPUT or OUTPUT or APPEND or RANDOM or BINARY");
            return;
        }
        adv(c);
    }
    if (accept_kw(c, KW_ACCESS)) {
        accept_kw(c, KW_READ);
        accept_kw(c, KW_WRITE);
    }
    if (accept_kw(c, KW_SHARED)) {
    } else if (accept_kw(c, KW_LOCK)) {
        accept_kw(c, KW_READ);
        accept_kw(c, KW_WRITE);
    }
    push_int(c, mode);
    expect_kw(c, KW_AS);
    file_num(c);
    if (accept_kw(c, KW_LEN)) {
        expect_op(c, '=');
        num_expr(c);
    } else
        none(c);
    sc(c, QBS_OPEN, 4);
}

static void st_close(Comp *c)
{
    int n = 0;
    while (!at_end(c)) {
        file_num(c);
        n++;
        if (!accept_op(c, ','))
            break;
    }
    sc(c, QBS_CLOSE, n);
}

static void st_fgetput(Comp *c, int put)
{
    file_num(c);
    if (accept_op(c, ',')) {
        opt_num(c);
        if (accept_op(c, ',')) {
            Node *v = parse_lvalue(c);
            emit_ref(c, v);
        } else
            none(c);
    } else {
        none(c);
        none(c);
    }
    sc(c, put ? QBS_FPUT : QBS_FGET, 3);
}

static void st_field(Comp *c)
{
    file_num(c);
    int n = 1;
    while (accept_op(c, ',')) {
        num_expr(c);
        expect_kw(c, KW_AS);
        Node *v = parse_lvalue(c);
        if (!c->err && v->t != T_STR)
            cerr(c, "Type mismatch");
        emit_ref(c, v);
        n += 2;
    }
    sc(c, QBS_FIELD, n);
}

/* ------------------------------------------------------------------ misc */
static void st_on(Comp *c)
{
    if (accept_kw(c, KW_ERROR)) {
        if (accept_kw(c, KW_RESUME)) {
            expect_kw(c, KW_NEXT);
            emit(c, OP_ONERR);
            emit(c, -1);
            return;
        }
        expect_kw(c, KW_GOTO);
        if (tk(c)->k == TK_NUM && tk(c)->num == 0) {
            adv(c);
            emit(c, OP_ONERR);
            emit(c, 0);
            return;
        }
        emit(c, OP_ONERR);
        label_ref_tok(c, 0, 1);
        return;
    }
    if (iskw(c, KW_TIMER) || iskw(c, KW_KEY) || iskw(c, KW_PLAY) || iskw(c, KW_STRIG) || iskw(c, KW_PEN) ||
        iskw(c, KW_COM)) {
        int kw = tk(c)->kw;
        adv(c);
        int hasarg = 0;
        if (accept_op(c, '(')) {
            num_expr(c);
            expect_op(c, ')');
            hasarg = 1;
        }
        if (!hasarg)
            push_int(c, 0);
        expect_kw(c, KW_GOSUB);
        emit(c, OP_PUSHL);
        if (tk(c)->k == TK_NUM && tk(c)->num == 0) {
            emit(c, 0);
            adv(c);
        } else
            label_ref_tok(c, 0, 1);
        switch (kw) {
        case KW_TIMER: sc(c, QBS_ONTIMER, 2); break;
        case KW_KEY: sc(c, QBS_ONKEY, 2); break;
        case KW_PLAY: sc(c, QBS_PLAYEV, 2); break;
        default: emit(c, OP_POP); emit(c, OP_POP); break;
        }
        return;
    }
    num_expr(c);
    int gosub = 0;
    if (accept_kw(c, KW_GOSUB))
        gosub = 1;
    else
        expect_kw(c, KW_GOTO);
    emit(c, gosub ? OP_ONGOSUB : OP_ONGOTO);
    int countat = emit(c, 0);
    int n = 0;
    for (;;) {
        label_ref_tok(c, 0, 0);
        n++;
        if (!accept_op(c, ','))
            break;
    }
    patch(c, countat, n);
}

static void st_key(Comp *c)
{
    if (accept_op(c, '(')) {
        num_expr(c);
        expect_op(c, ')');
        if (accept_kw(c, KW_ON))
            sc(c, QBS_KEYON, 1);
        else if (accept_kw(c, KW_OFF))
            sc(c, QBS_KEYOFF, 1);
        else if (accept_kw(c, KW_STOP))
            sc(c, QBS_KEYSTOP, 1);
        else
            cerr(c, "Expected: ON or OFF or STOP");
        return;
    }
    if (accept_kw(c, KW_ON)) {
        push_int(c, 1);
        sc(c, QBS_KEYDISP, 1);
        return;
    }
    if (accept_kw(c, KW_OFF)) {
        push_int(c, 0);
        sc(c, QBS_KEYDISP, 1);
        return;
    }
    if (accept_kw(c, KW_LIST)) {
        sc(c, QBS_KEYLIST, 0);
        return;
    }
    num_expr(c);
    expect_op(c, ',');
    str_expr(c);
    sc(c, QBS_KEYSET, 2);
}

static void st_resume(Comp *c)
{
    if (at_end(c) || (tk(c)->k == TK_NUM && tk(c)->num == 0)) {
        if (!at_end(c))
            adv(c);
        emit(c, OP_RESUME);
        emit(c, 0);
        emit(c, 0);
        return;
    }
    if (accept_kw(c, KW_NEXT)) {
        emit(c, OP_RESUME);
        emit(c, 1);
        emit(c, 0);
        return;
    }
    emit(c, OP_RESUME);
    emit(c, 2);
    label_ref_tok(c, 0, 1);
}

static void st_width(Comp *c)
{
    if (accept_op(c, '#')) {
        num_expr(c);
        expect_op(c, ',');
        num_expr(c);
        emit(c, OP_POP);
        emit(c, OP_POP);
        return;
    }
    if (accept_kw(c, KW_LPRINT)) {
        num_expr(c);
        emit(c, OP_POP);
        return;
    }
    if (tk(c)->k == TK_STR) {
        adv(c);
        expect_op(c, ',');
        num_expr(c);
        emit(c, OP_POP);
        return;
    }
    opt_list(c, 2);
    sc(c, QBS_WIDTH, 2);
}

static void st_let(Comp *c)
{
    Node *lv = parse_lvalue(c);
    expect_op(c, '=');
    Node *v = expr(c);
    if (c->err)
        return;
    emit_store(c, lv, v);
}

static void st_swap(Comp *c)
{
    Node *a = parse_lvalue(c);
    expect_op(c, ',');
    Node *b = parse_lvalue(c);
    if (c->err)
        return;
    if (a->t != b->t || a->rx != b->rx) {
        if (!(is_string(a->t) && is_string(b->t))) {
            cerr(c, "Type mismatch");
            return;
        }
    }
    emit_ref(c, a);
    emit_ref(c, b);
    emit(c, OP_SWAP);
}

static void st_midstmt(Comp *c)
{
    expect_op(c, '(');
    Node *v = parse_lvalue(c);
    if (!c->err && !is_string(v->t))
        cerr(c, "Type mismatch");
    emit_ref(c, v);
    expect_op(c, ',');
    num_expr(c);
    if (accept_op(c, ','))
        num_expr(c);
    else
        none(c);
    expect_op(c, ')');
    expect_op(c, '=');
    str_expr(c);
    sc(c, QBS_MIDSTMT, 4);
}

static void st_lrset(Comp *c, int right)
{
    Node *v = parse_lvalue(c);
    expect_op(c, '=');
    Node *e = expr(c);
    if (c->err)
        return;
    if (v->t == T_UDT) {
        if (e->t != T_UDT || !is_lvalue(e)) {
            cerr(c, "Type mismatch");
            return;
        }
        emit_ref(c, v);
        emit_ref(c, e);
        emit(c, OP_COPYREC);
        emit(c, -1);
        return;
    }
    if (!is_string(v->t) || !is_string(e->t)) {
        cerr(c, "Type mismatch");
        return;
    }
    emit_ref(c, v);
    emit_val(c, e);
    sc(c, right ? QBS_RSET : QBS_LSET, 2);
}

static void st_randomize(Comp *c)
{
    if (at_end(c)) {
        sc(c, QBS_RANDOMIZE, 0);
        return;
    }
    num_expr(c);
    sc(c, QBS_RANDOMIZE, 1);
}

static void st_end(Comp *c)
{
    Tok *t = tk(c);
    if (t->k == TK_KW) {
        switch (t->kw) {
        case KW_IF: adv(c); end_if(c); return;
        case KW_SELECT: adv(c); end_select(c); return;
        case KW_SUB: adv(c); end_proc(c, B_SUB); return;
        case KW_FUNCTION: adv(c); end_proc(c, B_FUNC); return;
        case KW_DEF: adv(c); end_proc(c, B_DEFFN); return;
        case KW_TYPE: adv(c); if (!c->checkonly) cerr(c, "END TYPE without TYPE"); return;
        }
    }
    if (!at_end(c)) {
        /* END with an exit code (later dialects) */
        num_expr(c);
        emit(c, OP_POP);
    }
    emit(c, OP_END);
}

/* statements that set up a marker themselves or need none */
static int no_marker(Comp *c)
{
    Tok *t = tk(c);
    if (t->k != TK_KW)
        return 0;
    switch (t->kw) {
    case KW_DECLARE: case KW_DEFINT: case KW_DEFLNG: case KW_DEFSNG: case KW_DEFDBL: case KW_DEFSTR:
    case KW_TYPE: case KW_SUB: case KW_FUNCTION: case KW_CONST: case KW_DATA: case KW_ELSEIF:
    case KW_ELSE: case KW_CASE: case KW_OPTION: case KW_REM: case KW_SHARED: case KW_STATIC:
    case KW_COMMON:
        return 1;
    case KW_END: {
        Tok *n = tkat(c, 1);
        return n->k == TK_KW && (n->kw == KW_IF || n->kw == KW_SELECT || n->kw == KW_SUB ||
                                 n->kw == KW_FUNCTION || n->kw == KW_DEF || n->kw == KW_TYPE);
    }
    case KW_DEF: {
        Tok *n = tkat(c, 1);
        return n->k == TK_ID;
    }
    case KW_DIM: {
        return 0;
    }
    }
    return 0;
}

void compile_statement(Comp *c)
{
    Tok *t = tk(c);
    if (t->k == TK_EOL || t->k == TK_REM)
        return;
    if (!no_marker(c))
        mark_stmt(c);
    if (t->k == TK_ID) {
        char nm[NAMELEN];
        upname(nm, t->s, t->len - (t->suffix ? 1 : 0));
        int proc = find_proc(c, nm);
        if (proc >= 0 && c->p->procs[proc].kind == PK_SUB) {
            st_call(c, 0);
            return;
        }
        if (c->checkonly && proc < 0) {
            /* unknown name not followed by "=": a SUB we cannot see from here */
            Tok *n = tkat(c, 1);
            if (!(n->k == TK_OP && (n->op == '=' || n->op == '(' || n->op == '.'))) {
                while (!at_end(c))
                    adv(c);
                return;
            }
            if (nm[0] == 'F' && nm[1] == 'N') {
                while (!at_end(c))
                    adv(c);
                return;
            }
        }
        st_let(c);
        return;
    }
    if (t->k == TK_NUM) {
        cerr(c, "Expected: statement");
        return;
    }
    if (t->k != TK_KW) {
        cerr(c, "Expected: statement");
        return;
    }
    int kw = t->kw;
    adv(c);
    switch (kw) {
    case KW_LET: st_let(c); return;
    case KW_PRINT: st_print(c, 0); return;
    case KW_LPRINT: st_print(c, 1); return;
    case KW_WRITE: st_write(c); return;
    case KW_INPUT: st_input(c); return;
    case KW_LINE: st_line(c); return;
    case KW_IF: st_if(c); return;
    case KW_ELSEIF: st_elseif(c); return;
    case KW_ELSE: st_else_block(c); return;
    case KW_END: st_end(c); return;
    case KW_SELECT: st_select(c); return;
    case KW_CASE: st_case(c); return;
    case KW_FOR: st_for(c); return;
    case KW_NEXT: st_next(c); return;
    case KW_DO: st_do(c); return;
    case KW_LOOP: st_loop(c); return;
    case KW_WHILE: st_while(c); return;
    case KW_WEND: st_wend(c); return;
    case KW_EXIT: st_exit(c); return;
    case KW_GOTO:
        emit(c, OP_JMP);
        label_ref_tok(c, 0, 0);
        return;
    case KW_GOSUB:
        emit(c, OP_GOSUB);
        label_ref_tok(c, 0, 0);
        return;
    case KW_RETURN:
        if (at_end(c))
            emit(c, OP_RETURN);
        else {
            emit(c, OP_RETURNTO);
            label_ref_tok(c, 0, 0);
        }
        return;
    case KW_SUB:
        st_sub(c, PK_SUB);
        return;
    case KW_FUNCTION:
        st_sub(c, PK_FUNC);
        return;
    case KW_DEF: st_def(c); return;
    case KW_DECLARE:
        while (!at_end(c))
            adv(c);
        return;
    case KW_CALL: st_call(c, 1); return;
    case KW_DIM: st_dim(c, KW_DIM); return;
    case KW_REDIM: st_dim(c, KW_REDIM); return;
    case KW_STATIC: st_dim(c, KW_STATIC); return;
    case KW_SHARED: st_dim(c, KW_SHARED); return;
    case KW_COMMON: st_dim(c, KW_COMMON); return;
    case KW_ERASE: st_erase(c); return;
    case KW_CONST: st_const(c); return;
    case KW_OPTION:
        expect_kw(c, KW_BASE);
        if (tk(c)->k == TK_NUM && (tk(c)->num == 0 || tk(c)->num == 1)) {
            c->option_base = (int)tk(c)->num;
            adv(c);
        } else
            cerr(c, "Expected: 0 or 1");
        return;
    case KW_DEFINT: case KW_DEFLNG: case KW_DEFSNG: case KW_DEFDBL: case KW_DEFSTR: {
        int ty = deftype_kw(kw);
        for (;;) {
            Tok *a = tk(c);
            if (a->k != TK_ID) {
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
                c->deftype[i] = (char)ty;
            if (!accept_op(c, ','))
                break;
        }
        return;
    }
    case KW_TYPE:
        if (c->inproc) {
            cerr(c, "TYPE not allowed in procedures");
            return;
        }
        while (!at_end(c))
            adv(c);
        if (!c->checkonly)
            c->intype = 1;
        return;
    case KW_DATA: st_data(c); return;
    case KW_READ:
        for (;;) {
            Node *v = parse_lvalue(c);
            if (v->t == T_UDT)
                cerr(c, "Type mismatch");
            emit_ref(c, v);
            emit(c, OP_READ);
            if (!accept_op(c, ','))
                break;
        }
        return;
    case KW_RESTORE:
        emit(c, OP_RESTORE);
        if (at_end(c))
            emit(c, 0);
        else
            label_ref_tok(c, 1, 1);
        return;
    case KW_SWAP: st_swap(c); return;
    case KW_STOP: emit(c, OP_STOP); return;
    case KW_SYSTEM: sc(c, QBS_SYSTEM, 0); return;
    case KW_RANDOMIZE: st_randomize(c); return;
    case KW_ON: st_on(c); return;
    case KW_RESUME: st_resume(c); return;
    case KW_ERROR: num_expr(c); sc(c, QBS_ERROR, 1); return;
    case KW_CLS:
        if (at_end(c))
            none(c);
        else
            num_expr(c);
        sc(c, QBS_CLS, 1);
        return;
    case KW_LOCATE: opt_list(c, 5); sc(c, QBS_LOCATE, 5); return;
    case KW_COLOR: opt_list(c, 3); sc(c, QBS_COLOR, 3); return;
    case KW_SCREEN: opt_list(c, 5); sc(c, QBS_SCREEN, 5); return;
    case KW_WIDTH: st_width(c); return;
    case KW_VIEW: st_view(c); return;
    case KW_WINDOW: st_window(c); return;
    case KW_PSET: st_pset(c, 0); return;
    case KW_PRESET: st_pset(c, 1); return;
    case KW_CIRCLE: st_circle(c); return;
    case KW_PAINT: st_paint(c); return;
    case KW_DRAW: str_expr(c); sc(c, QBS_DRAW, 1); return;
    case KW_GET:
        if (isop(c, '(') || iskw(c, KW_STEP))
            st_gget(c);
        else
            st_fgetput(c, 0);
        return;
    case KW_PUT:
        if (isop(c, '(') || iskw(c, KW_STEP))
            st_gput(c);
        else
            st_fgetput(c, 1);
        return;
    case KW_PALETTE: st_palette(c); return;
    case KW_PCOPY: num_expr(c); expect_op(c, ','); num_expr(c); sc(c, QBS_PCOPY, 2); return;
    case KW_BEEP: sc(c, QBS_BEEP, 0); return;
    case KW_SOUND: num_expr(c); expect_op(c, ','); num_expr(c); sc(c, QBS_SOUND, 2); return;
    case KW_PLAY:
        if (accept_kw(c, KW_ON)) {
            push_int(c, 1);
            sc(c, QBS_PLAYEV, 1);
        } else if (accept_kw(c, KW_OFF)) {
            push_int(c, 0);
            sc(c, QBS_PLAYEV, 1);
        } else if (accept_kw(c, KW_STOP)) {
            push_int(c, 2);
            sc(c, QBS_PLAYEV, 1);
        } else {
            str_expr(c);
            sc(c, QBS_PLAY, 1);
        }
        return;
    case KW_TIMER:
        if (accept_kw(c, KW_ON))
            sc(c, QBS_TIMERON, 0);
        else if (accept_kw(c, KW_OFF))
            sc(c, QBS_TIMEROFF, 0);
        else if (accept_kw(c, KW_STOP))
            sc(c, QBS_TIMERSTOP, 0);
        else
            cerr(c, "Expected: ON or OFF or STOP");
        return;
    case KW_KEY: st_key(c); return;
    case KW_STRIG: case KW_PEN: case KW_COM:
        if (accept_op(c, '(')) {
            num_expr(c);
            expect_op(c, ')');
            emit(c, OP_POP);
        }
        if (!accept_kw(c, KW_ON) && !accept_kw(c, KW_OFF) && !accept_kw(c, KW_STOP))
            cerr(c, "Expected: ON or OFF or STOP");
        return;
    case KW_SLEEP:
        if (at_end(c))
            none(c);
        else
            num_expr(c);
        sc(c, QBS_SLEEP, 1);
        return;
    case KW_OPEN: st_open(c); return;
    case KW_CLOSE: st_close(c); return;
    case KW_RESET: sc(c, QBS_RESET, 0); return;
    case KW_SEEK: file_num(c); expect_op(c, ','); num_expr(c); sc(c, QBS_SEEK, 2); return;
    case KW_FIELD: st_field(c); return;
    case KW_LSET: st_lrset(c, 0); return;
    case KW_RSET: st_lrset(c, 1); return;
    case KW_MID: st_midstmt(c); return;
    case KW_NAME: str_expr(c); expect_kw(c, KW_AS); str_expr(c); sc(c, QBS_NAME, 2); return;
    case KW_KILL: str_expr(c); sc(c, QBS_KILL, 1); return;
    case KW_MKDIR: str_expr(c); sc(c, QBS_MKDIR, 1); return;
    case KW_RMDIR: str_expr(c); sc(c, QBS_RMDIR, 1); return;
    case KW_CHDIR: str_expr(c); sc(c, QBS_CHDIR, 1); return;
    case KW_FILES:
        if (at_end(c))
            none(c);
        else
            str_expr(c);
        sc(c, QBS_FILES, 1);
        return;
    case KW_SHELL:
        if (at_end(c))
            none(c);
        else
            str_expr(c);
        sc(c, QBS_SHELL, 1);
        return;
    case KW_ENVIRON: str_expr(c); sc(c, QBS_ENVIRON, 1); return;
    case KW_CHAIN:
        str_expr(c);
        while (accept_op(c, ','))
            if (!arg_missing(c)) {
                Node *n = expr(c);
                (void)n;
            }
        sc(c, QBS_CHAIN, 1);
        return;
    case KW_RUN:
        if (at_end(c))
            none(c);
        else if (tk(c)->k == TK_NUM || tk(c)->k == TK_ID) {
            emit(c, OP_PUSHL);
            label_ref_tok(c, 0, 1);
        } else
            str_expr(c);
        sc(c, QBS_RUN, 1);
        return;
    case KW_CLEAR:
        while (!at_end(c)) {
            if (!accept_op(c, ',')) {
                Node *n = expr(c);
                (void)n;
            }
        }
        sc(c, QBS_CLEAR, 0);
        return;
    case KW_POKE: num_expr(c); expect_op(c, ','); num_expr(c); sc(c, QBS_POKE, 2); return;
    case KW_OUT: num_expr(c); expect_op(c, ','); num_expr(c); sc(c, QBS_OUT, 2); return;
    case KW_WAIT:
        num_expr(c);
        expect_op(c, ',');
        num_expr(c);
        if (accept_op(c, ','))
            num_expr(c);
        else
            none(c);
        sc(c, QBS_WAIT, 3);
        return;
    case KW_BLOAD:
        str_expr(c);
        if (accept_op(c, ','))
            num_expr(c);
        else
            none(c);
        sc(c, QBS_BLOAD, 2);
        return;
    case KW_BSAVE:
        str_expr(c);
        expect_op(c, ',');
        num_expr(c);
        expect_op(c, ',');
        num_expr(c);
        sc(c, QBS_BSAVE, 3);
        return;
    case KW_LOCK: case KW_UNLOCK:
        file_num(c);
        emit(c, OP_POP);
        if (accept_op(c, ',')) {
            if (!iskw(c, KW_TO)) {
                num_expr(c);
                emit(c, OP_POP);
            }
            if (accept_kw(c, KW_TO)) {
                num_expr(c);
                emit(c, OP_POP);
            }
        }
        return;
    case KW_TRON: case KW_TROFF:
        return;
    case KW_IOCTL:
        file_num(c);
        expect_op(c, ',');
        str_expr(c);
        emit(c, OP_POP);
        emit(c, OP_POP);
        return;
    }
    cerr(c, "Expected: statement");
}

void compile_line(Comp *c)
{
    if (c->intype) {
        if (iskw(c, KW_END) && tkat(c, 1)->k == TK_KW && tkat(c, 1)->kw == KW_TYPE)
            c->intype = 0;
        return;
    }
    Tok *t = tk(c);
    if (t->k == TK_NUM) {
        if ((t->ntype != T_INT && t->ntype != T_LNG) || t->num < 0 || t->num != qb_trunc(t->num)) {
            cerr(c, "Expected: statement");
            return;
        }
        char buf[24];
        int n = qb_itoa((long long)t->num, buf);
        if (!c->checkonly)
            label_define(c, buf, n);
        c->basline = (int)t->num;
        adv(c);
    } else if (t->k == TK_ID && !t->suffix && tkat(c, 1)->k == TK_OP && tkat(c, 1)->op == ':') {
        if (!c->checkonly)
            label_define(c, t->s, t->len);
        adv(c);
        adv(c);
    }
    for (;;) {
        t = tk(c);
        if (t->k == TK_EOL)
            break;
        if (t->k == TK_REM) {
            /* metacommands */
            const char *s = t->s;
            int n = t->len, i = 0;
            while (i < n && (s[i] == ' ' || s[i] == '\t'))
                i++;
            if (i < n && s[i] == '$') {
                if (qb_strnieq(s + i, "$DYNAMIC", 8))
                    c->dynamic = 1;
                else if (qb_strnieq(s + i, "$STATIC", 7))
                    c->dynamic = 0;
                else if (qb_strnieq(s + i, "$INCLUDE", 8) && !c->checkonly)
                    cerr(c, "$INCLUDE is not supported: paste the file into the program");
            }
            break;
        }
        if (accept_op(c, ':'))
            continue;
        compile_statement(c);
        if (c->err || c->intype)
            return;
        t = tk(c);
        if (t->k == TK_EOL || t->k == TK_REM)
            continue;
        if (accept_op(c, ':'))
            continue;
        cerr(c, "Expected: end-of-statement");
        return;
    }
}
