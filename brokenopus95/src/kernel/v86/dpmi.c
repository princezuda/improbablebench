/*
 * DPMI 0.9 host for the DOS machines.
 *
 * A protected-mode DOS program (a DOS extender such as a DOS/4GW-style
 * 32-bit client, or a plain 16-bit client) finds the host with INT 2Fh
 * AX=1687h and far-calls the entry point it returns. From then on the VM
 * thread alternates between V86 mode and ring-3 protected mode in the same
 * process: the switch is nothing more than rewriting the thread's trap frame
 * (EFLAGS.VM, CS/SS/data selectors) before the iret. The client's segments
 * are descriptors in the process's LDT (kernel/win16/ldt.c builds and checks
 * every one of them); its linear memory is ordinary committed memory of the
 * VM process above 4 MB, so it pages like any other process memory.
 *
 * Frame geometry: a V86 trap frame is 16 bytes longer than a protected-mode
 * one (the CPU also pushes ES/DS/FS/GS). The regs structure stays at the
 * same place on the kernel stack in both modes because TSS.ESP0 is lowered
 * by those 16 bytes while the thread runs protected mode (thread->esp0_pad),
 * so a trap from either mode lands on the same struct and a mode switch is
 * an in-place edit.
 *
 * The client runs at IOPL 0: CLI/STI, HLT, IN/OUT and INT n all trap (#GP)
 * and are handled here; the interrupt flag the client sees is the machine's
 * virtual IF, shared with real mode. POPF cannot be trapped at ring 3, so
 * the undo of a CLI by a POPF is inferred: after "PUSHF; CLI" the IF comes
 * back once the stack pointer has moved past the pushed flags, and any
 * other CLI left standing for 50 ms with an interrupt pending is undone.
 * Host code the client can call or return to lives in a small
 * host code segment full of HLT instructions: default interrupt and
 * exception handlers, the trampoline interrupt handlers return to, the raw
 * mode switch and the state save entry. A HLT at a known offset there is how
 * control comes back to the host.
 *
 * Transitions nest through a context stack:
 *   PM -> real mode   software interrupts reflected to the real-mode IVT
 *                     (with INT 21h buffer translation for simple clients),
 *                     INT 31h/0300h-0302h, hardware interrupts nobody hooked
 *                     in protected mode, mouse event handlers. Real mode runs
 *                     on the host's stack in the client's host data area and
 *                     comes back through the SV_DPMI_RMRET stub.
 *   real mode -> PM   real-mode callbacks (0303h) and hardware interrupts
 *                     with a protected-mode handler (0205h), run on the host's
 *                     locked protected-mode stack.
 *   PM -> PM          hardware interrupts and exceptions (0203h) taken in
 *                     protected mode, also on the locked stack.
 * Unhandled exceptions end the machine with a fault log entry, never touch
 * the kernel. INT 21h AH=4Ch (or any DOS termination of the client's PSP)
 * frees every selector, linear block, callback and the host area.
 */
#include "vm.h"

/* ------------------------------------------------------------------ layout */
#define HOST_PARAS  0x0400          /* host data area in conventional memory: 16 KB */
#define RMSTK_TOP   0x2000          /* 0000-1FFF: real-mode stack for reflections */
#define RMSTK_LEVEL 0x0400          /* per nesting level */
#define TB_OFF      0x2000          /* 2000-3FFF: transfer buffer for INT 21h translation */
#define TB_SIZE     0x2000

#define HCODE_SIZE  0x1000          /* host region: code page, then the locked stack */
#define HSTK_SIZE   0x10000
#define HOST_SIZE   (HCODE_SIZE + HSTK_SIZE)
#define HSTK_TOP    0xFFF0
#define HSTK_LEVEL  0x1000
#define DEF_INT     0x000           /* host code offsets (each a HLT) */
#define DEF_EXC     0x100
#define TRAMP_RET   0x120
#define RAW_PM2RM   0x121
#define SAVE_NOP    0x122

#define LIN_BASE    0x00400000u     /* client linear memory (and the host region) from here up */
#define LIN_MAX     64
#define DOSB_MAX    32
#define SEGC_MAX    64
#define CTX_MAX     24

#define RMRET_IP    (STUB_OFF + SV_DPMI_RMRET * 4)

/* DPMI 1.0 error codes, returned in AX with CF set */
#define E_UNSUPP    0x8001
#define E_DESC      0x8011
#define E_LINMEM    0x8012
#define E_PHYS      0x8013
#define E_CALLBACK  0x8015
#define E_HANDLE    0x8016
#define E_VALUE     0x8021
#define E_SEL       0x8022
#define E_BADHANDLE 0x8023
#define E_BADLIN    0x8025

enum {
    K_INT = 1,      /* PM software interrupt reflected to real mode */
    K_CALL,         /* 0300h-0302h */
    K_IRQ,          /* hardware interrupt / mouse handler reflected from PM */
    K_XLAT,         /* translated INT 21h call */
    K_CB,           /* real-mode callback running in PM */
    K_RMIRQ,        /* interrupt from real mode delivered to a PM handler */
    K_PMIRQ,        /* interrupt taken in PM, handler on the locked stack */
    K_EXC,          /* exception handler on the locked stack */
};

struct dctx {
    struct regs r;              /* the state left behind */
    u8 kind;
    bool vif;
    bool iret;                  /* K_INT/K_XLAT: reached a default handler with an IRET frame */
    u8 fn;                      /* K_XLAT: INT 21h function */
    u8 vec;
    u16 rm_sp;                  /* host stack allocators at the time */
    u32 pm_sp;
    u16 sel;                    /* K_CB: selector made for the real-mode stack */
    u16 handle;                 /* K_XLAT 3Fh/40h */
    u32 lin;                    /* call structure (K_CALL) */
    u32 buf, total, done, chunk;
};

struct pmvec { u16 sel; u32 off; };
struct linblock { bool used; u32 base, size, rsize; };
struct dosblock { bool used; u16 seg, paras, sel, nsel; };
struct rmcb { bool used; u16 psel, ssel; u32 poff, soff; };
struct segc { u16 seg, sel; };

struct dpmi {
    bool active;
    bool is32;
    u16 psp, env_seg, env_sel, psp_sel;
    u16 hostseg;                /* host data area (real-mode segment) */
    u16 rm_ss0, rm_sp0;         /* the client's real-mode stack at entry */
    u32 host_lin;
    u16 host_cs, host_ss;
    u16 rm_sp;
    u32 pm_sp;
    struct pmvec pm_int[256];
    struct pmvec exc[32];
    struct dctx ctx[CTX_MAX];
    int nctx;
    struct linblock lin[LIN_MAX];
    u32 lin_total;
    struct dosblock dos[DOSB_MAX];
    struct rmcb cb[DPMI_NCB];
    struct segc segc[SEGC_MAX];
    int nsegc;
    u16 spec_given;             /* 000Dh: selectors 0x0F..0x7F handed out */
    bool spec_ok;
    u16 last_ds, last_es;       /* the client's data selectors, last seen in PM */
    u64 cli_since;
    bool cli_pushf;             /* the last CLI followed a PUSHF (with interrupts on) */
    u16 cli_ss;
    u32 cli_esp;                /* where those flags are */
    u32 popf_fixes;
    u32 unsupported;
    u32 cr2;                    /* of the last page fault taken from protected mode */
    u32 ints31, reflections, callbacks, exceptions;
    u8 fpu_flags;
};

static void pm_crash(struct vm *vm, struct regs *r, const char *why);

/* ------------------------------------------------------------------ memory */
#define LOW_END (VM_NPAGES << 12)

bool dpmi_read(struct vm *vm, u32 lin, void *buf, u32 n)
{
    u8 *d = buf;
    if (lin + n < lin || lin + n > USER_END)
        return false;
    if (lin < LOW_END) {
        u32 k = MIN(n, LOW_END - lin);
        vm_read(vm, lin, d, k);
        d += k;
        lin += k;
        n -= k;
    }
    return !n || copy_from_user(d, lin, n) == 0;
}

bool dpmi_write(struct vm *vm, u32 lin, const void *buf, u32 n)
{
    const u8 *s = buf;
    if (lin + n < lin || lin + n > USER_END)
        return false;
    if (lin < LOW_END) {
        u32 k = MIN(n, LOW_END - lin);
        vm_write(vm, lin, s, k);
        s += k;
        lin += k;
        n -= k;
    }
    return !n || copy_to_user(lin, s, n) == 0;
}


/* ------------------------------------------------------------------ descriptors */
static inline u32 d_base(u64 d) { return (u32)((d >> 16) & 0xFFFFFF) | (u32)((d >> 56) & 0xFF) << 24; }
static inline u32 d_lim20(u64 d) { return (u32)(d & 0xFFFF) | (u32)((d >> 48) & 0xF) << 16; }
static inline u8 d_acc(u64 d) { return (u8)(d >> 40); }
static inline u8 d_fl(u64 d) { return (u8)((d >> 52) & 0xF); }
static inline u32 d_limit(u64 d) { u32 l = d_lim20(d); return (d_fl(d) & 8) ? (l << 12) | 0xFFF : l; }

static u64 mkdesc_raw(u32 base, u32 lim20, u8 acc, u8 fl)
{
    return (lim20 & 0xFFFF) | (u64)(base & 0xFFFFFF) << 16 | (u64)acc << 40 | (u64)((lim20 >> 16) & 0xF) << 48 |
           (u64)(fl & 0xF) << 52 | (u64)(base >> 24) << 56;
}

/* limit in bytes; page granularity is chosen when it has to be */
static u64 mkdesc(u32 base, u32 limit, u8 acc, bool big)
{
    u8 fl = big ? 4 : 0;
    if (limit > 0xFFFFF) {
        fl |= 8;
        limit >>= 12;
    }
    return mkdesc_raw(base, limit, acc, fl);
}

#define ACC_DATA 0xF2               /* present, DPL 3, read/write data */
#define ACC_CODE 0xFA               /* present, DPL 3, execute/read code */

static u16 new_sel(struct vm *vm, u32 base, u32 limit, u8 acc, bool big)
{
    int s = ldt_k_alloc(vm->proc, 1);
    if (s < 0)
        return 0;
    if (ldt_k_put(vm->proc, s, mkdesc(base, limit, acc, big)) < 0) {
        ldt_k_free(vm->proc, s);
        return 0;
    }
    return (u16)s;
}

static u32 sel_base(struct vm *vm, u32 sel)
{
    u64 d;
    if (!(sel & 4))
        return 0;                   /* null or the flat GDT user selectors */
    return ldt_k_get(vm->proc, sel & 0xFFFF, &d) ? d_base(d) : 0;
}

static bool sel_big(struct vm *vm, u32 sel)
{
    u64 d;
    if (!(sel & 4))
        return (sel & 0xFFFC) != 0;
    return ldt_k_get(vm->proc, sel & 0xFFFF, &d) && (d_fl(d) & 4);
}

