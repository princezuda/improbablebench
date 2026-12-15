/* C++ runtime support for Visual C++ compiled programs: exception handling
 * (_CxxThrowException, __CxxFrameHandler with the function's unwind and try
 * block maps, catch object construction, rethrow, nested catches, structured
 * exception translation), RTTI (typeid, dynamic_cast) and the classes the
 * runtime itself exports (type_info, exception, bad_cast, bad_typeid,
 * __non_rtti_object), plus terminate/unexpected. */
#include "crt.h"

#define CXX_EXCEPTION 0xE06D7363u
#define EH_MAGIC1 0x19930520u
#define EH_MAGIC3 0x19930522u

typedef struct { int mdisp, pdisp, vdisp; } PMD;
typedef struct TypeDescriptor {
    const void *vftable;
    void *spare;
    char name[1];
} TypeDescriptor;
typedef struct {
    u32 properties;
    TypeDescriptor *type;
    PMD disp;
    int size;
    void *copy;
} CatchableType;
typedef struct {
    int n;
    CatchableType *types[1];
} CatchableTypeArray;
typedef struct {
    u32 attributes;
    void *unwind;
    void *forward;
    CatchableTypeArray *cta;
} ThrowInfo;
typedef struct {
    int to_state;
    void *action;
} UnwindMapEntry;
typedef struct {
    u32 adjectives;
    TypeDescriptor *type;
    int disp;
    void *handler;
} HandlerType;
typedef struct {
    int try_low, try_high, catch_high, ncatches;
    HandlerType *handlers;
} TryBlock;
typedef struct {
    u32 magic;
    int max_state;
    UnwindMapEntry *unwind_map;
    u32 ntry;
    TryBlock *tryblocks;
    u32 nip;
    void *ipmap;
    void *estypes;
    int flags;
} FuncInfo;

/* registration node of a C++ frame, at ebp-0x0C; the saved esp is just below */
typedef struct EHReg {
    struct EHReg *prev;
    void *handler;
    int state;
} EHReg;
#define FRAME_EBP(r) ((u32)(r) + 12)
#define FRAME_ESP(r) (((u32 *)(r))[-1])

typedef struct SEHReg {
    struct SEHReg *prev;
    void *handler;
} SEHReg;

/* asm helpers (asm.S) */
u32 crt_call_funclet(void *fn, u32 ebp);
void crt_jump_to_continuation(void *addr, EHReg *reg) NORETURN;

typedef void(THISCALL *dtor_fn)(void *);
typedef void(THISCALL *copy_fn)(void *, void *);
typedef void(THISCALL *copyvb_fn)(void *, void *, int);

/* an active catch block: also an SEH registration guarding the funclet */
struct cxx_catch {
    SEHReg seh;
    EHReg *parent;
    const FuncInfo *fi;
    int depth;
    void *obj;
    const ThrowInfo *ti;
    u32 saved_esp;
    int rethrown;
    int done;
    struct cxx_catch *outer;
};

static int frame_handler(EXCEPTION_RECORD *rec, EHReg *reg, CONTEXT *ctx, void *dc, const FuncInfo *fi, int depth,
                         SEHReg *marker);

static int is_cxx(const EXCEPTION_RECORD *rec)
{
    return rec->ExceptionCode == CXX_EXCEPTION && rec->NumberParameters >= 3 &&
           rec->ExceptionInformation[0] >= EH_MAGIC1 && rec->ExceptionInformation[0] <= EH_MAGIC3;
}

void terminate_impl(void);

/* ------------------------------------------------------------------ unwinding */
static void unwind_to_state(EHReg *reg, const FuncInfo *fi, int target)
{
    int cur = reg->state;
    int guard = 0;
    while (cur != target && guard++ < 100000) {
        if (cur < 0 || cur >= fi->max_state)
            break;
        const UnwindMapEntry *e = &fi->unwind_map[cur];
        int next = e->to_state;
        reg->state = next;
        if (e->action)
            crt_call_funclet(e->action, FRAME_EBP(reg));
        cur = next;
    }
    reg->state = cur;
}

static void *adjust_ptr(void *p, const PMD *pmd)
{
    char *r = (char *)p + pmd->mdisp;
    if (pmd->pdisp >= 0) {
        char *vbtable = *(char **)((char *)p + pmd->pdisp);
        r += *(int *)(vbtable + pmd->vdisp) + pmd->pdisp;
    }
    return r;
}

static void destroy_object(void *obj, const ThrowInfo *ti)
{
    if (obj && ti && ti->unwind)
        ((dtor_fn)ti->unwind)(obj);
}

/* destroy the object of a finished catch unless an enclosing catch still uses it */
static void release_catch(struct cxx_catch *g)
{
    for (struct cxx_catch *c = crt_td()->catch_top; c; c = c->outer)
        if (c != g && c->obj == g->obj)
            return;
    destroy_object(g->obj, g->ti);
}

static int CDECL catch_guard_handler(EXCEPTION_RECORD *rec, SEHReg *sreg, CONTEXT *ctx, void *dc)
{
    struct cxx_catch *g = (struct cxx_catch *)sreg;
    if (rec->ExceptionFlags & EXCEPTION_UNWIND) {
        if (!g->done) {
            g->done = 1;
            struct crt_thread *t = crt_td();
            if (t->catch_top == g)
                t->catch_top = g->outer;
            FRAME_ESP(g->parent) = g->saved_esp;
            if (!g->rethrown)
                release_catch(g);
        }
        return ExceptionContinueSearch;
    }
    if (is_cxx(rec) && (void *)rec->ExceptionInformation[1] == g->obj)
        g->rethrown = 1;
    /* a try block inside the catch block belongs to the same function */
    return frame_handler(rec, g->parent, ctx, dc, g->fi, g->depth, sreg);
}

