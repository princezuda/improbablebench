/*
 * DOS: the INT 21h dispatcher and console I/O, the other DOS interrupts
 * (20h, 22h-29h, 2Eh, 2Fh with the XMS entry), and DOS's in-memory data:
 * the list of lists, device driver chain, current directory structures,
 * drive parameter blocks, swappable data area with the InDOS flag, country
 * information and the EMM driver header.
 *
 * The version reported is MS-DOS 6.22 (INT 21h/30h 06.16h, true version
 * 06.16h through 3306h). Windows is reported as not running (INT 2Fh/1600h).
 * A DPMI 0.9 host is offered through INT 2Fh/1687h (dpmi.c): protected-mode
 * programs and DOS extenders, 16-bit and 32-bit, run as ring-3 clients in
 * the machine's own process with LDT selectors; no VCPI or raw XMS-to-
 * protected-mode switching is provided.
 */
#include "vm.h"

#define SYSVARS 0x0100
#define SDA_OFF 0x0000
#define DPB_OFF 0x0200
#define COUNTRY_OFF 0x0290
#define UCASE_OFF 0x02C0
#define FNUC_OFF 0x0350
#define FNTERM_OFF 0x03E0
#define DBCS_OFF 0x03F8
#define CDS_OFF 0x0400
#define CON_DEV 0x0010
#define CLOCK_DEV 0x0030

static void d8(struct vm *vm, u16 off, u8 v) { vm_wr8(vm, LIN(DOS_SEG, off), v); }
static void d16(struct vm *vm, u16 off, u16 v) { vm_wr16(vm, LIN(DOS_SEG, off), v); }
static void d32(struct vm *vm, u16 off, u32 v) { vm_wr32(vm, LIN(DOS_SEG, off), v); }
static void dstr(struct vm *vm, u16 off, const char *s, u32 n) { vm_write(vm, LIN(DOS_SEG, off), s, n); }

static void device(struct vm *vm, u16 seg, u16 off, u32 next, u16 attr, const char *name)
{
    u32 l = LIN(seg, off);
    vm_wr32(vm, l, next);
    vm_wr16(vm, l + 4, attr);
    vm_wr16(vm, l + 6, 0);
    vm_wr16(vm, l + 8, 0);
    char n[8];
    memset(n, ' ', 8);
    memcpy(n, name, MIN(strlen(name), 8u));
    vm_write(vm, l + 10, n, 8);
}

