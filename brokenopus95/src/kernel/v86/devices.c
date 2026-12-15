/*
 * The PC's standard devices, virtualised: the two 8259 interrupt
 * controllers, the 8254 timer (with the PC speaker gate on port 61h), the
 * 8042 keyboard controller, the CMOS real time clock, the two 8237 DMA
 * controllers, the A20 gate on port 92h, an MPU-401 in UART mode, the game
 * port at 201h (gameport.c) and the
 * port-level dispatch that routes every trapped IN/OUT to its device.
 *
 * Every device runs off one clock: the host TSC scaled to the PIT's
 * 1.193182 MHz, stopped while the VM is paused. Nothing ticks on its own;
 * a device computes where it is whenever it is looked at (a port read, the
 * return to V86 mode, the device thread), so an idle VM costs nothing.
 */
#include "vm.h"

/* ------------------------------------------------------------------ clock */
/* The machines' clock is the kernel's (time_pit): the same TSC, at the rate
 * the kernel keeps refining against the CMOS clock, so a DOS machine's PIT
 * and its real-time clock (time_us) never drift apart. It is read very often
 * (every status poll, every palette write), so it runs on a multiplier taken
 * from the kernel's rate, rebased whenever the kernel refines that rate; it
 * never goes backwards. */
static u64 clk_tsc, clk_pit, clk_hz;
static u64 clk_mult;                    /* (PIT_HZ << 32) / tsc_hz */
static u64 clk_last;

u64 host_pit_now(void)
{
    if (!cpu.tsc || !cpu.tsc_hz)
        return udiv64(time_us() * PIT_HZ, 1000000, NULL);
    u32 f = irq_save();
    if (clk_hz != cpu.tsc_hz) {
        clk_hz = cpu.tsc_hz;
        clk_tsc = rdtsc();
        clk_pit = time_pit();
        clk_mult = udiv64((u64)PIT_HZ << 32, clk_hz, NULL);
    }
    u64 d = rdtsc() - clk_tsc;
    u64 t = clk_pit + (d >> 32) * clk_mult + (((d & 0xFFFFFFFFu) * clk_mult) >> 32);
    if (t < clk_last)
        t = clk_last;
    clk_last = t;
    irq_restore(f);
    return t;
}

u64 vm_now(struct vm *vm)
{
    u64 t = vm->paused ? vm->pause_start : host_pit_now();
    return t - vm->pause_total;
}

u32 pit_to_ms(u64 t) { return (u32)udiv64(t * 1000, PIT_HZ, NULL); }
u64 ms_to_pit(u32 ms) { return udiv64((u64)ms * PIT_HZ, 1000, NULL); }
u64 us_to_pit(u32 us) { return udiv64((u64)us * PIT_HZ, 1000000, NULL); }

/* ------------------------------------------------------------------ 8259 */
void pic_init_vm(struct vm *vm)
{
    struct vpic *m = &vm->pic[0], *s = &vm->pic[1];
    memset(m, 0, sizeof *m);
    memset(s, 0, sizeof *s);
    m->base = 0x08;
    s->base = 0x70;
    m->imr = 0xB8;                  /* what an AT BIOS leaves: timer, keyboard, cascade, floppy open */
    s->imr = 0x8F;
    m->lowest = s->lowest = 7;
    m->icw4 = s->icw4 = true;
}

/* highest priority request that is not blocked by an in-service line */
static int pic_best(struct vpic *p, u8 req)
{
    for (int i = 0; i < 8; i++) {
        int line = (p->lowest + 1 + i) & 7;
        u8 bit = 1 << line;
        if ((p->isr & bit) && !p->special_mask)
            return -1;
        if (req & bit)
            return line;
    }
    return -1;
}

int pic_pending(struct vm *vm)
{
    struct vpic *m = &vm->pic[0], *s = &vm->pic[1];
    if (!m->irr && !s->irr)
        return -1;
    int sl = pic_best(s, s->irr & ~s->imr);
    u8 mreq = m->irr & ~4;
    if (sl >= 0)
        mreq |= 4;
    mreq &= ~m->imr;
    int ml = pic_best(m, mreq);
    if (ml < 0)
        return -1;
    if (ml == 2)
        return sl >= 0 ? 8 + sl : -1;
    return ml;
}

void pic_ack(struct vm *vm, int irq)
{
    struct vpic *m = &vm->pic[0], *s = &vm->pic[1];
    if (irq < 8) {
        m->irr &= ~(1 << irq);
        if (!m->auto_eoi)
            m->isr |= 1 << irq;
    } else {
        s->irr &= ~(1 << (irq - 8));
        if (!s->auto_eoi)
            s->isr |= 1 << (irq - 8);
        if (!m->auto_eoi)
            m->isr |= 4;
    }
}

u8 pic_vector(struct vm *vm, int irq)
{
    return irq < 8 ? vm->pic[0].base + irq : vm->pic[1].base + (irq - 8);
}

void vpic_eoi(struct vm *vm, int irq)
{
    if (irq >= 8) {
        vm->pic[1].isr &= ~(1 << (irq - 8));
        if (!vm->pic[1].isr)
            vm->pic[0].isr &= ~4;
    } else {
        vm->pic[0].isr &= ~(1 << irq);
    }
}

static int pic_highest_isr(struct vpic *p)
{
    for (int i = 0; i < 8; i++) {
        int line = (p->lowest + 1 + i) & 7;
        if (p->isr & (1 << line))
            return line;
    }
    return -1;
}

u8 pic_read(struct vm *vm, u16 port)
{
    struct vpic *p = &vm->pic[(port & 0x80) ? 1 : 0];
    if (port & 1)
        return p->imr;
    if (p->poll) {
        p->poll = false;
        int best = pic_best(p, p->irr & ~p->imr);
        if (best < 0)
            return 0;
        p->irr &= ~(1 << best);
        p->isr |= 1 << best;
        return 0x80 | best;
    }
    return p->read_isr ? p->isr : p->irr;
}

