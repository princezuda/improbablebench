/*
 * Threads and the preemptive scheduler.
 *
 * 32 priority levels, round robin within a level, 20 ms quantum driven by the
 * 1 kHz PIT. The idle thread (priority 0) halts the CPU whenever the run
 * queue is empty, so the queue can drain and refill any number of times.
 * Waiting is on kernel objects (events, mutexes, semaphores, threads,
 * processes), with timeouts handled by a sorted sleep list.
 */
#include "kernel.h"
#include "proc.h"
#include "v86.h"

#define NPRIO 32
#define QUANTUM_MS 20
#define KSTACK_SIZE (16 * 1024)

struct thread *current;
struct thread *idle_thread;
struct list all_threads = LIST_INIT(all_threads);
static struct list runq[NPRIO];
static u32 runq_mask;
static struct list sleepers = LIST_INIT(sleepers);
static struct list zombies = LIST_INIT(zombies);
volatile int sched_need_resched;
volatile int preempt_count;
static u32 next_tid = 1;
static struct kobj *reaper_event;
static struct thread boot_thread;
static u8 boot_fpu[512 + 16];

void gdt_set_teb(u32 base);

static int threads_alive;
int thread_count_all(void) { return threads_alive; }

static void runq_add(struct thread *t)
{
    t->ready_since = ticks;
    list_add_tail(&runq[t->prio], &t->run_link);
    runq_mask |= 1u << t->prio;
}

static void runq_remove(struct thread *t)
{
    list_del(&t->run_link);
    if (list_empty(&runq[t->prio]))
        runq_mask &= ~(1u << t->prio);
}

static struct thread *runq_pick(void)
{
    if (!runq_mask)
        return idle_thread;
    int p = 31 - __builtin_clz(runq_mask);
    struct thread *t = container_of(runq[p].next, struct thread, run_link);
    runq_remove(t);
    return t;
}

static void sleep_add(struct thread *t)
{
    struct list *it;
    list_for_each(it, &sleepers) {
        struct thread *o = container_of(it, struct thread, sleep_link);
        if (o->wake_at > t->wake_at)
            break;
    }
    /* insert before it */
    t->sleep_link.next = it;
    t->sleep_link.prev = it->prev;
    it->prev->next = &t->sleep_link;
    it->prev = &t->sleep_link;
}

static void sleep_remove(struct thread *t)
{
    if (t->sleep_link.next != &t->sleep_link)
        list_del(&t->sleep_link);
}

void sched_preempt_disable(void) { preempt_count++; }
void sched_preempt_enable(void) { preempt_count--; }

static void switch_to(struct thread *next)
{
    struct thread *prev = current;
    if (prev == next) {
        prev->state = T_RUNNING;
        return;
    }
    if (prev->fpu)
        fpu_save(prev->fpu);
    current = next;
    next->state = T_RUNNING;
    next->switches++;
    next->quantum = QUANTUM_MS;
    tss_set_kstack(next->kstack + next->kstack_size - next->esp0_pad);
    u32 cr3 = next->proc && next->proc->pd_phys ? next->proc->pd_phys : kernel_pd_phys;
    if ((read_cr3() & ~0xFFF) != cr3)
        write_cr3(cr3);
    gdt_set_teb(next->fs_base);
    ldt_switch(next);           /* Win16: per-process LDT (kernel/win16/ldt.c) */
    if (next->fpu)
        fpu_restore(next->fpu);
    context_switch(&prev->esp, next->esp);
}

void schedule(void)
{
    u32 f = irq_save();
    sched_need_resched = 0;
    struct thread *prev = current;
    if (prev->boosted) {
        /* the starvation boost lasts for one turn on the CPU */
        prev->boosted = false;
        prev->prio = prev->base_prio;
    }
    if (prev->state == T_RUNNING && prev != idle_thread) {
        prev->state = T_READY;
        runq_add(prev);
    }
    struct thread *next = runq_pick();
    if (next == prev && prev->state == T_READY) {
        /* we were re-queued above and picked again */
        next->state = T_RUNNING;
    }
    switch_to(next);
    irq_restore(f);
}

