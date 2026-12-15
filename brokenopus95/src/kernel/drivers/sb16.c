/*
 * Sound Blaster 16 driver: DSP reset/detection at 0x220, the mixer chip's
 * IRQ/DMA configuration registers, and 16-bit stereo output through an
 * auto-initialising ISA DMA transfer on the high (16-bit) DMA channel.
 *
 * The DMA buffer is a ring of SND_BLOCKS blocks; the DSP interrupts at the
 * end of each block, and the handler keeps SND_FILL_AHEAD blocks ahead of
 * the one playing filled from the mixer's pre-mixed ring (snd_hw_fill) and
 * clears the ones that have played. Every wait on the hardware is bounded,
 * so a missing or wedged card can never hang the boot.
 *
 * An interrupt is not one block. Several block ends reach the CPU as one
 * when the card is still asserting the line from the first as the next
 * comes: interrupts were off, the CPU was not running (a virtual machine's
 * host), or an emulator moved the DMA several blocks in one burst. So the
 * handler never counts interrupts: it reads where the DMA is, and the ring
 * is long (372 ms) so that the position alone tells how far the card went
 * unless an interrupt waited longer than all of it (see lost_laps). A block
 * the card reached before it was filled plays silence, which is cleared
 * data rather than the ring's previous lap.
 */
#include "kernel.h"
#include "devices.h"
#include "sound/snd_int.h"

#define DSP_MIXER_ADDR  0x4
#define DSP_MIXER_DATA  0x5
#define DSP_RESET       0x6
#define DSP_READ        0xA
#define DSP_WRITE       0xC     /* write data/command; bit 7 of a read = busy */
#define DSP_RSTATUS     0xE     /* bit 7 = data available; reading acks 8-bit IRQ */
#define DSP_ACK16       0xF     /* reading acks the 16-bit IRQ */

struct sb16_hw sb16 = { .base = 0x220, .irq = -1, .dma8 = -1, .dma16 = -1, .devid = -1 };

static u8 *dma_buf;
static u32 dma_phys, dma_bytes, block_frames, ring_frames;
static bool running;
static u32 out_rate;
static u64 clock_us0;           /* when the transfer started */
static u64 last_clock;          /* frames by the clock at the last interrupt */
static u32 last_pos;            /* frames into the ring at the last interrupt */
static u64 played;              /* frames the card has played in all */
static u32 filled;              /* blocks handed to the card in all: the next to fill */
static u32 cleared;             /* blocks cleared after playing in all */

static bool dsp_write(u8 v)
{
    for (int i = 0; i < 65536; i++) {
        if (!(inb(sb16.base + DSP_WRITE) & 0x80)) {
            outb(sb16.base + DSP_WRITE, v);
            return true;
        }
    }
    return false;
}

static int dsp_read(void)
{
    for (int i = 0; i < 65536; i++)
        if (inb(sb16.base + DSP_RSTATUS) & 0x80)
            return inb(sb16.base + DSP_READ);
    return -1;
}

static u8 mixer_read(u8 reg)
{
    outb(sb16.base + DSP_MIXER_ADDR, reg);
    return inb(sb16.base + DSP_MIXER_DATA);
}

static void mixer_write(u8 reg, u8 v)
{
    outb(sb16.base + DSP_MIXER_ADDR, reg);
    outb(sb16.base + DSP_MIXER_DATA, v);
}

static bool dsp_reset(void)
{
    outb(sb16.base + DSP_RESET, 1);
    udelay(10);
    outb(sb16.base + DSP_RESET, 0);
    for (int i = 0; i < 500; i++) {         /* the DSP answers within 100 us; allow 50 ms */
        if ((inb(sb16.base + DSP_RSTATUS) & 0x80) && inb(sb16.base + DSP_READ) == 0xAA)
            return true;
        udelay(100);
    }
    return false;
}

bool sb16_detect(void)
{
    if (!dsp_reset()) {
        klog(LOG_DRV, "SB16: no DSP at %03x", sb16.base);
        return false;
    }
    if (!dsp_write(0xE1))
        return false;
    int maj = dsp_read(), min = dsp_read();
    if (maj < 0 || min < 0)
        return false;
    sb16.ver_major = (u8)maj;
    sb16.ver_minor = (u8)min;
    if (maj < 4) {
        klog(LOG_DRV, "SB16: DSP %d.%02d at %03x is not a Sound Blaster 16", maj, min, sb16.base);
        return false;
    }
    /* the SB16 mixer reports the jumperless IRQ and DMA settings */
    u8 irqsel = mixer_read(0x80), dmasel = mixer_read(0x81);
    sb16.irq = (irqsel & 2) ? 5 : (irqsel & 1) ? 9 : (irqsel & 4) ? 7 : (irqsel & 8) ? 10 : -1;
    sb16.dma8 = (dmasel & 2) ? 1 : (dmasel & 1) ? 0 : (dmasel & 8) ? 3 : -1;
    sb16.dma16 = (dmasel & 0x20) ? 5 : (dmasel & 0x40) ? 6 : (dmasel & 0x80) ? 7 : -1;
    if (sb16.irq < 0)
        sb16.irq = 5;
    char desc[96];
    snprintf(desc, sizeof desc, "Sound Blaster 16 (DSP %d.%02d, 16-bit DMA %d)", maj, min, sb16.dma16);
    sb16.devid = device_add("sb16", desc, DEVCLASS_SOUND, sb16.irq, sb16.dma8 >= 0 ? sb16.dma8 : 0, sb16.base,
                            16, 0, 0);
    struct device *d = device_get(sb16.devid);
    if (d) {
        d->io2_base = 0x388;        /* the card's FM ports, served by the software synthesiser */
        d->io2_len = 4;
    }
    klog(LOG_DRV, "SB16: DSP %d.%02d at %03x, IRQ %d, DMA %d, HDMA %d", maj, min, sb16.base, sb16.irq, sb16.dma8,
         sb16.dma16);
    sb16.present = true;
    return true;
}