static u32 call_catch_block(EXCEPTION_RECORD *rec, EHReg *reg, const FuncInfo *fi, void *handler, int depth)
{
    struct crt_thread *t = crt_td();
    struct cxx_catch g;
    g.seh.handler = (void *)catch_guard_handler;
    g.parent = reg;
    g.fi = fi;
    g.depth = depth + 1;
    g.obj = is_cxx(rec) ? (void *)rec->ExceptionInformation[1] : NULL;
    g.ti = is_cxx(rec) ? (const ThrowInfo *)rec->ExceptionInformation[2] : NULL;
    g.saved_esp = FRAME_ESP(reg);
    g.rethrown = 0;
    g.done = 0;
    g.outer = t->catch_top;
    t->catch_top = &g;
    __asm__ volatile("movl %%fs:0, %0" : "=r"(g.seh.prev));
    __asm__ volatile("movl %0, %%fs:0" ::"r"(&g.seh) : "memory");
    u32 cont = crt_call_funclet(handler, FRAME_EBP(reg));
    __asm__ volatile("movl %0, %%fs:0" ::"r"(g.seh.prev) : "memory");
    g.done = 1;
    FRAME_ESP(reg) = g.saved_esp;
    t->catch_top = g.outer;
    release_catch(&g);
    return cont;
}

static void build_catch_object(EXCEPTION_RECORD *rec, EHReg *reg, const HandlerType *h, const CatchableType *ct)
{
    void *obj = (void *)rec->ExceptionInformation[1];
    char *dest = (char *)FRAME_EBP(reg) + h->disp;
    if (h->adjectives & 8) {
        *(void **)dest = adjust_ptr(obj, &ct->disp);
    } else if (ct->properties & 1) {
        memcpy(dest, obj, ct->size);
        if (ct->size == 4 && *(void **)dest)
            *(void **)dest = adjust_ptr(*(void **)dest, &ct->disp);
    } else {
        void *src = adjust_ptr(obj, &ct->disp);
        if (ct->copy) {
            if (ct->properties & 4)
                ((copyvb_fn)ct->copy)(dest, src, 1);
            else
                ((copy_fn)ct->copy)(dest, src);
        } else
            memcpy(dest, src, ct->size);
    }
}

static void catch_it(EXCEPTION_RECORD *rec, EHReg *reg, const FuncInfo *fi, const HandlerType *h,
                     const CatchableType *ct, const TryBlock *tb, int depth, SEHReg *marker)
{
    /* unwind every frame above the catching one (or above the catch guard) */
    RtlUnwind(marker ? (void *)marker : (void *)reg, NULL, rec, NULL);
    rec->ExceptionFlags &= ~EXCEPTION_UNWIND;
    if (ct && h->type && h->type->name[0] && h->disp)
        build_catch_object(rec, reg, h, ct);
    unwind_to_state(reg, fi, tb->try_low);
    reg->state = tb->try_high + 1;
    u32 cont = call_catch_block(rec, reg, fi, h->handler, depth);
    if (cont)
        crt_jump_to_continuation((void *)cont, reg);
}

static int type_match(const HandlerType *h, const CatchableType *ct, const ThrowInfo *ti)
{
    if (!h->type || !h->type->name[0])
        return 1;
    if (h->type != ct->type && strcmp(h->type->name, ct->type->name))
        return 0;
    if ((ct->properties & 2) && !(h->adjectives & 8))
        return 0;
    if ((ti->attributes & 1) && !(h->adjectives & 1))
        return 0;
    if ((ti->attributes & 2) && !(h->adjectives & 2))
        return 0;
    return 1;
}