void dos_init(struct vm *vm)
{
    /* SDA: critical error flag, InDOS */
    for (u16 i = 0; i < 0x1000; i++)
        d8(vm, i, 0);
    /* devices: NUL -> CON -> CLOCK$ -> EMMXXXX0 -> end */
    device(vm, EMM_SEG, 0, mscdex_init(vm), 0xC000, "EMMXXXX0");
    u8 emm_stub[4] = { 0x63, 0xFF, 0xCF, 0x90 };
    vm_write(vm, LIN(EMM_SEG, 0x12), emm_stub, 4);
    device(vm, DOS_SEG, CLOCK_DEV, (u32)EMM_SEG << 16, 0x8008, "CLOCK$");
    device(vm, DOS_SEG, CON_DEV, ((u32)DOS_SEG << 16) | CLOCK_DEV, 0x8013, "CON");
    /* list of lists */
    d32(vm, SYSVARS + 0x00, ((u32)DOS_SEG << 16) | DPB_OFF);
    d32(vm, SYSVARS + 0x04, ((u32)DOS_SEG << 16) | 0x0280);
    d32(vm, SYSVARS + 0x08, ((u32)DOS_SEG << 16) | CLOCK_DEV);
    d32(vm, SYSVARS + 0x0C, ((u32)DOS_SEG << 16) | CON_DEV);
    d16(vm, SYSVARS + 0x10, 512);
    d32(vm, SYSVARS + 0x12, 0xFFFFFFFF);
    d32(vm, SYSVARS + 0x16, ((u32)DOS_SEG << 16) | CDS_OFF);
    d32(vm, SYSVARS + 0x1A, 0xFFFFFFFF);
    d8(vm, SYSVARS + 0x20, 2);
    d8(vm, SYSVARS + 0x21, 26);
    device(vm, DOS_SEG, SYSVARS + 0x22, ((u32)DOS_SEG << 16) | CON_DEV, 0x8004, "NUL");
    /* SFT header */
    d32(vm, 0x0280, 0xFFFFFFFF);
    d16(vm, 0x0284, 0);
    /* drive parameter blocks for C: and D: */
    for (int i = 0; i < 2; i++) {
        u16 o = DPB_OFF + i * 0x30;
        d8(vm, o + 0, 2 + i);
        d8(vm, o + 1, i);
        d16(vm, o + 2, 512);
        d8(vm, o + 4, 7);
        d8(vm, o + 5, 3);
        d16(vm, o + 6, 1);
        d8(vm, o + 8, 2);
        d16(vm, o + 9, 512);
        d16(vm, o + 0x0B, 100);
        d16(vm, o + 0x0D, 0xFFF0);
        d16(vm, o + 0x0F, 64);
        d16(vm, o + 0x11, 36);
        d32(vm, o + 0x13, ((u32)DOS_SEG << 16) | CON_DEV);
        d8(vm, o + 0x16, 0xF8);
        d8(vm, o + 0x17, 0);
        d32(vm, o + 0x18, i == 0 ? (((u32)DOS_SEG << 16) | (DPB_OFF + 0x30)) : 0xFFFFFFFF);
    }
    /* country info (US) */
    u8 ci[34];
    memset(ci, 0, sizeof ci);
    ci[2] = '$';
    ci[7] = ',';
    ci[9] = '.';
    ci[11] = '-';
    ci[13] = ':';
    ci[15] = 0;
    ci[16] = 2;
    ci[17] = 0;
    *(u32 *)(ci + 18) = ((u32)ROM_SEG << 16) | (STUB_OFF + SV_CASEMAP * 4);
    ci[22] = ',';
    dstr(vm, COUNTRY_OFF, (const char *)ci, 34);
    /* upper case table for 80h-FFh (CP437), filename upper case, terminators */
    static const u8 up437[128] = {
        0x80, 0x9A, 0x45, 0x41, 0x8E, 0x41, 0x8F, 0x80, 0x45, 0x45, 0x45, 0x49, 0x49, 0x49, 0x8E, 0x8F,
        0x90, 0x92, 0x92, 0x4F, 0x99, 0x4F, 0x55, 0x55, 0x59, 0x99, 0x9A, 0x9B, 0x9C, 0x9D, 0x9E, 0x9F,
        0x41, 0x49, 0x4F, 0x55, 0xA5, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
    };
    d16(vm, UCASE_OFF, 128);
    d16(vm, FNUC_OFF, 128);
    for (int i = 0; i < 128; i++) {
        u8 v = i < 48 ? up437[i] : (u8)(0x80 + i);
        d8(vm, UCASE_OFF + 2 + i, v);
        d8(vm, FNUC_OFF + 2 + i, v);
    }
    static const char terms[] = ".\"/\\[]:|<>+=;,";
    d16(vm, FNTERM_OFF, 8 + sizeof terms);
    d8(vm, FNTERM_OFF + 2, 1);
    d8(vm, FNTERM_OFF + 3, 0x00);
    d8(vm, FNTERM_OFF + 4, 0xFF);
    d8(vm, FNTERM_OFF + 5, 0);
    d8(vm, FNTERM_OFF + 6, 0x00);
    d8(vm, FNTERM_OFF + 7, 0x20);
    d8(vm, FNTERM_OFF + 8, 2);
    d8(vm, FNTERM_OFF + 9, sizeof terms - 1);
    dstr(vm, FNTERM_OFF + 10, terms, sizeof terms - 1);
    d16(vm, DBCS_OFF, 0);
    /* current directory structures */
    for (int d = 0; d < 26; d++) {
        u16 o = CDS_OFF + d * 0x58;
        char p[4] = { (char)('A' + d), ':', '\\', 0 };
        dstr(vm, o, p, 4);
        bool present = vfs_drives() & (1u << d);
        d16(vm, o + 0x43, present ? 0x4000 : 0);
        d32(vm, o + 0x45, present && d >= 2 && d < 4 ? (((u32)DOS_SEG << 16) | (DPB_OFF + (d - 2) * 0x30)) : 0);
        d16(vm, o + 0x49, 0xFFFF);
        d16(vm, o + 0x4F, 2);
    }
    /* DOS vectors */
    static const u8 dv[] = { 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2E, 0x2F, 0x33 };
    for (u32 i = 0; i < sizeof dv; i++)
        vm_wr32(vm, dv[i] * 4, ((u32)ROM_SEG << 16) | (STUB_OFF + dv[i] * 4));
    vm_wr32(vm, 0x67 * 4, ((u32)EMM_SEG << 16) | 0x12);
    /* INT 30h/31h hold the CP/M far jump in real DOS; point them somewhere harmless */
    dosp_init(vm);
    dosf_init(vm);
    vm->dos.strategy = 0;
    vm->dos.brk = false;
}

/* ------------------------------------------------------------------ console */
static u32 stdout_lines;

