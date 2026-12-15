/*
 * Per-process virtual memory: VirtualAlloc-style reservations and commits,
 * demand-zero paging, copy-on-write, sections (shared memory and mapped
 * files) and the page fault handler that ties them together. The shared
 * arena (0x80000000-0xBFFFFFFF) is one more address space whose page tables
 * are shared by every process.
 */
#include "kernel.h"
#include "proc.h"
#include "fs.h"

struct process shared_space;
static bool shared_init_done;
int copy_user_asm(void *dst, const void *src, u32 n);
int strncpy_user_asm(char *dst, const char *src, u32 n);

static void shared_init(void)
{
    if (shared_init_done)
        return;
    memset(&shared_space, 0, sizeof shared_space);
    strcpy(shared_space.name, "shared arena");
    shared_space.pd = kernel_pd;
    shared_space.pd_phys = kernel_pd_phys;
    list_init(&shared_space.regions);
    list_init(&shared_space.threads);
    list_init(&shared_space.modules);
    kmutex_init(&shared_space.vm_lock, "sharedvm");
    shared_init_done = true;
}

static struct process *space_for(struct process *p, u32 addr)
{
    if (addr >= SHARED_BASE && addr < SHARED_END) {
        shared_init();
        return &shared_space;
    }
    return p;
}

static u32 prot_to_pte(u32 prot)
{
    prot &= 0xFF;
    switch (prot) {
    case PAGE_NOACCESS:
        return 0;
    case PAGE_READONLY:
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:
        return PTE_P | PTE_U;
    default:
        return PTE_P | PTE_U | PTE_W;
    }
}

/* ------------------------------------------------------------------ commit charge
 * Committed memory is charged when it is committed, not when it is first
 * touched, so a program that commits more than the machine has is refused
 * at VirtualAlloc (ERROR_COMMITMENT_LIMIT) instead of every process finding
 * out later, at some random page fault. The limit is what was free once the
 * kernel had started, less a reserve for the kernel's own growth (heap,
 * page tables, kernel stacks, disk cache); one process may take at most
 * three quarters of it, and a big one never the last COMMIT_HEADROOM, so the
 * rest of the system always has room to run. */
u32 vm_commit_pages, vm_commit_limit, vm_commit_peak;
#define COMMIT_BIG_PAGES 8192       /* 32 MB: past this a process is a big one */
#define COMMIT_HEADROOM  6144       /* 24 MB a big process leaves to everyone else */

static void commit_init(void)
{
    if (vm_commit_limit)
        return;
    u32 total = pmm_total_pages(), free = pmm_free_pages();
    u32 reserve = MAX(total / 10, 2048u);
    vm_commit_limit = free > reserve + 1024 ? free - reserve : 1024;
    klog(LOG_SYS, "VM: commit limit %u KB (%u KB free, %u KB kept for the kernel)", vm_commit_limit * 4, free * 4,
         reserve * 4);
}

/* sp is the address space the pages are in; private pages also count
 * against the process's own share */
static bool commit_charge(struct process *p, struct process *sp, u32 pages)
{
    if (!pages)
        return true;
    commit_init();
    u32 f = irq_save();
    bool priv = sp == p && p && p->type != PROC_KERNEL;
    /* a process that is already big may not take the system's last
     * COMMIT_HEADROOM: the rest of the system (the desktop, a program
     * starting a thread) must still find memory while one program hogs */
    bool big = priv && p->mem_committed / PAGE_SIZE + pages > COMMIT_BIG_PAGES;
    if (vm_commit_pages + pages > vm_commit_limit || vm_commit_pages + pages < vm_commit_pages ||
        (priv && p->mem_committed / PAGE_SIZE + pages > vm_commit_limit / 4 * 3) ||
        (big && vm_commit_pages + pages + COMMIT_HEADROOM > vm_commit_limit)) {
        irq_restore(f);
        static u64 last;
        if (ticks - last >= 1000) {
            last = ticks;
            klog(LOG_FAULT, "VM: %s asked to commit %u KB more: refused (process %u KB, system %u of %u KB)",
                 p ? p->name : "?", pages * 4, p ? p->mem_committed / 1024 : 0, vm_commit_pages * 4,
                 vm_commit_limit * 4);
        }
        return false;
    }
    vm_commit_pages += pages;
    if (vm_commit_pages > vm_commit_peak)
        vm_commit_peak = vm_commit_pages;
    if (sp == p && p)
        p->mem_committed += pages * PAGE_SIZE;
    irq_restore(f);
    return true;
}

static void commit_uncharge(struct process *p, struct process *sp, u32 pages)
{
    u32 f = irq_save();
    vm_commit_pages = vm_commit_pages >= pages ? vm_commit_pages - pages : 0;
    if (sp == p && p)
        p->mem_committed = p->mem_committed >= pages * PAGE_SIZE ? p->mem_committed - pages * PAGE_SIZE : 0;
    irq_restore(f);
}

