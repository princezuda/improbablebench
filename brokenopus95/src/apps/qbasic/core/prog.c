/* Compiled program container and its serialized form (the bytecode image
 * appended to QBRUN.EXE by "Make EXE"). All fields are 32-bit words or
 * doubles, so the image is a flat sequence of counted arrays. */
#include "qb.h"

Prog *prog_new(void)
{
    Prog *p = qb_alloc(sizeof(Prog));
    prog_str(p, "", 0);
    return p;
}

void prog_free(Prog *p)
{
    if (!p)
        return;
    qb_free(p->code);
    qb_free(p->nums);
    qb_free(p->pool);
    qb_free(p->strs);
    qb_free(p->procs);
    qb_free(p->params);
    qb_free(p->cleans);
    qb_free(p->udts);
    qb_free(p->fields);
    qb_free(p->data);
    qb_free(p->stmts);
    qb_free(p->gcleans);
    qb_free(p);
}

int prog_str(Prog *p, const char *s, int len)
{
    /* reuse an identical recent string */
    for (int i = p->nstrs - 1; i >= 0 && i >= p->nstrs - 32; i--) {
        if (p->strs[2 * i + 1] == len && !memcmp(p->pool + p->strs[2 * i], s, len))
            return i;
    }
    while (p->npool + len + 1 > p->cappool) {
        int nc = p->cappool ? p->cappool * 2 : 1024;
        p->pool = qb_realloc(p->pool, nc);
        p->cappool = nc;
    }
    int off = p->npool;
    memcpy(p->pool + off, s, len);
    p->pool[off + len] = 0;
    p->npool += len + 1;
    /* strs holds (offset, length) pairs; nstrs counts pairs, capstrs ints */
    if (2 * p->nstrs + 2 > p->capstrs) {
        int nc = p->capstrs ? p->capstrs * 2 : 256;
        p->strs = qb_realloc(p->strs, nc * sizeof(int32_t));
        p->capstrs = nc;
    }
    p->strs[2 * p->nstrs] = off;
    p->strs[2 * p->nstrs + 1] = len;
    p->nstrs++;
    return p->nstrs - 1;
}

/* ------------------------------------------------------------ serialize */
typedef struct { uint8_t *b; int n, cap; } Buf;

static void put(Buf *b, const void *d, int n)
{
    while (b->n + n > b->cap) {
        int nc = b->cap ? b->cap * 2 : 4096;
        b->b = qb_realloc(b->b, nc);
        b->cap = nc;
    }
    memcpy(b->b + b->n, d, n);
    b->n += n;
}

static void put32(Buf *b, int32_t v) { put(b, &v, 4); }

static void put_arr(Buf *b, const void *d, int count, int esz)
{
    put32(b, count);
    if (count)
        put(b, d, count * esz);
}

#define IMG_MAGIC 0x31425149    /* "IQB1" */

int prog_save(Prog *p, uint8_t **out, int *len)
{
    Buf b = { 0, 0, 0 };
    put32(&b, IMG_MAGIC);
    put32(&b, 1);
    put32(&b, p->gsize);
    put32(&b, p->entry);
    put_arr(&b, p->code, p->ncode, 4);
    put_arr(&b, p->nums, p->nnums, 8);
    put_arr(&b, p->pool, p->npool, 1);
    put_arr(&b, p->strs, p->nstrs * 2, 4);
    put_arr(&b, p->procs, p->nprocs, sizeof(QProc));
    put_arr(&b, p->params, p->nparams, sizeof(QParam));
    put_arr(&b, p->cleans, p->ncleans, sizeof(QClean));
    put_arr(&b, p->udts, p->nudts, sizeof(QUdt));
    put_arr(&b, p->fields, p->nfields, sizeof(QField));
    put_arr(&b, p->data, p->ndata, sizeof(QData));
    put_arr(&b, p->stmts, p->nstmts, sizeof(QStmt));
    put_arr(&b, p->gcleans, p->ngcleans, sizeof(QClean));
    put32(&b, IMG_MAGIC);
    *out = b.b;
    *len = b.n;
    return 1;
}

typedef struct { const uint8_t *b; int n, pos, bad; } Rd;

static int32_t get32(Rd *r)
{
    if (r->pos + 4 > r->n) {
        r->bad = 1;
        return 0;
    }
    int32_t v;
    memcpy(&v, r->b + r->pos, 4);
    r->pos += 4;
    return v;
}

static void *get_arr(Rd *r, int *count, int esz)
{
    int n = get32(r);
    if (r->bad || n < 0 || (long long)n * esz > r->n - r->pos) {
        r->bad = 1;
        *count = 0;
        return 0;
    }
    *count = n;
    void *d = qb_alloc((size_t)n * esz + 8);
    if (n)
        memcpy(d, r->b + r->pos, (size_t)n * esz);
    r->pos += n * esz;
    return d;
}

Prog *prog_load(const uint8_t *buf, int len)
{
    Rd r = { buf, len, 0, 0 };
    if (get32(&r) != IMG_MAGIC || get32(&r) != 1)
        return 0;
    Prog *p = qb_alloc(sizeof(Prog));
    p->gsize = get32(&r);
    p->entry = get32(&r);
    p->code = get_arr(&r, &p->ncode, 4);
    p->capcode = p->ncode;
    p->nums = get_arr(&r, &p->nnums, 8);
    p->capnums = p->nnums;
    p->pool = get_arr(&r, &p->npool, 1);
    p->cappool = p->npool;
    int ns;
    p->strs = get_arr(&r, &ns, 4);
    p->nstrs = ns / 2;
    p->capstrs = ns;
    p->procs = get_arr(&r, &p->nprocs, sizeof(QProc));
    p->capprocs = p->nprocs;
    p->params = get_arr(&r, &p->nparams, sizeof(QParam));
    p->capparams = p->nparams;
    p->cleans = get_arr(&r, &p->ncleans, sizeof(QClean));
    p->capcleans = p->ncleans;
    p->udts = get_arr(&r, &p->nudts, sizeof(QUdt));
    p->capudts = p->nudts;
    p->fields = get_arr(&r, &p->nfields, sizeof(QField));
    p->capfields = p->nfields;
    p->data = get_arr(&r, &p->ndata, sizeof(QData));
    p->capdata = p->ndata;
    p->stmts = get_arr(&r, &p->nstmts, sizeof(QStmt));
    p->capstmts = p->nstmts;
    p->gcleans = get_arr(&r, &p->ngcleans, sizeof(QClean));
    p->capgcleans = p->ngcleans;
    if (r.bad || get32(&r) != IMG_MAGIC) {
        prog_free(p);
        return 0;
    }
    return p;
}
