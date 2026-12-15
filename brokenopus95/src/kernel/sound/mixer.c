/*
 * The sound mixer. Every PCM stream (Win32 wave output, DirectSound, the
 * DOS machines' virtual Sound Blaster) has a ring buffer; a kernel thread
 * resamples each stream to 44.1 kHz stereo with linear interpolation,
 * applies its volume, adds the two FM synthesisers (the AdLib register file
 * that DOS games program, and the General MIDI synth), applies the master
 * volume, clips, and appends the result to a pre-mixed ring. The SB16
 * interrupt handler only copies from that ring into the DMA blocks ahead of
 * the one playing; it never allocates or blocks.
 *
 * Two clocks: the mixed index counts frames of the mix (stream positions
 * are kept against it), the output index counts frames the card played,
 * silence included (what a recording of the output would show). Each block
 * handed to the card records both, so either can be read for "now".
 *
 * Without a sound card the same thread consumes the streams in real time
 * and discards the mix, so programs see normal progress and never hang.
 */
#include "snd_int.h"
#include "devices.h"
#include "proc.h"

#define MAX_STREAMS     32
#define HIST            32
#define PREMIX_FRAMES   8192u
#define PREMIX_TARGET   (SND_BLOCK_FRAMES + 4 * SND_CHUNK)

struct snd_stream {
    bool used, paused;
    u32 rate, channels, bits, fbytes;
    u8 *ring;
    u32 size;                       /* power of two */
    volatile u32 head, tail;        /* free-running byte counters */
    u64 written, consumed;          /* totals since open */
    u32 step, frac;                 /* resampler position, Q16 */
    s32 cur[2], nxt[2];
    u32 vol_l, vol_r;               /* 0..65535 */
    struct { u32 at; u64 bytes; } hist[HIST];
    u32 nhist;
    struct waitq space;
    u32 starved;
};

static struct snd_stream streams[MAX_STREAMS];
static s16 premix[PREMIX_FRAMES * 2];
static volatile u32 pm_head, pm_tail;       /* frames produced / handed to the DMA */
static struct waitq mixer_wq;
static volatile bool hw_running;
/* the blocks most recently handed to the card: output index, mixed index, frames of mix in it */
#define FILLS           (SND_BLOCKS * 2)
static struct { u32 out, mix, valid, frames; } fills[FILLS];
static u32 nfills;
static volatile u32 hw_out;                 /* output frames the card had played at hw_us */
static volatile u64 hw_us;
static u32 heard_mix, heard_out;            /* the last answers: neither goes back */
static u32 master_l = 65535, master_r = 65535;
static struct opl_chip *adlib;
static bool ready;
static u32 hw_underruns;
static s32 acc[SND_CHUNK * 2];

/* ------------------------------------------------------------------ hardware side */
void snd_hw_fill(s16 *dst, u32 frames, u32 out)
{
    u32 start = pm_tail;
    u32 avail = pm_head - start;
    u32 n = MIN(avail, frames);
    u32 i = start & (PREMIX_FRAMES - 1);
    u32 first = MIN(n, PREMIX_FRAMES - i);
    memcpy(dst, &premix[i * 2], first * 4);
    if (n > first)
        memcpy(dst + first * 2, &premix[0], (n - first) * 4);
    if (n < frames) {
        memset(dst + n * 2, 0, (frames - n) * 4);
        if (hw_running && pm_head)          /* not before the mixer thread first ran */
            hw_underruns++;
    }
    pm_tail = start + n;
    u32 k = nfills++ % FILLS;
    fills[k].out = out;
    fills[k].mix = start;
    fills[k].valid = n;
    fills[k].frames = frames;
}

void snd_hw_played(u32 out)
{
    hw_out = out;
    hw_us = time_us();
    waitq_wake_all(&mixer_wq);
}

void snd_hw_late(u32 blocks)
{
    if (hw_running && pm_head)
        hw_underruns += blocks;
}

void snd_hw_relap(u32 frames)
{
    for (u32 k = 0; k < FILLS; k++)
        fills[k].out += frames;
}

/* output index of what the listener hears now: the card's count at its last
 * interrupt plus the clock since, no further than the data it was given */
static u32 output_index(void)
{
    if (!hw_running)
        return pm_head;
    u64 el = time_us() - hw_us;
    u32 idx = hw_out + (u32)udiv64(el * SND_OUT_RATE, 1000000, NULL);
    if (nfills) {
        u32 k = (nfills - 1) % FILLS;
        u32 end = fills[k].out + fills[k].frames;
        if ((s32)(idx - end) > 0)
            idx = end;
    }
    if ((s32)(idx - heard_out) > 0)
        heard_out = idx;
    return heard_out;
}

