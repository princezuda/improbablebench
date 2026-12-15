/* Exceptions from 16-bit code.
 *
 * The kernel delivers every fault of the task to this process's SEH chain
 * (on the flat stack in TEB_W16_FLATSTACK). Most of them are not errors:
 * INT 21h/31h/2Fh/1Ah from 16-bit code trap because the IDT gates are ring
 * 0, and CLI/STI/IN/OUT trap because IOPL is 0, so they are emulated here
 * and the program continues. MS C floating point emulator calls (INT
 * 34h-3Dh) are patched into the real FPU instructions, as WIN87EM did with a
 * coprocessor present. Everything else is a real fault: the classic
 * "General Protection Fault" message, a FAULT.LOG entry, and the task ends. */
#include "w16.h"

#define STATUS_ACCESS_VIOLATION_ 0xC0000005
#define STATUS_PRIV_INSTR_ 0xC0000096
#define EXF_UNWINDING_ 2
#define EXF_EXIT_UNWIND_ 4

struct frame16 *cur_api_frame;          /* set while a built-in API runs (dispatch.c) */
const char *cur_api_module;

static void ctx_to_dos(const CONTEXT *c, struct dosregs *r)
{
    r->eax = c->Eax;
    r->ebx = c->Ebx;
    r->ecx = c->Ecx;
    r->edx = c->Edx;
    r->esi = c->Esi;
    r->edi = c->Edi;
    r->ebp = c->Ebp;
    r->ds = (u16)c->SegDs;
    r->es = (u16)c->SegEs;
    r->flags = c->EFlags & 0x41;
}

static void dos_to_ctx(const struct dosregs *r, CONTEXT *c)
{
    c->Eax = r->eax;
    c->Ebx = r->ebx;
    c->Ecx = r->ecx;
    c->Edx = r->edx;
    c->Esi = r->esi;
    c->Edi = r->edi;
    c->Ebp = r->ebp;
    c->SegDs = sel_valid(r->ds) ? r->ds : 0;
    c->SegEs = sel_valid(r->es) ? r->es : 0;
    c->EFlags = (c->EFlags & ~0x41u) | (r->flags & 0x41);
}

static bool fp_emulator_patch(u8 *ip, u8 vec)
{
    /* see the OS fixup constants in ne.c: same transformation at run time */
    if (vec >= 0x34 && vec <= 0x3B) {
        ip[0] = 0x9B;
        ip[1] = 0xD8 + (vec - 0x34);
        return true;
    }
    if (vec == 0x3C) {
        static const u8 pfx[4] = { 0x3E, 0x36, 0x2E, 0x26 };
        u8 b = ip[2];
        ip[0] = 0x9B;
        ip[1] = pfx[b >> 6];
        ip[2] = (b & 0x3F) | 0xC0;
        return true;
    }
    if (vec == 0x3D) {
        ip[0] = 0x90;
        ip[1] = 0x9B;
        return true;
    }
    return false;
}

