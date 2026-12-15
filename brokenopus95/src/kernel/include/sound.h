/* Kernel-internal sound interface. The sound subsystem (kernel/sound)
 * owns the hardware (SB16 DSP + DMA, OPL) and mixes every open stream into
 * one output. Both the Win32 side (SYS_WAVE_* through sys_sound) and the
 * DOS virtual machines (their virtual Sound Blaster and AdLib) play through
 * these calls, so a DOS game and a Windows program can sound at once. */
#ifndef INF_SOUND_H
#define INF_SOUND_H
#include "types.h"

/* PCM streams: 8 or 16 bit, mono or stereo, any rate 4000..48000.
 * snd_write copies the data and returns the bytes accepted; with
 * block=false it never sleeps (use from IRQ-free kernel paths). */
int snd_open(u32 rate, u32 channels, u32 bits);
int snd_write(int stream, const void *buf, u32 bytes, bool block);
u32 snd_queued(int stream);                 /* bytes not yet played */
u64 snd_played(int stream);                 /* bytes played since open */
void snd_reset(int stream);                 /* drop queued data */
void snd_close(int stream);
void snd_volume(int stream, u32 left, u32 right);   /* 0..65535 */

/* FM synthesis (OPL2/OPL3 register file; bank 1 registers are 0x100+).
 * Rendered in software into the mix, so it works with or without an FM
 * chip on the host. A DOS VM's AdLib ports land here. */
void opl_write(u32 reg, u32 val);
u8 opl_status(void);                        /* timer flags, as read from port 0x388 */
void opl_reset(void);

/* General MIDI short messages rendered through the FM synth */
void midi_short(u32 msg);

void sound_init(void);
bool sound_present(void);                   /* a real output device was found */

/* additions (sound subsystem) */
void snd_pause(int stream, bool pause);     /* stop/resume consuming the stream */
u32 snd_free(int stream);                   /* bytes snd_write can take without waiting */
void snd_master_volume(u32 left, u32 right);        /* 0..65535, whole mix */
void snd_get_master(u32 *left, u32 *right);
u32 snd_output_rate(void);                  /* rate of the mix (44100) */

#endif
