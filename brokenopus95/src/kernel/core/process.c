/*
 * Processes, handle tables, user-mode exceptions and crash reports.
 *
 * A fault in user mode never takes the kernel down: it is turned into a
 * Win32 structured exception and handed to kernel32's dispatcher on the
 * faulting thread's own stack. If the process has no dispatcher, or faults
 * again while dispatching, the kernel writes a full crash report to
 * FAULT.LOG and terminates only that process.
 */
#include "kernel.h"
#include "input.h"
#include "proc.h"
#include "fs.h"
#include "infsys.h"
#include "v86.h"

struct list all_processes = LIST_INIT(all_processes);
struct process *kernel_process;
static u32 next_pid = 1;
const char *exception_name(int v);
extern struct process shared_space;

void proc_init(void)
{
    kernel_process = kzalloc(sizeof *kernel_process);
    struct process *p = kernel_process;
    p->pid = 0;
    strcpy(p->name, "System");
    p->type = PROC_KERNEL;
    p->pd = kernel_pd;
    p->pd_phys = kernel_pd_phys;
    list_init(&p->threads);
    list_init(&p->regions);
    list_init(&p->modules);
    kmutex_init(&p->vm_lock, "kvm");
    p->kobj = kobj_new(KO_PROCESS, 0);
    p->kobj->data = p;
    list_add_tail(&all_processes, &p->all_link);
    /* threads created before this point belong to the kernel process */
    struct list *it;
    list_for_each(it, &all_threads) {
        struct thread *t = container_of(it, struct thread, all_link);
        if (!t->proc) {
            t->proc = p;
            list_add_tail(&p->threads, &t->proc_link);
            p->nthreads++;
        }
    }
}

int proc_count(void)
{
    int n = 0;
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &all_processes) n++;
    irq_restore(f);
    return n;
}

int proc_count_job(u32 job)
{
    int n = 0;
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &all_processes) {
        struct process *q = container_of(it, struct process, all_link);
        if (q->job == job && !q->exiting)
            n++;
    }
    irq_restore(f);
    return n;
}

/* the window system and the shell start programs on the user's behalf:
 * what they start is a tree of its own */
static bool starts_jobs(struct process *q)
{
    extern u32 shell_pid;
    if (!q || q == kernel_process || q->type == PROC_KERNEL || q->pid == shell_pid)
        return true;
    const char *b = strrchr(q->path, '\\');
    b = b ? b + 1 : q->path;
    return !stricmp(b, "INFSYS.EXE") || !stricmp(b, "INFSHELL.EXE");
}

struct process *proc_create(const char *name, int type)
{
    struct process *creator = current ? current->proc : NULL;
    int nprocs = proc_count();
    if (nprocs >= SYS_MAX_PROCS) {
        static u64 last0;
        if (ticks - last0 >= 1000) {
            last0 = ticks;
            klog(LOG_FAULT, "process quota: %d processes, cannot start %s for %s", nprocs, name,
                 creator ? creator->name : "?");
        }
        return NULL;
    }
    u32 job = starts_jobs(creator) ? 0 : creator->job;
    if (job && proc_count_job(job) >= JOB_MAX_PROCS) {
        static u64 last;
        if (ticks - last >= 1000) {
            last = ticks;
            klog(LOG_FAULT, "process quota: the tree of process %u already has %d processes; %s refused for %s",
                 job, JOB_MAX_PROCS, name, creator->name);
        }
        return NULL;
    }
    struct process *p = kzalloc(sizeof *p);
    if (!p)
        return NULL;
    p->pd = vmm_new_pd();
    if (!p->pd) {
        kfree(p);
        return NULL;
    }
    p->pd_phys = VIRT2PHYS(p->pd);
    u32 f = irq_save();
    p->pid = next_pid++ * 4;
    irq_restore(f);
    p->job = job ? job : p->pid;
    strlcpy(p->name, name, sizeof p->name);
    p->type = type;
    list_init(&p->threads);
    list_init(&p->regions);
    list_init(&p->modules);
    kmutex_init(&p->vm_lock, "procvm");
    p->kobj = kobj_new(KO_PROCESS, 0);
    p->kobj->data = p;
    p->start_ms = ticks;
    p->teb_next = INF_TEB_TOP;
    p->priority_class = 0x20;
    f = irq_save();
    list_add_tail(&all_processes, &p->all_link);
    irq_restore(f);
    return p;
}

