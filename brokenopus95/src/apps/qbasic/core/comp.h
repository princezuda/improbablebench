/* Compiler internals shared by compile.c (symbols, expressions, driver)
 * and stmt.c (statements). */
#ifndef COMP_H
#define COMP_H
#include "qb.h"

#define NAMELEN 41
#define MAXTOK 400
#define MAXNODES 3000
#define HASHSZ 1024

enum { SY_VAR = 1, SY_ARR, SY_CONST };

typedef struct Sym {
    char name[NAMELEN];
    int kind, scope;
    int t, rx;
    int where, off;
    int shared, asdecl;
    int ndims, dynamic, isstatic, allocated;
    double cnum;
    int cstr;           /* pooled string index for string constants */
    int next;           /* hash chain */
    int implicit;
    int line;
    int lb[MAXDIMS], ub[MAXDIMS];
} Sym;

enum { N_NUM = 1, N_STR, N_VAR, N_ARR, N_FIELD, N_BIN, N_UN, N_BI, N_CALL, N_AREF, N_NONE, N_RETVAL };

typedef struct Node {
    int k, t, rx;
    int op;
    double num;
    int sidx;
    Sym *sym;
    int where, off;
    int id, nargs;
    struct Node *a, *b;
    struct Node **args;
    int col;
} Node;

typedef struct Label {
    char name[NAMELEN];
    int scope, pc, defined, datapos, line;
} Label;

typedef struct Fixup {
    int at, label, line, kind;      /* kind 0: code address, 1: DATA position */
} Fixup;

enum { B_IF = 1, B_SELECT, B_FOR, B_DO, B_WHILE, B_SUB, B_FUNC, B_DEFFN, B_SIF };

typedef struct Block {
    int kind, line;
    int top;                /* loop top / proc body start */
    int next;               /* pending jump to the next branch (-1 none) */
    int ends[64];           /* pending jumps to the end of the block */
    int nends;
    int exits[64];          /* EXIT FOR / EXIT DO */
    int nexits;
    /* FOR */
    Sym *var;
    int vwhere, voff, vt, lwhere, loff, swhere, soff;
    int bodypc;
    /* DO */
    /* SELECT */
    int twhere, toff, tt;
    int haselse, ncase;
    /* procs */
    int proc, skipjmp, entryjmp;
} Block;

typedef struct ProcInfo {
    char name[NAMELEN];
    int sfx;
    int line;
    int declared;
} ProcInfo;

struct Comp {
    Prog *p;
    const char *src;
    int srclen;
    int *linestart, *linelen;
    int nlines;
    int line;
    int basline;
    Tok toks[MAXTOK];
    int ntok, tp;
    Tok eol;
    int err;
    CompErr *ce;
    /* symbols */
    Sym *syms;
    int nsyms, capsyms;
    int hash[HASHSZ];
    int scope;              /* -1 module, else proc index */
    int inproc;             /* compiling a SUB/FUNCTION body */
    int deffn;              /* compiling a DEF FN body (proc index) or -1 */
    int proc_static;        /* whole procedure is STATIC */
    int fsize;              /* current frame size */
    char deftype[26];
    int option_base;
    int dynamic;            /* $DYNAMIC in effect */
    /* procs */
    ProcInfo *pinfo;
    int npinfo, cappinfo;
    /* labels */
    Label *labels;
    int nlabels, caplabels;
    Fixup *fix;
    int nfix, capfix;
    /* blocks */
    Block blocks[48];
    int nblocks;
    /* statement markers */
    int sif;                /* inside a single-line IF */
    int laststmt;
    /* nodes */
    Node nodes[MAXNODES];
    int nnodes;
    Node *argpool[MAXNODES];
    int nargpool;
    /* init block: global static arrays to allocate at start */
    int *initarr;           /* sym indexes */
    int ninit, capinit;
    int *procarr;           /* sym indexes for the current proc prologue */
    int nprocarr, capprocarr;
    int checkonly;          /* single line syntax check */
    int nhidden;
    int pass;
    int intype;
    int markpc;
};

/* compile.c */
void cerr(Comp *c, const char *fmt, ...);
Tok *tk(Comp *c);
Tok *tkat(Comp *c, int ahead);
void adv(Comp *c);
int isop(Comp *c, int op);
int iskw(Comp *c, int kw);
int accept_op(Comp *c, int op);
int accept_kw(Comp *c, int kw);
void expect_op(Comp *c, int op);
void expect_kw(Comp *c, int kw);
int at_end(Comp *c);
int emit(Comp *c, int w);
int pc_(Comp *c);
void patch(Comp *c, int at, int value);
int sfx_type(int sfx);
int default_type(Comp *c, const char *name);
void upname(char *dst, const char *s, int n);
Sym *find_var(Comp *c, const char *name, int sfx, int kind, int create);
Sym *new_sym(Comp *c, const char *name, int kind, int scope);
Sym *find_const(Comp *c, const char *name);
int alloc_storage(Comp *c, int t, int rx, int global);
int parse_type(Comp *c, int *t, int *rx);
int find_udt(Comp *c, const char *name);
int find_proc(Comp *c, const char *name);
Node *expr(Comp *c);
Node *parse_lvalue(Comp *c);
Node *new_node(Comp *c, int k);
void emit_val(Comp *c, Node *n);
void emit_ref(Comp *c, Node *n);
void emit_conv(Comp *c, int t);
void emit_store(Comp *c, Node *lv, Node *val);
int is_lvalue(Node *n);
int is_numeric(int t);
int is_string(int t);
void emit_args_call(Comp *c, int proc, Node **args, int nargs);
int label_ref(Comp *c, const char *name, int n, int module, int kind);
void label_ref_tok(Comp *c, int kind, int module);
int label_define(Comp *c, const char *name, int n);
Sym *hidden_var(Comp *c, int t, int rx);
int node_const(Comp *c, Node *n, Val *out);
void emit_push_num(Comp *c, double v, int t);
int parse_array_decl(Comp *c, int shared, int redim, int stat);
void mark_stmt(Comp *c);
int deftype_kw(int kw);
void emit_array_alloc(Comp *c, Sym *s, int unused);
Sym *declare_array(Comp *c, const char *name, int t, int rx, int asdecl, int shared, int stat);
void place_sym(Comp *c, Sym *s, int arrayslot);

/* stmt.c */
void compile_statement(Comp *c);
void compile_line(Comp *c);
void finish_proc(Comp *c, Block *b);

#endif