void thread_yield(void)
{
    schedule();
}

/* Anti-starvation, as the NT balance set manager does it: a thread that
 * has been ready for STARVE_MS without getting the CPU (something at a
 * higher priority spins) runs one quantum at BOOST_PRIO. User threads top
 * out at 15, so a program spinning at THREAD_PRIORITY_TIME_CRITICAL cannot
 * shut out the window system's threads or anyone else for good. */
#define STARVE_MS 250
#define BOOST_PRIO 15
static void starvation_check(void)
{
    for (int p = 1; p < BOOST_PRIO; p++) {
        struct list *it, *tmp;
        list_for_each_safe(it, tmp, &runq[p]) {
            struct thread *s = container_of(it, struct thread, run_link);
            if (ticks - s->ready_since < STARVE_MS)
                continue;
            runq_remove(s);
            s->prio = BOOST_PRIO;
            s->boosted = true;
            list_add_tail(&runq[BOOST_PRIO], &s->run_link);
            runq_mask |= 1u << BOOST_PRIO;
            sched_need_resched = 1;
        }
    }
}

void sched_tick(struct regs *r)
{
    (void)r;
    struct thread *t = current;
    if (!t)
        return;
    /* ticks may advance by more than one per interrupt (TSC-paced clock) */
    static u64 last_starve_check;
    if (ticks - last_starve_check >= 50) {
        last_starve_check = ticks;
        if (runq_mask & ((1u << BOOST_PRIO) - 2))
            starvation_check();
    }
    t->cpu_ms++;
    if (t->proc)
        t->proc->cpu_ms++;
    if (--t->quantum <= 0)
        sched_need_resched = 1;
    /* wake sleepers whose time has come */
    while (!list_empty(&sleepers)) {
        struct thread *s = container_of(sleepers.next, struct thread, sleep_link);
        if (s->wake_at > ticks)
            break;
        list_del(&s->sleep_link);
        if (s->state == T_SLEEPING || s->state == T_BLOCKED) {
            s->wait_result = WAIT_TIMEOUT;
            s->state = T_READY;
            runq_add(s);
            if (s->prio > t->prio || (t->boosted && s->prio >= t->prio))
                sched_need_resched = 1;
        }
    }
    v86_timer_tick();
}

void thread_block(void)
{
    /* caller set current->state and holds interrupts disabled */
    schedule();
}

void thread_wake(struct thread *t)
{
    u32 f = irq_save();
    if (t->state == T_BLOCKED || t->state == T_SLEEPING) {
        sleep_remove(t);
        t->state = T_READY;
        runq_add(t);
        /* a thread on its starvation boost gives way to a real one of its level
         * (a time-critical multimedia timer must not wait out its quantum) */
        if (current && (t->prio > current->prio || (current->boosted && t->prio >= current->prio)))
            sched_need_resched = 1;
    }
    irq_restore(f);
}

void thread_sleep(u32 ms)
{
    if (ms == 0) {
        thread_yield();
        return;
    }
    u32 f = irq_save();
    current->wake_at = time_deadline(ms);
    current->state = T_SLEEPING;
    sleep_add(current);
    schedule();
    irq_restore(f);
}

