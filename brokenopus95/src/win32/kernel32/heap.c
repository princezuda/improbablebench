/*
 * Win32 heaps, and Local/Global memory on top of them.
 *
 * Boundary-tag allocator: 8-byte chunk headers, 16-byte granularity, exact
 * free lists up to 1 KB and a size-ordered list above that, coalescing on
 * free. Segments are reserved with VirtualAlloc; their pages are demand-zero
 * so a big segment costs nothing until touched. Blocks above 256 KB get their
 * own reservation.
 *
 * The heap is deliberately forgiving: freeing a pointer that is not a live
 * block (double free, wild pointer) is logged to APP.LOG and ignored instead
 * of corrupting the heap, which keeps many old programs alive.
 */
#include "k32.h"

#define HMAGIC 0x50414548u      /* 'HEAP' */
#define SEG_SIZE (1024 * 1024)
#define HUGE_MIN (256 * 1024)
#define NSMALL 64
#define INUSE 1u
#define PINUSE 2u
#define HUGEBIT 4u
#define SZMASK (~15u)

typedef struct chunk {
    u32 prev_size;
    u32 head;                   /* size | flags */
    struct chunk *fd, *bk;      /* free chunks only */
} chunk;

typedef struct segment {
    struct segment *next;
    u32 size;
    u32 pad[2];
} segment;

typedef struct hugeblk {
    struct hugeblk *next, *prev;
    u32 size;                   /* usable size */
    u32 magic;
} hugeblk;

typedef struct heap {
    u32 magic;
    u32 flags;
    volatile LONG lock;
    u32 reserved_max;
    segment *segs;
    chunk small[NSMALL];        /* list heads (fd/bk used) */
    chunk large;
    hugeblk huge;
    u32 used, allocs;
    struct heap *next;
} heap;

#define CSIZE(c) ((c)->head & SZMASK)
#define MEM(c) ((void *)((u8 *)(c) + 8))
#define CHUNK(p) ((chunk *)((u8 *)(p) - 8))
#define NEXT(c) ((chunk *)((u8 *)(c) + CSIZE(c)))
#define PREV(c) ((chunk *)((u8 *)(c) - (c)->prev_size))

static void lock(heap *h)
{
    if (h->flags & HEAP_NO_SERIALIZE)
        return;
    int spins = 0;
    while (__sync_lock_test_and_set(&h->lock, 1)) {
        if (++spins > 20) {
            SYSCALL0(SYS_YIELD);
            spins = 0;
        }
    }
}

static void unlock(heap *h)
{
    if (h->flags & HEAP_NO_SERIALIZE)
        return;
    __sync_lock_release(&h->lock);
}

static u32 ALIGN_CHUNK(u32 a);
static void list_init(chunk *head) { head->fd = head->bk = head; }
static void unlink_chunk(chunk *c)
{
    c->fd->bk = c->bk;
    c->bk->fd = c->fd;
}

static void insert_free(heap *h, chunk *c)
{
    u32 sz = CSIZE(c);
    chunk *head;
    if (sz / 16 < NSMALL + 1 && sz <= NSMALL * 16) {
        head = &h->small[sz / 16 - 1];
        c->fd = head->fd;
        c->bk = head;
        head->fd->bk = c;
        head->fd = c;
        return;
    }
    /* large list kept in ascending size order: best fit */
    head = &h->large;
    chunk *it = head->fd;
    while (it != head && CSIZE(it) < sz)
        it = it->fd;
    c->fd = it;
    c->bk = it->bk;
    it->bk->fd = c;
    it->bk = c;
}

static void set_free(chunk *c, u32 sz)
{
    c->head = sz | (c->head & PINUSE);
    chunk *n = (chunk *)((u8 *)c + sz);
    n->prev_size = sz;
    n->head &= ~PINUSE;
}

