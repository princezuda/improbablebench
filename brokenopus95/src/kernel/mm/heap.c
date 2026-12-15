/*
 * Kernel heap: page-sized slabs for small objects (16..2048 bytes), vmalloc
 * for anything larger. Every object carries a header word with a magic value
 * and its size class; kfree checks it, and a corrupted or double-freed block
 * is logged to FAULT.LOG and leaked rather than trusted, so heap damage done
 * by one driver does not cascade into the rest of the kernel.
 */
#include "kernel.h"

#define SLAB_MAGIC  0x51AB51ABu
#define OBJ_LIVE    0xA110C000u
#define OBJ_FREE    0xF4EEF000u
#define NCLASSES 8

struct slab {
    u32 magic;
    u32 cls;
    u32 objsize;
    u32 nfree;
    u32 ntotal;
    void *freelist;
    struct slab *next;
    u32 pad;
};

static struct slab *partial[NCLASSES];
static const u32 class_size[NCLASSES] = { 16, 32, 64, 128, 256, 512, 1024, 2048 };
static size_t bytes_used;
static u32 corruption_count;
u32 vmalloc_pages(void *p);

static int size_to_class(size_t n)
{
    n += 4;     /* header word */
    for (int i = 0; i < NCLASSES; i++)
        if (n <= class_size[i])
            return i;
    return -1;
}

static struct slab *slab_new(int cls)
{
    u32 p = pmm_alloc();
    if (!p)
        return NULL;
    struct slab *s = PHYS2VIRT(p);
    s->magic = SLAB_MAGIC;
    s->cls = cls;
    s->objsize = class_size[cls];
    u32 start = ALIGN_UP(sizeof(struct slab), 16);
    if (s->objsize >= 1024)
        start = s->objsize == 2048 ? 2048 : 1024;   /* keep big objects aligned */
    if (s->objsize == 2048)
        start = 0x800;
    s->ntotal = (PAGE_SIZE - start) / s->objsize;
    s->nfree = s->ntotal;
    s->freelist = NULL;
    s->next = NULL;
    for (int i = s->ntotal - 1; i >= 0; i--) {
        u32 *o = (u32 *)((u8 *)s + start + i * s->objsize);
        o[0] = OBJ_FREE | cls;
        *(void **)(o + 1) = s->freelist;
        s->freelist = o;
    }
    return s;
}

void heap_init(void)
{
    for (int i = 0; i < NCLASSES; i++)
        partial[i] = NULL;
}

void *kmalloc(size_t n)
{
    if (n == 0)
        n = 1;
    int cls = size_to_class(n);
    if (cls < 0) {
        void *p = vmalloc(n);
        if (p) {
            u32 f = irq_save();
            bytes_used += ALIGN_UP(n, PAGE_SIZE);
            irq_restore(f);
        }
        return p;
    }
    u32 f = irq_save();
    struct slab *s = partial[cls];
    if (!s) {
        s = slab_new(cls);
        if (!s) {
            irq_restore(f);
            klog(LOG_FAULT, "kmalloc(%u) failed: out of memory (caller %p)", n, __builtin_return_address(0));
            return NULL;
        }
        s->next = partial[cls];
        partial[cls] = s;
    }
    u32 *o = s->freelist;
    if ((o[0] & 0xFFFFF000) != OBJ_FREE) {
        corruption_count++;
        /* free list damaged: abandon this slab and retry with a new one */
        partial[cls] = s->next;
        irq_restore(f);
        klog(LOG_FAULT, "heap: corrupted free list in slab %p class %u (word %08x), slab quarantined", s,
             class_size[cls], o[0]);
        return kmalloc(n);
    }
    s->freelist = *(void **)(o + 1);
    s->nfree--;
    if (!s->nfree)
        partial[cls] = s->next;
    o[0] = OBJ_LIVE | cls;
    bytes_used += class_size[cls];
    irq_restore(f);
    return o + 1;
}

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

static size_t alloc_size(void *p)
{
    u32 a = (u32)p;
    if (a >= VMALLOC_BASE && a < VMALLOC_END)
        return vmalloc_pages(p) * PAGE_SIZE;
    u32 *o = (u32 *)p - 1;
    return class_size[o[0] & 0xF] - 4;
}

void kfree(void *p)
{
    if (!p)
        return;
    u32 a = (u32)p;
    if (a >= VMALLOC_BASE && a < VMALLOC_END) {
        u32 f = irq_save();
        size_t sub = vmalloc_pages(p) * PAGE_SIZE;
        bytes_used = bytes_used >= sub ? bytes_used - sub : 0;     /* a vmalloc block freed here */
        irq_restore(f);
        vfree(p);
        return;
    }
    if (a < KERNEL_VBASE || a >= KERNEL_VBASE + DIRECT_MAP_MAX) {
        klog(LOG_FAULT, "kfree: pointer %p outside the heap (caller %p) ignored", p, __builtin_return_address(0));
        return;
    }
    u32 *o = (u32 *)p - 1;
    struct slab *s = (struct slab *)ALIGN_DOWN(a, PAGE_SIZE);
    u32 f = irq_save();
    if (s->magic != SLAB_MAGIC || (o[0] & 0xFFFFF000) != OBJ_LIVE || (o[0] & 0xF) != s->cls) {
        corruption_count++;
        irq_restore(f);
        klog(LOG_FAULT, "kfree: %s block %p (header %08x) from %p, leaked instead of freed",
             (o[0] & 0xFFFFF000) == OBJ_FREE ? "double-freed" : "corrupted", p, o[0], __builtin_return_address(0));
        return;
    }
    memset(p, 0xDD, s->objsize - 4);
    o[0] = OBJ_FREE | s->cls;
    *(void **)(o + 1) = s->freelist;
    s->freelist = o;
    s->nfree++;
    bytes_used -= s->objsize;
    if (s->nfree == 1) {
        s->next = partial[s->cls];
        partial[s->cls] = s;
    } else if (s->nfree == s->ntotal) {
        /* completely free: give the page back unless it is the only one */
        struct slab **pp = &partial[s->cls];
        int count = 0;
        for (struct slab *q = partial[s->cls]; q; q = q->next)
            count++;
        if (count > 1) {
            while (*pp && *pp != s)
                pp = &(*pp)->next;
            if (*pp) {
                *pp = s->next;
                s->magic = 0;
                irq_restore(f);
                pmm_free(VIRT2PHYS(s));
                return;
            }
        }
    }
    irq_restore(f);
}

void *krealloc(void *p, size_t n)
{
    if (!p)
        return kmalloc(n);
    size_t old = alloc_size(p);
    if (n <= old)
        return p;
    void *q = kmalloc(n);
    if (!q)
        return NULL;
    memcpy(q, p, old);
    kfree(p);
    return q;
}

char *kstrdup(const char *s)
{
    if (!s)
        return NULL;
    size_t l = strlen(s) + 1;
    char *d = kmalloc(l);
    if (d)
        memcpy(d, s, l);
    return d;
}

size_t heap_used(void) { return bytes_used; }
u32 heap_corruptions(void) { return corruption_count; }

void heap_check(void)
{
    u32 f = irq_save();
    for (int c = 0; c < NCLASSES; c++)
        for (struct slab *s = partial[c]; s; s = s->next)
            if (s->magic != SLAB_MAGIC) {
                irq_restore(f);
                klog(LOG_FAULT, "heap_check: slab %p lost its magic", s);
                return;
            }
    irq_restore(f);
}
