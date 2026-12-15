/* Infinity BASIC (∞ BASIC) core: shared definitions.
 *
 * Portable C. The core uses nothing from a C library except the memory and
 * string primitives declared below, which the host supplies (the Infinity 95
 * rtl on Win32, the system libc in the Linux test harness). Everything that
 * touches the outside world goes through the platform interface in qbplat.h.
 */
#ifndef QB_H
#define QB_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);

#include "qbplat.h"

#define QB_VERSION "1.0"
#define QB_TITLE   "Infinity BASIC"

/* ------------------------------------------------------------------ types */
enum {
    T_NONE = 0, /* missing optional argument */
    T_INT,      /* INTEGER  % 16-bit */
    T_LNG,      /* LONG     & 32-bit */
    T_SNG,      /* SINGLE   ! */
    T_DBL,      /* DOUBLE   # */
    T_STR,      /* STRING   $ (variable length; storage holds a QStr pointer) */
    T_FSTR,     /* STRING * n (storage holds n bytes) */
    T_UDT,      /* user TYPE record */
    T_REF,      /* stack only: reference to storage */
    T_AREF      /* stack only: reference to an array slot */
};

#define SLOT 8          /* bytes reserved for a pointer slot (string, array) */
#define MAXDIMS 8

typedef struct QStr {
    int32_t ref;
    int32_t len;
    char d[];
} QStr;

typedef struct Val {
    uint8_t t;          /* T_* */
    uint8_t rt;         /* T_REF/T_AREF: storage type */
    uint16_t pad;
    int32_t rx;         /* T_REF: fixed length (T_FSTR) or udt index (T_UDT) */
    union {
        int32_t i;
        double d;
        QStr *s;
        void *p;
    };
} Val;

typedef struct QArray {
    int32_t t, rx, esz, nd, count, dyn;
    int32_t lb[MAXDIMS], ext[MAXDIMS];
    uint8_t *data;
} QArray;

/* ---------------------------------------------------------------- program */
enum { PK_SUB = 1, PK_FUNC, PK_DEFFN };
enum { PM_REF = 0, PM_VAL = 1, PM_ARRAY = 2 };
enum { CL_STR = 1, CL_ARR = 2 };

typedef struct QProc {
    int32_t kind, pc, frame, nparams, param0, rettype, retrx, retoff;
    int32_t ncleanup, cleanup0, name, defined, isstatic;
} QProc;
typedef struct QParam { int32_t t, rx, mode, off, tmpoff; } QParam;
typedef struct QClean { int32_t off, kind; } QClean;
typedef struct QUdt { int32_t size, field0, nfields, name; } QUdt;
typedef struct QField { int32_t t, rx, off, name, udt; } QField;
typedef struct QData { int32_t str, len, quoted; } QData;
typedef struct QStmt { int32_t pc, line, basline, next; } QStmt;

typedef struct Prog {
    int32_t *code; int ncode, capcode;
    double *nums; int nnums, capnums;
    char *pool; int npool, cappool;
    int32_t *strs; int nstrs, capstrs;     /* (offset, length) pairs into pool */
    QProc *procs; int nprocs, capprocs;
    QParam *params; int nparams, capparams;
    QClean *cleans; int ncleans, capcleans;
    QUdt *udts; int nudts, capudts;
    QField *fields; int nfields, capfields;
    QData *data; int ndata, capdata;
    QStmt *stmts; int nstmts, capstmts;
    QClean *gcleans; int ngcleans, capgcleans;   /* global string/array slots */
    int32_t gsize;
    int32_t entry;
} Prog;

/* growable arrays */
void *qb_grow(void *p, int n, int *cap, int esz);
#define VPUSH(arr, n, cap, v) do { if ((n) >= (cap)) (arr) = qb_grow((arr), (n), &(cap), sizeof *(arr)); (arr)[(n)++] = (v); } while (0)

Prog *prog_new(void);
void prog_free(Prog *p);
int prog_save(Prog *p, uint8_t **buf, int *len);
Prog *prog_load(const uint8_t *buf, int len);
int prog_str(Prog *p, const char *s, int len);     /* add a pooled string, return index */

