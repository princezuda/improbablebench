/*
 * Expanded memory (LIM EMS 4.0, INT 67h, page frame at E000h) and
 * extended memory (XMS 3.0 driver entry through INT 2Fh/4310h, HMA and A20
 * control, upper memory blocks).
 *
 * EMS pages are real frames mapped into the page frame through the VM's
 * page table, so a mapped page costs nothing to access. Extended memory
 * blocks live in kernel memory and are reached, as on a real system from
 * real mode, only through the XMS move function.
 */
#include "vm.h"

#define XMS_TOTAL_KB (16 * 1024)

/* ------------------------------------------------------------------ EMS */
void ems_init_vm(struct vm *vm)
{
    memset(vm->ems, 0, sizeof vm->ems);
    vm->ems[0].used = true;         /* handle 0: the system handle */
    memcpy(vm->ems[0].name, "SYSTEM\0\0", 8);
    for (int i = 0; i < 4; i++) {
        vm->ems_map_h[i] = 0xFFFF;
        vm->ems_map_p[i] = 0;
    }
    vm->ems_used_pages = 0;
}

void ems_free_vm(struct vm *vm)
{
    for (int h = 0; h < EMS_HANDLES; h++) {
        struct emshandle *e = &vm->ems[h];
        if (e->frames) {
            for (u32 i = 0; i < (u32)e->npages * 4; i++)
                if (e->frames[i])
                    pmm_free(e->frames[i]);
            kfree(e->frames);
            e->frames = NULL;
        }
        e->used = false;
    }
}

static int ems_resize(struct vm *vm, int h, u16 pages)
{
    struct emshandle *e = &vm->ems[h];
    if (pages > e->npages && vm->ems_used_pages + (pages - e->npages) > EMS_MAX_PAGES)
        return 0x88;
    u32 *nf = pages ? kzalloc(pages * 16) : NULL;
    if (pages && !nf)
        return 0x80;
    u32 keep = MIN(pages, e->npages);
    for (u32 i = 0; i < keep * 4; i++)
        nf[i] = e->frames[i];
    for (u32 i = keep * 4; i < (u32)e->npages * 4; i++)
        if (e->frames[i])
            pmm_free(e->frames[i]);
    for (u32 i = keep * 4; i < (u32)pages * 4; i++) {
        u32 f = pmm_alloc();
        if (!f) {
            for (u32 j = keep * 4; j < i; j++)
                pmm_free(nf[j]);
            kfree(nf);
            return 0x88;
        }
        memset(PHYS2VIRT(f), 0, PAGE_SIZE);
        nf[i] = f;
    }
    kfree(e->frames);
    e->frames = nf;
    vm->ems_used_pages = vm->ems_used_pages - e->npages + pages;
    e->npages = pages;
    for (int p = 0; p < 4; p++)
        if (vm->ems_map_h[p] == h)
            vm_map_ems(vm, p);
    return 0;
}

static int ems_alloc(struct vm *vm, u16 pages, u16 *handle)
{
    if (vm->ems_used_pages + pages > EMS_MAX_PAGES)
        return pages > EMS_MAX_PAGES ? 0x87 : 0x88;
    for (int h = 1; h < EMS_HANDLES; h++) {
        if (!vm->ems[h].used) {
            memset(&vm->ems[h], 0, sizeof vm->ems[h]);
            vm->ems[h].used = true;
            int e = ems_resize(vm, h, pages);
            if (e) {
                vm->ems[h].used = false;
                return e;
            }
            *handle = h;
            return 0;
        }
    }
    return 0x85;
}

static int ems_map(struct vm *vm, u16 h, u16 phys, u16 lpage)
{
    if (phys > 3)
        return 0x8B;
    if (lpage == 0xFFFF) {
        vm->ems_map_h[phys] = 0xFFFF;
        vm_map_ems(vm, phys);
        return 0;
    }
    if (h >= EMS_HANDLES || !vm->ems[h].used)
        return 0x83;
    if (lpage >= vm->ems[h].npages)
        return 0x8A;
    vm->ems_map_h[phys] = h;
    vm->ems_map_p[phys] = lpage;
    vm_map_ems(vm, phys);
    return 0;
}

/* byte pointer into an EMS page, or NULL */
static u8 *ems_byte(struct vm *vm, u16 h, u16 lpage, u32 off)
{
    if (h >= EMS_HANDLES || !vm->ems[h].used || lpage >= vm->ems[h].npages || off >= 16384)
        return NULL;
    return (u8 *)PHYS2VIRT(vm->ems[h].frames[lpage * 4 + off / 4096]) + (off & 4095);
}