/* index (in mixed frames) of what the listener hears now; irqs disabled */
static u32 played_index(void)
{
    if (!hw_running)
        return pm_head;
    u32 o = output_index();
    u32 n = MIN(nfills, (u32)FILLS);
    for (u32 j = 1; j <= n; j++) {
        u32 k = (nfills - j) % FILLS;
        u32 at = o - fills[k].out;
        if (at < fills[k].frames) {
            u32 idx = fills[k].mix + MIN(at, fills[k].valid);
            if ((s32)(idx - heard_mix) > 0)
                heard_mix = idx;
            break;
        }
    }
    /* in no block handed out (silence the card reached first): the mix has not moved */
    return heard_mix;
}

/* ------------------------------------------------------------------ streams */
static struct snd_stream *get_stream(int id)
{
    if (id < 0 || id >= MAX_STREAMS || !streams[id].used)
        return NULL;
    return &streams[id];
}

int snd_open(u32 rate, u32 channels, u32 bits)
{
    if (!ready || rate < 4000 || rate > 48000 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16))
        return -1;
    u32 fb = channels * bits / 8;
    u32 want = rate * fb / 4;                       /* a quarter of a second */
    u32 size = 8192;
    while (size < want && size < 65536)
        size <<= 1;
    u8 *ring = kmalloc(size);
    if (!ring)
        return -1;
    u32 f = irq_save();
    int id = -1;
    for (int i = 0; i < MAX_STREAMS; i++)
        if (!streams[i].used) {
            id = i;
            break;
        }
    if (id < 0) {
        irq_restore(f);
        kfree(ring);
        return -1;
    }
    struct snd_stream *s = &streams[id];
    struct waitq wq = s->space;
    memset(s, 0, sizeof *s);
    s->space = wq;
    s->rate = rate;
    s->channels = channels;
    s->bits = bits;
    s->fbytes = fb;
    s->ring = ring;
    s->size = size;
    s->step = (u32)(((u64)rate << 16) / SND_OUT_RATE);
    s->frac = 65536;
    s->vol_l = s->vol_r = 65535;
    s->hist[0].at = pm_head;
    s->hist[0].bytes = 0;
    s->nhist = 1;
    s->used = true;
    irq_restore(f);
    return id;
}

void snd_close(int id)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    if (!s) {
        irq_restore(f);
        return;
    }
    s->used = false;
    u8 *ring = s->ring;
    s->ring = NULL;
    irq_restore(f);
    waitq_wake_all(&s->space);
    kfree(ring);
}

void snd_reset(int id)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    if (s) {
        u32 whole = ((s->head - s->tail) / s->fbytes) * s->fbytes;
        s->tail += whole;
        s->consumed += whole;
        s->frac = 65536;
        s->cur[0] = s->cur[1] = s->nxt[0] = s->nxt[1] = 0;
        /* what was queued counts as played: history jumps to now */
        for (u32 i = 0; i < HIST; i++)
            s->hist[i].bytes = s->consumed;
    }
    irq_restore(f);
    if (s)
        waitq_wake_all(&s->space);
}

void snd_pause(int id, bool pause)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    if (s)
        s->paused = pause;
    irq_restore(f);
}

void snd_volume(int id, u32 left, u32 right)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    if (s) {
        s->vol_l = MIN(left, 65535u);
        s->vol_r = MIN(right, 65535u);
    }
    irq_restore(f);
}

static u64 stream_played(struct snd_stream *s, u32 now)
{
    u32 n = MIN(s->nhist, (u32)HIST);
    /* newest first: find the latest point at or before `now` */
    for (u32 k = 0; k < n; k++) {
        u32 i = (s->nhist - 1 - k) % HIST;
        if ((s32)(now - s->hist[i].at) >= 0) {
            if (k == 0)
                return s->hist[i].bytes;
            u32 j = (s->nhist - k) % HIST;      /* the next newer point */
            u32 span = s->hist[j].at - s->hist[i].at;
            u64 db = s->hist[j].bytes - s->hist[i].bytes;
            if (!span || !db)
                return s->hist[i].bytes;
            u64 part = udiv64(db * (now - s->hist[i].at), span, NULL);
            part -= part % s->fbytes;
            return s->hist[i].bytes + part;
        }
    }
    return s->hist[(s->nhist - n) % HIST].bytes;
}

u64 snd_played(int id)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    u64 r = s ? stream_played(s, played_index()) : 0;
    irq_restore(f);
    return r;
}

u32 snd_queued(int id)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    u32 r = 0;
    if (s) {
        u64 p = stream_played(s, played_index());
        r = (u32)(s->written - p);
    }
    irq_restore(f);
    return r;
}

u32 snd_free(int id)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    u32 r = s ? s->size - (s->head - s->tail) : 0;
    irq_restore(f);
    return r;
}