/* ---------------------------------------------------------------- opcodes */
enum {
    OP_NOP, OP_LINE, OP_PUSHI, OP_PUSHL, OP_PUSHS, OP_PUSHD, OP_PUSHSTR, OP_PUSHNONE,
    OP_POP, OP_DUP,
    OP_LD, OP_ST, OP_REF, OP_AREF, OP_ARR, OP_FIELD, OP_LDREF, OP_STREF, OP_COPYREC, OP_CONV,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_IDIV, OP_MOD, OP_POW, OP_NEG,
    OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE,
    OP_NOT, OP_AND, OP_OR, OP_XOR, OP_EQV, OP_IMP,
    OP_JMP, OP_JZ, OP_JNZ, OP_GOSUB, OP_RETURN, OP_RETURNTO, OP_ONGOTO, OP_ONGOSUB,
    OP_CALL, OP_RET, OP_FORCHK, OP_FORNEXT,
    OP_END, OP_STOP, OP_BI, OP_SC,
    OP_PRINT, OP_PRCOMMA, OP_PRTAB, OP_PRSPC, OP_PRNL, OP_SETOUT,
    OP_USING, OP_USINGITEM, OP_USINGEND, OP_WRITE, OP_WRITESEP, OP_WRITEEND,
    OP_INPUT, OP_LINPUT, OP_READ, OP_RESTORE, OP_SWAP,
    OP_ONERR, OP_RESUME, OP_DIM, OP_REDIM, OP_ERASE,
    OP_CASEIS, OP_CASERANGE,
    OP_IMMEND,
    OP_COUNT
};

/* builtin functions (OP_BI id nargs) */
enum {
    BI_ABS = 1, BI_ASC, BI_ATN, BI_CDBL, BI_CHR, BI_CINT, BI_CLNG, BI_COS, BI_CSNG, BI_CSRLIN,
    BI_CVD, BI_CVI, BI_CVL, BI_CVS, BI_CVDMBF, BI_CVSMBF, BI_COMMAND, BI_DATE, BI_ENVIRON, BI_EOF,
    BI_ERDEV, BI_ERDEVS, BI_ERL, BI_ERR, BI_EXP, BI_FILEATTR, BI_FIX, BI_FRE, BI_FREEFILE, BI_HEX,
    BI_INKEY, BI_INP, BI_INPUTS, BI_INSTR, BI_INT, BI_IOCTLS, BI_LBOUND, BI_LCASE, BI_LEFT, BI_LEN,
    BI_LOC, BI_LOF, BI_LOG, BI_LPOS, BI_LTRIM, BI_MID, BI_MKD, BI_MKI, BI_MKL, BI_MKS,
    BI_MKDMBF, BI_MKSMBF, BI_OCT, BI_PEEK, BI_PEN, BI_PLAY, BI_PMAP, BI_POINT, BI_POS, BI_RIGHT,
    BI_RND, BI_RTRIM, BI_SADD, BI_SCREEN, BI_SEEK, BI_SETMEM, BI_SGN, BI_SIN, BI_SPACE, BI_SQR,
    BI_STICK, BI_STR, BI_STRIG, BI_STRING, BI_TAN, BI_TIME, BI_TIMER, BI_UBOUND, BI_UCASE, BI_VAL,
    BI_VARPTR, BI_VARPTRS, BI_VARSEG, BI_LENREF, BI_LENUDT,
    BI_COUNT
};

