/*
 * The virtual-8086 monitor.
 *
 * DOS code runs natively with IOPL 0, so the CPU hands us exactly the
 * instructions that touch machine state: INT n, IRET, PUSHF, POPF, CLI,
 * STI, HLT and port I/O (#GP), the ARPL service stubs in the virtual ROM
 * (#UD), and accesses to the trapped parts of the address space (#PF, see
 * emu.c). Everything else never leaves the guest.
 *
 * The guest's interrupt flag is virtual (vm->vif). Hardware interrupts from
 * the virtual devices are latched in the virtual PICs and delivered on the
 * way back to V86 mode by pushing a real-mode interrupt frame and jumping
 * through the guest's IVT; when the vector still points at our own default
 * handler the work is done here and the guest never sees a frame at all.
 */
#include "vm.h"
#include "registry/registry.h"

struct vm *vm_current(void) { return current ? current->vm : NULL; }

u32 vm_get_flags(struct vm *vm, struct regs *r)
{
    u32 f = (r->eflags & (ARITH_FLAGS | EFLAGS_TF | EFLAGS_DF)) | 2;
    if (vm->vif)
        f |= EFLAGS_IF;
    f |= vm->vflags & (EFLAGS_IOPL | EFLAGS_NT | EFLAGS_AC | EFLAGS_ID);
    return f;
}

void vm_set_flags(struct vm *vm, struct regs *r, u32 f, bool full32)
{
    u32 keep = r->eflags & ~(ARITH_FLAGS | EFLAGS_TF | EFLAGS_DF | EFLAGS_IOPL | EFLAGS_NT | EFLAGS_AC);
    r->eflags = keep | (f & (ARITH_FLAGS | EFLAGS_TF | EFLAGS_DF)) | EFLAGS_IF | EFLAGS_VM;
    vm->vif = (f & EFLAGS_IF) != 0;
    u32 vmask = EFLAGS_IOPL | EFLAGS_NT;
    if (full32)
        vmask |= EFLAGS_AC | EFLAGS_ID;
    vm->vflags = (vm->vflags & ~vmask) | (f & vmask);
}

bool vm_ivt_is_stub(struct vm *vm, u8 vec)
{
    u32 v = vm_rd32(vm, vec * 4);
    if (vec == 0x67)
        return v == (((u32)EMM_SEG << 16) | 0x12);
    return v == (((u32)ROM_SEG << 16) | (STUB_OFF + vec * 4));
}

void vm_soft_int(struct vm *vm, struct regs *r, u8 vec, u16 ret_ip)
{
    u32 f = vm_get_flags(vm, r);
    vpush16(vm, r, (u16)f);
    vpush16(vm, r, CS(r));
    vpush16(vm, r, ret_ip);
    u32 v = vm_rd32(vm, vec * 4);
    r->cs = v >> 16;
    r->eip = v & 0xFFFF;
    vm->vif = false;
    r->eflags &= ~EFLAGS_TF;
    vm->vflags &= ~EFLAGS_AC;
}

/* a service that ran from its ROM stub returns through the caller's
 * interrupt frame, carrying the arithmetic flags it produced */
void vm_hle_return(struct vm *vm, struct regs *r)
{
    u16 ip = vpop16(vm, r);
    u16 cs = vpop16(vm, r);
    u16 fl = vpop16(vm, r);
    u32 f = (fl & ~ARITH_FLAGS) | (r->eflags & ARITH_FLAGS);
    r->eip = ip;
    r->cs = cs;
    vm_set_flags(vm, r, f, false);
}

/* turn a direct-mode service into one running from its stub with a real
 * interrupt frame: used before waiting, so interrupts can be taken inside */
void vm_make_frame(struct vm *vm, struct regs *r)
{
    if (vm->hle_mode == MODE_STUB)
        return;
    u16 ret = IP(r) + vm->hle_len;
    u32 f = vm_get_flags(vm, r);
    vpush16(vm, r, (u16)f);
    vpush16(vm, r, CS(r));
    vpush16(vm, r, ret);
    if (vm->hle_vec == 0x67) {
        r->cs = EMM_SEG;
        r->eip = 0x12;
    } else {
        r->cs = ROM_SEG;
        r->eip = STUB_OFF + vm->hle_vec * 4;
    }
    vm->hle_mode = MODE_STUB;
}

void vm_far_call(struct vm *vm, struct regs *r, u16 seg, u16 off, int ret_id)
{
    vpush16(vm, r, ROM_SEG);
    vpush16(vm, r, STUB_OFF + ret_id * 4);
    r->cs = seg;
    r->eip = off;
}

/* ------------------------------------------------------------------ services */
static int service(struct vm *vm, struct regs *r, int id)
{
    if (id < 0x100) {
        u8 v = (u8)id;
        vm->hle_vec = v;
        if (v == 0x10)
            return vga_int10(vm, r);
        if (v < 0x20 || (v >= 0x70 && v < 0x78))
            return bios_int(vm, r, v);
        if (v >= 0x20 && v < 0x30)
            return dos_int(vm, r, v);
        if (v == 0x33)
            return mouse_int33(vm, r);
        if (v == 0x67)
            return ems_int67(vm, r);
        return HLE_RET;
    }
    switch (id) {
    case SV_EMS:
        vm->hle_vec = 0x67;
        return ems_int67(vm, r);
    case SV_XMS: {
        int res = xms_call(vm, r);
        if (res == HLE_RET) {
            r->eip = vpop16(vm, r);
            r->cs = vpop16(vm, r);
        }
        return HLE_NORET;
    }
    case SV_MOUSE_RET:
        return mouse_callback_ret(vm, r);
    case SV_INT8_CONT:
        return bios_int8_cont(vm, r);
    case SV_EXIT_VM:
        return dos_exit_vm(vm, r);
    case SV_CALL5:
        return dos_call5(vm, r);
    case SV_RESET:
        vm_terminate(vm, 0, "the program restarted the machine");
        return HLE_NORET;
    case SV_CASEMAP:
        dos_casemap(vm, r);
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    case SV_VESA_WIN: {
        /* far-call window function: BX=0 window A, DX = position */
        vm->hle_vec = 0x10;
        u32 eax = r->eax;
        SET_AX(r, 0x4F05);
        SETHI(r->ebx, 0);
        vga_int10(vm, r);
        r->eax = eax;
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    }
    case SV_CD_STRAT:
    case SV_CD_INTR:
        mscdex_driver(vm, r, id);
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    case SV_INT23_RET:
        /* the user's Ctrl-C handler returned with IRET: restart the call */
        return HLE_NORET;
    case SV_CALIB:
        return vm_cpu_calib(vm, r);
    case SV_INT24_RET:
        return dos_int24_ret(vm, r);
    default:
        if (id >= SV_DPMI_ENTER && id < SV_COUNT)
            return dpmi_service(vm, r, id);
        break;
    }
    return HLE_RET;
}

static void wait_in_service(struct vm *vm, struct regs *r)
{
    /* the service is blocked (keyboard, delay): take interrupts while it
     * waits, as a real BIOS does with STI + HLT inside its loop */
    vm->vif = true;
    if (pic_pending(vm) >= 0)
        return;
    vm_wait(vm, 20);
}