void snd_status(int id, u64 *played, u32 *queued, u32 *ring, u32 *unmixed)
{
    u32 f = irq_save();
    struct snd_stream *s = get_stream(id);
    if (s) {
        u64 p = stream_played(s, played_index());
        *played = p;
        *queued = (u32)(s->written - p);
        *ring = s->size;
        *unmixed = s->head - s->tail;
    } else {
        *played = 0;
        *queued = 0;
        *ring = 0;
        *unmixed = 0;
    }
    irq_restore(f);
}

/* copy into the ring; `user` means src is a user address. Waits up to
 * timeout_ms without progress when the ring is full and block is set. */
int snd_write_ex(int id, const void *src, u32 bytes, bool block, u32 timeout_ms, bool user)
{
    struct snd_stream *s = get_stream(id);
    if (!s)
        return -1;
    u32 done = 0;
    u64 give_up = ticks + timeout_ms;
    while (done < bytes) {
        u32 f = irq_save();
        if (!s->used) {
            irq_restore(f);
            break;
        }
        u32 space = s->size - (s->head - s->tail);
        if (!space) {
            if (!block || ticks >= give_up) {
                irq_restore(f);
                break;
            }
            waitq_wait(&s->space, 100);
            irq_restore(f);
            if (current->proc && (current->proc->killed || current->terminate))
                break;
            continue;
        }
        irq_restore(f);
        u32 n = MIN(space, bytes - done);
        u32 h = s->head;
        u32 i = h & (s->size - 1);
        u32 first = MIN(n, s->size - i);
        const u8 *p = (const u8 *)src + done;
        if (user) {
            if (copy_from_user(s->ring + i, (u32)p, first) < 0 ||
                (n > first && copy_from_user(s->ring, (u32)p + first, n - first) < 0))
                return done ? (int)done : -2;
        } else {
            memcpy(s->ring + i, p, first);
            if (n > first)
                memcpy(s->ring, p + first, n - first);
        }
        barrier();
        f = irq_save();
        s->head = h + n;
        s->written += n;
        irq_restore(f);
        done += n;
        give_up = ticks + timeout_ms;
    }
    return (int)done;
}

int snd_write(int id, const void *buf, u32 bytes, bool block)
{
    return snd_write_ex(id, buf, bytes, block, 5000, false);
}

/* ------------------------------------------------------------------ mixing */
static inline void read_frame(struct snd_stream *s, u32 pos, s32 *l, s32 *r)
{
    const u8 *p = s->ring + (pos & (s->size - 1));
    if (s->bits == 8) {
        *l = ((s32)p[0] - 128) << 8;
        *r = s->channels == 2 ? ((s32)p[1] - 128) << 8 : *l;
    } else {
        *l = (s16)(p[0] | (p[1] << 8));
        *r = s->channels == 2 ? (s16)(p[2] | (p[3] << 8)) : *l;
    }
}

static void mix_stream(struct snd_stream *s, s32 *out, int n, u32 end_index)
{
    u32 f = irq_save();
    if (!s->used) {
        irq_restore(f);
        return;
    }
    u32 before = s->tail;
    if (!s->paused) {
        u32 fb = s->fbytes, tail = s->tail, head = s->head;
        u32 frac = s->frac, step = s->step;
        s32 cl = s->cur[0], cr = s->cur[1], nl = s->nxt[0], nr = s->nxt[1];
        s32 vl = s->vol_l, vr = s->vol_r;
        int i;
        for (i = 0; i < n; i++) {
            while (frac >= 65536) {
                if (head - tail < fb)
                    goto starved;
                cl = nl;
                cr = nr;
                read_frame(s, tail, &nl, &nr);
                tail += fb;
                frac -= 65536;
            }
            s32 h = (s32)(frac >> 1);
            s32 l = cl + (((nl - cl) * h) >> 15);
            s32 r = cr + (((nr - cr) * h) >> 15);
            out[i * 2] += (l * vl) >> 16;
            out[i * 2 + 1] += (r * vr) >> 16;
            frac += step;
        }
    starved:
        if (i < n && s->written != s->consumed + (tail - s->tail))
            s->starved++;
        s->frac = frac;
        s->cur[0] = cl;
        s->cur[1] = cr;
        s->nxt[0] = nl;
        s->nxt[1] = nr;
        s->consumed += tail - s->tail;
        s->tail = tail;
    }
    u32 k = s->nhist % HIST;
    s->hist[k].at = end_index;
    s->hist[k].bytes = s->consumed;
    s->nhist++;
    irq_restore(f);
    if (s->tail != before)
        waitq_wake_all(&s->space);
}

