/*
 * Emulation of a single guest instruction whose memory operand lies in a
 * trapped part of the address space: planar VGA memory, the video/system
 * ROM (writes are dropped), unmapped holes (reads return FFh) or an unmapped
 * EMS window.
 *
 * Only the memory-operand instruction forms real-mode code uses on such
 * memory are handled: MOV in all its forms, the string instructions with
 * REP (a whole REP MOVS/STOS runs in one trap), the ALU group with its
 * immediate forms, TEST/NOT/NEG/MUL/DIV, INC/DEC, XCHG, shifts and rotates,
 * MOVZX/MOVSX, SETcc, bit tests, PUSH/POP of memory, LES/LDS. Every access
 * goes through the VM's memory accessors, so VGA reads load the latches and
 * writes follow the current write mode byte by byte, as on the hardware.
 * Flags are computed the way the CPU does for each operation.
 *
 * After a trap the monitor can go on interpreting (emu_burst): drawing and
 * hardware code is a tight loop of port writes and video accesses with a
 * few register instructions between them, and each of those accesses would
 * otherwise be a trap of its own, which costs far more on the host than
 * interpreting the handful of instructions in between. For that the decoder
 * also runs the plain register, stack, jump, far call and port
 * instructions, and the ones that only touch the virtual interrupt flag
 * (CLI, STI, PUSHF, POPF, IRET), which trap natively as well.
 *
 * The same decoder serves a DPMI client in protected mode (emu_mem_insn_pm):
 * segment bases come from its descriptors, the default operand and address
 * sizes from its code segment, and 32-bit offsets are not truncated. Forms
 * that would load a segment register or touch the stack are left to the
 * client's exception handling there.
 */
#include "vm.h"

struct emu {
    struct vm *vm;
    struct regs *r;
    u8 b[16];
    int n;
    bool o32, a32;
    int seg;                /* 0 ES 1 CS 2 SS 3 DS 4 FS 5 GS, -1 default */
    int rep;
    /* decoded modrm */
    int mod, reg, rm;
    u32 lin;                /* memory operand */
    u32 ea;                 /* ... its offset */
    bool mem;
    bool burst;             /* interpreting on after a trap: ports and jumps too */
    /* protected mode (DPMI client) */
    bool pm;
    u32 base[6];            /* ES CS SS DS FS GS */
};

/* Registers are found through tables of their offsets in the trap frame,
 * not switches: the decoder runs for every interpreted instruction, and on
 * an emulating host every indirect jump a switch compiles to is costly. */
#define ROFF(f) ((u8)__builtin_offsetof(struct regs, f))
static const u8 sreg_off[8] = { ROFF(v86_es), ROFF(cs), ROFF(ss), ROFF(v86_ds), ROFF(v86_fs), ROFF(v86_gs),
                                ROFF(v86_ds), ROFF(v86_ds) };
static const u8 reg_off[8] = { ROFF(eax), ROFF(ecx), ROFF(edx), ROFF(ebx), ROFF(useresp), ROFF(ebp), ROFF(esi),
                               ROFF(edi) };

static inline u16 sreg(struct regs *r, int s) { return (u16)*(u32 *)((u8 *)r + sreg_off[s & 7]); }

static inline u32 seglin(struct emu *e, int s, u32 off)
{
    if (e->pm)
        return e->base[s] + off;
    return ((u32)sreg(e->r, s) << 4) + (u16)off;
}

static void set_sreg(struct regs *r, int s, u16 v)
{
    switch (s) {
    case 0: r->v86_es = v; break;
    case 2: r->ss = v; break;
    case 3: r->v86_ds = v; break;
    case 4: r->v86_fs = v; break;
    case 5: r->v86_gs = v; break;
    default: break;
    }
}

static inline u32 *reg32p(struct regs *r, int i) { return (u32 *)((u8 *)r + reg_off[i & 7]); }

static inline u32 getreg(struct regs *r, int i, int size)
{
    if (size == 1) {
        u32 v = *reg32p(r, i & 3);
        return (v >> ((i & 4) << 1)) & 0xFF;
    }
    u32 v = *reg32p(r, i);
    return size == 2 ? v & 0xFFFF : v;
}

static inline void setreg(struct regs *r, int i, int size, u32 v)
{
    if (size == 1) {
        u32 *p = reg32p(r, i & 3);
        int sh = (i & 4) << 1;
        *p = (*p & ~(0xFFu << sh)) | ((v & 0xFF) << sh);
    } else if (size == 2) {
        u32 *p = reg32p(r, i);
        *p = (*p & 0xFFFF0000u) | (v & 0xFFFF);
    } else {
        *reg32p(r, i) = v;
    }
}

int emu_modrm_len(const u8 *p, bool a32)
{
    u8 m = p[0];
    int mod = m >> 6, rm = m & 7, n = 1;
    if (mod == 3)
        return 1;
    if (!a32) {
        if (mod == 0 && rm == 6)
            return 3;
        return n + (mod == 1 ? 1 : mod == 2 ? 2 : 0);
    }
    if (rm == 4)
        n++;
    if (mod == 0 && (rm == 5 || (rm == 4 && (p[1] & 7) == 5)))
        return n + 4;
    return n + (mod == 1 ? 1 : mod == 2 ? 4 : 0);
}