void pic_write(struct vm *vm, u16 port, u8 v)
{
    int idx = (port & 0x80) ? 1 : 0;
    struct vpic *p = &vm->pic[idx];
    if (!(port & 1)) {
        if (v & 0x10) {                                 /* ICW1 */
            p->icw_step = 2;
            p->icw4 = v & 1;
            p->single = (v & 2) != 0;
            p->imr = 0;
            p->isr = 0;
            p->irr = 0;
            p->read_isr = false;
            p->special_mask = false;
            p->auto_eoi = false;
            p->lowest = 7;
            return;
        }
        if ((v & 0x18) == 0x08) {                       /* OCW3 */
            if (v & 2)
                p->read_isr = v & 1;
            if (v & 0x40)
                p->special_mask = (v >> 5) & 1;
            p->poll = (v & 4) != 0;
            return;
        }
        u8 cmd = v >> 5, line = v & 7;                  /* OCW2 */
        switch (cmd) {
        case 1:                                         /* non-specific EOI */
        case 5: {                                       /* ... and rotate */
            int h = pic_highest_isr(p);
            if (h >= 0) {
                p->isr &= ~(1 << h);
                if (cmd == 5)
                    p->lowest = h;
            }
            break;
        }
        case 3:                                         /* specific EOI */
        case 7:
            p->isr &= ~(1 << line);
            if (cmd == 7)
                p->lowest = line;
            break;
        case 6:                                         /* set priority */
            p->lowest = line;
            break;
        default:
            break;
        }
        return;
    }
    switch (p->icw_step) {
    case 2:
        p->base = v & 0xF8;
        p->icw_step = p->single ? (p->icw4 ? 4 : 0) : 3;
        return;
    case 3:
        p->icw_step = p->icw4 ? 4 : 0;
        return;
    case 4:
        p->auto_eoi = (v & 2) != 0;
        p->icw_step = 0;
        return;
    default:
        p->imr = v;
        return;
    }
}

/* ------------------------------------------------------------------ 8254 */
static void pit_start(struct pitch *c, u64 now)
{
    c->start = now;
    c->counting = true;
    c->null_count = false;
}

void pit_init_vm(struct vm *vm)
{
    struct vpit *p = &vm->pit;
    memset(p, 0, sizeof *p);
    u64 now = vm_now(vm);
    for (int i = 0; i < 3; i++) {
        p->ch[i].rw = 3;
        p->ch[i].gate = true;
    }
    p->ch[0].mode = 3;
    p->ch[0].reload = 65536;
    pit_start(&p->ch[0], now);
    p->ch[1].mode = 2;
    p->ch[1].reload = 18;
    pit_start(&p->ch[1], now);
    p->ch[2].mode = 3;
    p->ch[2].reload = 1320;
    p->ch[2].gate = false;
    p->irq0_last = now;
}

/* a deferred count whose moment has come */
static void pit_settle(struct pitch *c, u64 now)
{
    if (c->pending && now >= c->pend_at) {
        c->reload = c->pend_reload;
        c->start = c->pend_start;
        c->pending = false;
    }
}

static u32 pit_value(struct pitch *c, u64 now)
{
    pit_settle(c, now);
    if (!c->counting)
        return c->reload & 0xFFFF;
    u64 el = now - c->start;
    u32 rel = c->reload;
    switch (c->mode) {
    case 2:
    case 6: {
        u64 rem;
        udiv64(el, rel, &rem);
        return (rel - (u32)rem) & 0xFFFF;
    }
    case 3:
    case 7: {
        u64 rem;
        udiv64(el, rel, &rem);
        u32 ph = (u32)rem;
        u32 h1 = (rel + 1) / 2;
        u32 v = ph < h1 ? rel - 2 * ph : rel - 2 * (ph - h1);
        return v & 0xFFFE;
    }
    default:                                            /* 0, 1, 4, 5: count down once, then wrap */
        return (u32)(rel - el) & 0xFFFF;
    }
}

static bool pit_output(struct pitch *c, u64 now)
{
    pit_settle(c, now);
    if (!c->counting)
        return c->mode != 0;
    u64 el = now - c->start;
    u32 rel = c->reload;
    switch (c->mode) {
    case 0:
    case 1:
        return el >= rel;
    case 2:
    case 6: {
        u64 rem;
        udiv64(el, rel, &rem);
        return rem != (u64)(rel - 1);
    }
    case 3:
    case 7: {
        u64 rem;
        udiv64(el, rel, &rem);
        return rem < (u64)((rel + 1) / 2);
    }
    default:
        return el != rel;
    }
}

bool pit_out2(struct vm *vm)
{
    return pit_output(&vm->pit.ch[2], vm_now(vm));
}

u32 pit_freq2(struct vm *vm)
{
    struct pitch *c = &vm->pit.ch[2];
    pit_settle(c, vm_now(vm));
    if (!c->counting || (c->mode & 3) != 3 || !c->reload)
        return 0;
    return PIT_HZ / c->reload;
}

static u64 pit_owed_lag(struct vm *vm, u64 now);
static bool pit_not_taken(struct vm *vm, u64 now);

/* channel 0 is read in the program's present (see vm_owed_lag) */
static u64 pit_read_time(struct vm *vm, struct pitch *c, u64 now)
{
    if (c != &vm->pit.ch[0])
        return now;
    return now - pit_owed_lag(vm, now);
}

static void pit_latch(struct pitch *c, u64 now)
{
    if (c->latched)
        return;
    c->latch = (u16)pit_value(c, now);
    c->latched = true;
    c->latch_msb_next = false;
}

u8 pit_read(struct vm *vm, u16 port)
{
    if (port == 0x43)
        return 0xFF;
    struct pitch *c = &vm->pit.ch[port & 3];
    u64 now = pit_read_time(vm, c, vm_now(vm));
    if (c->status_latched) {
        c->status_latched = false;
        return c->status;
    }
    u16 v;
    bool msb;
    if (c->latched) {
        v = c->latch;
        if (c->rw == 1) {
            msb = false;
            c->latched = false;
        } else if (c->rw == 2) {
            msb = true;
            c->latched = false;
        } else {
            msb = c->latch_msb_next;
            c->latch_msb_next = !msb;
            if (msb)
                c->latched = false;
        }
    } else {
        v = (u16)pit_value(c, now);
        if (c->rw == 1)
            msb = false;
        else if (c->rw == 2)
            msb = true;
        else {
            msb = c->rmsb_next;
            c->rmsb_next = !msb;
        }
    }
    return msb ? v >> 8 : v & 0xFF;
}