static struct thread *thread_alloc(const char *name, int prio)
{
    struct thread *t = kzalloc(sizeof *t);
    if (!t)
        return NULL;
    t->kstack = (u32)vmalloc(KSTACK_SIZE);
    if (!t->kstack) {
        kfree(t);
        return NULL;
    }
    t->kstack_size = KSTACK_SIZE;
    t->fpu_raw = kmalloc(512 + 16);
    if (!t->fpu_raw) {
        vfree((void *)t->kstack);
        kfree(t);
        return NULL;
    }
    t->fpu = (u8 *)ALIGN_UP((u32)t->fpu_raw, 16);
    memcpy(t->fpu, fpu_default_state, 512);
    u32 f = irq_save();
    t->tid = next_tid++;
    irq_restore(f);
    strlcpy(t->name, name, sizeof t->name);
    t->prio = t->base_prio = prio;
    t->quantum = QUANTUM_MS;
    list_init(&t->run_link);
    list_init(&t->sleep_link);
    list_init(&t->proc_link);
    list_init(&t->owned_mutexes);
    t->kobj = kobj_new(KO_THREAD, 0);
    if (!t->kobj) {
        kfree(t->fpu_raw);
        vfree((void *)t->kstack);
        kfree(t);
        return NULL;
    }
    t->kobj->data = t;
    t->kobj->signaled = 0;
    f = irq_save();
    threads_alive++;
    irq_restore(f);
    return t;
}

static void kthread_start(void)
{
    sti_mark();
    current->kentry(current->karg);
    thread_exit(0);
}

struct thread *thread_create_kernel(const char *name, void (*fn)(void *), void *arg, int prio)
{
    struct thread *t = thread_alloc(name, prio);
    if (!t)
        return NULL;
    t->kernel_only = true;
    t->kentry = fn;
    t->karg = arg;
    t->proc = kernel_process;
    u32 *sp = (u32 *)(t->kstack + t->kstack_size);
    *--sp = 0;                      /* fake return for kthread_start */
    *--sp = (u32)kthread_start;
    *--sp = 0;                      /* ebp */
    *--sp = 0;                      /* ebx */
    *--sp = 0;                      /* esi */
    *--sp = 0;                      /* edi */
    t->esp = (u32)sp;
    u32 f = irq_save();
    list_add_tail(&all_threads, &t->all_link);
    if (kernel_process) {
        list_add_tail(&kernel_process->threads, &t->proc_link);
        kernel_process->nthreads++;
    }
    t->state = T_READY;
    runq_add(t);
    irq_restore(f);
    return t;
}

/* create a thread that starts in ring 3 (or V86 if v86_cs != 0) */
struct thread *thread_create_frame(struct process *p, const struct regs *frame, int prio, bool suspended,
                                   const char *name)
{
    struct thread *t = thread_alloc(name, prio);
    if (!t)
        return NULL;
    t->proc = p;
    u32 top = t->kstack + t->kstack_size;
    struct regs *r;
    if (frame->eflags & EFLAGS_VM)
        r = (struct regs *)(top - sizeof(struct regs));
    else
        r = (struct regs *)(top - (sizeof(struct regs) - 16));
    memcpy(r, frame, (frame->eflags & EFLAGS_VM) ? sizeof(struct regs) : sizeof(struct regs) - 16);
    t->uregs = r;
    u32 *sp = (u32 *)r;
    *--sp = (u32)ret_from_fork;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    t->esp = (u32)sp;
    u32 f = irq_save();
    list_add_tail(&all_threads, &t->all_link);
    list_add_tail(&p->threads, &t->proc_link);
    p->nthreads++;
    if (suspended) {
        t->suspend_count = 1;
        t->state = T_SUSPENDED;
    } else {
        t->state = T_READY;
        runq_add(t);
    }
    irq_restore(f);
    return t;
}

struct thread *thread_create_user(struct process *p, u32 entry, u32 arg, u32 stack_top, int prio, bool suspended)
{
    struct regs r;
    memset(&r, 0, sizeof r);
    r.cs = SEL_UCODE;
    r.ds = r.es = r.gs = SEL_UDATA;
    r.fs = SEL_TEB;
    r.ss = SEL_UDATA;
    r.useresp = stack_top;
    r.eip = entry;
    r.eax = arg;
    r.eflags = 0x202;
    return thread_create_frame(p, &r, prio, suspended, p->name);
}

void thread_suspend(struct thread *t)
{
    u32 f = irq_save();
    t->suspend_count++;
    if (t->state == T_READY) {
        runq_remove(t);
        t->state = T_SUSPENDED;
    } else if (t == current && t->state == T_RUNNING) {
        t->state = T_SUSPENDED;
        schedule();
    }
    irq_restore(f);
}