/* builtin statements (OP_SC id nargs) */
enum {
    QBS_CLS = 1, QBS_LOCATE, QBS_COLOR, QBS_SCREEN, QBS_WIDTH, QBS_VIEWPRINT, QBS_VIEW, QBS_WINDOW,
    QBS_PSET, QBS_PRESET, QBS_LINE, QBS_CIRCLE, QBS_PAINT, QBS_DRAW, QBS_GGET, QBS_GPUT, QBS_PALETTE,
    QBS_PALUSING, QBS_PCOPY, QBS_BEEP, QBS_SOUND, QBS_PLAY, QBS_PLAYEV, QBS_RANDOMIZE, QBS_SLEEP,
    QBS_OPEN, QBS_CLOSE, QBS_FGET, QBS_FPUT, QBS_SEEK, QBS_KILL, QBS_NAME, QBS_MKDIR, QBS_RMDIR,
    QBS_CHDIR, QBS_FILES, QBS_FIELD, QBS_LSET, QBS_RSET, QBS_MIDSTMT, QBS_POKE, QBS_DEFSEG, QBS_OUT,
    QBS_WAIT, QBS_SHELL, QBS_ERROR, QBS_TIMERON, QBS_TIMEROFF, QBS_TIMERSTOP, QBS_ONTIMER,
    QBS_KEYON, QBS_KEYOFF, QBS_KEYSTOP, QBS_ONKEY, QBS_KEYSET, QBS_KEYLIST, QBS_CLEAR, QBS_RESET,
    QBS_ENVIRON, QBS_LOCK, QBS_UNLOCK, QBS_CALLABS, QBS_CHAIN, QBS_RUN, QBS_BLOAD, QBS_BSAVE,
    QBS_SYSTEM, QBS_TRON, QBS_TROFF, QBS_KEYDISP, QBS_STRIGON, QBS_PENON, QBS_INTERRUPT,
    QBS_COUNT
};

/* ------------------------------------------------------------------ lexer */
enum { TK_EOL = 0, TK_NUM, TK_STR, TK_ID, TK_KW, TK_OP, TK_REM, TK_DATA };
enum {
    OPC_LE = 256, OPC_GE, OPC_NE
};

typedef struct Tok {
    int k;              /* TK_* */
    int kw;             /* keyword id */
    int op;             /* operator char or OPC_* */
    int col;            /* column in the source line */
    int ntype;          /* TK_NUM: T_INT/T_LNG/T_SNG/T_DBL */
    double num;
    int suffix;         /* TK_ID: type suffix char or 0 */
    int len;            /* TK_STR/TK_ID/TK_REM/TK_DATA length */
    const char *s;      /* text pointer into the source line */
    int endcol;
} Tok;

int lex_line(const char *line, int len, Tok *toks, int max, char *err, int errmax);
int kw_lookup(const char *s, int len);
const char *kw_name(int kw);
int lex_capitalize(const char *in, int len, char *out, int outmax);

/* keywords */
enum {
    KW_NONE = 0,
#define KW(id, name) KW_##id,
#include "keywords.h"
#undef KW
    KW_COUNT
};

/* --------------------------------------------------------------- compiler */
typedef struct CompErr {
    int line;           /* 0-based source line */
    int col;
    char msg[96];
} CompErr;

typedef struct Comp Comp;
Prog *qb_compile(const char *src, int len, CompErr *err);
int qb_check_line(const char *line, int len, CompErr *err);

/* --------------------------------------------------------------- screen */
typedef struct Screen {
    int mode;
    int w, h;                   /* pixels of the rendered page */
    int cols, rows;
    int cw, ch;                 /* cell size in pixels */
    int ncolors;
    int maxattr;                /* highest attribute number */
    int npages, apage, vpage;
    uint8_t *pix[8];            /* graphics pages, one byte per pixel */
    uint8_t *chars[8];          /* character cells (all modes) */
    uint8_t *attrs[8];          /* attribute cells */
    uint32_t pal[256];          /* attribute -> 0xRRGGBB */
    int32_t palval[256];        /* attribute -> PALETTE colour value */
    int fg, bg;
    int crow, ccol;             /* cursor, 1-based */
    int cursor_on, cur_start, cur_stop;
    int vtop, vbot;             /* VIEW PRINT */
    int wrap;                   /* WIDTH columns for wrapping */
    /* graphics state */
    int vx1, vy1, vx2, vy2, vscreen, view_on;
    int win_on, win_screen;
    double wx1, wy1, wx2, wy2;
    double lastx, lasty;
    int dangle, dscale, dturn, dcolor;
    int cga_pal, border;
    volatile int dirty;
    int ega64;                  /* palette values are EGA 0-63 (else VGA 18-bit) */
    int textmem_seg;
} Screen;