static void modrm(struct emu *e)
{
    struct regs *r = e->r;
    u8 m = e->b[e->n++];
    e->mod = m >> 6;
    e->reg = (m >> 3) & 7;
    e->rm = m & 7;
    e->mem = e->mod != 3;
    if (!e->mem)
        return;
    u32 ea = 0;
    int defseg = 3;
    if (!e->a32) {
        /* BX+SI, BX+DI, BP+SI, BP+DI, SI, DI, BP (or disp16), BX */
        static const u8 base16[8] = { 3, 3, 5, 5, 6, 7, 5, 3 };
        static const u8 idx16[8] = { 6, 7, 6, 7, 8, 8, 8, 8 };
        if (e->mod == 0 && e->rm == 6) {
            ea = e->b[e->n] | (e->b[e->n + 1] << 8);
            e->n += 2;
        } else {
            ea = *reg32p(r, base16[e->rm]);
            if (idx16[e->rm] < 8)
                ea += *reg32p(r, idx16[e->rm]);
            if (e->rm == 2 || e->rm == 3 || e->rm == 6)
                defseg = 2;
        }
        if (e->mod == 1)
            ea += (s8)e->b[e->n++];
        else if (e->mod == 2) {
            ea += (s16)(e->b[e->n] | (e->b[e->n + 1] << 8));
            e->n += 2;
        }
        ea &= 0xFFFF;
    } else {
        int base = e->rm;
        if (base == 4) {
            u8 sib = e->b[e->n++];
            int sc = sib >> 6, idx = (sib >> 3) & 7;
            base = sib & 7;
            if (idx != 4)
                ea = *reg32p(r, idx) << sc;
            if (base == 5 && e->mod == 0) {
                ea += *(u32 *)(e->b + e->n);
                e->n += 4;
                base = -1;
            }
        } else if (base == 5 && e->mod == 0) {
            ea = *(u32 *)(e->b + e->n);
            e->n += 4;
            base = -1;
        }
        if (base >= 0) {
            ea += *reg32p(r, base);
            if (base == 4 || base == 5)
                defseg = 2;
        }
        if (e->mod == 1)
            ea += (s8)e->b[e->n++];
        else if (e->mod == 2) {
            ea += *(u32 *)(e->b + e->n);
            e->n += 4;
        }
        if (!e->pm)
            ea &= 0xFFFF;
    }
    int s = e->seg >= 0 ? e->seg : defseg;
    e->ea = ea;
    e->lin = seglin(e, s, ea);
}

/* an access the CPU could not have made without a trap */
static inline void touch(struct vm *vm, u32 lin)
{
    if (lin >= 0xA0000 && lin < 0xC0000 && vm->pt && !(vm->pt[lin >> 12] & PTE_P))
        vm->emu_touch = true;
}

static u32 mrd(struct vm *vm, u32 lin, int size)
{
    if (size == 1 && lin >= 0xA0000 && lin < 0xC0000 && vm->ptype[lin >> 12] == PG_VGA) {
        touch(vm, lin);
        return vga_mem_read(vm, lin);
    }
    touch(vm, lin);
    if (lin + size > (VM_NPAGES << 12)) {       /* protected mode: above the machine's memory */
        u32 v = 0;
        dpmi_read(vm, lin, &v, size);
        return v;
    }
    if (size == 1) return vm_rd8(vm, lin);
    if (size == 2) return vm_rd16(vm, lin);
    return vm_rd32(vm, lin);
}

static void mwr(struct vm *vm, u32 lin, int size, u32 v)
{
    if (size == 1 && lin >= 0xA0000 && lin < 0xC0000 && vm->ptype[lin >> 12] == PG_VGA) {
        touch(vm, lin);
        vga_mem_write(vm, lin, (u8)v);
        return;
    }
    touch(vm, lin);
    if (lin + size > (VM_NPAGES << 12)) {
        dpmi_write(vm, lin, &v, size);
        return;
    }
    if (size == 1) vm_wr8(vm, lin, v);
    else if (size == 2) vm_wr16(vm, lin, v);
    else vm_wr32(vm, lin, v);
}

static u32 rm_read(struct emu *e, int size)
{
    return e->mem ? mrd(e->vm, e->lin, size) : getreg(e->r, e->rm, size);
}

static void rm_write(struct emu *e, int size, u32 v)
{
    if (e->mem)
        mwr(e->vm, e->lin, size, v);
    else
        setreg(e->r, e->rm, size, v);
}

static u32 imm(struct emu *e, int size)
{
    u32 v;
    if (size == 1) v = e->b[e->n];
    else if (size == 2) v = e->b[e->n] | (e->b[e->n + 1] << 8);
    else v = *(u32 *)(e->b + e->n);
    e->n += size;
    return v;
}

/* ------------------------------------------------------------------ flags */
static u32 mask_of(int size) { return size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFu; }
static u32 sign_of(int size) { return size == 1 ? 0x80 : size == 2 ? 0x8000 : 0x80000000u; }