/* program the 16-bit DMA controller for an auto-init read (memory -> card) */
static void dma16_program(int ch, u32 phys, u32 bytes)
{
    static const u8 page_port[4] = { 0x8F, 0x8B, 0x89, 0x8A };   /* channels 4..7 */
    u32 c = ch & 3;
    u32 words = bytes / 2;
    u32 addr = (phys >> 1) & 0xFFFF;
    outb(0xD4, 0x04 | c);                   /* mask */
    outb(0xD8, 0);                          /* clear the byte flip-flop */
    outb(0xD6, 0x58 | c);                   /* single mode, auto-init, read transfer */
    outb(0xC0 + c * 4, addr & 0xFF);
    outb(0xC0 + c * 4, addr >> 8);
    outb(page_port[c], (phys >> 16) & 0xFE);
    outb(0xC2 + c * 4, (words - 1) & 0xFF);
    outb(0xC2 + c * 4, (words - 1) >> 8);
    outb(0xD4, c);                          /* unmask */
}

static u32 dma16_count(u32 c)
{
    outb(0xD8, 0);
    u32 lo = inb(0xC2 + c * 4), hi = inb(0xC2 + c * 4);
    return (hi << 8) | lo;
}

/* bytes of the buffer already transferred in this cycle, or -1 */
static int dma16_position(int ch)
{
    /* the count runs on while its two bytes are read (the low one can wrap
     * in between): take it when two readings in a row agree */
    u32 c = ch & 3;
    u32 f = irq_save();
    u32 v = dma16_count(c);
    for (int i = 0; i < 8; i++) {
        u32 w = dma16_count(c);
        if (w == v)
            break;
        v = w;
    }
    irq_restore(f);
    u32 left = v + 1;                       /* words remaining */
    u32 total = dma_bytes / 2;
    if (left > total)
        return -1;
    return (int)((total - left) * 2);
}

/* frames since the transfer started, by the clock */
static u64 clock_frames(u64 now) { return udiv64((now - clock_us0) * out_rate, 1000000, NULL); }

static s16 *block_at(u32 blk) { return (s16 *)(dma_buf + (blk % SND_BLOCKS) * block_frames * 4); }

/* Has the card lost a lap? Only an interrupt that waited longer than the
 * ring can hide one, and the clock cannot tell at once whether the card
 * went on meanwhile (interrupts held off) or stood still with them (an
 * emulator that was not running catches up later). So such a gap only
 * earns credit; a lap is added once the count has stayed a lap behind the
 * clock, against the card's measured pace, for a second. Any other lasting
 * difference is taken as the card's new pace. */
static s64 skew;                /* played minus the clock, smoothed */
static bool skew_known;
static u32 lap_credit;          /* laps long gaps could have hidden */
static u64 off_since;           /* clock frames when the count left its pace, or 0 */

static u32 lost_laps(u64 clk)
{
    s64 err = (s64)played - (s64)clk;
    if (!skew_known) {
        skew = err;
        skew_known = true;
    }
    s64 dev = err - skew;
    if (dev > -(s64)(ring_frames / 4) && dev < (s64)(ring_frames / 4)) {
        skew += dev / 16;
        off_since = 0;
        lap_credit = 0;
        return 0;
    }
    if (!off_since) {
        off_since = clk | 1;
        return 0;
    }
    if (clk - off_since < out_rate)
        return 0;
    u32 laps = 0;
    if (dev < 0) {
        laps = (u32)udiv64((u64)-dev + ring_frames / 2, ring_frames, NULL);
        laps = MIN(laps, lap_credit);
    }
    skew = err + (s64)laps * ring_frames;
    off_since = 0;
    lap_credit = 0;
    return laps;
}

/* the card is at `pos` in the ring now: account for what it played since the
 * last interrupt, clear the blocks it finished and fill the ones ahead */