static u32 pm_lin(struct vm *vm, u32 sel, u32 off)
{
    return sel_base(vm, sel) + (vm->dpmi->is32 ? off : (u16)off);
}

/* ------------------------------------------------------------------ mode switches */
static void set_pad(u32 pad)
{
    current->esp0_pad = pad;
    tss_set_kstack(current->kstack + current->kstack_size - pad);
}

static void enter_pm(struct regs *r)
{
    r->eflags = (r->eflags & (ARITH_FLAGS | EFLAGS_DF | EFLAGS_TF)) | EFLAGS_IF | 2;
    set_pad(16);
}

static void enter_v86(struct regs *r)
{
    r->eflags = (r->eflags & (ARITH_FLAGS | EFLAGS_DF)) | EFLAGS_IF | EFLAGS_VM | 2;
    r->ds = r->es = r->fs = r->gs = 0;      /* popped in ring 0 before the iret: keep them trivial */
    set_pad(0);
}

static void load_state(struct regs *r, const struct regs *s)
{
    u32 vec = r->vector, err = r->err;
    *r = *s;
    r->vector = vec;
    r->err = err;
    set_pad(regs_v86(r) ? 0 : 16);
}

/* the flags image the client sees: its virtual IF */
static u32 pm_flags(struct vm *vm, struct regs *r)
{
    u32 f = (r->eflags & ~(EFLAGS_IF | EFLAGS_IOPL | EFLAGS_VM | EFLAGS_RF)) | 2;
    if (vm->vif)
        f |= EFLAGS_IF;
    return f;
}

static void pm_set_flags(struct vm *vm, struct regs *r, u32 f)
{
    u32 m = ARITH_FLAGS | EFLAGS_DF | EFLAGS_TF;
    r->eflags = (r->eflags & ~m) | (f & m) | EFLAGS_IF;
    vm->vif = (f & EFLAGS_IF) != 0;
}

/* ------------------------------------------------------------------ PM stack */
static bool pm_push(struct vm *vm, struct regs *r, u32 v, int size)
{
    bool big = sel_big(vm, r->ss);
    u32 sp = (big ? r->useresp : (u16)r->useresp) - size;
    if (!big)
        sp &= 0xFFFF;
    if (!dpmi_write(vm, sel_base(vm, r->ss) + sp, &v, size))
        return false;
    r->useresp = big ? sp : ((r->useresp & 0xFFFF0000u) | sp);
    return true;
}

static u32 pm_pop(struct vm *vm, struct regs *r, int size)
{
    bool big = sel_big(vm, r->ss);
    u32 sp = big ? r->useresp : (u16)r->useresp;
    u32 v = 0;
    dpmi_read(vm, sel_base(vm, r->ss) + sp, &v, size);
    sp += size;
    r->useresp = big ? sp : ((r->useresp & 0xFFFF0000u) | (sp & 0xFFFF));
    return v;
}

/* the word size of the client's frames */
#define W(d) ((d)->is32 ? 4 : 2)

/* an IRET done by the host on the client's behalf */
static void iret_pop(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    u32 eip = pm_pop(vm, r, W(d));
    u32 cs = pm_pop(vm, r, W(d)) & 0xFFFF;
    u32 f = pm_pop(vm, r, W(d));
    if (!d->is32)
        f = (r->eflags & 0xFFFF0000u) | (f & 0xFFFF);
    r->eip = eip;
    r->cs = cs | 3;
    pm_set_flags(vm, r, f);
}

static void retf_pop(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    u32 eip = pm_pop(vm, r, W(d));
    u32 cs = pm_pop(vm, r, W(d)) & 0xFFFF;
    r->eip = eip;
    r->cs = cs | 3;
}

/* switch to the locked stack for a handler, or below the current position
 * when already on it; the caller's context remembers the allocator */
static void host_stack(struct vm *vm, struct regs *r, bool from_pm)
{
    struct dpmi *d = vm->dpmi;
    u32 top = d->pm_sp;
    if (from_pm && (r->ss & 0xFFFC) == (d->host_ss & 0xFFFC)) {
        u32 cur = ((u16)r->useresp & ~3u);
        cur = cur > 0x80 ? cur - 0x40 : cur;
        if (cur < top)
            top = cur;
    }
    if (top > HSTK_LEVEL + 0x100)
        d->pm_sp = top - HSTK_LEVEL;
    else
        vm_log(vm, "dpmi: locked stack exhausted (%u nested handlers)", d->nctx);
    r->ss = d->host_ss;
    r->useresp = top;
}

/* ------------------------------------------------------------------ contexts */
static struct dctx *push_ctx(struct vm *vm, struct regs *r, int kind)
{
    struct dpmi *d = vm->dpmi;
    if (d->nctx >= CTX_MAX) {
        pm_crash(vm, r, "DPMI mode switches nested too deeply");
        return NULL;
    }
    struct dctx *c = &d->ctx[d->nctx++];
    memset(c, 0, sizeof *c);
    c->r = *r;
    c->kind = kind;
    c->vif = vm->vif;
    c->rm_sp = d->rm_sp;
    c->pm_sp = d->pm_sp;
    return c;
}

static void pop_ctx(struct vm *vm, struct dctx *c)
{
    struct dpmi *d = vm->dpmi;
    d->rm_sp = c->rm_sp;
    d->pm_sp = c->pm_sp;
    d->nctx--;
}

/* PM -> V86 on the host's real-mode stack; returns through SV_DPMI_RMRET.
 * General registers are left as they are. */
static void go_rm(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!regs_v86(r)) {
        d->last_ds = r->ds;
        d->last_es = r->es;
    }
    enter_v86(r);
    r->v86_ds = r->v86_es = d->hostseg;
    r->v86_fs = r->v86_gs = 0;
    r->ss = d->hostseg;
    r->useresp = d->rm_sp;
    if (d->rm_sp > RMSTK_LEVEL + 0x100)
        d->rm_sp -= RMSTK_LEVEL;
    r->cs = ROM_SEG;
    r->eip = RMRET_IP;
    d->reflections++;
}

/* V86 -> PM for a handler on the locked stack, returning to TRAMP_RET */
static bool go_pm_handler(struct vm *vm, struct regs *r, struct pmvec h, u32 flags_img)
{
    struct dpmi *d = vm->dpmi;
    bool from_pm = !regs_v86(r);
    if (!from_pm) {
        enter_pm(r);
        r->ds = d->last_ds;
        r->es = d->last_es;
        r->fs = r->gs = 0;
    }
    host_stack(vm, r, from_pm);
    if (!pm_push(vm, r, flags_img, W(d)) || !pm_push(vm, r, d->host_cs, W(d)) || !pm_push(vm, r, TRAMP_RET, W(d)))
        return false;
    r->cs = h.sel | 3;
    r->eip = h.off;
    r->eflags &= ~EFLAGS_TF;
    vm->vif = false;
    return true;
}

static bool hooked(struct dpmi *d, u8 vec)
{
    return d->pm_int[vec].sel != d->host_cs || d->pm_int[vec].off != DEF_INT + vec;
}

static bool exc_hooked(struct dpmi *d, u8 vec)
{
    return vec < 32 && (d->exc[vec].sel != d->host_cs || d->exc[vec].off != DEF_EXC + vec);
}