struct process *proc_by_pid(u32 pid)
{
    struct list *it;
    struct process *r = NULL;
    u32 f = irq_save();
    list_for_each(it, &all_processes) {
        struct process *p = container_of(it, struct process, all_link);
        if (p->pid == pid && !p->destroying) {
            r = p;
            break;
        }
    }
    irq_restore(f);
    return r;
}

struct process *proc_pin(struct kobj *o)
{
    if (!o || o->type != KO_PROCESS)
        return NULL;
    u32 f = irq_save();
    struct process *p = o->data;
    if (p && !p->destroying)
        p->pins++;
    else
        p = NULL;
    irq_restore(f);
    return p;
}

struct process *proc_pin_pid(u32 pid)
{
    u32 f = irq_save();
    struct process *p = proc_by_pid(pid);
    if (p)
        p->pins++;
    irq_restore(f);
    return p;
}

void proc_unpin(struct process *p)
{
    if (!p)
        return;
    u32 f = irq_save();
    bool kick = --p->pins <= 0 && p->exiting;
    irq_restore(f);
    if (kick)
        reaper_kick();
}

void proc_discard(struct process *p)
{
    u32 f = irq_save();
    p->killed = true;
    p->exiting = true;
    irq_restore(f);
    reaper_kick();
}

void proc_terminate(struct process *p, u32 code)
{
    if (!p || p == kernel_process)
        return;
    u32 f = irq_save();
    if (p->killed) {
        irq_restore(f);
        return;
    }
    p->killed = true;
    p->exit_code = code;
    struct list *it;
    list_for_each(it, &p->threads) {
        struct thread *t = container_of(it, struct thread, proc_link);
        if (t != current)
            thread_kill(t, code);
    }
    irq_restore(f);
    klog(LOG_APP, "process %u (%s) terminating with code %u", p->pid, p->name, code);
    if (current->proc == p)
        thread_exit(code);
}

void user_close_process_objects(struct process *p);

void proc_destroy(struct process *p)
{
    u32 f = irq_save();
    if (p->destroying || p->pins > 0) {
        irq_restore(f);
        return;
    }
    p->destroying = true;
    list_del(&p->all_link);
    irq_restore(f);
    klog(LOG_APP, "process %u (%s) ended, exit code %u, cpu %llu ms", p->pid, p->name, p->exit_code, p->cpu_ms);
    extern void user_process_exit(struct process * p);
    user_process_exit(p);
    extern void console_process_exit(struct process * p);
    console_process_exit(p);        /* leave the console before the handles go */
    for (int i = 0; i < p->nhandles; i++)
        if (p->handles[i].obj) {
            kobj_unref(p->handles[i].obj);
            p->handles[i].obj = NULL;
        }
    kfree(p->handles);
    if (p->vm) {
        extern void vm86_destroy(struct vm * vm);
        vm86_destroy(p->vm);
    }
    ldt_destroy(p);             /* Win16: free the LDT (kernel/win16/ldt.c) */
    vm_destroy_all(p);
    struct list *it, *tmp;
    list_for_each_safe(it, tmp, &p->modules) {
        struct module *m = container_of(it, struct module, link);
        list_del(&m->link);
        extern void module_free(struct module * m);
        module_free(m);
    }
    /* switch away from the address space before freeing it */
    if ((read_cr3() & ~0xFFF) == p->pd_phys)
        write_cr3(kernel_pd_phys);
    vmm_free_pd(p->pd, p->pd_phys);
    p->kobj->max_count = (int)p->exit_code;
    p->kobj->signaled = 1;
    kobj_signal(p->kobj);
    p->kobj->data = NULL;
    kobj_unref(p->kobj);
    kfree(p);
}

/* ------------------------------------------------------------------ handles */
/* The handle table is shared by every thread of the process and any of
 * them can be preempted mid-call, so lookups, inserts and closes run with
 * interrupts off (this kernel runs on one CPU). Growing the table allocates
 * the new array and frees the old one outside that section, and a close
 * drops its reference only after the slot is cleared, so a lookup either
 * takes its own reference first or finds the slot empty. */