/* committed pages a region is charged for (section views are charged to
 * the section) */
static u32 region_committed(struct vm_region *r)
{
    if (r->section)
        return 0;
    u32 n = 0;
    for (u32 i = 0; i < r->size / PAGE_SIZE; i++)
        if (r->pageinfo[i] & PI_COMMIT)
            n++;
    return n;
}

struct vm_region *vm_find(struct process *p, u32 addr)
{
    p = space_for(p, addr);
    struct list *it;
    list_for_each(it, &p->regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        if (addr >= r->base && addr < r->base + r->size)
            return r;
    }
    return NULL;
}

/* vm_find for callers outside this file: the region list changes under
 * other threads (a thread's exit frees its stack), so look it up with the
 * lock held and hand back copies. The section object comes referenced. */
bool vm_region_of(struct process *p, u32 addr, u32 *base, struct kobj **section)
{
    struct process *sp = space_for(p, addr);
    kmutex_lock(&sp->vm_lock);
    struct vm_region *r = vm_find(sp, addr);
    if (r) {
        if (base)
            *base = r->base;
        if (section) {
            *section = r->section ? r->section->obj : NULL;
            if (*section)
                kobj_ref(*section);
        }
    }
    kmutex_unlock(&sp->vm_lock);
    return r != NULL;
}

static void region_insert(struct process *p, struct vm_region *nr)
{
    struct list *it;
    list_for_each(it, &p->regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        if (r->base > nr->base)
            break;
    }
    nr->link.next = it;
    nr->link.prev = it->prev;
    it->prev->next = &nr->link;
    it->prev = &nr->link;
}

static bool range_free(struct process *p, u32 base, u32 size)
{
    struct list *it;
    list_for_each(it, &p->regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        if (base < r->base + r->size && r->base < base + size)
            return false;
    }
    return true;
}

u32 vm_find_free(struct process *p, u32 size, u32 lo, u32 hi)
{
    /* 64 KB allocation granularity, like Win32 */
    size = ALIGN_UP(size, PAGE_SIZE);
    for (u32 a = ALIGN_UP(lo, 0x10000); a + size <= hi && a + size > a; a += 0x10000) {
        if (range_free(p, a, size))
            return a;
    }
    return 0;
}

static struct vm_region *region_new(u32 base, u32 size, u32 type, u32 prot)
{
    struct vm_region *r = kzalloc(sizeof *r);
    if (!r)
        return NULL;
    r->base = base;
    r->size = size;
    r->type = type;
    r->alloc_prot = prot;
    u32 pages = size / PAGE_SIZE;
    r->pageinfo = kmalloc(pages * 2);   /* kmalloc goes to vmalloc for big ones, and counts them */
    if (!r->pageinfo) {
        kfree(r);
        return NULL;
    }
    memset(r->pageinfo, 0, pages * 2);
    return r;
}

static void region_free(struct vm_region *r)
{
    kfree(r->pageinfo);
    kfree(r);
}