static void do_int(struct vm *vm, struct regs *r, u8 vec, u16 next_ip, u8 len)
{
    vm->ints++;
    vm->int_count[vec]++;
    if (vm_ivt_is_stub(vm, vec)) {
        vm->hle_mode = MODE_DIRECT;
        vm->hle_len = len;
        int res = service(vm, r, vec);
        if (res == HLE_RET) {
            if (vm->hle_mode == MODE_DIRECT)
                r->eip = next_ip;
            else
                vm_hle_return(vm, r);
        } else if (res == HLE_RETRY) {
            vm_make_frame(vm, r);
            wait_in_service(vm, r);
        }
        return;
    }
    vm_soft_int(vm, r, vec, next_ip);
}

static bool stub_trap(struct vm *vm, struct regs *r)
{
    u32 lin = LIN(CS(r), IP(r));
    int id = -1;
    if (lin >= STUB_LIN(0) && lin < STUB_LIN(STUB_MAX) && !((lin - STUB_LIN(0)) & 3))
        id = (lin - STUB_LIN(0)) / 4;
    else if (lin == LIN(EMM_SEG, 0x12))
        id = SV_EMS;
    else if (lin == LIN(EMM_SEG, CDDEV_STRAT))
        id = SV_CD_STRAT;
    else if (lin == LIN(EMM_SEG, CDDEV_INTR))
        id = SV_CD_INTR;
    if (id < 0 || vm_rd8(vm, lin) != 0x63)
        return false;
    vm->hle_mode = MODE_STUB;
    vm->hle_len = 0;
    int res = service(vm, r, id);
    if (res == HLE_RET) {
        if (id < 0x100 || id == SV_EMS)
            vm_hle_return(vm, r);
    } else if (res == HLE_RETRY) {
        wait_in_service(vm, r);
    }
    return true;
}

/* ------------------------------------------------------------------ interrupts */
void vm_wake(struct vm *vm)
{
    waitq_wake_all(&vm->wq);
}

void vm_raise_irq(struct vm *vm, int irq)
{
    struct vpic *p = &vm->pic[irq >> 3];
    u8 bit = 1 << (irq & 7);
    if (!(p->irr & bit)) {
        p->irr |= bit;
        if (vm->thread && vm->thread != current)
            vm_wake(vm);
    }
}

void vm_lower_irq(struct vm *vm, int irq)
{
    vm->pic[irq >> 3].irr &= ~(1 << (irq & 7));
}

static void update_devices(struct vm *vm)
{
    pit_update(vm);
    cmos_update(vm);
    kbd_update(vm);
    sb_update(vm);
}

void vm_update_devices(struct vm *vm) { update_devices(vm); }

/* with interrupts enabled, would the return path deliver something now? */
bool vm_irq_due(struct vm *vm)
{
    if (!vm->vif)
        return false;
    return pic_pending(vm) >= 0 || (vm->mouse.pending && vm->mouse.hmask && !vm->mouse.in_handler);
}

static bool deliver(struct vm *vm, struct regs *r)
{
    for (int guard = 0; guard < 16; guard++) {
        if (!vm->vif)
            return false;
        int irq = pic_pending(vm);
        if (irq < 0)
            return false;
        pic_ack(vm, irq);
        u8 vec = pic_vector(vm, irq);
        vm->irqs_delivered++;
        vm->irq_count[irq & 15]++;
        if (vm->dpmi && dpmi_rm_irq(vm, r, irq, vec))
            return true;                /* a DPMI client's protected-mode handler takes it */
        if (vm_ivt_is_stub(vm, vec) && bios_irq_can_fast(vm, irq)) {
            bios_irq_fast(vm, r, irq);
            continue;
        }
        vm_soft_int(vm, r, vec, IP(r));
        return true;
    }
    return false;
}

u64 pit_next_event(struct vm *vm);
u64 kbd_next_event(struct vm *vm);
u64 sb_next_event(struct vm *vm);

static void credit_update(struct vm *vm);

/* The program waits (HLT, a service, a retrace poll put to sleep): the
 * CPU-speed credit it earns meanwhile is not banked beyond a millisecond, as
 * before a wait it may have banked up to CREDIT_BANK_MS while the monitor
 * was busy with its traps (see vm_cpu_throttle); a debt is still paid. */
static s64 credit_wait_begin(struct vm *vm)
{
    if (vm->cpu_share >= 65536 || !cpu.tsc_hz)
        return 0;
    credit_update(vm);
    return vm->cpu_credit;
}

static void credit_wait_end(struct vm *vm, s64 before)
{
    if (vm->cpu_share >= 65536 || !cpu.tsc_hz)
        return;
    credit_update(vm);
    s64 ms1 = (s64)udiv64(cpu.tsc_hz, 1000, NULL);
    s64 keep = before > ms1 ? before : ms1;
    if (vm->cpu_credit > keep)
        vm->cpu_credit = keep;
}

/* A program that waited (a retrace poll put to sleep, HLT) is woken for
 * something it is timing: it gets the CPU ahead of the host's ordinary
 * threads until it next gives it up (a window drawing a frame would
 * otherwise hold it for its whole quantum, and the retrace pass unseen). */
#define VM_WAKE_PRIO 12

void vm_idle_sleep(struct vm *vm, u32 ms)
{
    s64 c = credit_wait_begin(vm);
    thread_sleep(ms);
    credit_wait_end(vm, c);
    thread_boost_current(VM_WAKE_PRIO);
}

static void vm_wait_raw(struct vm *vm, u32 max_ms);

void vm_wait(struct vm *vm, u32 max_ms)
{
    s64 c = credit_wait_begin(vm);
    vm_wait_raw(vm, max_ms);
    credit_wait_end(vm, c);
    thread_boost_current(VM_WAKE_PRIO);
}

static void vm_wait_raw(struct vm *vm, u32 max_ms)
{
    if (vm_should_stop(vm))
        return;
    u64 now = vm_now(vm);
    u64 next = pit_next_event(vm);
    u64 k = kbd_next_event(vm);
    if (k && k < next)
        next = k;
    u64 s = sb_next_event(vm);
    if (s && s < next)
        next = s;
    if (vm->cmos.ram[0x0B] & 0x40) {
        u64 c = now + us_to_pit(1000);
        if (c < next)
            next = c;
    }
    u32 ms = max_ms;
    if (next > now) {
        u32 d = pit_to_ms(next - now);
        if (d < ms)
            ms = d;
    } else {
        ms = 0;
    }
    if (vm->mouse.pending && vm->mouse.hmask)
        ms = 0;
    vm->halted = true;
    if (ms == 0)
        thread_yield();
    else
        waitq_wait(&vm->wq, ms);
    vm->halted = false;
}

/* ------------------------------------------------------------------ port I/O */
static u32 port_in(struct vm *vm, u16 port, int size)
{
    u32 v = 0;
    for (int i = 0; i < size; i++)
        v |= (u32)vm_in(vm, port + i) << (8 * i);
    return v;
}

static void port_out(struct vm *vm, u16 port, u32 v, int size)
{
    for (int i = 0; i < size; i++)
        vm_out(vm, port + i, (u8)(v >> (8 * i)));
}