/* ------------------------------------------------------------------ crash log */
static void pm_crash(struct vm *vm, struct regs *r, const char *why)
{
    struct dpmi *d = vm->dpmi;
    klog(LOG_FAULT, "==================================================================");
    klog(LOG_FAULT, "DOS program %s (vm %u) crashed in protected mode (DPMI client): %s", vm->name, vm->id, why);
    klog(LOG_DOS, "vm %u %s crashed in protected mode: %s", vm->id, vm->name, why);
    for (int chan = LOG_FAULT; chan <= LOG_DOS; chan++) {
        if (chan != LOG_FAULT && chan != LOG_DOS)
            continue;
        if (regs_v86(r)) {
            klog(chan, "  (real mode at %04x:%04x, %d mode switches pending)", CS(r), IP(r), d ? d->nctx : 0);
            continue;
        }
        klog(chan, "  EAX=%08x EBX=%08x ECX=%08x EDX=%08x ESI=%08x EDI=%08x EBP=%08x", r->eax, r->ebx, r->ecx,
             r->edx, r->esi, r->edi, r->ebp);
        klog(chan, "  CS:EIP=%04x:%08x (base %08x)  SS:ESP=%04x:%08x (base %08x)  EFLAGS=%08x", r->cs & 0xFFFF,
             r->eip, sel_base(vm, r->cs), r->ss & 0xFFFF, r->useresp, sel_base(vm, r->ss), r->eflags);
        klog(chan, "  DS=%04x ES=%04x FS=%04x GS=%04x  vector %u error %x%s", r->ds & 0xFFFF, r->es & 0xFFFF,
             r->fs & 0xFFFF, r->gs & 0xFFFF, r->vector, r->err, r->vector == 14 ? " (page fault)" : "");
        u8 c[16];
        memset(c, 0xFF, sizeof c);
        dpmi_read(vm, sel_base(vm, r->cs) + r->eip, c, 16);
        klog(chan, "  code: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x", c[0],
             c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
        if (d)
            klog(chan, "  %s client, PSP %04x, %u KB linear memory, %d mode switches pending, program %s",
                 d->is32 ? "32-bit" : "16-bit", d->psp, d->lin_total / 1024, d->nctx, vm->dos.prog_path);
    }
    klog(LOG_FAULT, "==================================================================");
    vm_terminate(vm, 255, why);
}

/* ------------------------------------------------------------------ the client's end */
static void client_end(struct vm *vm, const char *how)
{
    struct dpmi *d = vm->dpmi;
    if (!d || !d->active)
        return;
    struct process *p = vm->proc;
    u32 nlin = 0, kb = d->lin_total / 1024, ndos = 0, ncb = 0;
    for (int i = 0; i < LIN_MAX; i++) {
        if (!d->lin[i].used)
            continue;
        vm_free(p, d->lin[i].base, 0, 0x8000);
        nlin++;
    }
    for (int i = 0; i < DOSB_MAX; i++)
        ndos += d->dos[i].used;     /* the memory itself belongs to the PSP: DOS frees it */
    for (int i = 0; i < DPMI_NCB; i++)
        ncb += d->cb[i].used;
    if (d->host_lin)
        vm_free(p, d->host_lin, 0, 0x8000);
    if (d->env_sel && vm_rd16(vm, LIN(d->psp, 0x2C)) == d->env_sel)
        vm_wr16(vm, LIN(d->psp, 0x2C), d->env_seg);
    u32 nsel = 0;
    if (p->ldt) {
        for (u32 s = 0x0F; s < 0x10000; s += 8)
            nsel += ldt_k_valid(p, s);
        ldt_destroy(p);
    }
    vm_log(vm, "dpmi: %s client ended (%s): freed %u selectors, %u linear blocks (%u KB), %u DOS blocks, %u "
           "callbacks; %u INT 31h calls, %u real-mode reflections, %u callbacks, %u exceptions",
           d->is32 ? "32-bit" : "16-bit", how, nsel, nlin, kb, ndos, ncb, d->ints31, d->reflections,
           d->callbacks, d->exceptions);
    memset(d, 0, sizeof *d);
}

void dpmi_psp_exit(struct vm *vm, u16 psp)
{
    if (vm->dpmi && vm->dpmi->active && vm->dpmi->psp == psp)
        client_end(vm, "its program terminated");
}

void dpmi_free_vm(struct vm *vm)
{
    if (vm->dpmi)
        vfree(vm->dpmi);
    vm->dpmi = NULL;
}

/* INT 21h AH=4Ch from protected mode: tear down, then let DOS end the program */
static void exit_to_dos(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    u8 code = AL(r);
    u16 ss = d->rm_ss0, sp = d->rm_sp0, psp = d->psp;
    client_end(vm, "INT 21h/4Ch");
    enter_v86(r);
    r->ss = ss;
    r->useresp = sp;
    r->v86_ds = r->v86_es = psp;
    r->v86_fs = r->v86_gs = 0;
    r->cs = ROM_SEG;
    r->eip = RMRET_IP;
    r->eax = 0x4C00 | code;
    vm_soft_int(vm, r, 0x21, RMRET_IP);
}

/* ------------------------------------------------------------------ INT 2Fh/1687h and the entry */
void dpmi_int2f_1687(struct vm *vm, struct regs *r)
{
    SET_AX(r, 0);
    SET_BX(r, 1);                           /* 32-bit programs supported */
    SET_CL(r, cpu.family >= 5 ? 5 : 4);
    SET_DX(r, 0x005A);                      /* version 0.90 */
    SET_SI(r, HOST_PARAS);
    r->v86_es = ROM_SEG;
    SET_DI(r, STUB_OFF + SV_DPMI_ENTER * 4);
}

static struct dpmi *get_dpmi(struct vm *vm)
{
    if (!vm->dpmi) {
        vm->dpmi = vmalloc(sizeof(struct dpmi));
        if (vm->dpmi)
            memset(vm->dpmi, 0, sizeof(struct dpmi));
    }
    return vm->dpmi;
}

static int enter(struct vm *vm, struct regs *r)
{
    u16 ip = vpop16(vm, r), cs = vpop16(vm, r);
    r->eip = ip;
    r->cs = cs;
    struct dpmi *d = get_dpmi(vm);
    struct process *p = vm->proc;
    const char *why = NULL;
    if (!d)
        why = "out of memory";
    else if (d->active)
        why = "a client is already running";
    else if (!ES(r) || ES(r) >= 0xA000)
        why = "no host data area in ES";
    else if (p->ldt)
        why = "the process already has an LDT";
    if (why) {
        vm_log(vm, "dpmi: entry refused: %s", why);
        SET_AX(r, E_DESC);
        set_cf(r, true);
        return HLE_NORET;
    }
    memset(d, 0, sizeof *d);
    d->is32 = AX(r) & 1;
    d->psp = vm->dos.psp;
    d->hostseg = ES(r);
    d->rm_ss0 = SS(r);
    d->rm_sp0 = SP(r);
    if (!ldt_k_create(p))
        goto fail;
    /* selectors 0x0F-0x7F are the pool of 000Dh (allocate specific descriptor) */
    d->spec_ok = ldt_k_alloc(p, 15) == 0x0F;
    /* host region: code page (all HLT) and the locked stack */
    u32 base = vm_find_free(p, HOST_SIZE, LIN_BASE, USER_END);
    if (!base || !vm_alloc(p, base, HOST_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        goto fail;
    d->host_lin = base;
    u8 *page = kmalloc(HCODE_SIZE);
    if (!page)
        goto fail;
    memset(page, 0xF4, HCODE_SIZE);
    bool ok = dpmi_write(vm, base, page, HCODE_SIZE);
    kfree(page);
    if (!ok)
        goto fail;
    d->host_cs = new_sel(vm, base, HCODE_SIZE - 1, ACC_CODE, d->is32);
    d->host_ss = new_sel(vm, base + HCODE_SIZE, 0xFFFF, ACC_DATA, d->is32);
    u16 cs_sel = new_sel(vm, (u32)cs << 4, 0xFFFF, ACC_CODE, false);
    u16 ds_sel = new_sel(vm, (u32)DS(r) << 4, 0xFFFF, ACC_DATA, false);
    u16 ss_sel = new_sel(vm, (u32)SS(r) << 4, 0xFFFF, ACC_DATA, false);
    d->psp_sel = new_sel(vm, (u32)d->psp << 4, 0xFF, ACC_DATA, false);
    if (!d->host_cs || !d->host_ss || !cs_sel || !ds_sel || !ss_sel || !d->psp_sel)
        goto fail;
    d->env_seg = vm_rd16(vm, LIN(d->psp, 0x2C));
    if (d->env_seg) {
        u32 paras = vm_rd16(vm, LIN(d->env_seg - 1, 3));
        if (!paras || paras > 0x1000)
            paras = 0x1000;
        d->env_sel = new_sel(vm, (u32)d->env_seg << 4, paras * 16 - 1, ACC_DATA, false);
        if (d->env_sel)
            vm_wr16(vm, LIN(d->psp, 0x2C), d->env_sel);
    }
    for (int v = 0; v < 256; v++) {
        d->pm_int[v].sel = d->host_cs;
        d->pm_int[v].off = DEF_INT + v;
    }
    for (int v = 0; v < 32; v++) {
        d->exc[v].sel = d->host_cs;
        d->exc[v].off = DEF_EXC + v;
    }
    d->rm_sp = RMSTK_TOP;
    d->pm_sp = HSTK_TOP;
    d->last_ds = ds_sel;
    d->last_es = d->psp_sel;
    d->fpu_flags = 1;
    d->active = true;
    enter_pm(r);
    r->cs = cs_sel;
    r->eip = ip;
    r->ss = ss_sel;
    r->useresp = (u16)r->useresp;
    r->ds = ds_sel;
    r->es = d->psp_sel;
    r->fs = r->gs = 0;
    r->eflags &= ~EFLAGS_CF;
    vm_log(vm, "dpmi: %s client entered protected mode (PSP %04x, host data %04x, CS=%04x DS=%04x SS=%04x "
           "ES=%04x, env %04x, host region %08x)", d->is32 ? "32-bit" : "16-bit", d->psp, d->hostseg, cs_sel,
           ds_sel, ss_sel, d->psp_sel, d->env_sel, base);
    return HLE_NORET;
fail:
    vm_log(vm, "dpmi: entry failed: out of descriptors or memory");
    if (d->host_lin)
        vm_free(p, d->host_lin, 0, 0x8000);
    if (p->ldt)
        ldt_destroy(p);
    memset(d, 0, sizeof *d);
    SET_AX(r, E_DESC);
    set_cf(r, true);
    return HLE_NORET;
}

/* ------------------------------------------------------------------ real-mode call structure */
struct rmcs {
    u32 edi, esi, ebp, resv, ebx, edx, ecx, eax;
    u16 flags, es, ds, fs, gs, ip, cs, sp, ss;
} PACKED;

static void rmcs_from(struct vm *vm, struct rmcs *s, struct regs *r)
{
    s->edi = r->edi;
    s->esi = r->esi;
    s->ebp = r->ebp;
    s->resv = 0;
    s->ebx = r->ebx;
    s->edx = r->edx;
    s->ecx = r->ecx;
    s->eax = r->eax;
    s->flags = (u16)vm_get_flags(vm, r);
    s->es = ES(r);
    s->ds = DS(r);
    s->fs = (u16)r->v86_fs;
    s->gs = (u16)r->v86_gs;
    s->ip = IP(r);
    s->cs = CS(r);
    s->sp = SP(r);
    s->ss = SS(r);
}

static void rmcs_to(struct regs *r, const struct rmcs *s)
{
    r->edi = s->edi;
    r->esi = s->esi;
    r->ebp = s->ebp;
    r->ebx = s->ebx;
    r->edx = s->edx;
    r->ecx = s->ecx;
    r->eax = s->eax;
    r->eflags = (r->eflags & ~(ARITH_FLAGS | EFLAGS_DF)) | (s->flags & (ARITH_FLAGS | EFLAGS_DF));
    r->v86_es = s->es;
    r->v86_ds = s->ds;
    r->v86_fs = s->fs;
    r->v86_gs = s->gs;
}

/* ------------------------------------------------------------------ reflection */
static void copy_back(struct regs *pm, const struct regs *v, u32 keep)
{
    if (!(keep & 1)) pm->eax = v->eax;
    if (!(keep & 2)) pm->ebx = v->ebx;
    if (!(keep & 4)) pm->ecx = v->ecx;
    if (!(keep & 8)) pm->edx = v->edx;
    if (!(keep & 16)) pm->esi = v->esi;
    if (!(keep & 32)) pm->edi = v->edi;
    pm->ebp = v->ebp;
    pm->eflags = (pm->eflags & ~ARITH_FLAGS) | (v->eflags & ARITH_FLAGS);
}
#define KEEP_EDX 8
#define KEEP_ESI 16
#define KEEP_EDI 32

static void reflect(struct vm *vm, struct regs *r, u8 vec, int kind, bool iret)
{
    struct dctx *c = push_ctx(vm, r, kind);
    if (!c)
        return;
    c->iret = iret;
    c->vec = vec;
    go_rm(vm, r);
    vm_soft_int(vm, r, vec, RMRET_IP);
}

/* copy an ASCIIZ string from the client into the transfer buffer */
static bool tb_str(struct vm *vm, u32 lin, u32 off)
{
    struct dpmi *d = vm->dpmi;
    char buf[256];
    u32 n = 0;
    for (; n < sizeof buf - 1; n++) {
        if (!dpmi_read(vm, lin + n, buf + n, 1))
            return false;
        if (!buf[n])
            break;
    }
    buf[n] = 0;
    vm_write(vm, LIN(d->hostseg, off), buf, n + 1);
    return true;
}

static void xlat_chunk(struct vm *vm, struct regs *r, struct dctx *c)
{
    struct dpmi *d = vm->dpmi;
    u32 k = MIN(c->total - c->done, (u32)TB_SIZE);
    if (c->fn == 0x40 && k) {
        u8 *tmp = kmalloc(TB_SIZE);
        if (tmp) {
            dpmi_read(vm, c->buf + c->done, tmp, k);
            vm_write(vm, LIN(d->hostseg, TB_OFF), tmp, k);
            kfree(tmp);
        }
    }
    c->chunk = k;
    SET_AH(r, c->fn);
    SET_BX(r, c->handle);
    SET_CX(r, k);
    SET_DX(r, TB_OFF);
    r->v86_ds = d->hostseg;
    r->cs = ROM_SEG;
    vm_soft_int(vm, r, 0x21, RMRET_IP);
}

/* INT 21h from a client that did not hook it: the common calls taking a
 * buffer in DS:(E)DX are translated through the transfer buffer */
static void int21(struct vm *vm, struct regs *r, bool iret)
{
    struct dpmi *d = vm->dpmi;
    u8 fn = AH(r);
    u32 dsdx = pm_lin(vm, r->ds, r->edx);
    struct dctx *c;
    switch (fn) {
    case 0x4C:
        exit_to_dos(vm, r);
        return;
    case 0x25:                              /* set vector: the protected-mode one */
        d->pm_int[AL(r)].sel = r->ds & 0xFFFF;
        d->pm_int[AL(r)].off = d->is32 ? r->edx : DX(r);
        goto done;
    case 0x35:
        r->es = d->pm_int[AL(r)].sel;
        if (d->is32)
            r->ebx = d->pm_int[AL(r)].off;
        else
            SET_BX(r, d->pm_int[AL(r)].off);
        goto done;
    case 0x09: {
        u8 buf[256];
        u32 n = 0;
        c = push_ctx(vm, r, K_XLAT);
        if (!c)
            return;
        c->fn = fn;
        c->iret = iret;
        go_rm(vm, r);
        /* long strings go out in pieces through AH=40h semantics would need a
         * loop; DOS prints up to the '$', so copy up to the buffer size */
        u32 off = 0;
        while (off < TB_SIZE - 1) {
            u32 k = MIN((u32)sizeof buf, TB_SIZE - 1 - off);
            if (!dpmi_read(vm, dsdx + off, buf, k))
                break;
            bool dollar = false;
            for (n = 0; n < k && !dollar; n++)
                dollar = buf[n] == '$';
            vm_write(vm, LIN(d->hostseg, TB_OFF + off), buf, n);
            off += n;
            if (dollar)
                break;
        }
        vm_wr8(vm, LIN(d->hostseg, TB_OFF + TB_SIZE - 1), '$');
        SET_DX(r, TB_OFF);
        r->cs = ROM_SEG;
        vm_soft_int(vm, r, 0x21, RMRET_IP);
        return;
    }
    case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x41: case 0x43: case 0x5B: case 0x56: {
        c = push_ctx(vm, r, K_XLAT);
        if (!c)
            return;
        c->fn = fn;
        c->iret = iret;
        u32 esdi = pm_lin(vm, r->es, r->edi);
        go_rm(vm, r);
        if (!tb_str(vm, dsdx, TB_OFF) || (fn == 0x56 && !tb_str(vm, esdi, TB_OFF + 0x100))) {
            /* unreadable pointer: fail the call like DOS would */
            load_state(r, &c->r);
            pop_ctx(vm, c);
            SET_AX(r, 3);
            r->eflags |= EFLAGS_CF;
            goto done;
        }
        SET_DX(r, TB_OFF);
        if (fn == 0x56)
            SET_DI(r, TB_OFF + 0x100);
        r->cs = ROM_SEG;
        vm_soft_int(vm, r, 0x21, RMRET_IP);
        return;
    }
    case 0x47:
        c = push_ctx(vm, r, K_XLAT);
        if (!c)
            return;
        c->fn = fn;
        c->iret = iret;
        c->buf = pm_lin(vm, r->ds, r->esi);
        go_rm(vm, r);
        SET_SI(r, TB_OFF);
        r->cs = ROM_SEG;
        vm_soft_int(vm, r, 0x21, RMRET_IP);
        return;
    case 0x3F:
    case 0x40:
        c = push_ctx(vm, r, K_XLAT);
        if (!c)
            return;
        c->fn = fn;
        c->iret = iret;
        c->buf = dsdx;
        c->total = d->is32 ? r->ecx : CX(r);
        c->handle = BX(r);
        go_rm(vm, r);
        xlat_chunk(vm, r, c);
        return;
    default:
        reflect(vm, r, 0x21, K_INT, iret);
        return;
    }
done:
    if (iret)
        iret_pop(vm, r);
}

static void int31(struct vm *vm, struct regs *r);

/* a software interrupt nobody hooked in protected mode (INT n with the
 * default vector, or a chain that reached the default handler) */
static void default_int(struct vm *vm, struct regs *r, u8 vec, bool iret)
{
    struct dpmi *d = vm->dpmi;
    if (vec == 0x31) {
        int n0 = d->nctx;
        int31(vm, r);
        if (!iret || !d->active)
            return;
        if (d->nctx > n0)
            d->ctx[d->nctx - 1].iret = true;   /* 0300h-0302h: pop the frame on the way back */
        else
            iret_pop(vm, r);
        return;
    }
    if (vec == 0x21) {
        int21(vm, r, iret);
        return;
    }
    if (vec == 0x2F && AX(r) == 0x1686) {  /* "are we in protected mode?" */
        SET_AX(r, 0);
        if (iret)
            iret_pop(vm, r);
        return;
    }
    /* a hardware interrupt chained to the default handler */
    int irq = -1;
    if (vec >= vm->pic[0].base && vec < vm->pic[0].base + 8)
        irq = vec - vm->pic[0].base;
    else if (vec >= vm->pic[1].base && vec < vm->pic[1].base + 8)
        irq = 8 + vec - vm->pic[1].base;
    if (iret && irq >= 0 && vm_ivt_is_stub(vm, vec) && bios_irq_can_fast(vm, irq)) {
        bios_irq_fast(vm, r, irq);
        iret_pop(vm, r);
        return;
    }
    reflect(vm, r, vec, K_INT, iret);
}

/* INT n executed in protected mode */
static void pm_soft_int(struct vm *vm, struct regs *r, u8 vec, u32 next_eip)
{
    struct dpmi *d = vm->dpmi;
    r->eip = next_eip;
    if (vec == 0x31 || !hooked(d, vec)) {
        default_int(vm, r, vec, false);
        return;
    }
    u32 f = pm_flags(vm, r);
    if (!pm_push(vm, r, f, W(d)) || !pm_push(vm, r, r->cs & 0xFFFF, W(d)) || !pm_push(vm, r, next_eip, W(d))) {
        pm_crash(vm, r, "stack fault delivering a software interrupt");
        return;
    }
    r->cs = d->pm_int[vec].sel | 3;
    r->eip = d->pm_int[vec].off;
    r->eflags &= ~EFLAGS_TF;
}

/* ------------------------------------------------------------------ returns into the host */
/* SV_DPMI_RMRET: real-mode work done for the client finished */
static int rm_return(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!d || !d->active || !d->nctx) {
        vm_crash(vm, r, "return to the DPMI host with no protected-mode call pending");
        return HLE_NORET;
    }
    struct dctx *c = &d->ctx[d->nctx - 1];
    if (c->kind != K_INT && c->kind != K_CALL && c->kind != K_IRQ && c->kind != K_XLAT) {
        vm_crash(vm, r, "real-mode return while a protected-mode handler is pending");
        return HLE_NORET;
    }
    struct regs v = *r;
    if (c->kind == K_XLAT && (c->fn == 0x3F || c->fn == 0x40)) {
        bool err = v.eflags & EFLAGS_CF;
        if (!err) {
            u32 got = MIN((u32)AX(&v), c->chunk);
            if (c->fn == 0x3F && got) {
                u8 *tmp = kmalloc(TB_SIZE);
                if (tmp) {
                    vm_read(vm, LIN(d->hostseg, TB_OFF), tmp, got);
                    dpmi_write(vm, c->buf + c->done, tmp, got);
                    kfree(tmp);
                }
            }
            c->done += got;
            if (got == c->chunk && c->done < c->total && got) {
                xlat_chunk(vm, r, c);       /* next piece, still in real mode */
                return HLE_NORET;
            }
        }
        struct dctx cc = *c;
        pop_ctx(vm, c);
        load_state(r, &cc.r);
        if (err && !cc.done) {
            SET_AX(r, AX(&v));
            r->eflags |= EFLAGS_CF;
        } else {
            if (d->is32)
                r->eax = cc.done;
            else
                SET_AX(r, cc.done);
            r->eflags &= ~EFLAGS_CF;
        }
        vm->vif = cc.vif;
        if (cc.iret)
            iret_pop(vm, r);
        return HLE_NORET;
    }
    struct dctx cc = *c;
    pop_ctx(vm, c);
    load_state(r, &cc.r);
    switch (cc.kind) {
    case K_INT:
        copy_back(r, &v, 0);
        break;
    case K_XLAT:
        if (cc.fn == 0x47) {
            u8 buf[64];
            vm_read(vm, LIN(d->hostseg, TB_OFF), buf, 64);
            dpmi_write(vm, cc.buf, buf, 64);
        }
        copy_back(r, &v, KEEP_EDX | ((cc.fn == 0x56) ? KEEP_EDI : 0) | ((cc.fn == 0x47) ? KEEP_ESI : 0));
        break;
    case K_CALL: {
        struct rmcs s;
        dpmi_read(vm, cc.lin, &s, sizeof s);
        u16 ip = s.ip, cs = s.cs, sp = s.sp, ss = s.ss;
        rmcs_from(vm, &s, &v);
        s.ip = ip;
        s.cs = cs;
        s.sp = sp;
        s.ss = ss;
        dpmi_write(vm, cc.lin, &s, sizeof s);
        r->eflags &= ~EFLAGS_CF;
        break;
    }
    default:                                /* K_IRQ: exactly as interrupted */
        break;
    }
    vm->vif = cc.vif;
    if (cc.iret)
        iret_pop(vm, r);
    return HLE_NORET;
}

/* a real-mode far call to one of the 0303h callback addresses */
static int callback(struct vm *vm, struct regs *r, int i)
{
    struct dpmi *d = vm->dpmi;
    if (!d || !d->active || !d->cb[i].used) {
        vm_log(vm, "dpmi: call to a free real-mode callback %d; returning", i);
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    }
    struct rmcb *cb = &d->cb[i];
    u32 lin = pm_lin(vm, cb->ssel, cb->soff);
    struct rmcs s;
    rmcs_from(vm, &s, r);
    if (!dpmi_write(vm, lin, &s, sizeof s)) {
        pm_crash(vm, r, "real-mode callback structure is not writable");
        return HLE_NORET;
    }
    u16 stsel = new_sel(vm, (u32)SS(r) << 4, 0xFFFF, ACC_DATA, false);
    if (!stsel) {
        pm_crash(vm, r, "out of descriptors for a real-mode callback");
        return HLE_NORET;
    }
    u32 sp = SP(r);
    u32 fimg = vm_get_flags(vm, r) & ~EFLAGS_IF;
    struct dctx *c = push_ctx(vm, r, K_CB);
    if (!c)
        return HLE_NORET;
    c->sel = stsel;
    d->callbacks++;
    struct pmvec h = { cb->psel, cb->poff };
    if (!go_pm_handler(vm, r, h, fimg)) {
        pm_crash(vm, r, "locked stack fault entering a callback");
        return HLE_NORET;
    }
    r->ds = stsel;
    r->esi = sp;
    r->es = cb->ssel;
    r->edi = cb->soff;
    r->fs = r->gs = 0;
    return HLE_NORET;
}

/* HLT at host_cs:TRAMP_RET: a handler run on the locked stack returned */
static void tramp_ret(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!d->nctx) {
        pm_crash(vm, r, "return to the DPMI host with no handler pending");
        return;
    }
    struct dctx *c = &d->ctx[d->nctx - 1];
    struct dctx cc = *c;
    switch (cc.kind) {
    case K_CB: {
        struct rmcs s;
        if (!dpmi_read(vm, pm_lin(vm, r->es, r->edi), &s, sizeof s)) {
            pm_crash(vm, r, "real-mode callback returned with ES:EDI not pointing at its structure");
            return;
        }
        pop_ctx(vm, c);
        ldt_k_free(vm->proc, cc.sel);
        d->last_ds = r->ds;
        d->last_es = r->es;
        load_state(r, &cc.r);
        rmcs_to(r, &s);
        r->cs = s.cs;
        r->eip = s.ip;
        r->ss = s.ss;
        r->useresp = s.sp;
        vm->vif = cc.vif;
        return;
    }
    case K_RMIRQ:
    case K_PMIRQ:
        pop_ctx(vm, c);
        if (cc.kind == K_RMIRQ) {
            d->last_ds = r->ds;
            d->last_es = r->es;
        }
        load_state(r, &cc.r);
        vm->vif = cc.vif;
        return;
    case K_EXC: {
        /* the handler's RETF left SS:ESP at the error code */
        u32 w = W(d);
        u32 err = pm_pop(vm, r, w), eip = pm_pop(vm, r, w), cs = pm_pop(vm, r, w) & 0xFFFF;
        u32 f = pm_pop(vm, r, w), esp = pm_pop(vm, r, w), ss = pm_pop(vm, r, w) & 0xFFFF;
        (void)err;
        pop_ctx(vm, c);
        if (!d->is32)
            f = (r->eflags & 0xFFFF0000u) | (f & 0xFFFF);
        r->eip = eip;
        r->cs = cs | 3;
        r->useresp = esp;
        r->ss = ss | 3;
        pm_set_flags(vm, r, f);
        return;
    }
    default:
        pm_crash(vm, r, "handler returned into the DPMI host out of order");
        return;
    }
}

/* ------------------------------------------------------------------ exceptions */
static const char *exc_name(u32 v)
{
    static const char *n[] = { "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
                               "invalid opcode", "no coprocessor", "double fault", "coprocessor overrun",
                               "invalid TSS", "segment not present", "stack fault", "general protection fault",
                               "page fault", "exception 15", "floating point error", "alignment check" };
    return v < sizeof n / sizeof n[0] ? n[v] : "processor exception";
}

/* no handler: the few that are harmless continue, the rest end the machine */
static void exc_default(struct vm *vm, struct regs *r, u32 v, u32 err)
{
    if (v == 1) {
        r->eflags &= ~EFLAGS_TF;
        return;
    }
    if (v == 3 || v == 4)
        return;
    if (v == 16 || v == 19) {
        __asm__ volatile("fnclex");
        vm_log(vm, "dpmi: floating point exception at %04x:%08x cleared", r->cs & 0xFFFF, r->eip);
        return;
    }
    char why[96];
    if (v == 14)
        snprintf(why, sizeof why, "unhandled page fault at linear %08x (error %x)", vm->dpmi->cr2, err);
    else
        snprintf(why, sizeof why, "unhandled %s (exception %u, error code %x)", exc_name(v), v, err);
    pm_crash(vm, r, why);
}

static void exception(struct vm *vm, struct regs *r, u32 v, u32 err)
{
    struct dpmi *d = vm->dpmi;
    d->exceptions++;
    if (!exc_hooked(d, v)) {
        exc_default(vm, r, v, err);
        return;
    }
    u32 eip = r->eip, cs = r->cs & 0xFFFF, f = pm_flags(vm, r), esp = r->useresp, ss = r->ss & 0xFFFF;
    struct dctx *c = push_ctx(vm, r, K_EXC);
    if (!c)
        return;
    c->vec = v;
    host_stack(vm, r, true);
    u32 w = W(d);
    bool ok = pm_push(vm, r, ss, w) && pm_push(vm, r, esp, w) && pm_push(vm, r, f, w) && pm_push(vm, r, cs, w) &&
              pm_push(vm, r, eip, w) && pm_push(vm, r, err, w) && pm_push(vm, r, d->host_cs, w) &&
              pm_push(vm, r, TRAMP_RET, w);
    if (!ok) {
        pm_crash(vm, r, "locked stack fault delivering an exception");
        return;
    }
    r->cs = d->exc[v].sel | 3;
    r->eip = d->exc[v].off;
    r->eflags &= ~EFLAGS_TF;
    vm->vif = false;
}

/* a handler chained to the default exception handler (JMP FAR to it with
 * the exception frame on the stack) */
static void default_exc(struct vm *vm, struct regs *r, u32 v)
{
    struct dpmi *d = vm->dpmi;
    u32 w = W(d);
    pm_pop(vm, r, w);                   /* return address into the host */
    pm_pop(vm, r, w);
    u32 err = pm_pop(vm, r, w), eip = pm_pop(vm, r, w), cs = pm_pop(vm, r, w) & 0xFFFF;
    u32 f = pm_pop(vm, r, w), esp = pm_pop(vm, r, w), ss = pm_pop(vm, r, w) & 0xFFFF;
    if (d->nctx && d->ctx[d->nctx - 1].kind == K_EXC)
        pop_ctx(vm, &d->ctx[d->nctx - 1]);
    r->eip = eip;
    r->cs = cs | 3;
    r->useresp = esp;
    r->ss = ss | 3;
    if (!d->is32)
        f = (r->eflags & 0xFFFF0000u) | (f & 0xFFFF);
    pm_set_flags(vm, r, f);
    r->vector = v;
    r->err = err;
    exc_default(vm, r, v, err);
}

/* ------------------------------------------------------------------ #GP: the instructions ring 3 may not run */
static void pm_idle(struct vm *vm)
{
    if (!vm->vif) {
        if (vm->dpmi->popf_fixes++ < 4)
            vm_log(vm, "dpmi: HLT with virtual interrupts off; enabling them (POPF cannot be trapped)");
        vm->vif = true;
    }
    kmutex_lock(&vm->lock);
    pit_update(vm);
    cmos_update(vm);
    kbd_update(vm);
    sb_update(vm);
    bool pend = pic_pending(vm) >= 0;
    kmutex_unlock(&vm->lock);
    if (!pend)
        vm_wait(vm, 55);
}

static u32 port_in(struct vm *vm, u16 port, int size)
{
    u32 v = 0;
    for (int i = 0; i < size; i++)
        v |= (u32)vm_in(vm, port + i) << (8 * i);
    return v;
}

static void port_out(struct vm *vm, u16 port, u32 v, int size)
{
    for (int i = 0; i < size; i++)
        vm_out(vm, port + i, (u8)(v >> (8 * i)));
}

static void raw_to_rm(struct vm *vm, struct regs *r);

static void host_trap(struct vm *vm, struct regs *r)
{
    u32 off = r->eip;
    if (off < DEF_INT + 0x100) {
        default_int(vm, r, (u8)off, true);
    } else if (off < DEF_EXC + 32) {
        default_exc(vm, r, off - DEF_EXC);
    } else if (off == TRAMP_RET) {
        tramp_ret(vm, r);
    } else if (off == RAW_PM2RM) {
        raw_to_rm(vm, r);
    } else if (off == SAVE_NOP) {
        retf_pop(vm, r);
    } else {
        pm_crash(vm, r, "jump into the DPMI host's code segment");
    }
}

static bool pm_gp(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (r->err & 2) {                       /* INT n through a ring-0 gate */
        u8 n = (u8)(r->err >> 3);
        u8 b[2] = { 0, 0 };
        dpmi_read(vm, sel_base(vm, r->cs) + r->eip, b, 2);
        pm_soft_int(vm, r, n, r->eip + (b[0] == 0xCD ? 2 : 1));
        return true;
    }
    if (r->err)
        return false;                       /* a selector: the client's problem */
    if ((r->cs & 0xFFFC) == (d->host_cs & 0xFFFC)) {
        host_trap(vm, r);
        return true;
    }
    u32 cs_base = sel_base(vm, r->cs);
    bool c32 = sel_big(vm, r->cs);
    u8 b[16];
    if (!dpmi_read(vm, cs_base + r->eip, b, sizeof b))
        return false;
    int n = 0, rep = 0, seg = 3;
    bool p66 = false, p67 = false;
    for (;;) {
        u8 c = b[n];
        if (c == 0x66) p66 = true;
        else if (c == 0x67) p67 = true;
        else if (c == 0xF2 || c == 0xF3) rep = c;
        else if (c == 0xF0) { }
        else if (c == 0x26) seg = 0;
        else if (c == 0x2E) seg = 1;
        else if (c == 0x36) seg = 2;
        else if (c == 0x3E) seg = 3;
        else if (c == 0x64) seg = 4;
        else if (c == 0x65) seg = 5;
        else break;
        if (++n >= 14)
            return false;
    }
    bool o32 = c32 != p66, a32 = c32 != p67;
    u8 op = b[n++];
    u32 *regp[8] = { &r->eax, &r->ecx, &r->edx, &r->ebx, &r->useresp, &r->ebp, &r->esi, &r->edi };
    switch (op) {
    case 0xFA: {
        u8 prev = 0;
        d->cli_pushf = false;
        if (vm->vif && r->eip && dpmi_read(vm, cs_base + r->eip - 1, &prev, 1) && prev == 0x9C) {
            d->cli_pushf = true;
            d->cli_ss = r->ss;
            d->cli_esp = sel_big(vm, r->ss) ? r->useresp : (u16)r->useresp;
        }
        vm->vif = false;
        break;
    }
    case 0xFB:
        vm->vif = true;
        d->cli_pushf = false;
        break;
    case 0xF4:
        r->eip += n;
        pm_idle(vm);
        return true;
    case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xEC: case 0xED: case 0xEE: case 0xEF: {
        bool imm = op < 0xEC;
        u16 port = imm ? b[n] : DX(r);
        int size = (op & 1) ? (o32 ? 4 : 2) : 1;
        kmutex_lock(&vm->lock);
        vm->io_lin = cs_base + r->eip;
        vm->io_len = 0;
        vm->io_sleep = 0;
        if (!(op & 2)) {
            u32 v = port_in(vm, port, size);
            if (size == 1) SET_AL(r, v);
            else if (size == 2) SET_AX(r, v);
            else r->eax = v;
        } else {
            port_out(vm, port, size == 4 ? r->eax : size == 2 ? AX(r) : AL(r), size);
        }
        u32 zz = vm->io_sleep;
        vm->io_sleep = 0;
        kmutex_unlock(&vm->lock);
        r->eip += n + (imm ? 1 : 0);
        if (zz)
            vm_idle_sleep(vm, zz > 10 ? 10 : zz);
        return true;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: {
        int size = (op & 1) ? (o32 ? 4 : 2) : 1;
        u32 segs[6] = { r->es, r->cs, r->ss, r->ds, r->fs, r->gs };
        u32 cnt = rep ? (a32 ? r->ecx : CX(r)) : 1;
        int step = (r->eflags & EFLAGS_DF) ? -size : size;
        kmutex_lock(&vm->lock);
        for (u32 i = 0; i < cnt; i++) {
            if (op <= 0x6D) {
                u32 di = a32 ? r->edi : DI(r);
                u32 v = port_in(vm, DX(r), size);
                dpmi_write(vm, sel_base(vm, r->es) + di, &v, size);
                if (a32) r->edi += step; else SET_DI(r, di + step);
            } else {
                u32 si = a32 ? r->esi : SI(r), v = 0;
                dpmi_read(vm, sel_base(vm, segs[seg]) + si, &v, size);
                port_out(vm, DX(r), v, size);
                if (a32) r->esi += step; else SET_SI(r, si + step);
            }
        }
        kmutex_unlock(&vm->lock);
        if (rep) {
            if (a32) r->ecx = 0; else SET_CX(r, 0);
        }
        break;
    }
    case 0x0F: {
        u8 op2 = b[n++];
        if (op2 == 0x20 || op2 == 0x21) {   /* MOV r32, CRn/DRn */
            u8 m = b[n++];
            u32 v = 0;
            if (op2 == 0x20 && ((m >> 3) & 7) == 0)
                v = 0x80000011;             /* PG, ET, PE */
            *regp[m & 7] = v;
            break;
        }
        if (op2 == 0x22 || op2 == 0x23) {   /* writes are ignored */
            n++;
            break;
        }
        if (op2 == 0x06 || op2 == 0x08 || op2 == 0x09 || op2 == 0x30)
            break;                          /* CLTS, INVD, WBINVD, WRMSR */
        if (op2 == 0x32) {
            r->eax = r->edx = 0;
            break;
        }
        return false;
    }
    default:
        return false;
    }
    r->eip += n;
    return true;
}

/* ------------------------------------------------------------------ trap entry from protected mode */
void dpmi_exception(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!d || !d->active) {
        klog(LOG_FAULT, "DOS program %s (vm %u): protected-mode trap %u at %04x:%08x without a DPMI client",
             vm->name, vm->id, r->vector, r->cs & 0xFFFF, r->eip);
        vm_terminate(vm, 255, "protected-mode trap without a DPMI client");
        return;
    }
    u32 v = r->vector;
    if (v == 14)
        d->cr2 = read_cr2();
    if (v == 13 && pm_gp(vm, r))
        return;
    if (v == 0x2E) {                        /* INT 2Eh reaches us through its ring-3 gate */
        pm_soft_int(vm, r, 0x2E, r->eip);
        return;
    }
    if (v == 3 || v == 4) {                 /* INT3 / INTO: traps, EIP is past the instruction */
        if (!exc_hooked(d, v) && hooked(d, v)) {
            pm_soft_int(vm, r, v, r->eip);
            return;
        }
    }
    if (v >= 32) {
        pm_crash(vm, r, "unexpected interrupt from protected mode");
        return;
    }
    u32 err = (v == 8 || (v >= 10 && v <= 14) || v == 17) ? r->err : 0;
    exception(vm, r, v, err);
}

bool dpmi_page_fault(struct vm *vm, struct regs *r, u32 addr)
{
    struct dpmi *d = vm->dpmi;
    if (!d->active || addr >= LOW_END)
        return false;
    u8 t = vm->ptype[addr >> 12];
    if (t != PG_VGA && t != PG_HOLE && t != PG_ROM && t != PG_EMS)
        return false;
    u32 base[6] = { sel_base(vm, r->es), sel_base(vm, r->cs), sel_base(vm, r->ss), sel_base(vm, r->ds),
                    sel_base(vm, r->fs), sel_base(vm, r->gs) };
    bool c32 = sel_big(vm, r->cs);
    kmutex_lock(&vm->lock);
    bool ok = emu_mem_insn_pm(vm, r, base, c32);
    kmutex_unlock(&vm->lock);
    return ok;
}

/* ------------------------------------------------------------------ interrupts */
static void pm_irq(struct vm *vm, struct regs *r, u8 vec)
{
    struct dpmi *d = vm->dpmi;
    u32 f = pm_flags(vm, r);
    struct dctx *c = push_ctx(vm, r, K_PMIRQ);
    if (!c)
        return;
    c->vec = vec;
    if (!go_pm_handler(vm, r, d->pm_int[vec], f))
        pm_crash(vm, r, "locked stack fault delivering an interrupt");
}

/* V86 mode: an IRQ whose vector the client hooked in protected mode */
bool dpmi_rm_irq(struct vm *vm, struct regs *r, int irq, u8 vec)
{
    struct dpmi *d = vm->dpmi;
    if (!d->active)
        return false;
    if (!hooked(d, vec)) {
        if (irq != 0 || !hooked(d, 0x1C) || !vm_ivt_is_stub(vm, vec) || !bios_irq_can_fast(vm, 0))
            return false;
        bios_irq_fast(vm, r, 0);            /* BIOS tick, then the client's INT 1Ch */
        vec = 0x1C;
    }
    u32 f = vm_get_flags(vm, r);
    struct dctx *c = push_ctx(vm, r, K_RMIRQ);
    if (!c)
        return true;
    c->vec = vec;
    if (!go_pm_handler(vm, r, d->pm_int[vec], f))
        pm_crash(vm, r, "locked stack fault delivering an interrupt");
    return true;
}

static void pm_deliver(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    for (int guard = 0; guard < 16; guard++) {
        int irq = pic_pending(vm);
        if (irq < 0) {
            d->cli_since = 0;
            break;
        }
        if (!vm->vif && d->cli_pushf && (r->ss & 0xFFFC) == (d->cli_ss & 0xFFFC)) {
            /* PUSHF; CLI ... POPF: the flags have been popped */
            u32 sp = sel_big(vm, r->ss) ? r->useresp : (u16)r->useresp;
            if (sp > d->cli_esp) {
                vm->vif = true;
                d->cli_pushf = false;
            }
        }
        if (!vm->vif) {
            /* CLI ... POPF: the POPF never trapped */
            if (!d->cli_since) {
                d->cli_since = ticks | 1;
                break;
            }
            if (ticks - d->cli_since < 50)
                break;
            if (d->popf_fixes++ < 4)
                vm_log(vm, "dpmi: virtual interrupts off for 50 ms with IRQ %d pending; enabling them", irq);
            vm->vif = true;
        }
        d->cli_since = 0;
        pic_ack(vm, irq);
        u8 vec = pic_vector(vm, irq);
        vm->irqs_delivered++;
        vm->irq_count[irq & 15]++;
        if (hooked(d, vec)) {
            pm_irq(vm, r, vec);
            return;
        }
        if (vm_ivt_is_stub(vm, vec) && bios_irq_can_fast(vm, irq)) {
            bios_irq_fast(vm, r, irq);
            if (irq == 0 && hooked(d, 0x1C)) {
                pm_irq(vm, r, 0x1C);
                return;
            }
            continue;
        }
        reflect(vm, r, vec, K_IRQ, false);
        return;
    }
    struct vmouse *m = &vm->mouse;
    if (vm->vif && m->pending && m->hmask && !m->in_handler && m->hseg) {
        struct dctx *c = push_ctx(vm, r, K_IRQ);
        if (!c)
            return;
        go_rm(vm, r);
        if (!mouse_try_callback(vm, r)) {
            load_state(r, &c->r);
            pop_ctx(vm, c);
        }
    }
}

void dpmi_before_return(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!vm->dead && d && d->active) {
        sti_mark();
        while (vm->paused && !vm_should_stop(vm))
            waitq_wait(&vm->wq, 100);
        vm_cpu_throttle(vm);
        kmutex_lock(&vm->lock);
        pit_update(vm);
        cmos_update(vm);
        kbd_update(vm);
        sb_update(vm);
        pm_deliver(vm, r);
        kmutex_unlock(&vm->lock);
    }
    cli();
    vm->run_since = rdtsc();                /* the client's own code from here */
    if (regs_v86(r))
        return;                             /* reflected to real mode: a V86 frame */
    struct process *p = vm->proc;
    if (!p || !p->ldt || !ldt_k_frame_ok(p, r)) {
        sti_mark();
        char why[96];
        snprintf(why, sizeof why, "cannot return to %04x:%08x (SS %04x): invalid selector", r->cs & 0xFFFF,
                 r->eip, r->ss & 0xFFFF);
        pm_crash(vm, r, why);
        thread_exit(255);
    }
}