void pit_write(struct vm *vm, u16 port, u8 v)
{
    struct vpit *p = &vm->pit;
    u64 now = vm_now(vm);
    if (port == 0x43) {
        int sc = v >> 6;
        if (sc == 3) {                                  /* read-back */
            for (int i = 0; i < 3; i++) {
                if (!(v & (2 << i)))
                    continue;
                struct pitch *c = &p->ch[i];
                if (!(v & 0x20))
                    pit_latch(c, pit_read_time(vm, c, now));
                if (!(v & 0x10) && !c->status_latched) {
                    c->status = (pit_output(c, now) ? 0x80 : 0) | (c->null_count ? 0x40 : 0) | (c->rw << 4) |
                                (c->mode << 1) | (c->bcd ? 1 : 0);
                    c->status_latched = true;
                }
            }
            return;
        }
        struct pitch *c = &p->ch[sc];
        int rw = (v >> 4) & 3;
        if (rw == 0) {
            pit_latch(c, pit_read_time(vm, c, now));
            return;
        }
        c->rw = rw;
        c->mode = (v >> 1) & 7;
        if (c->mode > 5)
            c->mode &= 3;
        c->bcd = v & 1;
        c->wmsb_next = false;
        c->rmsb_next = false;
        c->latched = false;
        c->null_count = true;
        c->pending = false;
        if (c->mode == 0)
            c->counting = false;        /* output goes low until a count arrives */
        return;
    }
    int n = port & 3;
    struct pitch *c = &p->ch[n];
    u32 val;
    if (c->rw == 1) {
        val = v;
    } else if (c->rw == 2) {
        val = (u32)v << 8;
    } else {
        if (!c->wmsb_next) {
            c->wlsb = v;
            c->wmsb_next = true;
            if (c->mode == 0)
                c->counting = false;
            return;
        }
        c->wmsb_next = false;
        val = c->wlsb | ((u32)v << 8);
    }
    if (val == 0)
        val = 65536;
    if (c->bcd && val != 65536) {
        u32 d = (val & 15) + ((val >> 4) & 15) * 10 + ((val >> 8) & 15) * 100 + ((val >> 12) & 15) * 1000;
        val = d ? d : 10000;
    }
    pit_settle(c, now);
    bool was_periodic = c->counting && (c->mode == 2 || c->mode == 3);
    if (n == 2 && was_periodic && c->gate && !c->null_count) {
        /* a new pitch for a playing note (Keen and Wolfenstein change it
         * every tick): the counter finishes its current half cycle (mode 3)
         * or period (mode 2) and goes on from there at the new count, so the
         * waveform has no glitch */
        u32 rel = c->reload;
        u64 rem;
        udiv64(now - c->start, rel, &rem);
        u64 cyc = now - rem;
        u32 h1 = (rel + 1) / 2;
        if (c->mode == 3 && rem < h1) {
            c->pend_at = cyc + h1;                      /* high half ends: the low half follows */
            c->pend_start = c->pend_at - (val + 1) / 2;
        } else {
            c->pend_at = cyc + rel;
            c->pend_start = c->pend_at;
        }
        c->pend_reload = val;
        c->pending = true;
        spk_event(vm);
        return;
    }
    c->pending = false;
    c->reload = val;
    if (n == 2 && !c->gate) {
        c->counting = false;
        c->null_count = false;
        spk_event(vm);
        return;
    }
    if (was_periodic && n == 0) {
        /* a new count takes effect at the end of the current period, but
         * games expect the new rate at once: restart cleanly */
        pit_start(c, now);
        p->irq0_last = now;
        p->irq0_backlog = 0;
    } else {
        pit_start(c, now);
        if (n == 0) {
            p->irq0_last = now;
            p->irq0_backlog = 0;
        }
    }
    if (n == 2)
        spk_event(vm);
}

static void pit_gate2(struct vm *vm, bool g)
{
    struct pitch *c = &vm->pit.ch[2];
    if (g == c->gate)
        return;
    u64 now = vm_now(vm);
    pit_settle(c, now);
    c->pending = false;
    c->gate = g;
    if (g)
        pit_start(c, now);              /* rising edge reloads in every mode we model */
    else if (c->mode != 0 && c->mode != 4)
        c->counting = false;
}

void pit_update(struct vm *vm)
{
    struct vpit *p = &vm->pit;
    struct pitch *c = &p->ch[0];
    if (!c->counting)
        return;
    u64 now = vm_now(vm);
    if (c->mode == 2 || c->mode == 3) {
        u64 period = c->reload;
        if (now >= p->irq0_last + period) {
            u64 n = udiv64(now - p->irq0_last, period, NULL);
            p->irq0_last += n * period;
            /* catch up on missed ticks (the machine stalled, or the program
             * sat with interrupts off), up to VM_CATCHUP_MS worth */
            u32 cap = (u32)MAX(4ull, udiv64(ms_to_pit(VM_CATCHUP_MS), period, NULL));
            u64 b = p->irq0_backlog + n;
            p->irq0_backlog = b > cap ? cap : (u32)b;
            if (n >= 3)
                p->irq0_caught_up += (u32)MIN(n, (u64)cap) - 1;
        }
    } else if (c->mode == 0 || c->mode == 4) {
        if (p->irq0_last != c->start && now >= c->start + c->reload) {
            p->irq0_last = c->start;
            p->irq0_backlog++;
        }
    }
    /* masked, or interrupts kept off, the line latches one request, as on
     * the hardware */
    pit_not_taken(vm, now);
    /* ticks owed after a stall go in at four times the rate, each after
     * the program's main line has run on a little, so it can see the
     * time between them (a loop waiting for the RTC second to change
     * stops at the right tick) */
    if (p->irq0_backlog && !(vm->pic[0].irr & 1) && !(vm->pic[0].isr & 1) &&
        (p->irq0_backlog == 1 || now - p->irq0_raised_at >= (u64)c->reload / 4)) {
        p->irq0_raised_at = now;
        p->irq0_backlog--;
        p->irq0_count++;
        vm_raise_irq(vm, 0);
    }
}

