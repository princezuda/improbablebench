/*
 * System call dispatcher. int 0x2E, EAX = number, EDX -> arguments on the
 * caller's stack. Every pointer from user mode is copied through the
 * fault-safe copy routines, so a garbage pointer yields an error code and
 * never a kernel fault.
 */
#include "kernel.h"
#include "proc.h"
#include "fs.h"
#include "infsys.h"
#include "display.h"
#include "input.h"
#include "devices.h"

#define ARG(i) (a[i])
#define E(x) ((u32)-(x))
#define SYSERRV(v) ((u32)(v) >= 0xFFFF0000u)    /* a -Win32 error code, not a handle */

struct kfile_obj { struct file *f; };
struct kfind_obj { struct vfs_dir d; };
int vm_write_remote(struct process *p, u32 va, const void *src, u32 n);
int vm_read_remote(struct process *p, u32 va, void *dst, u32 n);

static void file_destroy(struct kobj *o)
{
    struct kfile_obj *fo = o->data;
    if (fo->f)
        vfs_close(fo->f);
}

static struct file *get_file(u32 h, struct kobj **op)
{
    struct kobj *o = handle_get(current->proc, h, KO_FILE);
    if (!o)
        return NULL;
    *op = o;
    return ((struct kfile_obj *)o->data)->f;
}

static int user_path(u32 up, char *out)
{
    char tmp[MAX_PATH];
    if (strncpy_from_user(tmp, up, sizeof tmp) < 0)
        return -ERROR_INVALID_PARAMETER;
    struct process *p = current->proc;
    return vfs_normalize(tmp, p->curdir[0] ? p->curdir : "C:\\", out);
}

static void stat_to_user(struct vfs_stat *st, struct inf_stat *u)
{
    memset(u, 0, sizeof *u);
    u->size_lo = st->size;
    u->attr = st->attr;
    u->wdate = st->wdate;
    u->wtime = st->wtime;
    u->cdate = st->cdate;
    u->ctime = st->ctime;
    u->adate = st->adate;
    strlcpy(u->name, st->name, sizeof u->name);
    strlcpy(u->short_name, st->short_name, sizeof u->short_name);
}

/* keep the kernel's copy of the current directory in step with kernel32 */
static void refresh_cwd(void)
{
    struct process *p = current->proc;
    if (p->peb) {
        char cw[MAX_PATH];
        if (strncpy_from_user(cw, INF_PEB_ADDR + offsetof(struct inf_peb, cwd_buf), sizeof cw) >= 0 && cw[0])
            strlcpy(p->curdir, cw, sizeof p->curdir);
    }
}

/* a handle for an object the caller holds one reference to: the reference
 * goes to the table, or is dropped when the table is full (the object is
 * not leaked with nobody able to close it) */
static u32 give_handle(struct process *p, struct kobj *o, u32 access)
{
    if (!o)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    u32 h = handle_alloc(p, o, access);
    if (!h) {
        kobj_unref(o);
        return E(ERROR_NO_SYSTEM_RESOURCES);
    }
    return h;
}

/* threads user mode may not touch through a handle: the kernel's own */
static bool thread_off_limits(struct thread *t)
{
    return !t || t->kernel_only || !t->proc || t->proc == kernel_process || t->proc->type == PROC_KERNEL;
}

/* OutputDebugString and first-chance exceptions from one process may not
 * flood the log (every line also goes out of the serial port): a burst of
 * 512 lines, then 200 a second; what is dropped is counted and reported */
bool log_rate_ok(struct process *p)
{
    static u32 pid_slot[16], tokens[16], dropped[16];
    static u64 refill[16];
    if (!p)
        return true;
    u32 f = irq_save();
    int i = (p->pid / 4) & 15;
    if (pid_slot[i] != p->pid) {
        pid_slot[i] = p->pid;
        tokens[i] = 512;
        refill[i] = ticks;
        dropped[i] = 0;
    }
    u64 el = ticks - refill[i];
    if (el >= 5) {
        tokens[i] = MIN(tokens[i] + (u32)(el / 5), 512u);
        refill[i] = ticks;
    }
    bool ok = tokens[i] > 0;
    u32 lost = 0;
    if (ok) {
        tokens[i]--;
        lost = dropped[i];
        dropped[i] = 0;
    } else {
        dropped[i]++;
    }
    irq_restore(f);
    if (lost)
        klog(LOG_APP, "[%s] (%u log lines dropped: too many too fast)", p->name, lost);
    return ok;
}

/* ------------------------------------------------------------------ futex */
struct addrwait {
    struct list link;
    u32 key;
    struct process *proc;
    struct thread *t;
    struct kobj *ev;
    bool woken;
};
static struct list addr_waiters = LIST_INIT(addr_waiters);

static u32 sys_wait_address(u32 addr, u32 expected, u32 timeout)
{
    u32 f = irq_save();
    u32 v;
    if (copy_from_user(&v, addr, 4) < 0) {
        irq_restore(f);
        return E(ERROR_INVALID_PARAMETER);
    }
    if (v != expected) {
        irq_restore(f);
        return 0;
    }
    struct kobj *dummy = event_create(false, false);
    struct addrwait w = { .key = addr, .proc = addr >= SHARED_BASE ? NULL : current->proc, .t = current, .ev = dummy };
    list_add_tail(&addr_waiters, &w.link);
    irq_restore(f);
    /* sleep in bounded slices so a lost wake can never hang a thread */
    u64 end = timeout == INFINITE ? 0 : ticks + timeout;
    while (!w.woken) {
        u32 slice = 50;
        if (end) {
            if (ticks >= end)
                break;
            slice = MIN((u32)(end - ticks), 50u);
        }
        kwait_one(dummy, slice);
        u32 cur;
        if (copy_from_user(&cur, addr, 4) < 0 || cur != expected)
            break;
        if (current->proc->killed || current->terminate)
            break;
    }
    f = irq_save();
    list_del(&w.link);
    irq_restore(f);
    kobj_unref(dummy);
    return w.woken ? 0 : WAIT_TIMEOUT;
}

static u32 sys_wake_address(u32 addr, u32 count)
{
    u32 n = 0;
    u32 f = irq_save();
    struct list *it;
    list_for_each(it, &addr_waiters) {
        struct addrwait *w = container_of(it, struct addrwait, link);
        if (w->key == addr && (w->proc == NULL || w->proc == current->proc) && !w->woken) {
            w->woken = true;
            if (w->ev)
                event_set(w->ev);
            else
                thread_wake(w->t);
            if (++n >= count)
                break;
        }
    }
    irq_restore(f);
    return n;
}

/* wait for kernel objects OR a wake on a futex word (MsgWaitForMultipleObjects:
 * the message queue's wake counter lives in shared memory). Returns the
 * object index, n when the address was woken or had already changed. */
static u32 sys_wait_objects_or_address(struct kobj **objs, u32 n, bool all, u32 timeout, u32 addr, u32 expected)
{
    u32 f = irq_save();
    u32 v;
    if (copy_from_user(&v, addr, 4) < 0) {
        irq_restore(f);
        return WAIT_FAILED;
    }
    if (v != expected) {
        irq_restore(f);
        return n;
    }
    struct kobj *ev = event_create(true, false);
    struct addrwait w = { .key = addr, .proc = addr >= SHARED_BASE ? NULL : current->proc, .t = current, .ev = ev };
    list_add_tail(&addr_waiters, &w.link);
    irq_restore(f);
    objs[n] = ev;
    u32 r;
    if (all) {
        /* wait-all on the objects, but return early on a queue wake */
        u64 end = timeout == INFINITE ? 0 : ticks + timeout;
        for (;;) {
            r = kwait(objs, n, true, 20);
            if (r != WAIT_TIMEOUT)
                break;
            if (w.woken) {
                r = n;
                break;
            }
            if (end && ticks >= end) {
                r = WAIT_TIMEOUT;
                break;
            }
            if (current->proc->killed || current->terminate) {
                r = WAIT_FAILED;
                break;
            }
        }
    } else {
        r = kwait(objs, n + 1, false, timeout);
    }
    f = irq_save();
    list_del(&w.link);
    irq_restore(f);
    kobj_unref(ev);
    return r;
}

/* ------------------------------------------------------------------ timers */
struct ktimer {
    struct kobj *obj;
    u64 due;
    u32 period;
    bool active;
    struct list link;
};
static struct list timers = LIST_INIT(timers);
static struct thread *timer_thread;

static void timer_destroy(struct kobj *o)
{
    struct ktimer *t = o->data;
    u32 f = irq_save();
    if (t->active)
        list_del(&t->link);
    irq_restore(f);
}