/* ------------------------------------------------------------------ raw mode switches */
static void raw_to_rm(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    d->last_ds = r->ds;
    d->last_es = r->es;
    u16 ds = AX(r), es = CX(r), ss = DX(r), sp = BX(r), cs = SI(r), ip = DI(r);
    enter_v86(r);
    r->v86_ds = ds;
    r->v86_es = es;
    r->v86_fs = r->v86_gs = 0;
    r->ss = ss;
    r->useresp = sp;
    r->cs = cs;
    r->eip = ip;
}

static int raw_to_pm(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    if (!d || !d->active) {
        vm_crash(vm, r, "DPMI raw mode switch without a client");
        return HLE_NORET;
    }
    u16 ds = AX(r), es = CX(r), ss = DX(r), cs = SI(r);
    u32 esp = d->is32 ? r->ebx : BX(r), eip = d->is32 ? r->edi : DI(r);
    enter_pm(r);
    r->ds = ds;
    r->es = es;
    r->fs = r->gs = 0;
    r->ss = ss | 3;
    r->useresp = esp;
    r->cs = cs | 3;
    r->eip = eip;
    return HLE_NORET;
}

/* ------------------------------------------------------------------ SV_DPMI_* stubs */
int dpmi_service(struct vm *vm, struct regs *r, int id)
{
    switch (id) {
    case SV_DPMI_ENTER:
        return enter(vm, r);
    case SV_DPMI_RMRET:
        return rm_return(vm, r);
    case SV_DPMI_RAW:
        return raw_to_pm(vm, r);
    case SV_DPMI_NOP:
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    default:
        if (id >= SV_DPMI_CB0 && id < SV_DPMI_CB0 + DPMI_NCB)
            return callback(vm, r, id - SV_DPMI_CB0);
        return HLE_RET;
    }
}