Screen *scr_new(void);
void scr_free(Screen *s);
int scr_set_mode(Screen *s, int mode, int apage, int vpage);
int scr_set_width(Screen *s, int cols, int rows);
void scr_cls(Screen *s, int what);
void scr_putc(Screen *s, int c);
void scr_puts(Screen *s, const char *p, int n);
void scr_newline(Screen *s);
void scr_locate(Screen *s, int row, int col);
void scr_scroll_up(Screen *s);
void scr_put_cell(Screen *s, int row, int col, int c, int attr);
int scr_text_attr(Screen *s);
void scr_draw_char(Screen *s, int page, int row, int col, int c, int fgc, int bgc);
void scr_render(Screen *s, uint32_t *out, int *w, int *h, int blink, int cursor);
void scr_default_palette(Screen *s);
void scr_set_palette(Screen *s, int attr, int32_t color);
uint32_t scr_ega_rgb(int v);
uint32_t scr_vga_rgb(int32_t v);
void scr_render_cells(const uint8_t *chars, const uint8_t *attrs, int cols, int rows, int cw, int ch,
                      const uint32_t *pal, uint32_t *out, int stride, int blink, int cur_row, int cur_col,
                      int cur_start, int cur_stop);
extern const uint8_t qb_font8[2048];
const uint8_t *qb_font(int height);

/* ------------------------------------------------------------------ files */
typedef struct QFile {
    int open, mode;             /* FM_* */
    void *h;
    int reclen;
    int64_t pos;                /* byte position */
    uint8_t *buf;               /* read buffer (sequential input) */
    int bufn, bufp;
    int64_t bufpos;             /* file offset of buf[0] */
    int col;                    /* output column (for PRINT # commas and TAB) */
    int eofhit;
    uint8_t *rec;               /* RANDOM record buffer (FIELD) */
    int nfield;
    struct { void *ref; int off, len; } fields[32];
    int64_t lastrec;
    char name[128];
} QFile;
enum { FM_INPUT = 1, FM_OUTPUT = 2, FM_RANDOM = 4, FM_APPEND = 8, FM_BINARY = 32 };
#define QB_MAXFILES 256

/* -------------------------------------------------------------------- VM */
typedef struct CallFrame {
    int32_t proc, retpc, gsp0;
    uint8_t *fp;
    int32_t fsp;
    int32_t stmt, stmt_sp;
    int32_t outch;              /* PRINT # channel of the calling statement */
} CallFrame;

typedef struct GosubEnt { int32_t retpc, csp, event, stmt; } GosubEnt;

enum { VM_RUNNING = 0, VM_END, VM_ERROR, VM_PAUSED, VM_BREAK, VM_STOPPED, VM_IMMDONE, VM_WAITING };

