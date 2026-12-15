#include "kernel.h"
#include "infsys.h"

/* Timekeeping. The clock is the TSC, not a count of timer interrupts: an
 * emulator (or an SMI, or a long cli section) can coalesce PIT interrupts,
 * and every lost one made the millisecond clock fall behind real time
 * (timeGetTime ran about 0.6% slow under QEMU). The PIT interrupt still
 * drives the scheduler, but each one sets `ticks` from the TSC.
 *
 * The TSC rate is first measured against PIT channel 2 over 10 ms, which is
 * good to a fraction of a percent at best, then refined against the CMOS
 * clock's once-a-second update interrupt: after n seconds the error is the
 * interrupt latency jitter divided by n. Each refinement rebases the clock
 * (time carries on from where it was at the old rate), so it never steps. */
volatile u64 ticks;
static u64 tsc_base, us_base;           /* time_us() = us_base + (rdtsc - tsc_base) / rate */
/* odd while the three are being changed (the RTC refinement): readers take a
 * consistent copy without turning interrupts off, so reading the clock (every
 * QueryPerformanceCounter, every DOS machine's port read) never holds an
 * interrupt off */
static volatile u32 clock_seq;

static u64 clock_read_us(void)
{
    u64 tb, ub, hz, tsc;
    u32 q;
    do {
        q = clock_seq;
        __asm__ volatile("" ::: "memory");
        tb = tsc_base;
        ub = us_base;
        hz = cpu.tsc_hz;
        tsc = rdtsc();                  /* inside: a TSC read before a rebase is older than its base */
        __asm__ volatile("" ::: "memory");
    } while ((q & 1) || q != clock_seq);
    u64 d = tsc - tb, rem;
    u64 sec = udiv64(d, hz, &rem);
    return ub + sec * 1000000ull + udiv64(rem * 1000000ull, hz, NULL);
}
static u64 tsc_hz_initial;
static struct datetime boot_dt;
static u64 boot_unix;
static u64 boot_ms;

static u64 tsc_to_us_locked(u64 tsc)
{
    u64 d = tsc - tsc_base, rem;
    u64 sec = udiv64(d, cpu.tsc_hz, &rem);
    return us_base + sec * 1000000ull + udiv64(rem * 1000000ull, cpu.tsc_hz, NULL);
}

/* `ticks` advances on the interrupt, so a millisecond boundary of the clock
 * is the moment a sleeper is woken (a wait of n ms lasts n to n+1 ms), by
 * the number of milliseconds the TSC says passed (interrupts that never
 * came are made up), and is kept within a millisecond of the TSC's time
 * (the PIT's 1193-count period is 0.99985 ms: alone it would run ahead) */
static u64 last_irq_us;

/* ------------------------------------------------------------------ stalls */
/* Under an emulator the host can stop the whole guest for tens of
 * milliseconds (other emulators on the machine, a host out of CPU quota),
 * and the timer interrupt then comes late, and with it every wakeup. Each
 * late tick (over 2 ms after the one before) is kept with the window it
 * covers, from when it was due to when it came, and judged the host's only
 * when nothing in the guest can have held it off. The guest holds an
 * interrupt off only with interrupts disabled, and a pending interrupt is
 * taken the moment they are enabled again; so the state the interrupt
 * found the CPU in says it all:
 *  - halted in the idle loop, or in user or DOS code it did not just
 *    return to: interrupts were on, and had been since before the tick
 *    came due or for longer than it takes to notice one;
 *  - kernel code with interrupts on since before the tick came due, or
 *    after less than 250 us off (irq_save, irq_restore, every interrupt
 *    entry and every return to user code note when they go off and on):
 *    the same, give or take those 250 us;
 * and in either case no other interrupt's handler or kernel exception
 * (which run with interrupts off) took over 250 us meanwhile. Anything else
 * is counted against the system. SYS_TIMER_STALLS reports both for a
 * window, which is how a timing test tells a host that stopped the machine
 * from the system's own lateness. */
#define NSTALLS 4096                    /* a few seconds of late ticks on a busy host */
static struct stall {
    u64 from_us, to_us;
    bool host;
} stalls[NSTALLS];
static u32 nstalls;
static u64 stall_host_us;
static u32 stall_host_n, stall_host_max, stall_other_n, stall_other_max;
static u64 last_irq_tsc, busy_at_last_irq;
u64 idle_hlt_tsc;
u64 irq_busy_tsc;
u64 ifoff_tsc, ifon_tsc, irq_prev_ifoff;
int ifoff_track;
extern struct regs *irq_frame;
static u64 stall_log_at;
static u32 stall_log_n, stall_log_max;

