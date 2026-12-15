/*
 * Per-process local descriptor tables for 16-bit protected-mode code.
 *
 * The Win16 host (WIN16HST.EXE) runs Win16 programs as ring-3 16-bit code in
 * its own process. Every segment of such a program is an LDT descriptor this
 * file creates on the host's behalf. The rules that keep that safe:
 *
 *   - user mode never writes a descriptor: it asks, and every request is
 *     rebuilt here from (base, limit, a few flag bits). Only ring-3,
 *     non-system code/data descriptors can come out, never call gates, TSS
 *     or LDT descriptors, and base + limit always stays below USER_END, so
 *     no segment can reach the shared arena or the kernel;
 *   - the table lives in kernel memory and is loaded on every switch to a
 *     thread of the owning process (ldt_switch), null LDT otherwise;
 *   - freeing or changing a descriptor that some thread still has in a
 *     segment register cannot fault the kernel: w16_check_return() re-checks
 *     every selector of a user frame, with interrupts off, right before the
 *     iret that would load it. A bad data selector becomes null (the program
 *     faults in user mode on its next use); a bad CS/SS/EIP becomes a user
 *     exception delivered to the host.
 */
#include "kernel.h"
#include "proc.h"
#include "fs.h"
#include "infsys.h"

struct w16_ldt {
    u64 *desc;                  /* LDT_MAX_ENTRIES descriptors, vmalloc'd (64 KB) */
    u32 used[LDT_MAX_ENTRIES / 32];
    u32 nused;
    u32 hint;
};

static struct w16_ldt *loaded;  /* LDT currently in LDTR (uniprocessor) */

#define A_P    0x80
#define A_DPL3 0x60
#define A_S    0x10
#define A_CODE 0x08
#define A_EXPD 0x04             /* data: expand down; code: conforming */
#define A_RW   0x02             /* data: writable; code: readable */
#define A_ACC  0x01

static inline u32 d_base(u64 d) { return (u32)((d >> 16) & 0xFFFFFF) | (u32)((d >> 56) & 0xFF) << 24; }
static inline u32 d_rawlimit(u64 d) { return (u32)(d & 0xFFFF) | (u32)((d >> 48) & 0xF) << 16; }
static inline u8 d_access(u64 d) { return (u8)(d >> 40); }
static inline u8 d_flags(u64 d) { return (u8)((d >> 52) & 0xF); }
static inline u32 d_limit(u64 d)
{
    u32 l = d_rawlimit(d);
    return (d_flags(d) & 0x8) ? (l << 12) | 0xFFF : l;
}

static u64 make_desc(u32 base, u32 limit20, u8 access, u8 flags)
{
    u64 d = 0;
    d |= limit20 & 0xFFFF;
    d |= (u64)(base & 0xFFFFFF) << 16;
    d |= (u64)access << 40;
    d |= (u64)((limit20 >> 16) & 0xF) << 48;
    d |= (u64)(flags & 0xF) << 52;
    d |= (u64)((base >> 24) & 0xFF) << 56;
    return d;
}

static inline bool is_used(struct w16_ldt *l, u32 i) { return l->used[i >> 5] & (1u << (i & 31)); }
static inline void set_used(struct w16_ldt *l, u32 i, bool on)
{
    if (on)
        l->used[i >> 5] |= 1u << (i & 31);
    else
        l->used[i >> 5] &= ~(1u << (i & 31));
}

static struct w16_ldt *ldt_get(struct process *p, bool create)
{
    if (p->ldt || !create)
        return p->ldt;
    struct w16_ldt *l = kzalloc(sizeof *l);
    if (!l)
        return NULL;
    l->desc = vmalloc(LDT_MAX_ENTRIES * 8);
    if (!l->desc) {
        kfree(l);
        return NULL;
    }
    memset(l->desc, 0, LDT_MAX_ENTRIES * 8);
    /* index 0 is never handed out: selector 0x0007 looks too much like null */
    set_used(l, 0, true);
    l->hint = 1;
    u32 f = irq_save();
    if (p->ldt) {
        /* another thread of the process won the race */
        irq_restore(f);
        vfree(l->desc);
        kfree(l);
        return p->ldt;
    }
    p->ldt = l;
    /* the caller is a thread of p: make the table live now */
    if (current->proc == p) {
        loaded = l;
        gdt_set_ldt((u32)l->desc, LDT_MAX_ENTRIES * 8 - 1);
    }
    irq_restore(f);
    klog(LOG_APP, "%s: LDT created for 16-bit code", p->name);
    return l;
}