static void string_io(struct vm *vm, struct regs *r, u8 op, int size, int rep, bool a32, int seg)
{
    u32 cnt = rep ? (a32 ? r->ecx : CX(r)) : 1;
    int step = (r->eflags & EFLAGS_DF) ? -size : size;
    u16 port = DX(r);
    u32 done = 0;
    while (done < cnt) {
        if (op == 0x6C || op == 0x6D) {        /* INS: ES:DI */
            u32 di = a32 ? r->edi : DI(r);
            u32 v = port_in(vm, port, size);
            u32 lin = LIN(ES(r), (u16)di);
            if (size == 1) vm_wr8(vm, lin, v);
            else if (size == 2) vm_wr16(vm, lin, v);
            else vm_wr32(vm, lin, v);
            if (a32) r->edi += step; else SET_DI(r, DI(r) + step);
        } else {                                /* OUTS: seg:SI */
            u32 si = a32 ? r->esi : SI(r);
            u16 sreg = seg == 0 ? ES(r) : seg == 1 ? CS(r) : seg == 2 ? SS(r) : seg == 4 ? (u16)r->v86_fs :
                       seg == 5 ? (u16)r->v86_gs : DS(r);
            u32 lin = LIN(sreg, (u16)si);
            u32 v = size == 1 ? vm_rd8(vm, lin) : size == 2 ? vm_rd16(vm, lin) : vm_rd32(vm, lin);
            port_out(vm, port, v, size);
            if (a32) r->esi += step; else SET_SI(r, SI(r) + step);
        }
        done++;
    }
    if (rep) {
        if (a32) r->ecx = 0; else SET_CX(r, 0);
    }
}

/* ------------------------------------------------------------------ #GP */
int emu_modrm_len(const u8 *p, bool a32);

/* after an instruction that only changed the virtual flags: interpret on
 * (emu_burst) unless an interrupt is now due, which the return path must
 * deliver first */
static void burst_after_flags(struct vm *vm, struct regs *r)
{
    if (vm->no_burst || (r->eflags & EFLAGS_TF))
        return;
    kmutex_lock(&vm->lock);
    if (vm->vif)
        update_devices(vm);
    if (!vm_irq_due(vm))
        emu_burst(vm, r);
    kmutex_unlock(&vm->lock);
}

