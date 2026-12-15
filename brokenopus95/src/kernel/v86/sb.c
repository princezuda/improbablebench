/*
 * Sound Blaster 16 (DSP 4.05 at 220h, IRQ 5, DMA 1 and 5), the AdLib/OPL
 * ports and the PC speaker.
 *
 * DMA playback follows the virtual clock: the number of bytes the DSP has
 * consumed is a function of the time since the transfer started, and the
 * 8237's address and count registers are set from it whenever the guest
 * looks, so a program that polls the DMA position sees it move smoothly.
 * Interrupts are raised when that position crosses a DSP block boundary.
 * The sample data itself is copied out of guest memory slightly ahead of
 * the play position (never past the end of the block being played, which
 * the program has already filled) and handed to the kernel mixer.
 *
 * FM register writes go straight to the kernel's OPL synthesizer; the two
 * OPL timers are modelled here so the classic AdLib detection works no
 * matter what the synthesizer reports.
 */
#include "vm.h"

#define SB_IRQ 5
#define LOOKAHEAD_MS 30

/* ------------------------------------------------------------------ output */
static void sb_stream(struct vm *vm, u32 rate, u32 ch, u32 bits)
{
    struct vsb *s = &vm->sb;
    if (vm->flags & VMF_NOSOUND)
        return;
    if (s->stream >= 0 && s->s_rate == rate && s->s_ch == ch && s->s_bits == bits)
        return;
    if (s->stream >= 0)
        snd_close(s->stream);
    s->stream = snd_open(rate, ch, bits);
    s->s_rate = rate;
    s->s_ch = ch;
    s->s_bits = bits;
}

static void sb_emit(struct vm *vm, u8 *buf, u32 n)
{
    struct vsb *s = &vm->sb;
    if (s->stream < 0 || !n)
        return;
    if (s->bits16) {
        if (!s->is_signed)
            for (u32 i = 0; i + 1 < n; i += 2)
                buf[i + 1] ^= 0x80;
    } else if (s->is_signed) {
        for (u32 i = 0; i < n; i++)
            buf[i] ^= 0x80;
    }
    snd_write(s->stream, buf, n, false);
    s->pushed_bytes += n;
}

void sb_pump(struct vm *vm);

/* ------------------------------------------------------------------ DMA model */
static struct sbxfer *X(struct vm *vm) { return &vm->sb.x; }

static u32 dsp_rate(struct vsb *s)
{
    u32 r = s->rate;
    if (s->rate_from_tc) {
        r = 1000000 / (256 - s->time_const);
        if (s->stereo)
            r /= 2;
    }
    if (r < 4000)
        r = 4000;
    if (r > 48000)
        r = 48000;
    return r;
}

static void dma_capture(struct vm *vm, struct sbxfer *x)
{
    struct dmach *c = &vm->dma.ch[x->dma_ch];
    bool wide = x->dma_ch >= 4;
    if (wide)
        x->dma_lin = (((u32)c->page & 0xFE) << 16) | ((u32)c->base_addr << 1);
    else
        x->dma_lin = ((u32)c->page << 16) | c->base_addr;
    x->dma_bytes = ((u32)c->base_count + 1) * (wide ? 2 : 1);
}

/* set the guest-visible DMA registers from the consumed byte count */
static void dma_reflect(struct vm *vm, struct sbxfer *x)
{
    struct dmach *c = &vm->dma.ch[x->dma_ch];
    if (x->silence || !x->dma_bytes)
        return;
    bool wide = x->dma_ch >= 4;
    u32 unit = wide ? 2 : 1;
    bool ai = (c->mode & 0x10) != 0;
    u64 pos = x->played;
    if (!ai && pos >= x->dma_bytes) {
        if (!c->masked) {
            c->masked = true;
            c->cur_count = 0xFFFF;
            c->cur_addr = c->base_addr + x->dma_bytes / unit;
            vm->dma.status[wide ? 1 : 0] |= 1 << (x->dma_ch & 3);
        }
        return;
    }
    u64 rem;
    udiv64(pos, x->dma_bytes, &rem);
    u32 units = (u32)rem / unit;
    if (ai && pos && !rem && units == 0) {
        /* sitting exactly on a wrap: TC just happened */
        vm->dma.status[wide ? 1 : 0] |= 1 << (x->dma_ch & 3);
    }
    c->cur_addr = c->base_addr + units;
    c->cur_count = (u16)(c->base_count - units);
}

