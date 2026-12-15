/*
 * Software FM synthesiser modelled on the OPL2/OPL3 register file.
 *
 * Register model (as documented for the YM3812 / YMF262): 18 operator
 * slots and 9 channels per bank, bank 1 (registers 0x100+) enabled by the
 * NEW bit (0x105). Per operator: 0x20 AM/VIB/EGT/KSR/MULT, 0x40 KSL/TL,
 * 0x60 AR/DR, 0x80 SL/RR, 0xE0 waveform. Per channel: 0xA0 F-number low,
 * 0xB0 key-on/block/F-number high, 0xC0 output/feedback/connection. 0xBD
 * holds the LFO depths and the rhythm section, 0x02-0x04 the two timers
 * whose flags show in the status port, 0x104 the 4-operator pairing.
 *
 * Implementation notes (this is not a gate-level model):
 *  - everything runs directly at the mixer rate (44.1 kHz); phase
 *    increments and envelope rates are derived from the chip's documented
 *    49716 Hz frequency formula and its documented attack/decay times;
 *  - levels are handled in a logarithmic unit of 1/256 octave
 *    (0.0235 dB): an envelope step (0.1875 dB) is 8 units, a TL step
 *    (0.75 dB) 32 units, then turned into a linear gain by table;
 *  - an operator output is 12 bits plus sign; a modulating operator's
 *    output is added to the carrier's 10-bit phase, which gives the
 *    documented feedback depths (pi/16 .. 4pi for FB 1..7);
 *  - the rhythm voices use the hi-hat and cymbal operators' phases and a
 *    noise generator to build their metallic and noisy waveforms.
 */
#include "snd_int.h"

enum { EG_OFF, EG_ATTACK, EG_DECAY, EG_SUSTAIN, EG_RELEASE };

#define ENV_SHIFT   20
#define ENV_MAX     (511u << ENV_SHIFT)
#define ATK_C       (8u << ENV_SHIFT)       /* attack curve offset */
#define ATT_SILENT  4095u                   /* 16 octaves below full scale */

struct opl_slot {
    u32 phase, inc;
    u32 env;
    u8 state, key;
    u8 am, vib, egt, ksr, mult2, wave;
    u8 tl, ksl, ar, dr, sl, rr;
    u8 rate_a, rate_d, rate_r;
    u32 att_base;
    u32 sl_env;
    s32 out1, out2;             /* last two outputs (feedback) */
};

struct opl_channel {
    u16 fnum;
    u8 block, key;
    u8 fb, cnt;
    u8 outmask;                 /* bit0 = left (A), bit1 = right (B) */
    u32 pan_l, pan_r;           /* Q12 */
};

struct opl_chip {
    u8 regs[0x200];
    struct opl_slot slot[36];
    struct opl_channel ch[18];
    bool opl3, wse, nts;
    u8 fourop, bd;
    u32 am_phase, vib_phase;
    u32 noise;
    /* timers */
    u8 t1_preset, t2_preset;
    bool t1_run, t2_run, t1_mask, t2_mask;
    u64 t1_start, t2_start;
    u32 t1_seen, t2_seen;
    u8 flags;
};

static const u8 op1_of_channel[9] = { 0, 1, 2, 6, 7, 8, 12, 13, 14 };
/* register offset (0..0x15) -> slot within the bank, -1 = none */
static const s8 slot_of_offset[32] = {
    0, 1, 2, 3, 4, 5, -1, -1, 6, 7, 8, 9, 10, 11, -1, -1,
    12, 13, 14, 15, 16, 17, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};
/* channel (within a bank) that owns each slot */
static const u8 channel_of_slot[18] = { 0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 6, 7, 8, 6, 7, 8 };
static const u8 mult2_tab[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };

static u32 atk_mul[64];         /* attack: fraction of (env + C) removed per sample, Q24 */
static u32 dec_inc[64];         /* decay/release: envelope increase per sample, Q20 */
static u16 log2_nib[16];        /* 256 * log2(n) */
static bool tables_ready;