static void gp_fault(struct vm *vm, struct regs *r)
{
    u8 b[16];
    u16 ip = IP(r);
    u32 cs = (u32)CS(r) << 4;
    for (int i = 0; i < 16; i++)
        b[i] = vm_rd8(vm, cs + (u16)(ip + i));
    int n = 0;
    bool o32 = false, a32 = false;
    int rep = 0, seg = 3;
    for (;;) {
        u8 c = b[n];
        if (c == 0x66) o32 = true;
        else if (c == 0x67) a32 = true;
        else if (c == 0xF2 || c == 0xF3) rep = c;
        else if (c == 0xF0) { }
        else if (c == 0x26) seg = 0;
        else if (c == 0x2E) seg = 1;
        else if (c == 0x36) seg = 2;
        else if (c == 0x3E) seg = 3;
        else if (c == 0x64) seg = 4;
        else if (c == 0x65) seg = 5;
        else break;
        if (++n >= 14) {
            vm_crash(vm, r, "too many instruction prefixes");
            return;
        }
    }
    u8 op = b[n++];
    vm->gp_ops[op]++;
    switch (op) {
    case 0xCD:
        do_int(vm, r, b[n], ip + n + 1, n + 1);
        return;
    case 0xCC:
        do_int(vm, r, 3, ip + n, n);
        return;
    case 0xCE:
        if (r->eflags & EFLAGS_OF)
            do_int(vm, r, 4, ip + n, n);
        else
            r->eip = (u16)(ip + n);
        return;
    case 0xCF: {                                        /* IRET */
        if (o32) {
            u32 lo = vpop16(vm, r), hi = vpop16(vm, r);
            u16 ncs = vpop16(vm, r);
            vpop16(vm, r);
            u32 f = vpop16(vm, r);
            f |= (u32)vpop16(vm, r) << 16;
            r->eip = (lo | (hi << 16)) & 0xFFFF;
            r->cs = ncs;
            vm_set_flags(vm, r, f, true);
        } else {
            u16 nip = vpop16(vm, r);
            u16 ncs = vpop16(vm, r);
            u16 f = vpop16(vm, r);
            r->eip = nip;
            r->cs = ncs;
            vm_set_flags(vm, r, f, false);
        }
        burst_after_flags(vm, r);
        return;
    }
    case 0x9C: {                                        /* PUSHF */
        u32 f = vm_get_flags(vm, r);
        if (o32) {
            vpush16(vm, r, (u16)((f & ~(EFLAGS_VM | EFLAGS_RF)) >> 16));
            vpush16(vm, r, (u16)f);
        } else {
            vpush16(vm, r, (u16)f);
        }
        r->eip = (u16)(ip + n);
        burst_after_flags(vm, r);
        return;
    }
    case 0x9D: {                                        /* POPF */
        if (o32) {
            u32 f = vpop16(vm, r);
            f |= (u32)vpop16(vm, r) << 16;
            vm_set_flags(vm, r, f, true);
        } else {
            vm_set_flags(vm, r, vpop16(vm, r), false);
        }
        r->eip = (u16)(ip + n);
        burst_after_flags(vm, r);
        return;
    }
    case 0xFA:
        vm->vif = false;
        r->eip = (u16)(ip + n);
        burst_after_flags(vm, r);
        return;
    case 0xFB:
        vm->vif = true;
        r->eip = (u16)(ip + n);
        burst_after_flags(vm, r);
        return;
    case 0xF4:                                          /* HLT */
        r->eip = (u16)(ip + n);
        if (!vm->vif) {
            vm_log(vm, "HLT with interrupts disabled at %04x:%04x: the program has stopped the machine", CS(r), ip);
            while (!vm_should_stop(vm) && !vm->vif)
                waitq_wait(&vm->wq, 1000);
            return;
        }
        update_devices(vm);
        if (pic_pending(vm) >= 0 || (vm->mouse.pending && vm->mouse.hmask && !vm->mouse.in_handler))
            return;
        u64 t0 = ticks;
        vm_wait(vm, 55);
        vm->halted_ms += ticks - t0;
        return;
    case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xEC: case 0xED: case 0xEE: case 0xEF: {
        bool imm = op < 0xEC;
        u16 port = imm ? b[n] : DX(r);
        int size = (op & 1) ? (o32 ? 4 : 2) : 1;
        kmutex_lock(&vm->lock);
        vm->io_lin = cs + ip;
        vm->io_len = n + (imm ? 1 : 0);
        vm->io_sleep = 0;
        if (!(op & 2)) {
            u32 v = port_in(vm, port, size);
            if (size == 1) SET_AL(r, v);
            else if (size == 2) SET_AX(r, v);
            else r->eax = v;
        } else {
            port_out(vm, port, size == 4 ? r->eax : size == 2 ? AX(r) : AL(r), size);
        }
        r->eip = (u16)(ip + n + (imm ? 1 : 0));
        emu_burst(vm, r);
        u32 zz = vm->io_sleep;
        vm->io_sleep = 0;
        kmutex_unlock(&vm->lock);
        if (zz) {
            u64 t0 = ticks;
            vm_idle_sleep(vm, zz > 10 ? 10 : zz);
            vm->pollslept_ms += ticks - t0;
        }
        return;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: {
        int size = (op & 1) ? (o32 ? 4 : 2) : 1;
        kmutex_lock(&vm->lock);
        string_io(vm, r, op, size, rep, a32, seg);
        kmutex_unlock(&vm->lock);
        r->eip = (u16)(ip + n);
        return;
    }
    case 0x0F: {
        u8 op2 = b[n++];
        if (op2 == 0x20 || op2 == 0x21) {               /* MOV r32, CRn / DRn */
            u8 m = b[n++];
            u32 v = 0;
            if (op2 == 0x20 && ((m >> 3) & 7) == 0)
                v = 0x00000010;                         /* real mode, x87 present */
            u32 *regp[8] = { &r->eax, &r->ecx, &r->edx, &r->ebx, &r->useresp, &r->ebp, &r->esi, &r->edi };
            *regp[m & 7] = v;
            r->eip = (u16)(ip + n);
            return;
        }
        if (op2 == 0x22 || op2 == 0x23) {               /* MOV CRn / DRn, r32 */
            u8 m = b[n++];
            u32 *regp[8] = { &r->eax, &r->ecx, &r->edx, &r->ebx, &r->useresp, &r->ebp, &r->esi, &r->edi };
            if (op2 == 0x22 && ((m >> 3) & 7) == 0 && (*regp[m & 7] & 1)) {
                vm_crash(vm, r, "the program tried to switch to protected mode itself (only DPMI is provided, no VCPI)");
                return;
            }
            r->eip = (u16)(ip + n);
            return;
        }
        if (op2 == 0x01) {                              /* LGDT/LIDT/LMSW ... */
            u8 m = b[n];
            if (((m >> 3) & 7) == 6) {
                u32 *regp[8] = { &r->eax, &r->ecx, &r->edx, &r->ebx, &r->useresp, &r->ebp, &r->esi, &r->edi };
                if ((m >> 6) == 3 && (*regp[m & 7] & 1)) {
                    vm_crash(vm, r, "the program tried to switch to protected mode with LMSW");
                    return;
                }
            }
            n += emu_modrm_len(b + n, a32);
            r->eip = (u16)(ip + n);
            return;
        }
        if (op2 == 0x06 || op2 == 0x08 || op2 == 0x09 || op2 == 0x30) {
            r->eip = (u16)(ip + n);
            return;
        }
        if (op2 == 0x32) {                              /* RDMSR */
            r->eax = r->edx = 0;
            r->eip = (u16)(ip + n);
            return;
        }
        break;
    }
    default:
        break;
    }
    vm->gp_unknown++;
    char why[96];
    snprintf(why, sizeof why, "general protection fault (opcode %02x %02x %02x, error code %x)", b[n - 1], b[n],
             b[n + 1], r->err);
    vm_crash(vm, r, why);
}

/* ------------------------------------------------------------------ exception entry */
static void reflect_exception(struct vm *vm, struct regs *r, u8 vec)
{
    if (vm_ivt_is_stub(vm, vec) || vm_rd32(vm, vec * 4) == (((u32)ROM_SEG << 16) | ROM_IRET)) {
        char why[64];
        snprintf(why, sizeof why, "%s", vec == 0 ? "divide overflow" : vec == 6 ? "invalid opcode" :
                                         vec == 1 ? "single step" : "processor exception");
        if (vec == 0) {
            /* DOS's own handler: message, then the program ends */
            const char *msg = "\r\nDivide overflow\r\n";
            dos_con_write(vm, (const u8 *)msg, strlen(msg));
            vm_log(vm, "divide overflow at %04x:%04x, program terminated", CS(r), IP(r));
            dos_terminate(vm, r, 0xFF, 0, 0);
            return;
        }
        if (vec == 1) {
            r->eflags &= ~EFLAGS_TF;
            return;
        }
        vm_crash(vm, r, why);
        return;
    }
    vm_soft_int(vm, r, vec, IP(r));
}

void v86_exception(struct regs *r)
{
    struct vm *vm = vm_current();
    if (!vm) {
        panic_regs(r, "V86 exception in a thread without a VM");
    }
    sti_mark();
    vm->traps++;
    if (!regs_v86(r)) {
        dpmi_exception(vm, r);          /* the DPMI client, in protected mode */
        return;
    }
    /* single-stepping (a tracer the program installed on INT 1): an
     * instruction the monitor carries out for it still ends in the trap */
    bool tf = (r->eflags & EFLAGS_TF) != 0;
    switch (r->vector) {
    case 13:
        gp_fault(vm, r);
        if (tf && (r->eflags & EFLAGS_TF) && regs_v86(r) && vm->state != VMS_EXITED)
            vm_soft_int(vm, r, 1, IP(r));
        break;
    case 6:
        if (!stub_trap(vm, r))
            reflect_exception(vm, r, 6);
        break;
    case 0:
        reflect_exception(vm, r, 0);
        break;
    case 1:
        /* the frame keeps TF, as the CPU's does: the handler's IRET goes on
         * stepping (decrypting tracers rely on it); vm_soft_int clears it
         * for the handler itself */
    case 3:
    case 4:
        /* INT3 (CC) or INTO taken as a trap rather than a #GP (some CPUs,
         * and emulators, do not treat them as IOPL-sensitive): IP is past
         * the instruction already, so it is an interrupt through the IVT */
    case 5:
        vm_soft_int(vm, r, r->vector, IP(r));
        break;
    case 16:
    case 19:
        /* unmasked x87/SIMD exception: clear it and carry on, like a PC
         * without IRQ13 wired up */
        __asm__ volatile("fnclex");
        vm_log(vm, "floating point exception at %04x:%04x cleared", CS(r), IP(r));
        break;
    case 14: {
        char why[80];
        snprintf(why, sizeof why, "page fault at linear %05x", read_cr2());
        vm_crash(vm, r, why);
        break;
    }
    default: {
        char why[80];
        snprintf(why, sizeof why, "exception %u", r->vector);
        vm_crash(vm, r, why);
        break;
    }
    }
}

bool v86_page_fault(struct regs *r, u32 addr)
{
    struct vm *vm = vm_current();
    if (!vm)
        return false;
    if (addr >= 0xA0000 && addr < 0xC0000 && vm->vga.map == MAP_PLANE) {
        kmutex_lock(&vm->lock);
        bool mapped = vga_plane_fault(vm, addr);
        kmutex_unlock(&vm->lock);
        if (mapped) {
            vm->traps++;
            return true;
        }
    }
    if (!regs_v86(r))
        return regs_from_user(r) && vm->dpmi && dpmi_page_fault(vm, r, addr);
    if (addr >= (VM_NPAGES << 12))
        return false;
    vm->traps++;
    vm->vga_faults++;
    bool tf = (r->eflags & EFLAGS_TF) != 0;
    kmutex_lock(&vm->lock);
    bool ok = emu_mem_insn(vm, r);
    if (ok && tf && (r->eflags & EFLAGS_TF))
        vm_soft_int(vm, r, 1, IP(r));
    kmutex_unlock(&vm->lock);
    return ok;
}

/* ------------------------------------------------------------------ CPU speed
 *
 * Guest code runs natively, so on a modern host a DOS program would run a
 * hundred times faster than on the machines it was written for, and code
 * that times itself with a loop (a delay loop, "how many LOOPs fit in a
 * tick") breaks. The program's own instructions are therefore held to a
 * period CPU's speed: the host's rate for LOOP is measured at boot, and a
 * DOS machine may use the share of the CPU that brings it down to the
 * target rate (default: 80 million LOOPs a second, a fast Pentium; a
 * 486DX2-66 manages about 10 million). LOOP is the measure because it is
 * what delay loops are made of. A host that emulates the CPU (QEMU without
 * hardware virtualisation) runs LOOP relatively much faster than ordinary
 * code, which is all loads and stores, and 16-bit code slower still: the
 * share is therefore also worked out from a mix of typical game code as
 * the first DOS machine runs it (vm_cpu_calib_start), and the program gets
 * whichever share is larger, so that this mix runs at least as fast as on
 * the period CPU that manages the LOOP rate (a Pentium does about 0.78 mix
 * iterations per LOOP). On real hardware the LOOP share is the larger one.
 * Only time spent in the program's own code counts, not the monitor's work
 * for its port I/O and video traps, and never time it spends halted or
 * waiting (nor the monitor's interpreting after a trap, see emu_burst). It
 * is a token bucket refilled at the share: once the program is more than a
 * millisecond in debt it sleeps until it is not (with interrupts still
 * taken on time), and credit earned while the monitor was busy with it is
 * banked (CREDIT_BANK_MS); a program timing the beam may run further
 * ahead and pays where it waits for the retrace (BEAM_DEBT_MS).
 *
 * HKLM\Software\Infinity95\DOS: CpuLoopRate (LOOPs per second, 0 = no
 * limit), Interpret (0 = never interpret instructions after a trap, see
 * emu_burst). HKLM\Software\Infinity95\DOS\Programs\<NAME>: the same for
 * one program (NAME = file name without extension). VMC_SPEED caps the
 * speed further as a percentage of the host.
 */
#define DOS_REG "HKLM\\Software\\Infinity95\\DOS"
#define DEFAULT_LOOP_RATE 80000000u
static u64 host_loops;                  /* LOOP instructions per second here */
static u64 host_mix;                    /* iterations of the game code mix per second here */
static u64 host_v86_mix;                /* ... and of the 16-bit one, run by a DOS machine (vm_cpu_calib) */

void vm_cpu_calibrate(void)
{
    if (!cpu.tsc || !cpu.tsc_hz)
        return;
    u64 best = 0;
    for (int k = 0; k < 3; k++) {
        u32 n = 2000000;
        u32 f = irq_save();
        u64 t0 = rdtsc();
        __asm__ volatile("1: loop 1b" : "+c"(n));
        u64 t1 = rdtsc();
        irq_restore(f);
        u64 r = t1 > t0 ? udiv64(2000000ull * cpu.tsc_hz, t1 - t0, NULL) : 0;
        if (r > best)
            best = r;
    }
    host_loops = best;
    /* for the log: a mix of typical game code (loads, stores, ALU, a
     * branch), which an emulating host may run relatively slower than LOOP
     * (a Pentium does about 13 million of these a second at 100 MHz) */
    static u32 buf[64];
    u64 bm = 0;
    for (int k = 0; k < 3; k++) {
        u32 n = 1000000;
        u32 f = irq_save();
        u64 t0 = rdtsc();
        __asm__ volatile("1: movl (%1), %%eax; addl %%ebx, %%eax; movl %%eax, 4(%1); movzbl 8(%1), %%edx;"
                         " addl %%edx, %%ebx; xorl %%eax, %%edx; movl %%edx, 12(%1); decl %0; jnz 1b"
                         : "+c"(n) : "r"(buf) : "eax", "ebx", "edx", "memory");
        u64 t1 = rdtsc();
        irq_restore(f);
        u64 r = t1 > t0 ? udiv64(1000000ull * cpu.tsc_hz, t1 - t0, NULL) : 0;
        if (r > bm)
            bm = r;
    }
    host_mix = bm;
    klog(LOG_DOS, "host CPU: %u million LOOPs per second, %u million mix iterations", (u32)udiv64(host_loops, 1000000, NULL), (u32)udiv64(bm, 1000000, NULL));
}

void vm_cpu_setup(struct vm *vm)
{
    u32 rate = reg_get_dword(DOS_REG, "CpuLoopRate", DEFAULT_LOOP_RATE);
    char key[160];
    snprintf(key, sizeof key, DOS_REG "\\Programs\\%s", vm->name);
    rate = reg_get_dword(key, "CpuLoopRate", rate);
    /* Interpret = 0: never interpret on after a trap (emu_burst) */
    vm->no_burst = reg_get_dword(key, "Interpret", reg_get_dword(DOS_REG, "Interpret", 1)) == 0;
    u64 share = 65536;
    u64 hmix = host_v86_mix ? host_v86_mix : host_mix;
    if (rate && host_loops > rate) {
        share = udiv64((u64)rate << 16, host_loops, NULL);
        u64 mix = udiv64((u64)rate * 78, 100, NULL);
        if (hmix > mix) {
            u64 ms = udiv64(mix << 16, hmix, NULL);
            if (ms > share)
                share = ms;
        } else if (hmix) {
            share = 65536;
        }
    }
    u64 cap = (u64)(vm->speed ? vm->speed : 100) * 65536 / 100;
    if (share > cap)
        share = cap;
    if (share < 256)
        share = 256;
    vm->cpu_share = (u32)share;
    vm->cpu_credit = 0;
    vm->credit_at = 0;
    vm->work_min = cpu.tsc_hz ? udiv64(cpu.tsc_hz, 40000, NULL) : 0;      /* 25 us */
    vm_log(vm, "CPU: %u LOOPs per second at most (%u%% of the host)", rate,
           (u32)udiv64(share * 100 + 32768, 65536, NULL));
}

/* How fast does this host run a DOS program's own code? A host that
 * emulates the CPU runs 16-bit code much slower than the kernel's 32-bit
 * mix (segment arithmetic, partial registers), and holding a game to a
 * share worked out from the 32-bit mix starves it. So the first DOS machine
 * runs a 16-bit version of the mix (bios.c, ROM_CALIB) before its program
 * starts, between two marks, and the share of every machine after it is
 * worked out from that rate too (it takes a few milliseconds, once). */
bool vm_cpu_calib_start(struct vm *vm, struct regs *frame)
{
    if (host_v86_mix || !cpu.tsc || !cpu.tsc_hz)
        return false;
    vm->calib_regs = *frame;
    vm->calibrating = true;
    frame->cs = ROM_SEG;
    frame->eip = ROM_CALIB;
    return true;
}

int vm_cpu_calib(struct vm *vm, struct regs *r)
{
    u64 now = rdtsc();
    if (!vm->calibrating) {
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    }
    if (!vm->calib_t0) {
        vm->calib_t0 = rdtsc();             /* the loop starts on return */
        vm->cpu_share = 65536;
        r->eip = vpop16(vm, r);
        r->cs = vpop16(vm, r);
        return HLE_NORET;
    }
    u64 dt = now - vm->calib_t0;
    if (dt)
        host_v86_mix = udiv64((u64)CALIB_LOOPS * cpu.tsc_hz, dt, NULL);
    vm->calibrating = false;
    struct regs *s = &vm->calib_regs;
    r->eax = s->eax; r->ebx = s->ebx; r->ecx = s->ecx; r->edx = s->edx;
    r->esi = s->esi; r->edi = s->edi; r->ebp = s->ebp;
    r->useresp = s->useresp; r->ss = s->ss;
    r->v86_ds = s->v86_ds; r->v86_es = s->v86_es; r->v86_fs = s->v86_fs; r->v86_gs = s->v86_gs;
    r->cs = s->cs; r->eip = s->eip;
    klog(LOG_DOS, "host CPU: %u million iterations a second of the 16-bit mix in a DOS machine",
         (u32)udiv64(host_v86_mix, 1000000, NULL));
    vm_cpu_setup(vm);
    return HLE_NORET;
}

/* the program's code stopped (a trap or an interrupt): charge the time it
 * ran. A short stretch between two traps is a loop polling the hardware
 * (the retrace bit, a DSP status, the timer): its cost here is the trap's
 * round trip, which a period machine does not have, and slowing it would
 * only make it miss what it is watching. Only stretches of real work (25 us
 * and more without touching the hardware) are charged. */
void v86_enter_kernel(void)
{
    struct vm *vm = vm_current();
    if (vm && vm->run_since) {
        u64 d = rdtsc() - vm->run_since;
        vm->run_since = 0;
        vm->native_tsc += d;
        vm->cpu_bound = d >= vm->work_min;
        if (vm->cpu_bound)
            vm->cpu_credit -= (s64)d;
    }
}

/* Credit earned while the program was running (its time in the monitor's
 * hands: traps, interpreted video and port accesses, which a period machine
 * would have spent a fraction of on the same work) may be banked up to this,
 * so the program's own computation after a stretch of emulated drawing is
 * not held back for time the emulation, not the program, used up. Time
 * spent waiting banks nothing (credit_wait_begin). */
#define CREDIT_BANK_MS 30
#define BEAM_SYNC_MS 100        /* a status read this recent: the program is timing the beam */
#define BEAM_DEBT_MS 16         /* ... and may be this far ahead of its share meanwhile */

static void credit_update(struct vm *vm)
{
    u64 now = rdtsc();
    if (!vm->credit_at)
        vm->credit_at = now;
    vm->cpu_credit += (s64)(((now - vm->credit_at) * vm->cpu_share) >> 16);
    vm->credit_at = now;
}

/* called on every return to the program: if it is in debt, it waits like a
 * halted CPU, so the interrupts due meanwhile are still taken on time (the
 * debt is paid by the main line, not by late timer and sound interrupts) */
void vm_cpu_throttle(struct vm *vm)
{
    if (vm->cpu_share >= 65536 || !cpu.tsc_hz)
        return;
    s64 ms1 = (s64)udiv64(cpu.tsc_hz, 1000, NULL);
    credit_update(vm);
    if (vm->cpu_credit > CREDIT_BANK_MS * ms1)
        vm->cpu_credit = CREDIT_BANK_MS * ms1;
    if (vm->cpu_credit < -20 * ms1)
        vm->cpu_credit = -20 * ms1;     /* what is older than that is forgiven */
    /* never inside an interrupt handler or with interrupts off: those run
     * at full speed (a sound handler restarting the DSP must not wait) and
     * the main line pays; and only right after a stretch of its own work:
     * a program busy with the hardware (polling the retrace, loading a
     * palette) is timing something, and the debt waits for its next loop
     * of plain computation, which is what the limit is about */
    if (!vm->vif || vm->pic[0].isr || vm->pic[1].isr || !vm->cpu_bound)
        return;
    /* A program that reads the display status is timing its work to the
     * beam (a palette split, a sprite drawn behind it): holding it a few
     * milliseconds at an arbitrary point in the frame would move whatever it
     * does after that point down the screen by as many lines, differently
     * every frame (Lemmings' level preview: the palette for the text below
     * the map is set by a delay loop after the retrace). It may run up to
     * BEAM_DEBT_MS ahead, and pays where it waits for the retrace anyway
     * (the poll sleeps then, and the credit comes back meanwhile). */
    if (ticks - vm->beam_tick < BEAM_SYNC_MS && vm->cpu_credit >= -BEAM_DEBT_MS * ms1)
        return;
    while (vm->cpu_credit < -ms1 && !vm_should_stop(vm) && !vm->paused) {
        kmutex_lock(&vm->lock);
        update_devices(vm);
        bool irq = vm->vif && pic_pending(vm) >= 0;
        kmutex_unlock(&vm->lock);
        if (irq)
            break;                      /* take it now; the debt waits */
        u64 need = udiv64((u64)(-vm->cpu_credit) << 16, vm->cpu_share, NULL);
        u32 ms = (u32)udiv64(need + (u64)ms1 - 1, (u64)ms1, NULL);
        u64 t0 = ticks;
        vm_wait_raw(vm, ms < 1 ? 1 : ms > 20 ? 20 : ms);
        vm->throttled_ms += ticks - t0;
        credit_update(vm);
    }
}

/* DOSTRACE.ON: a sampling profile of the whole machine while a traced DOS
 * machine runs, taken on the system timer interrupt: kernel functions by
 * name, and the program's own code, user mode and idle as totals */
#define PROF_N 96
static volatile bool prof_on;
static u32 prof_fn[PROF_N], prof_cnt[PROF_N], prof_v86, prof_user, prof_idle, prof_total, prof_other;
static u32 prof_vip[PROF_N], prof_vcnt[PROF_N];       /* the program's own code: linear CS:IP */

void prof_tick(struct regs *r)
{
    if (!prof_on)
        return;
    prof_total++;
    if (current == idle_thread) {
        prof_idle++;
        return;
    }
    if (regs_v86(r)) {
        prof_v86++;
        u32 at = ((r->cs & 0xFFFF) << 4) + (r->eip & 0xFFFF);
        u32 h = (at * 2654435761u) >> 25;
        for (int i = 0; i < PROF_N; i++) {
            u32 k = (h + i) % PROF_N;
            if (prof_vip[k] == at || !prof_vcnt[k]) {
                prof_vip[k] = at;
                prof_vcnt[k]++;
                break;
            }
        }
        return;
    }
    if (r->cs & 3) {
        prof_user++;
        return;
    }
    u32 off = 0;
    if (!ksym_lookup(r->eip, &off)) {
        prof_other++;
        return;
    }
    u32 fn = r->eip - off;
    u32 h = (fn >> 4) % PROF_N;
    for (int i = 0; i < PROF_N; i++) {
        u32 k = (h + i) % PROF_N;
        if (prof_fn[k] == fn || !prof_fn[k]) {
            prof_fn[k] = fn;
            prof_cnt[k]++;
            return;
        }
    }
    prof_other++;
}

static void prof_dump(struct vm *vm, int top)
{
    if (!prof_total)
        return;
    vm_log(vm, "profile: %u samples: idle %u, DOS program %u, user mode %u, unresolved %u", prof_total, prof_idle,
           prof_v86, prof_user, prof_other);
    for (int j = 0; j < top; j++) {
        int b = -1;
        for (int k = 0; k < PROF_N; k++)
            if (prof_cnt[k] && (b < 0 || prof_cnt[k] > prof_cnt[b]))
                b = k;
        if (b < 0)
            break;
        vm_log(vm, "profile: %5u %s", prof_cnt[b], ksym_lookup(prof_fn[b], NULL));
        prof_cnt[b] = 0;
    }
    for (int j = 0; j < 8; j++) {
        int b = -1;
        for (int k = 0; k < PROF_N; k++)
            if (prof_vcnt[k] && (b < 0 || prof_vcnt[k] > prof_vcnt[b]))
                b = k;
        if (b < 0)
            break;
        u8 c[12];
        for (int i = 0; i < 12; i++)
            c[i] = vm_rd8(vm, prof_vip[b] - 4 + i);
        vm_log(vm, "profile: %5u at %05x: %02x %02x %02x %02x | %02x %02x %02x %02x %02x %02x %02x %02x", prof_vcnt[b],
               prof_vip[b], c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11]);
        prof_vcnt[b] = 0;
    }
    memset(prof_vip, 0, sizeof prof_vip);
    memset(prof_vcnt, 0, sizeof prof_vcnt);
    memset(prof_fn, 0, sizeof prof_fn);
    memset(prof_cnt, 0, sizeof prof_cnt);
    prof_v86 = prof_user = prof_idle = prof_total = prof_other = 0;
}