static void sb_start(struct vm *vm, bool bits16, bool stereo, bool sgn, bool ai, u32 len_bytes, bool silence,
                     bool input)
{
    struct vsb *s = &vm->sb;
    struct sbxfer *x = X(vm);
    s->bits16 = bits16;
    s->stereo = stereo;
    s->is_signed = sgn;
    s->autoinit = ai;
    s->active = true;
    s->paused = false;
    s->exit_ai = false;
    s->block = len_bytes ? len_bytes : 1;
    memset(x, 0, sizeof *x);
    u64 now = vm_now(vm);
    x->start = now;
    if (s->end_valid && !input && now - s->end_raised < ms_to_pit(20) && s->end_raised >= s->end_at) {
        /* the next block of a sound played in single-cycle pieces, started
         * from the end-of-block interrupt (Wolfenstein's digitized sound):
         * the DSP would have started it as long after the end of the last
         * one as the program's handler took, not counting the time the
         * interrupt waited for us to notice the block had ended, nor more
         * than 100 us of the handler: the rest is this machine trapping its
         * port writes, which the one it emulates does in microseconds (on a
         * busy host it came to a percent of every block) */
        u64 handler = now - s->end_raised;
        x->start = s->end_at + MIN(handler, us_to_pit(100));
    }
    s->end_valid = false;
    x->block_end = s->block;
    x->silence = silence;
    x->dir_in = input;
    u8 dsel = s->mix[0x81];
    x->dma_ch = bits16 ? ((dsel & 0x20) ? 5 : (dsel & 0x40) ? 6 : (dsel & 0x80) ? 7 : 5)
                       : ((dsel & 1) ? 0 : (dsel & 2) ? 1 : (dsel & 8) ? 3 : 1);
    u32 rate = dsp_rate(s);
    u32 ch = stereo ? 2 : 1;
    x->byte_rate = rate * ch * (bits16 ? 2 : 1);
    if (!silence)
        dma_capture(vm, x);
    if (!input) {
        sb_stream(vm, rate, ch, bits16 ? 16 : 8);
        sb_pump(vm);                    /* queue the first data now, not at the next device tick */
    }
}

static int sb_irq_line(struct vsb *s)
{
    u8 sel = s->mix[0x80];
    int irq = (sel & 1) ? 2 : (sel & 2) ? 5 : (sel & 4) ? 7 : (sel & 8) ? 10 : SB_IRQ;
    return irq == 2 ? 9 : irq;
}

/* the end of a block, which fell due at `due`: its interrupt. One that falls
 * due while the program is still being given timer ticks it missed (its
 * machine stalled) waits until those ticks have caught up to it, so the two
 * reach the program in the order they happened: a handler stamping the
 * block with the timer (the tick count and channel 0) gets the block's own
 * time. One that falls due while the last has not been taken yet (the VM
 * thread was off the CPU for a whole block) follows it rather than merging
 * with it, up to VM_CATCHUP_MS worth, so a program counting block
 * interrupts keeps time. */