static void con_log_char(struct vm *vm, u8 c)
{
    /* program console output also goes to DOS.LOG, line by line */
    if (c == '\n' || vm->dbg_len >= sizeof vm->dbg_line - 1) {
        vm->dbg_line[vm->dbg_len] = 0;
        if (vm->dbg_len && stdout_lines < 4000) {
            stdout_lines++;
            klog(LOG_DOS, "vm %u %s| %s", vm->id, vm->name, vm->dbg_line);
        }
        vm->dbg_len = 0;
        return;
    }
    if (c == '\r')
        return;
    vm->dbg_line[vm->dbg_len++] = (c >= 32 && c < 127) ? c : '.';
}

static void con_out(struct vm *vm, u8 c)
{
    if (c == '\t') {
        u8 page = vm_rd8(vm, 0x462);
        u16 col = vm_rd8(vm, 0x450 + page * 2);
        do {
            vga_tty_out(vm, ' ', 7, false);
            con_log_char(vm, ' ');
        } while (++col & 7);
        return;
    }
    vga_tty_out(vm, c, 7, false);
    con_log_char(vm, c);
}

int dos_con_write(struct vm *vm, const u8 *buf, u32 n)
{
    for (u32 i = 0; i < n; i++)
        con_out(vm, buf[i]);
    return n;
}

static bool key_avail(struct vm *vm)
{
    return vm->dos.ext_pending || bios_key_peek(vm, false) != 0 || vm_rd16(vm, 0x41A) != vm_rd16(vm, 0x41C);
}

/* one character from the keyboard, extended keys as 0 then the scan code */
static bool get_char(struct vm *vm, u8 *c)
{
    if (vm->dos.ext_pending) {
        vm->dos.ext_pending = false;
        *c = vm->dos.ext_key;
        return true;
    }
    if (vm_rd16(vm, 0x41A) == vm_rd16(vm, 0x41C))
        return false;
    u16 k = bios_key_peek(vm, true);
    u8 a = k & 0xFF;
    if (a == 0 || (a == 0xE0 && (k >> 8))) {
        vm->dos.ext_key = k >> 8;
        vm->dos.ext_pending = true;
        *c = 0;
        return true;
    }
    *c = a;
    return true;
}

static bool ctrl_c_hooked(struct vm *vm) { return !vm_ivt_is_stub(vm, 0x23); }

/* Ctrl-C seen by a console function: DOS prints ^C and calls INT 23h */
static int ctrl_c(struct vm *vm, struct regs *r)
{
    con_out(vm, '^');
    con_out(vm, 'C');
    con_out(vm, '\r');
    con_out(vm, '\n');
    vm->dos.brk = false;
    vm_wr8(vm, 0x471, 0);
    if (ctrl_c_hooked(vm)) {
        /* the handler runs; when it returns with IRET the call restarts */
        vm_soft_int(vm, r, 0x23, IP(r));
        return HLE_NORET;
    }
    if (vm->hle_mode == MODE_STUB) {
        vpop16(vm, r);
        vpop16(vm, r);
        vpop16(vm, r);
    }
    return dos_terminate(vm, r, 0, 1, 0);
}

/* buffered line input into vm->dos.line_buf; returns true when Enter was hit */
static bool line_input(struct vm *vm, u32 max)
{
    struct vdos *d = &vm->dos;
    u8 c;
    while (get_char(vm, &c)) {
        if (c == 0) {
            get_char(vm, &c);              /* extended keys are ignored in line input */
            continue;
        }
        if (c == '\r') {
            d->line_buf[d->line_len] = '\r';
            con_out(vm, '\r');
            return true;
        }
        if (c == 8) {
            if (d->line_len) {
                d->line_len--;
                con_out(vm, 8);
                con_out(vm, ' ');
                con_out(vm, 8);
            }
            continue;
        }
        if (c == 27) {
            while (d->line_len) {
                d->line_len--;
                con_out(vm, 8);
                con_out(vm, ' ');
                con_out(vm, 8);
            }
            continue;
        }
        if (d->line_len + 1 >= max) {
            continue;
        }
        d->line_buf[d->line_len++] = c;
        con_out(vm, c);
    }
    return false;
}