u64 pit_next_event(struct vm *vm)
{
    struct vpit *p = &vm->pit;
    struct pitch *c = &p->ch[0];
    u64 now = vm_now(vm);
    if (p->irq0_backlog > 1)
        return MAX(now, p->irq0_raised_at + c->reload / 4);
    if (p->irq0_backlog)
        return now;
    if (!c->counting)
        return now + ms_to_pit(100);
    if (c->mode == 2 || c->mode == 3)
        return p->irq0_last + c->reload;
    if ((c->mode == 0 || c->mode == 4) && p->irq0_last != c->start)
        return c->start + c->reload;
    return now + ms_to_pit(100);
}

/* The program's present: events it missed while its machine stalled are
 * delivered afterwards, faster than they fell due (timer ticks, block
 * interrupts, retraces), and until the last of them is in, the program is
 * that far in the past. Channel 0's count and the real-time clock read as
 * of then: a program that adds the count to the ticks its handler counted
 * (a game's time base) or counts ticks or retraces against the RTC sees one
 * consistent clock, wherever a stall falls. */
/* A program that keeps interrupts off (or IRQ 0 masked) for more than 2 ms
 * of its own time is not being held back, it is not taking the ticks: as on
 * the hardware it loses all but the one the PIC latches, and lives in the
 * present again (a loop timing itself on channel 0 with interrupts off must
 * see it move). Its own time: between two looks at it no more than 1 ms
 * counts, so a stall of the machine while a handler ran is not taken for
 * the program sitting with interrupts off. */
static bool pit_not_taken(struct vm *vm, u64 now)
{
    struct vpit *p = &vm->pit;
    if (vm->vif && !(vm->pic[0].imr & 1)) {
        p->noint_at = p->noint_time = 0;
        return false;
    }
    if (p->noint_at && now > p->noint_at)
        p->noint_time += MIN(now - p->noint_at, ms_to_pit(1));
    p->noint_at = now;
    if (p->noint_time < ms_to_pit(2))
        return false;
    if (p->irq0_backlog > 1)
        p->irq0_backlog = 1;
    return true;
}

static u64 pit_owed_lag(struct vm *vm, u64 now)
{
    struct vpit *p = &vm->pit;
    struct pitch *c = &p->ch[0];
    if (!c->counting || (c->mode != 2 && c->mode != 3) || !c->reload || pit_not_taken(vm, now))
        return 0;
    u64 period = c->reload;
    u64 last = p->irq0_last - (u64)p->irq0_backlog * period;     /* the last tick raised */
    u64 t = now;
    if (p->irq0_backlog)
        t = last + period;                                      /* the oldest owed */
    else if (now >= p->irq0_last + period)
        t = p->irq0_last + period;                              /* due, not raised yet */
    /* from one tick raised to the next the program's time runs at the
     * catch-up rate, so it is continuous: it never stands still for a
     * program timing something short (the OPL timers), and never jumps */
    if (p->irq0_raised_at > last && p->irq0_raised_at <= now) {
        u64 ramp = last + 4 * (now - p->irq0_raised_at);
        if (ramp < t)
            t = ramp;
    }
    if (t < c->start)
        t = c->start;
    return now > t ? now - t : 0;
}

u64 vm_timer_now(struct vm *vm, u64 now)
{
    return now - pit_owed_lag(vm, now);
}

u64 vm_owed_lag(struct vm *vm, u64 now)
{
    u64 lag = pit_owed_lag(vm, now);
    u64 l = sb_owed_lag(vm, now);
    if (l > lag)
        lag = l;
    l = vga_owed_lag(vm, now);
    if (l > lag)
        lag = l;
    u64 cap = ms_to_pit(VM_CATCHUP_MS);
    return lag > cap ? cap : lag;
}

/* ------------------------------------------------------------------ 8042 */
void kbd_init_vm(struct vm *vm)
{
    struct vkbd *k = &vm->kbd;
    memset(k, 0, sizeof *k);
    k->cmdbyte = 0x45;              /* IRQ1 on, system flag, set 1 translation */
    k->outport = 0xDD;              /* A20 off, reset line inactive */
    k->scanning = true;
    k->port61 = 0x00;
}

static void kbd_reply(struct vm *vm, u8 b)
{
    struct vkbd *k = &vm->kbd;
    if (k->rt - k->rh < sizeof k->reply)
        k->reply[k->rt++ % sizeof k->reply] = b;
}

#define KEY_MIN_HOLD 80     /* ms */
#define KEY_ISR_HOLD 200    /* ms, as VM_CATCHUP_MS */

/* The keyboard interrupt raised for the byte in the output buffer is still
 * being serviced: no new byte replaces it. A handler may read port 60h more
 * than once for one interrupt (QuickBASIC's runtime looks at the key for
 * ON KEY and then chains to the BIOS, which reads it again); on hardware the
 * next byte takes a millisecond of serial transfer and the BIOS shuts the
 * keyboard off first thing, but here the time between those two reads is the
 * host's: a trap, a stall of the whole machine. Taking the next byte then
 * hands the BIOS the following key and loses this one (two digits typed
 * quickly at Gorillas' "Angle:" gave only the second). The hold ends with
 * the EOI, or after KEY_ISR_HOLD for a handler that never sends one. */
static bool kbd_isr_hold(struct vm *vm, u64 now)
{
    struct vkbd *k = &vm->kbd;
    return (k->cmdbyte & 1) && (vm->pic[0].isr & 2) && now < k->loaded_at + ms_to_pit(KEY_ISR_HOLD);
}

void kbd_host_key(struct vm *vm, u8 scan)
{
    struct vkbd *k = &vm->kbd;
    u32 f = irq_save();
    if (k->qt - k->qh < sizeof k->q) {
        k->q[k->qt % sizeof k->q] = scan;
        k->qt++;
    }
    k->keys_in++;
    irq_restore(f);
    vm_wake(vm);
}