/* Rates: the documented full-range attack time at AR=1 is 2826 ms and the
 * decay time at DR=1 is 39280 ms; every 4 steps of the effective rate halve
 * the time, the two low bits give 1, 1.25, 1.5, 1.75 times the speed. */
#define DEC_BASE 310u           /* 512 steps / 39.28 s / 44100 Hz, Q20 */
#define ATK_BASE 562u           /* ln(519/8) / 2.826 s / 44100 Hz, Q24 */

static void tables_init(void)
{
    for (int r = 4; r < 64; r++) {
        u32 q = r >> 2, f = r & 3;
        dec_inc[r] = ((DEC_BASE << (q - 1)) * (4 + f)) / 4;
        atk_mul[r] = ((ATK_BASE << (q - 1)) * (4 + f)) / 4;
    }
    for (int n = 1; n < 16; n++)
        log2_nib[n] = (u16)((snd_log2_q16(n) + 128) >> 8);
    tables_ready = true;
}

/* ------------------------------------------------------------------ parameters */
static inline bool fourop_first(struct opl_chip *c, int ch)
{
    int l = ch % 9;
    return c->opl3 && l < 3 && (c->fourop & (1 << (l + (ch >= 9 ? 3 : 0))));
}
static inline bool fourop_second(struct opl_chip *c, int ch)
{
    int l = ch % 9;
    return c->opl3 && l >= 3 && l < 6 && (c->fourop & (1 << (l - 3 + (ch >= 9 ? 3 : 0))));
}
static inline int slot_index(int ch, int op) { return (ch >= 9 ? 18 : 0) + op1_of_channel[ch % 9] + op * 3; }

static inline u8 eff_rate(u8 r, u8 rof) { return r ? (u8)MIN(63, r * 4 + rof) : 0; }

/* recompute everything a slot derives from its channel's frequency */
static void refresh_slot(struct opl_chip *c, int si, struct opl_channel *fch)
{
    struct opl_slot *s = &c->slot[si];
    u32 fnum = fch->fnum, block = fch->block;
    u64 f = (u64)(fnum << block) * s->mult2 * 49716u * 2048u;
    s->inc = (u32)(f / SND_OUT_RATE);
    u32 rof = (block << 1) | ((fnum >> (c->nts ? 8 : 9)) & 1);
    if (!s->ksr)
        rof >>= 2;
    s->rate_a = eff_rate(s->ar, rof);
    s->rate_d = eff_rate(s->dr, rof);
    s->rate_r = eff_rate(s->rr, rof);
    /* key scale level: 3 dB per octave above F-number nibble 1 of block 4 */
    u32 ksl = 0;
    u32 n = fnum >> 6;
    if (n && s->ksl) {
        s32 v = ((s32)log2_nib[n] + 256 * ((s32)block - 4)) / 2;
        if (v > 0)
            ksl = s->ksl == 1 ? (u32)v : s->ksl == 2 ? (u32)v / 2 : (u32)v * 2;
    }
    s->att_base = ((u32)s->tl << 5) + ksl;
    s->sl_env = (s->sl == 15 ? 31u * 16 : s->sl * 16u) << ENV_SHIFT;
}

/* the channel whose frequency/key drives this channel's slots */
static struct opl_channel *freq_channel(struct opl_chip *c, int ch)
{
    return fourop_second(c, ch) ? &c->ch[ch - 3] : &c->ch[ch];
}

static void refresh_channel(struct opl_chip *c, int ch)
{
    struct opl_channel *fch = freq_channel(c, ch);
    refresh_slot(c, slot_index(ch, 0), fch);
    refresh_slot(c, slot_index(ch, 1), fch);
    if (fourop_first(c, ch)) {
        refresh_slot(c, slot_index(ch + 3, 0), fch);
        refresh_slot(c, slot_index(ch + 3, 1), fch);
    }
}

static void slot_key(struct opl_slot *s, u8 src, bool on)
{
    u8 old = s->key;
    if (on)
        s->key |= src;
    else
        s->key &= ~src;
    if (!old && s->key) {
        s->phase = 0;
        s->state = EG_ATTACK;
    } else if (old && !s->key && s->state != EG_OFF) {
        s->state = EG_RELEASE;
    }
}