void thread_resume(struct thread *t)
{
    u32 f = irq_save();
    if (t->suspend_count > 0 && --t->suspend_count == 0 && t->state == T_SUSPENDED) {
        t->state = T_READY;
        runq_add(t);
    }
    irq_restore(f);
}

/* The running thread finished a wait it was timing (a DOS machine waking
 * just before the vertical retrace it polls for): it runs at prio until it
 * next leaves the CPU, as after a starvation boost, so a thread of its own
 * level that holds the CPU does not make it wait out that thread's quantum. */
void thread_boost_current(int prio)
{
    u32 f = irq_save();
    struct thread *t = current;
    if (t && t != idle_thread && prio > t->prio && prio < 16) {
        t->prio = prio;
        t->boosted = true;
    }
    irq_restore(f);
}

void thread_set_prio(struct thread *t, int prio)
{
    if (prio < 1)
        prio = 1;
    if (prio > 31)
        prio = 31;
    u32 f = irq_save();
    t->boosted = false;
    if (t->state == T_READY) {
        runq_remove(t);
        t->prio = prio;
        runq_add(t);
    } else {
        t->prio = prio;
    }
    t->base_prio = prio;
    irq_restore(f);
}

/* The thread list changes under preemption (a thread that exits moves to
 * the zombie list and the reaper frees it), so it is only ever walked with
 * interrupts off. thread_by_tid's result is for checks and for threads the
 * caller knows cannot go away (its own, or one it holds suspended);
 * everyone else takes the thread object with a reference. */
struct thread *thread_by_tid(u32 tid)
{
    struct list *it;
    struct thread *r = NULL;
    u32 f = irq_save();
    list_for_each(it, &all_threads) {
        struct thread *t = container_of(it, struct thread, all_link);
        if (t->tid == tid && t->state != T_DEAD) {
            r = t;
            break;
        }
    }
    irq_restore(f);
    return r;
}

struct kobj *thread_kobj_ref(u32 tid)
{
    u32 f = irq_save();
    struct thread *t = thread_by_tid(tid);
    struct kobj *o = t ? t->kobj : NULL;
    if (o)
        kobj_ref(o);
    irq_restore(f);
    return o;
}

void kobj_abandon_mutexes(struct thread *t);
void user_release_locks(struct thread *t);
void user_thread_gone(struct thread *t);

void thread_exit(u32 code)
{
    struct thread *t = current;
    cli();
    if (t == idle_thread)
        panic("idle thread tried to exit");
    t->exit_code = code;
    sti_mark();
    user_release_locks(t);
    kobj_abandon_mutexes(t);
    /* the user stack and TEB go with the thread (not only with the process) */
    if (t->proc && t->proc != kernel_process && t->proc->nthreads > 1) {
        if (t->ustack)
            vm_free(t->proc, t->ustack, 0, 0x8000);
        if (t->teb)
            vm_free(t->proc, t->teb, 0, 0x8000);
        t->ustack = 0;
        t->teb = 0;
    }
    if (t->vm)
        v86_thread_exit(t);
    cli();
    t->state = T_DEAD;
    t->kobj->max_count = (int)code;     /* exit code survives the thread */
    t->kobj->signaled = 1;
    kobj_signal(t->kobj);
    user_thread_gone(t);        /* now that it reads as ended, let USER clean up */
    struct process *p = t->proc;
    if (p) {
        list_del(&t->proc_link);
        p->nthreads--;
    }
    list_del(&t->all_link);
    list_add_tail(&zombies, &t->all_link);
    if (reaper_event)
        event_set(reaper_event);
    bool last = p && p != kernel_process && p->nthreads == 0;
    if (last) {
        p->exit_code = p->killed ? p->exit_code : code;
        p->exiting = true;
        event_set(reaper_event);
    }
    schedule();
    panic("dead thread %s was scheduled", t->name);
}