/* ------------------------------------------------------------------ INT 31h */
static void ok(struct regs *r) { r->eflags &= ~EFLAGS_CF; }
static void fail(struct regs *r, u16 code)
{
    SET_AX(r, code);
    r->eflags |= EFLAGS_CF;
}

static bool client_sel(struct dpmi *d, u16 sel)
{
    sel &= 0xFFFC;
    return sel != (d->host_cs & 0xFFFC) && sel != (d->host_ss & 0xFFFC);
}

static bool spec_index(struct dpmi *d, u16 sel, u32 *bit)
{
    u32 i = sel >> 3;
    if (!d->spec_ok || !(sel & 4) || i < 1 || i > 15)
        return false;
    *bit = 1u << i;
    return true;
}

static u16 seg2sel(struct vm *vm, u16 seg)
{
    struct dpmi *d = vm->dpmi;
    for (int i = 0; i < d->nsegc; i++)
        if (d->segc[i].seg == seg && ldt_k_valid(vm->proc, d->segc[i].sel))
            return d->segc[i].sel;
    u16 s = new_sel(vm, (u32)seg << 4, 0xFFFF, ACC_DATA, false);
    if (s && d->nsegc < SEGC_MAX) {
        d->segc[d->nsegc].seg = seg;
        d->segc[d->nsegc].sel = s;
        d->nsegc++;
    }
    return s;
}