u32 vm_alloc(struct process *p, u32 addr, u32 size, u32 type, u32 prot)
{
    if (!size || size > 0x7FFF0000u)
        return 0;
    struct process *sp = addr ? space_for(p, addr) : p;
    bool internal_shared = (type & 0x80000000u) != 0;
    if (internal_shared) {       /* internal: allocate in the shared arena */
        shared_init();
        sp = &shared_space;
        type &= ~0x80000000u;
    }
    /* internal: reserve exactly the pages asked for, not a 64 KB granule (TEBs) */
    bool exact = (type & 0x40000000u) != 0;
    type &= ~0x40000000u;
    /* nothing may be placed over the kernel or wrap around the top */
    if (addr && (addr >= SHARED_END || addr + size < addr || addr + size > SHARED_END))
        return 0;
    if (addr && sp != &shared_space && addr < 0x10000)
        return 0;               /* the first 64 KB stay unmapped: NULL pointers must fault */
    kmutex_lock(&sp->vm_lock);
    u32 result = 0;
    if (type & MEM_RESERVE) {
        u32 base = addr ? ALIGN_DOWN(addr, exact ? PAGE_SIZE : 0x10000) : 0;
        u32 end = ALIGN_UP((addr ? addr : 0) + size, PAGE_SIZE);
        if (!base) {
            u32 lo = sp == &shared_space ? 0x90000000u : 0x00100000u;
            u32 hi = sp == &shared_space ? 0x9FF00000u : 0x7FFD0000u;
            base = vm_find_free(sp, size, lo, hi);
            end = base + ALIGN_UP(size, PAGE_SIZE);
            if (!base)
                goto out;
        }
        if (end <= base)
            goto out;
        u32 rsize = end - base;
        if (sp != &shared_space && base + rsize > USER_END)
            goto out;
        if (sp == &shared_space && (base < SHARED_BASE || base + rsize > SHARED_END))
            goto out;
        if (!range_free(sp, base, rsize))
            goto out;
        if ((type & MEM_COMMIT) && !commit_charge(p, sp, rsize / PAGE_SIZE))
            goto out;
        struct vm_region *r = region_new(base, rsize, MEM_PRIVATE, prot);
        if (!r) {
            if (type & MEM_COMMIT)
                commit_uncharge(p, sp, rsize / PAGE_SIZE);
            goto out;
        }
        r->owner_pid = (sp == &shared_space && !internal_shared && p) ? p->pid : 0;
        region_insert(sp, r);
        if (type & MEM_COMMIT) {
            for (u32 i = 0; i < rsize / PAGE_SIZE; i++)
                r->pageinfo[i] = PI_COMMIT | (prot & PI_PROT);
        }
        result = addr ? addr : base;
    } else if (type & MEM_COMMIT) {
        struct vm_region *r = vm_find(sp, addr);
        if (!r || r->section || size > r->base + r->size - addr)
            goto out;
        u32 start = ALIGN_DOWN(addr, PAGE_SIZE), end = ALIGN_UP(addr + size, PAGE_SIZE);
        u32 newpages = 0;
        for (u32 a = start; a < end; a += PAGE_SIZE)
            if (!(r->pageinfo[(a - r->base) / PAGE_SIZE] & PI_COMMIT))
                newpages++;
        if (!commit_charge(p, sp, newpages))
            goto out;
        for (u32 a = start; a < end; a += PAGE_SIZE) {
            u16 *pi = &r->pageinfo[(a - r->base) / PAGE_SIZE];
            *pi = PI_COMMIT | (prot & PI_PROT);
            /* re-protect an already present page */
            u32 *pte = vmm_pte(sp->pd, a, false);
            if (pte && (*pte & PTE_P)) {
                u32 fl = prot_to_pte(prot);
                if (!fl) {
                    *pte &= ~PTE_P;
                    *pte |= PTE_LAZY;
                } else {
                    *pte = (*pte & ~0xFFF & ~0u) | (fl & 0xFFF) | (*pte & (PTE_KEEP | PTE_COW));
                }
                invlpg(a);
            }
        }
        result = start;
    }
out:
    kmutex_unlock(&sp->vm_lock);
    return result;
}

static void unmap_range(struct process *sp, struct vm_region *r, u32 start, u32 end)
{
    for (u32 a = start; a < end; a += PAGE_SIZE) {
        u32 *pte = vmm_pte(sp->pd, a, false);
        if (!pte || !*pte)
            continue;
        u32 old = *pte;
        *pte = 0;
        invlpg(a);
        if ((old & PTE_P) || (old & PTE_LAZY)) {
            u32 frame = old & ~0xFFF;
            if (frame && !(old & PTE_KEEP))
                pmm_free(frame);
            else if (frame && r->section)
                pmm_free(frame);    /* drop the view's reference */
        }
    }
}

static void writeback_view(struct process *sp, struct vm_region *r)
{
    if (!r->file || !r->writeback)
        return;
    u8 *buf = kmalloc(PAGE_SIZE);
    for (u32 a = r->base; a < r->base + r->size; a += PAGE_SIZE) {
        u32 *pte = vmm_pte(sp->pd, a, false);
        if (!pte || !(*pte & PTE_P) || !(*pte & PTE_D))
            continue;
        memcpy(buf, PHYS2VIRT(*pte & ~0xFFF), PAGE_SIZE);
        vfs_seek(r->file, r->file_off + (a - r->base), SEEK_SET);
        u32 left = r->file->size > r->file_off + (a - r->base) ? r->file->size - r->file_off - (a - r->base) : 0;
        if (left)
            vfs_write(r->file, buf, MIN(left, PAGE_SIZE));
    }
    kfree(buf);
}

static void region_release(struct process *p, struct process *sp, struct vm_region *r)
{
    writeback_view(sp, r);
    unmap_range(sp, r, r->base, r->base + r->size);
    commit_uncharge(p, sp, region_committed(r));
    list_del(&r->link);
    if (r->file)
        vfs_close(r->file);
    if (r->section && r->section->obj)
        kobj_unref(r->section->obj);
    region_free(r);
}

int vm_free(struct process *p, u32 addr, u32 size, u32 type)
{
    if (addr >= SHARED_END)
        return -ERROR_INVALID_PARAMETER;
    struct process *sp = space_for(p, addr);
    kmutex_lock(&sp->vm_lock);
    struct vm_region *r = vm_find(sp, addr);
    int res = -ERROR_INVALID_PARAMETER;
    if (!r)
        goto out;
    if (type & 0x8000) {            /* MEM_RELEASE: whole reservation */
        if (addr != r->base)
            goto out;
        region_release(p, sp, r);
        res = 0;
    } else if (type & 0x4000) {     /* MEM_DECOMMIT */
        if (r->section || (size && size > r->base + r->size - addr))
            goto out;
        u32 start = ALIGN_DOWN(addr, PAGE_SIZE), end = size ? ALIGN_UP(addr + size, PAGE_SIZE) : r->base + r->size;
        if (end > r->base + r->size || end <= start)
            goto out;
        unmap_range(sp, r, start, end);
        u32 n = 0;
        for (u32 a = start; a < end; a += PAGE_SIZE) {
            u16 *pi = &r->pageinfo[(a - r->base) / PAGE_SIZE];
            if (*pi & PI_COMMIT)
                n++;
            *pi = 0;
        }
        commit_uncharge(p, sp, n);
        res = 0;
    }
out:
    kmutex_unlock(&sp->vm_lock);
    return res;
}