static bool stall_cleared(u64 due_tsc, u64 tsc)
{
    struct regs *r = irq_frame;
    u64 us250 = udiv64(cpu.tsc_hz, 4000, NULL);
    if (!r || !(r->eflags & EFLAGS_IF))
        return false;
    if (irq_busy_tsc - busy_at_last_irq > us250)
        return false;                   /* other handlers took over 250 us of the window */
    if ((r->eflags & EFLAGS_VM) || (r->cs & 3) == 3) {
        /* on since the return to this code: before the tick was due, or
         * long enough before the interrupt that it was not waiting for it,
         * or after only a moment off */
        u64 since = current ? current->user_since : 0;
        return since && (since <= due_tsc || tsc - since > us250 || since - irq_prev_ifoff < us250);
    }
    if (current == idle_thread && r->eip > KERNEL_VBASE && *(u8 *)(r->eip - 1) == 0xF4)
        return true;                    /* halted with interrupts on */
    if (ifon_tsc >= irq_prev_ifoff)     /* on since ifon_tsc, after being off since irq_prev_ifoff */
        return ifon_tsc <= due_tsc || ifon_tsc - irq_prev_ifoff < us250;
    return tsc - irq_prev_ifoff < us250; /* turned on some other way (an IRET): only a moment off */
}

static void stall_note(u64 now, u64 tsc)
{
    if (!last_irq_us || now - last_irq_us <= 2000)
        return;
    bool host = stall_cleared(last_irq_tsc + udiv64(cpu.tsc_hz, 1000, NULL), tsc);
    struct stall *st = &stalls[nstalls++ % NSTALLS];
    st->from_us = last_irq_us + 1000;
    st->to_us = now;
    st->host = host;
    u32 len = (u32)(now - st->from_us);
    if (host) {
        stall_host_n++;
        stall_host_us += len;
        if (len > stall_host_max)
            stall_host_max = len;
    } else {
        stall_other_n++;
        if (len > stall_other_max)
            stall_other_max = len;
    }
    /* the log gets one line a second at most, for stalls of 20 ms and more */
    if (len >= 20000) {
        stall_log_n++;
        if (len > stall_log_max)
            stall_log_max = len;
        if (now - stall_log_at >= 1000000) {
            klog(LOG_SYS, "timer: %u late ticks of 20 ms or more in the last %u ms, the longest %u us (%s)",
                 stall_log_n, stall_log_at ? (u32)udiv64(now - stall_log_at, 1000, NULL) : 0, stall_log_max,
                 host ? "the host stopped the machine" : "not cleared");
            stall_log_at = now;
            stall_log_n = 0;
            stall_log_max = 0;
        }
    }
}

void time_stalls(struct inf_stalls *q)
{
    u32 f = irq_save();
    u64 host = 0, other = 0;
    u64 from = ((u64)q->from_hi << 32) | q->from_lo, to = ((u64)q->to_hi << 32) | q->to_lo;
    u32 n = nstalls < NSTALLS ? nstalls : NSTALLS;
    for (u32 i = 0; i < n; i++) {
        struct stall *st = &stalls[(nstalls - 1 - i) % NSTALLS];
        if (st->to_us <= from)
            break;                      /* older ones all end earlier */
        u64 a = MAX(st->from_us, from), b = MIN(st->to_us, to);
        if (b > a) {
            if (st->host)
                host += b - a;
            else
                other += b - a;
        }
    }
    q->host_us = (u32)MIN(host, 0xFFFFFFFFull);
    q->other_us = (u32)MIN(other, 0xFFFFFFFFull);
    q->host_count = stall_host_n;
    q->host_ms = (u32)udiv64(stall_host_us, 1000, NULL);
    q->host_max_us = stall_host_max;
    q->other_count = stall_other_n;
    q->other_max_us = stall_other_max;
    irq_restore(f);
}

/* the last tick was late (we are just after a stall), or the next one is
 * overdue (we are in one): an interrupt arriving now may have waited too */
static bool stalled_recently(void)
{
    if (!last_irq_tsc || !cpu.tsc_hz)
        return true;
    u64 ms1 = udiv64(cpu.tsc_hz, 1000, NULL);
    if (rdtsc() - last_irq_tsc > ms1 + ms1 / 2)
        return true;
    if (nstalls && last_irq_us - stalls[(nstalls - 1) % NSTALLS].to_us < 5000)
        return true;
    return false;
}