u32 handle_alloc(struct process *p, struct kobj *o, u32 access)
{
    if (!o)
        return 0;
    /* when memory is nearly gone, programs get no new objects: the last
     * few megabytes are for the kernel and for tearing processes down */
    if (p->type != PROC_KERNEL && pmm_free_pages() < 1536) {
        static u64 last;
        if (ticks - last >= 1000) {
            last = ticks;
            klog(LOG_FAULT, "handles: %s refused a new handle, memory is low (%u KB free)", p->name,
                 pmm_free_pages() * 4);
        }
        return 0;
    }
    for (;;) {
        u32 f = irq_save();
        for (int i = 0; i < p->nhandles; i++) {
            if (!p->handles[i].obj) {
                p->handles[i].obj = o;
                p->handles[i].access = access;
                irq_restore(f);
                return (i + 1) * 4;
            }
        }
        int have = p->nhandles;
        irq_restore(f);
        int n = have ? have * 2 : 32;
        if (n > PROC_MAX_HANDLES) {
            static u64 last;
            if (ticks - last >= 1000) {
                last = ticks;
                klog(LOG_FAULT, "handles: %s has %d handles open, the most a process may have", p->name, have);
            }
            return 0;
        }
        struct handle_entry *nh = kzalloc(n * sizeof *nh);
        if (!nh)
            return 0;
        struct handle_entry *old = NULL;
        f = irq_save();
        if (p->nhandles == have) {
            if (p->handles)
                memcpy(nh, p->handles, have * sizeof *nh);
            old = p->handles;
            p->handles = nh;
            p->nhandles = n;
            nh[have].obj = o;
            nh[have].access = access;
            irq_restore(f);
            if (old)
                kfree(old);
            return (have + 1) * 4;
        }
        /* another thread grew it meanwhile: use theirs */
        irq_restore(f);
        kfree(nh);
    }
}

struct kobj *handle_get(struct process *p, u32 h, int type)
{
    if (h == CURRENT_PROCESS_HANDLE) {
        if (type >= 0 && type != KO_PROCESS)
            return NULL;
        kobj_ref(p->kobj);
        return p->kobj;
    }
    if (h == CURRENT_THREAD_HANDLE) {
        if (type >= 0 && type != KO_THREAD)
            return NULL;
        kobj_ref(current->kobj);
        return current->kobj;
    }
    u32 i = h / 4;
    if (!i || (h & 3))
        return NULL;
    u32 f = irq_save();
    struct kobj *o = (int)i <= p->nhandles ? p->handles[i - 1].obj : NULL;
    if (!o || (type >= 0 && o->type != type)) {
        irq_restore(f);
        return NULL;
    }
    kobj_ref(o);
    irq_restore(f);
    return o;
}

int handle_close(struct process *p, u32 h)
{
    if (h == CURRENT_PROCESS_HANDLE || h == CURRENT_THREAD_HANDLE)
        return 0;
    u32 i = h / 4;
    if (!i || (h & 3))
        return -ERROR_INVALID_HANDLE;
    u32 f = irq_save();
    struct kobj *o = (int)i <= p->nhandles ? p->handles[i - 1].obj : NULL;
    if (o)
        p->handles[i - 1].obj = NULL;
    irq_restore(f);
    if (!o)
        return -ERROR_INVALID_HANDLE;
    kobj_unref(o);
    return 0;
}

u32 handle_dup(struct process *src, u32 h, struct process *dst, u32 access, bool close_src)
{
    struct kobj *o = handle_get(src, h, -1);
    if (!o)
        return 0;
    u32 nh = handle_alloc(dst, o, access);
    if (!nh)
        kobj_unref(o);
    if (close_src)
        handle_close(src, h);
    return nh;
}

/* ------------------------------------------------------------------ symbols */
struct export_info {
    u32 count;
    u32 *rva;           /* sorted function RVAs */
    char **names;
};

bool module_export_near(struct module *m, u32 addr, char *buf, size_t n);

bool proc_describe_addr(struct process *p, u32 addr, char *buf, size_t n)
{
    struct list *it;
    struct list *lists[2] = { &p->modules, &shared_modules };
    for (int k = 0; k < 2; k++) {
        list_for_each(it, lists[k]) {
            struct module *m = container_of(it, struct module, link);
            if (addr >= m->base && addr < m->base + m->size) {
                char sym[96];
                if (module_export_near(m, addr, sym, sizeof sym))
                    snprintf(buf, n, "%s!%s", m->name, sym);
                else
                    snprintf(buf, n, "%s+0x%x", m->name, addr - m->base);
                return true;
            }
        }
    }
    return false;
}