int dos_con_read(struct vm *vm, struct regs *r, u8 *buf, u32 n, u32 *got)
{
    struct vdos *d = &vm->dos;
    (void)r;
    *got = 0;
    if (d->raw_con) {
        u8 c;
        while (*got < n && get_char(vm, &c))
            buf[(*got)++] = c;
        if (!*got && n)
            return vm_should_stop(vm) ? HLE_RET : HLE_RETRY;
        return HLE_RET;
    }
    if (d->lp_pos >= d->lp_len) {
        /* cooked: collect a whole line with echo, then hand it out with CR LF */
        if (!d->line_active) {
            d->line_active = true;
            d->line_len = 0;
        }
        if (!line_input(vm, 128))
            return vm_should_stop(vm) ? HLE_RET : HLE_RETRY;
        d->line_active = false;
        con_out(vm, '\n');
        memcpy(d->line_pending, d->line_buf, d->line_len);
        d->line_pending[d->line_len] = '\r';
        d->line_pending[d->line_len + 1] = '\n';
        d->lp_len = d->line_len + 2;
        d->lp_pos = 0;
    }
    while (*got < n && d->lp_pos < d->lp_len)
        buf[(*got)++] = d->line_pending[d->lp_pos++];
    return HLE_RET;
}

int dos_casemap(struct vm *vm, struct regs *r)
{
    u8 c = AL(r);
    if (c >= 0x80)
        SET_AL(r, vm_rd8(vm, LIN(DOS_SEG, UCASE_OFF + 2 + (c - 0x80))));
    return HLE_RET;
}

static int console_fn(struct vm *vm, struct regs *r, u8 fn)
{
    struct vdos *d = &vm->dos;
    u8 c;
    switch (fn) {
    case 0x01:
    case 0x07:
    case 0x08:
        if (!get_char(vm, &c)) {
            if (fn != 0x07 && d->brk)
                return ctrl_c(vm, r);
            return vm_should_stop(vm) ? HLE_RET : HLE_RETRY;
        }
        if (c == 3 && fn != 0x07 && !d->ext_pending)
            return ctrl_c(vm, r);
        if (fn == 0x01 && !(c == 0 && d->ext_pending))
            con_out(vm, c);
        SET_AL(r, c);
        return HLE_RET;
    case 0x02:
        con_out(vm, DL(r));
        SET_AL(r, DL(r));
        return HLE_RET;
    case 0x04:
    case 0x05:
        return HLE_RET;
    case 0x03:
        SET_AL(r, 0);
        return HLE_RET;
    case 0x06:
        if (DL(r) != 0xFF) {
            con_out(vm, DL(r));
            SET_AL(r, DL(r));
            return HLE_RET;
        }
        if (get_char(vm, &c)) {
            SET_AL(r, c);
            set_zf(r, false);
        } else {
            SET_AL(r, 0);
            set_zf(r, true);
            thread_yield();
        }
        return HLE_RET;
    case 0x09: {
        u32 lin = LIN(DS(r), DX(r));
        for (u32 i = 0; i < 0x10000; i++) {
            u8 ch = vm_rd8(vm, lin + i);
            if (ch == '$')
                break;
            con_out(vm, ch);
        }
        SET_AL(r, '$');
        return HLE_RET;
    }
    case 0x0A: {
        u32 lin = LIN(DS(r), DX(r));
        u8 max = vm_rd8(vm, lin);
        if (!max)
            return HLE_RET;
        if (!d->line_active || d->line_seg != DS(r) || d->line_off != DX(r)) {
            d->line_active = true;
            d->line_seg = DS(r);
            d->line_off = DX(r);
            d->line_len = 0;
        }
        if (d->brk)
            return ctrl_c(vm, r);
        if (!line_input(vm, max))
            return vm_should_stop(vm) ? HLE_RET : HLE_RETRY;
        d->line_active = false;
        vm_wr8(vm, lin + 1, d->line_len);
        vm_write(vm, lin + 2, d->line_buf, d->line_len + 1);
        return HLE_RET;
    }
    case 0x0B:
        if (d->brk)
            return ctrl_c(vm, r);
        SET_AL(r, key_avail(vm) ? 0xFF : 0x00);
        if (!key_avail(vm))
            thread_yield();
        return HLE_RET;
    case 0x0C: {
        u8 sub = AL(r);
        if (!d->line_active) {
            while (bios_key_peek(vm, true))
                ;
            d->ext_pending = false;
        }
        if (sub == 0x01 || sub == 0x06 || sub == 0x07 || sub == 0x08 || sub == 0x0A) {
            if (sub != 0x0A)
                d->line_active = false;
            return console_fn(vm, r, sub);
        }
        return HLE_RET;
    }
    }
    return HLE_RET;
}