static void timer_loop(void *arg)
{
    (void)arg;
    for (;;) {
        thread_sleep(5);
        u32 f = irq_save();
        struct list *it, *tmp;
        list_for_each_safe(it, tmp, &timers) {
            struct ktimer *t = container_of(it, struct ktimer, link);
            if (ticks >= t->due) {
                t->obj->signaled = 1;
                kobj_signal(t->obj);
                if (t->period)
                    t->due += t->period;
                else {
                    t->active = false;
                    list_del(&t->link);
                }
            }
        }
        irq_restore(f);
    }
}

/* ------------------------------------------------------------------ weak hooks */
#define WEAKFN(name, ...) __attribute__((weak)) u32 name(__VA_ARGS__) { return E(ERROR_CALL_NOT_IMPLEMENTED); }
WEAKFN(sys_registry, u32 n, u32 *a)
WEAKFN(sys_sound, u32 n, u32 *a)
WEAKFN(sys_net, u32 n, u32 *a)
WEAKFN(sys_vm86, u32 n, u32 *a)
WEAKFN(sys_console, u32 n, u32 *a)
WEAKFN(sys_pipe, u32 n, u32 *a)
WEAKFN(sys_win16, u32 n, u32 *a)        /* Win16: kernel/win16/ldt.c */
WEAKFN(sys_cdrom, u32 n, u32 *a)
WEAKFN(sys_floppy, u32 n, u32 *a)      /* floppy drives: kernel/drivers/floppy.c */
WEAKFN(sys_joystick, u32 n, u32 *a)    /* game controllers: kernel/drivers/joystick.c */

/* ------------------------------------------------------------------ statistics */
__attribute__((weak)) int sock_count(void) { return 0; }
static void kstats_fill(struct inf_kstats *k)
{
    extern u32 vmalloc_used_pages, fixup_count;
    extern u32 heap_corruptions(void);
    extern void vm_shared_stats(u32 * regions, u32 * pages);
    memset(k, 0, sizeof *k);
    k->size = sizeof *k;
    k->pages_total = pmm_total_pages();
    k->pages_free = pmm_free_pages();
    k->heap_bytes = heap_used();
    k->vmalloc_pages = vmalloc_used_pages;
    k->commit_pages = vm_commit_pages;
    k->commit_limit = vm_commit_limit;
    k->commit_peak = vm_commit_peak;
    k->threads = thread_count_all();
    u32 f = irq_save();
    struct list *it;
    list_for_each(it, &all_processes) {
        struct process *q = container_of(it, struct process, all_link);
        k->procs++;
        for (int i = 0; i < q->nhandles; i++)
            if (q->handles[i].obj)
                k->handles++;
    }
    for (int i = 0; i < 128; i++) {
        if (i < 16)
            k->obj_by_type[i] = kobj_live[i];
        else
            k->other_objects += kobj_live[i];
        k->objects += kobj_live[i];
    }
    irq_restore(f);
    extern int kobj_named_count(void);
    k->named_objects = kobj_named_count();
    k->sockets = sock_count();
    vm_shared_stats(&k->shared_regions, &k->shared_pages);
    k->uptime_ms = (u32)ticks;
    k->fixups = fixup_count;
    k->heap_corruptions = heap_corruptions();
}

/* ------------------------------------------------------------------ dispatcher */
static const u8 nargs_default = 8;