static bool parity(u8 v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

static void szp(struct regs *r, u32 res, int size)
{
    r->eflags &= ~(EFLAGS_ZF | EFLAGS_SF | EFLAGS_PF);
    res &= mask_of(size);
    if (!res) r->eflags |= EFLAGS_ZF;
    if (res & sign_of(size)) r->eflags |= EFLAGS_SF;
    if (parity(res)) r->eflags |= EFLAGS_PF;
}

/* ALU op 0 add 1 or 2 adc 3 sbb 4 and 5 sub 6 xor 7 cmp */
static u32 alu(struct regs *r, int op, int size, u32 a, u32 b)
{
    u32 m = mask_of(size), sg = sign_of(size);
    a &= m;
    b &= m;
    u32 cin = (r->eflags & EFLAGS_CF) ? 1 : 0;
    u32 res;
    u64 wide;
    r->eflags &= ~(EFLAGS_CF | EFLAGS_OF | EFLAGS_AF);
    switch (op) {
    case 0:
    case 2:
        wide = (u64)a + b + (op == 2 ? cin : 0);
        res = (u32)wide & m;
        if (wide > m) r->eflags |= EFLAGS_CF;
        if ((a ^ res) & (b ^ res) & sg) r->eflags |= EFLAGS_OF;
        if ((a ^ b ^ res) & 0x10) r->eflags |= EFLAGS_AF;
        break;
    case 3:
    case 5:
    case 7: {
        u32 c = op == 3 ? cin : 0;
        res = (a - b - c) & m;
        if ((u64)a < (u64)b + c) r->eflags |= EFLAGS_CF;
        if ((a ^ b) & (a ^ res) & sg) r->eflags |= EFLAGS_OF;
        if ((a ^ b ^ res) & 0x10) r->eflags |= EFLAGS_AF;
        break;
    }
    case 1: res = a | b; break;
    case 4: res = a & b; break;
    default: res = a ^ b; break;
    }
    szp(r, res, size);
    return res;
}

static u32 incdec(struct regs *r, int size, u32 a, bool dec)
{
    u32 cf = r->eflags & EFLAGS_CF;
    u32 res = alu(r, dec ? 5 : 0, size, a, 1);
    r->eflags = (r->eflags & ~EFLAGS_CF) | cf;
    return res;
}

static u32 shift(struct regs *r, int op, int size, u32 v, u32 cnt)
{
    u32 m = mask_of(size), sg = sign_of(size);
    int bits = size * 8;
    cnt &= 0x1F;
    v &= m;
    if (!cnt)
        return v;
    u32 cf = 0, res = v;
    switch (op) {
    case 0:     /* ROL */
        for (u32 i = 0; i < cnt; i++) {
            cf = (res & sg) ? 1 : 0;
            res = ((res << 1) | cf) & m;
        }
        break;
    case 1:     /* ROR */
        for (u32 i = 0; i < cnt; i++) {
            cf = res & 1;
            res = (res >> 1) | (cf ? sg : 0);
        }
        cf = (res & sg) ? 1 : 0;
        break;
    case 2: {   /* RCL */
        u32 c = (r->eflags & EFLAGS_CF) ? 1 : 0;
        for (u32 i = 0; i < cnt; i++) {
            u32 out = (res & sg) ? 1 : 0;
            res = ((res << 1) | c) & m;
            c = out;
        }
        cf = c;
        break;
    }
    case 3: {   /* RCR */
        u32 c = (r->eflags & EFLAGS_CF) ? 1 : 0;
        for (u32 i = 0; i < cnt; i++) {
            u32 out = res & 1;
            res = (res >> 1) | (c ? sg : 0);
            c = out;
        }
        cf = c;
        break;
    }
    case 4:
    case 6:     /* SHL */
        cf = cnt <= (u32)bits ? (v >> (bits - cnt)) & 1 : 0;
        res = cnt < (u32)bits ? (v << cnt) & m : 0;
        break;
    case 5:     /* SHR */
        cf = (v >> (cnt - 1)) & 1;
        res = cnt < (u32)bits ? v >> cnt : 0;
        break;
    default: {  /* SAR */
        s32 sv = size == 1 ? (s8)v : size == 2 ? (s16)v : (s32)v;
        cf = (sv >> (cnt - 1)) & 1;
        res = (u32)(sv >> (cnt > 31 ? 31 : cnt)) & m;
        break;
    }
    }
    r->eflags &= ~(EFLAGS_CF | EFLAGS_OF);
    if (cf) r->eflags |= EFLAGS_CF;
    if (op >= 4)
        szp(r, res, size);
    bool msb = (res & sg) != 0;
    if (op == 0 || op == 2 || op == 4 || op == 6) {
        if (msb != (bool)cf) r->eflags |= EFLAGS_OF;
    } else if (op == 5) {
        if (v & sg) r->eflags |= EFLAGS_OF;
    } else if (op == 1 || op == 3) {
        if (((res >> (bits - 1)) ^ (res >> (bits - 2))) & 1) r->eflags |= EFLAGS_OF;
    }
    return res;
}

static bool cond(struct regs *r, int cc)
{
    u32 f = r->eflags;
    bool c = f & EFLAGS_CF, z = f & EFLAGS_ZF, s = f & EFLAGS_SF, o = f & EFLAGS_OF, p = f & EFLAGS_PF;
    bool v;
    switch (cc >> 1) {
    case 0: v = o; break;
    case 1: v = c; break;
    case 2: v = z; break;
    case 3: v = c || z; break;
    case 4: v = s; break;
    case 5: v = p; break;
    case 6: v = s != o; break;
    default: v = z || (s != o); break;
    }
    return (cc & 1) ? !v : v;
}

/* ------------------------------------------------------------------ strings */
static void string_op(struct emu *e, u8 op)
{
    struct vm *vm = e->vm;
    struct regs *r = e->r;
    int size = (op & 1) ? (e->o32 ? 4 : 2) : 1;
    int step = (r->eflags & EFLAGS_DF) ? -size : size;
    int src_seg = e->seg >= 0 ? e->seg : 3;
    u32 cnt = e->rep ? (e->a32 ? r->ecx : CX(r)) : 1;
    u32 i;
    for (i = 0; i < cnt; i++) {
        u32 si = e->a32 ? r->esi : SI(r), di = e->a32 ? r->edi : DI(r);
        u32 slin = seglin(e, src_seg, e->pm ? si : (u16)si), dlin = seglin(e, 0, e->pm ? di : (u16)di);
        bool stop = false;
        switch (op) {
        case 0xA4: case 0xA5:
            mwr(vm, dlin, size, mrd(vm, slin, size));
            break;
        case 0xAA: case 0xAB:
            mwr(vm, dlin, size, getreg(r, 0, size));
            break;
        case 0xAC: case 0xAD:
            setreg(r, 0, size, mrd(vm, slin, size));
            break;
        case 0xA6: case 0xA7:
            alu(r, 7, size, mrd(vm, slin, size), mrd(vm, dlin, size));
            break;
        case 0xAE: case 0xAF:
            alu(r, 7, size, getreg(r, 0, size), mrd(vm, dlin, size));
            break;
        }
        if (op == 0xA4 || op == 0xA5 || op == 0xAC || op == 0xAD || op == 0xA6 || op == 0xA7) {
            if (e->a32) r->esi += step; else SET_SI(r, si + step);
        }
        if (op != 0xAC && op != 0xAD) {
            if (e->a32) r->edi += step; else SET_DI(r, di + step);
        }
        if (e->rep && (op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF)) {
            bool z = (r->eflags & EFLAGS_ZF) != 0;
            if ((e->rep == 0xF3 && !z) || (e->rep == 0xF2 && z))
                stop = true;
        }
        if (stop) {
            i++;
            break;
        }
    }
    if (e->rep) {
        u32 left = cnt - i;
        if (e->a32) r->ecx = left; else SET_CX(r, left);
    }
}

/* ------------------------------------------------------------------ main */
static bool run(struct emu *e, bool cs32);

/* An interpreted port read takes as long as one on the ISA bus, about a
 * microsecond: programs time short delays by counting port reads (the AdLib
 * register delays, its timer detection, joystick and DSP polling), and an
 * interpreter answering several times faster would cut those short. Writes
 * are not paced: nothing times itself with them, and palette loads are
 * hundreds of them a frame. */
static void isa_pace(struct vm *vm)
{
    if (!cpu.tsc_hz)
        return;
    u64 us = vm->tsc_per_us;
    if (!us)
        us = vm->tsc_per_us = udiv64(cpu.tsc_hz, 1000000, NULL);
    u64 now = rdtsc();
    while (now - vm->io_last < us) {
        __asm__ volatile("pause");
        now = rdtsc();
    }
    vm->io_last = now;
}

/* the instructions with no memory operand an interpreted burst runs through:
 * register arithmetic, moves of immediates, the stack, jumps, port I/O */
static bool run_plain(struct emu *e, u8 op, int osz, u16 ip)
{
    struct vm *vm = e->vm;
    struct regs *r = e->r;
    int size;
    u32 a, b;
    s32 rel = 0;
    bool jump = false;
    switch (op) {
    case 0x04: case 0x05: case 0x0C: case 0x0D: case 0x14: case 0x15: case 0x1C: case 0x1D:
    case 0x24: case 0x25: case 0x2C: case 0x2D: case 0x34: case 0x35: case 0x3C: case 0x3D: {
        size = (op & 1) ? osz : 1;
        a = getreg(r, 0, size);
        b = imm(e, size);
        u32 res = alu(r, op >> 3, size, a, b);
        if ((op >> 3) != 7)
            setreg(r, 0, size, res);
        break;
    }
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        setreg(r, op & 7, osz, incdec(r, osz, getreg(r, op & 7, osz), op >= 0x48));
        break;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        a = getreg(r, op & 7, osz);
        if (osz == 4)
            vpush16(vm, r, a >> 16);
        vpush16(vm, r, (u16)a);
        break;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        a = vpop16(vm, r);
        if (osz == 4)
            a |= (u32)vpop16(vm, r) << 16;
        setreg(r, op & 7, osz, a);
        break;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F:
        rel = (s8)imm(e, 1);
        jump = cond(r, op & 15);
        break;
    case 0x8D:
        modrm(e);
        if (!e->mem)
            return false;
        setreg(r, e->reg, osz, e->ea);
        break;
    case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        a = getreg(r, 0, osz);
        setreg(r, 0, osz, getreg(r, op & 7, osz));
        setreg(r, op & 7, osz, a);
        break;
    case 0x98:
        if (osz == 2) SET_AX(r, (u16)(s16)(s8)AL(r)); else r->eax = (u32)(s32)(s16)AX(r);
        break;
    case 0x99:
        if (osz == 2) SET_DX(r, (AX(r) & 0x8000) ? 0xFFFF : 0); else r->edx = (r->eax & 0x80000000u) ? ~0u : 0;
        break;
    case 0xA8: case 0xA9:
        size = (op & 1) ? osz : 1;
        alu(r, 4, size, getreg(r, 0, size), imm(e, size));
        break;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        setreg(r, op & 7, 1, imm(e, 1));
        break;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        setreg(r, op & 7, osz, imm(e, osz));
        break;
    case 0xC2: case 0xC3: {                     /* RET near */
        u16 n = op == 0xC2 ? (u16)imm(e, 2) : 0;
        u16 to = vpop16(vm, r);
        SET_SP(r, SP(r) + n);
        r->eip = to;
        return true;
    }
    case 0xCA: case 0xCB: {                     /* RETF */
        if (osz == 4)
            return false;
        u16 n = op == 0xCA ? (u16)imm(e, 2) : 0;
        u16 to = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        SET_SP(r, SP(r) + n);
        r->eip = to;
        return true;
    }
    case 0x9A: {                                /* CALL far ptr16:16 */
        if (osz == 4)
            return false;
        u16 off = (u16)imm(e, 2), seg = (u16)imm(e, 2);
        vpush16(vm, r, CS(r));
        vpush16(vm, r, (u16)(ip + e->n));
        r->cs = seg;
        r->eip = off;
        return true;
    }
    case 0x68:                                  /* PUSH imm */
        a = imm(e, osz);
        if (osz == 4)
            vpush16(vm, r, a >> 16);
        vpush16(vm, r, (u16)a);
        break;
    case 0x6A:                                  /* PUSH imm8 (sign-extended) */
        a = (u32)(s32)(s8)imm(e, 1);
        if (osz == 4)
            vpush16(vm, r, a >> 16);
        vpush16(vm, r, (u16)a);
        break;
    case 0xC9:                                  /* LEAVE */
        if (osz == 4)
            return false;
        SET_SP(r, BP(r));
        SET_BP(r, vpop16(vm, r));
        break;
    case 0x9B:                                  /* WAIT */
        break;
    case 0xE8: {                                /* CALL near */
        rel = osz == 4 ? (s32)imm(e, 4) : (s16)imm(e, 2);
        vpush16(vm, r, (u16)(ip + e->n));
        r->eip = (u16)(ip + e->n + rel);
        return true;
    }
    case 0xE9:
        rel = osz == 4 ? (s32)imm(e, 4) : (s16)imm(e, 2);
        jump = true;
        break;
    case 0xEB:
        rel = (s8)imm(e, 1);
        jump = true;
        break;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        rel = (s8)imm(e, 1);
        u32 c = e->a32 ? r->ecx : CX(r);
        if (op == 0xE3) {
            jump = c == 0;
            break;
        }
        c = e->a32 ? c - 1 : (u16)(c - 1);
        if (e->a32) r->ecx = c; else SET_CX(r, c);
        bool z = (r->eflags & EFLAGS_ZF) != 0;
        jump = c != 0 && (op == 0xE2 || (op == 0xE1 ? z : !z));
        break;
    }
    case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xEC: case 0xED: case 0xEE: case 0xEF: {
        u16 port = op < 0xEC ? (u16)imm(e, 1) : DX(r);
        size = (op & 1) ? osz : 1;
        vm->io_lin = LIN(CS(r), ip);
        vm->io_len = (u32)e->n;
        if (!(op & 2))
            isa_pace(vm);               /* reads: what delay loops count */
        if (!(op & 2)) {
            u32 v = 0;
            for (int i = 0; i < size; i++)
                v |= (u32)vm_in(vm, port + i) << (8 * i);
            setreg(r, 0, size, v);
        } else {
            u32 v = getreg(r, 0, size);
            for (int i = 0; i < size; i++)
                vm_out(vm, port + i, (u8)(v >> (8 * i)));
        }
        vm->emu_touch = true;
        break;
    }
    case 0x06: case 0x0E: case 0x16: case 0x1E:         /* PUSH ES/CS/SS/DS */
        vpush16(vm, r, sreg(r, op >> 3));
        break;
    case 0x07: case 0x17: case 0x1F:                    /* POP ES/SS/DS */
        set_sreg(r, op >> 3, vpop16(vm, r));
        break;
    case 0x9E:                                          /* SAHF */
        r->eflags = (r->eflags & ~0xD5u) | (AH(r) & 0xD5u);
        break;
    case 0x9F:                                          /* LAHF */
        SET_AH(r, (u8)((r->eflags & 0xD5u) | 2));
        break;
    case 0xD7:                                          /* XLAT */
        SET_AL(r, mrd(vm, seglin(e, e->seg >= 0 ? e->seg : 3, (u16)(BX(r) + AL(r))), 1));
        break;
    /* The instructions that touch the virtual interrupt flag trap when run
     * natively (IOPL 0), so they count as touches: drawing code brackets
     * every few video accesses with CLI/STI (Lemmings' masked blits), and
     * each would otherwise be two traps of its own. Whenever the program
     * could take an interrupt afterwards and one is due, the burst ends so
     * the return path delivers it, as the CPU would after the instruction. */
    case 0xFA:                                          /* CLI */
        vm->vif = false;
        vm->emu_touch = true;
        break;
    case 0xFB:                                          /* STI */
        vm->vif = true;
        vm->emu_touch = true;
        vm_update_devices(vm);
        if (vm_irq_due(vm))
            vm->emu_stop = true;
        break;
    case 0x9C: {                                        /* PUSHF */
        u32 f = vm_get_flags(vm, r);
        if (osz == 4)
            vpush16(vm, r, (u16)((f & ~(EFLAGS_VM | EFLAGS_RF)) >> 16));
        vpush16(vm, r, (u16)f);
        vm->emu_touch = true;
        break;
    }
    case 0x9D: {                                        /* POPF */
        bool was = vm->vif;
        if (osz == 4) {
            u32 f = vpop16(vm, r);
            f |= (u32)vpop16(vm, r) << 16;
            vm_set_flags(vm, r, f, true);
        } else {
            vm_set_flags(vm, r, vpop16(vm, r), false);
        }
        vm->emu_touch = true;
        if (r->eflags & EFLAGS_TF)
            vm->emu_stop = true;
        else if (vm->vif && !was) {
            vm_update_devices(vm);
            if (vm_irq_due(vm))
                vm->emu_stop = true;
        }
        break;
    }
    case 0xCF: {                                        /* IRET */
        u32 f;
        if (osz == 4) {
            u32 lo = vpop16(vm, r), hi = vpop16(vm, r);
            u16 ncs = vpop16(vm, r);
            vpop16(vm, r);
            f = vpop16(vm, r);
            f |= (u32)vpop16(vm, r) << 16;
            r->eip = (lo | (hi << 16)) & 0xFFFF;
            r->cs = ncs;
            vm_set_flags(vm, r, f, true);
        } else {
            u16 nip = vpop16(vm, r);
            u16 ncs = vpop16(vm, r);
            f = vpop16(vm, r);
            r->eip = nip;
            r->cs = ncs;
            vm_set_flags(vm, r, f, false);
        }
        vm->emu_touch = true;
        if (r->eflags & EFLAGS_TF)
            vm->emu_stop = true;
        else if (vm->vif) {
            vm_update_devices(vm);
            if (vm_irq_due(vm))
                vm->emu_stop = true;
        }
        return true;
    }
    case 0xF5: r->eflags ^= EFLAGS_CF; break;
    case 0xF8: r->eflags &= ~EFLAGS_CF; break;
    case 0xF9: r->eflags |= EFLAGS_CF; break;
    case 0xFC: r->eflags &= ~EFLAGS_DF; break;
    case 0xFD: r->eflags |= EFLAGS_DF; break;
    default:
        return false;
    }
    r->eip = (u16)(ip + e->n + (jump ? rel : 0));
    return true;
}