static void channel_key(struct opl_chip *c, int ch, bool on)
{
    slot_key(&c->slot[slot_index(ch, 0)], 1, on);
    slot_key(&c->slot[slot_index(ch, 1)], 1, on);
    if (fourop_first(c, ch)) {
        slot_key(&c->slot[slot_index(ch + 3, 0)], 1, on);
        slot_key(&c->slot[slot_index(ch + 3, 1)], 1, on);
    }
}

static void rhythm_keys(struct opl_chip *c, u8 v)
{
    bool rh = (v & 0x20) != 0;
    slot_key(&c->slot[12], 2, rh && (v & 0x10));    /* bass drum: both operators */
    slot_key(&c->slot[15], 2, rh && (v & 0x10));
    slot_key(&c->slot[16], 2, rh && (v & 0x08));    /* snare */
    slot_key(&c->slot[14], 2, rh && (v & 0x04));    /* tom-tom */
    slot_key(&c->slot[17], 2, rh && (v & 0x02));    /* top cymbal */
    slot_key(&c->slot[13], 2, rh && (v & 0x01));    /* hi-hat */
}

/* ------------------------------------------------------------------ timers */
static void timers_update(struct opl_chip *c)
{
    u64 now = 0;
    if ((c->t1_run && !c->t1_mask) || (c->t2_run && !c->t2_mask))
        now = time_us();
    if (c->t1_run && !c->t1_mask) {
        u32 period = (256u - c->t1_preset) * 80u;
        u32 n = (u32)udiv64(now - c->t1_start, period, NULL);
        if (n > c->t1_seen) {
            c->t1_seen = n;
            c->flags |= 0x40;
        }
    }
    if (c->t2_run && !c->t2_mask) {
        u32 period = (256u - c->t2_preset) * 320u;
        u32 n = (u32)udiv64(now - c->t2_start, period, NULL);
        if (n > c->t2_seen) {
            c->t2_seen = n;
            c->flags |= 0x20;
        }
    }
}

u8 oplc_status(struct opl_chip *c)
{
    timers_update(c);
    return c->flags ? (u8)(0x80 | c->flags) : 0;
}

static void timer_control(struct opl_chip *c, u8 v)
{
    if (v & 0x80) {         /* IRQ reset: clears the flags, other bits ignored */
        timers_update(c);
        c->flags = 0;
        return;
    }
    timers_update(c);
    c->t1_mask = (v & 0x40) != 0;
    c->t2_mask = (v & 0x20) != 0;
    if (c->t1_mask)
        c->flags &= ~0x40;
    if (c->t2_mask)
        c->flags &= ~0x20;
    bool s1 = v & 1, s2 = (v & 2) != 0;
    if (s1 && !c->t1_run) {
        c->t1_start = time_us();
        c->t1_seen = 0;
    }
    if (s2 && !c->t2_run) {
        c->t2_start = time_us();
        c->t2_seen = 0;
    }
    c->t1_run = s1;
    c->t2_run = s2;
}

/* ------------------------------------------------------------------ registers */
static void slot_write(struct opl_chip *c, int bank, u8 r, u8 v)
{
    int so = slot_of_offset[r & 0x1F];
    if (so < 0)
        return;
    int si = bank * 18 + so;
    struct opl_slot *s = &c->slot[si];
    switch (r & 0xE0) {
    case 0x20:
        s->am = (v >> 7) & 1;
        s->vib = (v >> 6) & 1;
        s->egt = (v >> 5) & 1;
        s->ksr = (v >> 4) & 1;
        s->mult2 = mult2_tab[v & 15];
        break;
    case 0x40:
        s->ksl = v >> 6;
        s->tl = v & 63;
        break;
    case 0x60:
        s->ar = v >> 4;
        s->dr = v & 15;
        break;
    case 0x80:
        s->sl = v >> 4;
        s->rr = v & 15;
        break;
    case 0xE0:
        s->wave = v & 7;
        break;
    }
    int ch = bank * 9 + channel_of_slot[so];
    refresh_slot(c, si, freq_channel(c, ch));
}

