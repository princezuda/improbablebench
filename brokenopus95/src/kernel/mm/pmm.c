/* Physical page frame allocator: a bitmap plus a per-frame reference count
 * (shared DLL pages and copy-on-write mappings hold several references). */
#include "kernel.h"

#define MAX_FRAMES (DIRECT_MAP_MAX / PAGE_SIZE)

static u32 bitmap[MAX_FRAMES / 32];     /* 1 = used */
static u16 *refcnt;
static u32 nframes;
static u32 free_count;
static u32 total_usable;
static u32 hint;
u32 phys_mem_top;
extern char _kernel_start[], _kernel_end[];

static inline void set_used(u32 f) { bitmap[f >> 5] |= 1u << (f & 31); }
static inline void set_free(u32 f) { bitmap[f >> 5] &= ~(1u << (f & 31)); }
static inline bool is_used(u32 f) { return bitmap[f >> 5] & (1u << (f & 31)); }

void pmm_init(struct bootinfo *bi)
{
    memset(bitmap, 0xFF, sizeof bitmap);
    u64 top = 0;
    for (u32 i = 0; i < bi->e820_count && i < 64; i++) {
        struct e820_entry *e = &bi->e820[i];
        klog(LOG_SYS, "  e820: %08x%08x len %08x%08x type %u", (u32)(e->base >> 32), (u32)e->base,
             (u32)(e->len >> 32), (u32)e->len, e->type);
        if (e->type != 1 || !(e->ext & 1))
            continue;
        u64 end = e->base + e->len;
        if (end > top)
            top = end;
    }
    if (top > DIRECT_MAP_MAX)
        top = DIRECT_MAP_MAX;
    if (top == 0)
        top = 16 * 1024 * 1024;
    phys_mem_top = (u32)top;
    nframes = phys_mem_top / PAGE_SIZE;

    for (u32 i = 0; i < bi->e820_count && i < 64; i++) {
        struct e820_entry *e = &bi->e820[i];
        if (e->type != 1 || !(e->ext & 1))
            continue;
        u64 s = ALIGN_UP(e->base, PAGE_SIZE), end = ALIGN_DOWN(e->base + e->len, PAGE_SIZE);
        for (u64 a = s; a < end && a < phys_mem_top; a += PAGE_SIZE) {
            u32 f = (u32)(a / PAGE_SIZE);
            if (is_used(f)) {
                set_free(f);
                free_count++;
                total_usable++;
            }
        }
    }
    /* reserve: low 1 MB (BIOS, IVT, V86 BIOS calls), the kernel image */
    u32 kend = ALIGN_UP(VIRT2PHYS(_kernel_end), PAGE_SIZE);
    for (u32 f = 0; f < kend / PAGE_SIZE && f < nframes; f++)
        if (!is_used(f)) {
            set_used(f);
            free_count--;
        }
    /* reference counts live right after the kernel */
    u32 rc_bytes = ALIGN_UP(nframes * sizeof(u16), PAGE_SIZE);
    u32 rc_phys = kend;
    for (u32 f = rc_phys / PAGE_SIZE; f < (rc_phys + rc_bytes) / PAGE_SIZE && f < nframes; f++)
        if (!is_used(f)) {
            set_used(f);
            free_count--;
        }
    refcnt = PHYS2VIRT(rc_phys);
    hint = (rc_phys + rc_bytes) / PAGE_SIZE;
    klog(LOG_SYS, "PMM: %u MB usable, %u frames free, top %08x", total_usable / 256, free_count, phys_mem_top);
}

void pmm_init_refcounts(void)
{
    memset(refcnt, 0, nframes * sizeof(u16));
    for (u32 f = 0; f < nframes; f++)
        if (is_used(f))
            refcnt[f] = 1;
}

u32 pmm_alloc(void)
{
    u32 fl = irq_save();
    for (u32 pass = 0; pass < 2; pass++) {
        u32 start = pass ? 256 : hint;
        u32 end = pass ? hint : nframes;
        for (u32 f = start; f < end;) {
            if (bitmap[f >> 5] == 0xFFFFFFFF) {
                f = (f | 31) + 1;
                continue;
            }
            if (!is_used(f)) {
                set_used(f);
                free_count--;
                if (refcnt)
                    refcnt[f] = 1;
                hint = f + 1;
                irq_restore(fl);
                return f * PAGE_SIZE;
            }
            f++;
        }
    }
    irq_restore(fl);
    /* a program eating memory would otherwise log this on every page it touches */
    static u64 last_warn;
    static u32 suppressed;
    if (ticks - last_warn >= 1000) {
        klog(LOG_FAULT, "PMM: out of physical memory (%u more failures not logged)", suppressed);
        last_warn = ticks;
        suppressed = 0;
    } else {
        suppressed++;
    }
    return 0;
}

/* Pages for user memory (demand-zero faults, images, sections). The last
 * PMM_KERNEL_RESERVE frames are kept for the kernel itself, so a program
 * that exhausts memory gets its own allocation failures while the kernel
 * heap, page tables and kernel stacks still find frames. */
#define PMM_KERNEL_RESERVE 768
u32 pmm_alloc_user(void)
{
    if (free_count <= PMM_KERNEL_RESERVE)
        return 0;
    return pmm_alloc();
}

u32 pmm_alloc_contig(u32 pages, u32 align_pages, u32 max_phys)
{
    u32 fl = irq_save();
    if (!align_pages)
        align_pages = 1;
    u32 limit = max_phys ? MIN(max_phys / PAGE_SIZE, nframes) : nframes;
    for (u32 f = 256; f + pages <= limit; f += align_pages) {
        u32 k;
        for (k = 0; k < pages; k++)
            if (is_used(f + k))
                break;
        if (k == pages) {
            for (k = 0; k < pages; k++) {
                set_used(f + k);
                if (refcnt)
                    refcnt[f + k] = 1;
            }
            free_count -= pages;
            irq_restore(fl);
            return f * PAGE_SIZE;
        }
    }
    irq_restore(fl);
    return 0;
}

void pmm_ref(u32 phys)
{
    u32 f = phys / PAGE_SIZE;
    /* saturate: a frame shared 65535 times stays allocated for good rather
     * than wrapping to zero and being freed under its other users */
    if (f < nframes && refcnt && refcnt[f] != 0xFFFF)
        refcnt[f]++;
}

u32 pmm_refcount(u32 phys)
{
    u32 f = phys / PAGE_SIZE;
    return (f < nframes && refcnt) ? refcnt[f] : 0;
}

void pmm_free(u32 phys)
{
    u32 f = phys / PAGE_SIZE;
    if (f >= nframes || f < 256)
        return;
    u32 fl = irq_save();
    if (!is_used(f)) {
        irq_restore(fl);
        klog(LOG_FAULT, "PMM: double free of frame %08x (caller %p)", phys, __builtin_return_address(0));
        return;
    }
    if (refcnt && refcnt[f] == 0xFFFF) {
        irq_restore(fl);
        return;
    }
    if (refcnt && refcnt[f] > 1) {
        refcnt[f]--;
        irq_restore(fl);
        return;
    }
    if (refcnt)
        refcnt[f] = 0;
    set_free(f);
    free_count++;
    irq_restore(fl);
}

u32 pmm_free_pages(void) { return free_count; }
u32 pmm_total_pages(void) { return total_usable; }