/* the decoder's state for one instruction (no memset or memcpy: this runs
 * for every interpreted instruction, and string instructions are slow on an
 * emulating host) */
static bool fetch(struct emu *e, struct vm *vm, struct regs *r)
{
    e->vm = vm;
    e->r = r;
    e->seg = -1;
    e->rep = 0;
    e->n = 0;
    e->mem = false;
    e->burst = false;
    e->pm = false;
    e->lin = e->ea = 0;
    e->mod = e->reg = e->rm = 0;
    u16 ip = IP(r);
    u32 cs = LIN(CS(r), 0);
    u32 lin = cs + ip;
    if (ip <= 0xFFF0 && (lin & 0xFFF) <= 0xFF0) {   /* within one page: one lookup */
        const u8 *p = vm_ptr(vm, lin);
        if (!p)
            return false;
        u32 *d = (u32 *)e->b;
        const u32 *q = (const u32 *)p;
        d[0] = q[0];
        d[1] = q[1];
        d[2] = q[2];
        d[3] = q[3];
        return true;
    }
    for (int i = 0; i < 16; i++) {
        u8 *p = vm_ptr(vm, cs + (u16)(ip + i));
        if (!p)
            return false;           /* executing from a trapped area: cannot emulate */
        e->b[i] = *p;
    }
    return true;
}