static void update_waves(struct opl_chip *c)
{
    for (int i = 0; i < 36; i++) {
        int bank = i / 18, so = i % 18;
        static const u8 off[18] = { 0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21 };
        u8 v = c->regs[bank * 0x100 + 0xE0 + off[so]];
        c->slot[i].wave = v & 7;
    }
}

void oplc_write(struct opl_chip *c, u32 reg, u8 v)
{
    reg &= 0x1FF;
    int bank = reg >> 8;
    u8 r = reg & 0xFF;
    c->regs[reg] = v;
    if (bank == 1 && r == 0x05) {
        c->opl3 = v & 1;
        update_waves(c);
        for (int ch = 0; ch < 18; ch++)
            refresh_channel(c, ch);
        return;
    }
    if (bank == 1 && r == 0x04) {
        c->fourop = v & 0x3F;
        for (int ch = 0; ch < 18; ch++)
            refresh_channel(c, ch);
        return;
    }
    if (bank == 0) {
        switch (r) {
        case 0x01:
            c->wse = (v & 0x20) != 0;
            return;
        case 0x02:
            c->t1_preset = v;
            return;
        case 0x03:
            c->t2_preset = v;
            return;
        case 0x04:
            timer_control(c, v);
            return;
        case 0x08:
            c->nts = (v & 0x40) != 0;
            for (int ch = 0; ch < 18; ch++)
                refresh_channel(c, ch);
            return;
        case 0xBD:
            c->bd = v;
            rhythm_keys(c, v);
            return;
        }
    }
    if ((r >= 0x20 && r < 0xA0) || r >= 0xE0) {
        slot_write(c, bank, r, v);
        return;
    }
    int l = r & 0x0F;
    if (l > 8)
        return;
    int ch = bank * 9 + l;
    struct opl_channel *cp = &c->ch[ch];
    switch (r & 0xF0) {
    case 0xA0:
        cp->fnum = (cp->fnum & 0x300) | v;
        refresh_channel(c, ch);
        break;
    case 0xB0: {
        cp->fnum = (cp->fnum & 0xFF) | ((v & 3) << 8);
        cp->block = (v >> 2) & 7;
        refresh_channel(c, ch);
        bool on = (v & 0x20) != 0;
        if (!fourop_second(c, ch) && on != (bool)cp->key)
            channel_key(c, ch, on);
        cp->key = on;
        break;
    }
    case 0xC0:
        cp->fb = (v >> 1) & 7;
        cp->cnt = v & 1;
        cp->outmask = (v >> 4) & 3;
        break;
    }
}

u8 oplc_reg(struct opl_chip *c, u32 reg) { return c->regs[reg & 0x1FF]; }

void oplc_reset(struct opl_chip *c)
{
    if (!tables_ready)
        tables_init();
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 36; i++) {
        c->slot[i].env = ENV_MAX;
        c->slot[i].state = EG_OFF;
        c->slot[i].mult2 = 1;
    }
    for (int ch = 0; ch < 18; ch++) {
        c->ch[ch].pan_l = c->ch[ch].pan_r = 4096;
        refresh_channel(c, ch);
    }
    c->noise = 0x1F35A7;
}

struct opl_chip *oplc_create(void)
{
    struct opl_chip *c = kzalloc(sizeof *c);
    if (c)
        oplc_reset(c);
    return c;
}

void oplc_set_pan(struct opl_chip *c, int ch, u32 l, u32 r)
{
    c->ch[ch].pan_l = l;
    c->ch[ch].pan_r = r;
}

bool oplc_channel_idle(struct opl_chip *c, int ch)
{
    struct opl_slot *m = &c->slot[slot_index(ch, 0)], *k = &c->slot[slot_index(ch, 1)];
    if (k->state != EG_OFF)
        return false;
    return c->ch[ch].cnt == 0 || m->state == EG_OFF;
}

void oplc_channel_cut(struct opl_chip *c, int ch)
{
    for (int op = 0; op < 2; op++) {
        struct opl_slot *s = &c->slot[slot_index(ch, op)];
        s->key = 0;
        s->state = EG_OFF;
        s->env = ENV_MAX;
    }
    c->ch[ch].key = 0;
}