/* ------------------------------------------------------------------ exceptions */
#define STATUS_ACCESS_VIOLATION      0xC0000005
#define STATUS_ILLEGAL_INSTRUCTION   0xC000001D
#define STATUS_INT_DIVIDE_BY_ZERO    0xC0000094
#define STATUS_INT_OVERFLOW          0xC0000095
#define STATUS_PRIV_INSTRUCTION      0xC0000096
#define STATUS_BREAKPOINT            0x80000003
#define STATUS_SINGLE_STEP           0x80000004
#define STATUS_ARRAY_BOUNDS          0xC000008C
#define STATUS_FLT_INVALID           0xC0000090
#define STATUS_FLT_DIV_ZERO          0xC000008E
#define STATUS_STACK_OVERFLOW        0xC00000FD
#define STATUS_DATATYPE_MISALIGNMENT 0x80000002

struct ctx86 {
    u32 flags;
    u32 dr[6];
    u8 fsave[112];
    u32 gs, fs, es, ds;
    u32 edi, esi, ebx, edx, ecx, eax;
    u32 ebp, eip, cs, eflags, esp, ss;
    u8 ext[512];
} PACKED;

struct excrec {
    u32 code, flags, next, addr, nparams;
    u32 info[15];
} PACKED;

void regs_to_context(struct regs *r, void *out)
{
    struct ctx86 *c = out;
    memset(c, 0, sizeof *c);
    c->flags = 0x1003F;
    c->gs = r->gs;
    c->fs = r->fs;
    c->es = r->es;
    c->ds = r->ds;
    c->edi = r->edi;
    c->esi = r->esi;
    c->ebx = r->ebx;
    c->edx = r->edx;
    c->ecx = r->ecx;
    c->eax = r->eax;
    c->ebp = r->ebp;
    c->eip = r->eip;
    c->cs = r->cs;
    c->eflags = r->eflags;
    c->esp = r->useresp;
    c->ss = r->ss;
    if (current->fpu) {
        /* legacy FSAVE image followed by the FXSAVE area */
        memcpy(c->ext, current->fpu, 512);
        u8 *fx = current->fpu;
        u32 *fs = (u32 *)c->fsave;
        fs[0] = *(u16 *)(fx + 0) | 0xFFFF0000;      /* control */
        fs[1] = *(u16 *)(fx + 2) | 0xFFFF0000;      /* status */
        fs[2] = 0xFFFF0000 | (fx[4] ? 0 : 0xFFFF);  /* tag (approx) */
        for (int i = 0; i < 8; i++)
            memcpy(c->fsave + 28 + i * 10, fx + 32 + i * 16, 10);
    }
}

void context_to_regs(const void *in, struct regs *r)
{
    const struct ctx86 *c = in;
    r->edi = c->edi;
    r->esi = c->esi;
    r->ebx = c->ebx;
    r->edx = c->edx;
    r->ecx = c->ecx;
    r->eax = c->eax;
    r->ebp = c->ebp;
    r->eip = c->eip;
    r->useresp = c->esp;
    /* never let user mode raise its privilege or I/O level */
    r->eflags = (c->eflags & 0x00DD5) | 0x202;
    r->cs = SEL_UCODE;
    r->ss = SEL_UDATA;
    r->ds = r->es = SEL_UDATA;
    r->gs = SEL_UDATA;
    r->fs = SEL_TEB;
    if ((c->flags & 0x10008) == 0x10008 && current->fpu)
        memcpy(current->fpu, c->ext, 512);
    /* Win16: a context in 16-bit code keeps its (validated) LDT selectors */
    u32 segs[6] = { c->gs, c->fs, c->es, c->ds, c->cs, c->ss };
    w16_context_segs(segs, r);
}