static void sb_irq(struct vm *vm, bool b16, u64 due)
{
    struct vsb *s = &vm->sb;
    if (b16)
        s->irq16 = true;
    else
        s->irq8 = true;
    s->irq_count++;
    int irq = sb_irq_line(s);
    struct vpic *p = &vm->pic[irq >> 3];
    u8 bit = 1 << (irq & 7);
    u64 now = vm_now(vm);
    if (s->irq_backlog || ((p->irr | p->isr) & bit) || vm_timer_now(vm, now) < due) {
        struct sbxfer *x = X(vm);
        u64 cap = x->byte_rate ? udiv64((u64)x->byte_rate * VM_CATCHUP_MS, 1000 * (u64)s->block, NULL) : 0;
        if (!s->irq_backlog)
            s->irq_due = due;
        if (s->irq_backlog < MAX(cap, 4ull))
            s->irq_backlog++;
        return;
    }
    s->irq_raised_at = now;
    vm_raise_irq(vm, irq);
}

/* advance the transfer to the current virtual time */
static void sb_advance(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    struct sbxfer *x = X(vm);
    if (!s->active || s->paused || !x->byte_rate)
        return;
    u64 now = vm_now(vm);
    if (now <= x->start)
        return;
    u64 due = udiv64((now - x->start) * x->byte_rate, PIT_HZ, NULL);
    struct dmach *c = &vm->dma.ch[x->dma_ch];
    if (!x->silence && c->masked && !(c->mode & 0x10) && x->played >= x->dma_bytes)
        return;                             /* DMA ran dry: the DSP stalls */
    while (s->active && x->played < due) {
        u64 target = MIN(due, x->block_end);
        if (!x->silence && !(c->mode & 0x10) && target > x->dma_bytes)
            target = MAX(x->dma_bytes, x->played);
        if (target <= x->played)
            break;
        x->played = target;
        if (x->played >= x->block_end) {
            bool b16 = s->bits16;
            if (!s->autoinit || s->exit_ai) {
                s->active = false;
                s->end_at = x->start + udiv64(x->block_end * PIT_HZ, x->byte_rate, NULL);
                s->end_raised = now;
                s->end_valid = !s->autoinit;
                dma_reflect(vm, x);
                sb_irq(vm, b16, s->end_at);
                break;
            }
            u64 end = x->start + udiv64(x->block_end * PIT_HZ, x->byte_rate, NULL);
            x->block_end += s->block;
            if (!x->silence && (c->mode & 0x10) && x->played % x->dma_bytes == 0)
                dma_capture(vm, x);
            sb_irq(vm, b16, end);
        }
    }
    dma_reflect(vm, x);
}

/* how long ago the oldest block interrupt still owed to the program fell due */
u64 sb_owed_lag(struct vm *vm, u64 now)
{
    struct vsb *s = &vm->sb;
    struct sbxfer *x = X(vm);
    int irq = sb_irq_line(s);
    if (!s->irq_backlog || !x->byte_rate || (vm->pic[irq >> 3].imr & (1 << (irq & 7))))
        return 0;
    return now > s->irq_due ? now - s->irq_due : 0;
}

void sb_update(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    if (s->active && !s->paused)
        sb_advance(vm);
    if (s->irq_backlog) {
        int irq = sb_irq_line(s);
        struct vpic *p = &vm->pic[irq >> 3];
        u8 bit = 1 << (irq & 7);
        struct sbxfer *x = X(vm);
        u64 now = vm_now(vm);
        u64 len = x->byte_rate ? udiv64((u64)s->block * PIT_HZ, x->byte_rate, NULL) : 0;
        if (!((p->irr | p->isr) & bit) && now - s->irq_raised_at >= len / 4 && vm_timer_now(vm, now) >= s->irq_due) {
            s->irq_backlog--;
            s->irq_due += len;
            s->irq_raised_at = now;
            if (s->end_valid)
                s->end_raised = now;    /* the single-cycle end: noticed now */
            vm_raise_irq(vm, irq);
        }
    }
}

u64 sb_next_event(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    struct sbxfer *x = X(vm);
    if (s->irq_backlog && x->byte_rate)
        return s->irq_raised_at + udiv64((u64)s->block * PIT_HZ, 4 * (u64)x->byte_rate, NULL);
    if (!s->active || s->paused || !x->byte_rate)
        return 0;
    u64 left = x->block_end > x->played ? x->block_end - x->played : 0;
    u64 t = x->start + udiv64((x->played + left) * PIT_HZ, x->byte_rate, NULL);
    return t;
}