static void card_moved(int pos)
{
    u64 clk = clock_frames(time_us());
    u64 gap = clk - last_clock;
    u32 adv;
    if (pos < 0) {
        adv = block_frames;                 /* no position: one block per interrupt */
        pos = (int)((last_pos + adv) % ring_frames);
    } else {
        adv = ((u32)pos + ring_frames - last_pos) % ring_frames;
        /* a position a little behind the last one is not most of a lap in
         * no time: the card did not move */
        if (adv > ring_frames / 2 && adv > gap + ring_frames / 4) {
            adv = 0;
            pos = (int)last_pos;
        }
        if (gap > ring_frames)
            lap_credit += (u32)udiv64(gap, ring_frames, NULL);
    }
    last_pos = (u32)pos;
    last_clock = clk;
    played += adv;
    u32 laps = lost_laps(clk);
    if (laps) {
        /* the ring holds what it held: its blocks are just a lap later */
        u32 shift = laps * ring_frames;
        played += shift;
        filled += laps * SND_BLOCKS;
        cleared += laps * SND_BLOCKS;
        snd_hw_relap(shift);
    }
    u32 cur = (u32)udiv64(played, block_frames, NULL);     /* the block playing now */
    /* the blocks behind it have played: silence, should the card come round
     * to one before it is filled again */
    if (cur - cleared > SND_BLOCKS)
        cleared = cur - SND_BLOCKS;
    for (; cleared != cur; cleared++)
        if ((s32)(cleared - filled) < 0)
            memset(block_at(cleared), 0, block_frames * 4);
    snd_hw_played((u32)played);
    /* blocks the card reached before they were filled are lost to silence */
    if ((s32)(filled - cur) <= 0) {
        snd_hw_late(cur + 1 - filled);
        filled = cur + 1;
    }
    for (; (s32)(filled - (cur + SND_FILL_AHEAD)) <= 0; filled++)
        snd_hw_fill(block_at(filled), block_frames, filled * block_frames);
}

static void sb16_irq(int irq, void *ctx)
{
    (void)irq;
    (void)ctx;
    u8 st = mixer_read(0x82);
    if (st & 1)
        inb(sb16.base + DSP_RSTATUS);
    if (!(st & 2))
        return;
    inb(sb16.base + DSP_ACK16);
    if (!running)
        return;
    int pos = dma16_position(sb16.dma16);
    card_moved(pos < 0 ? -1 : pos / 4);
    sb16.irqs++;
}

bool sb16_start(u32 rate, u32 bf)
{
    if (!sb16.present || sb16.dma16 < 0)
        return false;
    block_frames = bf;
    ring_frames = bf * SND_BLOCKS;
    dma_bytes = ring_frames * 4;
    u32 pages = (dma_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    u32 align = 1;
    while (align < pages)
        align <<= 1;
    /* below 16 MB, and aligned to its own size so it never crosses a 128 KB boundary */
    dma_phys = pmm_alloc_contig(pages, align, 16u << 20);
    if (!dma_phys) {
        klog(LOG_DRV, "SB16: no DMA memory below 16 MB");
        device_set_status(sb16.devid, false, 12, "This device cannot find enough free resources (DMA buffer).");
        return false;
    }
    dma_buf = PHYS2VIRT(dma_phys);
    memset(dma_buf, 0, dma_bytes);
    out_rate = rate;
    played = last_pos = 0;
    last_clock = 0;
    cleared = 0;
    skew_known = false;
    lap_credit = 0;
    off_since = 0;
    for (filled = 0; filled <= SND_FILL_AHEAD; filled++)
        snd_hw_fill(block_at(filled), bf, filled * bf);
    snd_hw_played(0);
    /* hardware volume at maximum; the mixer applies the master volume */
    mixer_write(0x30, 0xF8);
    mixer_write(0x31, 0xF8);
    mixer_write(0x32, 0xF8);
    mixer_write(0x33, 0xF8);
    irq_register(sb16.irq, sb16_irq, NULL, "Sound Blaster 16");
    running = true;
    clock_us0 = time_us();
    dma16_program(sb16.dma16, dma_phys, dma_bytes);
    bool ok = dsp_write(0xD1);              /* speaker on */
    ok = ok && dsp_write(0x41) && dsp_write(rate >> 8) && dsp_write(rate & 0xFF);
    u32 count = bf * 2 - 1;                 /* samples (both channels) per interrupt, minus one */
    ok = ok && dsp_write(0xB6) && dsp_write(0x30) && dsp_write(count & 0xFF) && dsp_write(count >> 8);
    if (!ok) {
        running = false;
        klog(LOG_DRV, "SB16: DSP did not accept the output commands");
        device_set_status(sb16.devid, false, 10, "This device cannot start.");
        return false;
    }
    klog(LOG_DRV, "SB16: playing %u Hz 16-bit stereo, DMA buffer %08x (%u bytes, %u x %u frames)", rate, dma_phys,
         dma_bytes, SND_BLOCKS, bf);
    return true;
}

void sb16_stop(void)
{
    if (!running)
        return;
    running = false;
    dsp_write(0xD5);                        /* pause 16-bit DMA */
    dsp_write(0xD9);                        /* leave auto-init */
    outb(0xD4, 0x04 | (sb16.dma16 & 3));
}

void sb16_set_volume(u32 left, u32 right)
{
    if (!sb16.present)
        return;
    mixer_write(0x30, (u8)((left >> 11) << 3));
    mixer_write(0x31, (u8)((right >> 11) << 3));
}