/* ------------------------------------------------------------------ INT 21h */
static int misc_fn(struct vm *vm, struct regs *r, u8 fn, bool *handled)
{
    struct datetime dt;
    *handled = true;
    switch (fn) {
    case 0x0D:
        vfs_sync_all();
        return HLE_RET;
    case 0x18: case 0x1D: case 0x1E: case 0x20:
        SET_AL(r, 0);
        return HLE_RET;
    case 0x25:
        vm_wr32(vm, AL(r) * 4, ((u32)DS(r) << 16) | DX(r));
        return HLE_RET;
    case 0x35: {
        u32 v = vm_rd32(vm, AL(r) * 4);
        r->v86_es = v >> 16;
        SET_BX(r, v & 0xFFFF);
        return HLE_RET;
    }
    case 0x2A:
        unix_to_datetime(time_unix() + vm->dos.time_adjust_s, &dt);
        SET_CX(r, dt.year);
        SET_DH(r, dt.month);
        SET_DL(r, dt.day);
        SET_AL(r, dt.dow);
        return HLE_RET;
    case 0x2B:
    case 0x2D:
        SET_AL(r, 0);
        return HLE_RET;
    case 0x2C: {
        u64 ms = time_ms();
        unix_to_datetime(time_unix() + vm->dos.time_adjust_s, &dt);
        SET_CH(r, dt.hour);
        SET_CL(r, dt.minute);
        SET_DH(r, dt.second);
        SET_DL(r, (u32)udiv64(ms, 10, NULL) % 100);
        return HLE_RET;
    }
    case 0x2E:
        vm->dos.verify = AL(r) & 1;
        return HLE_RET;
    case 0x54:
        SET_AL(r, vm->dos.verify);
        return HLE_RET;
    case 0x30:
        SET_AX(r, 0x1606);
        SET_BX(r, AL(r) == 1 ? 0x0000 : 0xFF00);
        SET_CX(r, 0);
        return HLE_RET;
    case 0x33:
        switch (AL(r)) {
        case 0x00:
            SET_DL(r, 0);
            break;
        case 0x01:
        case 0x02:
            SET_DL(r, 0);
            break;
        case 0x05:
            SET_DL(r, 3);
            break;
        case 0x06:
            SET_BX(r, 0x1606);
            SET_DX(r, 0x0000);
            break;
        default:
            SET_AL(r, 0xFF);
            break;
        }
        return HLE_RET;
    case 0x34:
        r->v86_es = DOS_SEG;
        SET_BX(r, SDA_OFF + 1);
        return HLE_RET;
    case 0x37:
        if (AL(r) == 0) {
            SET_DL(r, '/');
            SET_AL(r, 0);
        } else if (AL(r) == 1) {
            SET_AL(r, 0);
        } else {
            SET_AL(r, 0xFF);
        }
        return HLE_RET;
    case 0x38:
        if (DX(r) != 0xFFFF) {
            u8 ci[34];
            vm_read(vm, LIN(DOS_SEG, COUNTRY_OFF), ci, 34);
            vm_write(vm, LIN(DS(r), DX(r)), ci, 34);
        }
        SET_BX(r, 1);
        SET_AX(r, 1);
        set_cf(r, false);
        return HLE_RET;
    case 0x52:
        r->v86_es = DOS_SEG;
        SET_BX(r, SYSVARS);
        return HLE_RET;
    case 0x59:
        SET_AX(r, vm->dos.err);
        SET_BH(r, vm->dos.err_class);
        SET_BL(r, vm->dos.err_action);
        SET_CH(r, vm->dos.err_locus);
        return HLE_RET;
    case 0x5D:
        if (AL(r) == 0x06) {
            r->v86_ds = DOS_SEG;
            SET_SI(r, SDA_OFF);
            SET_CX(r, 0x80);
            SET_DX(r, 0x20);
            set_cf(r, false);
        } else if (AL(r) == 0x0A) {
            set_cf(r, false);
        } else {
            SET_AX(r, 1);
            set_cf(r, true);
        }
        return HLE_RET;
    case 0x5E:
        if (AL(r) == 0) {
            SET_CH(r, 0);
            set_cf(r, false);
        } else {
            SET_AX(r, 1);
            set_cf(r, true);
        }
        return HLE_RET;
    case 0x5F:
        SET_AX(r, 0x12);
        set_cf(r, true);
        return HLE_RET;
    case 0x63:
        r->v86_ds = DOS_SEG;
        SET_SI(r, DBCS_OFF);
        SET_AL(r, 0);
        set_cf(r, false);
        return HLE_RET;
    case 0x65: {
        u8 sub = AL(r);
        u32 buf = LIN(ES(r), DI(r));
        switch (sub) {
        case 0x01: {
            u8 ci[41];
            memset(ci, 0, sizeof ci);
            ci[0] = 1;
            *(u16 *)(ci + 1) = 38;
            *(u16 *)(ci + 3) = 1;
            *(u16 *)(ci + 5) = 437;
            vm_read(vm, LIN(DOS_SEG, COUNTRY_OFF), ci + 7, 34);
            vm_write(vm, buf, ci, MIN((u32)CX(r), 41u));
            SET_CX(r, MIN((u32)CX(r), 41u));
            break;
        }
        case 0x02: case 0x04: case 0x05: case 0x06: case 0x07: {
            u16 off = sub == 0x02 ? UCASE_OFF : sub == 0x04 ? FNUC_OFF : sub == 0x05 ? FNTERM_OFF :
                      sub == 0x06 ? UCASE_OFF : DBCS_OFF;
            vm_wr8(vm, buf, sub);
            vm_wr32(vm, buf + 1, ((u32)DOS_SEG << 16) | off);
            SET_CX(r, 5);
            break;
        }
        case 0x20:
        case 0xA0: {
            u8 c = DL(r);
            if (c >= 'a' && c <= 'z') c -= 32;
            else if (c >= 0x80) c = vm_rd8(vm, LIN(DOS_SEG, UCASE_OFF + 2 + (c - 0x80)));
            SET_DL(r, c);
            break;
        }
        case 0x21:
        case 0x22:
        case 0xA1:
        case 0xA2: {
            u32 lin = LIN(DS(r), DX(r));
            for (u32 i = 0; i < 0x10000; i++) {
                if ((sub & 0x7F) == 0x21 && i >= CX(r))
                    break;
                u8 c = vm_rd8(vm, lin + i);
                if ((sub & 0x7F) == 0x22 && !c)
                    break;
                if (c >= 'a' && c <= 'z') c -= 32;
                vm_wr8(vm, lin + i, c);
            }
            break;
        }
        case 0x23: {
            u8 c = DL(r);
            SET_AX(r, (c == 'Y' || c == 'y') ? 1 : (c == 'N' || c == 'n') ? 0 : 2);
            break;
        }
        default:
            SET_AX(r, 1);
            set_cf(r, true);
            return HLE_RET;
        }
        set_cf(r, false);
        return HLE_RET;
    }
    case 0x66:
        SET_BX(r, 437);
        SET_DX(r, 437);
        set_cf(r, false);
        return HLE_RET;
    case 0x71:
        SET_AX(r, 0x7100);
        set_cf(r, true);
        return HLE_RET;
    default:
        *handled = false;
        return HLE_RET;
    }
}