static u32 mem_budget(void)
{
    u32 free = pmm_free_pages();
    u32 avail = free > 2048 ? (free - 2048) * 3 / 4 : 0;   /* leave the system 8 MB at least */
    return MIN(avail, 0x8000u) * 4096;                      /* and at most 128 MB per client */
}

static void memory_info(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    u32 budget = mem_budget();
    u32 left = budget > d->lin_total ? budget - d->lin_total : 0;
    u32 info[12];
    for (int i = 0; i < 12; i++)
        info[i] = 0xFFFFFFFFu;
    info[0] = left;
    info[1] = left / 4096;
    info[2] = left / 4096;
    info[3] = (USER_END - LIN_BASE) / 4096;
    info[4] = budget / 4096;
    info[5] = left / 4096;
    info[6] = pmm_total_pages();
    info[7] = (USER_END - LIN_BASE) / 4096 - d->lin_total / 4096;
    info[8] = 0;
    dpmi_write(vm, pm_lin(vm, r->es, r->edi), info, 48);
    ok(r);
}

static int lin_alloc(struct vm *vm, u32 size, u32 *base_out)
{
    struct dpmi *d = vm->dpmi;
    struct process *p = vm->proc;
    if (!size)
        return E_VALUE;
    u32 psize = ALIGN_UP(size, PAGE_SIZE);
    if (psize < size || (u64)d->lin_total + psize > mem_budget())
        return E_LINMEM;
    int h = -1;
    for (int i = 0; i < LIN_MAX; i++)
        if (!d->lin[i].used) {
            h = i;
            break;
        }
    if (h < 0)
        return E_HANDLE;
    u32 rsize = ALIGN_UP(psize, 0x10000);
    u32 extra = MIN(rsize, 0x1000000u);         /* address space to grow into (0503h) */
    u32 base = vm_find_free(p, rsize + extra, LIN_BASE, USER_END);
    if (!base)
        base = vm_find_free(p, rsize, LIN_BASE, USER_END), extra = 0;
    if (!base || !vm_alloc(p, base, rsize + extra, MEM_RESERVE, PAGE_READWRITE) ||
        !vm_alloc(p, base, psize, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
        if (base)
            vm_free(p, base, 0, 0x8000);
        return E_LINMEM;
    }
    d->lin[h].used = true;
    d->lin[h].base = base;
    d->lin[h].size = psize;
    d->lin[h].rsize = rsize + extra;
    d->lin_total += psize;
    *base_out = base;
    return h + 1;
}

static struct linblock *lin_handle(struct dpmi *d, u32 h)
{
    if (h < 1 || h > LIN_MAX || !d->lin[h - 1].used)
        return NULL;
    return &d->lin[h - 1];
}

static int lin_resize(struct vm *vm, u32 h, u32 size, u32 *base_out)
{
    struct dpmi *d = vm->dpmi;
    struct process *p = vm->proc;
    struct linblock *b = lin_handle(d, h);
    if (!b)
        return E_BADHANDLE;
    if (!size)
        return E_VALUE;
    u32 psize = ALIGN_UP(size, PAGE_SIZE);
    if (psize > b->size && (u64)d->lin_total + (psize - b->size) > mem_budget())
        return E_LINMEM;
    if (psize <= b->rsize) {
        if (psize > b->size)
            vm_alloc(p, b->base + b->size, psize - b->size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        else if (psize < b->size)
            vm_free(p, b->base + psize, b->size - psize, 0x4000);
        d->lin_total = d->lin_total - b->size + psize;
        b->size = psize;
        *base_out = b->base;
        return 0;
    }
    /* move: a new block, copy, drop the old one */
    u32 nb;
    int nh = lin_alloc(vm, psize, &nb);
    if (nh >= 0x8000)
        return nh;
    u8 *tmp = kmalloc(PAGE_SIZE);
    if (!tmp)
        return E_LINMEM;
    for (u32 o = 0; o < b->size; o += PAGE_SIZE) {
        if (copy_from_user(tmp, b->base + o, PAGE_SIZE) == 0)
            copy_to_user(nb + o, tmp, PAGE_SIZE);
    }
    kfree(tmp);
    vm_free(p, b->base, 0, 0x8000);
    d->lin_total -= b->size;
    struct linblock *n = &d->lin[nh - 1];
    *b = *n;                                    /* keep the caller's handle */
    n->used = false;
    *base_out = b->base;
    return 0;
}

static struct dosblock *dos_by_sel(struct dpmi *d, u16 sel)
{
    for (int i = 0; i < DOSB_MAX; i++)
        if (d->dos[i].used && (d->dos[i].sel & 0xFFFC) == (sel & 0xFFFC))
            return &d->dos[i];
    return NULL;
}

static void dos_sels(struct vm *vm, struct dosblock *b)
{
    struct dpmi *d = vm->dpmi;
    u32 size = (u32)b->paras * 16;
    for (u32 i = 0; i < b->nsel; i++) {
        u32 off = i * 0x10000;
        u32 lim = size > off ? size - off : 1;
        if (i == 0 && d->is32)
            lim = size ? size : 1;
        else if (lim > 0x10000)
            lim = 0x10000;
        ldt_k_put(vm->proc, b->sel + i * 8, mkdesc(((u32)b->seg << 4) + off, lim - 1, ACC_DATA, false));
    }
}

static void rm_call(struct vm *vm, struct regs *r, u8 fn)
{
    u32 lin = pm_lin(vm, r->es, r->edi);
    struct rmcs s;
    if (!dpmi_read(vm, lin, &s, sizeof s)) {
        fail(r, E_VALUE);
        return;
    }
    u32 nwords = CX(r);
    u32 pm_sp = sel_base(vm, r->ss) + (sel_big(vm, r->ss) ? r->useresp : (u16)r->useresp);
    u8 vec = BL(r);
    ok(r);
    struct dctx *c = push_ctx(vm, r, K_CALL);
    if (!c)
        return;
    c->lin = lin;
    go_rm(vm, r);
    rmcs_to(r, &s);
    if (s.ss || s.sp) {
        r->ss = s.ss;
        r->useresp = s.sp;
    }
    if (nwords) {
        nwords = MIN(nwords, 0x100u);
        u16 buf[0x100];
        dpmi_read(vm, pm_sp, buf, nwords * 2);
        u16 sp = SP(r) - nwords * 2;
        SET_SP(r, sp);
        for (u32 i = 0; i < nwords; i++)
            vm_wr16(vm, LIN(SS(r), (u16)(sp + i * 2)), buf[i]);
    }
    r->cs = ROM_SEG;
    if (fn == 0) {
        vm_soft_int(vm, r, vec, RMRET_IP);
    } else if (fn == 1) {
        vm_far_call(vm, r, s.cs, s.ip, SV_DPMI_RMRET);
    } else {
        vpush16(vm, r, (u16)vm_get_flags(vm, r));
        vpush16(vm, r, ROM_SEG);
        vpush16(vm, r, RMRET_IP);
        r->cs = s.cs;
        r->eip = s.ip;
        vm->vif = false;
    }
}

static void int31(struct vm *vm, struct regs *r)
{
    struct dpmi *d = vm->dpmi;
    struct process *p = vm->proc;
    u16 ax = AX(r);
    u64 desc;
    d->ints31++;
    switch (ax) {
    /* ---------------------------------------------------------- LDT descriptors */
    case 0x0000: {
        u16 n = CX(r);
        int s = n ? ldt_k_alloc(p, n) : -1;
        if (s < 0) {
            fail(r, E_DESC);
            return;
        }
        SET_AX(r, s);
        ok(r);
        return;
    }
    case 0x0001: {
        u16 sel = BX(r);
        u32 bit;
        if (!client_sel(d, sel) || !ldt_k_valid(p, sel)) {
            fail(r, E_SEL);
            return;
        }
        if (spec_index(d, sel, &bit)) {
            if (!(d->spec_given & bit)) {
                fail(r, E_SEL);
                return;
            }
            d->spec_given &= ~bit;
            ldt_k_put(p, sel, mkdesc(0, 0, ACC_DATA, false));
        } else {
            ldt_k_free(p, sel);
        }
        for (int i = 0; i < d->nsegc; i++)
            if ((d->segc[i].sel & 0xFFFC) == (sel & 0xFFFC))
                d->segc[i] = d->segc[--d->nsegc];
        ok(r);
        return;
    }
    case 0x0002: {
        u16 s = seg2sel(vm, BX(r));
        if (!s) {
            fail(r, E_DESC);
            return;
        }
        SET_AX(r, s);
        ok(r);
        return;
    }
    case 0x0003:
        SET_AX(r, 8);
        ok(r);
        return;
    case 0x0004:
    case 0x0005:
        ok(r);
        return;
    case 0x0006:
        if (!ldt_k_get(p, BX(r), &desc)) {
            fail(r, E_SEL);
            return;
        }
        SET_CX(r, d_base(desc) >> 16);
        SET_DX(r, d_base(desc));
        ok(r);
        return;
    case 0x0007:
    case 0x0008:
    case 0x0009: {
        u16 sel = BX(r);
        if (!client_sel(d, sel) || !ldt_k_get(p, sel, &desc)) {
            fail(r, E_SEL);
            return;
        }
        u32 base = d_base(desc), lim20 = d_lim20(desc);
        u8 acc = d_acc(desc), fl = d_fl(desc);
        if (ax == 0x0007) {
            base = ((u32)CX(r) << 16) | DX(r);
        } else if (ax == 0x0008) {
            u32 lim = ((u32)CX(r) << 16) | DX(r);
            if (lim > 0xFFFFF) {
                if ((lim & 0xFFF) != 0xFFF) {
                    fail(r, E_VALUE);
                    return;
                }
                lim20 = lim >> 12;
                fl |= 8;
            } else {
                lim20 = lim;
                fl &= ~8;
            }
        } else {
            u8 a = CL(r), x = CH(r);
            if (!(a & 0x10) || ((a >> 5) & 3) != 3) {
                fail(r, E_VALUE);
                return;
            }
            acc = a;
            fl = (x >> 4) & 0xD;
        }
        if (ldt_k_put(p, sel, mkdesc_raw(base, lim20, acc, fl)) < 0) {
            fail(r, E_VALUE);
            return;
        }
        ok(r);
        return;
    }
    case 0x000A: {
        if (!ldt_k_get(p, BX(r), &desc)) {
            fail(r, E_SEL);
            return;
        }
        int s = ldt_k_alloc(p, 1);
        if (s < 0) {
            fail(r, E_DESC);
            return;
        }
        u8 acc = (d_acc(desc) & 0xF0) | 0x02;    /* read/write data, same privilege and presence */
        if (ldt_k_put(p, s, mkdesc_raw(d_base(desc), d_lim20(desc), acc, d_fl(desc))) < 0) {
            ldt_k_free(p, s);
            fail(r, E_VALUE);
            return;
        }
        SET_AX(r, s);
        ok(r);
        return;
    }
    case 0x000B:
        if (!ldt_k_get(p, BX(r), &desc) || !dpmi_write(vm, pm_lin(vm, r->es, r->edi), &desc, 8)) {
            fail(r, E_SEL);
            return;
        }
        ok(r);
        return;
    case 0x000C: {
        u16 sel = BX(r);
        if (!client_sel(d, sel) || !ldt_k_valid(p, sel)) {
            fail(r, E_SEL);
            return;
        }
        if (!dpmi_read(vm, pm_lin(vm, r->es, r->edi), &desc, 8) || ldt_k_put(p, sel, desc) < 0) {
            fail(r, E_VALUE);
            return;
        }
        ok(r);
        return;
    }
    case 0x000D: {
        u32 bit;
        if (!spec_index(d, BX(r), &bit) || (d->spec_given & bit)) {
            fail(r, E_DESC);
            return;
        }
        d->spec_given |= bit;
        ldt_k_put(p, BX(r), mkdesc(0, 0, ACC_DATA, false));
        ok(r);
        return;
    }
    /* ---------------------------------------------------------- DOS memory */
    case 0x0100: {
        u16 seg = 0, largest = 0, paras = BX(r);
        struct dosblock *b = NULL;
        for (int i = 0; i < DOSB_MAX; i++)
            if (!d->dos[i].used) {
                b = &d->dos[i];
                break;
            }
        if (!b || !paras) {
            fail(r, 8);
            SET_BX(r, 0);
            return;
        }
        int e = dos_mcb_alloc(vm, paras, vm->dos.psp, &seg, &largest);
        if (e) {
            fail(r, e);
            SET_BX(r, largest);
            return;
        }
        u16 nsel = (paras + 0xFFF) >> 12;
        int s = ldt_k_alloc(p, nsel);
        if (s < 0) {
            dos_mcb_free(vm, seg);
            fail(r, E_DESC);
            SET_BX(r, largest);
            return;
        }
        b->used = true;
        b->seg = seg;
        b->paras = paras;
        b->sel = s;
        b->nsel = nsel;
        dos_sels(vm, b);
        SET_AX(r, seg);
        SET_DX(r, s);
        ok(r);
        return;
    }
    case 0x0101: {
        struct dosblock *b = dos_by_sel(d, DX(r));
        if (!b) {
            fail(r, 9);
            return;
        }
        int e = dos_mcb_free(vm, b->seg);
        if (e) {
            fail(r, e);
            return;
        }
        for (u32 i = 0; i < b->nsel; i++)
            ldt_k_free(p, b->sel + i * 8);
        b->used = false;
        ok(r);
        return;
    }
    case 0x0102: {
        struct dosblock *b = dos_by_sel(d, DX(r));
        u16 paras = BX(r), largest = 0;
        if (!b) {
            fail(r, 9);
            return;
        }
        if (((paras + 0xFFF) >> 12) > b->nsel) {
            fail(r, 8);
            SET_BX(r, b->nsel * 0x1000);
            return;
        }
        int e = dos_mcb_resize(vm, b->seg, paras, &largest);
        if (e) {
            fail(r, e);
            SET_BX(r, largest);
            return;
        }
        b->paras = paras;
        dos_sels(vm, b);
        ok(r);
        return;
    }
    /* ---------------------------------------------------------- interrupt vectors */
    case 0x0200:
        SET_CX(r, vm_rd16(vm, BL(r) * 4 + 2));
        SET_DX(r, vm_rd16(vm, BL(r) * 4));
        ok(r);
        return;
    case 0x0201:
        vm_wr16(vm, BL(r) * 4, DX(r));
        vm_wr16(vm, BL(r) * 4 + 2, CX(r));
        ok(r);
        return;
    case 0x0202:
    case 0x0204: {
        u8 v = BL(r);
        if (ax == 0x0202 && v >= 32) {
            fail(r, E_VALUE);
            return;
        }
        struct pmvec *pv = ax == 0x0202 ? &d->exc[v] : &d->pm_int[v];
        SET_CX(r, pv->sel);
        if (d->is32)
            r->edx = pv->off;
        else
            SET_DX(r, pv->off);
        ok(r);
        return;
    }
    case 0x0203:
    case 0x0205: {
        u8 v = BL(r);
        if (ax == 0x0203 && v >= 32) {
            fail(r, E_VALUE);
            return;
        }
        struct pmvec *pv = ax == 0x0203 ? &d->exc[v] : &d->pm_int[v];
        pv->sel = CX(r);
        pv->off = d->is32 ? r->edx : DX(r);
        ok(r);
        return;
    }
    /* ---------------------------------------------------------- translation services */
    case 0x0300:
    case 0x0301:
    case 0x0302:
        rm_call(vm, r, ax & 3);
        return;
    case 0x0303: {
        int i;
        for (i = 0; i < DPMI_NCB; i++)
            if (!d->cb[i].used)
                break;
        if (i == DPMI_NCB) {
            fail(r, E_CALLBACK);
            return;
        }
        d->cb[i].used = true;
        d->cb[i].psel = r->ds;
        d->cb[i].poff = d->is32 ? r->esi : SI(r);
        d->cb[i].ssel = r->es;
        d->cb[i].soff = d->is32 ? r->edi : DI(r);
        SET_CX(r, ROM_SEG);
        SET_DX(r, STUB_OFF + (SV_DPMI_CB0 + i) * 4);
        ok(r);
        return;
    }
    case 0x0304: {
        int i = ((int)DX(r) - STUB_OFF) / 4 - SV_DPMI_CB0;
        if (CX(r) != ROM_SEG || i < 0 || i >= DPMI_NCB || !d->cb[i].used) {
            fail(r, E_CALLBACK);
            return;
        }
        d->cb[i].used = false;
        ok(r);
        return;
    }
    case 0x0305:
        SET_AX(r, 0);
        SET_BX(r, ROM_SEG);
        SET_CX(r, STUB_OFF + SV_DPMI_NOP * 4);
        SET_SI(r, d->host_cs);
        if (d->is32)
            r->edi = SAVE_NOP;
        else
            SET_DI(r, SAVE_NOP);
        ok(r);
        return;
    case 0x0306:
        SET_BX(r, ROM_SEG);
        SET_CX(r, STUB_OFF + SV_DPMI_RAW * 4);
        SET_SI(r, d->host_cs);
        if (d->is32)
            r->edi = RAW_PM2RM;
        else
            SET_DI(r, RAW_PM2RM);
        ok(r);
        return;
    /* ---------------------------------------------------------- version */
    case 0x0400:
        SET_AX(r, 0x005A);
        SET_BX(r, 0x0003);                  /* 32-bit host, interrupts reflected to V86 mode */
        SET_CL(r, cpu.family >= 5 ? 5 : 4);
        SET_DH(r, vm->pic[0].base);
        SET_DL(r, vm->pic[1].base);
        ok(r);
        return;
    /* ---------------------------------------------------------- linear memory */
    case 0x0500:
        memory_info(vm, r);
        return;
    case 0x0501: {
        u32 base;
        int h = lin_alloc(vm, ((u32)BX(r) << 16) | CX(r), &base);
        if (h >= 0x8000) {
            fail(r, h);
            return;
        }
        SET_BX(r, base >> 16);
        SET_CX(r, base);
        SET_SI(r, 0);
        SET_DI(r, h);
        ok(r);
        return;
    }
    case 0x0502: {
        struct linblock *b = lin_handle(d, ((u32)SI(r) << 16) | DI(r));
        if (!b) {
            fail(r, E_BADHANDLE);
            return;
        }
        vm_free(p, b->base, 0, 0x8000);
        d->lin_total -= b->size;
        b->used = false;
        ok(r);
        return;
    }
    case 0x0503: {
        u32 base;
        int e = lin_resize(vm, ((u32)SI(r) << 16) | DI(r), ((u32)BX(r) << 16) | CX(r), &base);
        if (e) {
            fail(r, e);
            return;
        }
        SET_BX(r, base >> 16);
        SET_CX(r, base);
        ok(r);
        return;
    }
    /* ---------------------------------------------------------- page locking: nothing pages out */
    case 0x0600: case 0x0601: case 0x0602: case 0x0603:
    case 0x0700: case 0x0701: case 0x0702: case 0x0703:
        ok(r);
        return;
    case 0x0604:
        SET_BX(r, 0);
        SET_CX(r, PAGE_SIZE);
        ok(r);
        return;
    /* ---------------------------------------------------------- physical addresses */
    case 0x0800: {
        u32 phys = ((u32)BX(r) << 16) | CX(r), size = ((u32)SI(r) << 16) | DI(r);
        /* the machine's "physical" memory is its first megabyte (plus HMA),
         * mapped 1:1; there is no other device memory to reach */
        if (!size || phys + size < phys || phys + size > LOW_END) {
            fail(r, E_PHYS);
            return;
        }
        ok(r);
        return;
    }
    case 0x0801:
        ok(r);
        return;
    /* ---------------------------------------------------------- virtual interrupt flag */
    case 0x0900:
    case 0x0901:
    case 0x0902:
        SET_AL(r, vm->vif ? 1 : 0);
        if (ax != 0x0902)
            vm->vif = ax == 0x0901;
        ok(r);
        return;
    case 0x0A00:
        fail(r, E_UNSUPP);
        return;
    /* ---------------------------------------------------------- coprocessor */
    case 0x0E00:
        SET_AX(r, (d->fpu_flags & 3) | 0x04 | ((cpu.family >= 4 ? 4 : 3) << 4));
        ok(r);
        return;
    case 0x0E01:
        d->fpu_flags = BL(r) & 3;
        ok(r);
        return;
    default:
        if (d->unsupported++ < 16)
            vm_log(vm, "dpmi: unsupported INT 31h function %04x", ax);
        fail(r, E_UNSUPP);
        return;
    }
}
