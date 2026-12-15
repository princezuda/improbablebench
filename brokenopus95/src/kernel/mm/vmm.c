/*
 * Paging. The kernel page directory maps:
 *   0xC0000000 + phys   all RAM up to 512 MB (direct map, never identity)
 *   0xE0000000..        vmalloc (kernel stacks with guard pages, big buffers)
 *   0xF0000000..        device memory (framebuffer, MMIO)
 * Page tables for the whole kernel half and the shared arena are allocated up
 * front, so every process page directory shares them and no PDE ever needs
 * to be synchronised after the fact.
 */
#include "kernel.h"

u32 *kernel_pd;
u32 kernel_pd_phys;
static u16 vm_len[(VMALLOC_END - VMALLOC_BASE) / PAGE_SIZE];
static u32 vm_bitmap[(VMALLOC_END - VMALLOC_BASE) / PAGE_SIZE / 32];
static u32 devmap_next = DEVMAP_BASE;
u32 vmalloc_used_pages;
void pmm_init_refcounts(void);
void gdt_update_df_cr3(u32 cr3);

static u32 alloc_zeroed_frame(void)
{
    u32 p = pmm_alloc();
    if (p)
        memset(PHYS2VIRT(p), 0, PAGE_SIZE);
    return p;
}

u32 *vmm_pte(u32 *pd, u32 va, bool create)
{
    u32 pde = pd[va >> 22];
    if (!(pde & PTE_P)) {
        if (!create)
            return NULL;
        u32 pt = alloc_zeroed_frame();
        if (!pt)
            return NULL;
        u32 fl = PTE_P | PTE_W;
        if (va < SHARED_END)
            fl |= PTE_U;
        pd[va >> 22] = pt | fl;
        pde = pd[va >> 22];
    }
    if (pde & PTE_PS)
        return NULL;
    u32 *pt = PHYS2VIRT(pde & ~0xFFF);
    return &pt[(va >> 12) & 1023];
}

static bool pd_is_current(u32 *pd)
{
    return VIRT2PHYS(pd) == (read_cr3() & ~0xFFF);
}

bool vmm_map(u32 *pd, u32 va, u32 pa, u32 flags)
{
    u32 *pte = vmm_pte(pd, va, true);
    if (!pte)
        return false;
    *pte = (pa & ~0xFFF) | (flags & 0xFFF) | PTE_P;
    if (va >= KERNEL_VBASE && cpu.pge)
        *pte |= PTE_G;
    if (va >= KERNEL_VBASE || pd_is_current(pd))
        invlpg(va);
    return true;
}

void vmm_unmap(u32 *pd, u32 va, bool free_frame)
{
    u32 *pte = vmm_pte(pd, va, false);
    if (!pte || !*pte)
        return;
    u32 old = *pte;
    *pte = 0;
    if (va >= KERNEL_VBASE || pd_is_current(pd))
        invlpg(va);
    if (free_frame && (old & PTE_P) && !(old & PTE_KEEP))
        pmm_free(old & ~0xFFF);
}

u32 vmm_translate(u32 *pd, u32 va)
{
    u32 pde = pd[va >> 22];
    if (!(pde & PTE_P))
        return 0;
    if (pde & PTE_PS)
        return (pde & 0xFFC00000) | (va & 0x3FFFFF);
    u32 *pt = PHYS2VIRT(pde & ~0xFFF);
    u32 pte = pt[(va >> 12) & 1023];
    if (!(pte & PTE_P))
        return 0;
    return (pte & ~0xFFF) | (va & 0xFFF);
}

void vmm_init(void)
{
    kernel_pd_phys = alloc_zeroed_frame();
    kernel_pd = PHYS2VIRT(kernel_pd_phys);
    /* the bootstrap directory mapped 0..16 MB twice; build the real one */
    u32 top = phys_mem_top;
    if (cpu.pse) {
        write_cr4(read_cr4() | (1 << 4));           /* PSE */
        if (cpu.pge)
            write_cr4(read_cr4() | (1 << 7));       /* PGE */
        for (u32 a = 0; a < ALIGN_UP(top, 0x400000); a += 0x400000)
            kernel_pd[(KERNEL_VBASE + a) >> 22] = a | PTE_P | PTE_W | PTE_PS | (cpu.pge ? PTE_G : 0);
    } else {
        for (u32 a = 0; a < top; a += PAGE_SIZE) {
            u32 *pte = vmm_pte(kernel_pd, KERNEL_VBASE + a, true);
            *pte = a | PTE_P | PTE_W;
        }
    }
    /* preallocate page tables for the shared arena and the rest of the kernel half */
    for (u32 va = SHARED_BASE; va < SHARED_END; va += 0x400000)
        vmm_pte(kernel_pd, va, true);
    for (u32 va = KERNEL_VBASE + ALIGN_UP(top, 0x400000); va != 0; va += 0x400000) {
        if (va >= VMALLOC_BASE)
            vmm_pte(kernel_pd, va, true);
        if (va >= 0xFFC00000)
            break;
    }
    write_cr3(kernel_pd_phys);
    gdt_update_df_cr3(kernel_pd_phys);
    pmm_init_refcounts();
    klog(LOG_SYS, "VMM: kernel page directory at %08x, identity map removed, PSE %s PGE %s", kernel_pd_phys,
         cpu.pse ? "on" : "off", cpu.pge ? "on" : "off");
}