/* scheduler hook, called with interrupts off from switch_to() */
void ldt_switch(struct thread *next)
{
    struct w16_ldt *l = next && next->proc ? next->proc->ldt : NULL;
    if (l == loaded)
        return;
    loaded = l;
    if (l)
        gdt_set_ldt((u32)l->desc, LDT_MAX_ENTRIES * 8 - 1);
    else
        gdt_set_ldt(0, 0);
}

void ldt_destroy(struct process *p)
{
    struct w16_ldt *l = p->ldt;
    if (!l)
        return;
    u32 f = irq_save();
    p->ldt = NULL;
    if (loaded == l) {
        loaded = NULL;
        gdt_set_ldt(0, 0);
    }
    irq_restore(f);
    vfree(l->desc);
    kfree(l);
}

/* ------------------------------------------------------------------ selector checks */
enum { K_DATA, K_CODE, K_STACK };

/* would loading `sel` into a segment register of kind k succeed at CPL 3?
 * (mirrors the CPU's checks for the descriptors this file can create, plus
 * the flat GDT selectors) */
static bool sel_loadable(struct w16_ldt *l, u32 sel, int k, u32 *limit_out)
{
    sel &= 0xFFFF;
    if (limit_out)
        *limit_out = 0xFFFFFFFF;
    if (!(sel & 4)) {
        if ((sel & ~3u) == 0)
            return k == K_DATA;
        switch (k) {
        case K_CODE: return sel == SEL_UCODE;
        case K_STACK: return sel == SEL_UDATA;
        default: return (sel | 3) == SEL_UCODE || (sel | 3) == SEL_UDATA || (sel | 3) == SEL_TEB;
        }
    }
    if (!l)
        return false;
    u32 i = sel >> 3;
    if (i >= LDT_MAX_ENTRIES || !is_used(l, i))
        return false;
    u64 d = l->desc[i];
    u8 a = d_access(d);
    if (!(a & A_P) || !(a & A_S) || ((a >> 5) & 3) != 3)
        return false;
    if (limit_out)
        *limit_out = d_limit(d);
    switch (k) {
    case K_CODE:
        return (a & A_CODE) && (sel & 3) == 3;
    case K_STACK:
        return !(a & A_CODE) && (a & A_RW) && (sel & 3) == 3;
    default:
        return !(a & A_CODE) || (a & A_RW);
    }
}

bool w16_frame_is_16(struct regs *r)
{
    return !regs_v86(r) && ((r->cs & 4) || (r->ss & 4));
}

u32 w16_linear(struct process *p, u32 sel, u32 off)
{
    if (!(sel & 4) || !p || !p->ldt)
        return off;
    u32 i = (sel & 0xFFFF) >> 3;
    if (i >= LDT_MAX_ENTRIES || !is_used(p->ldt, i))
        return off;
    u64 d = p->ldt->desc[i];
    return d_base(d) + ((d_flags(d) & 0x4) ? off : (off & 0xFFFF));
}

/* CONTEXT -> frame: accept LDT selectors that are valid for this process;
 * segs = gs, fs, es, ds, cs, ss. context_to_regs() already put the flat
 * selectors in r, which stay if the context's CS/SS are not acceptable. */
