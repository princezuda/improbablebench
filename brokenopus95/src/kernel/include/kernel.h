#ifndef INF_KERNEL_H
#define INF_KERNEL_H

#include "types.h"
#include "bootinfo.h"

#define OS_NAME "Infinity 95"
#define OS_VERSION "4.00.950"

/* ------------------------------------------------------------------ layout */
#define KERNEL_VBASE     0xC0000000u
#define DIRECT_MAP_MAX   0x20000000u      /* 512 MB of RAM direct-mapped */
#define VMALLOC_BASE     0xE0000000u
#define VMALLOC_END      0xEF000000u
#define DEVMAP_BASE      0xF0000000u
#define DEVMAP_END       0xFFC00000u
#define SHARED_BASE      0x80000000u      /* shared arena, same in every process */
#define SHARED_END       0xC0000000u
#define USER_END         0x80000000u
#define PHYS2VIRT(p)     ((void *)((u32)(p) + KERNEL_VBASE))
#define VIRT2PHYS(v)     ((u32)(v) - KERNEL_VBASE)
#define PAGE_SIZE        4096u

/* selectors */
#define SEL_KCODE   0x08
#define SEL_KDATA   0x10
#define SEL_UCODE   0x1B
#define SEL_UDATA   0x23
#define SEL_TSS     0x28
#define SEL_DFTSS   0x30
#define SEL_TEB     0x3B
#define SEL_LDT     0x40
#define SEL_KCODE16 0x48
#define SEL_KDATA16 0x50

/* ------------------------------------------------------------------ port io */
static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0,%1" ::"a"(v), "Nd"(p)); }
static inline void outw(u16 p, u16 v) { __asm__ volatile("outw %0,%1" ::"a"(v), "Nd"(p)); }
static inline void outl(u16 p, u32 v) { __asm__ volatile("outl %0,%1" ::"a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) { u8 v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline u16 inw(u16 p) { u16 v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline u32 inl(u16 p) { u32 v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void insw(u16 p, void *buf, u32 n) { __asm__ volatile("rep insw" : "+D"(buf), "+c"(n) : "d"(p) : "memory"); }
static inline void outsw(u16 p, const void *buf, u32 n) { __asm__ volatile("rep outsw" : "+S"(buf), "+c"(n) : "d"(p)); }
static inline void io_wait(void) { outb(0x80, 0); }
static inline void cli(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("sti" ::: "memory"); }
static inline void hlt(void) { __asm__ volatile("hlt"); }
static inline u32 read_eflags(void) { u32 f; __asm__ volatile("pushfl; popl %0" : "=r"(f)); return f; }
/* when interrupts last went off and back on, for the timer's judging of
 * late ticks (time.c): every irq_save that turns them off and every
 * irq_restore or sti_mark that turns them on notes the TSC */
extern u64 ifoff_tsc, ifon_tsc;
extern int ifoff_track;                 /* the CPU has a TSC to note it with */
static inline u64 rdtsc(void);
static inline u32 irq_save(void)
{
    u32 f = read_eflags();
    cli();
    if ((f & 0x200) && ifoff_track)
        ifoff_tsc = rdtsc();
    return f;
}
static inline void cli_mark(void) { irq_save(); }
static inline void sti_mark(void)
{
    if (ifoff_track)
        ifon_tsc = rdtsc();
    sti();
}
static inline void irq_restore(u32 f)
{
    if (f & 0x200)
        sti_mark();
}
static inline u32 read_cr0(void) { u32 v; __asm__ volatile("mov %%cr0,%0" : "=r"(v)); return v; }
static inline u32 read_cr2(void) { u32 v; __asm__ volatile("mov %%cr2,%0" : "=r"(v)); return v; }
static inline u32 read_cr3(void) { u32 v; __asm__ volatile("mov %%cr3,%0" : "=r"(v)); return v; }
static inline u32 read_cr4(void) { u32 v; __asm__ volatile("mov %%cr4,%0" : "=r"(v)); return v; }
static inline void write_cr0(u32 v) { __asm__ volatile("mov %0,%%cr0" ::"r"(v)); }
static inline void write_cr3(u32 v) { __asm__ volatile("mov %0,%%cr3" ::"r"(v) : "memory"); }
static inline void write_cr4(u32 v) { __asm__ volatile("mov %0,%%cr4" ::"r"(v)); }
static inline void invlpg(u32 a) { __asm__ volatile("invlpg (%0)" ::"r"(a) : "memory"); }
static inline u64 rdtsc(void) { u32 lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((u64)hi << 32) | lo; }
static inline void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d)
{ __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0)); }
static inline u32 xchg32(volatile u32 *p, u32 v) { __asm__ volatile("xchgl %0,%1" : "+r"(v), "+m"(*p) :: "memory"); return v; }
static inline u32 cmpxchg32(volatile u32 *p, u32 old, u32 nw)
{ u32 prev; __asm__ volatile("lock cmpxchgl %2,%1" : "=a"(prev), "+m"(*p) : "r"(nw), "0"(old) : "memory"); return prev; }
static inline u32 atomic_add(volatile u32 *p, u32 v)
{ __asm__ volatile("lock xaddl %0,%1" : "+r"(v), "+m"(*p) :: "memory"); return v; }
#define barrier() __asm__ volatile("" ::: "memory")