void thread_kill(struct thread *t, u32 code)
{
    if (t == current)
        thread_exit(code);
    u32 f = irq_save();
    if (t->state == T_DEAD) {
        irq_restore(f);
        return;
    }
    /* mark it; it dies the next time it would return to user mode */
    t->exit_code = code;
    t->terminate = true;
    if (t->state == T_READY)
        runq_remove(t);
    sleep_remove(t);
    /* a thread blocked in the kernel is woken so it can notice */
    t->state = T_READY;
    t->suspend_count = 0;
    runq_add(t);
    irq_restore(f);
}

static void reaper(void *arg)
{
    (void)arg;
    for (;;) {
        kwait_one(reaper_event, 1000);
        for (;;) {
            u32 f = irq_save();
            if (list_empty(&zombies)) {
                irq_restore(f);
                break;
            }
            struct thread *t = container_of(zombies.next, struct thread, all_link);
            list_del(&t->all_link);
            irq_restore(f);
            vfree((void *)t->kstack);
            kfree(t->fpu_raw);
            t->kobj->data = NULL;
            kobj_unref(t->kobj);
            kfree(t);
            f = irq_save();
            threads_alive--;
            irq_restore(f);
        }
        /* finished processes. proc_destroy blocks (files, window system,
         * address space), so no list position is kept across it: pick one
         * under the lock, destroy it, look again */
        for (;;) {
            struct process *victim = NULL;
            struct list *it;
            u32 f = irq_save();
            list_for_each(it, &all_processes) {
                struct process *p = container_of(it, struct process, all_link);
                if (p->exiting && p->nthreads == 0 && p != kernel_process && !p->destroying && p->pins <= 0) {
                    victim = p;
                    break;
                }
            }
            irq_restore(f);
            if (!victim)
                break;
            proc_destroy(victim);
        }
    }
}

void reaper_kick(void)
{
    if (reaper_event)
        event_set(reaper_event);
}

static void idle(void *arg)
{
    (void)arg;
    for (;;) {
        if (ifoff_track)
            idle_hlt_tsc = ifon_tsc = rdtsc();  /* interrupts are on from here (stall judging, time.c) */
        sti();
        hlt();
        if (runq_mask)
            schedule();
    }
}

void sched_init(void)
{
    for (int i = 0; i < NPRIO; i++)
        list_init(&runq[i]);
    /* the boot flow becomes the first thread */
    extern char boot_stack_bottom[];
    struct thread *b = &boot_thread;
    memset(b, 0, sizeof *b);
    b->tid = next_tid++;
    strcpy(b->name, "init");
    b->kstack = (u32)boot_stack_bottom;
    b->kstack_size = 16384;
    b->prio = b->base_prio = 16;
    b->state = T_RUNNING;
    b->quantum = QUANTUM_MS;
    b->fpu = (u8 *)ALIGN_UP((u32)boot_fpu, 16);
    memcpy(b->fpu, fpu_default_state, 512);
    list_init(&b->run_link);
    list_init(&b->sleep_link);
    list_init(&b->proc_link);
    list_init(&b->owned_mutexes);
    b->kobj = kobj_new(KO_THREAD, 0);
    b->kobj->data = b;
    list_add_tail(&all_threads, &b->all_link);
    current = b;
    tss_set_kstack(b->kstack + b->kstack_size);

    idle_thread = thread_alloc("idle", 0);
    idle_thread->kernel_only = true;
    idle_thread->kentry = idle;
    u32 *sp = (u32 *)(idle_thread->kstack + idle_thread->kstack_size);
    *--sp = 0;
    *--sp = (u32)kthread_start;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    idle_thread->esp = (u32)sp;
    idle_thread->state = T_READY;
    list_add_tail(&all_threads, &idle_thread->all_link);

    reaper_event = event_create(false, false);
    thread_create_kernel("reaper", reaper, NULL, 20);
}

/* ------------------------------------------------------------------ objects */
static struct list named_objects = LIST_INIT(named_objects);
volatile int kobj_live[128];