/*
 * Emulate the faulting instruction, and then go on with the instructions
 * after it while they keep touching trapped video memory or ports (see
 * emu_burst): drawing code unrolls its copies (Wolfenstein's screen update
 * is a run of single MOVSB in write mode 1, Keen's tile refresh likewise),
 * and every one of them would otherwise be a fault of its own.
 */
bool emu_mem_insn(struct vm *vm, struct regs *r)
{
    struct emu E, *e = &E;
    if (!fetch(e, vm, r) || !run(e, false))
        return false;
    emu_burst(vm, r);
    return true;
}

/*
 * Interpret the program's instructions from CS:IP on, after a trap the
 * monitor has just handled (vm->lock held): at most 1024 of them, and only
 * while one in every 12 would have trapped natively (a port, trapped video
 * memory, the interrupt flag), so ordinary code goes back to running
 * natively at once. It stops before any instruction it does not know
 * (software interrupts, HLT, string I/O and the like go back to the CPU and
 * the monitor's own paths), when single-stepping, after a port read that
 * asks the monitor to sleep (a status poll), and whenever the program could
 * take an interrupt that is due (after STI, POPF, IRET, and every 128
 * instructions), which the return path then delivers.
 */
void emu_burst(struct vm *vm, struct regs *r)
{
    if (vm->no_burst)
        return;
    struct emu E, *e = &E;
    int idle = 0;
    u64 t0 = rdtsc();
    vm->emu_stop = false;
    for (int k = 0; k < 1024; k++) {
        if ((r->eflags & EFLAGS_TF) || vm->io_sleep || vm->emu_stop)
            break;
        if ((k & 127) == 127 && vm->vif) {
            /* a long burst: the timer may have come due meanwhile */
            vm_update_devices(vm);
            if (vm_irq_due(vm))
                break;
        }
        if (!fetch(e, vm, r))
            break;
        e->burst = true;
        vm->emu_touch = false;
        if (!run(e, false)) {
            /* the opcode it stopped at, past its prefixes */
            int i = 0;
            while (i < 8 && (e->b[i] == 0x66 || e->b[i] == 0x67 || e->b[i] == 0xF2 || e->b[i] == 0xF3 ||
                             e->b[i] == 0x26 || e->b[i] == 0x2E || e->b[i] == 0x36 || e->b[i] == 0x3E))
                i++;
            vm->burst_stop[e->b[i]]++;
            break;
        }
        vm->batched++;
        if (vm->emu_touch)
            idle = 0;
        else if (++idle >= 12)
            break;
    }
    vm->burst_tsc += rdtsc() - t0;
}