void kbd_update(struct vm *vm)
{
    struct vkbd *k = &vm->kbd;
    if (k->obf)
        return;
    u64 now = vm_now(vm);
    if (now < k->next_deliver)
        return;
    u8 b;
    if (k->rh != k->rt) {
        b = k->reply[k->rh++ % sizeof k->reply];
    } else {
        if (k->kbd_disabled || !k->scanning || (k->cmdbyte & 0x10))
            return;
        if (kbd_isr_hold(vm, now))
            return;
        u32 f = irq_save();
        if (k->qh == k->qt) {
            irq_restore(f);
            return;
        }
        b = k->q[k->qh % sizeof k->q];
        /* A key is held down at least KEY_MIN_HOLD: when the host is busy
         * (the window drawing a frame) a press and its release can reach the
         * queue together, and a program that samples its key table once a
         * frame (Lemmings' menus, most games' INT 9 handlers) would never see
         * the key down. The break code (and its E0 prefix) waits instead. */
        bool ext = b == 0xE0 && k->qt - k->qh >= 2;
        u8 key = ext ? k->q[(k->qh + 1) % sizeof k->q] : b;
        if (b != 0xE1 && (key & 0x80) && key != 0xE0 && key != 0xE1) {
            u64 due = k->made_at[(key & 0x7F) | (ext ? 0x80 : 0)] + ms_to_pit(KEY_MIN_HOLD);
            if (now < due) {
                irq_restore(f);
                k->next_deliver = due;
                return;
            }
        }
        k->qh++;
        irq_restore(f);
        k->loaded_at = now;
        if (b != 0xE0 && b != 0xE1 && !(b & 0x80))
            k->made_at[b | (k->last_in == 0xE0 ? 0x80 : 0)] = now;
        k->last_in = b;
        if (vm->trace_calls)
            vm_log(vm, "key %02x to the program", b);
    }
    k->obuf = b;
    k->obf = true;
    k->aux = false;
    if (k->cmdbyte & 1)
        vm_raise_irq(vm, 1);
}

u64 kbd_next_event(struct vm *vm)
{
    struct vkbd *k = &vm->kbd;
    if (k->obf || (k->rh == k->rt && k->qh == k->qt))
        return 0;
    if (k->rh == k->rt && kbd_isr_hold(vm, vm_now(vm))) {
        u64 end = k->loaded_at + ms_to_pit(KEY_ISR_HOLD);
        return end > k->next_deliver ? end : k->next_deliver;
    }
    return k->next_deliver;
}

static void kbd_output_port(struct vm *vm, u8 v)
{
    vm->kbd.outport = v;
    if (!(v & 1)) {
        vm_terminate(vm, 0, "the program reset the machine through the keyboard controller");
        return;
    }
    if (((v >> 1) & 1) != vm->a20)
        vm_set_a20(vm, (v >> 1) & 1);
}

static void kbd_command(struct vm *vm, u8 v)
{
    struct vkbd *k = &vm->kbd;
    if (k->pending60) {
        u8 c = k->pending60;
        k->pending60 = 0;
        if (c == 0xED)
            k->leds = v & 7;
        else if (c == 0xF0 && v == 0) {
            kbd_reply(vm, 0xFA);
            kbd_reply(vm, 0x41);
            return;
        }
        kbd_reply(vm, 0xFA);
        return;
    }
    switch (v) {
    case 0xED:
    case 0xF3:
    case 0xF0:
        k->pending60 = v;
        kbd_reply(vm, 0xFA);
        break;
    case 0xEE:
        kbd_reply(vm, 0xEE);
        break;
    case 0xF2:
        kbd_reply(vm, 0xFA);
        kbd_reply(vm, 0xAB);
        kbd_reply(vm, 0x41);
        break;
    case 0xF4:
        k->scanning = true;
        kbd_reply(vm, 0xFA);
        break;
    case 0xF5:
        k->scanning = false;
        kbd_reply(vm, 0xFA);
        break;
    case 0xFF:
        k->scanning = true;
        kbd_reply(vm, 0xFA);
        kbd_reply(vm, 0xAA);
        break;
    default:
        kbd_reply(vm, 0xFA);
        break;
    }
}

u8 kbd_read(struct vm *vm, u16 port)
{
    struct vkbd *k = &vm->kbd;
    if (port == 0x61) {
        u64 now = vm_now(vm);
        u8 v = k->port61 & 0x0F;
        if (udiv64(now, 18, NULL) & 1)          /* refresh request toggles every ~15 us */
            v |= 0x10;
        if (pit_out2(vm))
            v |= 0x20;
        return v;
    }
    if (port == 0x64) {
        kbd_update(vm);
        u8 st = 0x14 | (k->obf ? 1 : 0) | (k->aux && k->obf ? 0x20 : 0);
        if (k->pending64)
            st |= 0x08;
        return st;
    }
    /* 60h */
    kbd_update(vm);
    u8 v = k->obuf;
    if (k->obf) {
        k->obf = false;
        vm->pic[0].irr &= ~2;           /* the line drops when the buffer empties */
        k->next_deliver = vm_now(vm) + us_to_pit(700);
    }
    return v;
}

void kbd_write(struct vm *vm, u16 port, u8 v)
{
    struct vkbd *k = &vm->kbd;
    if (port == 0x61) {
        u8 old = k->port61;
        k->port61 = v;
        pit_gate2(vm, v & 1);
        spk_port61(vm, old, v);
        return;
    }
    if (port == 0x64) {
        k->pending64 = 0;
        switch (v) {
        case 0x20:
            kbd_reply(vm, k->cmdbyte);
            break;
        case 0x60:
        case 0xD1:
        case 0xD2:
        case 0xD3:
        case 0xD4:
            k->pending64 = v;
            break;
        case 0xA7:
            k->cmdbyte |= 0x20;
            break;
        case 0xA8:
            k->cmdbyte &= ~0x20;
            break;
        case 0xA9:
            kbd_reply(vm, 0x00);
            break;
        case 0xAA:
            kbd_reply(vm, 0x55);
            break;
        case 0xAB:
            kbd_reply(vm, 0x00);
            break;
        case 0xAD:
            k->kbd_disabled = true;
            k->cmdbyte |= 0x10;
            break;
        case 0xAE:
            k->kbd_disabled = false;
            k->cmdbyte &= ~0x10;
            break;
        case 0xC0:
            kbd_reply(vm, 0xBF);
            break;
        case 0xD0:
            kbd_reply(vm, (k->outport & ~2) | (vm->a20 ? 2 : 0));
            break;
        case 0xDD:
            vm_set_a20(vm, false);
            break;
        case 0xDF:
            vm_set_a20(vm, true);
            break;
        default:
            if (v >= 0xF0 && !(v & 1))
                vm_terminate(vm, 0, "the program reset the machine through the keyboard controller");
            break;
        }
        return;
    }
    /* 60h */
    u8 c = k->pending64;
    k->pending64 = 0;
    switch (c) {
    case 0x60:
        k->cmdbyte = v;
        k->kbd_disabled = (v & 0x10) != 0;
        break;
    case 0xD1:
        kbd_output_port(vm, v);
        break;
    case 0xD2:
        kbd_reply(vm, v);
        break;
    case 0xD3:
        break;
    case 0xD4:
        kbd_reply(vm, 0xFE);                /* no PS/2 mouse on the aux port: INT 33h is the mouse */
        break;
    default:
        kbd_command(vm, v);
        break;
    }
}