static void mix_chunk(bool keep)
{
    memset(acc, 0, sizeof acc);
    u32 end_index = pm_head + SND_CHUNK;
    for (int i = 0; i < MAX_STREAMS; i++)
        if (streams[i].used)
            mix_stream(&streams[i], acc, SND_CHUNK, end_index);
    for (int off = 0; off < SND_CHUNK; off += 64) {
        u32 f = irq_save();
        if (oplc_active(adlib))
            oplc_render(adlib, acc + off * 2, 64, 512);
        irq_restore(f);
    }
    gm_render(acc, SND_CHUNK);
    if (keep) {
        u32 base = pm_head & (PREMIX_FRAMES - 1);  /* chunks never straddle the ring end */
        s16 *o = &premix[base * 2];
        for (int i = 0; i < SND_CHUNK; i++) {
            o[i * 2] = (s16)snd_clip16((s32)(((s64)acc[i * 2] * master_l) >> 16));
            o[i * 2 + 1] = (s16)snd_clip16((s32)(((s64)acc[i * 2 + 1] * master_r) >> 16));
        }
    }
    barrier();
    pm_head += SND_CHUNK;
}

static void mixer_thread(void *arg)
{
    (void)arg;
    u32 last_irqs = sb16.irqs, reported = 0;
    u64 last_irq_ms = ticks;
    u64 v_start = ticks, v_done = 0;
    for (;;) {
        if (hw_running) {
            while (pm_head - pm_tail < PREMIX_TARGET)
                mix_chunk(true);
            u32 f = irq_save();
            if (pm_head - pm_tail >= PREMIX_TARGET)
                waitq_wait(&mixer_wq, 100);
            irq_restore(f);
            if (hw_underruns != reported) {
                reported = hw_underruns;
                klog(LOG_DRV, "sound: output underrun (%u so far) at frame %u", reported, pm_tail);
            }
            if (sb16.irqs != last_irqs) {
                last_irqs = sb16.irqs;
                last_irq_ms = ticks;
            } else if (ticks - last_irq_ms > 750) {
                /* the card stopped interrupting: fall back to silent real-time mixing */
                klog(LOG_DRV, "sound: no interrupt from the Sound Blaster for %u ms, output disabled",
                     (u32)(ticks - last_irq_ms));
                sb16_stop();
                hw_running = false;
                if (sb16.devid >= 0)
                    device_set_status(sb16.devid, false, 10, "This device is not responding (no interrupts).");
                v_start = ticks;
                v_done = 0;
            }
        } else {
            u64 due = udiv64((ticks - v_start) * SND_OUT_RATE, 1000, NULL);
            while (v_done + SND_CHUNK <= due) {
                mix_chunk(false);
                v_done += SND_CHUNK;
            }
            thread_sleep(10);
        }
    }
}

/* ------------------------------------------------------------------ AdLib / OPL */
void opl_write(u32 reg, u32 val)
{
    if (!adlib)
        return;
    u32 f = irq_save();
    oplc_write(adlib, reg, (u8)val);
    irq_restore(f);
}

u8 opl_status(void)
{
    if (!adlib)
        return 0;
    u32 f = irq_save();
    u8 s = oplc_status(adlib);
    irq_restore(f);
    return s;
}

void opl_reset(void)
{
    if (!adlib)
        return;
    u32 f = irq_save();
    oplc_reset(adlib);
    irq_restore(f);
}

/* ------------------------------------------------------------------ control */
bool sound_present(void) { return hw_running; }

void snd_master_volume(u32 left, u32 right)
{
    master_l = MIN(left, 65535u);
    master_r = MIN(right, 65535u);
}

void snd_get_master(u32 *left, u32 *right)
{
    *left = master_l;
    *right = master_r;
}

u32 snd_output_rate(void) { return SND_OUT_RATE; }

/* frames heard since the output started (the index of what plays now):
 * everything the card played, silence included, so a place in a recording */
u32 snd_output_frames(void)
{
    u32 f = irq_save();
    u32 r = output_index();
    irq_restore(f);
    return r;
}
u32 snd_underruns(void) { return hw_underruns; }

void sound_init(void)
{
    sndmath_init();
    waitq_init(&mixer_wq);
    for (int i = 0; i < MAX_STREAMS; i++)
        waitq_init(&streams[i].space);
    adlib = oplc_create();
    gm_init();
    device_add("fmsynth", "Infinity FM Synthesizer (OPL3 compatible, software)", DEVCLASS_SOUND, 0, 0, 0, 0, 0, 0);
    ready = true;
    if (sb16_detect() && sb16_start(SND_OUT_RATE, SND_BLOCK_FRAMES))
        hw_running = true;
    klog(LOG_DRV, "sound: mixer at %u Hz stereo, output %s", SND_OUT_RATE,
         hw_running ? "Sound Blaster 16" : "none (silent)");
    thread_create_kernel("sound mixer", mixer_thread, NULL, 28);
}