bool oplc_active(struct opl_chip *c)
{
    for (int i = 0; i < 36; i++)
        if (c->slot[i].state != EG_OFF)
            return true;
    return false;
}

/* ------------------------------------------------------------------ synthesis */
static inline void env_step(struct opl_slot *s)
{
    switch (s->state) {
    case EG_ATTACK: {
        if (s->rate_a >= 60) {
            s->env = 0;
            s->state = EG_DECAY;
            break;
        }
        u64 d = ((u64)(s->env + ATK_C) * atk_mul[s->rate_a]) >> 24;
        if (d >= s->env) {
            s->env = 0;
            s->state = EG_DECAY;
        } else {
            s->env -= (u32)d;
        }
        break;
    }
    case EG_DECAY:
        s->env += dec_inc[s->rate_d];
        if (s->env >= s->sl_env) {
            s->env = s->sl_env;
            s->state = EG_SUSTAIN;
        }
        break;
    case EG_SUSTAIN:
        if (s->egt)
            break;
        /* percussive envelope: keeps falling at the release rate */
        s->env += dec_inc[s->rate_r];
        if (s->env >= ENV_MAX) {
            s->env = ENV_MAX;
            s->state = EG_OFF;
        }
        break;
    case EG_RELEASE:
        s->env += dec_inc[s->rate_r];
        if (s->env >= ENV_MAX) {
            s->env = ENV_MAX;
            s->state = EG_OFF;
        }
        break;
    }
}

/* waveform value at a 10-bit phase; waveform 7 (derived square) is handled
 * through the attenuation in op_calc */
static inline s32 wave_value(u32 wave, u32 idx)
{
    switch (wave) {
    case 0:
        return snd_sine[idx];
    case 1:
        return idx < 512 ? snd_sine[idx] : 0;
    case 2:
        return snd_sine[idx & 511];
    case 3:
        return (idx & 256) ? 0 : snd_sine[idx & 255];
    case 4:
        return idx < 512 ? snd_sine[(idx << 1) & 1023] : 0;
    case 5:
        return idx < 512 ? snd_sine[(idx << 1) & 511] : 0;
    case 6:
        return idx < 512 ? 32767 : -32767;
    default:
        return idx < 512 ? 32767 : -32767;
    }
}

static inline s32 op_level(struct opl_slot *s, u32 idx, s32 w, u32 trem, bool ramp)
{
    env_step(s);
    u32 att = (s->env >> (ENV_SHIFT - 3)) + s->att_base + (s->am ? trem : 0);
    if (ramp)
        att += (idx < 512 ? idx : 1023 - idx) << 3;
    if (att >= ATT_SILENT)
        return 0;
    s32 g = snd_atten_gain[att & 255] >> (att >> 8);
    return (w * g) >> 18;
}

static inline s32 op_calc(struct opl_slot *s, u32 pmod, u32 trem, u32 wmask)
{
    u32 idx = ((s->phase + pmod) >> 22) & 1023;
    u32 wv = s->wave & wmask;
    return op_level(s, idx, wave_value(wv, idx), trem, wv == 7);
}

static inline void op_advance(struct opl_slot *s, s32 vib, int vshift)
{
    u32 inc = s->inc;
    if (s->vib)
        inc += (u32)((s32)(inc >> vshift) * vib);
    s->phase += inc;
}

static inline s32 feedback(struct opl_slot *s, u32 fb)
{
    return fb ? (s32)((u32)(s->out1 + s->out2) << (13 + fb)) : 0;
}

#define BLOCK 64

struct lfo_block {
    u16 trem[BLOCK];
    s16 vib[BLOCK];
    u8 noise[BLOCK];
    int vshift;
    u32 wmask;
};