/* ------------------------------------------------------------------ lists */
struct list { struct list *next, *prev; };
#define LIST_INIT(l) { &(l), &(l) }
static inline void list_init(struct list *l) { l->next = l->prev = l; }
static inline bool list_empty(const struct list *l) { return l->next == l; }
static inline void list_add_tail(struct list *l, struct list *n)
{ n->prev = l->prev; n->next = l; l->prev->next = n; l->prev = n; }
static inline void list_add_head(struct list *l, struct list *n)
{ n->next = l->next; n->prev = l; l->next->prev = n; l->next = n; }
static inline void list_del(struct list *n)
{ n->prev->next = n->next; n->next->prev = n->prev; n->next = n->prev = n; }
#define list_for_each(it, head) for ((it) = (head)->next; (it) != (head); (it) = (it)->next)
#define list_for_each_safe(it, tmp, head) for ((it) = (head)->next, (tmp) = (it)->next; (it) != (head); (it) = (tmp), (tmp) = (it)->next)

/* ------------------------------------------------------------------ lib */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t n);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, size_t n);
size_t strlcpy(char *d, const char *s, size_t n);
size_t strlcat(char *d, const char *s, size_t n);
char *strcat(char *d, const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
int stricmp(const char *a, const char *b);
int strnicmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *stristr(const char *h, const char *n);
int toupper(int c);
int tolower(int c);
int isdigit(int c);
int isspace(int c);
int isalpha(int c);
int isalnum(int c);
int isxdigit(int c);
int islower(int c);
long strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
int atoi(const char *s);
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int snprintf(char *buf, size_t n, const char *fmt, ...);
int sprintf(char *buf, const char *fmt, ...);
u32 crc32(u32 crc, const void *data, size_t n);
u64 udiv64(u64 n, u64 d, u64 *rem);
size_t wcslen16(const wchar *s);
void utf16_to_ascii(char *dst, const wchar *src, size_t n);
void ascii_to_utf16(wchar *dst, const char *src, size_t n);

/* ------------------------------------------------------------------ logging */
enum { LOG_SYS = 0, LOG_FAULT = 1, LOG_DOS = 2, LOG_NET = 3, LOG_APP = 4, LOG_DRV = 5, LOG_NCHAN };
void log_init_early(void);
void klog(int chan, const char *fmt, ...);
void kvlog(int chan, const char *fmt, va_list ap);
void log_raw(int chan, const char *s);
void log_start_flusher(void);
void log_flush_now(void);
size_t log_snapshot(int chan, char *buf, size_t n);
extern volatile int log_screen_echo;
#define kprintf(...) klog(LOG_SYS, __VA_ARGS__)
void serial_putc(char c);
void serial_puts(const char *s);

/* ------------------------------------------------------------------ panic */
struct regs;
NORETURN void panic(const char *fmt, ...);
NORETURN void panic_regs(struct regs *r, const char *fmt, ...);
bool vmm_page_fault(struct regs *r);
void crash_dump_regs(int chan, struct regs *r);
void stack_trace(int chan, u32 ebp, u32 eip, int maxdepth);
const char *ksym_lookup(u32 addr, u32 *offset);
#define ASSERT(c) do { if (!(c)) panic("assertion failed: %s at %s:%d", #c, __FILE__, __LINE__); } while (0)

/* ------------------------------------------------------------------ cpu */
struct regs {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp0, ebx, edx, ecx, eax;
    u32 vector, err;
    u32 eip, cs, eflags;
    u32 useresp, ss;                    /* ring 3 / v86 only */
    u32 v86_es, v86_ds, v86_fs, v86_gs; /* v86 only */
};
#define EFLAGS_CF   0x0001
#define EFLAGS_PF   0x0004
#define EFLAGS_AF   0x0010
#define EFLAGS_ZF   0x0040
#define EFLAGS_SF   0x0080
#define EFLAGS_TF   0x0100
#define EFLAGS_IF   0x0200
#define EFLAGS_DF   0x0400
#define EFLAGS_OF   0x0800
#define EFLAGS_IOPL 0x3000
#define EFLAGS_NT   0x4000
#define EFLAGS_RF   0x10000
#define EFLAGS_VM   0x20000
#define EFLAGS_AC   0x40000
#define EFLAGS_VIF  0x80000
#define EFLAGS_VIP  0x100000
#define EFLAGS_ID   0x200000

static inline bool regs_from_user(struct regs *r) { return (r->eflags & EFLAGS_VM) || (r->cs & 3); }
static inline bool regs_v86(struct regs *r) { return (r->eflags & EFLAGS_VM) != 0; }

struct cpu_features {
    char vendor[13];
    char brand[49];
    u32 family, model, stepping;
    bool fpu, tsc, pse, pge, fxsr, sse, sse2, vme, apic, cmov, mmx, pae, nx;
    u64 tsc_hz;
};
extern struct cpu_features cpu;

void gdt_init(void);
void gdt_set_teb(u32 base);
void gdt_set_ldt(u32 base, u32 limit);
void tss_set_kstack(u32 esp0);
u32 *tss_iomap(void);
void idt_init(void);
typedef void (*isr_t)(struct regs *r);
void idt_set_handler(int vec, isr_t h);
void idt_set_gate(int vec, u32 handler, u16 sel, u8 flags);
void cpu_detect(void);
void fpu_init(void);
void fpu_save(void *area);
void fpu_restore(void *area);
extern u8 fpu_default_state[512];

/* ------------------------------------------------------------------ irq */
void pic_init(void);
void pic_mask(int irq);
void pic_unmask(int irq);
void pic_eoi(int irq);
u16 pic_get_isr(void);
typedef void (*irq_handler_t)(int irq, void *ctx);
int irq_register(int irq, irq_handler_t h, void *ctx, const char *name);
void irq_dispatch(struct regs *r);
extern volatile u32 irq_counts[16];
extern const char *irq_names[16];

/* ------------------------------------------------------------------ time */
#define TIMER_HZ 1000
void pit_init(void);
extern volatile u64 ticks;              /* milliseconds since boot */
u64 time_ms(void);
u64 time_us(void);
u64 time_pit(void);                     /* the same clock in 1.193182 MHz counts */
u64 time_deadline(u32 ms);
/* time the machine did not run: the timer interrupt came late (time.c) */
struct inf_stalls;
void time_stalls(struct inf_stalls *st);
extern u64 idle_hlt_tsc;                /* TSC as the idle loop last halted */
extern u64 irq_busy_tsc;                /* TSC spent in handlers of interrupts other than the timer's */
extern u64 irq_prev_ifoff;              /* ifoff_tsc as the interrupt being handled came */
void udelay(u32 us);
void mdelay(u32 ms);
void rtc_init(void);
struct datetime { u16 year; u8 month, day, hour, minute, second, dow; };
void rtc_read(struct datetime *dt);
void rtc_now(struct datetime *dt);      /* rtc at boot + elapsed */
u64 time_unix(void);
void unix_to_datetime(u64 t, struct datetime *dt);
u64 datetime_to_unix(const struct datetime *dt);

/* ------------------------------------------------------------------ memory */
void pmm_init(struct bootinfo *bi);
u32 pmm_alloc(void);                    /* returns physical address, 0 on failure */
u32 pmm_alloc_user(void);               /* the same for user memory: fails before the kernel reserve */
u32 pmm_alloc_contig(u32 pages, u32 align_pages, u32 max_phys);
void pmm_free(u32 phys);
void pmm_ref(u32 phys);
u32 pmm_refcount(u32 phys);
u32 pmm_free_pages(void);
u32 pmm_total_pages(void);
extern u32 phys_mem_top;

#define PTE_P    0x001
#define PTE_W    0x002
#define PTE_U    0x004
#define PTE_PWT  0x008
#define PTE_PCD  0x010
#define PTE_A    0x020
#define PTE_D    0x040
#define PTE_PS   0x080
#define PTE_G    0x100
#define PTE_COW  0x200                  /* software: copy on write */
#define PTE_LAZY 0x400                  /* software: demand page (not present) */
#define PTE_KEEP 0x800                  /* software: not owned (device/shared) */

struct aspace;
void vmm_init(void);
extern u32 *kernel_pd;
extern u32 kernel_pd_phys;
u32 *vmm_pte(u32 *pd, u32 va, bool create);
bool vmm_map(u32 *pd, u32 va, u32 pa, u32 flags);
void vmm_unmap(u32 *pd, u32 va, bool free_frame);
u32 vmm_translate(u32 *pd, u32 va);
void *vmalloc(u32 size);
void vfree(void *p);
void *ioremap(u32 phys, u32 size, bool wc);
void *kmap_temp(u32 phys, int slot);
u32 *vmm_new_pd(void);
void vmm_free_pd(u32 *pd, u32 pd_phys);
bool vmm_sync_kernel_pde(u32 va);

void heap_init(void);
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void kfree(void *p);
char *kstrdup(const char *s);
size_t heap_used(void);
void heap_check(void);

/* ------------------------------------------------------------------ threads */
struct process;
struct thread;
struct kobj;

enum thread_state { T_READY = 1, T_RUNNING, T_BLOCKED, T_SLEEPING, T_DEAD, T_SUSPENDED };

#define MAX_WAIT_OBJS 64
struct waiter {
    struct list link;                   /* on the object's waiter list */
    struct thread *t;
    struct kobj *obj;
    int index;
};

struct thread {
    u32 tid;
    char name[32];
    struct process *proc;
    int state;
    int prio, base_prio;
    u32 esp;                            /* saved kernel esp */
    u32 kstack, kstack_size;            /* base (lowest addr) */
    u32 esp0_pad;                       /* ring-0 stack top below kstack end: 16 while a DOS
                                         * machine runs protected mode (kernel/v86/dpmi.c) */
    struct regs *uregs;                 /* user trap frame (top of kstack) */
    u32 teb;                            /* user TEB address */
    u32 ustack;                         /* user stack reservation (freed when the thread ends) */
    u32 fs_base;
    u8 *fpu;                            /* 16-aligned 512 byte area */
    void *fpu_raw;
    struct list run_link;
    struct list all_link;
    struct list proc_link;
    struct list sleep_link;
    u64 wake_at;
    int quantum;
    u64 cpu_ms;
    u64 switches;
    /* waiting */
    struct waiter waiters[4];
    struct waiter *wv;                  /* waiter array in use */
    int nwait;
    bool wait_all;
    int wait_result;
    bool alertable;
    volatile int suspend_count;
    volatile bool terminate;
    struct kobj *kobj;                  /* waitable thread object */
    u32 exit_code;
    bool kernel_only;
    void (*kentry)(void *);
    void *karg;
    /* v86 */
    struct vm *vm;
    /* exception fixup */
    u32 fixup_eip;
    int in_syscall;
    u32 last_error;
    u32 msgq;                           /* USER message queue (opaque) */
    void *tls_kernel;
    struct list owned_mutexes;          /* mutex objects this thread owns (abandoned when it dies) */
    u64 ready_since;                    /* when it last joined a run queue (starvation boost) */
    u64 user_since;                     /* TSC when it last returned to user or V86 code (stall judging) */
    bool boosted;                       /* running at a boost priority until it leaves the CPU */
};

extern struct thread *current;
extern struct list all_threads;
void sched_init(void);
struct thread *thread_create_kernel(const char *name, void (*fn)(void *), void *arg, int prio);
struct thread *thread_create_user(struct process *p, u32 entry, u32 arg, u32 stack_top, int prio, bool suspended);
void thread_exit(u32 code) NORETURN;
void thread_kill(struct thread *t, u32 code);
void thread_yield(void);
void thread_sleep(u32 ms);
void thread_block(void);                /* current->state must be set */
void thread_wake(struct thread *t);
void thread_suspend(struct thread *t);
void thread_resume(struct thread *t);
void thread_boost_current(int prio);
void thread_set_prio(struct thread *t, int prio);
struct thread *thread_by_tid(u32 tid);
struct kobj *thread_kobj_ref(u32 tid);  /* the thread's object, referenced (NULL if none) */
void sched_tick(struct regs *r);
void schedule(void);
extern volatile int sched_need_resched;
extern volatile int preempt_count;
void sched_preempt_disable(void);
void sched_preempt_enable(void);
void context_switch(u32 *old_esp, u32 new_esp);
void ret_from_fork(void);
extern struct thread *idle_thread;

/* ------------------------------------------------------------------ objects */
enum kobj_type {
    KO_NONE, KO_EVENT, KO_MUTEX, KO_SEMAPHORE, KO_THREAD, KO_PROCESS, KO_FILE, KO_TIMER,
    KO_SECTION, KO_SOCKET, KO_FIND, KO_VM, KO_CHANGE, KO_PIPE, KO_CONSOLE, KO_REGKEY
};
struct kobj {
    int type;
    volatile int refs;
    char *name;
    struct list waiters;
    struct list named_link;
    int signaled;                       /* events: state, semaphores: count, mutex: 1 when free */
    bool manual_reset;
    struct thread *owner;               /* mutex */
    int recursion;
    int max_count;
    void *data;                         /* type specific */
    void (*destroy)(struct kobj *);
    bool abandoned;
    struct list owned_link;             /* mutex: on its owner's owned_mutexes */
};
extern volatile int kobj_live[128];      /* live objects by type (type & 127), for leak checks */
struct kobj *kobj_new(int type, size_t extra);
void kobj_ref(struct kobj *o);
void kobj_unref(struct kobj *o);
struct kobj *kobj_find_named(const char *name, int type);
void kobj_set_name(struct kobj *o, const char *name);
struct kobj *event_create(bool manual, bool initial);
void event_set(struct kobj *o);
void event_reset(struct kobj *o);
void event_pulse(struct kobj *o);
struct kobj *mutex_create(bool owned);
bool mutex_release(struct kobj *o);
struct kobj *semaphore_create(int initial, int max);
bool semaphore_release(struct kobj *o, int n, int *prev);
void kobj_signal(struct kobj *o);       /* wake eligible waiters */
#define WAIT_OBJECT_0   0
#define WAIT_ABANDONED  0x80
#define WAIT_TIMEOUT    0x102
#define WAIT_FAILED     0xFFFFFFFF
#define WAIT_IO_COMPLETION 0xC0
#define INFINITE 0xFFFFFFFF
u32 kwait(struct kobj **objs, int n, bool all, u32 timeout_ms);
u32 kwait_one(struct kobj *o, u32 timeout_ms);
u32 kwait_until(struct kobj **objs, int n, bool all, u64 until);

/* simple kernel-internal locks */
typedef struct { volatile u32 locked; u32 flags; } spinlock_t;
static inline void spin_lock(spinlock_t *l) { u32 f = irq_save(); l->flags = f; l->locked = 1; }
static inline void spin_unlock(spinlock_t *l) { l->locked = 0; irq_restore(l->flags); }
struct kmutex { struct kobj *m; };
struct kmutex_simple {
    struct thread *owner;
    int depth;
    struct list waiters;
    const char *name;
};
void kmutex_init(struct kmutex_simple *m, const char *name);
void kmutex_lock(struct kmutex_simple *m);
void kmutex_unlock(struct kmutex_simple *m);
struct waitq { struct list list; };
void waitq_init(struct waitq *q);
int waitq_wait(struct waitq *q, u32 timeout_ms);   /* 0 woken, 1 timeout */
void waitq_wake_all(struct waitq *q);
void waitq_wake_one(struct waitq *q);

/* ------------------------------------------------------------------ misc */
extern struct bootinfo *bootinfo;
void reboot(void) NORETURN;
void poweroff(void) NORETURN;
void kmain(u32 magic, u32 bi_phys);
extern volatile int system_state;       /* 0 boot, 1 running, 2 shutting down */

#endif