static int frame_handler(EXCEPTION_RECORD *rec, EHReg *reg, CONTEXT *ctx, void *dc, const FuncInfo *fi, int depth,
                         SEHReg *marker)
{
    if (fi->magic < EH_MAGIC1 || fi->magic > EH_MAGIC3)
        return ExceptionContinueSearch;
    if (rec->ExceptionFlags & EXCEPTION_UNWIND) {
        if (fi->max_state && depth == 0)
            unwind_to_state(reg, fi, -1);
        return ExceptionContinueSearch;
    }
    if (!fi->ntry)
        return ExceptionContinueSearch;
    int cur = reg->state;
    if (cur < -1 || cur >= fi->max_state)
        return ExceptionContinueSearch;
    if (is_cxx(rec)) {
        const ThrowInfo *ti = (const ThrowInfo *)rec->ExceptionInformation[2];
        if (!ti) {
            /* rethrow of the exception being handled */
            struct cxx_catch *c = crt_td()->catch_top;
            if (!c || !c->ti)
                terminate_impl();
            rec->ExceptionInformation[1] = (ULONG_PTR)c->obj;
            rec->ExceptionInformation[2] = (ULONG_PTR)c->ti;
            ti = c->ti;
        }
        for (u32 i = 0; i < fi->ntry; i++) {
            const TryBlock *tb = &fi->tryblocks[i];
            if (cur < tb->try_low || cur > tb->try_high)
                continue;
            for (int k = 0; k < tb->ncatches; k++) {
                const HandlerType *h = &tb->handlers[k];
                for (int j = 0; ti->cta && j < ti->cta->n; j++) {
                    const CatchableType *ct = ti->cta->types[j];
                    if (type_match(h, ct, ti)) {
                        catch_it(rec, reg, fi, h, ct, tb, depth, marker);
                        return ExceptionContinueSearch;
                    }
                }
            }
        }
        return ExceptionContinueSearch;
    }
    /* a structured exception: offer it to the translator, then to catch(...) */
    struct crt_thread *t = crt_td();
    if (t->se_translator && depth == 0) {
        EXCEPTION_POINTERS ep = { rec, ctx };
        void (*tr)(unsigned, EXCEPTION_POINTERS *) = t->se_translator;
        tr(rec->ExceptionCode, &ep);
    }
    for (u32 i = 0; i < fi->ntry; i++) {
        const TryBlock *tb = &fi->tryblocks[i];
        if (cur < tb->try_low || cur > tb->try_high)
            continue;
        for (int k = 0; k < tb->ncatches; k++) {
            const HandlerType *h = &tb->handlers[k];
            if (!h->type || !h->type->name[0]) {
                catch_it(rec, reg, fi, h, NULL, tb, depth, marker);
                return ExceptionContinueSearch;
            }
        }
    }
    return ExceptionContinueSearch;
}

/* called from the asm entry __CxxFrameHandler with the FuncInfo that was in EAX */
int crt_cxx_frame_handler(EXCEPTION_RECORD *rec, EHReg *reg, CONTEXT *ctx, void *dc, const FuncInfo *fi)
{
    return frame_handler(rec, reg, ctx, dc, fi, 0, NULL);
}

void STDCALL _CxxThrowException(void *obj, const ThrowInfo *ti)
{
    ULONG_PTR args[3] = { EH_MAGIC1, (ULONG_PTR)obj, (ULONG_PTR)ti };
    if (!ti) {
        struct cxx_catch *c = crt_td()->catch_top;
        if (!c || !c->ti)
            terminate_impl();
        args[1] = (ULONG_PTR)c->obj;
        args[2] = (ULONG_PTR)c->ti;
    }
    RaiseException(CXX_EXCEPTION, EXCEPTION_NONCONTINUABLE, 3, args);
}

/* longjmp out of a C++ frame: run the destructors down to the saved state */
typedef struct {
    u32 ebp, ebx, edi, esi, esp, eip, registration, trylevel, cookie, unwindfunc, unwinddata[6];
} jmpbuf_t;

void STDCALL __CxxLongjmpUnwind(jmpbuf_t *jb)
{
    EHReg *reg = (EHReg *)jb->registration;
    const FuncInfo *fi = (const FuncInfo *)jb->unwinddata[0];
    if (reg && reg != (EHReg *)-1 && fi)
        unwind_to_state(reg, fi, (int)jb->trylevel);
}