static int ems_move(struct vm *vm, u32 desc, bool xchg)
{
    u32 len = vm_rd32(vm, desc);
    u8 st = vm_rd8(vm, desc + 4);
    u16 sh = vm_rd16(vm, desc + 5), so = vm_rd16(vm, desc + 7), ss = vm_rd16(vm, desc + 9);
    u8 dt = vm_rd8(vm, desc + 11);
    u16 dh = vm_rd16(vm, desc + 12), doff = vm_rd16(vm, desc + 14), ds = vm_rd16(vm, desc + 16);
    if (len > 0x100000)
        return 0x96;
    for (u32 i = 0; i < len; i++) {
        u8 *sp = NULL, *dp = NULL;
        u32 slin = 0, dlin = 0;
        if (st) {
            u32 o = so + i;
            sp = ems_byte(vm, sh, ss + o / 16384, o % 16384);
            if (!sp)
                return 0x8A;
        } else {
            slin = LIN(ss, 0) + so + i;
        }
        if (dt) {
            u32 o = doff + i;
            dp = ems_byte(vm, dh, ds + o / 16384, o % 16384);
            if (!dp)
                return 0x8A;
        } else {
            dlin = LIN(ds, 0) + doff + i;
        }
        u8 a = sp ? *sp : vm_rd8(vm, slin);
        if (xchg) {
            u8 b = dp ? *dp : vm_rd8(vm, dlin);
            if (sp) *sp = b; else vm_wr8(vm, slin, b);
        }
        if (dp) *dp = a; else vm_wr8(vm, dlin, a);
    }
    return 0;
}