struct kobj *kobj_new(int type, size_t extra)
{
    struct kobj *o = kzalloc(sizeof *o + extra);
    if (!o)
        return NULL;
    o->type = type;
    o->refs = 1;
    list_init(&o->waiters);
    list_init(&o->named_link);
    list_init(&o->owned_link);
    u32 f = irq_save();
    kobj_live[type & 127]++;
    irq_restore(f);
    if (extra)
        o->data = o + 1;
    return o;
}

void kobj_ref(struct kobj *o)
{
    if (o)
        atomic_add((volatile u32 *)&o->refs, 1);
}

void kobj_unref(struct kobj *o)
{
    if (!o)
        return;
    u32 f = irq_save();
    int r = --o->refs;
    if (r == 0) {
        if (o->named_link.next != &o->named_link)
            list_del(&o->named_link);
        if (o->owned_link.next != &o->owned_link) {
            list_del(&o->owned_link);     /* freed while owned: its owner no longer holds it */
            list_init(&o->owned_link);
        }
        kobj_live[o->type & 127]--;
        irq_restore(f);
        if (o->destroy)
            o->destroy(o);
        kfree(o->name);
        kfree(o);
        return;
    }
    if (r < 0)
        klog(LOG_FAULT, "kobj %p type %d over-released (caller %p)", o, o->type, __builtin_return_address(0));
    irq_restore(f);
}

int kobj_named_count(void)
{
    int n = 0;
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &named_objects) n++;
    irq_restore(f);
    return n;
}

void kobj_set_name(struct kobj *o, const char *name)
{
    if (!name || !*name)
        return;
    o->name = kstrdup(name);
    u32 f = irq_save();
    list_add_tail(&named_objects, &o->named_link);
    irq_restore(f);
}

struct kobj *kobj_find_named(const char *name, int type)
{
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &named_objects) {
        struct kobj *o = container_of(it, struct kobj, named_link);
        if (o->name && !stricmp(o->name, name) && (type < 0 || o->type == type)) {
            kobj_ref(o);
            irq_restore(f);
            return o;
        }
    }
    irq_restore(f);
    return NULL;
}

void kobj_signal(struct kobj *o)
{
    struct list *it, *tmp;
    u32 f = irq_save();
    list_for_each_safe(it, tmp, &o->waiters) {
        struct waiter *w = container_of(it, struct waiter, link);
        thread_wake(w->t);
    }
    irq_restore(f);
}

struct kobj *event_create(bool manual, bool initial)
{
    struct kobj *o = kobj_new(KO_EVENT, 0);
    if (o) {
        o->manual_reset = manual;
        o->signaled = initial;
    }
    return o;
}

void event_set(struct kobj *o)
{
    u32 f = irq_save();
    o->signaled = 1;
    kobj_signal(o);
    irq_restore(f);
}

void event_reset(struct kobj *o) { o->signaled = 0; }

void event_pulse(struct kobj *o)
{
    u32 f = irq_save();
    o->signaled = 1;
    kobj_signal(o);
    /* waiters re-check after we return; pulse leaves it reset for everyone
     * who is not already runnable */
    irq_restore(f);
}

struct kobj *mutex_create(bool owned)
{
    struct kobj *o = kobj_new(KO_MUTEX, 0);
    if (o && owned) {
        u32 f = irq_save();
        o->owner = current;
        o->recursion = 1;
        list_add_tail(&current->owned_mutexes, &o->owned_link);
        irq_restore(f);
    }
    return o;
}

bool mutex_release(struct kobj *o)
{
    u32 f = irq_save();
    if (o->owner != current) {
        irq_restore(f);
        return false;
    }
    if (--o->recursion == 0) {
        o->owner = NULL;
        list_del(&o->owned_link);
        list_init(&o->owned_link);
        kobj_signal(o);
    }
    irq_restore(f);
    return true;
}

struct kobj *semaphore_create(int initial, int max)
{
    struct kobj *o = kobj_new(KO_SEMAPHORE, 0);
    if (o) {
        o->signaled = initial;
        o->max_count = max;
    }
    return o;
}