void syscall_dispatch(struct regs *r)
{
    u32 n = r->eax;
    u32 a[10];
    struct process *p = current->proc;
    sti_mark();
    if (n == SYS_MAX - 1) {
        /* unimplemented-import stub: EDX points at "DLL!Function" */
        char name[96];
        if (strncpy_from_user(name, r->edx, sizeof name) < 0)
            strcpy(name, "?");
        klog(LOG_APP, "%s called unimplemented API %s (returning 0)", p->name, name);
        r->eax = 0;
        return;
    }
    if (copy_from_user(a, r->edx, nargs_default * 4 + 8) < 0) {
        /* near the top of the stack: take what is readable */
        memset(a, 0, sizeof a);
        for (int i = 0; i < 10; i++)
            if (copy_from_user(&a[i], r->edx + i * 4, 4) < 0)
                break;
    }
    current->in_syscall = n;
    u32 ret = 0;
    switch (n) {
    case SYS_NULL:
        ret = 0;
        break;

    /* ---------------------------------------------------------- process */
    case SYS_EXIT_PROCESS:
        proc_terminate(p, ARG(0));
        break;
    case SYS_EXIT_THREAD:
        if (p->nthreads <= 1) {
            p->exit_code = ARG(0);
            proc_terminate(p, ARG(0));
        }
        thread_exit(ARG(0));
        break;
    case SYS_REGISTER_RUNTIME:
        p->exc_dispatcher = ARG(0);
        p->thread_start = ARG(1);
        break;
    case SYS_CONTINUE: {
        if (!ARG(0)) {
            /* RtlUnwind finished: the exception was handled in place */
            p->exc_depth = 0;
            break;
        }
        u8 *ctx = kmalloc(0x2CC);
        if (!ctx || copy_from_user(ctx, ARG(0), 0x2CC) < 0) {
            kfree(ctx);
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        context_to_regs(ctx, r);
        kfree(ctx);
        if (p->exc_depth > 0)
            p->exc_depth--;
        current->in_syscall = 0;
        return;     /* EAX came from the context */
    }
    case SYS_REPORT_CRASH: {
        /* kernel32 found no handler: log the deep report */
        u32 rec[20];
        u8 *ctx = kmalloc(0x2CC);
        if (ctx && copy_from_user(rec, ARG(0), sizeof rec) == 0 && copy_from_user(ctx, ARG(1), 0x2CC) == 0) {
            struct regs cr;
            memset(&cr, 0, sizeof cr);
            context_to_regs(ctx, &cr);
            cr.cs = SEL_UCODE;
            cr.vector = rec[0] == 0xC0000005 ? 14 : 13;
            char why[64];
            snprintf(why, sizeof why, "unhandled, %s", rec[0] == 0xC0000005 ? "invalid page fault" : "exception");
            user_crash_report(&cr, rec[0], rec[3], why);
            /* also give kernel32 a text version for the dialog */
            if (ARG(2) && ARG(3)) {
                char *txt = kmalloc(1024);
                if (!txt) {
                    kfree(ctx);
                    break;
                }
                char d[96] = "";
                proc_describe_addr(p, cr.eip, d, sizeof d);
                snprintf(txt, 1024,
                         "%s caused an %s in module %s at %04x:%08x.\r\n"
                         "Registers:\r\nEAX=%08x CS=%04x EIP=%08x EFLGS=%08x\r\n"
                         "EBX=%08x SS=%04x ESP=%08x EBP=%08x\r\nECX=%08x DS=%04x ESI=%08x FS=%04x\r\n"
                         "EDX=%08x ES=%04x EDI=%08x GS=%04x\r\n",
                         p->name, rec[0] == 0xC0000005 ? "invalid page fault" : "exception", d[0] ? d : "<unknown>",
                         SEL_UCODE, cr.eip, cr.eax, SEL_UCODE, cr.eip, cr.eflags, cr.ebx, SEL_UDATA, cr.useresp,
                         cr.ebp, cr.ecx, SEL_UDATA, cr.esi, SEL_TEB, cr.edx, SEL_UDATA, cr.edi, SEL_UDATA);
                u32 len = strlen(txt) + 1;
                copy_to_user(ARG(2), txt, MIN(len, ARG(3)));
                kfree(txt);
            }
        }
        kfree(ctx);
        break;
    }
    case SYS_CREATE_PROCESS: {
        char path[MAX_PATH], cmd[1024] = "", cwd[MAX_PATH] = "";
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        if (ARG(1))
            strncpy_from_user(cmd, ARG(1), sizeof cmd);
        refresh_cwd();
        if (ARG(3)) {
            char tmp[MAX_PATH];
            strncpy_from_user(tmp, ARG(3), sizeof tmp);
            vfs_normalize(tmp, p->curdir, cwd);
        }
        char *env = NULL;
        u32 envlen = 0;
        if (ARG(4)) {
            env = kmalloc(32768);
            if (env && copy_from_user(env, ARG(4), 2) == 0) {
                /* find the double NUL */
                u32 k = 0;
                while (k + 1 < 32768) {
                    if (copy_from_user(env + k, ARG(4) + k, 1) < 0)
                        break;
                    if (k && env[k] == 0 && env[k - 1] == 0)
                        break;
                    k++;
                }
                envlen = k + 1;
            }
        }
        struct process *np = NULL;
        u32 tid = 0;
        /* always created suspended: a child that dies at once (a broken
         * image) would otherwise be reaped and freed before we take the
         * references and handles below; it runs once we have them */
        bool want_suspended = (ARG(2) & 4) != 0;
        int rr = pe_create_process(path, cmd[0] ? cmd : NULL, ARG(2) | 4, cwd[0] ? cwd : p->curdir, env, envlen,
                                   ARG(5), p->pid, &np, &tid);
        kfree(env);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        u32 ids[4] = { np->pid, tid, 0, 0 };
        kobj_ref(np->kobj);
        ids[2] = give_handle(p, np->kobj, 0x1F0FFF);
        /* the main thread is ours while it is suspended; hold its object
         * (one reference for the handle, one for us) until it is resumed */
        struct kobj *to = thread_kobj_ref(tid);
        struct thread *t = to ? to->data : NULL;
        if (to) {
            kobj_ref(to);
            ids[3] = give_handle(p, to, 0x1F03FF);
        }
        if (SYSERRV(ids[2]) || SYSERRV(ids[3])) {
            /* no handle to give the caller: the child must not run unaccounted for */
            if (!SYSERRV(ids[2]))
                handle_close(p, ids[2]);
            if (ids[3] && !SYSERRV(ids[3]))
                handle_close(p, ids[3]);
            proc_terminate(np, 1816);
            if (t)
                thread_resume(t);
            kobj_unref(to);
            ret = E(ERROR_NO_SYSTEM_RESOURCES);
            break;
        }
        if (to) {
            u32 f = irq_save();
            struct thread *tt = to->data;   /* NULL once reaped (terminated meanwhile) */
            if (tt && tt->state != T_DEAD && !want_suspended)
                thread_resume(tt);
            irq_restore(f);
            kobj_unref(to);
        }
        if (ARG(6))
            copy_to_user(ARG(6), ids, sizeof ids);
        ret = 0;
        break;
    }
    case SYS_CREATE_THREAD: {
        if (!p->thread_start) {
            ret = E(ERROR_INVALID_FUNCTION);
            break;
        }
        u32 args[2] = { ARG(0), ARG(1) };
        /* created suspended and referenced before it can run: a thread that
         * finishes at once must not be reaped before its handle exists */
        struct thread *t = win32_thread_create(p, p->thread_start, args, 2, ARG(2) ? ARG(2) : 1024 * 1024, true);
        if (!t) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        kobj_ref(t->kobj);
        u32 tid = t->tid;
        ret = give_handle(p, t->kobj, 0x1F03FF);
        if (SYSERRV(ret)) {
            thread_kill(t, 0);      /* it never runs a line of user code */
            break;
        }
        if (ARG(4))
            copy_to_user(ARG(4), &tid, 4);
        if (!ARG(3))
            thread_resume(t);
        break;
    }
    case SYS_TERMINATE_PROCESS: {
        struct kobj *o = handle_get(p, ARG(0), KO_PROCESS);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        struct process *tp = proc_pin(o);
        kobj_unref(o);
        if (!tp) {
            ret = 0;
            break;
        }
        if (tp == p) {
            proc_unpin(tp);         /* ending ourselves: proc_terminate does not return */
            proc_terminate(tp, ARG(1));
            break;
        }
        proc_terminate(tp, ARG(1));
        proc_unpin(tp);
        break;
    }
    case SYS_TERMINATE_THREAD: {
        struct kobj *o = handle_get(p, ARG(0), KO_THREAD);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        /* the thread may exit and be reaped the moment we look away: read
         * it and act on it with interrupts off (thread_kill does not block) */
        u32 f = irq_save();
        struct thread *t = o->data;
        if (t && thread_off_limits(t))
            ret = E(ERROR_ACCESS_DENIED);
        else if (t == current) {
            irq_restore(f);
            kobj_unref(o);
            thread_exit(ARG(1));
        } else if (t && t->state != T_DEAD)
            thread_kill(t, ARG(1));
        irq_restore(f);
        kobj_unref(o);
        break;
    }
    case SYS_SUSPEND_THREAD:
    case SYS_RESUME_THREAD: {
        struct kobj *o = handle_get(p, ARG(0), KO_THREAD);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        u32 f = irq_save();
        struct thread *t = o->data;
        if (!t || t->state == T_DEAD)
            ret = 0;
        else if (thread_off_limits(t))
            ret = E(ERROR_ACCESS_DENIED);
        else if (n == SYS_SUSPEND_THREAD && t->suspend_count >= 127)
            ret = E(ERROR_INVALID_PARAMETER);   /* MAXIMUM_SUSPEND_COUNT */
        else {
            ret = t->suspend_count;
            if (n == SYS_SUSPEND_THREAD)
                thread_suspend(t);  /* of ourselves: schedules away and back, irq state kept */
            else
                thread_resume(t);
        }
        irq_restore(f);
        kobj_unref(o);
        break;
    }
    case SYS_SLEEP:
        thread_sleep(ARG(0) == INFINITE ? 0x7FFFFFFF : ARG(0));
        break;
    case SYS_YIELD:
        thread_yield();
        break;
    case SYS_GET_EXIT_CODE: {
        struct kobj *o = handle_get(p, ARG(0), -1);
        if (!o || (o->type != KO_PROCESS && o->type != KO_THREAD)) {
            kobj_unref(o);
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        u32 code = 259;     /* STILL_ACTIVE */
        if (o->type == KO_THREAD) {
            if (o->signaled)
                code = (u32)o->max_count;
        } else {
            u32 f = irq_save();         /* the reaper may free it once we look away */
            struct process *tp = o->data;
            if (o->signaled || !tp)
                code = (u32)o->max_count;
            else if (tp->exiting)
                code = tp->exit_code;
            irq_restore(f);
        }
        kobj_unref(o);
        copy_to_user(ARG(1), &code, 4);
        break;
    }
    case SYS_OPEN_PROCESS: {
        struct process *tp = proc_pin_pid(ARG(0));
        if (!tp) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        kobj_ref(tp->kobj);
        ret = give_handle(p, tp->kobj, 0x1F0FFF);
        proc_unpin(tp);
        break;
    }
    case SYS_OPEN_THREAD: {
        struct kobj *to = thread_kobj_ref(ARG(0));
        if (!to) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        ret = give_handle(p, to, 0x1F03FF);
        break;
    }
    case SYS_SET_PRIORITY:
    case SYS_GET_PRIORITY: {
        struct kobj *o = handle_get(p, ARG(0), KO_THREAD);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        /* user threads live in 1..15, below the kernel's own threads:
         * TIME_CRITICAL is 15, IDLE is 1, as in the normal class */
        int rel = (int)ARG(1);
        if (n == SYS_SET_PRIORITY) {
            if (rel >= 15) rel = 7;
            else if (rel <= -15) rel = -7;
            else if (rel > 2 || rel < -2) {
                kobj_unref(o);
                ret = E(ERROR_INVALID_PARAMETER);
                break;
            }
        }
        u32 f = irq_save();         /* the thread may be reaped once we look away */
        struct thread *t = o->data;
        if (t && n == SYS_GET_PRIORITY)
            ret = t->base_prio >= 15 ? 15 : t->base_prio <= 1 ? (u32)-15 : (u32)(t->base_prio - 8);
        else if (t && thread_off_limits(t))
            ret = E(ERROR_ACCESS_DENIED);
        else if (t)
            thread_set_prio(t, 8 + rel);
        irq_restore(f);
        kobj_unref(o);
        break;
    }
    case SYS_PROCESS_INFO: {
        u32 idx = ARG(0), k = 0;
        struct list *it;
        ret = E(ERROR_NO_MORE_FILES);
        /* filled under the lock, copied out after it: copy_to_user can
         * fault and block, and the list may change meanwhile */
        struct inf_procinfo pi;
        bool found = false;
        u32 f = irq_save();
        list_for_each(it, &all_processes) {
            if (k++ != idx)
                continue;
            struct process *q = container_of(it, struct process, all_link);
            memset(&pi, 0, sizeof pi);
            pi.pid = q->pid;
            pi.parent = q->parent_pid;
            pi.threads = q->nthreads;
            pi.type = q->type;
            pi.mem_kb = q->mem_committed / 1024;
            pi.cpu_ms = (u32)q->cpu_ms;
            strlcpy(pi.name, q->name, sizeof pi.name);
            strlcpy(pi.path, q->path, sizeof pi.path);
            found = true;
            break;
        }
        irq_restore(f);
        if (found)
            ret = copy_to_user(ARG(1), &pi, sizeof pi) < 0 ? E(ERROR_NOACCESS) : 0;
        break;
    }
    case SYS_GET_THREAD_CONTEXT: {
        struct kobj *o = handle_get(p, ARG(0), KO_THREAD);
        u8 *ctx = o ? kmalloc(0x2CC) : NULL;
        if (!ctx) {
            kobj_unref(o);
            ret = E(o ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_HANDLE);
            break;
        }
        /* the saved registers live on the thread's kernel stack, which the
         * reaper frees when it exits: copy them with interrupts off */
        u32 f = irq_save();
        struct thread *t = o->data;
        bool ok = t && t->uregs && !thread_off_limits(t) && t->state != T_DEAD;
        if (ok)
            regs_to_context(t->uregs, ctx);
        irq_restore(f);
        kobj_unref(o);
        if (!ok)
            ret = E(ERROR_INVALID_HANDLE);
        else if (copy_to_user(ARG(1), ctx, 0x2CC) < 0)
            ret = E(ERROR_NOACCESS);
        kfree(ctx);
        break;
    }
    case SYS_SET_THREAD_CONTEXT: {
        struct kobj *o = handle_get(p, ARG(0), KO_THREAD);
        u8 *ctx = o ? kmalloc(0x2CC) : NULL;
        if (!ctx) {
            kobj_unref(o);
            ret = E(o ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_HANDLE);
            break;
        }
        if (copy_from_user(ctx, ARG(1), 0x2CC) < 0) {
            kobj_unref(o);
            kfree(ctx);
            ret = E(ERROR_NOACCESS);
            break;
        }
        /* the floating-point part is applied to the current thread's save
         * area by context_to_regs: never let it land on the caller's */
        ((u32 *)ctx)[0] &= ~0x8u;
        u32 f = irq_save();
        struct thread *t = o->data;
        bool ok = t && t->uregs && t != current && !thread_off_limits(t) && t->state != T_DEAD && !t->vm;
        if (ok)
            context_to_regs(ctx, t->uregs);
        irq_restore(f);
        kobj_unref(o);
        kfree(ctx);
        if (!ok)
            ret = E(ERROR_INVALID_HANDLE);
        break;
    }

    /* ---------------------------------------------------------- memory */
    case SYS_VM_ALLOC:
        /* the top two type bits are the kernel's own (shared arena, exact) */
        if (ARG(0) && !(ARG(2) & MEM_RESERVE) && !vm_user_may_change(p, ARG(0), VM_CHANGE_MODIFY)) {
            ret = E(ERROR_ACCESS_DENIED);
            break;
        }
        ret = vm_alloc(p, ARG(0), ARG(1), ARG(2) & 0x3FFFFFFF, ARG(3));
        if (!ret)
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
        break;
    case SYS_VM_FREE:
        if (!vm_user_may_change(p, ARG(0), (ARG(2) & 0x8000) ? VM_CHANGE_RELEASE : VM_CHANGE_MODIFY)) {
            ret = E(ERROR_ACCESS_DENIED);
            break;
        }
        ret = vm_free(p, ARG(0), ARG(1), ARG(2));
        break;
    case SYS_VM_PROTECT: {
        if (!vm_user_may_change(p, ARG(0), VM_CHANGE_MODIFY)) {
            ret = E(ERROR_ACCESS_DENIED);
            break;
        }
        u32 old = 0;
        ret = vm_protect(p, ARG(0), ARG(1), ARG(2), &old);
        if (ARG(3))
            copy_to_user(ARG(3), &old, 4);
        break;
    }
    case SYS_VM_QUERY: {
        u32 mbi[7];
        vm_query(p, ARG(0), mbi);
        ret = copy_to_user(ARG(1), mbi, sizeof mbi) < 0 ? E(ERROR_INVALID_PARAMETER) : 28;
        break;
    }
    case SYS_SHARED_ALLOC: {
        /* shared-heap memory belongs to the system and outlives its caller:
         * all of it together may hold at most half the commit limit, so a
         * program growing a shared heap in a loop cannot pin the machine */
        extern void vm_shared_stats(u32 * regions, u32 * pages);
        u32 sr, sp;
        vm_shared_stats(&sr, &sp);
        if (vm_commit_limit && (u64)sp + ALIGN_UP(ARG(0), PAGE_SIZE) / PAGE_SIZE > vm_commit_limit / 2) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        ret = vm_alloc(p, 0, ARG(0), MEM_RESERVE | MEM_COMMIT | 0x80000000u, PAGE_READWRITE);
        if (!ret)
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
        break;
    }
    case SYS_SECTION_CREATE: {
        char name[128] = "";
        if (ARG(3))
            strncpy_from_user(name, ARG(3), sizeof name);
        if (name[0]) {
            struct kobj *ex = kobj_find_named(name, KO_SECTION);
            if (ex) {
                ret = give_handle(p, ex, 0xF001F);
                current->last_error = 183;  /* ERROR_ALREADY_EXISTS */
                break;
            }
        }
        struct file *f = NULL;
        if (ARG(0) != 0xFFFFFFFF && ARG(0)) {
            struct kobj *fo;
            struct file *src = get_file(ARG(0), &fo);
            if (!src) {
                ret = E(ERROR_INVALID_HANDLE);
                break;
            }
            /* the section keeps its own reference to the open file */
            src->refs++;
            f = src;
            kobj_unref(fo);
        }
        struct kobj *o = section_create(ARG(1), ARG(2), f);
        if (!o) {
            if (f)
                vfs_close(f);       /* the reference taken for it */
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        if (name[0])
            kobj_set_name(o, name);
        current->last_error = 0;
        ret = give_handle(p, o, 0xF001F);
        break;
    }
    case SYS_SECTION_OPEN: {
        char name[128];
        strncpy_from_user(name, ARG(0), sizeof name);
        struct kobj *o = name[0] ? kobj_find_named(name, KO_SECTION) : NULL;
        ret = o ? give_handle(p, o, 0xF001F) : E(ERROR_FILE_NOT_FOUND);
        break;
    }
    case SYS_SECTION_MAP: {
        struct kobj *o = handle_get(p, ARG(0), KO_SECTION);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        ret = section_map(p, o, ARG(1), ARG(2), ARG(3), ARG(4) ? ARG(4) : PAGE_READWRITE);
        kobj_unref(o);
        if (!ret)
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
        break;
    }
    case SYS_SECTION_UNMAP: {
        u32 rbase = 0;
        struct kobj *so = NULL;
        bool isview = vm_region_of(p, ARG(0), &rbase, &so) && so;
        if (so)
            kobj_unref(so);
        if (!isview) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        if (!vm_user_may_change(p, rbase, VM_CHANGE_RELEASE)) {
            ret = E(ERROR_ACCESS_DENIED);
            break;
        }
        ret = vm_free(p, rbase, 0, 0x8000);
        break;
    }
    case SYS_SECTION_FLUSH: {
        struct kobj *so = NULL;
        if (vm_region_of(p, ARG(0), NULL, &so) && so) {
            section_flush(so);
            kobj_unref(so);
        }
        break;
    }
    case SYS_MEMORY_STATUS: {
        struct inf_memstatus ms = { pmm_total_pages() * 4, pmm_free_pages() * 4, heap_used() / 1024,
                                    p->mem_committed / 1024 };
        copy_to_user(ARG(0), &ms, sizeof ms);
        break;
    }
    case SYS_READ_PROCESS_MEMORY:
    case SYS_WRITE_PROCESS_MEMORY: {
        struct kobj *o = handle_get(p, ARG(0), KO_PROCESS);
        struct process *tp = proc_pin(o);       /* held across page faults and copies */
        kobj_unref(o);
        if (!tp || tp->type == PROC_KERNEL || ARG(3) > 16 * 1024 * 1024) {
            ret = E(tp ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
            proc_unpin(tp);
            break;
        }
        u8 *buf = vmalloc(ARG(3) + 1);
        if (!buf) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            proc_unpin(tp);
            break;
        }
        if (n == SYS_READ_PROCESS_MEMORY) {
            ret = vm_read_user_remote(tp, ARG(1), buf, ARG(3));
            if (!ret && copy_to_user(ARG(2), buf, ARG(3)) < 0)
                ret = E(ERROR_NOACCESS);
        } else {
            if (copy_from_user(buf, ARG(2), ARG(3)) < 0)
                ret = E(ERROR_NOACCESS);
            else
                ret = vm_write_user_remote(tp, ARG(1), buf, ARG(3));
        }
        if (ret == (u32)-ERROR_ACCESS_DENIED)
            ret = E(ERROR_NOACCESS);    /* ERROR_PARTIAL_COPY's neighbour, as Windows 95 reports it */
        vfree(buf);
        proc_unpin(tp);
        break;
    }

    /* ---------------------------------------------------------- files */
    case SYS_FILE_OPEN: {
        char path[MAX_PATH];
        refresh_cwd();
        {
            /* \\.\X: (a whole volume) and other \\.\ devices cannot be opened as files */
            char raw[8] = "";
            strncpy_from_user(raw, ARG(0), sizeof raw);
            if ((raw[0] == '\\' || raw[0] == '/') && (raw[1] == '\\' || raw[1] == '/') && raw[2] == '.' &&
                (raw[3] == '\\' || raw[3] == '/')) {
                ret = E(ERROR_FILE_NOT_FOUND);
                break;
            }
        }
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        u32 access = ARG(1), disp = ARG(3);
        int fl = 0;
        if (access & 0x80000000u) fl |= O_READ;         /* GENERIC_READ */
        if (access & 0x40000000u) fl |= O_WRITE;        /* GENERIC_WRITE */
        if (access & 0x10000000u) fl |= O_READ | O_WRITE;
        if (access & 1) fl |= O_READ;                   /* FILE_READ_DATA */
        if (access & 2) fl |= O_WRITE;                  /* FILE_WRITE_DATA */
        if (access & 4) fl |= O_WRITE | O_APPEND;       /* FILE_APPEND_DATA */
        if (!fl) fl = O_READ;
        switch (disp) {
        case 1: fl |= O_CREATE | O_EXCL; break;         /* CREATE_NEW */
        case 2: fl |= O_CREATE | O_TRUNC; break;        /* CREATE_ALWAYS */
        case 3: break;                                  /* OPEN_EXISTING */
        case 4: fl |= O_CREATE; break;                  /* OPEN_ALWAYS */
        case 5: fl |= O_TRUNC; break;                   /* TRUNCATE_EXISTING */
        }
        if ((fl & (O_CREATE | O_TRUNC)) && !(fl & O_WRITE))
            fl |= O_WRITE;
        bool existed = true;
        if (disp == 2 || disp == 4) {
            struct vfs_stat st;
            existed = vfs_stat(path, &st) == 0;
        }
        struct file *f;
        int rr = vfs_open(path, fl, &f);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        if (!existed && ARG(4))
            vfs_setattr(path, (u8)(ARG(4) & 0x27) | FA_ARCHIVE);
        struct kobj *o = kobj_new(KO_FILE, sizeof(struct kfile_obj));
        if (!o) {
            vfs_close(f);
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        ((struct kfile_obj *)o->data)->f = f;
        o->destroy = file_destroy;
        o->signaled = 1;
        ret = give_handle(p, o, access);
        if (SYSERRV(ret))
            break;
        current->last_error = (existed && (disp == 2 || disp == 4)) ? 183 : 0;
        break;
    }
    case SYS_FILE_READ:
    case SYS_FILE_WRITE: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            /* pipes and consoles share the read/write calls */
            ret = sys_pipe(n, a);
            break;
        }
        u32 total = 0, left = ARG(2);
        u32 bufsz = MIN(left, 65536u);
        u8 *kb = kmalloc(bufsz + 1);
        if (!kb && left) {
            kobj_unref(o);
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        int err = 0;
        while (left) {
            u32 chunk = MIN(left, bufsz);
            int got;
            if (n == SYS_FILE_READ) {
                got = vfs_read(f, kb, chunk);
                if (got > 0 && copy_to_user(ARG(1) + total, kb, got) < 0) {
                    err = -998;
                    break;
                }
            } else {
                if (copy_from_user(kb, ARG(1) + total, chunk) < 0) {
                    err = -998;
                    break;
                }
                got = vfs_write(f, kb, chunk);
            }
            if (got < 0) {
                err = got;
                break;
            }
            total += got;
            left -= got;
            if ((u32)got < chunk)
                break;
        }
        kfree(kb);
        kobj_unref(o);
        ret = (err && !total) ? (u32)err : total;
        break;
    }
    case SYS_FILE_SEEK: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        s64 off = (s64)(((u64)ARG(2) << 32) | ARG(1));
        s64 np = vfs_seek(f, off, ARG(3));
        kobj_unref(o);
        if (np < 0) {
            ret = (u32)np;
            break;
        }
        if (ARG(4))
            copy_to_user(ARG(4), &np, 8);
        ret = 0;
        break;
    }
    case SYS_FILE_SIZE: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        u64 sz = f->size;
        kobj_unref(o);
        copy_to_user(ARG(1), &sz, 8);
        break;
    }
    case SYS_FILE_SET_EOF: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        ret = vfs_truncate(f, f->pos);
        kobj_unref(o);
        break;
    }
    case SYS_FILE_FLUSH: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = 0;
            break;
        }
        vfs_flush(f);
        kobj_unref(o);
        break;
    }
    case SYS_FILE_STAT: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        struct vfs_stat st;
        vfs_fstat(f, &st);
        kobj_unref(o);
        struct inf_stat us;
        stat_to_user(&st, &us);
        copy_to_user(ARG(1), &us, sizeof us);
        break;
    }
    case SYS_FILE_SET_TIMES: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (!f) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        ret = vfs_set_times(f, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5));
        kobj_unref(o);
        break;
    }
    case SYS_FILE_TYPE: {
        struct kobj *o;
        struct file *f = get_file(ARG(0), &o);
        if (f) {
            ret = f->dev ? 2 : 1;
            kobj_unref(o);
        } else {
            ret = sys_pipe(n, a);
        }
        break;
    }
    case SYS_PATH_STAT: {
        char path[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        struct vfs_stat st;
        int rr = vfs_stat(path, &st);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        struct inf_stat us;
        stat_to_user(&st, &us);
        copy_to_user(ARG(1), &us, sizeof us);
        ret = 0;
        break;
    }
    case SYS_DELETE:
    case SYS_MKDIR:
    case SYS_RMDIR: {
        char path[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        ret = n == SYS_DELETE ? vfs_unlink(path) : n == SYS_MKDIR ? vfs_mkdir(path) : vfs_rmdir(path);
        break;
    }
    case SYS_RENAME: {
        char a1[MAX_PATH], a2[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), a1)) < 0 || (int)(ret = user_path(ARG(1), a2)) < 0)
            break;
        ret = vfs_rename(a1, a2);
        break;
    }
    case SYS_SET_ATTR: {
        char path[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        ret = vfs_setattr(path, ARG(1));
        break;
    }
    case SYS_FIND_FIRST: {
        char path[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        /* no wildcard in the last part: Windows returns that one entry (a
         * directory named directly is found, not listed); "C:\DIR\" or a
         * bare root finds nothing */
        {
            const char *last = strrchr(path, '\\');
            last = last ? last + 1 : path;
            if (!strchr(last, '*') && !strchr(last, '?')) {
                struct vfs_stat st;
                if (!*last || vfs_stat(path, &st) < 0) {
                    ret = E(*last ? ERROR_FILE_NOT_FOUND : ERROR_FILE_NOT_FOUND);
                    break;
                }
                struct kobj *o1 = kobj_new(KO_FIND, sizeof(struct kfind_obj));
                struct inf_stat us;
                stat_to_user(&st, &us);
                copy_to_user(ARG(1), &us, sizeof us);
                ret = give_handle(p, o1, 0);
                break;
            }
        }
        struct kobj *o = kobj_new(KO_FIND, sizeof(struct kfind_obj));
        if (!o) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        struct kfind_obj *fo = o->data;
        int rr = vfs_opendir(path, &fo->d);
        if (rr < 0) {
            kobj_unref(o);
            ret = (u32)(rr == -ERROR_FILE_NOT_FOUND ? -ERROR_PATH_NOT_FOUND : rr);
            /* a plain file name (no wildcard) that is itself a file */
            struct vfs_stat st;
            if (!strchr(path, '*') && !strchr(path, '?') && vfs_stat(path, &st) == 0) {
                o = kobj_new(KO_FIND, sizeof(struct kfind_obj));
                struct inf_stat us;
                stat_to_user(&st, &us);
                copy_to_user(ARG(1), &us, sizeof us);
                ret = give_handle(p, o, 0);
            }
            break;
        }
        struct vfs_stat st;
        rr = vfs_readdir(&fo->d, &st);
        if (rr < 0) {
            kobj_unref(o);
            ret = E(ERROR_FILE_NOT_FOUND);
            break;
        }
        struct inf_stat us;
        stat_to_user(&st, &us);
        copy_to_user(ARG(1), &us, sizeof us);
        ret = give_handle(p, o, 0);
        break;
    }
    case SYS_FIND_NEXT: {
        struct kobj *o = handle_get(p, ARG(0), KO_FIND);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        struct kfind_obj *fo = o->data;
        struct vfs_stat st;
        int rr = vfs_readdir(&fo->d, &st);
        kobj_unref(o);
        if (rr < 0) {
            ret = E(ERROR_NO_MORE_FILES);
            break;
        }
        struct inf_stat us;
        stat_to_user(&st, &us);
        copy_to_user(ARG(1), &us, sizeof us);
        ret = 0;
        break;
    }
    case SYS_DISK_FREE: {
        u32 out[3];
        char lbl[32] = "", fst[16] = "";
        int rr = vfs_statfs((char)ARG(0), &out[0], &out[1], &out[2], lbl, fst);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        copy_to_user(ARG(1), out, sizeof out);
        if (ARG(2)) {
            char buf[48];
            memset(buf, 0, sizeof buf);
            strlcpy(buf, lbl, 16);
            strlcpy(buf + 16, fst, 16);
            u32 serial = 0, info[2] = { 255, 6 };
            char longlabel[36] = "";
            vfs_volinfo((char)ARG(0), &serial, longlabel, sizeof longlabel, &info[0], &info[1]);
            copy_to_user(ARG(2), buf, 32);
            copy_to_user(ARG(2) + 32, &serial, 4);
            /* optional: the whole label (CD labels run to 32 characters) and
             * {max component length, file system flags} */
            if (ARG(3))
                copy_to_user(ARG(3), longlabel, 33);
            if (ARG(4))
                copy_to_user(ARG(4), info, sizeof info);
        }
        ret = 0;
        break;
    }
    case SYS_DRIVES:
        ret = vfs_drives();
        break;
    case SYS_DRIVE_TYPE:
        ret = vfs_drive_type((char)ARG(0));
        break;
    case SYS_NORMALIZE_PATH: {
        char in[MAX_PATH], cw[MAX_PATH] = "", out[MAX_PATH];
        strncpy_from_user(in, ARG(0), sizeof in);
        if (ARG(1))
            strncpy_from_user(cw, ARG(1), sizeof cw);
        int rr = vfs_normalize(in, cw[0] ? cw : "C:\\", out);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        copy_to_user(ARG(2), out, strlen(out) + 1);
        ret = strlen(out);
        break;
    }
    case SYS_SHORT_NAME:
    case SYS_LONG_NAME: {
        char path[MAX_PATH], out[MAX_PATH];
        refresh_cwd();
        if ((int)(ret = user_path(ARG(0), path)) < 0)
            break;
        int rr = n == SYS_SHORT_NAME ? vfs_short_name(path, out, sizeof out) : vfs_long_name(path, out, sizeof out);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        u32 l = strlen(out) + 1;
        copy_to_user(ARG(1), out, MIN(l, ARG(2)));
        ret = l - 1;
        break;
    }
    case SYS_SYNC:
        vfs_sync_all();
        break;

    /* ---------------------------------------------------------- sync */
    case SYS_EVENT_CREATE:
    case SYS_MUTEX_CREATE:
    case SYS_SEM_CREATE:
    case SYS_TIMER_CREATE: {
        char name[128] = "";
        u32 namearg = n == SYS_EVENT_CREATE ? ARG(2) : n == SYS_SEM_CREATE ? ARG(2) : ARG(1);
        if (namearg)
            strncpy_from_user(name, namearg, sizeof name);
        int type = n == SYS_EVENT_CREATE ? KO_EVENT : n == SYS_MUTEX_CREATE ? KO_MUTEX
                   : n == SYS_SEM_CREATE ? KO_SEMAPHORE : KO_TIMER;
        if (name[0]) {
            struct kobj *ex = kobj_find_named(name, -1);
            if (ex) {
                if (ex->type != type) {
                    kobj_unref(ex);
                    ret = E(6);     /* ERROR_INVALID_HANDLE, as Windows does */
                    break;
                }
                current->last_error = 183;
                ret = give_handle(p, ex, 0x1F0003);
                break;
            }
        }
        struct kobj *o;
        if (n == SYS_EVENT_CREATE)
            o = event_create(ARG(0), ARG(1));
        else if (n == SYS_MUTEX_CREATE)
            o = mutex_create(ARG(0));
        else if (n == SYS_SEM_CREATE) {
            if ((int)ARG(1) <= 0 || (int)ARG(0) < 0 || (int)ARG(0) > (int)ARG(1)) {
                ret = E(ERROR_INVALID_PARAMETER);
                break;
            }
            o = semaphore_create(ARG(0), ARG(1));
        } else {
            o = kobj_new(KO_TIMER, sizeof(struct ktimer));
            if (!o) {
                ret = E(ERROR_NOT_ENOUGH_MEMORY);
                break;
            }
            struct ktimer *kt = o->data;
            kt->obj = o;
            o->manual_reset = ARG(0);
            o->destroy = timer_destroy;
            if (!timer_thread)
                timer_thread = thread_create_kernel("timers", timer_loop, NULL, 22);
        }
        if (!o) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        if (name[0])
            kobj_set_name(o, name);
        current->last_error = 0;
        ret = give_handle(p, o, 0x1F0003);
        break;
    }
    case SYS_EVENT_SET:
    case SYS_EVENT_RESET:
    case SYS_EVENT_PULSE: {
        struct kobj *o = handle_get(p, ARG(0), KO_EVENT);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        if (n == SYS_EVENT_SET)
            event_set(o);
        else if (n == SYS_EVENT_RESET)
            event_reset(o);
        else {
            event_set(o);
            thread_yield();
            event_reset(o);
        }
        kobj_unref(o);
        break;
    }
    case SYS_MUTEX_RELEASE: {
        struct kobj *o = handle_get(p, ARG(0), KO_MUTEX);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        ret = mutex_release(o) ? 0 : E(ERROR_NOT_OWNER);
        kobj_unref(o);
        break;
    }
    case SYS_SEM_RELEASE: {
        struct kobj *o = handle_get(p, ARG(0), KO_SEMAPHORE);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        int prev = 0;
        ret = semaphore_release(o, ARG(1), &prev) ? 0 : E(ERROR_TOO_MANY_POSTS);
        kobj_unref(o);
        if (ARG(2))
            copy_to_user(ARG(2), &prev, 4);
        break;
    }
    case SYS_TIMER_SET: {
        struct kobj *o = handle_get(p, ARG(0), KO_TIMER);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        struct ktimer *kt = o->data;
        u32 f = irq_save();
        if (kt->active)
            list_del(&kt->link);
        kt->due = ticks + ARG(1);
        kt->period = ARG(2);
        kt->active = true;
        o->signaled = 0;
        list_add_tail(&timers, &kt->link);
        irq_restore(f);
        kobj_unref(o);
        break;
    }
    case SYS_TIMER_CANCEL: {
        struct kobj *o = handle_get(p, ARG(0), KO_TIMER);
        if (!o) {
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        struct ktimer *kt = o->data;
        u32 f = irq_save();
        if (kt->active) {
            list_del(&kt->link);
            kt->active = false;
        }
        irq_restore(f);
        kobj_unref(o);
        break;
    }
    case SYS_OBJECT_OPEN: {
        char name[128];
        strncpy_from_user(name, ARG(1), sizeof name);
        struct kobj *o = NULL;
        if (strncpy_from_user(name, ARG(1), sizeof name) >= 0 && name[0])
            o = kobj_find_named(name, (int)ARG(0));
        ret = o ? give_handle(p, o, 0x1F0003) : E(ERROR_FILE_NOT_FOUND);
        break;
    }
    case SYS_WAIT: {
        u32 cnt = ARG(1);
        if (!cnt || cnt > MAX_WAIT_OBJS) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        u32 hs[MAX_WAIT_OBJS];
        struct kobj *objs[MAX_WAIT_OBJS + 1];
        if (copy_from_user(hs, ARG(0), cnt * 4) < 0) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        u32 k;
        for (k = 0; k < cnt; k++) {
            objs[k] = handle_get(p, hs[k], -1);
            if (!objs[k])
                break;
        }
        if (k < cnt) {
            for (u32 j = 0; j < k; j++)
                kobj_unref(objs[j]);
            ret = WAIT_FAILED;
            current->last_error = 6;
            break;
        }
        if (ARG(4))
            ret = sys_wait_objects_or_address(objs, cnt, ARG(2), ARG(3), ARG(4), ARG(5));
        else if (ARG(6) == 1 && ARG(3) != INFINITE) {
            /* timeout is a time of the millisecond clock (timeGetTime) to wake at */
            u64 now = time_ms();
            s32 rem = (s32)(ARG(3) - (u32)now);
            ret = kwait_until(objs, cnt, ARG(2), rem > 0 ? now + (u32)rem : now);
        } else
            ret = kwait(objs, cnt, ARG(2), ARG(3));
        for (k = 0; k < cnt; k++)
            kobj_unref(objs[k]);
        break;
    }
    case SYS_CLOSE_HANDLE:
        ret = handle_close(p, ARG(0));
        break;
    case SYS_DUP_HANDLE: {
        struct kobj *so = handle_get(p, ARG(0), KO_PROCESS);
        struct kobj *dobj = handle_get(p, ARG(2), KO_PROCESS);
        struct process *sp = proc_pin(so), *dp = proc_pin(dobj);
        kobj_unref(so);
        kobj_unref(dobj);
        if (!sp || !dp || sp->type == PROC_KERNEL || dp->type == PROC_KERNEL) {
            proc_unpin(sp);
            proc_unpin(dp);
            ret = E(ERROR_INVALID_HANDLE);
            break;
        }
        u32 h = ARG(1);
        /* pseudo handles refer to the source process */
        if (h == CURRENT_PROCESS_HANDLE || h == CURRENT_THREAD_HANDLE) {
            struct kobj *o = handle_get(sp, h, -1);
            u32 nh = o ? handle_alloc(dp, o, ARG(4)) : 0;
            if (o && !nh)
                kobj_unref(o);
            ret = nh ? 0 : E(ERROR_INVALID_HANDLE);
            proc_unpin(sp);
            proc_unpin(dp);
            if (ARG(3))
                copy_to_user(ARG(3), &nh, 4);
            break;
        }
        u32 nh = handle_dup(sp, h, dp, ARG(4), ARG(5) & 1);
        proc_unpin(sp);
        proc_unpin(dp);
        ret = nh ? 0 : E(ERROR_INVALID_HANDLE);
        if (ARG(3))
            copy_to_user(ARG(3), &nh, 4);
        break;
    }
    case SYS_WAIT_ADDRESS:
        ret = sys_wait_address(ARG(0), ARG(1), ARG(2));
        break;
    case SYS_WAKE_ADDRESS:
        ret = sys_wake_address(ARG(0), ARG(1));
        break;

    /* ---------------------------------------------------------- modules */
    case SYS_LOAD_LIBRARY: {
        char name[MAX_PATH];
        if (strncpy_from_user(name, ARG(0), sizeof name) < 0) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        refresh_cwd();
        struct inf_init_entry mods[16];
        int nnew = 0;
        u32 base = 0;
        int rr = pe_load_library(p, name, &base, mods, ARG(2) < 16 ? ARG(2) : 16, &nnew);
        if (rr < 0) {
            ret = (u32)rr;
            break;
        }
        if (ARG(1) && nnew)
            copy_to_user(ARG(1), mods, nnew * sizeof mods[0]);
        if (ARG(3))
            copy_to_user(ARG(3), &nnew, 4);
        ret = base;
        break;
    }
    case SYS_FREE_LIBRARY:
        ret = 0;    /* modules stay mapped until the process ends */
        break;
    case SYS_GET_MODULE: {
        if (!ARG(0)) {
            ret = p->image_base;
            break;
        }
        char name[MAX_PATH];
        strncpy_from_user(name, ARG(0), sizeof name);
        struct module *m = module_find(p, name);
        if (!m) {
            /* the exe itself by name */
            const char *b = strrchr(p->path, '\\');
            b = b ? b + 1 : p->path;
            char want[MAX_PATH];
            strlcpy(want, name, sizeof want);
            const char *wb = strrchr(want, '\\');
            wb = wb ? wb + 1 : want;
            if (!stricmp(wb, b) || (!strchr(wb, '.') && !strnicmp(wb, b, strlen(wb)) && b[strlen(wb)] == '.'))
                ret = p->image_base;
            else
                ret = 0;
            break;
        }
        ret = m->base;
        break;
    }
    case SYS_MODULE_NAME: {
        const char *path = NULL;
        if (!ARG(0) || ARG(0) == p->image_base)
            path = p->path;
        else {
            struct list *it;
            struct list *lists[2] = { &p->modules, &shared_modules };
            for (int k = 0; k < 2 && !path; k++)
                list_for_each(it, lists[k]) {
                    struct module *m = container_of(it, struct module, link);
                    if (m->base == ARG(0)) {
                        path = m->path;
                        break;
                    }
                }
        }
        if (!path) {
            ret = E(ERROR_MOD_NOT_FOUND);
            break;
        }
        u32 l = strlen(path);
        u32 cap = ARG(2);
        if (cap) {
            u32 c = MIN(l, cap - 1);
            copy_to_user(ARG(1), path, c);
            u8 z = 0;
            copy_to_user(ARG(1) + c, &z, 1);
            ret = c;
        }
        break;
    }
    case SYS_MODULE_LIST: {
        u32 idx = ARG(0), k = 0;
        ret = E(ERROR_NO_MORE_FILES);
        struct list *it;
        struct list *lists[2] = { &p->modules, &shared_modules };
        for (int L = 0; L < 2; L++)
            list_for_each(it, lists[L]) {
                if (k++ != idx)
                    continue;
                struct module *m = container_of(it, struct module, link);
                struct inf_modinfo mi;
                memset(&mi, 0, sizeof mi);
                mi.base = m->base;
                mi.size = m->size;
                mi.entry = m->entry;
                strlcpy(mi.name, m->name, sizeof mi.name);
                strlcpy(mi.path, m->path, sizeof mi.path);
                copy_to_user(ARG(1), &mi, sizeof mi);
                ret = 0;
            }
        break;
    }

    /* ---------------------------------------------------------- time, system */
    case SYS_GET_TIME: {
        u64 now = time_unix();
        struct datetime dt;
        unix_to_datetime(now, &dt);
        struct inf_time t = { dt.year, dt.month, dt.dow, dt.day, dt.hour, dt.minute, dt.second,
                              (unsigned short)(ticks % 1000) };
        copy_to_user(ARG(0), &t, sizeof t);
        break;
    }
    case SYS_TICKS: {
        u64 t = time_ms();
        if (ARG(0))
            copy_to_user(ARG(0), &t, 8);
        ret = (u32)t;
        break;
    }
    case SYS_PERF_COUNTER: {
        u64 v[2];
        v[0] = time_us();
        v[1] = 1000000;
        copy_to_user(ARG(0), &v[0], 8);
        if (ARG(1))
            copy_to_user(ARG(1), &v[1], 8);
        break;
    }
    case SYS_DEBUG_PRINT: {
        char msg[512];
        if (!log_rate_ok(p))
            break;
        if (strncpy_from_user(msg, ARG(1), sizeof msg) >= 0) {
            int ch = ARG(0) < LOG_NCHAN ? (int)ARG(0) : LOG_APP;
            klog(ch, "[%s] %s", p->name, msg);
        }
        break;
    }
    case SYS_SYSTEM_INFO: {
        struct inf_sysinfo si;
        memset(&si, 0, sizeof si);
        si.version = 0x03950004;
        si.uptime_ms = (u32)ticks;
        si.cpu_mhz = (u32)udiv64(cpu.tsc_hz, 1000000, NULL);
        si.cpu_family = cpu.family;
        si.cpu_model = cpu.model;
        strlcpy(si.cpu_vendor, cpu.vendor, sizeof si.cpu_vendor);
        strlcpy(si.cpu_brand, cpu.brand, sizeof si.cpu_brand);
        si.mem_total_kb = pmm_total_pages() * 4;
        si.mem_free_kb = pmm_free_pages() * 4;
        struct list *it;
        u32 f = irq_save();
        list_for_each(it, &all_processes) si.nprocs++;
        list_for_each(it, &all_threads) si.nthreads++;
        irq_restore(f);
        si.features = (cpu.mmx ? 1 : 0) | (cpu.sse ? 2 : 0) | (cpu.sse2 ? 4 : 0) | (cpu.tsc ? 8 : 0) |
                      (cpu.cmov ? 16 : 0) | (cpu.fxsr ? 32 : 0);
        copy_to_user(ARG(0), &si, sizeof si);
        break;
    }
    case SYS_SHUTDOWN: {
        extern void system_shutdown(int mode);
        klog(LOG_SYS, "%s requested %s", p->name, ARG(0) == 2 ? "shutdown" : "restart");
        system_shutdown(ARG(0) == 2 ? 2 : 1);
        break;
    }
    case SYS_DEVICE_INFO: {
        struct device *d = device_get(ARG(0));
        if (!d) {
            ret = E(ERROR_NO_MORE_FILES);
            break;
        }
        struct device_info di;
        memset(&di, 0, sizeof di);
        di.id = d->id;
        di.cls = d->cls;
        strlcpy(di.driver, d->driver, sizeof di.driver);
        strlcpy(di.desc, d->desc, sizeof di.desc);
        strlcpy(di.status, d->status, sizeof di.status);
        di.irq = d->irq;
        di.dma = d->dma;
        di.io_base = d->io_base;
        di.io_len = d->io_len;
        di.io2_base = d->io2_base;
        di.io2_len = d->io2_len;
        di.mem_base = d->mem_base;
        di.mem_len = d->mem_len;
        di.is_pci = d->is_pci;
        di.bus = d->bus;
        di.slot = d->slot;
        di.func = d->func;
        di.vendor = d->vendor;
        di.device = d->device;
        di.pci_class = d->pci_class;
        di.pci_subclass = d->pci_subclass;
        di.prog_if = d->prog_if;
        di.revision = d->revision;
        di.working = d->working;
        di.problem = d->problem;
        di.parent = d->parent;
        copy_to_user(ARG(1), &di, sizeof di);
        ret = device_count();
        break;
    }
    case SYS_LOG_READ: {
        if ((int)ARG(0) < -1 || (int)ARG(0) >= LOG_NCHAN || !ARG(2)) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        u32 cap = MIN(ARG(2), 256u * 1024);
        char *buf = vmalloc(cap + 1);
        if (!buf) {
            ret = E(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        size_t l = log_snapshot((int)ARG(0), buf, cap);
        if (copy_to_user(ARG(1), buf, l + 1) < 0)
            l = (size_t)E(ERROR_NOACCESS);
        vfree(buf);
        ret = l;
        break;
    }
    case SYS_IRQ_STATS: {
        copy_to_user(ARG(0), (void *)irq_counts, 64);
        if (ARG(1)) {
            char names[16 * 32];
            memset(names, 0, sizeof names);
            for (int i = 0; i < 16; i++)
                if (irq_names[i])
                    strlcpy(names + i * 32, irq_names[i], 32);
            copy_to_user(ARG(1), names, sizeof names);
        }
        break;
    }
    case SYS_RANDOM: {
        u8 buf[256];
        u32 cnt = MIN(ARG(1), 256u);
        static u32 seed;
        if (!seed)
            seed = (u32)rdtsc();
        for (u32 i = 0; i < cnt; i++) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            seed += (u32)rdtsc();
            buf[i] = seed >> 11;
        }
        copy_to_user(ARG(0), buf, cnt);
        break;
    }

    case SYS_GET_FONT: {
        const u8 *src = ARG(0) == 0 ? bootinfo->font16 : ARG(0) == 1 ? bootinfo->font14 : bootinfo->font8;
        u32 sz = ARG(0) == 0 ? 4096 : ARG(0) == 1 ? 3584 : 2048;
        copy_to_user(ARG(1), src, MIN(sz, ARG(2)));
        ret = sz;
        break;
    }
    case SYS_USER_LOCK: {
        /* GDI32 names its lock word once, at system start; nobody may move
         * it afterwards (the kernel clears it for threads that die holding
         * it, so a forged address would be a write anywhere) */
        extern u32 user_lock_addr;
        u32 a0 = ARG(0), probe;
        if (user_lock_addr || a0 < SHARED_BASE || a0 > SHARED_END - 8 || (a0 & 3) ||
            copy_from_user(&probe, a0, 4) < 0) {
            ret = E(ERROR_ACCESS_DENIED);
            break;
        }
        user_lock_addr = a0;
        break;
    }
    case SYS_SHELL_READY: {
        extern u32 shell_pid;
        if (stricmp(p->path, "C:\\INFINITY\\SYSTEM\\INFSHELL.EXE")) {
            ret = E(ERROR_ACCESS_DENIED);   /* only the shell is watched and restarted as the shell */
            break;
        }
        shell_pid = p->pid;
        break;
    }

    /* ---------------------------------------------------------- display/input */
    case SYS_DISPLAY_INFO:
        ret = disp.info ? (u32)disp.info : 0;
        break;
    case SYS_DISPLAY_SET_MODE:
        ret = display_set_mode(ARG(0), ARG(1));
        break;
    case SYS_DISPLAY_MODES: {
        u32 m[32];
        int cnt = display_list_modes(m, MIN(ARG(1), 32u));
        copy_to_user(ARG(0), m, cnt * 4);
        ret = cnt;
        break;
    }
    case SYS_DISPLAY_KICK:
        /* user32 changed the cursor's image or visibility: redraw it too */
        display_cursor_moved();
        break;
    case SYS_INPUT_READ: {
        struct input_event ev[64];
        int cnt = input_read(ev, MIN(ARG(1), 64u), ARG(2));
        if (cnt > 0)
            copy_to_user(ARG(0), ev, cnt * sizeof ev[0]);
        ret = cnt;
        break;
    }
    case SYS_CURSOR_POS:
        input_cursor_set(ARG(0), ARG(1));
        break;
    case SYS_KEY_STATE:
        copy_to_user(ARG(0), key_down, 256);
        ret = input_mods();
        break;
    case SYS_SAS_WAIT:
        ret = kwait_one(sas_obj, ARG(0)) == WAIT_TIMEOUT ? 1 : 0;
        break;
    case SYS_KSTATS: {
        struct inf_kstats k;
        u32 want = 0;
        if (copy_from_user(&want, ARG(0), 4) < 0 || want < 8) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        kstats_fill(&k);
        ret = copy_to_user(ARG(0), &k, MIN(want, (u32)sizeof k)) < 0 ? E(ERROR_NOACCESS) : 0;
        break;
    }
    case SYS_TIMER_STALLS: {
        struct inf_stalls q;
        memset(&q, 0, sizeof q);
        u32 want = 0;
        if (copy_from_user(&want, ARG(0), 4) < 0 || want < 24) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        copy_from_user(&q, ARG(0), MIN(want, (u32)sizeof q));
        time_stalls(&q);
        q.size = sizeof q;
        ret = copy_to_user(ARG(0), &q, MIN(want, (u32)sizeof q)) < 0 ? E(ERROR_NOACCESS) : 0;
        break;
    }
    case SYS_BEEP: {
        extern void speaker_beep(u32 freq, u32 ms);
        speaker_beep(ARG(0), MIN(ARG(1), 5000u));
        break;
    }

    default:
        if (n >= SYS_REG_OPEN && n < SYS_WAVE_OPEN)
            ret = sys_registry(n, a);
        else if (n >= SYS_WAVE_OPEN && n < SYS_SOCKET)
            ret = sys_sound(n, a);
        else if (n >= SYS_SOCKET && n < SYS_VM_CREATE)
            ret = sys_net(n, a);
        else if (n >= SYS_VM_CREATE && n < SYS_CONSOLE_ALLOC)
            ret = sys_vm86(n, a);
        else if (n >= SYS_CONSOLE_ALLOC && n < SYS_CD_INFO)
            ret = sys_console(n, a);
        else if (n >= SYS_FD_INFO && n <= SYS_FD_SECTOR)
            ret = sys_floppy(n, a);
        else if (n >= SYS_CD_INFO && n < SYS_MAX - 1)
            ret = sys_cdrom(n, a);
        else if (n == SYS_CREATE_PIPE || n == SYS_PIPE_PEEK)
            ret = sys_pipe(n, a);
        else if (n >= SYS_W16_FIRST && n <= SYS_W16_LAST)
            ret = sys_win16(n, a);      /* Win16 LDT management */
        else if (n >= SYS_JOY_FIRST && n <= SYS_JOY_LAST)
            ret = sys_joystick(n, a);
        else {
            klog(LOG_APP, "%s: invalid system call %u", p->name, n);
            ret = E(ERROR_INVALID_FUNCTION);
        }
        break;
    }
    current->in_syscall = 0;
    r->eax = ret;
}

__attribute__((weak)) void speaker_beep(u32 freq, u32 ms)
{
    u32 div = 1193182 / (freq ? freq : 750);
    outb(0x43, 0xB6);
    outb(0x42, div & 0xFF);
    outb(0x42, div >> 8);
    outb(0x61, inb(0x61) | 3);
    thread_sleep(ms);
    outb(0x61, inb(0x61) & ~3);
}