static void lfo_prepare(struct opl_chip *c, struct lfo_block *lb, int n)
{
    /* tremolo 3.7 Hz, 1 dB or 4.8 dB; vibrato 6.1 Hz, 7 or 14 cents */
    u32 tdepth = (c->bd & 0x80) ? 204 : 43;
    lb->vshift = (c->bd & 0x40) ? 15 : 16;
    lb->wmask = (c->opl3) ? 7 : c->wse ? 3 : 0;
    for (int i = 0; i < n; i++) {
        c->am_phase += 360357u;         /* 3.7 Hz * 2^32 / 44100 */
        c->vib_phase += 591193u;        /* 6.07 Hz */
        u32 a = c->am_phase >> 16;      /* triangle 0..65535 */
        u32 tri = a < 32768 ? a * 2 : (65535 - a) * 2;
        lb->trem[i] = (u16)((tri * tdepth) >> 16);
        u32 v = c->vib_phase >> 22;     /* 0..1023 */
        s32 tv = v < 256 ? (s32)v : v < 768 ? 512 - (s32)v : (s32)v - 1024;
        lb->vib[i] = (s16)tv;
        /* 23-bit noise generator */
        u32 bit = ((c->noise >> 22) ^ (c->noise >> 17)) & 1;
        c->noise = ((c->noise << 1) | bit) & 0x7FFFFF;
        lb->noise[i] = (u8)bit;
    }
}

static inline void emit(s32 *acc, int i, s32 out, struct opl_chip *c, struct opl_channel *cp, s32 gain)
{
    u32 m = c->opl3 ? cp->outmask : 3;
    s32 v = out * gain;                 /* Q8 */
    if (m & 1)
        acc[i * 2] += (s32)(((s64)v * cp->pan_l) >> 20);
    if (m & 2)
        acc[i * 2 + 1] += (s32)(((s64)v * cp->pan_r) >> 20);
}

static bool channel_idle_all(struct opl_chip *c, int ch, bool four)
{
    if (c->slot[slot_index(ch, 0)].state != EG_OFF || c->slot[slot_index(ch, 1)].state != EG_OFF)
        return false;
    if (four && (c->slot[slot_index(ch + 3, 0)].state != EG_OFF || c->slot[slot_index(ch + 3, 1)].state != EG_OFF))
        return false;
    return true;
}

static void render_2op(struct opl_chip *c, int ch, struct lfo_block *lb, s32 *acc, int n, s32 gain)
{
    struct opl_channel *cp = &c->ch[ch];
    struct opl_slot *m = &c->slot[slot_index(ch, 0)], *k = &c->slot[slot_index(ch, 1)];
    for (int i = 0; i < n; i++) {
        u32 t = lb->trem[i];
        s32 o1 = op_calc(m, (u32)feedback(m, cp->fb), t, lb->wmask);
        m->out2 = m->out1;
        m->out1 = o1;
        s32 out = cp->cnt ? o1 + op_calc(k, 0, t, lb->wmask) : op_calc(k, (u32)o1 << 22, t, lb->wmask);
        op_advance(m, lb->vib[i], lb->vshift);
        op_advance(k, lb->vib[i], lb->vshift);
        emit(acc, i, out, c, cp, gain);
    }
}