bool semaphore_release(struct kobj *o, int n, int *prev)
{
    u32 f = irq_save();
    if (prev)
        *prev = o->signaled;
    if (n <= 0 || n > o->max_count || o->signaled > o->max_count - n) {
        irq_restore(f);
        return false;
    }
    o->signaled += n;
    kobj_signal(o);
    irq_restore(f);
    return true;
}

/* all mutexes owned by a dying thread become abandoned, named or not
 * (the next waiter gets WAIT_ABANDONED instead of waiting forever) */
void kobj_abandon_mutexes(struct thread *t)
{
    u32 f = irq_save();
    while (!list_empty(&t->owned_mutexes)) {
        struct kobj *o = container_of(t->owned_mutexes.next, struct kobj, owned_link);
        list_del(&o->owned_link);
        list_init(&o->owned_link);
        o->owner = NULL;
        o->recursion = 0;
        o->abandoned = true;
        kobj_signal(o);
    }
    irq_restore(f);
}

static bool obj_ready(struct kobj *o)
{
    switch (o->type) {
    case KO_MUTEX:
        return o->owner == NULL || o->owner == current;
    case KO_SEMAPHORE:
        return o->signaled > 0;
    default:
        return o->signaled != 0;
    }
}

static bool obj_acquire(struct kobj *o)
{
    bool abandoned = false;
    switch (o->type) {
    case KO_MUTEX:
        if (o->owner != current) {
            o->owner = current;
            o->recursion = 0;
            list_del(&o->owned_link);
            list_add_tail(&current->owned_mutexes, &o->owned_link);
        }
        o->recursion++;
        abandoned = o->abandoned;
        o->abandoned = false;
        break;
    case KO_SEMAPHORE:
        o->signaled--;
        break;
    case KO_EVENT:
    case KO_TIMER:
        if (!o->manual_reset)
            o->signaled = 0;
        break;
    default:
        break;
    }
    return abandoned;
}

/* deadline: the value of ticks at which the wait times out (0: never); poll: do not block at all */
static u32 kwait_deadline(struct kobj **objs, int n, bool all, u64 deadline, bool poll);

u32 kwait(struct kobj **objs, int n, bool all, u32 timeout_ms)
{
    return kwait_deadline(objs, n, all, timeout_ms == INFINITE ? 0 : time_deadline(timeout_ms), timeout_ms == 0);
}

/* until ticks (the millisecond clock) reaches `until`: a periodic timer's next due time, exactly */
u32 kwait_until(struct kobj **objs, int n, bool all, u64 until)
{
    u64 now = time_ms();
    return kwait_deadline(objs, n, all, until > now ? until : now, until <= now);
}

static u32 kwait_deadline(struct kobj **objs, int n, bool all, u64 deadline, bool poll)
{
    if (n <= 0 || n > MAX_WAIT_OBJS)
        return WAIT_FAILED;
    struct waiter local[4];
    struct waiter *w = n <= 4 ? local : kmalloc(sizeof(struct waiter) * n);
    if (!w)
        return WAIT_FAILED;
    u32 timeout_ms = poll ? 0 : 1;
    u32 result = WAIT_TIMEOUT;
    u32 f = irq_save();
    for (;;) {
        if (all) {
            int k;
            for (k = 0; k < n; k++)
                if (!obj_ready(objs[k]))
                    break;
            if (k == n) {
                bool ab = false;
                for (k = 0; k < n; k++)
                    ab |= obj_acquire(objs[k]);
                result = ab ? WAIT_ABANDONED : WAIT_OBJECT_0;
                break;
            }
        } else {
            int k;
            for (k = 0; k < n; k++)
                if (obj_ready(objs[k]))
                    break;
            if (k < n) {
                bool ab = obj_acquire(objs[k]);
                result = (ab ? WAIT_ABANDONED : WAIT_OBJECT_0) + k;
                break;
            }
        }
        if (timeout_ms == 0 || (deadline && ticks >= deadline)) {
            result = WAIT_TIMEOUT;
            break;
        }
        if (!current->kernel_only && (current->terminate || (current->proc && current->proc->killed))) {
            result = WAIT_FAILED;       /* TerminateThread / TerminateProcess: let it die */
            break;
        }
        for (int k = 0; k < n; k++) {
            w[k].t = current;
            w[k].obj = objs[k];
            w[k].index = k;
            list_add_tail(&objs[k]->waiters, &w[k].link);
        }
        current->wait_result = 0;
        if (deadline) {
            current->wake_at = deadline;
            current->state = T_BLOCKED;
            sleep_add(current);
        } else {
            current->state = T_BLOCKED;
        }
        schedule();
        for (int k = 0; k < n; k++)
            list_del(&w[k].link);
        sleep_remove(current);
    }
    irq_restore(f);
    if (w != local)
        kfree(w);
    return result;
}