static int dos_int21_fn(struct vm *vm, struct regs *r);
static void drop_frame(struct vm *vm, struct regs *r);

/* ------------------------------------------------------------------ critical errors (INT 24h)
 * A call that fails because a floppy drive is not ready, the disk is write
 * protected or the wrong disk is in the drive goes to the critical error
 * handler, as in DOS: the program's own INT 24h handler if it set one (it
 * answers in AL: 0 ignore, 1 retry, 2 abort, 3 fail), else the built-in one,
 * which asks "Abort, Retry, Fail?" on the console and waits for the key. On
 * Retry the call runs again from the start with its original registers. */
static bool crit_class(u16 err) { return err == 19 || err == 21 || err == 34 || err == 31; }

static void crit_text(struct vm *vm, const char *s)
{
    while (*s)
        con_out(vm, (u8)*s++);
}

static void crit_message(struct vm *vm)
{
    struct vdos *d = &vm->dos;
    char m[96];
    const char *what = d->crit_code == 0x00 ? "Write protect error" : d->crit_code == 0x02 ? "Not ready"
                     : d->crit_code == 0x0F ? "Invalid disk change" : "General failure";
    snprintf(m, sizeof m, "\r\n%s %s drive %c\r\nAbort, Retry, Fail?", what, d->crit_write ? "writing" : "reading",
             'A' + d->crit_drive);
    crit_text(vm, m);
}

/* the call failed: hand it to a critical error handler; *saved is the call as it came in */
static int crit_raise(struct vm *vm, struct regs *r, const struct regs *saved, u16 err, bool write)
{
    struct vdos *d = &vm->dos;
    d->crit_err = (u8)err;
    d->crit_write = write;
    d->crit_code = err == 19 ? 0x00 : err == 21 ? 0x02 : err == 34 ? 0x0F : 0x0C;
    if (++d->crit_count <= 4 || d->crit_count % 64 == 0)
        vm_log(vm, "critical error %u: %s drive %c: (DOS error %u, INT 21h AH=%02x)", d->crit_count,
               err == 19 ? "write protect" : err == 21 ? "not ready" : err == 34 ? "wrong disk" : "general failure",
               'A' + d->crit_drive, err, (u8)(saved->eax >> 8));
    *r = *saved;
    if (vm_ivt_is_stub(vm, 0x24)) {
        crit_message(vm);
        d->crit_wait = true;
        return HLE_RETRY;           /* the call comes back here until a key decides */
    }
    /* the program's handler: it returns through SV_INT24_RET */
    d->crit_regs = *r;
    d->crit_mode = vm->hle_mode;
    d->crit_len = vm->hle_len;
    d->crit_handler = true;
    u32 f = vm_get_flags(vm, r);
    vpush16(vm, r, (u16)f);
    vpush16(vm, r, ROM_SEG);
    vpush16(vm, r, STUB_OFF + SV_INT24_RET * 4);
    SET_AH(r, 0x38 | 0x06 | (write ? 1 : 0));   /* disk error in the data area; fail, retry, ignore allowed */
    SET_AL(r, d->crit_drive);
    SET_DI(r, d->crit_code);
    SET_BP(r, DOS_SEG);
    SET_SI(r, SYSVARS + 0x22);                  /* a device header (NUL) */
    u32 v = vm_rd32(vm, 0x24 * 4);
    r->cs = v >> 16;
    r->eip = v & 0xFFFF;
    vm->vif = false;
    return HLE_NORET;
}