/* device thread: copy sample data to the mixer, up to the lookahead */
void sb_pump(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    struct sbxfer *x = X(vm);
    sb_advance(vm);
    if (!x->byte_rate || x->dir_in)
        return;
    u64 limit = x->played + (u64)x->byte_rate * LOOKAHEAD_MS / 1000;
    if (s->active)
        limit = MIN(limit, x->block_end);
    else
        limit = MIN(limit, x->played);
    if (limit <= x->fetched)
        return;
    if (x->fetched + x->byte_rate < x->played)
        x->fetched = x->played;             /* fell far behind: skip rather than lag */
    u8 *buf = s->pbuf;                  /* per VM: two VMs pump at once */
    u32 align = (s->bits16 ? 2 : 1) * (s->stereo ? 2 : 1);
    while (x->fetched < limit) {
        u32 n = (u32)MIN(limit - x->fetched, (u64)sizeof s->pbuf);
        n -= n % align;
        if (!n)
            break;
        if (x->silence || !x->dma_bytes) {
            memset(buf, s->bits16 ? 0 : 0x80, n);
            if (s->bits16)
                s->is_signed = true;
        } else {
            u64 rem;
            udiv64(x->fetched, x->dma_bytes, &rem);
            u32 off = (u32)rem;
            if (n > x->dma_bytes - off)
                n = x->dma_bytes - off;
            vm_read(vm, x->dma_lin + off, buf, n);
        }
        x->fetched += n;
        sb_emit(vm, buf, n);
    }
}

/* ------------------------------------------------------------------ DSP */
static void out_put(struct vsb *s, u8 b)
{
    if (s->out_n < sizeof s->out)
        s->out[(s->out_h + s->out_n++) % sizeof s->out] = b;
}

static void dsp_reset(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    s->active = false;
    s->paused = false;
    s->cmd = 0;
    s->have = 0;
    s->out_n = 0;
    s->speaker = false;
    s->rate_from_tc = true;
    s->time_const = 0xD2;
    s->irq8 = s->irq16 = false;
    s->irq_backlog = 0;
    s->midi_uart = 0;
    out_put(s, 0xAA);
}

static u32 cmd_args(u8 c)
{
    switch (c) {
    case 0x10: case 0x38: case 0x40: case 0xE0: case 0xE2: case 0xE4:
        return 1;
    case 0x14: case 0x16: case 0x17: case 0x24: case 0x41: case 0x42: case 0x48: case 0x74: case 0x75:
    case 0x76: case 0x77: case 0x80: case 0x91: case 0x99:
        return 2;
    default:
        if (c >= 0xB0 && c <= 0xCF)
            return 3;
        return 0;
    }
}

static void dac_direct(struct vm *vm, u8 v)
{
    /* sample-and-hold into a 22050 Hz stream */
    struct vsb *s = &vm->sb;
    u64 now = vm_now(vm);
    if (vm->flags & VMF_NOSOUND)
        return;
    bool fresh = false;
    if (s->stream < 0 || s->s_rate != 22050 || s->s_bits != 8 || s->s_ch != 1) {
        sb_stream(vm, 22050, 1, 8);
        s->dac_time = now;
        fresh = true;
    }
    u64 el = now - s->dac_time;
    u32 n = (u32)udiv64(el * 22050, PIT_HZ, NULL);
    if (n > 2205) {
        n = 1;                              /* a long gap: start fresh */
        fresh = true;
    }
    if (fresh && s->stream >= 0) {
        /* as for the speaker: samples arrive in real time, so keep a little
         * queued ahead of the mixer */
        u8 pre[662];
        memset(pre, s->dac_last, sizeof pre);
        snd_write(s->stream, pre, sizeof pre, false);
    }
    if (n) {
        u8 buf[256];
        while (n) {
            u32 k = MIN(n, (u32)sizeof buf);
            memset(buf, s->dac_last, k);
            snd_write(s->stream, buf, k, false);
            n -= k;
        }
        s->dac_time = now;
    }
    s->dac_last = v;
}

