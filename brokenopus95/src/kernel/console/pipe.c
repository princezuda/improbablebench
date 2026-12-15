/*
 * Anonymous pipes.
 *
 * CreatePipe makes one pipe with two ends. Each end is its own kernel object
 * (KO_PIPE), so the handle table's reference counting says when the last
 * handle to an end is gone: when no write end is left a reader gets end of
 * file once the buffer drains, and when no read end is left a writer gets
 * ERROR_BROKEN_PIPE. Reads block until at least one byte is there; writes
 * block until everything has been copied into the ring.
 *
 * ReadFile / WriteFile / GetFileType on anything that is not a disk file
 * arrive here from the file system calls, so console handles are passed on
 * to the console code from this file too.
 */
#include "console.h"
#include "fs.h"

#define E(x) ((u32)-(x))
#define PIPE_DEFAULT 4096
#define PIPE_MAX     (64 * 1024)

struct pipe {
    struct kmutex_simple lock;
    u8 *buf;
    u32 size, head, count;
    int readers, writers;           /* live end objects */
    struct waitq wq;                /* both directions: data, space, or an end closing */
    struct kobj *rd_obj;            /* for signalling "readable" to WaitForSingleObject */
};

struct pipe_end {
    struct pipe *pp;
    bool write;
};

static void pipe_update_signal(struct pipe *pp)
{
    if (pp->rd_obj)
        pp->rd_obj->signaled = (pp->count > 0 || pp->writers == 0);
    if (pp->rd_obj && pp->rd_obj->signaled)
        kobj_signal(pp->rd_obj);
}

static void pipe_end_destroy(struct kobj *o)
{
    struct pipe_end *e = o->data;
    struct pipe *pp = e->pp;
    kmutex_lock(&pp->lock);
    if (e->write)
        pp->writers--;
    else {
        pp->readers--;
        pp->rd_obj = NULL;
    }
    bool gone = pp->readers <= 0 && pp->writers <= 0;
    if (!gone)
        pipe_update_signal(pp);
    kmutex_unlock(&pp->lock);
    waitq_wake_all(&pp->wq);
    if (gone) {
        kfree(pp->buf);
        kfree(pp);
    }
}

static u32 pipe_create(u32 uout, u32 size)
{
    struct process *p = current->proc;
    if (!size)
        size = PIPE_DEFAULT;
    size = MAX(size, 512u);
    size = MIN(size, (u32)PIPE_MAX);
    struct pipe *pp = kzalloc(sizeof *pp);
    if (!pp)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    pp->buf = kmalloc(size);
    if (!pp->buf) {
        kfree(pp);
        return E(ERROR_NOT_ENOUGH_MEMORY);
    }
    pp->size = size;
    kmutex_init(&pp->lock, "pipe");
    waitq_init(&pp->wq);
    struct kobj *r = kobj_new(KO_PIPE, sizeof(struct pipe_end));
    struct kobj *w = kobj_new(KO_PIPE, sizeof(struct pipe_end));
    if (!r || !w) {
        kfree(r);
        kfree(w);
        kfree(pp->buf);
        kfree(pp);
        return E(ERROR_NOT_ENOUGH_MEMORY);
    }
    ((struct pipe_end *)r->data)->pp = pp;
    ((struct pipe_end *)w->data)->pp = pp;
    ((struct pipe_end *)w->data)->write = true;
    r->destroy = w->destroy = pipe_end_destroy;
    r->manual_reset = w->manual_reset = true;
    w->signaled = 1;
    pp->readers = pp->writers = 1;
    pp->rd_obj = r;
    u32 h[2];
    h[0] = handle_alloc(p, r, 0x80000000u);
    h[1] = handle_alloc(p, w, 0x40000000u);
    if (!h[0] || !h[1] || copy_to_user(uout, h, sizeof h) < 0) {
        if (h[0])
            handle_close(p, h[0]);
        else
            kobj_unref(r);
        if (h[1])
            handle_close(p, h[1]);
        else
            kobj_unref(w);
        return E(ERROR_INVALID_PARAMETER);
    }
    return 0;
}

static bool dying(void) { return current->terminate || (current->proc && current->proc->killed); }

static void pipe_wait(struct pipe *pp, bool (*ready)(struct pipe *))
{
    u32 f = irq_save();
    if (!ready(pp) && !dying())
        waitq_wait(&pp->wq, 250);
    irq_restore(f);
}