static void timer_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    if (cpu.tsc && cpu.tsc_hz && tsc_base) {
        u64 tsc = rdtsc();
        u64 now = tsc_to_us_locked(tsc);
        stall_note(now, tsc);
        last_irq_tsc = tsc;
        busy_at_last_irq = irq_busy_tsc;
        u64 ms = udiv64(now, 1000, NULL);
        u64 n = 1;
        if (last_irq_us && now > last_irq_us)
            n = udiv64(now - last_irq_us + 500, 1000, NULL);
        if (!n)
            n = 1;
        last_irq_us = now;
        u64 t = ticks + n;
        if (t > ms + 1)
            t = ticks > ms + 1 ? ticks : ms + 1;
        if (t + 1 < ms)
            t = ms - 1;
        ticks = t;
    } else {
        ticks++;
    }
    sched_tick(NULL);
}

void pit_init(void)
{
    u32 div = 1193182 / TIMER_HZ;
    outb(0x43, 0x34);           /* channel 0, lo/hi, rate generator */
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
    irq_register(0, timer_irq, NULL, "system timer");
}

u64 time_ms(void)
{
    u64 t;
    do
        t = ticks;                      /* two halves: again if the interrupt moved it between them */
    while (t != ticks);
    if (!(last_irq_tsc && cpu.tsc_hz && tsc_base && rdtsc() - last_irq_tsc > (cpu.tsc_hz >> 10) + (cpu.tsc_hz >> 12)))
        return t;
    u32 f = irq_save();
    t = ticks;
    /* the timer interrupt is overdue: the host stopped the machine and let
     * it run again before delivering it (an emulator's CPU thread can go on
     * ahead of its timer thread). Meanwhile the clock goes by the TSC rather
     * than read a stall's length behind it; sleepers still wake on the
     * interrupt, which finds the clock already there */
    if (last_irq_tsc && cpu.tsc_hz && tsc_base && rdtsc() - last_irq_tsc > (cpu.tsc_hz >> 10) + (cpu.tsc_hz >> 12)) {
        u64 ms = udiv64(tsc_to_us_locked(rdtsc()), 1000, NULL) + 1;  /* where the interrupt keeps it */
        if (ms > t) {
            t = ms;
            ticks = t;
        }
    }
    irq_restore(f);
    return t;
}

/* the value of `ticks` once ms milliseconds have fully passed: part of the
 * current tick is already gone, so ticks + ms could end a sleep or a
 * timeout up to a millisecond short */
u64 time_deadline(u32 ms) { return time_ms() + ms + 1; }

/* the same clock in counts of the 1.193182 MHz PIT */
u64 time_pit(void)
{
    if (!(cpu.tsc && cpu.tsc_hz && tsc_base))
        return udiv64(time_us() * 1193182ull, 1000000, NULL);
    u64 tb, ub, hz, tsc;
    u32 q;
    do {
        q = clock_seq;
        __asm__ volatile("" ::: "memory");
        tb = tsc_base;
        ub = us_base;
        hz = cpu.tsc_hz;
        tsc = rdtsc();
        __asm__ volatile("" ::: "memory");
    } while ((q & 1) || q != clock_seq);
    u64 d = tsc - tb, rem;
    u64 sec = udiv64(d, hz, &rem);
    return udiv64(ub * 1193182ull, 1000000, NULL) + sec * 1193182ull + udiv64(rem * 1193182ull, hz, NULL);
}

u64 time_us(void)
{
    if (cpu.tsc && cpu.tsc_hz && tsc_base)
        return clock_read_us();
    /* fall back to the PIT counter for sub-millisecond resolution */
    u32 f = irq_save();
    outb(0x43, 0x00);
    u8 lo = inb(0x40), hi = inb(0x40);
    u64 t = ticks;
    irq_restore(f);
    u32 cnt = (hi << 8) | lo;
    u32 div = 1193182 / TIMER_HZ;
    u32 frac = div > cnt ? (div - cnt) * 1000 / div : 0;
    return t * 1000 + frac;
}

/* calibrate the TSC against PIT channel 2 (no interrupts needed): the
 * median of three 10 ms runs, since a host that stops the machine at either
 * end of one run (the two clocks are both the host's, so only the ends
 * matter) makes that run arbitrarily wrong, and the RTC refinement below
 * only accepts rates within 2% of this one */
static u64 tsc_pit10ms(void)
{
    u32 div = 1193182 / 100;     /* 10 ms */
    outb(0x61, (inb(0x61) & ~0x02) | 0x01);
    outb(0x43, 0xB0);
    outb(0x42, div & 0xFF);
    outb(0x42, div >> 8);
    u64 t0 = rdtsc();
    while (!(inb(0x61) & 0x20))
        ;
    u64 t1 = rdtsc();
    outb(0x61, inb(0x61) & ~0x01);
    return t1 - t0;
}