static void dsp_command(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    u8 c = s->cmd;
    u8 *a = s->args;
    u32 len;
    switch (c) {
    case 0x10:
        dac_direct(vm, a[0]);
        break;
    case 0x14:                                          /* 8-bit single cycle */
    case 0x91:
        len = (a[0] | (a[1] << 8)) + 1;
        sb_start(vm, false, (s->mix[0x0E] & 2) != 0, false, false, len, false, false);
        break;
    case 0x16: case 0x17: case 0x74: case 0x75: case 0x76: case 0x77:
        len = (a[0] | (a[1] << 8)) + 1;                 /* ADPCM: timed as 8-bit */
        sb_start(vm, false, false, false, false, len, true, false);
        break;
    case 0x1C:                                          /* 8-bit auto-init */
    case 0x90:
        sb_start(vm, false, (s->mix[0x0E] & 2) != 0, false, true, s->block ? s->block : 0x800, false, false);
        break;
    case 0x20:
        out_put(s, 0x80);
        break;
    case 0x24:                                          /* recording: silence */
    case 0x99:
        len = (a[0] | (a[1] << 8)) + 1;
        sb_start(vm, false, false, false, false, len, false, true);
        break;
    case 0x2C:
    case 0x98:
        sb_start(vm, false, false, false, true, s->block ? s->block : 0x800, false, true);
        break;
    case 0x38:
        break;
    case 0x40:
        s->time_const = a[0];
        s->rate_from_tc = true;
        break;
    case 0x41:
    case 0x42:
        s->rate = (a[0] << 8) | a[1];
        s->rate_from_tc = false;
        break;
    case 0x45:
    case 0x47:
        if (s->autoinit)
            s->exit_ai = false;
        break;
    case 0x48:
        s->block = (a[0] | (a[1] << 8)) + 1;
        break;
    case 0x80:
        len = (a[0] | (a[1] << 8)) + 1;
        sb_start(vm, false, false, false, false, len, true, false);
        break;
    case 0xD0:
    case 0xD5:
        if (s->active && !s->paused) {
            sb_advance(vm);
            s->paused = true;
            X(vm)->paused_at = vm_now(vm);
        }
        break;
    case 0xD4:
    case 0xD6:
        if (s->active && s->paused) {
            s->paused = false;
            X(vm)->start += vm_now(vm) - X(vm)->paused_at;
        }
        break;
    case 0xD1:
        s->speaker = true;
        break;
    case 0xD3:
        s->speaker = false;
        break;
    case 0xD8:
        out_put(s, s->speaker ? 0xFF : 0x00);
        break;
    case 0xD9:
    case 0xDA:
        s->exit_ai = true;
        break;
    case 0xE0:
        out_put(s, ~a[0]);
        break;
    case 0xE1:
        out_put(s, 4);
        out_put(s, 5);
        break;
    case 0xE3:
        out_put(s, 0);
        break;
    case 0xE4:
        s->test_reg = a[0];
        break;
    case 0xE8:
        out_put(s, s->test_reg);
        break;
    case 0xF2:
        sb_irq(vm, false, vm_now(vm));
        break;
    case 0xF3:
        sb_irq(vm, true, vm_now(vm));
        break;
    case 0xF8:
        out_put(s, 0);
        break;
    default:
        if (c >= 0xB0 && c <= 0xCF) {
            bool b16 = c < 0xC0;
            bool ai = (c & 4) != 0;
            bool in = (c & 8) != 0;
            u8 mode = a[0];
            len = (a[1] | (a[2] << 8)) + 1;
            sb_start(vm, b16, (mode & 0x20) != 0, (mode & 0x10) != 0, ai, len * (b16 ? 2 : 1), false, in);
        }
        break;
    }
}

