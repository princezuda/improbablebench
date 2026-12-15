/* Internals of the sound subsystem (kernel/sound + drivers/sb16.c).
 *
 * Everything is integer arithmetic: the kernel is built without FPU/SSE
 * registers, so the synthesiser and the resampler work in fixed point. */
#ifndef INF_SND_INT_H
#define INF_SND_INT_H
#include "kernel.h"
#include "sound.h"

#define SND_OUT_RATE    44100u      /* output rate of the whole mix */
#define SND_CHUNK       256         /* frames mixed per step of the mixer thread */
#define SND_BLOCK_FRAMES 1024u     /* frames per DMA block, one interrupt each (23 ms) */
#define SND_BLOCKS      16          /* blocks in the DMA ring (372 ms) */
#define SND_FILL_AHEAD  1           /* blocks kept filled ahead of the one playing */

/* ------------------------------------------------------------ fixed point */
void sndmath_init(void);
extern s16 snd_sine[1024];                  /* one full cycle, +-32767 */
extern u16 snd_atten_gain[256];             /* 2^(-i/256) in Q15 */
u32 snd_exp2_q16(s32 x_q16);                /* 2^(x/65536) in Q16, x in -16..+15 octaves */
s32 snd_log2_q16(u32 v);                    /* log2(v) in Q16, v >= 1 */
static inline s32 snd_clip16(s32 v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

/* ------------------------------------------------------------ FM synthesiser */
struct opl_chip;
struct opl_chip *oplc_create(void);
void oplc_reset(struct opl_chip *c);
void oplc_write(struct opl_chip *c, u32 reg, u8 v);
u8 oplc_reg(struct opl_chip *c, u32 reg);
u8 oplc_status(struct opl_chip *c);
/* add `frames` stereo frames (at SND_OUT_RATE) scaled by gain (Q8) to acc */
void oplc_render(struct opl_chip *c, s32 *acc, int frames, s32 gain);
bool oplc_active(struct opl_chip *c);               /* any operator sounding */
/* GM extensions (not visible through the register file) */
void oplc_set_pan(struct opl_chip *c, int ch, u32 left_q12, u32 right_q12);
bool oplc_channel_idle(struct opl_chip *c, int ch); /* carrier envelope finished */
void oplc_channel_cut(struct opl_chip *c, int ch);  /* silence at once */

/* ------------------------------------------------------------ General MIDI */
void gm_init(void);
void gm_render(s32 *acc, int frames);
void gm_reset(void);
bool gm_active(void);

/* ------------------------------------------------------------ mixer <-> hardware */
/* The SB16 driver, from its interrupt handler (and at start): the card has
 * played `out` frames since the output started; fill a block with `frames`
 * stereo s16 frames that start playing at output frame `out`; `blocks`
 * blocks played silence because the card reached them before they were
 * filled. Output frames count everything the card plays, so they are
 * places in a recording of it. */
void snd_hw_played(u32 out);
void snd_hw_fill(s16 *dst, u32 frames, u32 out);
void snd_hw_late(u32 blocks);
void snd_hw_relap(u32 frames);      /* the blocks handed out play `frames` later than said */

struct sb16_hw {
    bool present;
    u16 base;
    int irq, dma8, dma16;
    u8 ver_major, ver_minor;
    int devid;
    volatile u32 irqs;              /* interrupts serviced (one may stand for several blocks) */
};
extern struct sb16_hw sb16;
bool sb16_detect(void);
bool sb16_start(u32 rate, u32 block_frames);
void sb16_stop(void);
void sb16_set_volume(u32 left, u32 right);  /* 0..65535, hardware mixer */

/* stream helpers used by the system call layer */
int snd_write_ex(int id, const void *src, u32 bytes, bool block, u32 timeout_ms, bool user);
void snd_status(int id, u64 *played, u32 *queued, u32 *ring, u32 *unmixed);
u32 snd_underruns(void);
u32 snd_output_frames(void);

/* boot self test (sndtest.c) */
void sound_selftest_start(void);

#endif