int ems_int67(struct vm *vm, struct regs *r)
{
    u8 fn = AH(r), sub = AL(r);
    int st = 0;
    switch (fn) {
    case 0x40:
        break;
    case 0x41:
        SET_BX(r, EMS_SEG);
        break;
    case 0x42:
        SET_BX(r, EMS_MAX_PAGES - vm->ems_used_pages);
        SET_DX(r, EMS_MAX_PAGES);
        break;
    case 0x43:
    case 0x5A: {
        if (fn == 0x43 && BX(r) == 0) {
            st = 0x89;
            break;
        }
        u16 h;
        st = ems_alloc(vm, BX(r), &h);
        if (!st)
            SET_DX(r, h);
        break;
    }
    case 0x44:
        st = ems_map(vm, DX(r), sub, BX(r));
        break;
    case 0x45: {
        u16 h = DX(r);
        if (h >= EMS_HANDLES || !vm->ems[h].used) {
            st = 0x83;
            break;
        }
        for (int p = 0; p < 4; p++)
            if (vm->ems_map_h[p] == h) {
                vm->ems_map_h[p] = 0xFFFF;
                vm_map_ems(vm, p);
            }
        ems_resize(vm, h, 0);
        if (h) {
            vm->ems[h].used = false;
            memset(vm->ems[h].name, 0, 8);
        }
        vm->ems_saved_valid[h] = false;
        break;
    }
    case 0x46:
        SET_AL(r, 0x40);
        break;
    case 0x47:
    case 0x48: {
        u16 h = DX(r);
        if (h >= EMS_HANDLES || !vm->ems[h].used) {
            st = 0x83;
            break;
        }
        if (fn == 0x47) {
            if (vm->ems_saved_valid[h]) {
                st = 0x8D;
                break;
            }
            for (int p = 0; p < 4; p++) {
                *(u16 *)&vm->ems_saved[h][p * 4] = vm->ems_map_h[p];
                *(u16 *)&vm->ems_saved[h][p * 4 + 2] = vm->ems_map_p[p];
            }
            vm->ems_saved_valid[h] = true;
        } else {
            if (!vm->ems_saved_valid[h]) {
                st = 0x8E;
                break;
            }
            for (int p = 0; p < 4; p++) {
                vm->ems_map_h[p] = *(u16 *)&vm->ems_saved[h][p * 4];
                vm->ems_map_p[p] = *(u16 *)&vm->ems_saved[h][p * 4 + 2];
                vm_map_ems(vm, p);
            }
            vm->ems_saved_valid[h] = false;
        }
        break;
    }
    case 0x4B: {
        u16 n = 0;
        for (int h = 0; h < EMS_HANDLES; h++)
            n += vm->ems[h].used;
        SET_BX(r, n);
        break;
    }
    case 0x4C:
        if (DX(r) >= EMS_HANDLES || !vm->ems[DX(r)].used)
            st = 0x83;
        else
            SET_BX(r, vm->ems[DX(r)].npages);
        break;
    case 0x4D: {
        u32 lin = LIN(ES(r), DI(r));
        u16 n = 0;
        for (int h = 0; h < EMS_HANDLES; h++)
            if (vm->ems[h].used) {
                vm_wr16(vm, lin + n * 4, h);
                vm_wr16(vm, lin + n * 4 + 2, vm->ems[h].npages);
                n++;
            }
        SET_BX(r, n);
        break;
    }
    case 0x4E:
    case 0x4F: {
        if (sub == 3 || (fn == 0x4F && sub == 2)) {
            SET_AL(r, 16);
            break;
        }
        if (sub == 0 || sub == 2) {
            u32 lin = LIN(ES(r), DI(r));
            for (int p = 0; p < 4; p++) {
                vm_wr16(vm, lin + p * 4, vm->ems_map_h[p]);
                vm_wr16(vm, lin + p * 4 + 2, vm->ems_map_p[p]);
            }
        }
        if (sub == 1 || sub == 2) {
            u32 lin = LIN(DS(r), SI(r));
            for (int p = 0; p < 4; p++) {
                vm->ems_map_h[p] = vm_rd16(vm, lin + p * 4);
                vm->ems_map_p[p] = vm_rd16(vm, lin + p * 4 + 2);
                vm_map_ems(vm, p);
            }
        }
        break;
    }
    case 0x50: {
        u32 lin = LIN(DS(r), SI(r));
        for (u32 i = 0; i < CX(r) && !st; i++) {
            u16 lp = vm_rd16(vm, lin + i * 4), pp = vm_rd16(vm, lin + i * 4 + 2);
            if (sub == 1)
                pp = pp >= EMS_SEG && pp < EMS_SEG + 0x1000 ? (pp - EMS_SEG) / 0x400 : 0xFF;
            st = ems_map(vm, DX(r), pp, lp);
        }
        break;
    }
    case 0x51: {
        u16 h = DX(r);
        if (h >= EMS_HANDLES || !vm->ems[h].used) {
            st = 0x83;
            break;
        }
        st = ems_resize(vm, h, BX(r));
        SET_BX(r, vm->ems[h].npages);
        break;
    }
    case 0x52:
        if (sub == 0 || sub == 2)
            SET_AL(r, 0);
        break;
    case 0x53: {
        u16 h = DX(r);
        if (h >= EMS_HANDLES || !vm->ems[h].used) {
            st = 0x83;
            break;
        }
        if (sub == 0)
            vm_write(vm, LIN(ES(r), DI(r)), vm->ems[h].name, 8);
        else
            vm_read(vm, LIN(DS(r), SI(r)), vm->ems[h].name, 8);
        break;
    }
    case 0x54:
        if (sub == 0) {
            u32 lin = LIN(ES(r), DI(r));
            u16 n = 0;
            for (int h = 0; h < EMS_HANDLES; h++)
                if (vm->ems[h].used) {
                    vm_wr16(vm, lin + n * 10, h);
                    vm_write(vm, lin + n * 10 + 2, vm->ems[h].name, 8);
                    n++;
                }
            SET_AL(r, n);
        } else if (sub == 1) {
            char nm[8];
            vm_read(vm, LIN(DS(r), SI(r)), nm, 8);
            st = 0xA0;
            for (int h = 0; h < EMS_HANDLES; h++)
                if (vm->ems[h].used && !memcmp(vm->ems[h].name, nm, 8)) {
                    SET_DX(r, h);
                    st = 0;
                    break;
                }
        } else {
            SET_BX(r, EMS_HANDLES);
        }
        break;
    case 0x57:
        st = ems_move(vm, LIN(DS(r), SI(r)), sub == 1);
        break;
    case 0x58:
        if (sub == 0) {
            u32 lin = LIN(ES(r), DI(r));
            for (int p = 0; p < 4; p++) {
                vm_wr16(vm, lin + p * 4, EMS_SEG + p * 0x400);
                vm_wr16(vm, lin + p * 4 + 2, p);
            }
        }
        SET_CX(r, 4);
        break;
    case 0x59:
        if (sub == 0) {
            u32 lin = LIN(ES(r), DI(r));
            vm_wr16(vm, lin, 1024);
            vm_wr16(vm, lin + 2, 0);
            vm_wr16(vm, lin + 4, 16);
            vm_wr16(vm, lin + 6, 0);
            vm_wr16(vm, lin + 8, 0);
        } else {
            SET_BX(r, EMS_MAX_PAGES - vm->ems_used_pages);
            SET_DX(r, EMS_MAX_PAGES);
        }
        break;
    case 0x5B:
        if (sub == 0 || sub == 3) {
            SET_BL(r, 0);
            r->v86_es = 0;
            SET_DI(r, 0);
        }
        break;
    case 0x5C:
        break;
    default:
        st = 0x84;                          /* includes VCPI (DEh): not offered */
        break;
    }
    SET_AH(r, st);
    return HLE_RET;
}