/* May user mode change the region at addr? Everything private is the
 * process's own business. In the shared arena the system DLLs (every
 * process runs their code) and other processes' views are off limits. The
 * system's shared heaps (owner 0: USER and GDI keep every window, DC and
 * bitmap there) may only be released whole (VM_CHANGE_RELEASE: a heap's
 * large block is freed at its base by whichever process frees it), never
 * decommitted, re-protected, committed into or written from outside: one
 * stray VirtualFree(MEM_DECOMMIT) or VirtualProtect there would wipe or lock
 * shared state under every program at once. */
bool vm_user_may_change(struct process *p, u32 addr, int op)
{
    if (addr >= SHARED_END)
        return false;
    if (addr < SHARED_BASE)
        return true;
    shared_init();
    kmutex_lock(&shared_space.vm_lock);
    struct vm_region *r = vm_find(&shared_space, addr);
    bool ok = r && r->type != MEM_IMAGE &&
              (r->owner_pid == p->pid || (r->owner_pid == 0 && op == VM_CHANGE_RELEASE && addr == r->base));
    kmutex_unlock(&shared_space.vm_lock);
    return ok;
}

/* a thread stack: pages below the committed top commit themselves on the
 * first touch, down to the last page, which stays reserved as the guard */
void vm_mark_stack(struct process *p, u32 base)
{
    kmutex_lock(&p->vm_lock);
    struct vm_region *r = vm_find(p, base);
    if (r)
        r->stack = true;
    kmutex_unlock(&p->vm_lock);
}

int vm_protect(struct process *p, u32 addr, u32 size, u32 prot, u32 *old)
{
    if (addr >= SHARED_END || !size)
        return -ERROR_INVALID_PARAMETER;
    struct process *sp = space_for(p, addr);
    kmutex_lock(&sp->vm_lock);
    struct vm_region *r = vm_find(sp, addr);
    u32 start = ALIGN_DOWN(addr, PAGE_SIZE), end = ALIGN_UP(addr + size, PAGE_SIZE);
    if (!r || size > r->base + r->size - addr || end > r->base + r->size || end <= start) {
        kmutex_unlock(&sp->vm_lock);
        return -ERROR_INVALID_PARAMETER;
    }
    if (old)
        *old = r->pageinfo[(start - r->base) / PAGE_SIZE] & PI_PROT;
    for (u32 a = start; a < end; a += PAGE_SIZE) {
        u16 *pi = &r->pageinfo[(a - r->base) / PAGE_SIZE];
        if (!(*pi & PI_COMMIT))
            continue;
        *pi = PI_COMMIT | (prot & PI_PROT);
        u32 *pte = vmm_pte(sp->pd, a, false);
        if (pte && (*pte & (PTE_P | PTE_LAZY)) && (*pte & ~0xFFF)) {
            u32 fl = prot_to_pte(prot);
            u32 frame = *pte & ~0xFFF;
            u32 keep = *pte & (PTE_KEEP | PTE_COW | PTE_D | PTE_A);
            if (!fl)
                *pte = frame | PTE_LAZY | keep;     /* no access: keep the frame, trap on touch */
            else
                *pte = frame | fl | keep;
            if (*pte & PTE_COW)
                *pte &= ~PTE_W;
            invlpg(a);
        }
    }
    kmutex_unlock(&sp->vm_lock);
    return 0;
}

struct mbi {
    u32 base, alloc_base, alloc_prot, size, state, prot, type;
};