void w16_context_segs(const u32 *segs, struct regs *r)
{
    struct process *p = current->proc;
    struct w16_ldt *l = p ? p->ldt : NULL;
    if (!l)
        return;
    u32 cs = segs[4] & 0xFFFF, ss = segs[5] & 0xFFFF;
    if (!(cs & 4) && !(ss & 4))
        return;                 /* a flat context: keep the defaults */
    if (!sel_loadable(l, cs, K_CODE, NULL) || !sel_loadable(l, ss, K_STACK, NULL))
        return;
    r->cs = cs;
    r->ss = ss;
    u32 *dst[4] = { &r->gs, &r->fs, &r->es, &r->ds };
    for (int i = 0; i < 4; i++)
        *dst[i] = sel_loadable(l, segs[i], K_DATA, NULL) ? (segs[i] & 0xFFFF) : 0;
}

static bool frame_ok(struct w16_ldt *l, struct regs *r, u32 *bad)
{
    u32 lim;
    if (!sel_loadable(l, r->cs, K_CODE, &lim) || r->eip > lim) {
        *bad = r->cs & 0xFFFC;
        return false;
    }
    if (!sel_loadable(l, r->ss, K_STACK, NULL)) {
        *bad = r->ss & 0xFFFC;
        return false;
    }
    return true;
}

/*
 * Last thing before isr_return pops the segment registers and irets to user
 * mode (called from isr_dispatch for user frames of processes with an LDT).
 * Returns with interrupts disabled and a frame the CPU will accept.
 */
void w16_check_return(struct regs *r)
{
    struct process *p = current->proc;
    for (int tries = 0;; tries++) {
        cli();
        struct w16_ldt *l = p->ldt;
        u32 *seg[4] = { &r->gs, &r->fs, &r->es, &r->ds };
        for (int i = 0; i < 4; i++)
            if (!sel_loadable(l, *seg[i], K_DATA, NULL))
                *seg[i] = 0;
        u32 bad = 0;
        if (frame_ok(l, r, &bad))
            return;
        sti();
        if (tries >= 3) {
            /* the host's handler keeps resuming into a bad segment */
            klog(LOG_FAULT, "%s: cannot return to %04x:%08x (ss %04x); terminating", p->name, r->cs & 0xFFFF,
                 r->eip, r->ss & 0xFFFF);
            user_crash_report(r, 0xC0000005, r->eip, "invalid 16-bit segment state");
            proc_terminate(p, 0xC0000005);
            thread_exit(0xC0000005);
        }
        /* the segment went away under the thread (freed/changed by another
         * thread, or a bad continue): the CPU would raise #GP/#NP on the
         * iret; raise it for the program instead */
        r->vector = 13;
        r->err = bad;
        user_exception(r);
    }
}

/* ------------------------------------------------------------------ system calls */
static int alloc_range(struct w16_ldt *l, u32 count)
{
    if (!count || count > LDT_MAX_ENTRIES - 1 || l->nused + count > LDT_MAX_ENTRIES)
        return -1;
    for (int pass = 0; pass < 2; pass++) {
        u32 start = pass ? 1 : l->hint;
        for (u32 i = start; i + count <= LDT_MAX_ENTRIES;) {
            u32 k;
            for (k = 0; k < count; k++)
                if (is_used(l, i + k))
                    break;
            if (k == count)
                return (int)i;
            i += k + 1;
        }
    }
    return -1;
}