/* DOSTRACE.ON: every 5 s, what the machine did in that time (rates per
 * second): retrace pulses its polls saw, page flips (start address changes
 * the CRTC latched), traps, video page faults, instructions interpreted
 * after them, port writes, and the milliseconds held to the CPU speed and
 * asleep in retrace polls */
static void vm_trace_rates(struct vm *vm)
{
    if (!vm->rate_tick) {
        vm->rate_tick = ticks;
        return;
    }
    u64 dt = ticks - vm->rate_tick;
    if (dt < 5000)
        return;
    u64 khz = cpu.tsc_hz ? udiv64(cpu.tsc_hz, 1000, NULL) : 1;
    u64 now[14] = { vm->retraces, vm->flips, vm->traps, vm->vga_faults, vm->batched, vm->outs,
                    vm->throttled_ms, vm->pollslept_ms, vm->irqs_delivered, vm->halted_ms,
                    udiv64(vm->native_tsc, khz, NULL), udiv64(vm->burst_tsc, khz, NULL), current->cpu_ms,
                    idle_thread ? idle_thread->cpu_ms : 0 };
    u32 d[14];
    for (int i = 0; i < 14; i++) {
        d[i] = (u32)udiv64((now[i] - vm->rate_prev[i]) * 1000, dt, NULL);
        vm->rate_prev[i] = now[i];
    }
    vm->rate_tick = ticks;
    vm_log(vm, "rates/s: %u retraces, %u flips, %u traps, %u video faults, %u interpreted, %u port writes, %u irqs; "
           "ms/s held %u, poll-asleep %u, halted %u; cpu ms/s: machine %u (its code %u, interpreting %u), idle %u",
           d[0], d[1], d[2], d[3], d[4], d[5], d[8], d[6], d[7], d[9], d[12], d[10], d[11], d[13]);
    /* and who else had the CPU */
    char buf[160];
    int n = 0;
    struct list *it;
    u32 f = irq_save();
    list_for_each(it, &all_threads) {
        struct thread *t = container_of(it, struct thread, all_link);
        if (t == current || t == idle_thread)
            continue;
        int k, free_k = -1;
        for (k = 0; k < 16 && vm->rate_tid[k] != t->tid; k++)
            if (!vm->rate_tid[k] && free_k < 0)
                free_k = k;
        u64 prev = 0;
        if (k == 16) {
            if (free_k < 0)
                continue;
            k = free_k;
            vm->rate_tid[k] = t->tid;
            prev = vm->rate_tcpu[k] = t->cpu_ms;
        } else {
            prev = vm->rate_tcpu[k];
            vm->rate_tcpu[k] = t->cpu_ms;
        }
        u32 ms = (u32)udiv64((t->cpu_ms - prev) * 1000, dt, NULL);
        if (ms >= 15 && n < (int)sizeof buf - 40)
            n += snprintf(buf + n, sizeof buf - n, " %s %u", t->name, ms);
    }
    irq_restore(f);
    if (n)
        vm_log(vm, "rates/s: other threads, cpu ms/s:%s", buf);
    prof_dump(vm, 14);
}