u32 kwait_one(struct kobj *o, u32 timeout_ms) { return kwait(&o, 1, false, timeout_ms); }

/* ------------------------------------------------------------------ simple locks */
void kmutex_init(struct kmutex_simple *m, const char *name)
{
    m->owner = NULL;
    m->depth = 0;
    list_init(&m->waiters);
    m->name = name;
}

struct kmwait { struct list link; struct thread *t; };

void kmutex_lock(struct kmutex_simple *m)
{
    if (!current)
        return;
    u32 f = irq_save();
    if (!m->waiters.next)
        list_init(&m->waiters);
    while (m->owner && m->owner != current) {
        if (m->owner->state == T_DEAD) {
            klog(LOG_FAULT, "kmutex %s: owner %s died holding it, recovered", m->name ? m->name : "?",
                 m->owner->name);
            m->owner = NULL;
            m->depth = 0;
            break;
        }
        struct kmwait w = { .t = current };
        list_add_tail(&m->waiters, &w.link);
        current->state = T_BLOCKED;
        /* bounded wait so a lost wakeup can never hang the system */
        current->wake_at = ticks + 2000;
        sleep_add(current);
        schedule();
        sleep_remove(current);
        list_del(&w.link);
    }
    m->owner = current;
    m->depth++;
    irq_restore(f);
}

void kmutex_unlock(struct kmutex_simple *m)
{
    if (!current)
        return;
    u32 f = irq_save();
    if (m->owner != current) {
        irq_restore(f);
        klog(LOG_FAULT, "kmutex %s: unlock by non-owner %s (caller %p)", m->name ? m->name : "?", current->name,
             __builtin_return_address(0));
        return;
    }
    if (--m->depth == 0) {
        m->owner = NULL;
        if (!list_empty(&m->waiters)) {
            struct kmwait *w = container_of(m->waiters.next, struct kmwait, link);
            thread_wake(w->t);
        }
    }
    irq_restore(f);
}

void waitq_init(struct waitq *q) { list_init(&q->list); }

int waitq_wait(struct waitq *q, u32 timeout_ms)
{
    u32 f = irq_save();
    struct kmwait w = { .t = current };
    list_add_tail(&q->list, &w.link);
    current->wait_result = 0;
    current->state = T_BLOCKED;
    if (timeout_ms != INFINITE) {
        current->wake_at = time_deadline(timeout_ms);
        sleep_add(current);
    }
    schedule();
    sleep_remove(current);
    list_del(&w.link);
    int r = current->wait_result == WAIT_TIMEOUT ? 1 : 0;
    irq_restore(f);
    return r;
}

void waitq_wake_all(struct waitq *q)
{
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &q->list) {
        struct kmwait *w = container_of(it, struct kmwait, link);
        thread_wake(w->t);
    }
    irq_restore(f);
}

void waitq_wake_one(struct waitq *q)
{
    u32 f = irq_save();
    if (!list_empty(&q->list)) {
        struct kmwait *w = container_of(q->list.next, struct kmwait, link);
        thread_wake(w->t);
    }
    irq_restore(f);
}