/* ------------------------------------------------------------------ CMOS */
static u8 bcd(struct vm *vm, u32 v)
{
    if (vm->cmos.ram[0x0B] & 4)
        return v;
    return ((v / 10) << 4) | (v % 10);
}

static u64 cmos_time_us(struct vm *vm)
{
    u64 t = time_us() - vm->rtc_base_us;
    u64 lag = udiv64(vm_owed_lag(vm, vm_now(vm)) * 1000000, PIT_HZ, NULL);
    t = t > lag ? t - lag : 0;
    if (t < vm->rtc_last_us)
        t = vm->rtc_last_us;
    vm->rtc_last_us = t;
    return t;
}

void cmos_init_vm(struct vm *vm)
{
    struct vcmos *c = &vm->cmos;
    memset(c, 0, sizeof *c);
    vm->rtc_base_us = time_us();
    vm->rtc_base_unix = time_unix();
    c->ram[0x0A] = 0x26;
    c->ram[0x0B] = 0x02;
    c->ram[0x0D] = 0x80;
    c->ram[0x10] = 0x00;                /* no floppy drives */
    c->ram[0x12] = 0xF0;
    c->ram[0x14] = 0x06;                /* FPU, VGA */
    c->ram[0x15] = 0x80;                /* 640 KB base memory */
    c->ram[0x16] = 0x02;
    c->ram[0x17] = 0x00;                /* 15 MB extended */
    c->ram[0x18] = 0x3C;
    c->ram[0x30] = 0x00;
    c->ram[0x31] = 0x3C;
    c->ram[0x32] = 0x20;
    u16 sum = 0;
    for (int i = 0x10; i <= 0x2D; i++)
        sum += c->ram[i];
    c->ram[0x2E] = sum >> 8;
    c->ram[0x2F] = sum & 0xFF;
    c->pie_last = vm_now(vm);
}

u8 cmos_read(struct vm *vm, u16 port)
{
    struct vcmos *c = &vm->cmos;
    if (port == 0x70)
        return 0xFF;
    u8 idx = c->index & 0x7F;
    if (idx <= 9 || idx == 0x32) {
        u64 us = cmos_time_us(vm);
        u64 frac;
        u64 secs = udiv64(us, 1000000, &frac);
        struct datetime dt;
        unix_to_datetime(vm->rtc_base_unix + secs + vm->dos.time_adjust_s, &dt);
        u32 hour = dt.hour;
        bool pm = false;
        if (!(c->ram[0x0B] & 2)) {
            pm = hour >= 12;
            hour %= 12;
            if (!hour)
                hour = 12;
        }
        switch (idx) {
        case 0: return bcd(vm, dt.second);
        case 2: return bcd(vm, dt.minute);
        case 4: return bcd(vm, hour) | (pm ? 0x80 : 0);
        case 6: return bcd(vm, dt.dow + 1);
        case 7: return bcd(vm, dt.day);
        case 8: return bcd(vm, dt.month);
        case 9: return bcd(vm, dt.year % 100);
        case 0x32: return bcd(vm, dt.year / 100);
        default: return c->ram[idx];
        }
    }
    if (idx == 0x0A) {
        u64 frac;
        udiv64(cmos_time_us(vm), 1000000, &frac);
        return (c->ram[0x0A] & 0x7F) | (frac >= 1000000 - 2228 ? 0x80 : 0);
    }
    if (idx == 0x0C) {
        cmos_update(vm);
        u8 v = c->rtc_flags;
        if (v & 0x70)
            v |= 0x80;
        c->rtc_flags = 0;
        vm->pic[1].irr &= ~1;
        return v;
    }
    return c->ram[idx];
}

void cmos_write(struct vm *vm, u16 port, u8 v)
{
    struct vcmos *c = &vm->cmos;
    if (port == 0x70) {
        c->index = v;
        c->nmi_masked = v & 0x80;
        return;
    }
    u8 idx = c->index & 0x7F;
    if (idx == 0x0C || idx == 0x0D)
        return;
    if (idx <= 9 || idx == 0x32)
        return;                         /* the guest may not set the host clock */
    if (idx == 0x0B && (v & 0x40) && !(c->ram[0x0B] & 0x40))
        c->pie_last = vm_now(vm);
    c->ram[idx] = v;
}

void cmos_update(struct vm *vm)
{
    struct vcmos *c = &vm->cmos;
    if (!(c->ram[0x0B] & 0x40))
        return;
    u32 rs = c->ram[0x0A] & 15;
    if (!rs)
        return;
    u32 hz = rs <= 2 ? (256 >> (rs - 1)) : (65536u >> rs);
    if (!hz)
        return;
    u64 period = PIT_HZ / hz;
    if (!period)
        period = 1;
    u64 now = vm_now(vm);
    if (now >= c->pie_last + period) {
        u64 n = udiv64(now - c->pie_last, period, NULL);
        if (n > 32)
            n = 1;
        c->pie_last = n == 1 && now - c->pie_last > period * 32 ? now : c->pie_last + n * period;
        c->rtc_flags |= 0x40;
        if (!(vm->pic[1].irr & 1) && !(vm->pic[1].isr & 1))
            vm_raise_irq(vm, 8);
    }
}

/* ------------------------------------------------------------------ 8237 */
void dma_init_vm(struct vm *vm)
{
    memset(&vm->dma, 0, sizeof vm->dma);
    for (int i = 0; i < 8; i++)
        vm->dma.ch[i].masked = true;
    vm->dma.ch[4].masked = false;       /* cascade */
}