void tsc_calibrate(void)
{
    if (!cpu.tsc)
        return;
    ifoff_track = 1;
    u64 a = tsc_pit10ms(), b = tsc_pit10ms(), c = tsc_pit10ms();
    u64 m = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
    u32 f = irq_save();
    us_base = ticks * 1000;
    cpu.tsc_hz = m * 100;
    tsc_hz_initial = cpu.tsc_hz;
    tsc_base = rdtsc();
    irq_restore(f);
}

/* ------------------------------------------------------------------ the TSC rate against the RTC */
static u8 cmos(u8 reg);
static u64 rtc_edge_tsc;                /* the first update interrupt used */
static u32 rtc_edge_secs;               /* its time of day in seconds */
static u32 rtc_refines;

static u32 rtc_day_seconds(void)
{
    u8 s = cmos(0), m = cmos(2), h = cmos(4), b = cmos(0x0B);
    if (!(b & 4)) {
        s = (s & 15) + (s >> 4) * 10;
        m = (m & 15) + (m >> 4) * 10;
        h = ((h & 15) + ((h >> 4) & 7) * 10) | (h & 0x80);
    }
    if (!(b & 2) && (h & 0x80))
        h = ((h & 0x7F) % 12) + 12;
    return (h & 0x7F) * 3600u + m * 60u + s;
}

/* The rate is (TSC at this edge - TSC at the first) / seconds between, so
 * an update interrupt that came late (the host stopped the machine across
 * the edge) is off by the whole delay: 20 ms over the first few seconds is
 * most of a percent, and every clock in the system would run that much
 * fast or slow until enough seconds dilute it. Edges seen just after or
 * during a stall are not used, nor ones far off the rate already known (a
 * late one is skipped; an early one means the first edge was late, and it
 * becomes the first). */
static u32 rtc_skipped, rtc_misses, rtc_last_n;

static void rtc_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    u64 now = rdtsc();
    u8 c = cmos(0x0C);          /* reading register C acknowledges the interrupt */
    if (!(c & 0x10) || !cpu.tsc || !tsc_base)
        return;
    u32 secs = rtc_day_seconds();
    if (stalled_recently()) {
        rtc_skipped++;
        return;
    }
    if (!rtc_edge_tsc) {
        rtc_edge_tsc = now;
        rtc_edge_secs = secs;
        return;
    }
    u32 n = secs >= rtc_edge_secs ? secs - rtc_edge_secs : secs + 86400 - rtc_edge_secs;
    if (n < 2)
        return;
    /* once refined, where this edge should be at the rate known: within
     * 1.5 ms, plus 2 ms of edge jitter carried over the span the rate was
     * last measured on (ten misses in a row start the measurement again) */
    if (rtc_refines) {
        s64 resid = (s64)(now - rtc_edge_tsc) - (s64)((u64)n * cpu.tsc_hz);
        u64 ms1 = udiv64(cpu.tsc_hz, 1000, NULL);
        u64 tol = ms1 + ms1 / 2 + udiv64(2 * ms1 * n, rtc_last_n ? rtc_last_n : 1, NULL);
        if (resid > (s64)tol || resid < -(s64)tol) {
            rtc_skipped++;
            if (resid < 0 || ++rtc_misses >= 10) {
                rtc_edge_tsc = now;     /* the first edge was the late one */
                rtc_edge_secs = secs;
                rtc_misses = 0;
            }
            return;
        }
    }
    rtc_misses = 0;
    if (n * 2 < rtc_last_n)
        return;                         /* started again: not yet better than the rate in use */
    rtc_last_n = n;
    u64 hz = udiv64(now - rtc_edge_tsc, n, NULL);
    /* a clock that jumped (the host's time was set) is not a measurement: start again */
    if (hz < tsc_hz_initial - tsc_hz_initial / 50 || hz > tsc_hz_initial + tsc_hz_initial / 50) {
        rtc_edge_tsc = now;
        rtc_edge_secs = secs;
        return;
    }
    u32 f = irq_save();
    clock_seq++;
    __asm__ volatile("" ::: "memory");
    u64 t = rdtsc();
    us_base = tsc_to_us_locked(t);
    tsc_base = t;
    cpu.tsc_hz = hz;
    __asm__ volatile("" ::: "memory");
    clock_seq++;
    irq_restore(f);
    rtc_refines++;
    if (rtc_refines == 1 || rtc_refines == 10 || rtc_refines == 60)
        klog(LOG_SYS, "TSC: %u kHz after %u s against the RTC (first estimate %u kHz, %u edges skipped)",
             (u32)udiv64(hz, 1000, NULL), n, (u32)udiv64(tsc_hz_initial, 1000, NULL), rtc_skipped);
}