/* the built-in handler is waiting for A, R or F */
static int crit_poll(struct vm *vm, struct regs *r, bool *go)
{
    struct vdos *d = &vm->dos;
    *go = false;
    u8 c;
    while (get_char(vm, &c)) {
        if (c == 0) {
            get_char(vm, &c);
            continue;
        }
        c = (u8)toupper(c);
        if (c != 'A' && c != 'R' && c != 'F' && c != 'I')
            continue;
        con_out(vm, c);
        con_out(vm, '\r');
        con_out(vm, '\n');
        d->crit_wait = false;
        if (c == 'R') {
            *go = true;             /* run the call again */
            return HLE_RET;
        }
        if (c == 'A') {
            drop_frame(vm, r);
            return dos_terminate(vm, r, 0, 2, 0);
        }
        /* Fail (and Ignore): the call returns its error */
        dos_set_error(vm, d->crit_err);
        SET_AX(r, d->crit_err);
        set_cf(r, true);
        return HLE_RET;
    }
    return HLE_RETRY;
}

/* the program's INT 24h handler returned (IRET to the stub) with its answer in AL */
int dos_int24_ret(struct vm *vm, struct regs *r)
{
    struct vdos *d = &vm->dos;
    u8 action = AL(r);
    if (!d->crit_handler)
        return HLE_NORET;
    d->crit_handler = false;
    *r = d->crit_regs;
    vm->hle_mode = d->crit_mode;
    vm->hle_len = d->crit_len;
    if (d->crit_count <= 4 || d->crit_count % 64 == 0)
        vm_log(vm, "critical error handler answered %u (%s)", action,
               action == 1 ? "retry" : action == 2 ? "abort" : action == 0 ? "ignore" : "fail");
    if (action == 1)
        return HLE_NORET;           /* CS:IP is the INT 21h again (or its stub): it runs again */
    if (action == 2) {
        if (d->crit_mode == MODE_STUB)
            drop_frame(vm, r);
        return dos_terminate(vm, r, 0, 2, 0);
    }
    dos_set_error(vm, d->crit_err);
    SET_AX(r, d->crit_err);
    set_cf(r, true);
    if (d->crit_mode == MODE_STUB)
        vm_hle_return(vm, r);
    else
        r->eip = (u16)(IP(r) + d->crit_len);
    return HLE_NORET;
}

static int dos_int21_crit(struct vm *vm, struct regs *r)
{
    struct vdos *d = &vm->dos;
    if (d->crit_wait) {
        bool go;
        int res = crit_poll(vm, r, &go);
        if (!go)
            return res;
    }
    struct regs saved = *r;
    u8 fn = AH(r);
    d->crit_drive = 0xFF;
    int res = dos_int21_fn(vm, r);
    if (res == HLE_RET && (r->eflags & EFLAGS_CF) && crit_class(AX(r)) && d->crit_drive < 26 && !d->crit_handler &&
        fd_unit_of_letter('A' + d->crit_drive) >= 0) {
        bool write = fn == 0x40 || fn == 0x3C || fn == 0x5B || fn == 0x5A || fn == 0x41 || fn == 0x39 ||
                     fn == 0x3A || fn == 0x56 || (fn == 0x6C && (saved.ebx & 3)) || (fn == 0x3D && (saved.eax & 3));
        return crit_raise(vm, r, &saved, AX(r), write);
    }
    return res;
}

/* C:\INFINITY\DOSTRACE.ON present when a VM starts: its INT 21h calls go
 * to the DOS log, with the file name of the file calls (a diagnostic for
 * finding out what a program expects; the first 4000 calls) */