static int sys_ldt_alloc(struct process *p, u32 count)
{
    struct w16_ldt *l = ldt_get(p, true);
    if (!l)
        return -ERROR_NOT_ENOUGH_MEMORY;
    u32 f = irq_save();
    int i = alloc_range(l, count);
    if (i < 0) {
        irq_restore(f);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    for (u32 k = 0; k < count; k++) {
        set_used(l, i + k, true);
        /* a fresh selector is a present, empty ring-3 data segment (DPMI 0000h) */
        l->desc[i + k] = make_desc(0, 0, A_P | A_DPL3 | A_S | A_RW | A_ACC, 0);
    }
    l->nused += count;
    l->hint = i + count;
    irq_restore(f);
    return (i << 3) | 7;
}

static int sel_index(struct w16_ldt *l, u32 sel)
{
    if (!l || (sel & 0xFFFF0000) || !(sel & 4))
        return -1;
    u32 i = sel >> 3;
    if (i == 0 || i >= LDT_MAX_ENTRIES || !is_used(l, i))
        return -1;
    return (int)i;
}

static int sys_ldt_free(struct process *p, u32 sel, u32 count)
{
    struct w16_ldt *l = p->ldt;
    if (!count)
        count = 1;
    int i = sel_index(l, sel);
    if (i < 0 || (u32)i + count > LDT_MAX_ENTRIES)
        return -ERROR_INVALID_HANDLE;
    u32 f = irq_save();
    for (u32 k = 0; k < count; k++) {
        if (!is_used(l, i + k))
            continue;
        set_used(l, i + k, false);
        l->desc[i + k] = 0;
        l->nused--;
    }
    if ((u32)i < l->hint)
        l->hint = i;
    irq_restore(f);
    return 0;
}

static int sys_ldt_set(struct process *p, u32 sel, u32 base, u32 limit, u32 flags)
{
    struct w16_ldt *l = p->ldt;
    int i = sel_index(l, sel);
    if (i < 0)
        return -ERROR_INVALID_HANDLE;
    if (flags & ~(LDT_F_CODE | LDT_F_32BIT | LDT_F_EXPDOWN | LDT_F_RDONLY | LDT_F_NOTPRESENT))
        return -ERROR_INVALID_PARAMETER;
    bool code = flags & LDT_F_CODE, big = flags & LDT_F_32BIT, expd = flags & LDT_F_EXPDOWN;
    if (code && expd)
        return -ERROR_INVALID_PARAMETER;        /* conforming code is never handed out */
    u32 lim20;
    u8 gran = 0;
    u32 top;                                    /* highest offset the segment can address */
    if (expd) {
        /* valid offsets are limit+1 .. 0xFFFF: 16-bit only */
        if (big || limit > 0xFFFF)
            return -ERROR_INVALID_PARAMETER;
        lim20 = limit;
        top = 0xFFFF;
    } else if (limit > 0xFFFFF) {
        gran = 0x8;
        lim20 = limit >> 12;
        top = (lim20 << 12) | 0xFFF;
    } else {
        lim20 = limit;
        top = limit;
    }
    /* the whole addressable range must stay in user space: the private part
     * or the shared arena (user-accessible anyway; GDI's DIB section bits live
     * there and WinG hands them to 16-bit code as huge pointers) */
    if (base >= SHARED_END || top >= SHARED_END - base)
        return -ERROR_INVALID_PARAMETER;
    u8 a = A_DPL3 | A_S | A_ACC;
    if (!(flags & LDT_F_NOTPRESENT))
        a |= A_P;
    if (code)
        a |= A_CODE | ((flags & LDT_F_RDONLY) ? 0 : A_RW);
    else
        a |= ((flags & LDT_F_RDONLY) ? 0 : A_RW) | (expd ? A_EXPD : 0);
    u64 d = make_desc(base, lim20, a, gran | (big ? 0x4 : 0));
    u32 f = irq_save();
    if (sel_index(l, sel) == i)
        l->desc[i] = d;
    irq_restore(f);
    return 0;
}

static int sys_ldt_get(struct process *p, u32 sel, u32 out)
{
    struct w16_ldt *l = p->ldt;
    int i = sel_index(l, sel);
    if (i < 0)
        return -ERROR_INVALID_HANDLE;
    u64 d = l->desc[i];
    u8 a = d_access(d);
    u32 v[3];
    v[0] = d_base(d);
    v[1] = d_limit(d);
    v[2] = ((a & A_CODE) ? LDT_F_CODE : 0) | ((d_flags(d) & 0x4) ? LDT_F_32BIT : 0) |
           (!(a & A_CODE) && (a & A_EXPD) ? LDT_F_EXPDOWN : 0) | ((a & A_RW) ? 0 : LDT_F_RDONLY) |
           ((a & A_P) ? 0 : LDT_F_NOTPRESENT);
    return copy_to_user(out, v, sizeof v) < 0 ? -ERROR_INVALID_PARAMETER : 0;
}

/* dispatched from syscall.c for SYS_W16_FIRST..SYS_W16_LAST */
u32 sys_win16(u32 n, u32 *a)
{
    struct process *p = current->proc;
    if (!p || p->type == PROC_KERNEL)
        return (u32)-ERROR_INVALID_FUNCTION;
    switch (n) {
    case SYS_LDT_ALLOC: return (u32)sys_ldt_alloc(p, a[0]);
    case SYS_LDT_FREE: return (u32)sys_ldt_free(p, a[0], a[1]);
    case SYS_LDT_SET: return (u32)sys_ldt_set(p, a[0], a[1], a[2], a[3]);
    case SYS_LDT_GET: return (u32)sys_ldt_get(p, a[0], a[1]);
    }
    return (u32)-ERROR_INVALID_FUNCTION;
}

/* ------------------------------------------------------------------ kernel API (DPMI host) */
/*
 * The DOS machines' DPMI host (kernel/v86/dpmi.c) manages the same table on
 * behalf of a protected-mode DOS client. It runs in the VM thread itself,
 * so the process is always the current one. The same invariants hold: only
 * ring-3 code/data descriptors come out, and no segment reaches USER_END
 * (limits that would are clamped, which turns the flat 4 GB segments DOS
 * extenders like into flat 2 GB ones).
 */
int ldt_k_alloc(struct process *p, u32 count)
{
    return sys_ldt_alloc(p, count);
}

int ldt_k_free(struct process *p, u32 sel)
{
    return sys_ldt_free(p, sel, 1);
}

bool ldt_k_valid(struct process *p, u32 sel)
{
    return sel_index(p->ldt, sel) >= 0;
}

bool ldt_k_get(struct process *p, u32 sel, u64 *d)
{
    int i = sel_index(p->ldt, sel);
    if (i < 0)
        return false;
    *d = p->ldt->desc[i];
    return true;
}

/* store a raw 8-byte descriptor after checking it: -1 = refused */
int ldt_k_put(struct process *p, u32 sel, u64 d)
{
    struct w16_ldt *l = p->ldt;
    int i = sel_index(l, sel);
    if (i < 0)
        return -1;
    u8 a = d_access(d);
    u8 fl = d_flags(d) & 0xD;                   /* G, D/B, AVL (bit 1 is reserved) */
    if (!(a & A_S) || ((a >> 5) & 3) != 3)
        return -1;                              /* system descriptor or not ring 3 */
    u32 base = d_base(d), lim20 = d_rawlimit(d);
    bool code = a & A_CODE, expd = !code && (a & A_EXPD), gran = fl & 0x8;
    if (base >= USER_END)
        return -1;
    if (expd) {
        u32 top = (fl & 0x4) ? 0xFFFFFFFFu : 0xFFFF;
        if (top >= USER_END - base)
            return -1;
    } else {
        u32 room = USER_END - base;             /* bytes from base to the end of user space */
        if (gran) {
            if (((u64)lim20 + 1) * 4096 > room)
                lim20 = (room >> 12) - 1;
        } else if (lim20 >= room) {
            lim20 = room - 1;
        }
    }
    u64 nd = make_desc(base, lim20, a | A_ACC, fl);
    u32 f = irq_save();
    if (sel_index(l, sel) == i)
        l->desc[i] = nd;
    irq_restore(f);
    return 0;
}

/* make the LDT exist (and live, for the current process) */
bool ldt_k_create(struct process *p)
{
    return ldt_get(p, true) != NULL;
}

/* return-path check for a protected-mode DOS client: data selectors that
 * would not load become null; false = CS:EIP or SS cannot be loaded.
 * Called with interrupts disabled right before the iret. */
bool ldt_k_frame_ok(struct process *p, struct regs *r)
{
    struct w16_ldt *l = p->ldt;
    u32 *seg[4] = { &r->gs, &r->fs, &r->es, &r->ds };
    for (int i = 0; i < 4; i++)
        if (!sel_loadable(l, *seg[i], K_DATA, NULL))
            *seg[i] = 0;
    u32 bad;
    return frame_ok(l, r, &bad);
}
