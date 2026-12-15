#include "kernel.h"
#include "proc.h"
#include "v86.h"

struct idt_entry {
    u16 off_lo, sel;
    u8 zero, flags;
    u16 off_hi;
} PACKED;

static struct idt_entry idt[256] ALIGNED(8);
static isr_t handlers[256];
extern u32 isr_stub_table[256];

static const char *exc_names[32] = {
    "Divide error", "Debug", "NMI", "Breakpoint", "Overflow", "Bound range exceeded",
    "Invalid opcode", "Device not available", "Double fault", "Coprocessor segment overrun",
    "Invalid TSS", "Segment not present", "Stack fault", "General protection fault",
    "Page fault", "Reserved", "x87 floating point error", "Alignment check", "Machine check",
    "SIMD floating point error", "Virtualization", "Control protection", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor injection", "VMM communication",
    "Security", "Reserved",
};

const char *exception_name(int v) { return (v >= 0 && v < 32) ? exc_names[v] : "Interrupt"; }

void idt_set_gate(int vec, u32 handler, u16 sel, u8 flags)
{
    idt[vec].off_lo = handler & 0xFFFF;
    idt[vec].off_hi = handler >> 16;
    idt[vec].sel = sel;
    idt[vec].zero = 0;
    idt[vec].flags = flags;
}

void idt_set_handler(int vec, isr_t h) { handlers[vec] = h; }

void idt_init(void)
{
    for (int i = 0; i < 256; i++)
        idt_set_gate(i, isr_stub_table[i], SEL_KCODE, 0x8E);   /* ring 0 interrupt gate */
    idt_set_gate(3, isr_stub_table[3], SEL_KCODE, 0xEE);       /* int3 from ring 3 */
    idt_set_gate(4, isr_stub_table[4], SEL_KCODE, 0xEE);       /* into */
    idt_set_gate(0x2E, isr_stub_table[0x2E], SEL_KCODE, 0xEE); /* system call */
    /* double fault: task gate to a fresh stack so a blown kernel stack still dumps */
    idt[8].off_lo = 0;
    idt[8].off_hi = 0;
    idt[8].sel = SEL_DFTSS;
    idt[8].zero = 0;
    idt[8].flags = 0x85;
    struct { u16 limit; u32 base; } PACKED idtr = { sizeof idt - 1, (u32)idt };
    __asm__ volatile("lidt %0" ::"m"(idtr));
}

/* table of kernel instructions allowed to fault on user pointers */
struct fixup { u32 insn, fix; };
extern struct fixup __fixup_start[], __fixup_end[];

u32 fixup_count;
static bool try_fixup(struct regs *r)
{
    fixup_count++;
    for (struct fixup *f = __fixup_start; f < __fixup_end; f++) {
        if (f->insn == r->eip) {
            r->eip = f->fix;
            r->eax = (u32)-1;
            return true;
        }
    }
    if (current && current->fixup_eip) {
        r->eip = current->fixup_eip;
        current->fixup_eip = 0;
        r->eax = (u32)-1;
        return true;
    }
    return false;
}

static int in_exception;

static void kernel_exception(struct regs *r)
{
    if (try_fixup(r)) {
        /* a program feeding bad pointers would log this on every call */
        static u64 last;
        static u32 quiet;
        if (ticks - last >= 1000) {
            klog(LOG_FAULT, "fixup: kernel access fault at %08x recovered (vector %u, cr2 %08x)%s", r->eip,
                 r->vector, read_cr2(), quiet ? " (and more, not logged)" : "");
            last = ticks;
            quiet = 0;
        } else {
            quiet++;
        }
        return;
    }
    in_exception++;
    panic_regs(r, "%s in kernel mode", exception_name(r->vector));
}

void isr_dispatch(struct regs *r)
{
    u32 v = r->vector;
    bool user = regs_from_user(r);
    struct thread *t = current;
    /* for the timer's stall judging (time.c): interrupts went off as this
     * one came in (and when they last did before it), and how long a fault
     * in kernel code keeps them off */
    u64 entry = ifoff_track ? rdtsc() : 0, kfault = 0;
    irq_prev_ifoff = ifoff_tsc;
    ifoff_tsc = entry;
    if (!user && v < 32)
        kfault = entry;
    if (user && t) {
        t->uregs = r;
        if (t->vm)
            v86_enter_kernel();     /* the DOS machine's CPU time stops here */
    }

    if (v < 32) {
        if (v == 14) {
            if (vmm_page_fault(r))
                goto out;
        } else if (v == 7) {
            /* device not available: FPU state is eager, so just clear TS */
            __asm__ volatile("clts");
            goto out;
        }
        if (regs_v86(r) || (user && t && t->vm)) {
            v86_exception(r);       /* DOS machine, V86 or its DPMI client */
            goto out;
        }
        if (user) {
            user_exception(r);
            goto out;
        }
        kernel_exception(r);
        goto out;
    }
    if (v >= 48 && v < 64) {
        irq_dispatch(r);
        goto out;
    }
    if (v == 0x2E && user && t && t->vm) {
        v86_exception(r);           /* INT 2Eh from a DPMI client is its own */
        goto out;
    }
    if (handlers[v]) {
        handlers[v](r);
        goto out;
    }
    if (v == 0x2E) {
        syscall_dispatch(r);
        goto out;
    }
    if (regs_v86(r)) {
        v86_exception(r);
        goto out;
    }
    klog(LOG_FAULT, "unexpected interrupt %u at %04x:%08x", v, r->cs, r->eip);
    if (user)
        user_exception(r);
out:
    if (kfault)
        irq_busy_tsc += rdtsc() - kfault;
    if (user && t) {
        if (t->terminate || (t->proc && t->proc->killed))
            thread_exit(t->terminate ? t->exit_code : t->proc->exit_code);
        if (sched_need_resched && !preempt_count)
            schedule();
        if (regs_v86(r) || t->vm)
            v86_before_return(r);   /* V86, or a DPMI client in protected mode */
        else if (t->proc && t->proc->ldt)
            w16_check_return(r);    /* Win16: never iret into a stale LDT selector */
        cli_mark();
        if (ifoff_track)                /* back to code that cannot turn interrupts off (stall judging) */
            ifon_tsc = t->user_since = rdtsc();
    } else {
        if (sched_need_resched && !preempt_count && (r->eflags & EFLAGS_IF))
            schedule();
        if ((r->eflags & EFLAGS_IF) && ifoff_track)
            ifon_tsc = rdtsc();         /* the IRET turns them back on (stall judging) */
    }
}