static const u8 page_port_ch[16] = {
    /* 80h..8Fh -> channel (0xFF: plain storage) */
    0xFF, 2, 3, 1, 0xFF, 0xFF, 0xFF, 0, 0xFF, 6, 7, 5, 0xFF, 0xFF, 0xFF, 4,
};
static u8 page_extra[16];

u8 dma_read(struct vm *vm, u16 port)
{
    struct vdma *d = &vm->dma;
    if (port >= 0x80 && port <= 0x8F) {
        u8 ch = page_port_ch[port & 15];
        return ch == 0xFF ? page_extra[port & 15] : d->ch[ch].page;
    }
    int ctl = port >= 0xC0 ? 1 : 0;
    int reg = ctl ? (port - 0xC0) >> 1 : port;
    bool hi = d->ff[ctl];
    if ((reg < 8 && !hi) || reg == 8)
        sb_update(vm);                  /* the DSP moves the channel it is playing from */
    if (reg < 8) {
        /* the two halves of one 16-bit read come from the same moment, so a
         * reader never sees the address torn across a buffer wrap */
        struct dmach *c = &d->ch[ctl * 4 + (reg >> 1)];
        d->ff[ctl] = !hi;
        if (!hi) {
            c->rd_hold = (reg & 1) ? c->cur_count : c->cur_addr;
            return c->rd_hold & 0xFF;
        }
        return c->rd_hold >> 8;
    }
    if (reg == 8) {
        u8 s = d->status[ctl];
        d->status[ctl] &= 0xF0;
        return s;
    }
    if (reg == 13)
        return d->temp[ctl];
    return 0xFF;
}

void dma_write(struct vm *vm, u16 port, u8 v)
{
    struct vdma *d = &vm->dma;
    if (port >= 0x80 && port <= 0x8F) {
        u8 ch = page_port_ch[port & 15];
        if (ch == 0xFF)
            page_extra[port & 15] = v;
        else
            d->ch[ch].page = v;
        return;
    }
    int ctl = port >= 0xC0 ? 1 : 0;
    int reg = ctl ? (port - 0xC0) >> 1 : port;
    if (reg < 8) {
        struct dmach *c = &d->ch[ctl * 4 + (reg >> 1)];
        bool hi = d->ff[ctl];
        d->ff[ctl] = !hi;
        if (reg & 1) {
            c->base_count = hi ? (c->base_count & 0xFF) | (v << 8) : (c->base_count & 0xFF00) | v;
            c->cur_count = c->base_count;
        } else {
            c->base_addr = hi ? (c->base_addr & 0xFF) | (v << 8) : (c->base_addr & 0xFF00) | v;
            c->cur_addr = c->base_addr;
        }
        return;
    }
    switch (reg) {
    case 8:
        d->cmd[ctl] = v;
        break;
    case 9:
        d->ch[ctl * 4 + (v & 3)].request = (v & 4) != 0;
        break;
    case 10:
        d->ch[ctl * 4 + (v & 3)].masked = (v & 4) != 0;
        break;
    case 11:
        d->ch[ctl * 4 + (v & 3)].mode = v;
        break;
    case 12:
        d->ff[ctl] = false;
        break;
    case 13:
        d->ff[ctl] = false;
        d->status[ctl] = 0;
        for (int i = 0; i < 4; i++)
            d->ch[ctl * 4 + i].masked = true;
        break;
    case 14:
        for (int i = 0; i < 4; i++)
            d->ch[ctl * 4 + i].masked = false;
        break;
    case 15:
        for (int i = 0; i < 4; i++)
            d->ch[ctl * 4 + i].masked = (v >> i) & 1;
        break;
    }
}

u32 dma_remaining(struct vm *vm, int ch)
{
    struct dmach *c = &vm->dma.ch[ch];
    if (c->masked)
        return 0;
    u32 n = (u32)c->cur_count + 1;
    return ch >= 4 ? n * 2 : n;
}

/* the device side of a memory-to-device transfer: copy up to n bytes out
 * of guest memory, stepping the channel's address and count exactly as the
 * guest will read them back; auto-initialise or mask at terminal count */
u32 dma_transfer(struct vm *vm, int ch, u8 *buf, u32 n, bool *tc)
{
    struct dmach *c = &vm->dma.ch[ch];
    bool wide = ch >= 4;
    u32 done = 0;
    if (tc)
        *tc = false;
    while (done < n && !c->masked) {
        u32 lin;
        if (wide)
            lin = (((u32)c->page & 0xFE) << 16) | ((u32)c->cur_addr << 1);
        else
            lin = ((u32)c->page << 16) | c->cur_addr;
        bool down = (c->mode & 0x20) != 0;
        /* copy a run that stays inside the 64 K (128 K) block and the count */
        u32 unit = wide ? 2 : 1;
        u32 units = (u32)c->cur_count + 1;
        u32 room = down ? (u32)c->cur_addr + 1 : 0x10000 - c->cur_addr;
        if (room < units)
            units = room;
        u32 want = (n - done) / unit;
        if (!want)
            break;
        if (want < units)
            units = want;
        if (down) {
            for (u32 i = 0; i < units * unit; i++)
                buf[done + i] = vm_rd8(vm, lin - i);
        } else {
            vm_read(vm, lin, buf + done, units * unit);
        }
        done += units * unit;
        c->cur_addr += down ? -(s32)units : (s32)units;
        u32 cnt = c->cur_count;
        if (units > cnt) {
            /* terminal count */
            vm->dma.status[wide ? 1 : 0] |= 1 << (ch & 3);
            if (tc)
                *tc = true;
            if (c->mode & 0x10) {
                c->cur_addr = c->base_addr;
                c->cur_count = c->base_count;
            } else {
                c->cur_count = 0xFFFF;
                c->masked = true;
            }
            break;
        }
        c->cur_count = (u16)(cnt - units);
    }
    return done;
}

