/*
 * The VM's address space: 1 MB + 64 KB described by one page table.
 *
 * Every present PTE holds a reference on its frame and the VM's own tables
 * (conventional memory, ROM, HMA, EMS, VGA planes) hold another, so frames
 * can be aliased freely (A20 wrap, EMS page frame, VGA shadows) and the
 * process teardown frees exactly what the page table still maps.
 *
 * Kernel code reaches guest memory only through these accessors, which walk
 * the VM's page table to the backing frame: nothing here depends on which
 * address space is loaded, and nothing can fault.
 */
#include "vm.h"

void vm_set_pte(struct vm *vm, u32 page, u32 frame, u32 flags)
{
    if (page >= VM_NPAGES || !vm->pt)
        return;
    u32 *pte = &vm->pt[page];
    u32 old = *pte;
    u32 nw = frame ? ((frame & ~0xFFFu) | (flags & 0xFFF) | PTE_P) : 0;
    if ((old & ~(PTE_A | PTE_D)) == nw)
        return;
    if (frame)
        pmm_ref(frame & ~0xFFFu);
    *pte = nw;
    if ((old & PTE_P) && !(old & PTE_KEEP))
        pmm_free(old & ~0xFFFu);
    if ((read_cr3() & ~0xFFFu) == vm->pd_phys)
        invlpg(page << 12);
}

u8 *vm_ptr(struct vm *vm, u32 lin)
{
    u32 pg = lin >> 12;
    if (pg >= VM_NPAGES || !vm->pt)
        return NULL;
    u8 t = vm->ptype[pg];
    if (t == PG_VGA || t == PG_HOLE)
        return NULL;
    u32 pte = vm->pt[pg];
    if (!(pte & PTE_P))
        return NULL;
    return (u8 *)PHYS2VIRT(pte & ~0xFFFu) + (lin & 0xFFF);
}

u8 *vm_ptr_w(struct vm *vm, u32 lin)
{
    u32 pg = lin >> 12;
    if (pg >= VM_NPAGES || vm->ptype[pg] == PG_ROM)
        return NULL;
    return vm_ptr(vm, lin);
}

static bool is_vga(struct vm *vm, u32 lin)
{
    u32 pg = lin >> 12;
    return pg < VM_NPAGES && vm->ptype[pg] == PG_VGA;
}

u8 vm_rd8(struct vm *vm, u32 lin)
{
    u8 *p = vm_ptr(vm, lin);
    if (p)
        return *p;
    if (is_vga(vm, lin))
        return vga_mem_read(vm, lin);
    return 0xFF;
}

void vm_wr8(struct vm *vm, u32 lin, u8 v)
{
    u8 *p = vm_ptr_w(vm, lin);
    if (p) {
        *p = v;
        return;
    }
    if (is_vga(vm, lin))
        vga_mem_write(vm, lin, v);
}

u16 vm_rd16(struct vm *vm, u32 lin)
{
    if ((lin & 0xFFF) != 0xFFF) {
        u8 *p = vm_ptr(vm, lin);
        if (p)
            return *(u16 *)p;
    }
    return vm_rd8(vm, lin) | (vm_rd8(vm, lin + 1) << 8);
}

u32 vm_rd32(struct vm *vm, u32 lin)
{
    if ((lin & 0xFFF) <= 0xFFC) {
        u8 *p = vm_ptr(vm, lin);
        if (p)
            return *(u32 *)p;
    }
    return vm_rd16(vm, lin) | ((u32)vm_rd16(vm, lin + 2) << 16);
}

void vm_wr16(struct vm *vm, u32 lin, u16 v)
{
    if ((lin & 0xFFF) != 0xFFF) {
        u8 *p = vm_ptr_w(vm, lin);
        if (p) {
            *(u16 *)p = v;
            return;
        }
    }
    vm_wr8(vm, lin, v & 0xFF);
    vm_wr8(vm, lin + 1, v >> 8);
}

void vm_wr32(struct vm *vm, u32 lin, u32 v)
{
    if ((lin & 0xFFF) <= 0xFFC) {
        u8 *p = vm_ptr_w(vm, lin);
        if (p) {
            *(u32 *)p = v;
            return;
        }
    }
    vm_wr16(vm, lin, v & 0xFFFF);
    vm_wr16(vm, lin + 2, v >> 16);
}

void vm_read(struct vm *vm, u32 lin, void *buf, u32 n)
{
    u8 *d = buf;
    while (n) {
        u32 k = MIN(n, 4096 - (lin & 0xFFF));
        u8 *p = vm_ptr(vm, lin);
        if (p) {
            memcpy(d, p, k);
        } else {
            for (u32 i = 0; i < k; i++)
                d[i] = vm_rd8(vm, lin + i);
        }
        d += k;
        lin += k;
        n -= k;
    }
}

void vm_write(struct vm *vm, u32 lin, const void *buf, u32 n)
{
    const u8 *s = buf;
    while (n) {
        u32 k = MIN(n, 4096 - (lin & 0xFFF));
        u8 *p = vm_ptr_w(vm, lin);
        if (p) {
            memcpy(p, s, k);
        } else {
            for (u32 i = 0; i < k; i++)
                vm_wr8(vm, lin + i, s[i]);
        }
        s += k;
        lin += k;
        n -= k;
    }
}

int vm_strget(struct vm *vm, u32 lin, char *buf, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        buf[i] = vm_rd8(vm, lin + i);
        if (!buf[i])
            return i;
    }
    buf[n - 1] = 0;
    return -1;
}

void vpush16(struct vm *vm, struct regs *r, u16 v)
{
    u16 sp = SP(r) - 2;
    SET_SP(r, sp);
    vm_wr16(vm, LIN(SS(r), sp), v);
}

u16 vpop16(struct vm *vm, struct regs *r)
{
    u16 sp = SP(r);
    u16 v = vm_rd16(vm, LIN(SS(r), sp));
    SET_SP(r, sp + 2);
    return v;
}

/* A20: with the gate off, 1 MB..1 MB+64 KB aliases the first 64 KB */
void vm_set_a20(struct vm *vm, bool on)
{
    if (on && !vm->hma_fr[0]) {
        for (int i = 0; i < 16; i++) {
            u32 f = pmm_alloc();
            if (!f) {
                klog(LOG_DOS, "vm %u: no memory for the HMA, A20 stays off", vm->id);
                return;
            }
            memset(PHYS2VIRT(f), 0, PAGE_SIZE);
            vm->hma_fr[i] = f;
        }
    }
    vm->a20 = on;
    for (int i = 0; i < 16; i++)
        vm_set_pte(vm, 0x100 + i, on ? vm->hma_fr[i] : vm->conv_fr[i], PTE_W | PTE_U);
}

/* one of the four 16 KB windows of the EMS page frame */
void vm_map_ems(struct vm *vm, int phys)
{
    u16 h = vm->ems_map_h[phys], lp = vm->ems_map_p[phys];
    for (int j = 0; j < 4; j++) {
        u32 page = (EMS_SEG >> 8) + phys * 4 + j;
        u32 fr = 0;
        if (h != 0xFFFF && h < EMS_HANDLES && vm->ems[h].used && lp < vm->ems[h].npages)
            fr = vm->ems[h].frames[lp * 4 + j];
        vm_set_pte(vm, page, fr, PTE_W | PTE_U);
    }
}

bool vm_should_stop(struct vm *vm)
{
    return vm->dead || (current && (current->terminate || (current->proc && current->proc->killed)));
}
