/*
 * Crash dumps. Everything here assumes the machine may be half broken, so it
 * never allocates, validates every pointer before following it, and writes to
 * the serial port first (the one output that cannot fail) before the screen and
 * the fault log.
 */
#include "kernel.h"
#include "proc.h"
#include "display.h"
#include "fs.h"

struct ksym { u32 addr; u32 name; };
extern const struct ksym ksym_table[] __attribute__((weak));
extern const u32 ksym_count __attribute__((weak));
extern const char ksym_strings[] __attribute__((weak));
extern char _kernel_start[], _text_end[];
const char *exception_name(int v);
void tss_get_main_state(u32 *out);

static volatile int panicking;

const char *ksym_lookup(u32 addr, u32 *offset)
{
    if (&ksym_count == NULL || !ksym_count)
        return NULL;
    if (addr < ksym_table[0].addr || addr >= (u32)_text_end)
        return NULL;
    u32 lo = 0, hi = ksym_count;
    while (hi - lo > 1) {
        u32 mid = (lo + hi) / 2;
        if (ksym_table[mid].addr <= addr)
            lo = mid;
        else
            hi = mid;
    }
    if (offset)
        *offset = addr - ksym_table[lo].addr;
    return ksym_strings + ksym_table[lo].name;
}

/* safe read of a kernel or user address through the current page tables */
static bool readable(u32 addr, u32 len)
{
    u32 cr3 = read_cr3();
    u32 *pd = PHYS2VIRT(cr3 & ~0xFFF);
    for (u32 a = addr & ~0xFFF; a < addr + len; a += 4096) {
        u32 pde = pd[a >> 22];
        if (!(pde & PTE_P))
            return false;
        if (pde & PTE_PS)
            continue;
        if ((pde & ~0xFFF) >= DIRECT_MAP_MAX)
            return false;
        u32 *pt = PHYS2VIRT(pde & ~0xFFF);
        if (!(pt[(a >> 12) & 1023] & PTE_P))
            return false;
        if (a + 4096 < a)
            break;
    }
    return true;
}

static void describe_addr(char *buf, size_t n, u32 a)
{
    u32 off;
    const char *s = ksym_lookup(a, &off);
    if (s) {
        snprintf(buf, n, "%s+0x%x", s, off);
        return;
    }
    if (current && current->proc && a < SHARED_END) {
        if (proc_describe_addr(current->proc, a, buf, n))
            return;
    }
    buf[0] = 0;
}

void stack_trace(int chan, u32 ebp, u32 eip, int maxdepth)
{
    char d[96];
    describe_addr(d, sizeof d, eip);
    klog(chan, "  #0  %08x  %s", eip, d);
    for (int i = 1; i < maxdepth && ebp; i++) {
        if ((ebp & 3) || !readable(ebp, 8)) {
            klog(chan, "  #%d  (frame pointer %08x not readable, walk stops)", i, ebp);
            break;
        }
        u32 ret = ((u32 *)ebp)[1];
        u32 next = ((u32 *)ebp)[0];
        if (!ret)
            break;
        describe_addr(d, sizeof d, ret);
        klog(chan, "  #%-2d %08x  %s  (frame %08x)", i, ret, d, ebp);
        if (next <= ebp && !(ebp < 0xC0000000 && next >= 0xC0000000))
            break;
        ebp = next;
    }
}

static void raw_stack(int chan, u32 esp, int dwords)
{
    char d[96];
    for (int i = 0; i < dwords; i += 4) {
        u32 a = esp + i * 4;
        if (!readable(a, 16)) {
            klog(chan, "  %08x: (unmapped)", a);
            break;
        }
        u32 *p = (u32 *)a;
        klog(chan, "  %08x: %08x %08x %08x %08x", a, p[0], p[1], p[2], p[3]);
        for (int k = 0; k < 4; k++) {
            describe_addr(d, sizeof d, p[k]);
            if (d[0])
                klog(chan, "            [+%02x] -> %s", (i + k) * 4, d);
        }
    }
}

static void decode_eflags(char *b, size_t n, u32 f)
{
    snprintf(b, n, "%s%s%s%s%s%s%s%s%s IOPL=%u", f & EFLAGS_CF ? "CF " : "", f & EFLAGS_ZF ? "ZF " : "",
             f & EFLAGS_SF ? "SF " : "", f & EFLAGS_OF ? "OF " : "", f & EFLAGS_IF ? "IF " : "",
             f & EFLAGS_DF ? "DF " : "", f & EFLAGS_TF ? "TF " : "", f & EFLAGS_VM ? "VM " : "",
             f & EFLAGS_VIF ? "VIF " : "", (f >> 12) & 3);
}