int dos_int21(struct vm *vm, struct regs *r)
{
    if (!vm->trace_calls || vm->traced >= 4000)
        return dos_int21_crit(vm, r);
    vm->traced++;
    u16 ax = AX(r), bx = BX(r), cx = CX(r), dx = DX(r);
    char name[80] = "";
    u8 fn = AH(r);
    if (fn == 0x39 || fn == 0x3A || fn == 0x3B || fn == 0x3C || fn == 0x3D || fn == 0x41 || fn == 0x43 ||
        fn == 0x4B || fn == 0x4E || fn == 0x56 || fn == 0x5A || fn == 0x5B || (fn == 0x6C))
        vm_strget(vm, LIN(DS(r), fn == 0x6C ? SI(r) : DX(r)), name, sizeof name);
    int res = dos_int21_crit(vm, r);
    if (res == HLE_RETRY) {
        /* a call waiting (for a key): logged once, when it completes */
        vm->traced--;
        return res;
    }
    vm_log(vm, "int21 %04x bx=%04x cx=%04x dx=%04x %s-> ax=%04x %s", ax, bx, cx, dx, name, AX(r),
           (r->eflags & 1) ? "CF" : "");
    return res;
}

static int dos_int21_fn(struct vm *vm, struct regs *r)
{
    u8 fn = AH(r);
    vm->dos.calls++;
    if (fn >= 0x01 && fn <= 0x0C)
        return console_fn(vm, r, fn);
    bool handled;
    int res = dosf_int21(vm, r, &handled);
    if (handled)
        return res;
    res = dosp_int21(vm, r, &handled);
    if (handled)
        return res;
    res = misc_fn(vm, r, fn, &handled);
    if (handled)
        return res;
    if (vm->unhandled_ports < 48) {
        vm->unhandled_ports++;
        vm_log(vm, "unsupported INT 21h function %02x (AL=%02x)", fn, AL(r));
    }
    SET_AX(r, 1);
    set_cf(r, true);
    return HLE_RET;
}

/* ------------------------------------------------------------------ INT 2Fh */
static int int2f(struct vm *vm, struct regs *r)
{
    u16 ax = AX(r);
    if (AH(r) == 0x15 && vm_mscdex(vm, r))  /* CD-ROM extensions: mscdex.c */
        return HLE_RET;
    switch (ax) {
    case 0x1600:
        SET_AL(r, 0x00);                    /* no Windows */
        return HLE_RET;
    case 0x1680:
        vm_idle_sleep(vm, 1);               /* idle hint */
        SET_AL(r, 0);
        return HLE_RET;
    case 0x1687:
        dpmi_int2f_1687(vm, r);             /* DPMI host installation check: dpmi.c */
        return HLE_RET;
    case 0x4300:
        SET_AL(r, 0x80);
        return HLE_RET;
    case 0x4310:
        r->v86_es = ROM_SEG;
        SET_BX(r, STUB_OFF + SV_XMS * 4);
        return HLE_RET;
    case 0x4A01:
    case 0x4A02:
        SET_BX(r, 0);
        r->v86_es = 0xFFFF;
        SET_DI(r, 0xFFFF);
        return HLE_RET;
    default:
        if (AH(r) == 0x11 || AH(r) == 0x10 || AH(r) == 0x1A || AH(r) == 0xB7 || AH(r) == 0xAD ||
            AH(r) == 0x05 || AH(r) == 0x06)
            SET_AL(r, 0);                   /* not installed */
        return HLE_RET;
    }
}

static void drop_frame(struct vm *vm, struct regs *r)
{
    if (vm->hle_mode == MODE_STUB) {
        vpop16(vm, r);
        vpop16(vm, r);
        vpop16(vm, r);
    }
}

int dos_int(struct vm *vm, struct regs *r, u8 vec)
{
    switch (vec) {
    case 0x20:
        drop_frame(vm, r);
        return dos_terminate(vm, r, 0, 0, 0);
    case 0x21:
        return dos_int21(vm, r);
    case 0x22:
        return dos_exit_vm(vm, r);
    case 0x23:
        drop_frame(vm, r);                  /* default Ctrl-C handler: end the program */
        return dos_terminate(vm, r, 0, 1, 0);
    case 0x24:
        SET_AL(r, 3);                       /* fail */
        return HLE_RET;
    case 0x25:
    case 0x26:
        return dos_absdisk(vm, r, vec == 0x26);     /* floppy drives: diskbios.c */
    case 0x27: {
        u16 keep = (DX(r) + 15) >> 4;
        drop_frame(vm, r);
        return dos_terminate(vm, r, 0, 3, keep);
    }
    case 0x29:
        con_out(vm, AL(r));
        return HLE_RET;
    case 0x2A:
        SET_AH(r, 0);
        return HLE_RET;
    case 0x2F:
        return int2f(vm, r);
    default:
        return HLE_RET;
    }
}