/* exception filter used by the startup code of C++ DLLs */
int __CppXcptFilter(unsigned long code, EXCEPTION_POINTERS *ep)
{
    extern int _XcptFilter(unsigned long, EXCEPTION_POINTERS *);
    if (code == CXX_EXCEPTION)
        return _XcptFilter(code, ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

int __uncaught_exception(void) { return 0; }

/* ------------------------------------------------------------------ terminate / unexpected */
typedef void(CDECL *vfn)(void);

void terminate_impl(void)
{
    struct crt_thread *t = crt_td();
    vfn f = t->terminate;
    if (f && !t->in_terminate) {
        t->in_terminate = 1;
        f();
    }
    abort();
}

void cxx_terminate(void) ASMNAME("?terminate@@YAXXZ");
void cxx_terminate(void) { terminate_impl(); }

void cxx_unexpected(void) ASMNAME("?unexpected@@YAXXZ");
void cxx_unexpected(void)
{
    vfn f = crt_td()->unexpected;
    if (f)
        f();
    terminate_impl();
}

vfn cxx_set_terminate(vfn f) ASMNAME("?set_terminate@@YAP6AXXZP6AXXZ@Z");
vfn cxx_set_terminate(vfn f)
{
    struct crt_thread *t = crt_td();
    vfn old = t->terminate;
    t->terminate = f;
    return old;
}

vfn cxx_set_unexpected(vfn f) ASMNAME("?set_unexpected@@YAP6AXXZP6AXXZ@Z");
vfn cxx_set_unexpected(vfn f)
{
    struct crt_thread *t = crt_td();
    vfn old = t->unexpected;
    t->unexpected = f;
    return old;
}

typedef void(CDECL *setrans)(unsigned, EXCEPTION_POINTERS *);
setrans cxx_set_se_translator(setrans f) ASMNAME("?_set_se_translator@@YAP6AXIPAU_EXCEPTION_POINTERS@@@ZP6AXI0@Z@Z");
setrans cxx_set_se_translator(setrans f)
{
    struct crt_thread *t = crt_td();
    setrans old = t->se_translator;
    t->se_translator = f;
    return old;
}

void _purecall(void) { crt_rt_error(25, NULL); }

/* ------------------------------------------------------------------ RTTI data structures */
typedef struct {
    TypeDescriptor *type;
    u32 ncontained;
    PMD where;
    u32 attributes;
} BaseClassDescriptor;
typedef struct {
    u32 signature, attributes, nbases;
    BaseClassDescriptor **bases;
} ClassHierarchyDescriptor;
typedef struct {
    u32 signature, offset, cdoffset;
    TypeDescriptor *type;
    ClassHierarchyDescriptor *hier;
} CompleteObjectLocator;

extern const void *crt_typeinfo_vtable ASMNAME("??_7type_info@@6B@");

/* type descriptors for the classes this runtime throws */
#define TD(var, str)                                                                                                  \
    struct {                                                                                                         \
        const void *vft;                                                                                             \
        void *spare;                                                                                                 \
        char name[sizeof str];                                                                                       \
    } var = { &crt_typeinfo_vtable, NULL, str }

TD(td_exception, ".?AVexception@@");
TD(td_bad_cast, ".?AVbad_cast@@");
TD(td_bad_typeid, ".?AVbad_typeid@@");
TD(td_non_rtti, ".?AV__non_rtti_object@@");
TD(td_type_info, ".?AVtype_info@@");

static BaseClassDescriptor bcd_exception = { (TypeDescriptor *)&td_exception, 0, { 0, -1, 0 }, 0 };
static BaseClassDescriptor bcd_bad_cast = { (TypeDescriptor *)&td_bad_cast, 1, { 0, -1, 0 }, 0 };
static BaseClassDescriptor bcd_bad_typeid = { (TypeDescriptor *)&td_bad_typeid, 1, { 0, -1, 0 }, 0 };
static BaseClassDescriptor bcd_non_rtti = { (TypeDescriptor *)&td_non_rtti, 2, { 0, -1, 0 }, 0 };
static BaseClassDescriptor bcd_type_info = { (TypeDescriptor *)&td_type_info, 0, { 0, -1, 0 }, 0 };

static BaseClassDescriptor *bases_exception[] = { &bcd_exception };
static BaseClassDescriptor *bases_bad_cast[] = { &bcd_bad_cast, &bcd_exception };
static BaseClassDescriptor *bases_bad_typeid[] = { &bcd_bad_typeid, &bcd_exception };
static BaseClassDescriptor *bases_non_rtti[] = { &bcd_non_rtti, &bcd_bad_typeid, &bcd_exception };
static BaseClassDescriptor *bases_type_info[] = { &bcd_type_info };

static ClassHierarchyDescriptor chd_exception = { 0, 0, 1, bases_exception };
static ClassHierarchyDescriptor chd_bad_cast = { 0, 0, 2, bases_bad_cast };
static ClassHierarchyDescriptor chd_bad_typeid = { 0, 0, 2, bases_bad_typeid };
static ClassHierarchyDescriptor chd_non_rtti = { 0, 0, 3, bases_non_rtti };
static ClassHierarchyDescriptor chd_type_info = { 0, 0, 1, bases_type_info };

CompleteObjectLocator crt_col_exception = { 0, 0, 0, (TypeDescriptor *)&td_exception, &chd_exception };
CompleteObjectLocator crt_col_bad_cast = { 0, 0, 0, (TypeDescriptor *)&td_bad_cast, &chd_bad_cast };
CompleteObjectLocator crt_col_bad_typeid = { 0, 0, 0, (TypeDescriptor *)&td_bad_typeid, &chd_bad_typeid };
CompleteObjectLocator crt_col_non_rtti = { 0, 0, 0, (TypeDescriptor *)&td_non_rtti, &chd_non_rtti };
CompleteObjectLocator crt_col_type_info = { 0, 0, 0, (TypeDescriptor *)&td_type_info, &chd_type_info };

/* ------------------------------------------------------------------ exception classes */
typedef struct {
    const void *vfptr;
    const char *what;
    int dofree;
} cxx_exception;

extern const void *vt_exception ASMNAME("??_7exception@@6B@");
extern const void *vt_bad_cast ASMNAME("??_7bad_cast@@6B@");
extern const void *vt_bad_typeid ASMNAME("??_7bad_typeid@@6B@");
extern const void *vt_non_rtti ASMNAME("??_7__non_rtti_object@@6B@");

static void exc_init(cxx_exception *e, const char *what, int copy)
{
    e->dofree = 0;
    e->what = NULL;
    if (what && copy) {
        char *s = malloc(strlen(what) + 1);
        if (s) {
            strcpy(s, what);
            e->what = s;
            e->dofree = 1;
        }
    } else
        e->what = what;
}

static void exc_copy(cxx_exception *d, const cxx_exception *s)
{
    if (d == s)
        return;
    if (s->dofree)
        exc_init(d, s->what, 1);
    else {
        d->what = s->what;
        d->dofree = 0;
    }
}

static void exc_free(cxx_exception *e)
{
    if (e->dofree && e->what)
        free((void *)e->what);
    e->what = NULL;
    e->dofree = 0;
}

/* exception */
cxx_exception *THISCALL exc_ctor_def(cxx_exception *t) ASMNAME("??0exception@@QAE@XZ");
cxx_exception *THISCALL exc_ctor_def(cxx_exception *t)
{
    t->vfptr = &vt_exception;
    t->what = NULL;
    t->dofree = 0;
    return t;
}

cxx_exception *THISCALL exc_ctor_str(cxx_exception *t, const char *const *w) ASMNAME("??0exception@@QAE@ABQBD@Z");
cxx_exception *THISCALL exc_ctor_str(cxx_exception *t, const char *const *w)
{
    t->vfptr = &vt_exception;
    exc_init(t, w ? *w : NULL, 1);
    return t;
}

cxx_exception *THISCALL exc_ctor_copy(cxx_exception *t, const cxx_exception *s) ASMNAME("??0exception@@QAE@ABV0@@Z");
cxx_exception *THISCALL exc_ctor_copy(cxx_exception *t, const cxx_exception *s)
{
    t->vfptr = &vt_exception;
    t->dofree = 0;
    exc_copy(t, s);
    return t;
}

void THISCALL exc_dtor(cxx_exception *t) ASMNAME("??1exception@@UAE@XZ");
void THISCALL exc_dtor(cxx_exception *t)
{
    t->vfptr = &vt_exception;
    exc_free(t);
}

cxx_exception *THISCALL exc_assign(cxx_exception *t, const cxx_exception *s) ASMNAME("??4exception@@QAEAAV0@ABV0@@Z");
cxx_exception *THISCALL exc_assign(cxx_exception *t, const cxx_exception *s)
{
    if (t != s) {
        exc_free(t);
        exc_copy(t, s);
    }
    return t;
}

const char *THISCALL exc_what(const cxx_exception *t) ASMNAME("?what@exception@@UBEPBDXZ");
const char *THISCALL exc_what(const cxx_exception *t) { return t->what ? t->what : "Unknown exception"; }

/* scalar/vector deleting destructors shared by every class here */
static void *deleting_dtor(cxx_exception *t, unsigned flags, size_t size)
{
    if (flags & 2) {
        int n = ((int *)t)[-1];
        for (int i = n - 1; i >= 0; i--)
            exc_free((cxx_exception *)((char *)t + i * size));
        if (flags & 1)
            free((int *)t - 1);
        return (int *)t - 1;
    }
    exc_free(t);
    if (flags & 1)
        free(t);
    return t;
}

void *THISCALL exc_vdel(cxx_exception *t, unsigned f) ASMNAME("??_Eexception@@UAEPAXI@Z");
void *THISCALL exc_vdel(cxx_exception *t, unsigned f) { return deleting_dtor(t, f, sizeof *t); }
void *THISCALL exc_sdel(cxx_exception *t, unsigned f) ASMNAME("??_Gexception@@UAEPAXI@Z");
void *THISCALL exc_sdel(cxx_exception *t, unsigned f) { return deleting_dtor(t, f & 1, sizeof *t); }

/* the derived classes differ only in their vftable and default message */
#define DERIVED(cls, vt, defmsg)                                                                                      \
    cxx_exception *THISCALL cls##_ctor_str(cxx_exception *t, const char *const *w)                                   \
        ASMNAME("??0" #cls "@@QAE@ABQBD@Z");                                                                         \
    cxx_exception *THISCALL cls##_ctor_str(cxx_exception *t, const char *const *w)                                   \
    {                                                                                                                \
        exc_init(t, w ? *w : defmsg, 1);                                                                             \
        t->vfptr = &vt;                                                                                              \
        return t;                                                                                                    \
    }                                                                                                                \
    cxx_exception *THISCALL cls##_ctor_pstr(cxx_exception *t, const char *w) ASMNAME("??0" #cls "@@QAE@PBD@Z");      \
    cxx_exception *THISCALL cls##_ctor_pstr(cxx_exception *t, const char *w)                                         \
    {                                                                                                                \
        exc_init(t, w ? w : defmsg, 1);                                                                              \
        t->vfptr = &vt;                                                                                              \
        return t;                                                                                                    \
    }                                                                                                                \
    cxx_exception *THISCALL cls##_ctor_ppstr(cxx_exception *t, const char *const *w)                                 \
        ASMNAME("??0" #cls "@@AAE@PBQBD@Z");                                                                         \
    cxx_exception *THISCALL cls##_ctor_ppstr(cxx_exception *t, const char *const *w)                                 \
    {                                                                                                                \
        exc_init(t, w ? *w : defmsg, 0);                                                                             \
        t->vfptr = &vt;                                                                                              \
        return t;                                                                                                    \
    }                                                                                                                \
    cxx_exception *THISCALL cls##_ctor_copy(cxx_exception *t, const cxx_exception *s)                                \
        ASMNAME("??0" #cls "@@QAE@ABV0@@Z");                                                                         \
    cxx_exception *THISCALL cls##_ctor_copy(cxx_exception *t, const cxx_exception *s)                                \
    {                                                                                                                \
        t->dofree = 0;                                                                                               \
        exc_copy(t, s);                                                                                              \
        t->vfptr = &vt;                                                                                              \
        return t;                                                                                                    \
    }                                                                                                                \
    void THISCALL cls##_ctor_def(cxx_exception *t) ASMNAME("??_F" #cls "@@QAEXXZ");                                  \
    void THISCALL cls##_ctor_def(cxx_exception *t)                                                                   \
    {                                                                                                                \
        exc_init(t, defmsg, 0);                                                                                      \
        t->vfptr = &vt;                                                                                              \
    }                                                                                                                \
    void THISCALL cls##_dtor(cxx_exception *t) ASMNAME("??1" #cls "@@UAE@XZ");                                       \
    void THISCALL cls##_dtor(cxx_exception *t)                                                                       \
    {                                                                                                                \
        exc_free(t);                                                                                                 \
    }                                                                                                                \
    cxx_exception *THISCALL cls##_assign(cxx_exception *t, const cxx_exception *s)                                   \
        ASMNAME("??4" #cls "@@QAEAAV0@ABV0@@Z");                                                                     \
    cxx_exception *THISCALL cls##_assign(cxx_exception *t, const cxx_exception *s)                                   \
    {                                                                                                                \
        return exc_assign(t, s);                                                                                     \
    }                                                                                                                \
    void *THISCALL cls##_vdel(cxx_exception *t, unsigned f) ASMNAME("??_E" #cls "@@UAEPAXI@Z");                      \
    void *THISCALL cls##_vdel(cxx_exception *t, unsigned f) { return deleting_dtor(t, f, sizeof *t); }             \
    void *THISCALL cls##_sdel(cxx_exception *t, unsigned f) ASMNAME("??_G" #cls "@@UAEPAXI@Z");                      \
    void *THISCALL cls##_sdel(cxx_exception *t, unsigned f) { return deleting_dtor(t, f & 1, sizeof *t); }

DERIVED(bad_cast, vt_bad_cast, "bad cast")
DERIVED(bad_typeid, vt_bad_typeid, "bad typeid")
DERIVED(__non_rtti_object, vt_non_rtti, "non-RTTI object")

/* vftables: the complete object locator sits in the slot before each table */
__asm__(".section .rdata,\"dr\"\n"
        ".balign 4\n"
        ".long _crt_col_exception\n"
        ".globl \"_??_7exception@@6B@\"\n"
        "\"_??_7exception@@6B@\":\n"
        ".long \"_??_Eexception@@UAEPAXI@Z\"\n"
        ".long \"_?what@exception@@UBEPBDXZ\"\n"
        ".long _crt_col_bad_cast\n"
        ".globl \"_??_7bad_cast@@6B@\"\n"
        "\"_??_7bad_cast@@6B@\":\n"
        ".long \"_??_Ebad_cast@@UAEPAXI@Z\"\n"
        ".long \"_?what@exception@@UBEPBDXZ\"\n"
        ".long _crt_col_bad_typeid\n"
        ".globl \"_??_7bad_typeid@@6B@\"\n"
        "\"_??_7bad_typeid@@6B@\":\n"
        ".long \"_??_Ebad_typeid@@UAEPAXI@Z\"\n"
        ".long \"_?what@exception@@UBEPBDXZ\"\n"
        ".long _crt_col_non_rtti\n"
        ".globl \"_??_7__non_rtti_object@@6B@\"\n"
        "\"_??_7__non_rtti_object@@6B@\":\n"
        ".long \"_??_E__non_rtti_object@@UAEPAXI@Z\"\n"
        ".long \"_?what@exception@@UBEPBDXZ\"\n"
        ".long _crt_col_type_info\n"
        ".globl \"_??_7type_info@@6B@\"\n"
        "\"_??_7type_info@@6B@\":\n"
        ".long \"_??_Etype_info@@UAEPAXI@Z\"\n"
        ".text\n");

/* throw information for the classes above (copy constructors do the work) */
static CatchableType ct_exception = { 0, (TypeDescriptor *)&td_exception, { 0, -1, 0 }, sizeof(cxx_exception),
                                      (void *)exc_ctor_copy };
static CatchableType ct_bad_cast = { 0, (TypeDescriptor *)&td_bad_cast, { 0, -1, 0 }, sizeof(cxx_exception),
                                     (void *)bad_cast_ctor_copy };
static CatchableType ct_bad_typeid = { 0, (TypeDescriptor *)&td_bad_typeid, { 0, -1, 0 }, sizeof(cxx_exception),
                                       (void *)bad_typeid_ctor_copy };
static CatchableType ct_non_rtti = { 0, (TypeDescriptor *)&td_non_rtti, { 0, -1, 0 }, sizeof(cxx_exception),
                                     (void *)__non_rtti_object_ctor_copy };
static struct { int n; CatchableType *t[2]; } cta_bad_cast = { 2, { &ct_bad_cast, &ct_exception } };
static struct { int n; CatchableType *t[2]; } cta_bad_typeid = { 2, { &ct_bad_typeid, &ct_exception } };
static struct { int n; CatchableType *t[3]; } cta_non_rtti = { 3, { &ct_non_rtti, &ct_bad_typeid, &ct_exception } };
static ThrowInfo ti_bad_cast = { 0, (void *)bad_cast_dtor, NULL, (CatchableTypeArray *)&cta_bad_cast };
static ThrowInfo ti_bad_typeid = { 0, (void *)bad_typeid_dtor, NULL, (CatchableTypeArray *)&cta_bad_typeid };
static ThrowInfo ti_non_rtti = { 0, (void *)__non_rtti_object_dtor, NULL, (CatchableTypeArray *)&cta_non_rtti };

static void NORETURN throw_bad_cast(const char *msg)
{
    cxx_exception e;
    bad_cast_ctor_pstr(&e, msg);
    _CxxThrowException(&e, &ti_bad_cast);
    for (;;)
        ;
}

static void NORETURN throw_bad_typeid(const char *msg)
{
    cxx_exception e;
    bad_typeid_ctor_pstr(&e, msg);
    _CxxThrowException(&e, &ti_bad_typeid);
    for (;;)
        ;
}

static void NORETURN throw_non_rtti(const char *msg)
{
    cxx_exception e;
    __non_rtti_object_ctor_pstr(&e, msg);
    _CxxThrowException(&e, &ti_non_rtti);
    for (;;)
        ;
}

/* ------------------------------------------------------------------ type_info */
typedef struct {
    const void *vfptr;
    char *demangled;
    char name[1];
} type_info;

W32IMP BOOL WINAPI IsBadReadPtr(const void *, UINT);

/* readable spelling of a decorated type name (".H" -> "int",
 * ".?AVfoo@ns@@" -> "class ns::foo", ".PAD" -> "char *") */
static const char *dm_type(const char *p, char *out, int *len, int max);

static void dm_put(char *out, int *len, int max, const char *s)
{
    while (*s && *len < max - 1)
        out[(*len)++] = *s++;
    out[*len] = 0;
}

static const char *dm_scoped(const char *p, char *out, int *len, int max)
{
    /* names separated by '@', innermost first, terminated by "@@" */
    const char *parts[16];
    int plen[16], n = 0;
    while (*p && *p != '@' && n < 16) {
        parts[n] = p;
        while (*p && *p != '@')
            p++;
        plen[n] = p - parts[n];
        n++;
        if (*p == '@')
            p++;
    }
    if (*p == '@')
        p++;
    for (int i = n - 1; i >= 0; i--) {
        char tmp[128];
        int l = plen[i] < 127 ? plen[i] : 127;
        memcpy(tmp, parts[i], l);
        tmp[l] = 0;
        dm_put(out, len, max, tmp);
        if (i)
            dm_put(out, len, max, "::");
    }
    return p;
}

static const char *dm_type(const char *p, char *out, int *len, int max)
{
    static const char *const basic[] = {
        ['C'] = "signed char", ['D'] = "char", ['E'] = "unsigned char", ['F'] = "short", ['G'] = "unsigned short",
        ['H'] = "int", ['I'] = "unsigned int", ['J'] = "long", ['K'] = "unsigned long", ['M'] = "float",
        ['N'] = "double", ['O'] = "long double", ['X'] = "void",
    };
    char c = *p;
    if (c == '?' && p[1] == 'A') {
        p += 2;
        c = *p;
    }
    if (c >= 'C' && c <= 'X' && basic[(int)c]) {
        dm_put(out, len, max, basic[(int)c]);
        return p + 1;
    }
    if (c == '_') {
        const char *s = p[1] == 'J' ? "__int64" : p[1] == 'K' ? "unsigned __int64" : p[1] == 'N' ? "bool"
                        : p[1] == 'W' ? "wchar_t" : NULL;
        if (!s)
            return NULL;
        dm_put(out, len, max, s);
        return p + 2;
    }
    if (c == 'V' || c == 'U' || c == 'T' || c == 'W') {
        dm_put(out, len, max, c == 'V' ? "class " : c == 'U' ? "struct " : c == 'T' ? "union " : "enum ");
        p++;
        if (c == 'W' && *p >= '0' && *p <= '9')
            p++;
        return dm_scoped(p, out, len, max);
    }
    if (c == 'P' || c == 'Q' || c == 'A') {
        char q = p[1];
        const char *r = dm_type(p + 2, out, len, max);
        if (!r)
            return NULL;
        if (q == 'B' || q == 'D')
            dm_put(out, len, max, " const");
        if (q == 'C' || q == 'D')
            dm_put(out, len, max, " volatile");
        dm_put(out, len, max, c == 'A' ? " &" : " *");
        return r;
    }
    return NULL;
}

const char *THISCALL ti_name(type_info *t) ASMNAME("?name@type_info@@QBEPBDXZ");
const char *THISCALL ti_name(type_info *t)
{
    if (!t->demangled) {
        char buf[256];
        int len = 0;
        buf[0] = 0;
        const char *raw = t->name[0] == '.' ? t->name + 1 : t->name;
        const char *e = dm_type(raw, buf, &len, sizeof buf);
        const char *src = e ? buf : t->name;
        char *d = malloc(strlen(src) + 1);
        if (!d)
            return t->name;
        strcpy(d, src);
        EnterCriticalSection(&crt_lock_misc);
        if (!t->demangled)
            t->demangled = d;
        else
            free(d);
        LeaveCriticalSection(&crt_lock_misc);
    }
    return t->demangled;
}

const char *THISCALL ti_raw_name(type_info *t) ASMNAME("?raw_name@type_info@@QBEPBDXZ");
const char *THISCALL ti_raw_name(type_info *t) { return t->name; }

int THISCALL ti_eq(type_info *t, const type_info *o) ASMNAME("??8type_info@@QBEHABV0@@Z");
int THISCALL ti_eq(type_info *t, const type_info *o) { return t == o || !strcmp(t->name, o->name); }

int THISCALL ti_ne(type_info *t, const type_info *o) ASMNAME("??9type_info@@QBEHABV0@@Z");
int THISCALL ti_ne(type_info *t, const type_info *o) { return !ti_eq(t, o); }

int THISCALL ti_before(type_info *t, const type_info *o) ASMNAME("?before@type_info@@QBEHABV0@@Z");
int THISCALL ti_before(type_info *t, const type_info *o) { return strcmp(t->name, o->name) < 0; }

void THISCALL ti_dtor(type_info *t) ASMNAME("??1type_info@@UAE@XZ");
void THISCALL ti_dtor(type_info *t)
{
    if (t->demangled) {
        free(t->demangled);
        t->demangled = NULL;
    }
}

type_info *THISCALL ti_assign(type_info *t, const type_info *o) ASMNAME("??4type_info@@AAEAAV0@ABV0@@Z");
type_info *THISCALL ti_assign(type_info *t, const type_info *o) { return t; }

type_info *THISCALL ti_copy(type_info *t, const type_info *o) ASMNAME("??0type_info@@AAE@ABV0@@Z");
type_info *THISCALL ti_copy(type_info *t, const type_info *o)
{
    t->vfptr = &crt_typeinfo_vtable;
    t->demangled = NULL;
    return t;
}

void *THISCALL ti_vdel(type_info *t, unsigned f) ASMNAME("??_Etype_info@@UAEPAXI@Z");
void *THISCALL ti_vdel(type_info *t, unsigned f)
{
    ti_dtor(t);
    if (f & 1)
        free(t);
    return t;
}

void *THISCALL ti_sdel(type_info *t, unsigned f) ASMNAME("??_Gtype_info@@UAEPAXI@Z");
void *THISCALL ti_sdel(type_info *t, unsigned f) { return ti_vdel(t, f & 1); }

/* ------------------------------------------------------------------ typeid / dynamic_cast */
static CompleteObjectLocator *get_col(void *obj)
{
    if (IsBadReadPtr(obj, 4))
        return NULL;
    void **vft = *(void ***)obj;
    if (IsBadReadPtr(vft - 1, 4))
        return NULL;
    CompleteObjectLocator *col = (CompleteObjectLocator *)vft[-1];
    if (IsBadReadPtr(col, sizeof *col) || IsBadReadPtr(col->type, 8))
        return NULL;
    return col;
}

void *__RTtypeid(void *obj)
{
    if (!obj)
        throw_bad_typeid("Attempted a typeid of NULL pointer!");
    CompleteObjectLocator *col = get_col(obj);
    if (!col)
        throw_non_rtti("Access violation - no RTTI data!");
    return col->type;
}

static char *complete_object(void *obj, CompleteObjectLocator *col)
{
    char *p = (char *)obj - col->offset;
    if (col->cdoffset)
        p -= *(int *)((char *)obj - col->cdoffset);
    return p;
}

void *__RTCastToVoid(void *obj)
{
    if (!obj)
        return NULL;
    CompleteObjectLocator *col = get_col(obj);
    if (!col)
        throw_non_rtti("Access violation - no RTTI data!");
    return complete_object(obj, col);
}

static int td_equal(const TypeDescriptor *a, const TypeDescriptor *b)
{
    return a == b || !strcmp(a->name, b->name);
}

static int pmd_offset(char *complete, const PMD *pmd)
{
    int off = pmd->mdisp;
    if (pmd->pdisp >= 0) {
        off += pmd->pdisp;
        off += *(int *)(*(char **)(complete + pmd->pdisp) + pmd->vdisp);
    }
    return off;
}

#define BCD_NOTVISIBLE 0x01
#define BCD_AMBIGUOUS 0x02
#define CHD_MULTINH 0x01
#define CHD_VIRTINH 0x02

void *__RTDynamicCast(void *inptr, long vfdelta, void *srctype, void *targettype, int isref)
{
    if (!inptr)
        return NULL;
    CompleteObjectLocator *col = get_col(inptr);
    if (!col)
        throw_non_rtti("Access violation - no RTTI data!");
    char *complete = complete_object(inptr, col);
    char *src = (char *)inptr - vfdelta;
    int srcoff = src - complete;
    ClassHierarchyDescriptor *h = col->hier;
    BaseClassDescriptor **b = h->bases;
    const TypeDescriptor *tt = targettype, *st = srctype;
    void *result = NULL;
    if (!(h->attributes & CHD_MULTINH)) {
        /* single inheritance: the target is somewhere up the one chain */
        for (u32 i = 0; i < h->nbases; i++)
            if (td_equal(b[i]->type, tt)) {
                result = complete + pmd_offset(complete, &b[i]->where);
                break;
            }
    } else {
        /* locate the source subobject, then prefer a target that contains it
         * (downcast), else a visible unambiguous target (cross cast) */
        int srcidx = -1;
        for (u32 i = 0; i < h->nbases; i++)
            if (td_equal(b[i]->type, st) && pmd_offset(complete, &b[i]->where) == srcoff) {
                srcidx = i;
                break;
            }
        for (u32 i = 0; i < h->nbases && !result; i++) {
            if (!td_equal(b[i]->type, tt))
                continue;
            if (srcidx >= 0 && srcidx >= (int)i && srcidx <= (int)(i + b[i]->ncontained) &&
                !(b[i]->attributes & BCD_NOTVISIBLE))
                result = complete + pmd_offset(complete, &b[i]->where);
        }
        if (!result && (srcidx < 0 || !(b[srcidx]->attributes & BCD_NOTVISIBLE))) {
            int found = -1, count = 0;
            for (u32 i = 0; i < h->nbases; i++)
                if (td_equal(b[i]->type, tt) && !(b[i]->attributes & (BCD_NOTVISIBLE | BCD_AMBIGUOUS))) {
                    if (found < 0)
                        found = i;
                    count++;
                }
            if (found >= 0 && (count == 1 || !(h->attributes & CHD_VIRTINH) || 1))
                result = complete + pmd_offset(complete, &b[found]->where);
        }
    }
    if (!result && isref)
        throw_bad_cast("Bad dynamic_cast!");
    return result;
}