static void render_4op(struct opl_chip *c, int ch, struct lfo_block *lb, s32 *acc, int n, s32 gain)
{
    struct opl_channel *cp = &c->ch[ch];
    struct opl_slot *s1 = &c->slot[slot_index(ch, 0)], *s2 = &c->slot[slot_index(ch, 1)];
    struct opl_slot *s3 = &c->slot[slot_index(ch + 3, 0)], *s4 = &c->slot[slot_index(ch + 3, 1)];
    int alg = cp->cnt | (c->ch[ch + 3].cnt << 1);
    u32 w = lb->wmask;
    for (int i = 0; i < n; i++) {
        u32 t = lb->trem[i];
        s32 o1 = op_calc(s1, (u32)feedback(s1, cp->fb), t, w);
        s1->out2 = s1->out1;
        s1->out1 = o1;
        s32 out, o2, o3;
        switch (alg) {
        case 0:     /* 1 -> 2 -> 3 -> 4 */
            o2 = op_calc(s2, (u32)o1 << 22, t, w);
            o3 = op_calc(s3, (u32)o2 << 22, t, w);
            out = op_calc(s4, (u32)o3 << 22, t, w);
            break;
        case 1:     /* 1 + (2 -> 3 -> 4) */
            o2 = op_calc(s2, 0, t, w);
            o3 = op_calc(s3, (u32)o2 << 22, t, w);
            out = o1 + op_calc(s4, (u32)o3 << 22, t, w);
            break;
        case 2:     /* (1 -> 2) + (3 -> 4) */
            o2 = op_calc(s2, (u32)o1 << 22, t, w);
            o3 = op_calc(s3, 0, t, w);
            out = o2 + op_calc(s4, (u32)o3 << 22, t, w);
            break;
        default:    /* 1 + (2 -> 3) + 4 */
            o2 = op_calc(s2, 0, t, w);
            o3 = op_calc(s3, (u32)o2 << 22, t, w);
            out = o1 + o3 + op_calc(s4, 0, t, w);
            break;
        }
        s32 v = lb->vib[i];
        op_advance(s1, v, lb->vshift);
        op_advance(s2, v, lb->vshift);
        op_advance(s3, v, lb->vshift);
        op_advance(s4, v, lb->vshift);
        emit(acc, i, out, c, cp, gain);
    }
}

/* rhythm section: channels 7 and 8 of bank 0 become hi-hat, snare, tom-tom
 * and cymbal (channel 6, the bass drum, is rendered as a normal voice) */
static void render_rhythm(struct opl_chip *c, struct lfo_block *lb, s32 *acc, int n, s32 gain)
{
    struct opl_slot *hh = &c->slot[13], *sd = &c->slot[16], *tt = &c->slot[14], *tc = &c->slot[17];
    if (hh->state == EG_OFF && sd->state == EG_OFF && tt->state == EG_OFF && tc->state == EG_OFF)
        return;
    struct opl_channel *c7 = &c->ch[7], *c8 = &c->ch[8];
    for (int i = 0; i < n; i++) {
        u32 t = lb->trem[i];
        u32 nz = lb->noise[i];
        u32 p13 = hh->phase, p17 = tc->phase;
        /* metallic square built from high phase bits of the two operators */
        u32 metal = (((p13 >> 31) ^ (p13 >> 29)) | ((p13 >> 28) ^ (p17 >> 30)) | (p17 >> 28)) & 1;
        s32 h = op_level(hh, p13 >> 22, (metal ^ nz) ? 24000 : -24000, t, false);
        u32 sidx = sd->phase >> 22;
        s32 s = op_level(sd, sidx, (snd_sine[sidx] >> 1) + (nz ? 11000 : -11000), t, false);
        s32 m = op_calc(tt, 0, t, lb->wmask);
        s32 y = op_level(tc, p17 >> 22, metal ? 24000 : -24000, t, false);
        s32 v = lb->vib[i];
        op_advance(hh, v, lb->vshift);
        op_advance(sd, v, lb->vshift);
        op_advance(tt, v, lb->vshift);
        op_advance(tc, v, lb->vshift);
        emit(acc, i, (h + s) * 2, c, c7, gain);
        emit(acc, i, (m + y) * 2, c, c8, gain);
    }
}

void oplc_render(struct opl_chip *c, s32 *acc, int frames, s32 gain)
{
    struct lfo_block lb;
    while (frames > 0) {
        int n = MIN(frames, BLOCK);
        lfo_prepare(c, &lb, n);
        bool rhythm = (c->bd & 0x20) != 0;
        int nch = c->opl3 ? 18 : 9;
        for (int ch = 0; ch < nch; ch++) {
            if (fourop_second(c, ch))
                continue;
            if (rhythm && ch >= 7 && ch <= 8)
                continue;
            bool four = fourop_first(c, ch);
            if (channel_idle_all(c, ch, four))
                continue;
            if (four)
                render_4op(c, ch, &lb, acc, n, gain);
            else
                render_2op(c, ch, &lb, acc, n, rhythm && ch == 6 ? gain * 2 : gain);
        }
        if (rhythm)
            render_rhythm(c, &lb, acc, n, gain);
        acc += n * 2;
        frames -= n;
    }
}