bool emu_mem_insn_pm(struct vm *vm, struct regs *r, const u32 *base, bool cs32)
{
    struct emu E, *e = &E;
    memset(e, 0, sizeof *e);
    e->vm = vm;
    e->r = r;
    e->seg = -1;
    e->pm = true;
    memcpy(e->base, base, sizeof e->base);
    if (!dpmi_read(vm, base[1] + r->eip, e->b, 16))
        return false;
    return run(e, cs32);
}

static bool run(struct emu *e, bool cs32)
{
    struct vm *vm = e->vm;
    struct regs *r = e->r;
    u16 ip = IP(r);
    bool p66 = false, p67 = false;
    for (;;) {
        u8 c = e->b[e->n];
        if (c == 0x66) p66 = true;
        else if (c == 0x67) p67 = true;
        else if (c == 0xF2 || c == 0xF3) e->rep = c;
        else if (c == 0xF0) { }
        else if (c == 0x26) e->seg = 0;
        else if (c == 0x2E) e->seg = 1;
        else if (c == 0x36) e->seg = 2;
        else if (c == 0x3E) e->seg = 3;
        else if (c == 0x64) e->seg = 4;
        else if (c == 0x65) e->seg = 5;
        else break;
        if (++e->n > 12)
            return false;
    }
    e->o32 = cs32 != p66;
    e->a32 = cs32 != p67;
    u8 op = e->b[e->n++];
    int osz = e->o32 ? 4 : 2;
    int size;
    u32 a, b;
    switch (op) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x08: case 0x09: case 0x0A: case 0x0B:
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x38: case 0x39: case 0x3A: case 0x3B: {
        int aop = op >> 3;
        size = (op & 1) ? osz : 1;
        modrm(e);
        if (op & 2) {
            a = getreg(r, e->reg, size);
            b = rm_read(e, size);
            u32 res = alu(r, aop, size, a, b);
            if (aop != 7)
                setreg(r, e->reg, size, res);
        } else {
            a = rm_read(e, size);
            b = getreg(r, e->reg, size);
            u32 res = alu(r, aop, size, a, b);
            if (aop != 7)
                rm_write(e, size, res);
        }
        break;
    }
    case 0x80: case 0x81: case 0x82: case 0x83: {
        size = (op & 1) ? osz : 1;
        modrm(e);
        a = rm_read(e, size);
        if (op == 0x83)
            b = (u32)(s32)(s8)imm(e, 1);
        else
            b = imm(e, size);
        u32 res = alu(r, e->reg, size, a, b);
        if (e->reg != 7)
            rm_write(e, size, res);
        break;
    }
    case 0x84: case 0x85:
        size = (op & 1) ? osz : 1;
        modrm(e);
        alu(r, 4, size, rm_read(e, size), getreg(r, e->reg, size));
        break;
    case 0x86: case 0x87:
        size = (op & 1) ? osz : 1;
        modrm(e);
        a = rm_read(e, size);
        rm_write(e, size, getreg(r, e->reg, size));
        setreg(r, e->reg, size, a);
        break;
    case 0x88: case 0x89:
        size = (op & 1) ? osz : 1;
        modrm(e);
        rm_write(e, size, getreg(r, e->reg, size));
        break;
    case 0x8A: case 0x8B:
        size = (op & 1) ? osz : 1;
        modrm(e);
        setreg(r, e->reg, size, rm_read(e, size));
        break;
    case 0x8C:
        modrm(e);
        if (e->pm) {
            u32 sv[6] = { r->es, r->cs, r->ss, r->ds, r->fs, r->gs };
            rm_write(e, 2, e->reg < 6 ? sv[e->reg] : 0);
        } else {
            rm_write(e, 2, sreg(r, e->reg));
        }
        break;
    case 0x8E:
        if (e->pm)
            return false;
        modrm(e);
        set_sreg(r, e->reg, rm_read(e, 2));
        break;
    case 0x8F:
        if (e->pm)
            return false;
        modrm(e);
        if (e->o32) {
            u32 lo = vpop16(vm, r), hi = vpop16(vm, r);
            rm_write(e, 4, lo | (hi << 16));
        } else {
            rm_write(e, 2, vpop16(vm, r));
        }
        break;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        size = (op & 1) ? osz : 1;
        u32 off = e->a32 ? imm(e, 4) : imm(e, 2);
        u32 lin = seglin(e, e->seg >= 0 ? e->seg : 3, off);
        if (op < 0xA2)
            setreg(r, 0, size, mrd(vm, lin, size));
        else
            mwr(vm, lin, size, getreg(r, 0, size));
        break;
    }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        string_op(e, op);
        break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        size = (op & 1) ? osz : 1;
        modrm(e);
        u32 cnt = (op <= 0xC1) ? imm(e, 1) : (op <= 0xD1) ? 1 : CL(r);
        rm_write(e, size, shift(r, e->reg, size, rm_read(e, size), cnt));
        break;
    }
    case 0xC4: case 0xC5: {
        if (e->pm)
            return false;
        modrm(e);
        u16 off = mrd(vm, e->lin, 2), seg = mrd(vm, e->lin + 2, 2);
        setreg(r, e->reg, 2, off);
        if (op == 0xC4) r->v86_es = seg; else r->v86_ds = seg;
        break;
    }
    case 0xC6: case 0xC7:
        size = (op & 1) ? osz : 1;
        modrm(e);
        rm_write(e, size, imm(e, size));
        break;
    case 0xF6: case 0xF7: {
        size = (op & 1) ? osz : 1;
        modrm(e);
        a = rm_read(e, size);
        switch (e->reg) {
        case 0: case 1:
            alu(r, 4, size, a, imm(e, size));
            break;
        case 2:
            rm_write(e, size, ~a);
            break;
        case 3: {
            u32 res = alu(r, 5, size, 0, a);
            rm_write(e, size, res);
            break;
        }
        case 4: case 5: {
            /* MUL / IMUL: accumulator by operand */
            r->eflags &= ~(EFLAGS_CF | EFLAGS_OF);
            if (size == 1) {
                u16 p = e->reg == 4 ? (u16)(AL(r) * (u8)a) : (u16)((s8)AL(r) * (s8)a);
                SET_AX(r, p);
                if (e->reg == 4 ? (p >> 8) != 0 : (s16)p != (s8)p)
                    r->eflags |= EFLAGS_CF | EFLAGS_OF;
            } else if (size == 2) {
                u32 p = e->reg == 4 ? (u32)AX(r) * (u16)a : (u32)((s32)(s16)AX(r) * (s16)a);
                SET_AX(r, p);
                SET_DX(r, p >> 16);
                if (e->reg == 4 ? (p >> 16) != 0 : (s32)p != (s16)p)
                    r->eflags |= EFLAGS_CF | EFLAGS_OF;
            } else {
                u64 p = e->reg == 4 ? (u64)r->eax * a : (u64)((s64)(s32)r->eax * (s32)a);
                r->eax = (u32)p;
                r->edx = (u32)(p >> 32);
                if (e->reg == 4 ? (p >> 32) != 0 : (s64)p != (s32)p)
                    r->eflags |= EFLAGS_CF | EFLAGS_OF;
            }
            break;
        }
        default: {
            /* DIV / IDIV */
            if (e->pm)
                return false;           /* the client's #DE path handles overflow */
            if (!(a & mask_of(size))) {
                vm_soft_int(vm, r, 0, IP(r));
                return true;
            }
            if (size == 1) {
                u16 n = AX(r);
                if (e->reg == 6) {
                    u16 q = n / (u8)a;
                    if (q > 0xFF) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    SET_AL(r, q);
                    SET_AH(r, n % (u8)a);
                } else {
                    s16 q = (s16)n / (s8)a;
                    if (q > 127 || q < -128) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    SET_AL(r, q);
                    SET_AH(r, (s16)n % (s8)a);
                }
            } else if (size == 2) {
                u32 n = ((u32)DX(r) << 16) | AX(r);
                if (e->reg == 6) {
                    u32 q = n / (u16)a;
                    if (q > 0xFFFF) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    SET_AX(r, q);
                    SET_DX(r, n % (u16)a);
                } else {
                    s32 q = (s32)n / (s16)a;
                    if (q > 32767 || q < -32768) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    SET_AX(r, q);
                    SET_DX(r, (s32)n % (s16)a);
                }
            } else {
                u64 n = ((u64)r->edx << 32) | r->eax;
                u64 rem;
                if (e->reg == 6) {
                    u64 q = udiv64(n, a, &rem);
                    if (q >> 32) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    r->eax = (u32)q;
                    r->edx = (u32)rem;
                } else {
                    s64 sn = (s64)n;
                    s32 sd = (s32)a;
                    u64 un = sn < 0 ? (u64)-sn : (u64)sn, ud = sd < 0 ? (u64)-(s64)sd : (u64)sd;
                    u64 q = udiv64(un, ud, &rem);
                    bool neg = (sn < 0) != (sd < 0);
                    if (q > (neg ? 0x80000000ull : 0x7FFFFFFFull)) { vm_soft_int(vm, r, 0, IP(r)); return true; }
                    r->eax = (u32)(neg ? -(s64)q : (s64)q);
                    r->edx = (u32)(sn < 0 ? -(s64)rem : (s64)rem);
                }
            }
            break;
        }
        }
        break;
    }
    case 0xFE: case 0xFF: {
        size = (op & 1) ? osz : 1;
        modrm(e);
        if (e->pm && op == 0xFF && e->reg >= 2) {
            if (e->reg != 4)
                return false;           /* calls, far jumps, pushes: not on trapped memory */
            r->eip = rm_read(e, osz);
            return true;
        }
        switch (e->reg) {
        case 0: case 1:
            rm_write(e, size, incdec(r, size, rm_read(e, size), e->reg == 1));
            break;
        case 2: {                               /* CALL near [mem] */
            u16 target = rm_read(e, 2);
            vpush16(vm, r, (u16)(ip + e->n));
            r->eip = target;
            return true;
        }
        case 3: {                               /* CALL far [mem] */
            u16 off = mrd(vm, e->lin, 2), seg = mrd(vm, e->lin + 2, 2);
            vpush16(vm, r, CS(r));
            vpush16(vm, r, (u16)(ip + e->n));
            r->cs = seg;
            r->eip = off;
            return true;
        }
        case 4:
            r->eip = rm_read(e, 2);
            return true;
        case 5: {
            u16 off = mrd(vm, e->lin, 2), seg = mrd(vm, e->lin + 2, 2);
            r->cs = seg;
            r->eip = off;
            return true;
        }
        case 6:
            if (e->o32) {
                u32 v = rm_read(e, 4);
                vpush16(vm, r, v >> 16);
                vpush16(vm, r, (u16)v);
            } else {
                vpush16(vm, r, rm_read(e, 2));
            }
            break;
        default:
            return false;
        }
        break;
    }
    case 0x69: case 0x6B: {
        modrm(e);
        s32 x = (s32)(osz == 2 ? (s16)rm_read(e, 2) : (s32)rm_read(e, 4));
        s32 y = op == 0x6B ? (s8)imm(e, 1) : (osz == 2 ? (s16)imm(e, 2) : (s32)imm(e, 4));
        s64 p = (s64)x * y;
        setreg(r, e->reg, osz, (u32)p);
        r->eflags &= ~(EFLAGS_CF | EFLAGS_OF);
        if (osz == 2 ? p != (s16)p : p != (s32)p)
            r->eflags |= EFLAGS_CF | EFLAGS_OF;
        break;
    }
    case 0x0F: {
        u8 op2 = e->b[e->n++];
        if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {
            modrm(e);
            int ssz = (op2 & 1) ? 2 : 1;
            u32 v = rm_read(e, ssz);
            if (op2 >= 0xBE)
                v = ssz == 1 ? (u32)(s32)(s8)v : (u32)(s32)(s16)v;
            setreg(r, e->reg, osz, v);
        } else if (op2 >= 0x90 && op2 <= 0x9F) {
            modrm(e);
            rm_write(e, 1, cond(r, op2 & 15) ? 1 : 0);
        } else if (op2 == 0xAF) {
            modrm(e);
            s64 p = (s64)(s32)(osz == 2 ? (s16)getreg(r, e->reg, 2) : (s32)getreg(r, e->reg, 4)) *
                    (osz == 2 ? (s16)rm_read(e, 2) : (s32)rm_read(e, 4));
            setreg(r, e->reg, osz, (u32)p);
        } else if (op2 == 0xA3 || op2 == 0xAB || op2 == 0xB3 || op2 == 0xBB || op2 == 0xBA) {
            modrm(e);
            u32 bit;
            int bop;
            if (op2 == 0xBA) {
                bit = imm(e, 1) & (osz * 8 - 1);
                bop = e->reg - 4;
            } else {
                bit = getreg(r, e->reg, osz);
                bop = op2 == 0xA3 ? 0 : op2 == 0xAB ? 1 : op2 == 0xB3 ? 2 : 3;
                if (e->mem) {
                    s32 sb = osz == 2 ? (s16)bit : (s32)bit;
                    e->lin += (sb >> 3) & ~(osz - 1);
                    bit &= osz * 8 - 1;
                }
                bit &= osz * 8 - 1;
            }
            u32 v = rm_read(e, osz);
            bool was = (v >> bit) & 1;
            if (was) r->eflags |= EFLAGS_CF; else r->eflags &= ~EFLAGS_CF;
            if (bop == 1) rm_write(e, osz, v | (1u << bit));
            else if (bop == 2) rm_write(e, osz, v & ~(1u << bit));
            else if (bop == 3) rm_write(e, osz, v ^ (1u << bit));
        } else {
            return false;
        }
        break;
    }
    default:
        if (!e->burst || e->pm)
            return false;
        return run_plain(e, op, osz, ip);
    }
    if (e->pm)
        r->eip += e->n;
    else
        r->eip = (u16)(ip + e->n);
    return true;
}