static void dsp_write(struct vm *vm, u8 v)
{
    struct vsb *s = &vm->sb;
    if (!s->cmd) {
        s->cmd = v;
        s->have = 0;
        s->nargs = cmd_args(v);
        if (s->nargs == 0) {
            dsp_command(vm);
            s->cmd = 0;
        }
        return;
    }
    s->args[s->have++] = v;
    if (s->have >= s->nargs) {
        dsp_command(vm);
        s->cmd = 0;
    }
}

/* ------------------------------------------------------------------ OPL */
/* The OPL timers run in the program's present (vm_timer_now), as the timer
 * ticks it counts do: a program timing one against the other (Keen's AdLib
 * detection and timer check) finds them agreeing even while ticks it missed
 * in a stall are being caught up. The host's OPL is not asked: its timers
 * run on the host's clock. */
static u8 opl_timer_status(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    u64 now = vm_timer_now(vm, vm_now(vm));
    if ((s->opl_ctrl & 1) && !(s->opl_ctrl & 0x40)) {
        u64 period = us_to_pit(80) * (256 - s->opl_t1);
        if (now >= s->opl_t1_start && now - s->opl_t1_start >= period)
            s->opl_flags |= 0x40;
    }
    if ((s->opl_ctrl & 2) && !(s->opl_ctrl & 0x20)) {
        u64 period = us_to_pit(320) * (256 - s->opl_t2);
        if (now >= s->opl_t2_start && now - s->opl_t2_start >= period)
            s->opl_flags |= 0x20;
    }
    u8 st = s->opl_flags;
    if (st & 0x60)
        st |= 0x80;
    return st;
}

u8 opl_read(struct vm *vm, u16 port)
{
    if (port & 1)
        return 0xFF;
    return opl_timer_status(vm);
}

static void opl_data(struct vm *vm, int bank, u8 v)
{
    struct vsb *s = &vm->sb;
    u8 reg = s->opl_addr[bank];
    if (bank == 0) {
        if (reg == 2)
            s->opl_t1 = v;
        else if (reg == 3)
            s->opl_t2 = v;
        else if (reg == 4) {
            if (v & 0x80) {
                s->opl_flags = 0;
            } else {
                u64 now = vm_timer_now(vm, vm_now(vm));
                if ((v & 1) && !(s->opl_ctrl & 1))
                    s->opl_t1_start = now;
                if ((v & 2) && !(s->opl_ctrl & 2))
                    s->opl_t2_start = now;
                s->opl_ctrl = v;
                s->opl_flags &= ~(v & 0x60);
            }
        }
    }
    s->opl_used = true;
    if (!(vm->flags & VMF_NOSOUND))
        opl_write(((u32)bank << 8) | reg, v);
}

void opl_port_write(struct vm *vm, u16 port, u8 v)
{
    int bank = (port & 2) ? 1 : 0;
    if (!(port & 1))
        vm->sb.opl_addr[bank] = v;
    else
        opl_data(vm, bank, v);
}

/* ------------------------------------------------------------------ ports */
void sb_init_vm(struct vm *vm)
{
    struct vsb *s = &vm->sb;
    memset(s, 0, sizeof *s);
    s->stream = -1;
    s->rate = 22050;
    s->rate_from_tc = true;
    s->time_const = 0xD2;
    s->block = 0x800;
    s->mix[0x80] = 0x02;                /* IRQ 5 */
    s->mix[0x81] = 0x22;                /* DMA 1 and 5 */
    s->mix[0x22] = s->mix[0x04] = s->mix[0x26] = 0xCC;
    s->mix[0x30] = s->mix[0x31] = s->mix[0x32] = s->mix[0x33] = 0xF8;
    s->mix[0x34] = s->mix[0x35] = 0xF8;
    s->dac_last = 0x80;
}