/* ------------------------------------------------------------------ return path */
void v86_before_return(struct regs *r)
{
    struct vm *vm = vm_current();
    if (!vm)
        return;
    if (!regs_v86(r)) {
        dpmi_before_return(vm, r);      /* returns with interrupts disabled */
        return;
    }
    if (vm->dead)
        return;
    if (vm->trace_calls && ticks != vm->samp_tick) {
        vm->samp_tick = ticks;
        prof_on = true;
        vm_trace_rates(vm);
        u32 at = LIN(CS(r), IP(r));
        int k;
        for (k = 0; k < 128 && vm->samp_n[k] && vm->samp_ip[k] != at; k++)
            ;
        if (k < 128) {
            vm->samp_ip[k] = at;
            vm->samp_n[k]++;
            if (vm->pic[0].isr || vm->pic[1].isr || vm->mouse.in_handler)
                vm->samp_isr[k]++;
        }
    }
    sti_mark();
    if (vm->paused) {
        while (vm->paused && !vm_should_stop(vm))
            waitq_wait(&vm->wq, 100);
    }
    vm_cpu_throttle(vm);
    /* A program reading the display status times its work to the beam, and
     * sleeps in its retrace waits: it runs a step above ordinary programs
     * (DOSWIN drawing its frames, the device thread's drawing), which would
     * otherwise hold the CPU through a retrace pulse or a counted scanline. */
    int want = ticks - vm->beam_tick < BEAM_SYNC_MS ? VM_BEAM_PRIO : VM_PRIO;
    if (current->base_prio != want)
        thread_set_prio(current, want);
    /* devices are shared with the device thread and the host's system
     * calls; the sound streams in particular have a single writer each */
    kmutex_lock(&vm->lock);
    update_devices(vm);
    if (!deliver(vm, r) && vm->vif && vm->mouse.pending && vm->mouse.hmask && !vm->mouse.in_handler)
        mouse_try_callback(vm, r);
    kmutex_unlock(&vm->lock);
    cli_mark();
    vm->run_since = rdtsc();            /* the program's own code from here */
}