/* ------------------------------------------------------------------ XMS */
static u32 xms_free_kb(struct vm *vm) { return XMS_TOTAL_KB - vm->xms_used_kb; }

static void a20_apply(struct vm *vm)
{
    bool want = vm->a20_global || vm->a20_local > 0;
    if (want != vm->a20)
        vm_set_a20(vm, want);
}

void xms_free_vm(struct vm *vm)
{
    for (int i = 0; i < XMS_HANDLES; i++) {
        if (vm->xms[i].mem)
            vfree(vm->xms[i].mem);
        vm->xms[i].mem = NULL;
        vm->xms[i].used = false;
    }
}

static int xms_setsize(struct vm *vm, int i, u32 kb)
{
    struct xmsblock *b = &vm->xms[i];
    if (kb > b->kb && kb - b->kb > xms_free_kb(vm))
        return 0xA0;
    u8 *nm = kb ? vmalloc(kb * 1024) : NULL;
    if (kb && !nm)
        return 0xA0;
    if (kb)
        memset(nm, 0, kb * 1024);
    if (b->mem) {
        if (nm)
            memcpy(nm, b->mem, MIN(kb, b->kb) * 1024);
        vfree(b->mem);
    }
    vm->xms_used_kb = vm->xms_used_kb - b->kb + kb;
    b->mem = nm;
    b->kb = kb;
    return 0;
}

static int xms_alloc(struct vm *vm, u32 kb, u16 *handle)
{
    for (int i = 1; i < XMS_HANDLES; i++)
        if (!vm->xms[i].used) {
            memset(&vm->xms[i], 0, sizeof vm->xms[i]);
            int e = xms_setsize(vm, i, kb);
            if (e)
                return e;
            vm->xms[i].used = true;
            *handle = i;
            return 0;
        }
    return 0xA1;
}

static bool xms_valid(struct vm *vm, u16 h) { return h && h < XMS_HANDLES && vm->xms[h].used; }

static int xms_move(struct vm *vm, u32 desc)
{
    u32 len = vm_rd32(vm, desc);
    u16 sh = vm_rd16(vm, desc + 4);
    u32 so = vm_rd32(vm, desc + 6);
    u16 dh = vm_rd16(vm, desc + 10);
    u32 dof = vm_rd32(vm, desc + 12);
    if (len & 1)
        return 0xA7;
    if (sh && !xms_valid(vm, sh))
        return 0xA3;
    if (dh && !xms_valid(vm, dh))
        return 0xA5;
    if (sh && (u64)so + len > (u64)vm->xms[sh].kb * 1024)
        return 0xA4;
    if (dh && (u64)dof + len > (u64)vm->xms[dh].kb * 1024)
        return 0xA6;
    u32 slin = sh ? 0 : LIN(so >> 16, so & 0xFFFF);
    u32 dlin = dh ? 0 : LIN(dof >> 16, dof & 0xFFFF);
    if (sh && dh) {
        memmove(vm->xms[dh].mem + dof, vm->xms[sh].mem + so, len);
    } else if (sh) {
        vm_write(vm, dlin, vm->xms[sh].mem + so, len);
    } else if (dh) {
        vm_read(vm, slin, vm->xms[dh].mem + dof, len);
    } else {
        u8 buf[512];
        for (u32 done = 0; done < len;) {
            u32 k = MIN(len - done, (u32)sizeof buf);
            vm_read(vm, slin + done, buf, k);
            vm_write(vm, dlin + done, buf, k);
            done += k;
        }
    }
    return 0;
}