typedef struct VM {
    Prog *p;
    uint8_t *g;
    int gcap;
    Val *st; int sp, stcap;
    CallFrame *cs; int csp, cscap;
    GosubEnt *gs; int gsp, gscap;
    uint8_t *fstack; int fsp, fscap;
    uint8_t *fp;
    int pc;
    int stmt;                   /* current statement index */
    int stmt_sp;
    int status;
    /* errors */
    int err;                    /* pending runtime error code */
    int errnum, erl;            /* ERR / ERL */
    int onerr_pc;               /* 0 = none */
    int in_handler;
    int err_stmt, err_csp, err_sp;
    int errline;                /* source line of the unhandled error */
    char errmsg[80];
    /* output */
    int outch;                  /* 0 = screen, n = file */
    int using_active;
    QStr *using_fmt;
    int using_pos;
    /* data */
    int dataptr;
    /* random numbers */
    uint32_t rnd_seed;
    double rnd_last;
    /* events */
    double timer_interval, timer_next;
    int timer_pc, timer_state, timer_busy;
    int key_pc[32], key_state[32], key_busy, key_any;
    int key_defs[32];
    int play_pc, play_state, play_count, play_busy;
    int inkey_idle;
    /* VARPTR/VARSEG registrations: segment n maps to ptrs[n] */
    struct { uint8_t *p; int size; } ptrs[9];
    int ptrs_n, ptrs_next;
    struct { uint8_t *p; int t; } vref[64];     /* VARPTR$ references */
    int vref_n;
    QArray *last_arr;           /* array touched by the last element reference */
    int exit_system;            /* SYSTEM: leave without "Press any key" */
    int cursor_user;
    /* devices */
    Screen *scr;
    QFile files[QB_MAXFILES];
    int defseg;
    uint8_t *mem;               /* emulated conventional memory for PEEK/POKE */
    int port3c8, port3c7, dacidx, lastscan;
    int soundbg;                /* PLAY in background (MB) */
    int play_octave, play_len, play_tempo, play_mode;  /* PLAY state */
    int keydisp;
    /* debugging */
    uint8_t *bp; int nbp;       /* breakpoints by source line */
    int step;                   /* 1 = stop at the next statement, 2 = step over */
    int step_depth;
    int resume_skip_bp;         /* do not stop again on the statement we paused on */
    volatile int break_req;
    int pause_line;
    int icount;
    char command[256];
    /* immediate mode */
    int imm;
} VM;

VM *vm_new(Prog *p, Screen *scr);
void vm_free(VM *vm);
void vm_reset(VM *vm);
int vm_run(VM *vm);
void vm_raise(VM *vm, int code);
const char *qb_errmsg(int code);
int vm_cur_line(VM *vm);
void vm_set_prog(VM *vm, Prog *p);

/* runtime helpers (rt.c) */
void rt_bi(VM *vm, int id, int nargs);
void rt_sc(VM *vm, int id, int nargs);
void rt_print_val(VM *vm, Val *v);
void rt_print_str(VM *vm, const char *s, int n);
void rt_print_comma(VM *vm);
void rt_print_tab(VM *vm, int col);
void rt_print_spc(VM *vm, int n);
void rt_print_nl(VM *vm);
void rt_using_begin(VM *vm, QStr *fmt);
void rt_using_item(VM *vm, Val *v);
void rt_using_end(VM *vm, int nl);
void rt_write_val(VM *vm, Val *v);
void rt_write_sep(VM *vm);
void rt_write_end(VM *vm);
void rt_input(VM *vm, int flags, int nvars, int fileno, QStr *prompt);
void rt_line_input(VM *vm, int flags, int fileno, QStr *prompt);
void rt_read(VM *vm);
void rt_close_all(VM *vm);
int rt_key_trap(VM *vm, int key);

/* graphics (gfx.c) */
void gfx_pset(VM *vm, Val *a, int n, int preset);
void gfx_line(VM *vm, Val *a, int n);
void gfx_circle(VM *vm, Val *a, int n);
void gfx_paint(VM *vm, Val *a, int n);
void gfx_draw(VM *vm, QStr *s);
void gfx_get(VM *vm, Val *a, int n);
void gfx_put(VM *vm, Val *a, int n);
void gfx_view(VM *vm, Val *a, int n);
void gfx_window(VM *vm, Val *a, int n);
double gfx_point(VM *vm, Val *a, int n);
double gfx_pmap(VM *vm, double v, int fn);
void gfx_reset_view(Screen *s);
void gfx_pset_phys(Screen *s, int x, int y, int c);
int gfx_get_phys(Screen *s, int x, int y);

/* sound (sound.c) */
void snd_sound(VM *vm, double freq, double ticks);
void snd_play(VM *vm, const char *s, int n);
void snd_beep(VM *vm);
int snd_parse_play(VM *vm, const char *s, int n, int execute);