void v86_timer_tick(void) { }

void v86_thread_exit(struct thread *t)
{
    struct vm *vm = t->vm;
    if (!vm)
        return;
    if (vm->state != VMS_EXITED) {
        if (t->proc && t->proc->killed)
            vm->exit_code = t->proc->exit_code;
        vm->state = VMS_EXITED;
    }
    if (vm->sh) {
        vm->sh->exit_code = vm->exit_code;
        vm->sh->state = VM_STATE_EXITED;
    }
    vm_log(vm, "program ended, exit code %u (%u traps, %u interrupts, %u irqs)", vm->exit_code, vm->traps,
           vm->ints, vm->irqs_delivered);
    if (vm->trace_calls) {      /* DOSTRACE.ON: who had the CPU */
        struct list *it;
        list_for_each(it, &all_threads) {
            struct thread *t = container_of(it, struct thread, all_link);
            if (t->cpu_ms > 300)
                vm_log(vm, "thread %u %s (%s): cpu %u ms", t->tid, t->name, t->proc ? t->proc->name : "kernel", (u32)t->cpu_ms);
        }
    }
    if (vm->trace_calls) {
        prof_dump(vm, 20);
        prof_on = false;
    }
    vm_log(vm, "time: %u ms halted, %u ms held to the CPU speed, %u ms asleep in retrace polls; %u retraces and "
           "%u timer ticks caught up after the machine stalled; %u port writes, "
           "%u video page faults (and %u instructions emulated after them)", (u32)vm->halted_ms,
           (u32)vm->throttled_ms, (u32)vm->pollslept_ms, vm->vga.vr_caught_up, vm->pit.irq0_caught_up, vm->outs,
           vm->vga_faults, vm->batched);
    /* where the software interrupts went, when there were many */
    if (vm->ints > 20000 || (vm->trace_calls && vm->ints)) {
        char buf[200];
        int n = 0;
        for (int k = 0; k < 6; k++) {
            int best = -1;
            for (int v = 0; v < 256; v++)
                if (vm->int_count[v] && (best < 0 || vm->int_count[v] > vm->int_count[best]))
                    best = v;
            if (best < 0)
                break;
            n += snprintf(buf + n, sizeof buf - n, " %02xh:%u", best, vm->int_count[best]);
            vm->int_count[best] = 0;
        }
        vm_log(vm, "busiest INT vectors:%s", buf);
    }
    /* the busiest ports, when there was much I/O or when tracing */
    for (int dir = 0; dir < 2; dir++) {
        u32 *cnt = dir ? vm->out_count : vm->in_count;
        u32 tot = 0;
        for (int v = 0; v < 0x400; v++)
            tot += cnt[v];
        if (tot <= 100000 && !(vm->trace_calls && tot))
            continue;
        char buf[200];
        int n = 0;
        for (int k = 0; k < 8; k++) {
            int best = -1;
            for (int v = 0; v < 0x400; v++)
                if (cnt[v] && (best < 0 || cnt[v] > cnt[best]))
                    best = v;
            if (best < 0)
                break;
            n += snprintf(buf + n, sizeof buf - n, " %03xh:%u", best, cnt[best]);
            cnt[best] = 0;
        }
        vm_log(vm, "busiest ports %s:%s", dir ? "written" : "read", buf);
    }
    if (vm->trace_calls) {
        /* which instructions trapped, and where interpreting stopped */
        for (int t = 0; t < 2; t++) {
            u32 *cnt = t ? vm->burst_stop : vm->gp_ops;
            char buf[200];
            int n = 0;
            for (int k = 0; k < 10; k++) {
                int best = -1;
                for (int v = 0; v < 256; v++)
                    if (cnt[v] && (best < 0 || cnt[v] > cnt[best]))
                        best = v;
                if (best < 0)
                    break;
                n += snprintf(buf + n, sizeof buf - n, " %02x:%u", best, cnt[best]);
                cnt[best] = 0;
            }
            vm_log(vm, "%s:%s", t ? "interpreting stopped at" : "traps by opcode", buf);
        }
    }
    if (vm->trace_calls) {
        char buf[200];
        int n = 0;
        for (int i = 0; i < 16; i++)
            if (vm->irq_count[i])
                n += snprintf(buf + n, sizeof buf - n, " %d:%u", i, vm->irq_count[i]);
        vm_log(vm, "interrupts per IRQ line:%s", buf);
        for (int j = 0; j < 10; j++) {
            int b = -1;
            for (int k = 0; k < 128; k++)
                if (vm->samp_n[k] && (b < 0 || vm->samp_n[k] > vm->samp_n[b]))
                    b = k;
            if (b < 0)
                break;
            u8 c[12];
            for (int i = 0; i < 12; i++)
                c[i] = vm_rd8(vm, vm->samp_ip[b] - 4 + i);
            vm_log(vm, "returned to %05x %u times (%u in an interrupt handler): %02x %02x %02x %02x | %02x %02x %02x %02x"
                   " %02x %02x %02x %02x", vm->samp_ip[b], vm->samp_n[b], vm->samp_isr[b], c[0], c[1], c[2], c[3], c[4],
                   c[5], c[6], c[7], c[8], c[9], c[10], c[11]);
            vm->samp_n[b] = 0;
        }
    }
    if (vm->test && !vm->dead && t == current) {
        /* test runs: record what was on the screen at the end */
        kmutex_lock(&vm->lock);
        vm_log_screen(vm, "final screen");
        kmutex_unlock(&vm->lock);
    }
    if (vm->obj) {
        vm->obj->signaled = 1;
        kobj_signal(vm->obj);
    }
    vm->stop_dev = true;
    waitq_wake_all(&vm->frame_wq);
}