int xms_call(struct vm *vm, struct regs *r)
{
    u8 fn = AH(r);
    int e = 0;
    u16 h;
    switch (fn) {
    case 0x00:
        SET_AX(r, 0x0300);
        SET_BX(r, 0x0301);
        SET_DX(r, 1);
        return HLE_RET;
    case 0x01:
        if (vm->hma_used)
            e = 0x91;
        else
            vm->hma_used = true;
        break;
    case 0x02:
        if (!vm->hma_used)
            e = 0x93;
        vm->hma_used = false;
        break;
    case 0x03:
        vm->a20_global = true;
        a20_apply(vm);
        break;
    case 0x04:
        vm->a20_global = false;
        a20_apply(vm);
        break;
    case 0x05:
        vm->a20_local++;
        a20_apply(vm);
        break;
    case 0x06:
        if (vm->a20_local)
            vm->a20_local--;
        a20_apply(vm);
        break;
    case 0x07:
        SET_AX(r, vm->a20);
        SET_BL(r, 0);
        return HLE_RET;
    case 0x08:
        SET_AX(r, xms_free_kb(vm));
        SET_DX(r, xms_free_kb(vm));
        SET_BL(r, 0);
        return HLE_RET;
    case 0x88:
        r->eax = xms_free_kb(vm);
        r->edx = xms_free_kb(vm);
        r->ecx = 0x00100000 + XMS_TOTAL_KB * 1024 - 1;
        SET_BL(r, 0);
        return HLE_RET;
    case 0x09:
    case 0x89:
        e = xms_alloc(vm, fn == 0x09 ? DX(r) : r->edx, &h);
        if (!e)
            SET_DX(r, h);
        break;
    case 0x0A:
        if (!xms_valid(vm, DX(r)))
            e = 0xA2;
        else if (vm->xms[DX(r)].locks)
            e = 0xAB;
        else {
            xms_setsize(vm, DX(r), 0);
            vm->xms[DX(r)].used = false;
        }
        break;
    case 0x0B:
        e = xms_move(vm, LIN(DS(r), SI(r)));
        break;
    case 0x0C:
        if (!xms_valid(vm, DX(r))) {
            e = 0xA2;
            break;
        }
        vm->xms[DX(r)].locks++;
        {
            u32 addr = 0x00200000 + DX(r) * 0x00400000;
            SET_DX(r, addr >> 16);
            SET_BX(r, addr & 0xFFFF);
        }
        break;
    case 0x0D:
        if (!xms_valid(vm, DX(r)))
            e = 0xA2;
        else if (!vm->xms[DX(r)].locks)
            e = 0xAA;
        else
            vm->xms[DX(r)].locks--;
        break;
    case 0x0E:
    case 0x8E: {
        if (!xms_valid(vm, DX(r))) {
            e = 0xA2;
            break;
        }
        u16 freeh = 0;
        for (int i = 1; i < XMS_HANDLES; i++)
            freeh += !vm->xms[i].used;
        SET_BH(r, vm->xms[DX(r)].locks);
        if (fn == 0x0E) {
            SET_BL(r, freeh);
            SET_DX(r, vm->xms[DX(r)].kb);
        } else {
            SET_CX(r, freeh);
            r->edx = vm->xms[DX(r)].kb;
        }
        SET_AX(r, 1);
        return HLE_RET;
    }
    case 0x0F:
    case 0x8F:
        if (!xms_valid(vm, DX(r)))
            e = 0xA2;
        else if (vm->xms[DX(r)].locks)
            e = 0xAB;
        else
            e = xms_setsize(vm, DX(r), fn == 0x0F ? BX(r) : r->ebx);
        break;
    case 0x10: {
        u16 seg, big = 0;
        int err = dos_umb_alloc(vm, DX(r), &seg, &big);
        if (err) {
            SET_AX(r, 0);
            SET_BL(r, big ? 0xB0 : 0xB1);
            SET_DX(r, big);
            return HLE_RET;
        }
        SET_BX(r, seg);
        SET_AX(r, 1);
        return HLE_RET;
    }
    case 0x11:
        e = dos_umb_free(vm, DX(r)) ? 0xB2 : 0;
        break;
    case 0x12: {
        u16 big;
        e = dos_mcb_resize(vm, DX(r), BX(r), &big) ? 0xB0 : 0;
        if (e)
            SET_DX(r, big);
        break;
    }
    default:
        e = 0x80;
        break;
    }
    if (e) {
        SET_AX(r, 0);
        SET_BL(r, e);
    } else {
        SET_AX(r, 1);
        if (fn != 0x0C)
            SET_BL(r, 0);
    }
    return HLE_RET;
}