u32 *vmm_new_pd(void)
{
    u32 p = alloc_zeroed_frame();
    if (!p)
        return NULL;
    u32 *pd = PHYS2VIRT(p);
    /* share the shared arena and kernel tables */
    for (u32 i = SHARED_BASE >> 22; i < 1024; i++)
        pd[i] = kernel_pd[i];
    return pd;
}

void vmm_free_pd(u32 *pd, u32 pd_phys)
{
    for (u32 i = 0; i < (USER_END >> 22); i++) {
        u32 pde = pd[i];
        if (!(pde & PTE_P))
            continue;
        u32 *pt = PHYS2VIRT(pde & ~0xFFF);
        for (int k = 0; k < 1024; k++) {
            u32 pte = pt[k];
            if ((pte & PTE_P) && !(pte & PTE_KEEP))
                pmm_free(pte & ~0xFFF);
        }
        pmm_free(pde & ~0xFFF);
        pd[i] = 0;
    }
    pmm_free(pd_phys);
}

/* ------------------------------------------------------------------ vmalloc */
void *vmalloc(u32 size)
{
    u32 pages = ALIGN_UP(size, PAGE_SIZE) / PAGE_SIZE;
    u32 total = (VMALLOC_END - VMALLOC_BASE) / PAGE_SIZE;
    u32 fl = irq_save();
    /* need pages + 1 guard page below */
    for (u32 i = 1; i + pages <= total;) {
        u32 k;
        for (k = 0; k < pages + 1; k++)
            if (vm_bitmap[(i - 1 + k) >> 5] & (1u << ((i - 1 + k) & 31)))
                break;
        if (k == pages + 1) {
            for (k = 0; k < pages + 1; k++)
                vm_bitmap[(i - 1 + k) >> 5] |= 1u << ((i - 1 + k) & 31);
            vm_len[i] = (u16)pages;
            vmalloc_used_pages += pages;
            irq_restore(fl);
            u32 va = VMALLOC_BASE + i * PAGE_SIZE;
            for (k = 0; k < pages; k++) {
                u32 p = pmm_alloc();
                if (!p) {
                    klog(LOG_FAULT, "vmalloc: out of memory for %u bytes", size);
                    for (u32 j = 0; j < k; j++)
                        vmm_unmap(kernel_pd, va + j * PAGE_SIZE, true);
                    fl = irq_save();
                    for (u32 j = 0; j < pages + 1; j++)
                        vm_bitmap[(i - 1 + j) >> 5] &= ~(1u << ((i - 1 + j) & 31));
                    vm_len[i] = 0;
                    vmalloc_used_pages -= pages;
                    irq_restore(fl);
                    return NULL;
                }
                vmm_map(kernel_pd, va + k * PAGE_SIZE, p, PTE_W);
            }
            return (void *)va;
        }
        i += k + 1;
    }
    irq_restore(fl);
    klog(LOG_FAULT, "vmalloc: address space exhausted (%u bytes)", size);
    return NULL;
}

void vfree(void *p)
{
    if (!p)
        return;
    u32 va = (u32)p;
    if (va < VMALLOC_BASE || va >= VMALLOC_END) {
        klog(LOG_FAULT, "vfree: bad pointer %p from %p", p, __builtin_return_address(0));
        return;
    }
    u32 i = (va - VMALLOC_BASE) / PAGE_SIZE;
    u32 pages = vm_len[i];
    if (!pages) {
        klog(LOG_FAULT, "vfree: %p was not allocated (caller %p)", p, __builtin_return_address(0));
        return;
    }
    for (u32 k = 0; k < pages; k++)
        vmm_unmap(kernel_pd, va + k * PAGE_SIZE, true);
    u32 fl = irq_save();
    vm_len[i] = 0;
    vmalloc_used_pages -= pages;
    for (u32 k = 0; k < pages + 1; k++)
        vm_bitmap[(i - 1 + k) >> 5] &= ~(1u << ((i - 1 + k) & 31));
    irq_restore(fl);
}

void *ioremap(u32 phys, u32 size, bool wc)
{
    u32 off = phys & 0xFFF;
    u32 base = phys & ~0xFFF;
    u32 len = ALIGN_UP(size + off, PAGE_SIZE);
    u32 fl = irq_save();
    if (devmap_next + len > DEVMAP_END) {
        irq_restore(fl);
        return NULL;
    }
    u32 va = devmap_next;
    devmap_next += len + PAGE_SIZE;
    irq_restore(fl);
    for (u32 a = 0; a < len; a += PAGE_SIZE)
        vmm_map(kernel_pd, va + a, base + a, PTE_W | PTE_KEEP | (wc ? PTE_PWT : (PTE_PCD | PTE_PWT)));
    return (void *)(va + off);
}

/* two scratch slots for temporarily mapping frames above the direct map */
void *kmap_temp(u32 phys, int slot)
{
    if (phys < DIRECT_MAP_MAX)
        return PHYS2VIRT(phys);
    u32 va = DEVMAP_END - (slot + 1) * PAGE_SIZE;
    vmm_map(kernel_pd, va, phys, PTE_W | PTE_KEEP);
    return (void *)va;
}

u32 vmalloc_pages(void *p)
{
    u32 va = (u32)p;
    if (va < VMALLOC_BASE || va >= VMALLOC_END)
        return 0;
    return vm_len[(va - VMALLOC_BASE) / PAGE_SIZE];
}