#define HEAP_SHARED_FLAG 0x04000000     /* Windows 95: heap in the shared arena */
static u32 heap_vm(heap *h, u32 size)
{
    if (h && (h->flags & HEAP_SHARED_FLAG))
        return SYSCALL(SYS_SHARED_ALLOC, size);
    return SYSCALL(SYS_VM_ALLOC, 0, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static bool add_segment(heap *h, u32 need)
{
    u32 size = SEG_SIZE;
    while (size < need + 64)
        size *= 2;
    u32 base = heap_vm(h, size);
    if (SYSERR(base) || !base)
        return false;
    segment *s = (segment *)base;
    s->size = size;
    s->next = h->segs;
    h->segs = s;
    /* one free chunk spanning the segment, then a zero-size in-use fence */
    chunk *c = (chunk *)(base + sizeof(segment) + 8 - 8);
    c = (chunk *)ALIGN_CHUNK((u32)c);
    u32 end = base + size - 16;
    u32 csz = (end - (u32)c) & SZMASK;
    c->prev_size = 0;
    c->head = csz | PINUSE;
    chunk *fence = (chunk *)((u8 *)c + csz);
    fence->prev_size = csz;
    fence->head = 0 | INUSE;
    insert_free(h, c);
    return true;
}

static u32 ALIGN_CHUNK(u32 a)
{
    /* chunk headers sit at 8 mod 16 so payloads are 16-byte aligned */
    a = (a + 15) & ~15u;
    return a + 8;
}

static u32 req_size(SIZE_T n)
{
    u32 sz = (n + 8 + 15) & SZMASK;
    if (sz < 32)
        sz = 32;
    return sz;
}

static chunk *find_free(heap *h, u32 sz)
{
    if (sz <= NSMALL * 16) {
        for (u32 i = sz / 16 - 1; i < NSMALL; i++) {
            chunk *head = &h->small[i];
            if (head->fd != head) {
                chunk *c = head->fd;
                unlink_chunk(c);
                return c;
            }
        }
    }
    chunk *head = &h->large;
    for (chunk *c = head->fd; c != head; c = c->fd) {
        if (CSIZE(c) >= sz) {
            unlink_chunk(c);
            return c;
        }
    }
    return NULL;
}

static void *huge_alloc(heap *h, SIZE_T n)
{
    u32 total = (n + sizeof(hugeblk) + 4095) & ~4095u;
    u32 base = heap_vm(h, total);
    if (SYSERR(base) || !base)
        return NULL;
    hugeblk *b = (hugeblk *)base;
    b->size = total - sizeof(hugeblk);
    b->magic = 0x45475548;  /* 'HUGE' */
    b->next = h->huge.next;
    b->prev = &h->huge;
    h->huge.next->prev = b;
    h->huge.next = b;
    return b + 1;
}

static hugeblk *is_huge(heap *h, void *p)
{
    for (hugeblk *b = h->huge.next; b != &h->huge; b = b->next)
        if ((void *)(b + 1) == p)
            return b;
    return NULL;
}

static heap *H(HANDLE hh)
{
    heap *h = (heap *)hh;
    if (!h || h->magic != HMAGIC)
        return NULL;
    return h;
}

HANDLE k32_heap_create(DWORD flags, SIZE_T initial, SIZE_T max)
{
    u32 size = 64 * 1024;
    u32 base = (flags & HEAP_SHARED_FLAG) ? SYSCALL(SYS_SHARED_ALLOC, size)
                                          : SYSCALL(SYS_VM_ALLOC, 0, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (SYSERR(base) || !base)
        return NULL;
    heap *h = (heap *)base;
    memset(h, 0, sizeof *h);
    h->magic = HMAGIC;
    h->flags = flags;
    h->reserved_max = max;
    for (int i = 0; i < NSMALL; i++)
        list_init(&h->small[i]);
    list_init(&h->large);
    h->huge.next = h->huge.prev = &h->huge;
    /* use the rest of the first 64 KB as a small segment */
    segment *s = (segment *)(base + ((sizeof(heap) + 15) & ~15u));
    s->size = size - ((u32)s - base);
    s->next = NULL;
    h->segs = s;
    chunk *c = (chunk *)ALIGN_CHUNK((u32)s + sizeof(segment));
    u32 end = base + size - 16;
    u32 csz = (end - (u32)c) & SZMASK;
    c->prev_size = 0;
    c->head = csz | PINUSE;
    chunk *fence = (chunk *)((u8 *)c + csz);
    fence->prev_size = csz;
    fence->head = INUSE;
    insert_free(h, c);
    return (HANDLE)h;
}

void k32_heap_init(void)
{
    struct inf_peb *peb = inf_peb();
    if (!peb->process_heap)
        peb->process_heap = (u32)k32_heap_create(0, 0, 0);
}

HANDLE WINAPI GetProcessHeap(void)
{
    struct inf_peb *peb = inf_peb();
    if (!peb->process_heap)
        k32_heap_init();
    return (HANDLE)peb->process_heap;
}

DWORD WINAPI GetProcessHeaps(DWORD n, PHANDLE out)
{
    if (n && out)
        out[0] = GetProcessHeap();
    return 1;
}

HANDLE WINAPI HeapCreate(DWORD flags, SIZE_T initial, SIZE_T max) { return k32_heap_create(flags, initial, max); }

BOOL WINAPI HeapDestroy(HANDLE hh)
{
    heap *h = H(hh);
    if (!h || hh == GetProcessHeap())
        return FALSE;
    for (hugeblk *b = h->huge.next; b != &h->huge;) {
        hugeblk *n = b->next;
        SYSCALL(SYS_VM_FREE, (u32)b, 0, MEM_RELEASE);
        b = n;
    }
    for (segment *s = h->segs; s;) {
        segment *n = s->next;
        if ((u32)s < (u32)h || (u32)s >= (u32)h + 65536)
            SYSCALL(SYS_VM_FREE, (u32)s, 0, MEM_RELEASE);
        s = n;
    }
    h->magic = 0;
    SYSCALL(SYS_VM_FREE, (u32)h, 0, MEM_RELEASE);
    return TRUE;
}

LPVOID WINAPI HeapAlloc(HANDLE hh, DWORD flags, SIZE_T n)
{
    heap *h = H(hh);
    if (!h) {
        set_last_error(ERROR_INVALID_HANDLE);
        return NULL;
    }
    if (n > 0x7FFFFFF0u) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    void *p = NULL;
    lock(h);
    if (n >= HUGE_MIN) {
        p = huge_alloc(h, n);
    } else {
        u32 sz = req_size(n);
        chunk *c = find_free(h, sz);
        if (!c && add_segment(h, sz))
            c = find_free(h, sz);
        if (c) {
            u32 csz = CSIZE(c);
            if (csz - sz >= 32) {
                /* split */
                chunk *rest = (chunk *)((u8 *)c + sz);
                rest->head = (csz - sz) | PINUSE;
                set_free(rest, csz - sz);
                insert_free(h, rest);
                c->head = sz | INUSE | (c->head & PINUSE);
            } else {
                c->head |= INUSE;
                NEXT(c)->head |= PINUSE;
            }
            p = MEM(c);
            h->used += CSIZE(c);
            h->allocs++;
        }
    }
    unlock(h);
    if (!p) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        if ((flags | h->flags) & HEAP_GENERATE_EXCEPTIONS)
            RaiseException(STATUS_NO_MEMORY, 0, 0, NULL);
        return NULL;
    }
    if (flags & HEAP_ZERO_MEMORY)
        memset(p, 0, n);
    return p;
}

static bool valid_chunk(heap *h, chunk *c)
{
    if (((u32)c & 15) != 8)
        return false;
    if (!(c->head & INUSE))
        return false;
    u32 sz = CSIZE(c);
    if (sz < 32 || sz > 64 * 1024 * 1024)
        return false;
    chunk *n = NEXT(c);
    if (!(n->head & PINUSE))
        return false;
    return true;
}

BOOL WINAPI HeapFree(HANDLE hh, DWORD flags, LPVOID p)
{
    heap *h = H(hh);
    if (!p)
        return TRUE;
    if (!h)
        return FALSE;
    lock(h);
    hugeblk *b = is_huge(h, p);
    if (b) {
        b->prev->next = b->next;
        b->next->prev = b->prev;
        unlock(h);
        SYSCALL(SYS_VM_FREE, (u32)b, 0, MEM_RELEASE);
        return TRUE;
    }
    chunk *c = CHUNK(p);
    if (!valid_chunk(h, c)) {
        unlock(h);
        inf_log("HeapFree: %p is not a live block (double free or bad pointer), ignored", p);
        set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    u32 sz = CSIZE(c);
    h->used -= sz;
    /* coalesce with the previous and next free chunks */
    if (!(c->head & PINUSE)) {
        chunk *pv = PREV(c);
        unlink_chunk(pv);
        sz += CSIZE(pv);
        c = pv;
    }
    chunk *n = (chunk *)((u8 *)c + sz);
    if (!(n->head & INUSE) && CSIZE(n)) {
        unlink_chunk(n);
        sz += CSIZE(n);
    }
    c->head = sz | (c->head & PINUSE);
    set_free(c, sz);
    insert_free(h, c);
    unlock(h);
    return TRUE;
}

SIZE_T WINAPI HeapSize(HANDLE hh, DWORD flags, LPCVOID p)
{
    heap *h = H(hh);
    if (!h || !p)
        return (SIZE_T)-1;
    hugeblk *b = is_huge(h, (void *)p);
    if (b)
        return b->size;
    chunk *c = CHUNK(p);
    if (!valid_chunk(h, c))
        return (SIZE_T)-1;
    return CSIZE(c) - 8;
}

LPVOID WINAPI HeapReAlloc(HANDLE hh, DWORD flags, LPVOID p, SIZE_T n)
{
    heap *h = H(hh);
    if (!h)
        return NULL;
    if (!p)
        return HeapAlloc(hh, flags, n);
    SIZE_T old = HeapSize(hh, 0, p);
    if (old == (SIZE_T)-1) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (n <= old && !is_huge(h, p)) {
        /* shrink in place */
        return p;
    }
    if (!is_huge(h, p)) {
        /* try to grow into a free neighbour */
        lock(h);
        chunk *c = CHUNK(p);
        u32 need = req_size(n);
        chunk *nx = NEXT(c);
        if (!(nx->head & INUSE) && CSIZE(nx) && CSIZE(c) + CSIZE(nx) >= need) {
            u32 total = CSIZE(c) + CSIZE(nx);
            unlink_chunk(nx);
            h->used += total - CSIZE(c);
            if (total - need >= 32) {
                chunk *rest = (chunk *)((u8 *)c + need);
                rest->head = (total - need) | PINUSE;
                set_free(rest, total - need);
                insert_free(h, rest);
                c->head = need | INUSE | (c->head & PINUSE);
                h->used -= total - need;
            } else {
                c->head = total | INUSE | (c->head & PINUSE);
                NEXT(c)->head |= PINUSE;
            }
            unlock(h);
            if (flags & HEAP_ZERO_MEMORY)
                memset((u8 *)p + old, 0, n - old);
            return p;
        }
        unlock(h);
    }
    if (flags & HEAP_REALLOC_IN_PLACE_ONLY) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    void *q = HeapAlloc(hh, flags & ~HEAP_ZERO_MEMORY, n);
    if (!q)
        return NULL;
    memcpy(q, p, old < n ? old : n);
    if ((flags & HEAP_ZERO_MEMORY) && n > old)
        memset((u8 *)q + old, 0, n - old);
    HeapFree(hh, 0, p);
    return q;
}

BOOL WINAPI HeapValidate(HANDLE hh, DWORD flags, LPCVOID p)
{
    heap *h = H(hh);
    if (!h)
        return FALSE;
    if (!p)
        return TRUE;
    return is_huge(h, (void *)p) || valid_chunk(h, CHUNK(p));
}

SIZE_T WINAPI HeapCompact(HANDLE h, DWORD f) { return 1024 * 1024; }
BOOL WINAPI HeapLock(HANDLE hh)
{
    heap *h = H(hh);
    if (h)
        lock(h);
    return h != NULL;
}
BOOL WINAPI HeapUnlock(HANDLE hh)
{
    heap *h = H(hh);
    if (h)
        unlock(h);
    return h != NULL;
}
BOOL WINAPI HeapWalk(HANDLE h, LPPROCESS_HEAP_ENTRY e)
{
    set_last_error(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

void *k32_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n); }
void k32_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ Local / Global */
#define HMOVE 0x4D4E4448u   /* 'HDNM' */

typedef struct movhandle {
    void *ptr;                  /* the handle value is the address of this field */
    u32 magic;
    u32 flags;
    u32 locks;
} movhandle;

static movhandle *as_moveable(HGLOBAL h)
{
    movhandle *m = (movhandle *)h;
    if (!h || ((u32)h & 3))
        return NULL;
    /* a moveable handle points into the heap at an entry with our magic */
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(m, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)
        return NULL;
    return m->magic == HMOVE ? m : NULL;
}

HGLOBAL WINAPI GlobalAlloc(UINT flags, SIZE_T n)
{
    DWORD hf = (flags & GMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0;
    if (!(flags & GMEM_MOVEABLE)) {
        void *p = HeapAlloc(GetProcessHeap(), hf, n ? n : 1);
        return (HGLOBAL)p;
    }
    movhandle *m = HeapAlloc(GetProcessHeap(), 0, sizeof *m);
    if (!m)
        return NULL;
    m->magic = HMOVE;
    m->flags = flags;
    m->locks = 0;
    m->ptr = NULL;
    if (n || !(flags & GMEM_DISCARDABLE)) {
        /* data carries a back pointer to its handle */
        u32 *d = HeapAlloc(GetProcessHeap(), hf, (n ? n : 1) + 8);
        if (!d) {
            HeapFree(GetProcessHeap(), 0, m);
            return NULL;
        }
        d[0] = (u32)m;
        d[1] = HMOVE;
        m->ptr = d + 2;
    }
    return (HGLOBAL)m;
}

LPVOID WINAPI GlobalLock(HGLOBAL h)
{
    movhandle *m = as_moveable(h);
    if (!m)
        return (LPVOID)h;
    m->locks++;
    return m->ptr;
}

BOOL WINAPI GlobalUnlock(HGLOBAL h)
{
    movhandle *m = as_moveable(h);
    if (!m)
        return FALSE;
    if (m->locks)
        m->locks--;
    if (!m->locks)
        set_last_error(NO_ERROR);
    return m->locks != 0;
}

HGLOBAL WINAPI GlobalHandle(LPCVOID p)
{
    if (!p)
        return NULL;
    u32 *d = (u32 *)p - 2;
    if (HeapValidate(GetProcessHeap(), 0, d) && d[1] == HMOVE) {
        movhandle *m = (movhandle *)d[0];
        if (as_moveable((HGLOBAL)m) && m->ptr == p)
            return (HGLOBAL)m;
    }
    return (HGLOBAL)p;
}

SIZE_T WINAPI GlobalSize(HGLOBAL h)
{
    movhandle *m = as_moveable(h);
    if (m) {
        if (!m->ptr)
            return 0;
        SIZE_T s = HeapSize(GetProcessHeap(), 0, (u32 *)m->ptr - 2);
        return s == (SIZE_T)-1 ? 0 : s - 8;
    }
    SIZE_T s = HeapSize(GetProcessHeap(), 0, h);
    return s == (SIZE_T)-1 ? 0 : s;
}

HGLOBAL WINAPI GlobalReAlloc(HGLOBAL h, SIZE_T n, UINT flags)
{
    movhandle *m = as_moveable(h);
    if (flags & GMEM_MODIFY) {
        if (m)
            m->flags = (m->flags & ~GMEM_DISCARDABLE) | (flags & GMEM_DISCARDABLE);
        return h;
    }
    DWORD hf = (flags & GMEM_ZEROINIT) ? HEAP_ZERO_MEMORY : 0;
    if (m) {
        if (!m->ptr)
            return GlobalAlloc(m->flags | flags, n) ? h : NULL;
        u32 *d = (u32 *)m->ptr - 2;
        u32 *nd = HeapReAlloc(GetProcessHeap(), hf, d, (n ? n : 1) + 8);
        if (!nd)
            return NULL;
        m->ptr = nd + 2;
        return h;
    }
    if (flags & GMEM_MOVEABLE || 1)
        return (HGLOBAL)HeapReAlloc(GetProcessHeap(), hf, h, n ? n : 1);
}

HGLOBAL WINAPI GlobalFree(HGLOBAL h)
{
    if (!h)
        return NULL;
    movhandle *m = as_moveable(h);
    if (m) {
        if (m->ptr)
            HeapFree(GetProcessHeap(), 0, (u32 *)m->ptr - 2);
        m->magic = 0;
        HeapFree(GetProcessHeap(), 0, m);
        return NULL;
    }
    return HeapFree(GetProcessHeap(), 0, h) ? NULL : h;
}

UINT WINAPI GlobalFlags(HGLOBAL h)
{
    movhandle *m = as_moveable(h);
    if (!m)
        return 0;
    return (m->locks & 0xFF) | ((m->flags & GMEM_DISCARDABLE) ? GMEM_DISCARDABLE : 0) |
           (m->ptr ? 0 : GMEM_DISCARDED);
}

SIZE_T WINAPI GlobalCompact(DWORD n) { return 16 * 1024 * 1024; }
void WINAPI GlobalFix(HGLOBAL h) { GlobalLock(h); }
void WINAPI GlobalUnfix(HGLOBAL h) { GlobalUnlock(h); }
LPVOID WINAPI GlobalWire(HGLOBAL h) { return GlobalLock(h); }
BOOL WINAPI GlobalUnWire(HGLOBAL h) { return GlobalUnlock(h); }

HLOCAL WINAPI LocalAlloc(UINT flags, SIZE_T n)
{
    UINT g = (flags & LMEM_MOVEABLE ? GMEM_MOVEABLE : 0) | (flags & LMEM_ZEROINIT ? GMEM_ZEROINIT : 0) |
             (flags & LMEM_DISCARDABLE ? GMEM_DISCARDABLE : 0);
    return (HLOCAL)GlobalAlloc(g, n);
}
LPVOID WINAPI LocalLock(HLOCAL h) { return GlobalLock((HGLOBAL)h); }
BOOL WINAPI LocalUnlock(HLOCAL h) { return GlobalUnlock((HGLOBAL)h); }
HLOCAL WINAPI LocalHandle(LPCVOID p) { return (HLOCAL)GlobalHandle(p); }
SIZE_T WINAPI LocalSize(HLOCAL h) { return GlobalSize((HGLOBAL)h); }
HLOCAL WINAPI LocalReAlloc(HLOCAL h, SIZE_T n, UINT flags)
{
    UINT g = (flags & LMEM_MOVEABLE ? GMEM_MOVEABLE : 0) | (flags & LMEM_ZEROINIT ? GMEM_ZEROINIT : 0) |
             (flags & LMEM_MODIFY ? GMEM_MODIFY : 0);
    return (HLOCAL)GlobalReAlloc((HGLOBAL)h, n, g);
}
HLOCAL WINAPI LocalFree(HLOCAL h) { return (HLOCAL)GlobalFree((HGLOBAL)h); }
UINT WINAPI LocalFlags(HLOCAL h) { return GlobalFlags((HGLOBAL)h); }
SIZE_T WINAPI LocalCompact(UINT n) { return 16 * 1024 * 1024; }
SIZE_T WINAPI LocalShrink(HLOCAL h, UINT n) { return 16 * 1024 * 1024; }

/* ------------------------------------------------------------------ virtual memory */
LPVOID WINAPI VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD prot)
{
    u32 r = SYSCALL(SYS_VM_ALLOC, (u32)addr, size, type, prot);
    if (SYSERR(r) || !r) {
        set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    return (LPVOID)r;
}

BOOL WINAPI VirtualFree(LPVOID addr, SIZE_T size, DWORD type)
{
    return !K32_ERR(SYSCALL(SYS_VM_FREE, (u32)addr, size, type));
}

BOOL WINAPI VirtualProtect(LPVOID addr, SIZE_T size, DWORD prot, PDWORD old)
{
    DWORD o = 0;
    u32 r = SYSCALL(SYS_VM_PROTECT, (u32)addr, size, prot, (u32)&o);
    if (old)
        *old = o;
    return !K32_ERR(r);
}

SIZE_T WINAPI VirtualQuery(LPCVOID addr, PMEMORY_BASIC_INFORMATION mbi, SIZE_T len)
{
    if (len < sizeof(MEMORY_BASIC_INFORMATION))
        return 0;
    u32 r = SYSCALL(SYS_VM_QUERY, (u32)addr, (u32)mbi);
    return SYSERR(r) ? 0 : sizeof(MEMORY_BASIC_INFORMATION);
}

LPVOID WINAPI VirtualAllocEx(HANDLE p, LPVOID a, SIZE_T s, DWORD t, DWORD pr) { return VirtualAlloc(a, s, t, pr); }
BOOL WINAPI VirtualFreeEx(HANDLE p, LPVOID a, SIZE_T s, DWORD t) { return VirtualFree(a, s, t); }
BOOL WINAPI VirtualProtectEx(HANDLE p, LPVOID a, SIZE_T s, DWORD pr, PDWORD o) { return VirtualProtect(a, s, pr, o); }
SIZE_T WINAPI VirtualQueryEx(HANDLE p, LPCVOID a, PMEMORY_BASIC_INFORMATION m, SIZE_T l) { return VirtualQuery(a, m, l); }
BOOL WINAPI VirtualLock(LPVOID a, SIZE_T s) { return TRUE; }
BOOL WINAPI VirtualUnlock(LPVOID a, SIZE_T s) { return TRUE; }

BOOL WINAPI ReadProcessMemory(HANDLE p, LPCVOID a, LPVOID b, SIZE_T n, SIZE_T *got)
{
    u32 r = SYSCALL(SYS_READ_PROCESS_MEMORY, (u32)p, (u32)a, (u32)b, n);
    if (got)
        *got = SYSERR(r) ? 0 : n;
    return !K32_ERR(r);
}

BOOL WINAPI WriteProcessMemory(HANDLE p, LPVOID a, LPCVOID b, SIZE_T n, SIZE_T *put)
{
    u32 r = SYSCALL(SYS_WRITE_PROCESS_MEMORY, (u32)p, (u32)a, (u32)b, n);
    if (put)
        *put = SYSERR(r) ? 0 : n;
    return !K32_ERR(r);
}

BOOL WINAPI FlushInstructionCache(HANDLE p, LPCVOID a, SIZE_T n) { return TRUE; }

/* IsBad*Ptr: probe with VirtualQuery rather than by faulting */
static BOOL bad_range(const void *p, UINT_PTR n, bool write)
{
    if (!n)
        return FALSE;
    if (!p)
        return TRUE;
    u32 a = (u32)p, end = a + n;
    if (end < a)
        return TRUE;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((void *)a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)
            return TRUE;
        DWORD pr = mbi.Protect & 0xFF;
        if (pr == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD))
            return TRUE;
        if (write && (pr == PAGE_READONLY || pr == PAGE_EXECUTE || pr == PAGE_EXECUTE_READ))
            return TRUE;
        a = (u32)mbi.BaseAddress + mbi.RegionSize;
        if (!mbi.RegionSize)
            return TRUE;
    }
    return FALSE;
}
BOOL WINAPI IsBadReadPtr(const void *p, UINT_PTR n) { return bad_range(p, n, false); }
BOOL WINAPI IsBadWritePtr(LPVOID p, UINT_PTR n) { return bad_range(p, n, true); }
BOOL WINAPI IsBadHugeReadPtr(const void *p, UINT_PTR n) { return bad_range(p, n, false); }
BOOL WINAPI IsBadHugeWritePtr(LPVOID p, UINT_PTR n) { return bad_range(p, n, true); }
BOOL WINAPI IsBadCodePtr(FARPROC p) { return bad_range((void *)p, 1, false); }
BOOL WINAPI IsBadStringPtrA(LPCSTR s, UINT_PTR max)
{
    if (!s)
        return TRUE;
    for (UINT_PTR i = 0; i < max; i++) {
        if (((u32)(s + i) & 0xFFF) == 0 || i == 0)
            if (bad_range(s + i, 1, false))
                return TRUE;
        if (!s[i])
            return FALSE;
    }
    return FALSE;
}
BOOL WINAPI IsBadStringPtrW(LPCWSTR s, UINT_PTR max)
{
    if (!s)
        return TRUE;
    for (UINT_PTR i = 0; i < max; i++) {
        if (((u32)(s + i) & 0xFFE) == 0 || i == 0)
            if (bad_range(s + i, 2, false))
                return TRUE;
        if (!s[i])
            return FALSE;
    }
    return FALSE;
}