/* emulate what traps in 16-bit code; true = handled, context updated */
static bool emulate(CONTEXT *c)
{
    u16 cs = (u16)c->SegCs;
    u8 *code = sel_lin(cs);
    u32 lim = sel_get_limit(cs);
    if (!code || c->Eip + 4 > lim + 1)
        return false;
    u8 *ip = code + (u16)c->Eip;
    int len = 0;
    /* prefixes */
    while (len < 4 && (ip[len] == 0x26 || ip[len] == 0x2E || ip[len] == 0x36 || ip[len] == 0x3E ||
                       ip[len] == 0x64 || ip[len] == 0x65 || ip[len] == 0x66 || ip[len] == 0x67 ||
                       ip[len] == 0xF2 || ip[len] == 0xF3))
        len++;
    u8 op = ip[len];
    switch (op) {
    case 0xCD: {
        u8 vec = ip[len + 1];
        struct dosregs r;
        if (vec >= 0x34 && vec <= 0x3D && len == 0) {
            if (fp_emulator_patch(ip, vec))
                return true;            /* re-execute the real instruction */
        }
        ctx_to_dos(c, &r);
        switch (vec) {
        case 0x21: int21(&r); break;
        case 0x31: int31(&r); break;
        case 0x2F: int2f(&r); break;
        case 0x1A: int1a(&r); break;
        case 0x10:
        case 0x11:
        case 0x12:
        case 0x15:
        case 0x16:
        case 0x33:
        case 0x4B:
        case 0x5C:
            /* BIOS, mouse and network services: nothing behind them */
            if (vec == 0x11)
                r.eax = (r.eax & 0xFFFF0000) | 0x4027;      /* equipment word */
            else if (vec == 0x12)
                r.eax = (r.eax & 0xFFFF0000) | 640;
            else if (vec == 0x33)
                r.eax &= 0xFFFF0000;                        /* no mouse driver */
            else
                r.flags |= DR_CF;
            break;
        case 0x03:
            break;
        default: {
            static int once[256];
            if (!once[vec]++)
                w16_log("WIN16: INT %02Xh from %04x:%04x ignored (AX=%04x)", vec, cs, (u16)c->Eip, (u16)r.eax);
            break;
        }
        }
        dos_to_ctx(&r, c);
        c->Eip = (u16)(c->Eip + len + 2);
        return true;
    }
    case 0xCC:
        c->Eip = (u16)(c->Eip + len + 1);
        return true;
    case 0xFA:
    case 0xFB:
    case 0xF4:
        c->Eip = (u16)(c->Eip + len + 1);
        return true;
    case 0xE4:
    case 0xE5:
    case 0xEC:
    case 0xED: {
        u16 port = (op == 0xE4 || op == 0xE5) ? ip[len + 1] : (u16)c->Edx;
        u32 v = 0xFFFFFFFF;
        if (port == 0x61)
            v = 0x20;
        else if (port == 0x60)
            v = 0;
        else if (port == 0x3DA)
            v = (GetTickCount() & 8) ? 0x09 : 0x00;         /* vertical retrace toggles */
        if (op == 0xE4 || op == 0xEC)
            c->Eax = (c->Eax & ~0xFFu) | (v & 0xFF);
        else if (ip[0] == 0x66 && len)
            c->Eax = v;
        else
            c->Eax = (c->Eax & ~0xFFFFu) | (v & 0xFFFF);
        c->Eip = (u16)(c->Eip + len + ((op == 0xE4 || op == 0xE5) ? 2 : 1));
        return true;
    }
    case 0xE6:
    case 0xE7:
        c->Eip = (u16)(c->Eip + len + 2);
        return true;
    case 0xEE:
    case 0xEF:
    case 0x6C:
    case 0x6D:
    case 0x6E:
    case 0x6F:
        c->Eip = (u16)(c->Eip + len + 1);
        return true;
    }
    return false;
}

static const char *fault_name(u32 vec)
{
    switch (vec) {
    case 0: return "Divide by Zero";
    case 6: return "Invalid Instruction";
    case 11: return "Segment Not Present";
    case 12: return "Stack Fault";
    /* 14: a 16-bit task's memory is all segments, so an access outside what is
     * committed is a protection violation from its point of view (and an
     * emulator that skips null-selector checks reports those as page faults) */
    case 16: return "Floating Point Error";
    default: return "General Protection Fault";
    }
}

static void describe(u16 cs, u16 ip, char *mod, int n, u16 *segno)
{
    struct module16 *m = module_by_sel(cs);
    *segno = 0;
    if (!m) {
        w16_strncpy(mod, "UNKNOWN", n);
        return;
    }
    w16_strncpy(mod, m->name, n);
    for (int i = 0; i < m->nseg; i++)
        if (m->seg[i].sel == cs)
            *segno = i + 1;
    if (m->bi)
        *segno = 1;
    (void)ip;
}