int vm_query(struct process *p, u32 addr, void *out)
{
    struct mbi *m = out;
    if (addr >= SHARED_END) {
        memset(m, 0, sizeof *m);
        return -ERROR_INVALID_PARAMETER;
    }
    struct process *sp = space_for(p, addr);
    kmutex_lock(&sp->vm_lock);
    struct vm_region *r = vm_find(sp, addr);
    u32 a = ALIGN_DOWN(addr, PAGE_SIZE);
    memset(m, 0, sizeof *m);
    m->base = a;
    if (!r) {
        /* free block: extend to the next region */
        u32 next = sp == &shared_space ? SHARED_END : USER_END;
        struct list *it;
        list_for_each(it, &sp->regions) {
            struct vm_region *q = container_of(it, struct vm_region, link);
            if (q->base > a && q->base < next)
                next = q->base;
        }
        m->size = next - a;
        m->state = MEM_FREE;
        m->prot = PAGE_NOACCESS;
    } else {
        u32 idx = (a - r->base) / PAGE_SIZE;
        u16 pi = r->pageinfo[idx];
        u32 n = 0;
        while (idx + n < r->size / PAGE_SIZE && r->pageinfo[idx + n] == pi)
            n++;
        m->alloc_base = r->base;
        m->alloc_prot = r->alloc_prot;
        m->size = n * PAGE_SIZE;
        m->state = (pi & PI_COMMIT) ? MEM_COMMIT : MEM_RESERVE;
        m->prot = (pi & PI_COMMIT) ? (pi & PI_PROT) : 0;
        m->type = r->type;
    }
    kmutex_unlock(&sp->vm_lock);
    return 0;
}

/* map existing physical frames (image loading) */
static int map_committed(struct process *sp, u32 va, u32 frame, u32 prot)
{
    u32 fl = prot_to_pte(prot);
    if (!fl)
        fl = PTE_U;
    if (!vmm_map(sp->pd, va, frame, (fl | PTE_U) & 0xFFF))
        return -ERROR_NOT_ENOUGH_MEMORY;
    if (!prot_to_pte(prot)) {
        u32 *pte = vmm_pte(sp->pd, va, false);
        *pte = (*pte & ~PTE_P) | PTE_LAZY;
        invlpg(va);
    }
    return 0;
}