/* values and strings (val.c) */
QStr *qs_new(int len);
QStr *qs_make(const char *s, int len);
QStr *qs_cstr(const char *s);
static inline QStr *qs_ref(QStr *s) { if (s) s->ref++; return s; }
void qs_unref(QStr *s);
static inline int qs_len(const QStr *s) { return s ? s->len : 0; }
static inline const char *qs_ptr(const QStr *s) { return s ? s->d : ""; }
QStr *qs_cat(QStr *a, QStr *b);
int qs_cmp(const QStr *a, const QStr *b);
void val_free(Val *v);
double val_num(const Val *v);
int type_size(Prog *p, int t, int rx);

/* numbers (num.c) */
int fmt_number(double v, int t, char *out, int forprint);
int fmt_digits(double v, int prec, char *digits, int *exp10);
double parse_number(const char *s, int n, int *used, int *type);
double qb_round_even(double x);
double qb_floor(double x);
double qb_trunc(double x);
double qb_fabs(double x);
double qb_sqrt(double x);
double qb_sin(double x);
double qb_cos(double x);
double qb_tan(double x);
double qb_atan(double x);
double qb_atan2(double y, double x);
double qb_exp(double x);
double qb_log(double x);
double qb_pow(double x, double y, int *err);
double qb_fmod(double x, double y);
float qb_tosingle(double x);
int qb_isnan(double x);
int qb_isinf(double x);

/* small string helpers (util.c) */
int qb_toupper(int c);
int qb_tolower(int c);
int qb_strieq(const char *a, const char *b);
int qb_strnieq(const char *a, const char *b, int n);
void qb_strlcpy(char *d, const char *s, int n);
int qb_strcmp(const char *a, const char *b);
int qb_itoa(long long v, char *out);
int qb_snprintf(char *buf, int n, const char *fmt, ...);
int qb_vsnprintf(char *buf, int n, const char *fmt, va_list ap);
char *qb_strdup(const char *s);
char *qb_strndup(const char *s, int n);
int qb_isalpha(int c);
int qb_isdigit(int c);
int qb_isalnum(int c);
int qb_isspace(int c);

/* errors */
enum {
    E_NEXTWOFOR = 1, E_SYNTAX = 2, E_RETWOGOSUB = 3, E_OUTOFDATA = 4, E_ILLFUNC = 5, E_OVERFLOW = 6,
    E_OUTOFMEM = 7, E_LABEL = 8, E_SUBSCRIPT = 9, E_DUPDEF = 10, E_DIVZERO = 11, E_ILLDIRECT = 12,
    E_TYPEMISMATCH = 13, E_STRSPACE = 14, E_STRCOMPLEX = 16, E_CANTCONT = 17, E_FNUNDEF = 18,
    E_NORESUME = 19, E_RESUMEWOERR = 20, E_DEVTIMEOUT = 24, E_DEVFAULT = 25, E_FORWONEXT = 26,
    E_PAPER = 27, E_WHILEWOWEND = 29, E_WENDWOWHILE = 30, E_DUPLABEL = 33, E_SUBUNDEF = 35,
    E_ARGCOUNT = 37, E_ARRUNDEF = 38, E_VARREQ = 40, E_FIELDOVF = 50, E_INTERNAL = 51,
    E_BADFILE = 52, E_FILENOTFOUND = 53, E_BADMODE = 54, E_ALREADYOPEN = 55, E_FIELDACTIVE = 56,
    E_IOERR = 57, E_FILEEXISTS = 58, E_BADRECLEN = 59, E_DISKFULL = 61, E_PASTEOF = 62,
    E_BADRECNUM = 63, E_BADNAME = 64, E_TOOMANY = 67, E_DEVUNAVAIL = 68, E_PERMISSION = 70,
    E_DISKNOTREADY = 71, E_ADVANCED = 73, E_RENAMEDISKS = 74, E_PATHACCESS = 75, E_PATHNOTFOUND = 76,
    E_BREAK = 1000
};

/* IDE (ide.c) */
typedef struct Ide Ide;

/* image trailer for compiled executables */
#define QB_EXE_MAGIC "INF95QB1"

#endif