static void fill_record(struct regs *r, struct excrec *e)
{
    memset(e, 0, sizeof *e);
    e->addr = r->eip;
    switch (r->vector) {
    case 0:
        e->code = STATUS_INT_DIVIDE_BY_ZERO;
        break;
    case 1:
        e->code = STATUS_SINGLE_STEP;
        break;
    case 3:
        e->code = STATUS_BREAKPOINT;
        e->addr = r->eip - 1;
        e->nparams = 1;
        break;
    case 4:
        e->code = STATUS_INT_OVERFLOW;
        break;
    case 5:
        e->code = STATUS_ARRAY_BOUNDS;
        break;
    case 6:
        e->code = STATUS_ILLEGAL_INSTRUCTION;
        break;
    case 14: {
        u32 cr2 = read_cr2();
        e->code = STATUS_ACCESS_VIOLATION;
        e->nparams = 2;
        e->info[0] = (r->err & 16) ? 8 : (r->err & 2) ? 1 : 0;
        e->info[1] = cr2;
        /* stack overflow: a fault in the stack's last (guard) pages or just
         * below it; the stack commits itself downwards until then */
        if (current->teb) {
            u32 limit = 0;
            copy_from_user(&limit, current->teb + 8, 4);
            if (limit && cr2 < limit + 2 * PAGE_SIZE && cr2 >= limit - 0x10000)
                e->code = STATUS_STACK_OVERFLOW;
        }
        break;
    }
    case 16:
    case 19:
        e->code = STATUS_FLT_INVALID;
        break;
    case 17:
        e->code = STATUS_DATATYPE_MISALIGNMENT;
        break;
    case 13: {
        /* privileged instruction or a bad selector / address */
        u8 op = 0;
        copy_from_user(&op, w16_linear(current->proc, r->cs, r->eip), 1);    /* Win16: CS may be an LDT selector */
        if (op == 0xFA || op == 0xFB || op == 0xF4 || op == 0xE4 || op == 0xE5 || op == 0xEC || op == 0xED ||
            op == 0xE6 || op == 0xE7 || op == 0xEE || op == 0xEF || op == 0x6C || op == 0x6D || op == 0x6E ||
            op == 0x6F || op == 0x0F)
            e->code = STATUS_PRIV_INSTRUCTION;
        else {
            e->code = STATUS_ACCESS_VIOLATION;
            e->nparams = 2;
            e->info[0] = 0;
            e->info[1] = 0xFFFFFFFF;
        }
        break;
    }
    case 10:
    case 11:
    case 12:
        /* Win16: bad TSS/segment not present/stack fault come from segment loads */
        e->code = STATUS_ACCESS_VIOLATION;
        e->nparams = 2;
        e->info[1] = 0xFFFFFFFF;
        break;
    default:
        e->code = STATUS_ILLEGAL_INSTRUCTION;
        break;
    }
    if (w16_frame_is_16(r)) {
        /* Win16: the host needs the CPU's view to emulate INT n / report faults */
        if (e->nparams < 2)
            e->info[1] = e->info[0] = 0;
        e->nparams = 4;
        e->info[2] = r->vector;
        e->info[3] = r->err;
    }
}

/* deep crash report for a user-mode fault, to FAULT.LOG */
void user_crash_report(struct regs *r, u32 code, u32 addr, const char *why)
{
    struct process *p = current->proc;
    klog(LOG_FAULT, "==================================================================");
    klog(LOG_FAULT, "%s caused an exception %08x (%s) at %04x:%08x", p->name, code, why, r->cs, addr);
    char d[128];
    if (proc_describe_addr(p, r->eip, d, sizeof d))
        klog(LOG_FAULT, "  in module %s", d);
    crash_dump_regs(LOG_FAULT, r);
    klog(LOG_FAULT, "  modules loaded in %s:", p->name);
    struct list *it;
    list_for_each(it, &p->modules) {
        struct module *m = container_of(it, struct module, link);
        klog(LOG_FAULT, "    %08x-%08x %s", m->base, m->base + m->size, m->path);
    }
    list_for_each(it, &shared_modules) {
        struct module *m = container_of(it, struct module, link);
        klog(LOG_FAULT, "    %08x-%08x %s (shared)", m->base, m->base + m->size, m->path);
    }
    klog(LOG_FAULT, "  threads in %s:", p->name);
    /* other threads of the process may exit meanwhile: copy the list with
     * interrupts off, log it after (a list_del under a walking iterator
     * would leave it circling one node) */
    struct { u32 tid, state; u64 cpu; } tl[32];
    int nt = 0, more = 0;
    u32 f = irq_save();
    list_for_each(it, &p->threads) {
        struct thread *t = container_of(it, struct thread, proc_link);
        if (nt < 32) {
            tl[nt].tid = t->tid;
            tl[nt].state = t->state;
            tl[nt].cpu = t->cpu_ms;
            nt++;
        } else {
            more++;
        }
    }
    irq_restore(f);
    for (int i = 0; i < nt; i++)
        klog(LOG_FAULT, "    tid %u state %u cpu %llu ms", tl[i].tid, tl[i].state, tl[i].cpu);
    if (more)
        klog(LOG_FAULT, "    (%d more threads)", more);
    klog(LOG_FAULT, "==================================================================");
}