void sb_close_vm(struct vm *vm)
{
    if (vm->sb.stream >= 0)
        snd_close(vm->sb.stream);
    vm->sb.stream = -1;
    if (vm->spk.stream >= 0)
        snd_close(vm->spk.stream);
    vm->spk.stream = -1;
    if (vm->sb.opl_used && !(vm->flags & VMF_NOSOUND))
        opl_reset();
}

u8 sb_read(struct vm *vm, u16 port)
{
    struct vsb *s = &vm->sb;
    switch (port & 0xF) {
    case 0x0: case 0x8:
        return opl_read(vm, 0x388);
    case 0x2:
        return opl_read(vm, 0x38A);
    case 0x5:
        if (s->mix_idx == 0x82)
            return (s->irq8 ? 1 : 0) | (s->irq16 ? 2 : 0);
        return s->mix[s->mix_idx];
    case 0xA: {
        if (!s->out_n)
            return s->out[(s->out_h + sizeof s->out - 1) % sizeof s->out];
        u8 v = s->out[s->out_h];
        s->out_h = (s->out_h + 1) % sizeof s->out;
        s->out_n--;
        return v;
    }
    case 0xC:
        return 0x7F;                    /* always ready for a command */
    case 0xE:
        s->irq8 = false;
        return s->out_n ? 0xFF : 0x7F;
    case 0xF:
        s->irq16 = false;
        return 0xFF;
    default:
        return 0xFF;
    }
}