/* create an image region and make every page present with the given data */
int vm_map_image_pages(struct process *p, u32 base, u32 size, bool shared_arena)
{
    struct process *sp = shared_arena ? (shared_init(), &shared_space) : p;
    kmutex_lock(&sp->vm_lock);
    if (!range_free(sp, base, size)) {
        kmutex_unlock(&sp->vm_lock);
        return -ERROR_ALREADY_EXISTS;
    }
    if (!commit_charge(p, sp, size / PAGE_SIZE)) {
        kmutex_unlock(&sp->vm_lock);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    struct vm_region *r = region_new(base, size, MEM_IMAGE, PAGE_EXECUTE_WRITECOPY);
    if (!r) {
        commit_uncharge(p, sp, size / PAGE_SIZE);
        kmutex_unlock(&sp->vm_lock);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    region_insert(sp, r);
    for (u32 i = 0; i < size / PAGE_SIZE; i++)
        r->pageinfo[i] = PI_COMMIT | PAGE_EXECUTE_READWRITE;
    for (u32 i = 0; i < size / PAGE_SIZE; i++) {
        u32 fr = pmm_alloc_user();
        if (!fr || map_committed(sp, base + i * PAGE_SIZE, fr, PAGE_EXECUTE_READWRITE) < 0) {
            if (fr)
                pmm_free(fr);
            /* give back what was built: the caller treats the image as not mapped */
            region_release(p, sp, r);
            kmutex_unlock(&sp->vm_lock);
            return -ERROR_NOT_ENOUGH_MEMORY;
        }
        memset(PHYS2VIRT(fr), 0, PAGE_SIZE);
    }
    kmutex_unlock(&sp->vm_lock);
    return 0;
}

/* write into another process's memory through its page tables (kernel side) */
int vm_write_remote(struct process *p, u32 va, const void *src, u32 n)
{
    if (va >= SHARED_END || va + n < va || va + n > SHARED_END)
        return -ERROR_ACCESS_DENIED;
    struct process *sp = space_for(p, va);
    const u8 *s = src;
    while (n) {
        u32 pa = vmm_translate(sp->pd, va);
        if (!pa) {
            if (!vm_fault(p, va, 2))
                return -ERROR_ACCESS_DENIED;
            pa = vmm_translate(sp->pd, va);
            if (!pa)
                return -ERROR_ACCESS_DENIED;
        }
        u32 k = MIN(n, PAGE_SIZE - (va & 0xFFF));
        memcpy(PHYS2VIRT(pa), s, k);
        s += k;
        va += k;
        n -= k;
    }
    return 0;
}

int vm_read_remote(struct process *p, u32 va, void *dst, u32 n)
{
    if (va >= SHARED_END || va + n < va || va + n > SHARED_END)
        return -ERROR_ACCESS_DENIED;
    struct process *sp = space_for(p, va);
    u8 *d = dst;
    while (n) {
        u32 pa = vmm_translate(sp->pd, va);
        if (!pa) {
            if (!vm_fault(p, va, 0))
                return -ERROR_ACCESS_DENIED;
            pa = vmm_translate(sp->pd, va);
            if (!pa)
                return -ERROR_ACCESS_DENIED;
        }
        u32 k = MIN(n, PAGE_SIZE - (va & 0xFFF));
        memcpy(d, PHYS2VIRT(pa), k);
        d += k;
        va += k;
        n -= k;
    }
    return 0;
}

/* ReadProcessMemory / WriteProcessMemory. Private memory of the target is
 * fair game (a debugger plants breakpoints in code); in the shared arena
 * only pages the target could write itself, so no process can patch the
 * system DLLs every other process runs. */
int vm_read_user_remote(struct process *p, u32 va, void *dst, u32 n)
{
    return vm_read_remote(p, va, dst, n);
}

int vm_write_user_remote(struct process *p, u32 va, const void *src, u32 n)
{
    if (va >= SHARED_END || va + n < va || va + n > SHARED_END)
        return -ERROR_ACCESS_DENIED;
    for (u32 a = va & ~0xFFFu; a < va + n; a += PAGE_SIZE) {
        if (a < SHARED_BASE)
            continue;
        if (!vm_user_may_change(p, a, VM_CHANGE_MODIFY))
            return -ERROR_ACCESS_DENIED;
        u32 *pte = vmm_pte(kernel_pd, a, false);
        if (pte && (*pte & PTE_P) && !(*pte & PTE_W))
            return -ERROR_ACCESS_DENIED;
        if (a + PAGE_SIZE < a)
            break;
    }
    return vm_write_remote(p, va, src, n);
}

/* grow a thread stack down to the page at va: every reserved page between
 * it and the committed part is committed, so a big frame that skips pages
 * still leaves one contiguous stack. The region's last page never commits. */
static bool stack_grow(struct process *p, struct process *sp, struct vm_region *r, u32 va)
{
    if (!r->stack || va < r->base + PAGE_SIZE)
        return false;
    u32 first = (va - r->base) / PAGE_SIZE, last = first;
    u32 npages = r->size / PAGE_SIZE;
    while (last < npages && !(r->pageinfo[last] & PI_COMMIT))
        last++;
    if (last == npages)
        return false;           /* nothing committed above: not a stack in use */
    if (!commit_charge(p, sp, last - first))
        return false;
    for (u32 i = first; i < last; i++)
        r->pageinfo[i] = PI_COMMIT | PAGE_READWRITE;
    return true;
}

bool vm_fault(struct process *p, u32 addr, u32 err)
{
    if (!p)
        return false;
    struct process *sp = space_for(p, addr);
    if (sp != &shared_space && p->type == PROC_KERNEL)
        return false;
    kmutex_lock(&sp->vm_lock);
    bool ok = false;
    u32 va = ALIGN_DOWN(addr, PAGE_SIZE);
    struct vm_region *r = vm_find(sp, addr);
    if (!r)
        goto out;
    u16 pi = r->pageinfo[(va - r->base) / PAGE_SIZE];
    if (!(pi & PI_COMMIT)) {
        if (!stack_grow(p, sp, r, va))
            goto out;
        pi = r->pageinfo[(va - r->base) / PAGE_SIZE];
    }
    u32 prot = pi & PI_PROT;
    if (prot & PAGE_GUARD) {
        r->pageinfo[(va - r->base) / PAGE_SIZE] &= ~PAGE_GUARD;
        prot &= ~PAGE_GUARD;
        /* guard pages fault once; the caller sees STATUS_GUARD_PAGE_VIOLATION */
        goto out;
    }
    u32 fl = prot_to_pte(prot);
    if (!fl)
        goto out;
    u32 *pte = vmm_pte(sp->pd, va, true);
    if (!pte)
        goto out;
    if (*pte & PTE_P) {
        /* present: write to a read-only page */
        if ((err & 2) && (*pte & PTE_COW) && (fl & PTE_W)) {
            u32 old = *pte & ~0xFFF;
            if (pmm_refcount(old) <= 1) {
                *pte = (*pte | PTE_W) & ~PTE_COW;
            } else {
                u32 nf = pmm_alloc_user();
                if (!nf)
                    goto out;
                memcpy(PHYS2VIRT(nf), PHYS2VIRT(old), PAGE_SIZE);
                pmm_free(old);
                *pte = nf | (fl & 0xFFF);
            }
            invlpg(va);
            ok = true;
        } else if (!(err & 1)) {
            ok = true;      /* raced with another fault */
        } else if ((err & 2) && (fl & PTE_W) && !(*pte & PTE_W) && !(*pte & PTE_COW)) {
            *pte |= PTE_W;  /* protection was relaxed since mapping */
            invlpg(va);
            ok = true;
        }
        goto out;
    }
    u32 frame = *pte & ~0xFFF;
    if ((*pte & PTE_LAZY) && frame) {
        /* frame kept while inaccessible (PAGE_NOACCESS toggled) or a section page */
        *pte = frame | (fl & 0xFFF) | (*pte & (PTE_KEEP | PTE_COW));
        invlpg(va);
        ok = true;
        goto out;
    }
    if (r->section) {
        struct section *s = r->section;
        u32 idx = r->section_off + (va - r->base) / PAGE_SIZE;
        if (idx >= s->npages)
            goto out;
        if (!s->frames[idx]) {
            u32 nf = pmm_alloc_user();
            if (!nf)
                goto out;
            memset(PHYS2VIRT(nf), 0, PAGE_SIZE);
            s->frames[idx] = nf;
        }
        pmm_ref(s->frames[idx]);
        *pte = s->frames[idx] | (fl & 0xFFF);
        invlpg(va);
        ok = true;
        goto out;
    }
    /* demand-zero (or file-backed view) */
    u32 nf = pmm_alloc_user();
    if (!nf) {
        klog(LOG_FAULT, "page fault at %08x in %s: out of memory", addr, p->name);
        goto out;
    }
    memset(PHYS2VIRT(nf), 0, PAGE_SIZE);
    if (r->file) {
        u32 off = r->file_off + (va - r->base);
        if (off < r->file->size) {
            kmutex_unlock(&sp->vm_lock);
            vfs_seek(r->file, off, SEEK_SET);
            vfs_read(r->file, PHYS2VIRT(nf), MIN(PAGE_SIZE, r->file->size - off));
            kmutex_lock(&sp->vm_lock);
        }
    }
    *pte = nf | (fl & 0xFFF);
    invlpg(va);
    ok = true;
out:
    kmutex_unlock(&sp->vm_lock);
    return ok;
}

bool vmm_page_fault(struct regs *r)
{
    u32 addr = read_cr2();
    if (addr >= KERNEL_VBASE)
        return false;
    if (r->eflags & EFLAGS_IF)
        sti_mark();
    if (!current || !current->proc)
        return false;
    if (vm_fault(current->proc, addr, r->err))
        return true;
    /* V86 virtual devices (planar VGA trapping) get a chance too */
    extern bool v86_page_fault(struct regs * r, u32 addr);
    if (current->vm && v86_page_fault(r, addr))
        return true;
    return false;
}

void vm_destroy_all(struct process *p)
{
    kmutex_lock(&p->vm_lock);
    struct list *it, *tmp;
    list_for_each_safe(it, tmp, &p->regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        writeback_view(p, r);
        if (r->section) {
            unmap_range(p, r, r->base, r->base + r->size);
            if (r->section->obj)
                kobj_unref(r->section->obj);
        }
        commit_uncharge(p, p, region_committed(r));
        if (r->file)
            vfs_close(r->file);
        list_del(&r->link);
        region_free(r);
    }
    kmutex_unlock(&p->vm_lock);
    /* what it put in the shared arena (views of named sections, memory it
     * placed there itself) goes with it; the system's heaps stay */
    shared_init();
    kmutex_lock(&shared_space.vm_lock);
    list_for_each_safe(it, tmp, &shared_space.regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        if (r->owner_pid && r->owner_pid == p->pid && r->type != MEM_IMAGE)
            region_release(p, &shared_space, r);
    }
    kmutex_unlock(&shared_space.vm_lock);
}

/* apply per-page protections to a freshly copied image (code and constant
 * data read-only), so a stray write cannot patch code, least of all the
 * shared system DLLs every process runs */
void vm_set_image_prot(struct process *p, u32 base, u32 npages, const u8 *prot, bool shared_arena)
{
    static const u16 map[4] = { PAGE_READONLY, PAGE_READWRITE, PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE };
    struct process *sp = shared_arena ? (shared_init(), &shared_space) : p;
    kmutex_lock(&sp->vm_lock);
    struct vm_region *r = vm_find(sp, base);
    if (r && r->base == base && r->type == MEM_IMAGE) {
        for (u32 i = 0; i < npages && i < r->size / PAGE_SIZE; i++) {
            u32 pr = map[prot[i] & 3];
            r->pageinfo[i] = PI_COMMIT | pr;
            u32 va = base + i * PAGE_SIZE;
            u32 *pte = vmm_pte(sp->pd, va, false);
            if (pte && (*pte & PTE_P)) {
                if (pr == PAGE_READONLY || pr == PAGE_EXECUTE_READ)
                    *pte &= ~PTE_W;
                else
                    *pte |= PTE_W;
                invlpg(va);
            }
        }
    }
    kmutex_unlock(&sp->vm_lock);
}

void vm_shared_stats(u32 *regions, u32 *pages)
{
    shared_init();
    *regions = *pages = 0;
    kmutex_lock(&shared_space.vm_lock);
    struct list *it;
    list_for_each(it, &shared_space.regions) {
        struct vm_region *r = container_of(it, struct vm_region, link);
        (*regions)++;
        *pages += region_committed(r);
    }
    kmutex_unlock(&shared_space.vm_lock);
}

/* ------------------------------------------------------------------ sections */
static void section_destroy(struct kobj *o)
{
    struct section *s = o->data;
    for (u32 i = 0; s->frames && i < s->npages; i++)
        if (s->frames[i])
            pmm_free(s->frames[i]);
    kfree(s->frames);
    commit_uncharge(NULL, &shared_space, s->npages);
    if (s->file)
        vfs_close(s->file);
}

struct kobj *section_create(u32 size, u32 prot, struct file *f)
{
    struct kobj *o = kobj_new(KO_SECTION, sizeof(struct section));
    if (!o)
        return NULL;
    struct section *s = o->data;
    s->obj = o;
    if (f && !size)
        size = f->size;
    if (size > 0x7FFF0000u) {
        kobj_unref(o);
        return NULL;
    }
    u32 npages = ALIGN_UP(MAX(size, 1u), PAGE_SIZE) / PAGE_SIZE;
    /* the whole mapping is charged now, as Windows charges the paging file */
    if (!commit_charge(NULL, &shared_space, npages)) {
        kobj_unref(o);
        return NULL;
    }
    s->npages = npages;
    s->frames = kmalloc(npages * 4);
    o->destroy = section_destroy;
    if (!s->frames) {
        kobj_unref(o);          /* uncharges */
        return NULL;
    }
    memset(s->frames, 0, npages * 4);
    s->prot = prot;
    if (f) {
        /* read the file contents in now; views share these frames */
        s->file = f;
        for (u32 i = 0; i < s->npages; i++) {
            u32 nf = pmm_alloc_user();
            if (!nf)
                break;
            memset(PHYS2VIRT(nf), 0, PAGE_SIZE);
            vfs_seek(f, i * PAGE_SIZE, SEEK_SET);
            vfs_read(f, PHYS2VIRT(nf), PAGE_SIZE);
            s->frames[i] = nf;
        }
    }
    return o;
}

u32 section_map(struct process *p, struct kobj *o, u32 addr, u32 off, u32 size, u32 prot)
{
    struct section *s = o->data;
    u32 total = s->npages * PAGE_SIZE;
    if ((off & (PAGE_SIZE - 1)) || off >= total)
        return 0;
    if (!size)
        size = total - off;
    if (size > total - off)
        return 0;
    size = ALIGN_UP(size, PAGE_SIZE);
    /* shared named sections go into the shared arena, like Win95 */
    bool shared = o->name != NULL;
    struct process *sp = shared ? (shared_init(), &shared_space) : p;
    if (addr) {
        u32 lo = shared ? SHARED_BASE : 0x10000u, hi = shared ? SHARED_END : USER_END;
        if ((addr & (PAGE_SIZE - 1)) || addr < lo || addr + size < addr || addr + size > hi)
            return 0;
    }
    kmutex_lock(&sp->vm_lock);
    u32 base = addr ? addr : vm_find_free(sp, size, shared ? 0x90000000u : 0x00100000u,
                                          shared ? 0x9FF00000u : 0x7FFD0000u);
    if (!base || !range_free(sp, base, size)) {
        kmutex_unlock(&sp->vm_lock);
        return 0;
    }
    struct vm_region *r = region_new(base, size, MEM_MAPPED, prot);
    if (!r) {
        kmutex_unlock(&sp->vm_lock);
        return 0;
    }
    r->section = s;
    r->section_off = off / PAGE_SIZE;
    r->owner_pid = shared && p ? p->pid : 0;
    for (u32 i = 0; i < size / PAGE_SIZE; i++)
        r->pageinfo[i] = PI_COMMIT | (prot & PI_PROT);
    kobj_ref(o);
    region_insert(sp, r);
    kmutex_unlock(&sp->vm_lock);
    return base;
}

/* write a file-backed section back to its file */
int section_flush(struct kobj *o)
{
    struct section *s = o->data;
    if (!s->file)
        return 0;
    for (u32 i = 0; i < s->npages; i++) {
        if (!s->frames[i])
            continue;
        u32 off = i * PAGE_SIZE;
        if (off >= s->file->size)
            break;
        vfs_seek(s->file, off, SEEK_SET);
        vfs_write(s->file, PHYS2VIRT(s->frames[i]), MIN(PAGE_SIZE, s->file->size - off));
    }
    return 0;
}

/* ------------------------------------------------------------------ user access */
bool user_range_ok(u32 addr, u32 n)
{
    if (addr + n < addr)
        return false;
    return addr + n <= SHARED_END;
}

int copy_from_user(void *dst, u32 src, u32 n)
{
    if (!n)
        return 0;
    if (!user_range_ok(src, n))
        return -1;
    return copy_user_asm(dst, (const void *)src, n);
}

int copy_to_user(u32 dst, const void *src, u32 n)
{
    if (!n)
        return 0;
    if (!user_range_ok(dst, n))
        return -1;
    return copy_user_asm((void *)dst, src, n);
}

int strncpy_from_user(char *dst, u32 src, u32 n)
{
    if (!src || src >= SHARED_END)
        return -1;
    if (src + n > SHARED_END)
        n = SHARED_END - src;
    return strncpy_user_asm(dst, (const char *)src, n);
}