void task_fault(const char *what, const CONTEXT *c, u16 cs, u16 ip)
{
    if (task.dead)
        task_exit(0xFF);
    task.dead = true;
    char mod[16];
    u16 segno;
    describe(cs, ip, mod, sizeof mod, &segno);
    char msg[400];
    rtl_snprintf(msg, sizeof msg, "%s caused a %s in\r\nmodule %s at %04X:%04X.", task.appname[0] ? task.appname : "Program",
                 what, mod, segno, ip);
    w16_fault_log("==================================================================");
    w16_fault_log("WIN16: %s caused a %s in module %s at %04X:%04X (selector %04x)", task.appname, what, mod, segno, ip,
                  cs);
    if (c) {
        w16_fault_log("  AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x BP=%04x SP=%04x", (u16)c->Eax, (u16)c->Ebx,
                      (u16)c->Ecx, (u16)c->Edx, (u16)c->Esi, (u16)c->Edi, (u16)c->Ebp, (u16)c->Esp);
        w16_fault_log("  CS=%04x IP=%04x DS=%04x ES=%04x SS=%04x FS=%04x GS=%04x FLAGS=%04x", (u16)c->SegCs,
                      (u16)c->Eip, (u16)c->SegDs, (u16)c->SegEs, (u16)c->SegSs, (u16)c->SegFs, (u16)c->SegGs,
                      (u16)c->EFlags);
        u8 *code = MapSL(MAKESEG(cs, ip));
        if (code && (u32)ip + 16 <= sel_get_limit(cs) + 1u) {
            char b[80];
            int o = 0;
            for (int i = 0; i < 16; i++)
                o += rtl_snprintf(b + o, sizeof b - o, "%02x ", code[i]);
            w16_fault_log("  code at CS:IP: %s", b);
        }
        u16 ss = (u16)c->SegSs;
        u16 sp = (u16)c->Esp;
        if (sel_valid(ss)) {
            u8 *st = sel_lin(ss);
            u32 lim = sel_get_limit(ss);
            char b[120];
            for (int row = 0; row < 4; row++) {
                int o = rtl_snprintf(b, sizeof b, "  stack %04x:%04x:", ss, sp + row * 16);
                for (int i = 0; i < 8; i++) {
                    u32 a = sp + row * 16 + i * 2;
                    if (a + 1 > lim)
                        break;
                    o += rtl_snprintf(b + o, sizeof b - o, " %04x", *(u16 *)(st + a));
                }
                w16_fault_log("%s", b);
            }
            /* BP chain: far frames have an odd saved BP */
            u16 bp = (u16)c->Ebp;
            for (int k = 0; k < 8 && bp && bp + 6u <= lim; k++) {
                u16 obp = *(u16 *)(st + (bp & ~1));
                u16 rip = *(u16 *)(st + (bp & ~1) + 2);
                u16 rcs = (bp & 1) ? *(u16 *)(st + (bp & ~1) + 4) : cs;
                char mm[16];
                u16 sn;
                describe(rcs, rip, mm, sizeof mm, &sn);
                w16_fault_log("  called from %s %04X:%04X", mm, sn, rip);
                if ((obp & ~1) <= (bp & ~1))
                    break;
                bp = obp;
            }
        }
    }
    w16_fault_log("  modules:");
    for (struct module16 *m = modules; m; m = m->next)
        if (!m->bi)
            w16_fault_log("    %-8s %s", m->name, m->path);
    w16_fault_log("==================================================================");
    w16_log("WIN16: %s", msg);
    w16_messagebox(NULL, msg, "Application Error", MB_OK | MB_ICONSTOP | MB_TASKMODAL);
    task_exit(0xFF);
}

EXCEPTION_DISPOSITION __cdecl w16_seh(EXCEPTION_RECORD *rec, void *frame, CONTEXT *c, void *dc)
{
    (void)frame;
    (void)dc;
    if (rec->ExceptionFlags & (EXF_UNWINDING_ | EXF_EXIT_UNWIND_))
        return ExceptionContinueSearch;
    u16 cs = (u16)c->SegCs, ss = (u16)c->SegSs;
    u32 vec = rec->NumberParameters >= 4 ? rec->ExceptionInformation[2] : 0xFFFF;
    if (cs & 4) {
        /* 16-bit code */
        if ((vec == 13 || vec == 3) && !task.dead) {
            w16_in_exception = 1;
            bool ok = emulate(c);
            w16_in_exception = 0;
            if (ok)
                return ExceptionContinueExecution;
        }
        if (vec == 1)
            return ExceptionContinueExecution;
        w16_in_exception = 1;
        task_fault(fault_name(vec), c, cs, (u16)c->Eip);
    }
    if (ss & 4) {
        /* in the transition code, still on a 16-bit stack */
        w16_in_exception = 1;
        task_fault("Stack Fault", c, cs, (u16)c->Eip);
    }
    if (cur_api_frame && !task.dead) {
        /* our code faulted doing something for the program (usually a bad
         * pointer it passed): report it at the program's call */
        w16_log("WIN16: fault %08x in the host at %08x while in %s", (u32)rec->ExceptionCode, (u32)c->Eip,
                cur_api_module ? cur_api_module : "?");
        struct frame16 *f = cur_api_frame;
        CONTEXT c16;
        memset(&c16, 0, sizeof c16);
        c16.Eax = f->eax;
        c16.Ebx = f->ebx;
        c16.Ecx = f->ecx;
        c16.Edx = f->edx;
        c16.Esi = f->esi;
        c16.Edi = f->edi;
        c16.Ebp = f->ebp;
        c16.SegDs = f->ds;
        c16.SegEs = f->es;
        c16.SegCs = f->cs;
        c16.Eip = f->ip;
        c16.SegSs = cur_ss;
        c16.Esp = cur_sp;
        w16_in_exception = 1;
        char what[64];
        rtl_snprintf(what, sizeof what, "General Protection Fault (in %s)", cur_api_module ? cur_api_module : "KERNEL");
        task_fault(what, &c16, f->cs, f->ip);
    }
    return ExceptionContinueSearch;
}