void sb_write(struct vm *vm, u16 port, u8 v)
{
    struct vsb *s = &vm->sb;
    switch (port & 0xF) {
    case 0x0: case 0x1: case 0x8: case 0x9:
        opl_port_write(vm, (port & 1) ? 0x389 : 0x388, v);
        break;
    case 0x2: case 0x3:
        opl_port_write(vm, (port & 1) ? 0x38B : 0x38A, v);
        break;
    case 0x4:
        s->mix_idx = v;
        break;
    case 0x5:
        if (s->mix_idx == 0x00) {
            u8 irq = s->mix[0x80], dma = s->mix[0x81];
            memset(s->mix, 0, sizeof s->mix);
            s->mix[0x80] = irq;
            s->mix[0x81] = dma;
            s->mix[0x22] = s->mix[0x04] = s->mix[0x26] = 0xCC;
        } else if (s->mix_idx != 0x82) {
            s->mix[s->mix_idx] = v;
        }
        break;
    case 0x6:
        if (v & 1) {
            s->in_reset = true;
        } else if (s->in_reset) {
            s->in_reset = false;
            dsp_reset(vm);
        }
        break;
    case 0xC:
        dsp_write(vm, v);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ PC speaker */
#define SPK_RATE 22050
#define SPK_PREFILL (SPK_RATE * 30 / 1000)     /* 30 ms */

static void spk_snap(struct vm *vm, struct spkev *e)
{
    struct pitch *c = &vm->pit.ch[2];
    e->t = vm_now(vm);
    e->bits = vm->kbd.port61 & 3;
    e->mode = c->mode;
    e->counting = c->counting;
    e->reload = c->reload;
    e->start = c->start;
    e->pending = c->pending;
    e->pend_reload = c->pend_reload;
    e->pend_at = c->pend_at;
    e->pend_start = c->pend_start;
}

void spk_init_vm(struct vm *vm)
{
    memset(&vm->spk, 0, sizeof vm->spk);
    vm->spk.stream = -1;
    vm->spk.last = vm_now(vm);
}

/* the speaker's inputs changed (port 61h, or a count written to channel 2):
 * record them with the time, so the audio rendered later for this moment
 * uses what was in force then */
void spk_event(struct vm *vm)
{
    struct vspk *k = &vm->spk;
    if (k->rt - k->rh < 256) {
        spk_snap(vm, &k->ring[k->rt & 255]);
        k->rt++;
    }
}

void spk_port61(struct vm *vm, u8 old, u8 nv)
{
    struct vspk *k = &vm->spk;
    if ((old ^ nv) & 3)
        spk_event(vm);
    if (nv & 2)
        k->active = true;
}

static u8 spk_level(const struct spkev *e, u64 t)
{
    if (!(e->bits & 2))
        return 0;
    if (!(e->bits & 1))
        return 1;                       /* gate low: channel 2 output held high */
    if (!e->counting)
        return 1;
    u32 rel = e->reload;
    u64 st = e->start;
    if (e->pending && t >= e->pend_at) {
        rel = e->pend_reload;
        st = e->pend_start;
    }
    if (t < st)
        return 1;
    u64 el = t - st;
    if ((e->mode & 3) == 3) {
        u64 rem;
        udiv64(el, rel, &rem);
        return rem < (rel + 1) / 2;
    }
    if ((e->mode & 3) == 2) {
        u64 rem;
        udiv64(el, rel, &rem);
        return rem != (u64)(rel - 1);
    }
    return el >= rel;
}

/* device thread: render the speaker from the last pump up to now */
void spk_pump(struct vm *vm)
{
    struct vspk *k = &vm->spk;
    u64 now = vm_now(vm);
    if (!k->active) {
        k->primed = false;
        k->last = now;
        if (k->rh != k->rt)
            k->cur = k->ring[(k->rt - 1) & 255];
        k->rh = k->rt;
        return;
    }
    if (vm->flags & VMF_NOSOUND) {
        k->active = false;
        return;
    }
    if (k->stream < 0)
        k->stream = snd_open(SPK_RATE, 1, 8);
    if (now - k->last > ms_to_pit(200))
        k->last = now - ms_to_pit(20);
    if (!k->primed && k->stream >= 0) {
        /* the speaker is rendered up to "now" and no further (what the
         * program does next is not known yet), while the mixer reads ahead:
         * start a burst of sound with a little silence queued, so the
         * stream never runs dry in the middle and drops out */
        memset(k->pbuf, 0x80, SPK_PREFILL);
        snd_write(k->stream, k->pbuf, SPK_PREFILL, false);
        k->primed = true;
    }
    /* one sample every PIT_HZ / SPK_RATE = 54.11 counts: the fraction is
     * carried, or every pitch would come out 0.2% flat */
    const u64 step = PIT_HZ / SPK_RATE;
    const u32 rem = PIT_HZ % SPK_RATE;
    u8 *buf = k->pbuf;
    u32 n = 0;
    for (u64 t = k->last; t + step <= now && n < sizeof k->pbuf;) {
        while (k->rh != k->rt && k->ring[k->rh & 255].t <= t) {
            k->cur = k->ring[k->rh & 255];
            k->rh++;
        }
        const struct spkev *e = &k->cur;
        u32 rel = e->pending && t >= e->pend_at ? e->pend_reload : e->reload;
        u32 v;
        if ((e->bits & 3) == 3 && e->counting && (e->mode & 3) == 3 && rel && PIT_HZ / rel > SPK_RATE / 2) {
            v = 0x80;                   /* above Nyquist: inaudible, average it out */
        } else {
            /* average four sub-samples to soften aliasing */
            u32 hi = 0;
            for (int j = 0; j < 4; j++)
                hi += spk_level(e, t + j * step / 4);
            v = 0x80 - 40 + hi * 20;
        }
        buf[n++] = (u8)v;
        t += step;
        k->frac += rem;
        if (k->frac >= SPK_RATE) {
            k->frac -= SPK_RATE;
            t++;
        }
        k->last = t;
    }
    if (n && k->stream >= 0)
        snd_write(k->stream, buf, n, false);
    if (!(vm->kbd.port61 & 2) && k->rh == k->rt) {
        if (++k->idle_ms > 50)
            k->active = false;
    } else {
        k->idle_ms = 0;
    }
}