/* ------------------------------------------------------------------ MPU-401 */
static void midi_byte(struct vm *vm, u8 b)
{
    if (b >= 0xF8)
        return;                                 /* realtime */
    if (b == 0xF0) {
        vm->midi_sysex = true;
        return;
    }
    if (vm->midi_sysex) {
        if (b == 0xF7 || b >= 0x80)
            vm->midi_sysex = false;
        if (b < 0x80 || b == 0xF7)
            return;
    }
    if (b >= 0x80) {
        vm->midi_status = b;
        vm->midi_n = 0;
        return;
    }
    if (!vm->midi_status)
        return;
    u8 hi = vm->midi_status & 0xF0;
    u32 need = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
    if (vm->midi_status >= 0xF0)
        return;
    vm->midi_d[vm->midi_n++] = b;
    if (vm->midi_n >= need) {
        u32 msg = vm->midi_status | ((u32)vm->midi_d[0] << 8) | (need > 1 ? (u32)vm->midi_d[1] << 16 : 0);
        vm->midi_n = 0;
        if (!(vm->flags & VMF_NOSOUND))
            midi_short(msg);
    }
}

static u8 mpu_read(struct vm *vm, u16 port)
{
    if (port == 0x331)
        return vm->mpu_ack_pending ? 0x3F : 0xBF;    /* bit 7 clear = data ready, bit 6 clear = ready */
    if (vm->mpu_ack_pending) {
        vm->mpu_ack_pending = false;
        return vm->mpu_ack;
    }
    return 0xFE;
}

static void mpu_write(struct vm *vm, u16 port, u8 v)
{
    if (port == 0x331) {
        if (v == 0xFF) {
            vm->mpu_uart = false;
            vm->mpu_ack = 0xFE;
            vm->mpu_ack_pending = true;
        } else if (v == 0x3F) {
            vm->mpu_uart = true;
            vm->mpu_ack = 0xFE;
            vm->mpu_ack_pending = true;
        } else if (!vm->mpu_uart) {
            vm->mpu_ack = 0xFE;
            vm->mpu_ack_pending = true;
        }
        return;
    }
    midi_byte(vm, v);
}

/* ------------------------------------------------------------------ port dispatch */
static void unhandled(struct vm *vm, u16 port, bool wr, u8 v)
{
    if (vm->unhandled_ports < 24 && port != vm->last_bad_port) {
        vm->unhandled_ports++;
        vm->last_bad_port = port;
        vm_log(vm, "unhandled port %s %03x%s", wr ? "write" : "read", port, wr ? "" : " (returning FF)");
        (void)v;
    }
}

u8 vm_in(struct vm *vm, u16 port)
{
    if (port < 0x400)
        vm->in_count[port]++;
    if (port < 0x10 || (port >= 0x80 && port <= 0x8F) || (port >= 0xC0 && port <= 0xDF))
        return dma_read(vm, port);
    switch (port) {
    case 0x20: case 0x21: case 0xA0: case 0xA1:
        return pic_read(vm, port);
    case 0x40: case 0x41: case 0x42: case 0x43:
        return pit_read(vm, port);
    case 0x60: case 0x61: case 0x64:
        return kbd_read(vm, port);
    case 0x70: case 0x71:
        return cmos_read(vm, port);
    case 0x92:
        return (vm->port92 & ~2) | (vm->a20 ? 2 : 0);
    case 0xE9:
        return 0xE9;
    case 0x201:
        return gameport_read(vm);
    case 0x330: case 0x331:
        return mpu_read(vm, port);
    case 0x388: case 0x389: case 0x38A: case 0x38B:
        return opl_read(vm, port);
    default:
        break;
    }
    if (port >= 0x220 && port <= 0x22F)
        return sb_read(vm, port);
    if (port >= 0x3B0 && port <= 0x3DF)
        return vga_read_port(vm, port);
    if ((port >= 0x3F8 && port <= 0x3FF) || (port >= 0x2F8 && port <= 0x2FF) || (port >= 0x378 && port <= 0x37F) ||
        (port >= 0x278 && port <= 0x27F) || (port >= 0x3F0 && port <= 0x3F7) || (port >= 0x1F0 && port <= 0x1F7) ||
        (port >= 0x170 && port <= 0x177) || port == 0x3F6 || port == 0x376 || (port >= 0x200 && port <= 0x20F))
        return 0xFF;
    unhandled(vm, port, false, 0);
    return 0xFF;
}

void vm_out(struct vm *vm, u16 port, u8 v)
{
    vm->outs++;
    if (port < 0x400)
        vm->out_count[port]++;
    if (port < 0x10 || (port >= 0x81 && port <= 0x8F) || (port >= 0xC0 && port <= 0xDF)) {
        dma_write(vm, port, v);
        return;
    }
    switch (port) {
    case 0x20: case 0x21: case 0xA0: case 0xA1:
        pic_write(vm, port, v);
        return;
    case 0x40: case 0x41: case 0x42: case 0x43:
        pit_write(vm, port, v);
        return;
    case 0x60: case 0x61: case 0x64:
        kbd_write(vm, port, v);
        return;
    case 0x70: case 0x71:
        cmos_write(vm, port, v);
        return;
    case 0x80: case 0xED: case 0xEB:
        return;
    case 0x92:
        vm->port92 = v;
        if (((v >> 1) & 1) != vm->a20)
            vm_set_a20(vm, (v >> 1) & 1);
        if (v & 1)
            vm_terminate(vm, 0, "the program reset the machine through port 92h");
        return;
    case 0xE9:
        vm_debug_port(vm, v);
        return;
    case 0x201:
        gameport_write(vm);
        return;
    case 0x330: case 0x331:
        mpu_write(vm, port, v);
        return;
    case 0x388: case 0x389: case 0x38A: case 0x38B:
        opl_port_write(vm, port, v);
        return;
    default:
        break;
    }
    if (port >= 0x220 && port <= 0x22F) {
        sb_write(vm, port, v);
        return;
    }
    if (port >= 0x3B0 && port <= 0x3DF) {
        vga_write_port(vm, port, v);
        return;
    }
    if ((port >= 0x3F8 && port <= 0x3FF) || (port >= 0x2F8 && port <= 0x2FF) || (port >= 0x378 && port <= 0x37F) ||
        (port >= 0x278 && port <= 0x27F) || (port >= 0x3F0 && port <= 0x3F7) || (port >= 0x1F0 && port <= 0x1F7) ||
        (port >= 0x170 && port <= 0x177) || port == 0x3F6 || port == 0x376 || port == 0x201 ||
        (port >= 0x200 && port <= 0x20F))
        return;
    unhandled(vm, port, true, v);
}