void user_exception(struct regs *r)
{
    struct thread *t = current;
    struct process *p = t->proc;
    struct excrec rec;
    fill_record(r, &rec);
    if (!p || p->type == PROC_KERNEL) {
        panic_regs(r, "user exception in kernel process");
    }
    /* a thread that keeps faulting inside its own handlers is terminated */
    if (!p->exc_dispatcher || p->exc_depth > 8) {
        user_crash_report(r, rec.code, rec.addr, p->exc_dispatcher ? "recursive exception" : "no exception handler");
        proc_terminate(p, rec.code);
        return;
    }
    /* Win16: 16-bit code faults all the time by design (INT 21h etc. trap to
     * the host), so only 32-bit first-chance exceptions are logged */
    extern bool log_rate_ok(struct process * p);
    if (!w16_frame_is_16(r) && log_rate_ok(p))
        klog(LOG_APP, "first-chance exception %08x in %s at %08x", rec.code, p->name, rec.addr);
    /* build CONTEXT and EXCEPTION_RECORD on the user stack */
    u32 usp = r->useresp;
    if ((r->ss & 0xFFFF) != SEL_UDATA) {
        /* Win16: SS is a 16-bit segment; dispatch on the flat stack the host
         * left in its TEB when it switched stacks */
        usp = 0;
        if (!t->teb || copy_from_user(&usp, t->teb + TEB_W16_FLATSTACK, 4) < 0 || usp < 0x10000 ||
            usp >= USER_END) {
            user_crash_report(r, rec.code, rec.addr, "fault on a 16-bit stack with no flat stack to dispatch on");
            proc_terminate(p, rec.code);
            return;
        }
    }
    u32 sp = (usp - sizeof(struct ctx86) - sizeof(struct excrec) - 32) & ~15u;
    u32 ctx_addr = sp + 16;
    u32 rec_addr = ctx_addr + sizeof(struct ctx86);
    struct ctx86 *ctx = kmalloc(sizeof *ctx);
    if (!ctx) {
        proc_terminate(p, rec.code);
        return;
    }
    regs_to_context(r, ctx);
    int ok = copy_to_user(ctx_addr, ctx, sizeof *ctx);
    kfree(ctx);
    ok |= copy_to_user(rec_addr, &rec, sizeof rec);
    u32 frame[4] = { 0, rec_addr, ctx_addr, 0 };  /* return address, record, context */
    ok |= copy_to_user(sp, frame, sizeof frame);
    if (ok) {
        /* the stack itself is unusable: nothing can run a handler */
        user_crash_report(r, STATUS_STACK_OVERFLOW, rec.addr, "stack unusable for exception dispatch");
        proc_terminate(p, STATUS_STACK_OVERFLOW);
        return;
    }
    p->exc_depth++;
    r->useresp = sp;
    r->eip = p->exc_dispatcher;
    r->eflags &= ~(EFLAGS_TF | EFLAGS_DF);
    r->cs = SEL_UCODE;
    r->ss = SEL_UDATA;
    r->ds = r->es = r->gs = SEL_UDATA;
    r->fs = SEL_TEB;
}

void user_release_locks(struct thread *t)
{
    extern void user_thread_exit(struct thread * t);
    user_thread_exit(t);
}

u32 user_lock_addr;
u32 shell_pid;

/* a thread that dies holding the USER/GDI lock would freeze every GUI
 * program: release it on its behalf */
void user_thread_exit(struct thread *t)
{
    if (!user_lock_addr || !t->proc || t->proc->type != PROC_WIN32)
        return;
    /* the lock word is user memory: touch it only through the fault-safe copies */
    u32 lk[2];
    if (copy_from_user(lk, user_lock_addr, sizeof lk) < 0)
        return;
    if (lk[0] == t->tid) {
        klog(LOG_FAULT, "thread %u (%s) died holding the USER lock; lock released", t->tid, t->proc->name);
        u32 z = 0;
        copy_to_user(user_lock_addr + 4, &z, 4);    /* recursion */
        copy_to_user(user_lock_addr, &z, 4);        /* owner */
    }
}

/* called once the thread reads as ended: wake USER's input thread so the
 * dead thread's windows go at once */
void user_thread_gone(struct thread *t)
{
    if (!user_lock_addr || !t->proc || t->proc->type != PROC_WIN32)
        return;
    if (t->proc->subsystem == 2) {
        struct input_event e;
        memset(&e, 0, sizeof e);
        e.type = INF_IEV_THREADEXIT;
        e.dx = (int)t->tid;
        input_push(&e);
    }
}
__attribute__((weak)) void user_process_exit(struct process *p) { (void)p; }
__attribute__((weak)) void console_process_exit(struct process *p) { (void)p; }
__attribute__((weak)) void vm86_destroy(struct vm *vm) { (void)vm; }