void vm_terminate(struct vm *vm, u32 code, const char *why)
{
    if (vm->state != VMS_EXITED) {
        vm->exit_code = code;
        vm->state = VMS_EXITED;
        if (why)
            vm_log(vm, "terminating: %s (exit code %u)", why, code);
        if (vm->test)
            vm_log_screen(vm, "final screen");   /* what the program left, for test logs */
    }
    if (vm->proc) {
        /* never die holding the VM lock (port handlers terminate under it) */
        if (current && current->proc == vm->proc)
            while (vm->lock.owner == current)
                kmutex_unlock(&vm->lock);
        proc_terminate(vm->proc, code);
    }
}

void vm_crash(struct vm *vm, struct regs *r, const char *why)
{
    klog(LOG_FAULT, "==================================================================");
    klog(LOG_FAULT, "DOS program %s (vm %u) crashed: %s", vm->name, vm->id, why);
    klog(LOG_DOS, "vm %u %s crashed: %s", vm->id, vm->name, why);
    for (int chan = LOG_FAULT; chan <= LOG_DOS; chan++) {
        if (chan != LOG_FAULT && chan != LOG_DOS)
            continue;
        crash_dump_regs(chan, r);
        u32 cs = LIN(CS(r), 0), ss = LIN(SS(r), 0);
        u8 c[16];
        for (int i = 0; i < 16; i++)
            c[i] = vm_rd8(vm, cs + (u16)(IP(r) + i));
        klog(chan, "  V86 code at %04x:%04x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
             CS(r), IP(r), c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13],
             c[14], c[15]);
        for (int row = 0; row < 4; row++) {
            u16 w[8];
            for (int i = 0; i < 8; i++)
                w[i] = vm_rd16(vm, ss + (u16)(SP(r) + row * 16 + i * 2));
            klog(chan, "  stack %04x:%04x: %04x %04x %04x %04x %04x %04x %04x %04x", SS(r), (u16)(SP(r) + row * 16),
                 w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
        }
        klog(chan, "  PSP %04x, DS=%04x ES=%04x, virtual IF=%u, traps %u, program %s", vm->dos.psp, DS(r), ES(r),
             vm->vif, vm->traps, vm->dos.prog_path);
    }
    klog(LOG_FAULT, "==================================================================");
    vm_terminate(vm, 255, why);
}