/* the RTC update-ended interrupt: once a second, as the seconds change */
static void rtc_refine_start(void)
{
    if (!cpu.tsc)
        return;
    u32 f = irq_save();
    outb(0x70, 0x8B);
    u8 b = inb(0x71);
    outb(0x70, 0x8B);
    outb(0x71, (b & ~0x60) | 0x10);    /* UIE on, periodic and alarm off */
    outb(0x70, 0x0C);
    inb(0x71);
    irq_restore(f);
    irq_register(8, rtc_irq, NULL, "real-time clock");
}

void udelay(u32 us)
{
    if (cpu.tsc && cpu.tsc_hz) {
        u64 end = rdtsc() + udiv64((u64)us * cpu.tsc_hz, 1000000, NULL);
        while (rdtsc() < end)
            __asm__ volatile("pause");
        return;
    }
    for (u32 i = 0; i < us; i++)
        io_wait();
}

void mdelay(u32 ms)
{
    if (read_eflags() & EFLAGS_IF) {
        u64 end = time_ms() + ms;
        while (time_ms() < end)
            __asm__ volatile("hlt");
    } else {
        udelay(ms * 1000);
    }
}

/* ------------------------------------------------------------------ RTC */
static u8 cmos(u8 reg)
{
    outb(0x70, reg | 0x80);
    return inb(0x71);
}

void rtc_read(struct datetime *dt)
{
    while (cmos(0x0A) & 0x80)
        ;
    u8 s = cmos(0), m = cmos(2), h = cmos(4), d = cmos(7), mo = cmos(8), y = cmos(9), cent = cmos(0x32);
    u8 b = cmos(0x0B);
    if (!(b & 4)) {
#define BCD(x) (((x) & 15) + ((x) >> 4) * 10)
        s = BCD(s);
        m = BCD(m);
        h = (BCD(h & 0x7F)) | (h & 0x80);
        d = BCD(d);
        mo = BCD(mo);
        y = BCD(y);
        cent = BCD(cent);
    }
    if (!(b & 2) && (h & 0x80))
        h = ((h & 0x7F) + 12) % 24;
    dt->second = s;
    dt->minute = m;
    dt->hour = h & 0x7F;
    dt->day = d;
    dt->month = mo;
    dt->year = (cent >= 19 && cent <= 21 ? cent * 100 : 2000) + y;
    if (dt->year < 1980)
        dt->year += 100;
    dt->dow = 0;
}

static const u16 mdays[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };

u64 datetime_to_unix(const struct datetime *dt)
{
    u32 y = dt->year;
    u64 days = (u64)(y - 1970) * 365 + (y - 1969) / 4 - (y - 1901) / 100 + (y - 1601) / 400;
    days += mdays[(dt->month - 1) % 12] + dt->day - 1;
    if (dt->month > 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0))
        days++;
    return days * 86400 + dt->hour * 3600 + dt->minute * 60 + dt->second;
}

void unix_to_datetime(u64 t, struct datetime *dt)
{
    u64 rem;
    u64 days = udiv64(t, 86400, &rem);
    dt->hour = (u8)(rem / 3600);
    dt->minute = (u8)((rem % 3600) / 60);
    dt->second = (u8)(rem % 60);
    dt->dow = (u8)((days + 4) % 7);
    u32 y = 1970;
    for (;;) {
        u32 len = ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 366 : 365;
        if (days < len)
            break;
        days -= len;
        y++;
    }
    dt->year = y;
    bool leap = (y % 4 == 0 && y % 100) || y % 400 == 0;
    int m;
    for (m = 11; m > 0; m--) {
        u32 start = mdays[m] + (leap && m >= 2 ? 1 : 0);
        if (days >= start)
            break;
    }
    u32 start = mdays[m] + (leap && m >= 2 ? 1 : 0);
    dt->month = m + 1;
    dt->day = (u8)(days - start + 1);
}

void rtc_init(void)
{
    rtc_read(&boot_dt);
    boot_unix = datetime_to_unix(&boot_dt);
    boot_ms = ticks;
    rtc_refine_start();
    klog(LOG_SYS, "RTC:%04u-%02u-%02u %02u:%02u:%02u", boot_dt.year, boot_dt.month, boot_dt.day, boot_dt.hour,
         boot_dt.minute, boot_dt.second);
}

u64 time_unix(void) { return boot_unix + udiv64(time_ms() - boot_ms, 1000, NULL); }

void rtc_now(struct datetime *dt)
{
    unix_to_datetime(time_unix(), dt);
}