void crash_dump_regs(int chan, struct regs *r)
{
    char fl[96];
    decode_eflags(fl, sizeof fl, r->eflags);
    klog(chan, "  exception %u (%s) error code %08x", r->vector, exception_name(r->vector), r->err);
    if (r->vector == 14) {
        u32 cr2 = read_cr2();
        klog(chan, "  CR2=%08x: %s access, %s, %s mode%s", cr2, (r->err & 2) ? "write" : "read",
             (r->err & 1) ? "protection violation" : "page not present", (r->err & 4) ? "user" : "kernel",
             (r->err & 16) ? ", instruction fetch" : "");
    } else if (r->vector == 13 && r->err) {
        klog(chan, "  selector %04x (%s, index %u)", r->err & ~7, (r->err & 2) ? "IDT" : (r->err & 4) ? "LDT" : "GDT",
             r->err >> 3);
    }
    klog(chan, "  EAX=%08x EBX=%08x ECX=%08x EDX=%08x", r->eax, r->ebx, r->ecx, r->edx);
    klog(chan, "  ESI=%08x EDI=%08x EBP=%08x ESP=%08x", r->esi, r->edi, r->ebp,
         regs_from_user(r) ? r->useresp : (u32)&r->useresp);
    klog(chan, "  CS=%04x EIP=%08x EFLAGS=%08x [%s]", r->cs, r->eip, r->eflags, fl);
    if (regs_v86(r))
        klog(chan, "  V86 DS=%04x ES=%04x FS=%04x GS=%04x SS=%04x  linear CS:IP=%05x", r->v86_ds, r->v86_es,
             r->v86_fs, r->v86_gs, r->ss, (r->cs << 4) + (r->eip & 0xFFFF));
    else
        klog(chan, "  DS=%04x ES=%04x FS=%04x GS=%04x SS=%04x", r->ds, r->es, r->fs, r->gs,
             regs_from_user(r) ? r->ss : SEL_KDATA);
    klog(chan, "  CR0=%08x CR2=%08x CR3=%08x CR4=%08x", read_cr0(), read_cr2(), read_cr3(), read_cr4());
    u32 lin = regs_v86(r) ? (r->cs << 4) + (r->eip & 0xFFFF) : r->eip;
    if (readable(lin, 16)) {
        u8 *c = (u8 *)lin;
        klog(chan, "  code at EIP: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
             c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
    } else {
        klog(chan, "  code at EIP: (not mapped)");
    }
    if (current) {
        klog(chan, "  thread %u \"%s\" process %u \"%s\" state %d prio %d cpu %llu ms", current->tid, current->name,
             current->proc ? current->proc->pid : 0, current->proc ? current->proc->name : "kernel", current->state,
             current->prio, current->cpu_ms);
    }
    if (!regs_v86(r)) {
        klog(chan, "  call stack (frame-pointer walk):");
        stack_trace(chan, r->ebp, r->eip, 64);
        u32 esp = regs_from_user(r) ? r->useresp : (u32)&r->useresp;
        klog(chan, "  raw stack from ESP (256 bytes, code addresses annotated):");
        raw_stack(chan, esp, 64);
    } else {
        u32 ss_lin = (r->ss << 4) + (r->useresp & 0xFFFF);
        klog(chan, "  V86 stack at %05x:", ss_lin);
        raw_stack(chan, ss_lin, 16);
    }
}

static void dump_all_threads(int chan)
{
    struct list *it;
    klog(chan, "  all threads:");
    int n = 0;
    list_for_each(it, &all_threads) {
        struct thread *t = container_of(it, struct thread, all_link);
        if (++n > 128)
            break;
        klog(chan, "   tid %3u %-20s proc %-12s state %d prio %2d cpu %6llu ms switches %llu", t->tid, t->name,
             t->proc ? t->proc->name : "kernel", t->state, t->prio, t->cpu_ms, t->switches);
        if (t != current && t->esp && readable(t->esp, 20)) {
            u32 *sp = (u32 *)t->esp;
            /* context_switch frame: edi esi ebx ebp ret */
            stack_trace(chan, sp[3], sp[4], 12);
        }
    }
}

static void blue_screen(const char *title, const char *msg, struct regs *r)
{
    char buf[256];
    fbcon_panic_begin();
    fbcon_puts("\n  ");
    fbcon_puts(OS_NAME);
    fbcon_puts("\n\n  A fatal exception has occurred and the system has been halted to\n");
    fbcon_puts("  protect your data. A full crash dump with a deep stack trace was\n");
    fbcon_puts("  written to the serial port and to C:\\INFINITY\\LOGS\\FAULT.LOG.\n\n  ");
    fbcon_puts(title);
    fbcon_puts("\n  ");
    fbcon_puts(msg);
    fbcon_puts("\n\n");
    if (r) {
        snprintf(buf, sizeof buf, "  EIP=%08x  ESP=%08x  EBP=%08x  CR2=%08x  ERR=%08x\n", r->eip,
                 regs_from_user(r) ? r->useresp : (u32)&r->useresp, r->ebp, read_cr2(), r->err);
        fbcon_puts(buf);
        u32 ebp = r->ebp, eip = r->eip;
        for (int i = 0; i < 16; i++) {
            u32 off;
            const char *s = ksym_lookup(eip, &off);
            snprintf(buf, sizeof buf, "   %08x %s+0x%x\n", eip, s ? s : "?", s ? off : 0);
            fbcon_puts(buf);
            if (!ebp || !readable(ebp, 8))
                break;
            eip = ((u32 *)ebp)[1];
            ebp = ((u32 *)ebp)[0];
            if (!eip)
                break;
        }
    }
    fbcon_puts("\n  Press Ctrl+Alt+Del to restart your computer.\n");
}

static NORETURN void halt_forever(void)
{
    /* allow Ctrl+Alt+Del: poll the keyboard controller */
    int ctrl = 0, alt = 0;
    for (;;) {
        if (inb(0x64) & 1) {
            u8 sc = inb(0x60);
            if (sc == 0x1D) ctrl = 1;
            if (sc == 0x9D) ctrl = 0;
            if (sc == 0x38) alt = 1;
            if (sc == 0xB8) alt = 0;
            if (sc == 0x53 && ctrl && alt)
                reboot();
        }
    }
}

static void panic_common(struct regs *r, const char *fmt, va_list ap)
{
    char msg[256];
    cli();
    vsnprintf(msg, sizeof msg, fmt, ap);
    if (panicking++) {
        serial_puts("\n*** recursive panic: ");
        serial_puts(msg);
        serial_puts("\n");
        halt_forever();
    }
    log_screen_echo = 0;
    klog(LOG_FAULT, "******************************************************************");
    klog(LOG_FAULT, "*** KERNEL PANIC: %s", msg);
    klog(LOG_FAULT, "******************************************************************");
    if (r)
        crash_dump_regs(LOG_FAULT, r);
    else {
        u32 ebp;
        __asm__ volatile("mov %%ebp,%0" : "=r"(ebp));
        klog(LOG_FAULT, "  call stack:");
        stack_trace(LOG_FAULT, ebp, (u32)__builtin_return_address(0), 64);
    }
    dump_all_threads(LOG_FAULT);
    klog(LOG_FAULT, "  memory: %u of %u pages free, kernel heap %u bytes in use", pmm_free_pages(), pmm_total_pages(),
         heap_used());
    blue_screen("KERNEL PANIC", msg, r);
    /* best effort: get the dump onto the disk */
    fs_panic_flush();
}

NORETURN void panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    panic_common(NULL, fmt, ap);
    va_end(ap);
    halt_forever();
}

NORETURN void panic_regs(struct regs *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    panic_common(r, fmt, ap);
    va_end(ap);
    halt_forever();
}

/* runs as its own task with a fresh stack after a double fault */
void double_fault_task(void)
{
    u32 st[12];
    tss_get_main_state(st);
    struct regs r;
    memset(&r, 0, sizeof r);
    r.eip = st[0];
    r.useresp = st[1];
    r.ebp = st[2];
    r.eax = st[3];
    r.ebx = st[4];
    r.ecx = st[5];
    r.edx = st[6];
    r.esi = st[7];
    r.edi = st[8];
    r.eflags = st[9];
    r.cs = st[10];
    r.vector = 8;
    serial_puts("\n*** DOUBLE FAULT (probable kernel stack overflow) ***\n");
    klog(LOG_FAULT, "double fault: interrupted task EIP=%08x ESP=%08x EBP=%08x CR3=%08x", st[0], st[1], st[2], st[11]);
    if (current)
        klog(LOG_FAULT, "  thread %u \"%s\" kernel stack %08x-%08x", current->tid, current->name, current->kstack,
             current->kstack + current->kstack_size);
    panic_regs(&r, "Double fault (kernel stack overflow in thread %s)", current ? current->name : "?");
}