static bool can_read(struct pipe *pp) { return pp->count > 0 || pp->writers <= 0; }
static bool can_write(struct pipe *pp) { return pp->count < pp->size || pp->readers <= 0; }

static u32 pipe_read(struct pipe *pp, u32 ubuf, u32 n)
{
    if (!n)
        return 0;
    u8 tmp[512];
    for (;;) {
        kmutex_lock(&pp->lock);
        if (pp->count) {
            u32 k = MIN(n, MIN(pp->count, (u32)sizeof tmp));
            for (u32 i = 0; i < k; i++)
                tmp[i] = pp->buf[(pp->head + i) % pp->size];
            pp->head = (pp->head + k) % pp->size;
            pp->count -= k;
            pipe_update_signal(pp);
            kmutex_unlock(&pp->lock);
            waitq_wake_all(&pp->wq);
            return copy_to_user(ubuf, tmp, k) < 0 ? E(998) : k;
        }
        bool eof = pp->writers <= 0;
        kmutex_unlock(&pp->lock);
        if (eof)
            return E(ERROR_BROKEN_PIPE);
        if (dying())
            return E(ERROR_BROKEN_PIPE);
        pipe_wait(pp, can_read);
    }
}

static u32 pipe_write(struct pipe *pp, u32 ubuf, u32 n)
{
    u32 done = 0;
    u8 tmp[512];
    while (done < n) {
        u32 k = MIN(n - done, (u32)sizeof tmp);
        if (copy_from_user(tmp, ubuf + done, k) < 0)
            return done ? done : E(998);
        u32 put = 0;
        while (put < k) {
            kmutex_lock(&pp->lock);
            if (pp->readers <= 0) {
                kmutex_unlock(&pp->lock);
                return done + put ? done + put : E(ERROR_BROKEN_PIPE);
            }
            u32 room = pp->size - pp->count;
            u32 m = MIN(room, k - put);
            for (u32 i = 0; i < m; i++)
                pp->buf[(pp->head + pp->count + i) % pp->size] = tmp[put + i];
            pp->count += m;
            put += m;
            pipe_update_signal(pp);
            kmutex_unlock(&pp->lock);
            if (m)
                waitq_wake_all(&pp->wq);
            if (put < k) {
                if (dying())
                    return done + put;
                pipe_wait(pp, can_write);
            }
        }
        done += k;
    }
    return done;
}

u32 sys_pipe(u32 n, u32 *a)
{
    struct process *p = current->proc;
    if (n == SYS_CREATE_PIPE)
        return pipe_create(a[0], a[1]);
    u32 h = a[0];
    if (INF_CON_PSEUDO(h) && (n == SYS_FILE_READ || n == SYS_FILE_WRITE || n == SYS_FILE_TYPE))
        return console_pseudo_io(n, a);
    struct kobj *o = handle_get(p, h, -1);
    if (!o)
        return E(ERROR_INVALID_HANDLE);
    u32 ret;
    if (o->type == KO_CONSOLE) {
        if (n == SYS_PIPE_PEEK)
            ret = E(ERROR_INVALID_HANDLE);
        else
            ret = console_file_io(n, a, o);
        kobj_unref(o);
        return ret;
    }
    if (o->type != KO_PIPE) {
        kobj_unref(o);
        return E(ERROR_INVALID_HANDLE);
    }
    struct pipe_end *e = o->data;
    struct pipe *pp = e->pp;
    switch (n) {
    case SYS_FILE_TYPE:
        ret = 3;        /* FILE_TYPE_PIPE */
        break;
    case SYS_FILE_READ:
        ret = e->write ? E(ERROR_ACCESS_DENIED) : pipe_read(pp, a[1], a[2]);
        break;
    case SYS_FILE_WRITE:
        ret = e->write ? pipe_write(pp, a[1], a[2]) : E(ERROR_ACCESS_DENIED);
        break;
    case SYS_PIPE_PEEK:
        kmutex_lock(&pp->lock);
        ret = pp->count;
        if (!pp->count && pp->writers <= 0 && !e->write)
            ret = E(ERROR_BROKEN_PIPE);
        kmutex_unlock(&pp->lock);
        break;
    default:
        ret = E(ERROR_INVALID_FUNCTION);
        break;
    }
    kobj_unref(o);
    return ret;
}
