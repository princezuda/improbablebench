/*
 * General MIDI on the FM synthesiser. A private OPL3-mode chip (18 two-
 * operator voices) plays short MIDI messages: 16 channels with program,
 * volume, expression, pan, sustain pedal, modulation, pitch bend (with the
 * bend-range RPN) and the channel-mode messages; channel 10 is the drum kit.
 *
 * The instrument table below was designed for this synthesiser: every
 * program is one modulator/carrier pair. Drums are pitched patches played
 * at a fixed note.
 */
#include "snd_int.h"

/* operator flags, as in register 0x20: tremolo, vibrato, sustain, key scale rate */
#define A 0x80
#define V 0x40
#define S 0x20
#define K 0x10

/* one operator: attack, decay, sustain level, release, multiplier register
 * value, total level, waveform, flags (low 2 bits = key scale level) */
#define OP(ar, dr, sl, rr, mul, tl, ws, fl)                                                                          \
    { (u8)(((fl) & 0xF0) | (mul)), (u8)((((fl) & 3) << 6) | (tl)), (u8)(((ar) << 4) | (dr)), (u8)(((sl) << 4) | (rr)), \
      (u8)(ws) }
#define PATCH(m, c, fb, cnt, tr) { m, c, (u8)(((fb) << 1) | (cnt)), (s8)(tr) }

struct gm_patch {
    u8 m[5], c[5];          /* modulator and carrier: 0x20, 0x40, 0x60, 0x80, 0xE0 */
    u8 fbc;                 /* feedback << 1 | connection */
    s8 tr;                  /* melodic: transpose in semitones; drums: note to sound */
};

static const struct gm_patch melodic[128] = {
    /* piano */
    PATCH(OP(15, 3, 15, 7, 1, 32, 0, K | 2), OP(15, 2, 15, 7, 1, 0, 0, K), 3, 0, 0),       /* acoustic grand */
    PATCH(OP(15, 3, 15, 7, 1, 26, 0, K | 2), OP(15, 2, 15, 7, 1, 0, 0, K), 4, 0, 0),       /* bright acoustic */
    PATCH(OP(15, 3, 15, 7, 1, 28, 0, K), OP(15, 2, 15, 7, 1, 0, 0, K), 5, 0, 0),           /* electric grand */
    PATCH(OP(15, 3, 15, 7, 1, 30, 0, K), OP(15, 2, 15, 7, 1, 0, 0, K | V), 4, 0, 0),       /* honky-tonk */
    PATCH(OP(15, 6, 15, 7, 1, 36, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 1, 0, 0),           /* electric piano 1 */
    PATCH(OP(15, 7, 15, 8, 14, 40, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 0, 0, 0),          /* electric piano 2 */
    PATCH(OP(15, 4, 15, 6, 1, 20, 0, K), OP(15, 4, 15, 6, 1, 2, 0, K), 6, 0, 0),           /* harpsichord */
    PATCH(OP(15, 5, 15, 7, 2, 24, 0, K), OP(15, 4, 15, 7, 1, 0, 1, K), 5, 0, 0),           /* clavinet */
    /* chromatic percussion */
    PATCH(OP(15, 5, 15, 6, 4, 34, 0, K), OP(15, 4, 15, 6, 1, 0, 0, K), 0, 0, 0),           /* celesta */
    PATCH(OP(15, 6, 15, 6, 7, 38, 0, K), OP(15, 5, 15, 6, 2, 0, 0, K), 0, 0, 0),           /* glockenspiel */
    PATCH(OP(15, 5, 15, 6, 9, 36, 0, K), OP(15, 5, 15, 6, 2, 0, 0, K), 0, 0, 0),           /* music box */
    PATCH(OP(15, 4, 15, 6, 4, 40, 0, K | A), OP(15, 3, 15, 6, 1, 0, 0, K | A), 0, 0, 0),   /* vibraphone */
    PATCH(OP(15, 7, 15, 7, 4, 30, 0, K), OP(15, 6, 15, 6, 1, 0, 0, K), 0, 0, 0),           /* marimba */
    PATCH(OP(15, 8, 15, 8, 3, 28, 0, K), OP(15, 7, 15, 7, 1, 0, 0, K), 0, 0, 12),          /* xylophone */
    PATCH(OP(15, 3, 15, 5, 7, 34, 0, K), OP(15, 2, 15, 5, 2, 0, 0, K), 0, 0, 0),           /* tubular bells */
    PATCH(OP(15, 4, 15, 6, 1, 24, 0, K), OP(15, 3, 15, 6, 1, 2, 0, K), 5, 0, 0),           /* dulcimer */
    /* organ */
    PATCH(OP(15, 0, 0, 8, 1, 4, 0, S), OP(15, 0, 0, 8, 2, 8, 0, S), 2, 1, 0),              /* drawbar */
    PATCH(OP(15, 0, 0, 8, 1, 4, 0, S), OP(15, 6, 15, 8, 3, 4, 0, 0), 1, 1, 0),             /* percussive */
    PATCH(OP(15, 0, 0, 8, 1, 24, 0, S | V), OP(15, 0, 0, 8, 1, 2, 0, S | V), 5, 0, 0),     /* rock */
    PATCH(OP(11, 0, 0, 6, 1, 6, 0, S), OP(11, 0, 0, 6, 2, 6, 0, S), 4, 1, 0),              /* church */
    PATCH(OP(13, 0, 0, 7, 2, 28, 0, S), OP(13, 0, 0, 7, 1, 0, 0, S), 2, 0, 0),             /* reed organ */
    PATCH(OP(11, 0, 0, 7, 2, 26, 0, S), OP(12, 0, 0, 7, 1, 0, 0, S | V), 3, 0, 0),         /* accordion */
    PATCH(OP(11, 0, 0, 7, 2, 24, 0, S), OP(10, 0, 0, 7, 1, 0, 0, S | V), 4, 0, 0),         /* harmonica */
    PATCH(OP(11, 0, 0, 7, 1, 26, 0, S), OP(12, 0, 0, 7, 1, 2, 0, S | V), 5, 0, 0),         /* tango accordion */
    /* guitar */
    PATCH(OP(15, 6, 15, 7, 2, 36, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 3, 0, 0),           /* nylon */
    PATCH(OP(15, 4, 15, 7, 1, 28, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 5, 0, 0),           /* steel */
    PATCH(OP(15, 4, 15, 7, 1, 36, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 1, 0, 0),           /* jazz */
    PATCH(OP(15, 4, 15, 7, 3, 38, 0, K), OP(15, 2, 15, 7, 1, 0, 0, K), 3, 0, 0),           /* clean electric */
    PATCH(OP(15, 7, 15, 8, 1, 28, 0, K), OP(15, 8, 15, 9, 1, 0, 0, K), 4, 0, 0),           /* muted */
    PATCH(OP(15, 2, 2, 7, 1, 16, 0, S), OP(15, 2, 4, 7, 1, 0, 0, S), 6, 0, 0),             /* overdriven */
    PATCH(OP(15, 1, 1, 7, 1, 12, 0, S), OP(15, 1, 3, 7, 1, 0, 0, S), 7, 0, 0),             /* distortion */
    PATCH(OP(15, 4, 15, 6, 2, 44, 0, K), OP(15, 3, 15, 6, 2, 0, 0, K), 0, 0, 0),           /* harmonics */
    /* bass */
    PATCH(OP(15, 5, 15, 7, 1, 30, 0, K), OP(15, 3, 15, 7, 1, 0, 0, K), 2, 0, 0),           /* acoustic */
    PATCH(OP(15, 4, 6, 7, 1, 30, 0, S), OP(15, 2, 3, 7, 1, 0, 0, S), 3, 0, 0),             /* finger */
    PATCH(OP(15, 5, 15, 7, 1, 24, 0, K), OP(15, 2, 4, 7, 1, 0, 0, S), 4, 0, 0),            /* pick */
    PATCH(OP(12, 3, 4, 7, 1, 34, 0, S), OP(13, 2, 2, 7, 1, 0, 0, S), 1, 0, 0),             /* fretless */
    PATCH(OP(15, 6, 15, 7, 2, 24, 0, K), OP(15, 3, 4, 7, 1, 0, 0, S), 5, 0, 0),            /* slap 1 */
    PATCH(OP(15, 5, 15, 7, 3, 26, 0, K), OP(15, 3, 4, 7, 1, 0, 0, S), 5, 0, 0),            /* slap 2 */
    PATCH(OP(15, 3, 4, 7, 1, 20, 0, S), OP(15, 2, 2, 8, 1, 0, 0, S), 6, 0, 0),             /* synth bass 1 */
    PATCH(OP(15, 5, 8, 7, 2, 24, 0, S), OP(15, 2, 2, 8, 1, 0, 0, S), 5, 0, 0),             /* synth bass 2 */
    /* strings */
    PATCH(OP(8, 1, 1, 6, 1, 28, 0, S | V), OP(7, 1, 1, 6, 1, 0, 0, S | V), 5, 0, 0),       /* violin */
    PATCH(OP(8, 1, 1, 6, 1, 30, 0, S | V), OP(7, 1, 1, 6, 1, 0, 0, S | V), 4, 0, 0),       /* viola */
    PATCH(OP(7, 1, 1, 6, 1, 30, 0, S | V), OP(6, 1, 1, 6, 1, 0, 0, S | V), 4, 0, 0),       /* cello */
    PATCH(OP(6, 1, 1, 6, 1, 28, 0, S), OP(6, 1, 1, 6, 1, 0, 0, S | V), 3, 0, 0),           /* contrabass */
    PATCH(OP(8, 0, 0, 6, 1, 30, 0, S | A), OP(8, 0, 0, 6, 1, 0, 0, S | A), 4, 0, 0),       /* tremolo strings */
    PATCH(OP(15, 6, 15, 7, 1, 30, 0, K), OP(15, 5, 15, 7, 1, 0, 0, K), 2, 0, 0),           /* pizzicato */
    PATCH(OP(15, 5, 15, 6, 2, 38, 0, K), OP(15, 3, 15, 6, 1, 0, 0, K), 1, 0, 0),           /* harp */
    PATCH(OP(15, 5, 15, 5, 1, 36, 0, K), OP(15, 3, 15, 5, 1, 0, 0, K), 3, 0, 0),           /* timpani */
    /* ensemble */
    PATCH(OP(5, 1, 1, 5, 1, 32, 0, S | V), OP(6, 0, 0, 5, 1, 0, 0, S | V), 4, 0, 0),       /* strings 1 */
    PATCH(OP(5, 1, 1, 5, 1, 32, 0, S | V), OP(4, 0, 0, 5, 1, 0, 0, S | V), 3, 0, 0),       /* strings 2 */
    PATCH(OP(6, 1, 1, 6, 1, 26, 0, S), OP(6, 0, 0, 6, 1, 0, 0, S | V), 5, 0, 0),           /* synth strings 1 */
    PATCH(OP(5, 1, 1, 5, 2, 30, 0, S), OP(5, 0, 0, 5, 1, 0, 0, S), 4, 0, 0),              /* synth strings 2 */
    PATCH(OP(5, 1, 2, 5, 2, 36, 0, S | V), OP(5, 0, 0, 5, 1, 0, 0, S | V), 1, 0, 0),       /* choir aahs */
    PATCH(OP(5, 1, 1, 5, 1, 44, 0, S | V), OP(5, 0, 0, 5, 1, 0, 0, S | V), 0, 0, 0),       /* voice oohs */
    PATCH(OP(6, 1, 1, 6, 4, 40, 0, S | V), OP(6, 0, 0, 6, 1, 0, 0, S | V), 2, 0, 0),       /* synth voice */
    PATCH(OP(15, 4, 15, 6, 1, 16, 0, K), OP(15, 4, 15, 6, 1, 0, 0, K), 6, 0, 0),           /* orchestra hit */
    /* brass */
    PATCH(OP(10, 2, 2, 7, 1, 22, 0, S | V), OP(11, 1, 1, 7, 1, 0, 0, S | V), 5, 0, 0),     /* trumpet */
    PATCH(OP(9, 2, 2, 7, 1, 24, 0, S), OP(10, 1, 1, 7, 1, 0, 0, S), 4, 0, 0),              /* trombone */
    PATCH(OP(9, 2, 3, 7, 1, 28, 0, S), OP(10, 1, 1, 7, 1, 0, 0, S), 2, 0, 0),              /* tuba */
    PATCH(OP(11, 3, 4, 7, 1, 20, 0, S), OP(11, 2, 2, 7, 1, 4, 1, S), 6, 0, 0),             /* muted trumpet */
    PATCH(OP(8, 2, 3, 6, 1, 30, 0, S), OP(8, 1, 1, 6, 1, 0, 0, S), 2, 0, 0),               /* french horn */
    PATCH(OP(10, 2, 2, 7, 1, 22, 0, S | V), OP(10, 1, 1, 7, 1, 0, 0, S | V), 6, 0, 0),     /* brass section */
    PATCH(OP(12, 3, 3, 7, 1, 18, 0, S), OP(12, 2, 2, 7, 1, 0, 0, S), 6, 0, 0),             /* synth brass 1 */
    PATCH(OP(8, 2, 2, 7, 1, 22, 0, S), OP(9, 1, 1, 7, 1, 0, 0, S), 5, 0, 0),               /* synth brass 2 */
    /* reed */
    PATCH(OP(11, 2, 2, 7, 1, 24, 0, S | V), OP(11, 1, 1, 7, 1, 0, 0, S | V), 5, 0, 0),     /* soprano sax */
    PATCH(OP(11, 2, 2, 7, 1, 22, 0, S | V), OP(11, 1, 1, 7, 1, 0, 0, S | V), 5, 0, 0),     /* alto sax */
    PATCH(OP(10, 2, 2, 7, 1, 22, 0, S | V), OP(11, 1, 1, 7, 1, 0, 0, S | V), 6, 0, 0),     /* tenor sax */
    PATCH(OP(10, 2, 3, 7, 1, 22, 0, S), OP(10, 1, 1, 7, 1, 0, 0, S), 6, 0, 0),             /* baritone sax */
    PATCH(OP(11, 1, 1, 7, 1, 28, 0, S | V), OP(11, 0, 0, 7, 1, 0, 1, S | V), 3, 0, 0),     /* oboe */
    PATCH(OP(10, 1, 1, 7, 1, 30, 0, S | V), OP(10, 0, 0, 7, 1, 0, 1, S | V), 2, 0, 0),     /* english horn */
    PATCH(OP(10, 1, 1, 7, 2, 26, 0, S), OP(10, 0, 0, 7, 1, 0, 0, S), 3, 0, 0),             /* bassoon */
    PATCH(OP(11, 1, 1, 7, 2, 30, 0, S | V), OP(11, 0, 0, 7, 1, 0, 0, S | V), 0, 0, 0),     /* clarinet */
    /* pipe */
    PATCH(OP(11, 1, 1, 7, 1, 42, 0, S | V), OP(11, 0, 0, 7, 1, 0, 0, S | V), 0, 0, 0),     /* piccolo */
    PATCH(OP(10, 1, 1, 7, 1, 42, 0, S | V), OP(10, 0, 0, 7, 1, 0, 0, S | V), 1, 0, 0),     /* flute */
    PATCH(OP(10, 1, 1, 7, 2, 40, 0, S), OP(10, 0, 0, 7, 1, 0, 0, S), 0, 0, 0),             /* recorder */
    PATCH(OP(9, 1, 1, 7, 1, 40, 0, S | V), OP(9, 0, 0, 7, 1, 0, 0, S | V), 4, 0, 0),       /* pan flute */
    PATCH(OP(8, 1, 1, 7, 1, 40, 0, S), OP(8, 0, 0, 7, 1, 0, 0, S | V), 5, 0, 0),           /* blown bottle */
    PATCH(OP(9, 2, 2, 7, 1, 36, 0, S | V), OP(9, 0, 0, 7, 1, 0, 0, S | V), 6, 0, 0),       /* shakuhachi */
    PATCH(OP(11, 0, 0, 7, 1, 63, 0, S | V), OP(11, 0, 0, 7, 1, 0, 0, S | V), 0, 0, 12),    /* whistle */
    PATCH(OP(10, 0, 0, 7, 1, 50, 0, S | V), OP(10, 0, 0, 7, 1, 0, 0, S | V), 0, 0, 0),     /* ocarina */
    /* synth lead */
    PATCH(OP(15, 0, 0, 7, 1, 63, 0, S), OP(15, 0, 0, 7, 1, 6, 6, S), 0, 0, 0),             /* square */
    PATCH(OP(15, 0, 0, 7, 1, 20, 0, S), OP(15, 0, 0, 7, 1, 0, 0, S), 6, 0, 0),             /* sawtooth */
    PATCH(OP(12, 0, 0, 7, 2, 40, 0, S | V), OP(12, 0, 0, 7, 1, 0, 0, S | V), 3, 1, 0),     /* calliope */
    PATCH(OP(15, 6, 15, 7, 4, 30, 0, 0), OP(12, 0, 0, 7, 1, 0, 0, S), 4, 0, 0),            /* chiff */
    PATCH(OP(15, 1, 1, 7, 1, 14, 0, S), OP(15, 1, 2, 7, 1, 0, 0, S), 7, 0, 0),             /* charang */
    PATCH(OP(8, 1, 1, 7, 2, 36, 0, S | V), OP(8, 0, 0, 7, 1, 0, 0, S | V), 2, 0, 0),       /* voice */
    PATCH(OP(15, 0, 0, 7, 3, 8, 0, S), OP(15, 0, 0, 7, 2, 0, 0, S), 3, 1, -12),            /* fifths */
    PATCH(OP(15, 1, 1, 7, 1, 16, 0, S), OP(15, 1, 1, 7, 1, 0, 0, S), 6, 0, 0),             /* bass + lead */
    /* synth pad */
    PATCH(OP(6, 2, 4, 5, 2, 34, 0, S | V), OP(5, 1, 1, 5, 1, 0, 0, S | V), 3, 0, 0),       /* new age */
    PATCH(OP(4, 1, 1, 5, 1, 36, 0, S | V), OP(4, 0, 0, 5, 1, 0, 0, S | V), 3, 0, 0),       /* warm */
    PATCH(OP(8, 2, 3, 6, 1, 26, 0, S), OP(8, 1, 1, 6, 1, 0, 0, S), 5, 0, 0),               /* polysynth */
    PATCH(OP(4, 1, 1, 5, 2, 38, 0, S | V), OP(4, 0, 0, 5, 1, 0, 0, S | V), 1, 0, 0),       /* choir */
    PATCH(OP(3, 1, 1, 5, 1, 34, 0, S), OP(3, 0, 0, 5, 1, 0, 0, S | V), 4, 0, 0),           /* bowed */
    PATCH(OP(5, 1, 2, 5, 5, 34, 0, S), OP(5, 0, 0, 5, 1, 0, 0, S), 2, 0, 0),               /* metallic */
    PATCH(OP(4, 1, 1, 5, 3, 40, 0, S | V), OP(4, 0, 0, 5, 1, 0, 0, S | V), 2, 0, 0),       /* halo */
    PATCH(OP(2, 0, 0, 5, 1, 20, 0, S), OP(6, 0, 0, 5, 1, 0, 0, S), 5, 0, 0),               /* sweep */
    /* synth effects */
    PATCH(OP(15, 4, 15, 5, 7, 30, 0, K), OP(15, 3, 15, 5, 3, 0, 0, K), 6, 0, 0),           /* rain */
    PATCH(OP(4, 1, 1, 5, 1, 32, 0, S | V), OP(3, 0, 0, 5, 1, 0, 0, S | V), 5, 0, 0),       /* soundtrack */
    PATCH(OP(15, 4, 15, 5, 9, 34, 0, K), OP(15, 3, 15, 5, 2, 0, 0, K), 0, 0, 0),           /* crystal */
    PATCH(OP(12, 3, 3, 5, 1, 28, 0, S), OP(10, 2, 2, 5, 1, 0, 0, S | V), 4, 0, 0),         /* atmosphere */
    PATCH(OP(10, 1, 1, 5, 4, 26, 0, S | V), OP(10, 0, 0, 5, 2, 0, 0, S | V), 4, 0, 0),     /* brightness */
    PATCH(OP(3, 1, 1, 5, 0, 24, 0, S | V | A), OP(4, 0, 0, 5, 1, 0, 0, S | V), 6, 0, 0),   /* goblins */
    PATCH(OP(12, 2, 4, 5, 2, 30, 0, S), OP(12, 2, 3, 4, 1, 0, 0, S | V), 3, 0, 0),         /* echoes */
    PATCH(OP(5, 1, 1, 5, 7, 28, 0, S | V | A), OP(5, 0, 0, 5, 1, 0, 0, S | V), 5, 0, 0),   /* sci-fi */
    /* ethnic */
    PATCH(OP(15, 3, 15, 6, 1, 20, 0, K), OP(15, 2, 15, 6, 1, 0, 1, K), 6, 0, 0),           /* sitar */
    PATCH(OP(15, 5, 15, 7, 1, 24, 0, K), OP(15, 5, 15, 7, 1, 0, 0, K), 5, 0, 0),           /* banjo */
    PATCH(OP(15, 6, 15, 7, 2, 26, 0, K), OP(15, 5, 15, 7, 1, 0, 0, K), 6, 0, 0),           /* shamisen */
    PATCH(OP(15, 5, 15, 6, 1, 30, 0, K), OP(15, 4, 15, 6, 1, 0, 0, K), 4, 0, 0),           /* koto */
    PATCH(OP(15, 7, 15, 7, 4, 36, 0, K), OP(15, 5, 15, 7, 1, 0, 0, K), 0, 0, 0),           /* kalimba */
    PATCH(OP(11, 0, 0, 7, 1, 18, 0, S), OP(11, 0, 0, 7, 1, 0, 0, S), 6, 0, 0),             /* bagpipe */
    PATCH(OP(9, 1, 1, 6, 1, 26, 0, S | V), OP(9, 1, 1, 6, 1, 0, 0, S | V), 5, 0, 0),       /* fiddle */
    PATCH(OP(10, 1, 1, 7, 1, 22, 0, S | V), OP(10, 0, 0, 7, 1, 0, 1, S | V), 5, 0, 0),     /* shanai */
    /* percussive */
    PATCH(OP(15, 5, 15, 6, 7, 34, 0, K), OP(15, 4, 15, 6, 4, 0, 0, K), 0, 0, 0),           /* tinkle bell */
    PATCH(OP(15, 6, 15, 6, 5, 32, 0, K), OP(15, 5, 15, 6, 2, 0, 0, K), 0, 0, 0),           /* agogo */
    PATCH(OP(15, 5, 15, 6, 3, 34, 0, K), OP(15, 4, 15, 6, 1, 0, 0, K), 2, 0, 0),           /* steel drums */
    PATCH(OP(15, 9, 15, 9, 3, 30, 0, K), OP(15, 8, 15, 8, 1, 0, 0, K), 0, 0, 12),          /* woodblock */
    PATCH(OP(15, 6, 15, 6, 1, 28, 0, K), OP(15, 5, 15, 5, 1, 0, 0, K), 6, 0, 0),           /* taiko */
    PATCH(OP(15, 6, 15, 6, 1, 32, 0, K), OP(15, 5, 15, 6, 1, 0, 0, K), 3, 0, 0),           /* melodic tom */
    PATCH(OP(15, 5, 15, 6, 1, 30, 0, K), OP(15, 5, 15, 6, 1, 0, 0, K), 4, 0, 0),           /* synth drum */
    PATCH(OP(3, 0, 0, 12, 14, 8, 0, S), OP(3, 0, 0, 12, 1, 0, 0, S), 7, 0, 0),             /* reverse cymbal */
    /* sound effects */
    PATCH(OP(15, 8, 15, 8, 14, 16, 0, 0), OP(15, 8, 15, 8, 3, 4, 0, 0), 7, 0, 0),          /* fret noise */
    PATCH(OP(10, 0, 0, 8, 14, 10, 0, S), OP(10, 0, 0, 8, 1, 6, 0, S), 7, 0, 0),            /* breath noise */
    PATCH(OP(2, 0, 0, 4, 14, 8, 0, S | A), OP(2, 0, 0, 4, 1, 4, 0, S | A), 7, 0, 0),       /* seashore */
    PATCH(OP(12, 0, 0, 7, 1, 40, 0, S | V), OP(12, 0, 0, 7, 4, 0, 0, S | V), 0, 0, 0),     /* bird tweet */
    PATCH(OP(15, 0, 0, 8, 5, 28, 0, S | A), OP(15, 0, 0, 8, 4, 0, 0, S | A), 0, 0, 0),     /* telephone */
    PATCH(OP(10, 0, 0, 8, 0, 12, 0, S | A), OP(10, 0, 0, 8, 1, 0, 0, S | A), 7, 0, -24),   /* helicopter */
    PATCH(OP(6, 0, 0, 6, 14, 6, 0, S | A), OP(6, 0, 0, 6, 3, 4, 0, S | A), 7, 0, 0),       /* applause */
    PATCH(OP(15, 7, 15, 8, 14, 0, 0, 0), OP(15, 6, 15, 7, 1, 0, 0, 0), 7, 0, -12),         /* gunshot */
};

/* percussion templates */
#define KICK(n)      PATCH(OP(15, 9, 15, 9, 1, 20, 0, 0), OP(15, 6, 15, 6, 1, 0, 0, 0), 4, 0, n)
#define SNARE(n)     PATCH(OP(15, 8, 15, 8, 14, 0, 0, 0), OP(15, 7, 15, 7, 1, 0, 0, 0), 7, 0, n)
#define TOM(n)       PATCH(OP(15, 7, 15, 7, 1, 30, 0, 0), OP(15, 6, 15, 6, 1, 0, 0, 0), 3, 0, n)
#define HAT(d, n)    PATCH(OP(15, d, 15, d, 14, 0, 0, 0), OP(15, d, 15, d, 1, 2, 0, 0), 7, 0, n)
#define CYMBAL(d, n) PATCH(OP(15, d, 15, d, 14, 0, 0, 0), OP(15, d, 15, d, 1, 0, 0, 0), 7, 0, n)
#define HAND(d, n)   PATCH(OP(15, d, 15, d, 1, 34, 0, 0), OP(15, (d) - 1, 15, (d) - 1, 1, 0, 0, 0), 2, 0, n)
#define BELL(d, n)   PATCH(OP(15, d, 15, d, 7, 36, 0, 0), OP(15, d, 15, d, 2, 0, 0, 0), 0, 0, n)

/* GM percussion key map, notes 35..81 */
static const struct gm_patch drums[47] = {
    KICK(31),                                                                           /* 35 acoustic bass drum */
    KICK(33),                                                                           /* 36 bass drum 1 */
    PATCH(OP(15, 9, 15, 9, 3, 20, 0, 0), OP(15, 9, 15, 9, 1, 0, 0, 0), 5, 0, 72),       /* 37 side stick */
    SNARE(60),                                                                          /* 38 acoustic snare */
    PATCH(OP(15, 8, 15, 8, 14, 4, 0, 0), OP(15, 8, 15, 8, 3, 0, 0, 0), 7, 0, 66),       /* 39 hand clap */
    SNARE(64),                                                                          /* 40 electric snare */
    TOM(43),                                                                            /* 41 low floor tom */
    HAT(10, 96),                                                                        /* 42 closed hi-hat */
    TOM(47),                                                                            /* 43 high floor tom */
    HAT(11, 96),                                                                        /* 44 pedal hi-hat */
    TOM(50),                                                                            /* 45 low tom */
    HAT(7, 96),                                                                         /* 46 open hi-hat */
    TOM(53),                                                                            /* 47 low-mid tom */
    TOM(57),                                                                            /* 48 hi-mid tom */
    CYMBAL(5, 84),                                                                      /* 49 crash 1 */
    TOM(60),                                                                            /* 50 high tom */
    PATCH(OP(15, 6, 15, 6, 14, 8, 0, 0), OP(15, 5, 15, 5, 7, 2, 0, 0), 5, 0, 80),       /* 51 ride 1 */
    CYMBAL(5, 88),                                                                      /* 52 chinese cymbal */
    BELL(5, 84),                                                                        /* 53 ride bell */
    PATCH(OP(15, 8, 15, 8, 14, 0, 0, 0), OP(15, 7, 15, 7, 1, 0, 0, 0), 7, 0, 100),      /* 54 tambourine */
    CYMBAL(6, 90),                                                                      /* 55 splash */
    PATCH(OP(15, 7, 15, 7, 3, 20, 0, 0), OP(15, 6, 15, 6, 2, 0, 0, 0), 0, 0, 70),       /* 56 cowbell */
    CYMBAL(5, 86),                                                                      /* 57 crash 2 */
    PATCH(OP(12, 4, 15, 4, 14, 6, 0, A), OP(12, 4, 15, 4, 1, 0, 0, A), 6, 0, 80),       /* 58 vibraslap */
    PATCH(OP(15, 6, 15, 6, 14, 8, 0, 0), OP(15, 5, 15, 5, 7, 2, 0, 0), 5, 0, 82),       /* 59 ride 2 */
    HAND(8, 76),                                                                        /* 60 hi bongo */
    HAND(8, 71),                                                                        /* 61 low bongo */
    HAND(9, 70),                                                                        /* 62 mute hi conga */
    HAND(7, 69),                                                                        /* 63 open hi conga */
    HAND(7, 64),                                                                        /* 64 low conga */
    PATCH(OP(15, 8, 15, 8, 2, 30, 0, 0), OP(15, 6, 15, 6, 1, 0, 0, 0), 4, 0, 67),       /* 65 high timbale */
    PATCH(OP(15, 8, 15, 8, 2, 30, 0, 0), OP(15, 6, 15, 6, 1, 0, 0, 0), 4, 0, 60),       /* 66 low timbale */
    BELL(6, 79),                                                                        /* 67 high agogo */
    BELL(6, 74),                                                                        /* 68 low agogo */
    HAT(9, 100),                                                                        /* 69 cabasa */
    HAT(10, 104),                                                                       /* 70 maracas */
    PATCH(OP(15, 8, 15, 8, 1, 63, 0, 0), OP(15, 8, 15, 8, 1, 0, 0, 0), 0, 0, 92),       /* 71 short whistle */
    PATCH(OP(15, 5, 15, 5, 1, 63, 0, 0), OP(15, 5, 15, 5, 1, 0, 0, 0), 0, 0, 90),       /* 72 long whistle */
    PATCH(OP(12, 8, 15, 8, 14, 10, 0, A), OP(12, 8, 15, 8, 3, 0, 0, A), 6, 0, 84),      /* 73 short guiro */
    PATCH(OP(12, 6, 15, 6, 14, 10, 0, A), OP(12, 6, 15, 6, 3, 0, 0, A), 6, 0, 84),      /* 74 long guiro */
    PATCH(OP(15, 9, 15, 9, 3, 36, 0, 0), OP(15, 8, 15, 8, 1, 0, 0, 0), 0, 0, 91),       /* 75 claves */
    PATCH(OP(15, 9, 15, 9, 3, 30, 0, 0), OP(15, 9, 15, 9, 1, 0, 0, 0), 0, 0, 84),       /* 76 hi wood block */
    PATCH(OP(15, 9, 15, 9, 3, 30, 0, 0), OP(15, 9, 15, 9, 1, 0, 0, 0), 0, 0, 79),       /* 77 low wood block */
    PATCH(OP(15, 8, 15, 8, 1, 24, 0, V), OP(13, 7, 15, 7, 1, 0, 0, V), 3, 0, 76),       /* 78 mute cuica */
    PATCH(OP(15, 6, 15, 6, 1, 24, 0, V), OP(13, 6, 15, 6, 1, 0, 0, V), 3, 0, 72),       /* 79 open cuica */
    PATCH(OP(15, 8, 15, 8, 7, 40, 0, 0), OP(15, 8, 15, 8, 4, 0, 0, 0), 0, 0, 88),       /* 80 mute triangle */
    PATCH(OP(15, 4, 15, 4, 7, 40, 0, 0), OP(15, 4, 15, 4, 4, 0, 0, 0), 0, 0, 88),       /* 81 open triangle */
};

/* ------------------------------------------------------------------ state */
#define NVOICES 18
#define DRUM_CH 9

struct gm_channel {
    u8 program, volume, expression, pan, sustain, mod;
    s32 bend;               /* -8192..8191 */
    u8 bend_range;          /* semitones */
    u8 rpn_msb, rpn_lsb;
};

struct gm_voice {
    bool on;                /* allocated to a note that may still sound */
    bool held;              /* key is down */
    bool sustained;         /* key released while the pedal was down */
    bool drum;
    u8 ch, key, note, vel;
    const struct gm_patch *p;
    u32 stamp;
};

static struct opl_chip *chip;
static struct gm_channel chans[16];
static struct gm_voice voices[NVOICES];
static u32 stamp_counter;
static u8 vol_steps[128];           /* 40*log10(127/x) dB in 0.75 dB steps */
static s32 master_gm = 65535;          /* set through the private 0xF4 message */

/* log2(fnum at block 0) of A4 = log2(440 * 2^20 / 49716), Q16 */
#define LOG2_A4_FNUM0 863760

static inline u32 lock(void) { return irq_save(); }
static inline void unlock(u32 f) { irq_restore(f); }

static const u8 op_offset[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };
static inline u32 vreg(int v, u32 base, int op)
{
    return (v >= 9 ? 0x100 : 0) + base + op_offset[v % 9] + op * 3;
}
static inline u32 creg(int v, u32 base) { return (v >= 9 ? 0x100 : 0) + base + (v % 9); }

/* ------------------------------------------------------------------ voices */
static void voice_levels(int v)
{
    struct gm_voice *vo = &voices[v];
    struct gm_channel *c = &chans[vo->ch];
    const struct gm_patch *p = vo->p;
    u32 att = vol_steps[vo->vel] + vol_steps[c->volume] + vol_steps[c->expression];
    u32 ctl = MIN(63u, (p->c[1] & 63) + att);
    oplc_write(chip, vreg(v, 0x40, 1), (p->c[1] & 0xC0) | ctl);
    u32 mtl = p->m[1] & 63;
    if (p->fbc & 1)
        mtl = MIN(63u, mtl + att);                  /* additive: both operators are heard */
    else if (mtl < 63)
        mtl = MIN(63u, mtl + vol_steps[vo->vel] / 4);   /* softer notes are darker */
    oplc_write(chip, vreg(v, 0x40, 0), (p->m[1] & 0xC0) | mtl);
}

static void voice_pan(int v)
{
    u32 p = chans[voices[v].ch].pan;
    u32 l = p <= 64 ? 4096 : (127 - p) * 4096 / 63;
    u32 r = p >= 64 ? 4096 : p * 4096 / 64;
    oplc_set_pan(chip, v, l, r);
}

static void voice_freq(int v, bool key)
{
    struct gm_voice *vo = &voices[v];
    struct gm_channel *c = &chans[vo->ch];
    s32 cents = ((s32)vo->note - 69) * 100;
    if (!vo->drum)
        cents += c->bend * c->bend_range * 100 / 8192;
    s32 x = LOG2_A4_FNUM0 + cents * 65536 / 1200;
    s32 block = (x >> 16) - 9;
    if (block < 0)
        block = 0;
    if (block > 7)
        block = 7;
    u32 fnum = (snd_exp2_q16(x - (block << 16)) + 32768) >> 16;
    if (fnum > 1023)
        fnum = 1023;
    oplc_write(chip, creg(v, 0xA0), fnum & 0xFF);
    oplc_write(chip, creg(v, 0xB0), (key ? 0x20 : 0) | (block << 2) | (fnum >> 8));
}

static void voice_modulation(int v)
{
    const struct gm_patch *p = voices[v].p;
    u8 vib = chans[voices[v].ch].mod >= 40 ? V : 0;
    oplc_write(chip, vreg(v, 0x20, 0), p->m[0] | vib);
    oplc_write(chip, vreg(v, 0x20, 1), p->c[0] | vib);
}

static void voice_start(int v)
{
    const struct gm_patch *p = voices[v].p;
    /* key off first so the new note restarts its envelopes */
    oplc_write(chip, creg(v, 0xB0), oplc_reg(chip, creg(v, 0xB0)) & ~0x20);
    for (int op = 0; op < 2; op++) {
        const u8 *r = op ? p->c : p->m;
        oplc_write(chip, vreg(v, 0x60, op), r[2]);
        oplc_write(chip, vreg(v, 0x80, op), r[3]);
        oplc_write(chip, vreg(v, 0xE0, op), r[4]);
    }
    voice_modulation(v);
    oplc_write(chip, creg(v, 0xC0), 0x30 | p->fbc);
    voice_levels(v);
    voice_pan(v);
    voice_freq(v, true);
}

static void voice_release(int v)
{
    oplc_write(chip, creg(v, 0xB0), oplc_reg(chip, creg(v, 0xB0)) & ~0x20);
    voices[v].held = false;
    voices[v].sustained = false;
}

static int pick_voice(int ch, int key, bool drum)
{
    int best = -1;
    u32 best_score = 0;
    for (int v = 0; v < NVOICES; v++) {
        struct gm_voice *vo = &voices[v];
        /* the same key on the same channel is retriggered in place */
        if (vo->on && vo->ch == ch && vo->key == key && (vo->held || vo->sustained || drum))
            return v;
        u32 age = stamp_counter - vo->stamp;
        u32 score;
        if (!vo->on || oplc_channel_idle(chip, v))
            score = 0x40000000u + MIN(age, 0x3FFFFFFFu);    /* silent: best */
        else if (!vo->held && !vo->sustained)
            score = 0x20000000u + MIN(age, 0x1FFFFFFFu);    /* releasing */
        else if (!vo->held)
            score = 0x10000000u + MIN(age, 0x0FFFFFFFu);    /* held by the pedal */
        else
            score = MIN(age, 0x0FFFFFFFu);                  /* steal the oldest note */
        if (best < 0 || score > best_score) {
            best = v;
            best_score = score;
        }
    }
    return best;
}

static void note_on(int ch, int key, int vel)
{
    const struct gm_patch *p;
    int note;
    bool drum = ch == DRUM_CH;
    if (drum) {
        if (key < 35 || key > 81)
            return;
        p = &drums[key - 35];
        note = p->tr;
    } else {
        p = &melodic[chans[ch].program];
        note = key + p->tr;
        while (note < 0)
            note += 12;
        while (note > 127)
            note -= 12;
    }
    int v = pick_voice(ch, key, drum);
    struct gm_voice *vo = &voices[v];
    vo->on = true;
    vo->held = !drum;               /* drums are one-shot: their envelopes end by themselves */
    vo->sustained = false;
    vo->drum = drum;
    vo->ch = ch;
    vo->key = key;
    vo->note = note;
    vo->vel = vel;
    vo->p = p;
    vo->stamp = ++stamp_counter;
    voice_start(v);
}

static void note_off(int ch, int key)
{
    if (ch == DRUM_CH)
        return;
    for (int v = 0; v < NVOICES; v++) {
        struct gm_voice *vo = &voices[v];
        if (vo->on && vo->held && vo->ch == ch && vo->key == key) {
            if (chans[ch].sustain) {
                vo->held = false;
                vo->sustained = true;
            } else {
                voice_release(v);
            }
        }
    }
}

static void all_notes_off(int ch, bool cut)
{
    for (int v = 0; v < NVOICES; v++) {
        struct gm_voice *vo = &voices[v];
        if (!vo->on || vo->ch != ch)
            continue;
        if (cut) {
            oplc_channel_cut(chip, v);
            vo->on = vo->held = vo->sustained = false;
        } else if (vo->held || vo->sustained) {
            if (chans[ch].sustain && vo->held) {
                vo->held = false;
                vo->sustained = true;
            } else if (!chans[ch].sustain) {
                voice_release(v);
            }
        }
    }
}

static void reset_controllers(int ch)
{
    struct gm_channel *c = &chans[ch];
    c->expression = 127;
    c->sustain = 0;
    c->mod = 0;
    c->bend = 0;
    c->rpn_msb = c->rpn_lsb = 127;
}

static void for_channel_voices(int ch, void (*fn)(int))
{
    for (int v = 0; v < NVOICES; v++)
        if (voices[v].on && voices[v].ch == ch)
            fn(v);
}
static void refresh_freq(int v) { voice_freq(v, (oplc_reg(chip, creg(v, 0xB0)) & 0x20) != 0); }

static void control_change(int ch, int cc, int val)
{
    struct gm_channel *c = &chans[ch];
    switch (cc) {
    case 1:
        c->mod = val;
        for_channel_voices(ch, voice_modulation);
        break;
    case 6:                                 /* data entry MSB */
        if (c->rpn_msb == 0 && c->rpn_lsb == 0)
            c->bend_range = MIN(val, 24);
        break;
    case 7:
        c->volume = val;
        for_channel_voices(ch, voice_levels);
        break;
    case 10:
        c->pan = val;
        for_channel_voices(ch, voice_pan);
        break;
    case 11:
        c->expression = val;
        for_channel_voices(ch, voice_levels);
        break;
    case 64:
        c->sustain = val >= 64;
        if (!c->sustain)
            for (int v = 0; v < NVOICES; v++)
                if (voices[v].on && voices[v].ch == ch && voices[v].sustained)
                    voice_release(v);
        break;
    case 98:
    case 99:                                /* NRPN selected: data entry no longer targets an RPN */
        c->rpn_msb = c->rpn_lsb = 127;
        break;
    case 100:
        c->rpn_lsb = val;
        break;
    case 101:
        c->rpn_msb = val;
        break;
    case 120:                               /* all sound off */
        all_notes_off(ch, true);
        break;
    case 121:
        reset_controllers(ch);
        for_channel_voices(ch, voice_levels);
        for_channel_voices(ch, refresh_freq);
        for_channel_voices(ch, voice_modulation);
        break;
    case 123:
    case 124:
    case 125:
    case 126:
    case 127:                               /* all notes off (and the mode changes that imply it) */
        all_notes_off(ch, false);
        break;
    }
}

static void reset_locked(void)
{
    oplc_reset(chip);
    oplc_write(chip, 0x105, 1);             /* OPL3 mode: 18 voices, 8 waveforms */
    oplc_write(chip, 0x104, 0);
    oplc_write(chip, 0x01, 0x20);
    oplc_write(chip, 0xBD, 0xC0);           /* deep tremolo and vibrato */
    for (int ch = 0; ch < 16; ch++) {
        memset(&chans[ch], 0, sizeof chans[ch]);
        chans[ch].volume = 100;
        chans[ch].pan = 64;
        chans[ch].bend_range = 2;
        reset_controllers(ch);
    }
    memset(voices, 0, sizeof voices);
}

void gm_reset(void)
{
    u32 f = lock();
    reset_locked();
    unlock(f);
}

void midi_short(u32 msg)
{
    if (!chip)
        return;
    u32 st = msg & 0xFF, d1 = (msg >> 8) & 0x7F, d2 = (msg >> 16) & 0x7F;
    if (st == 0xFF) {
        gm_reset();
        return;
    }
    if (st == 0xF4) {                       /* private: master volume, 14 bits in d1/d2 */
        master_gm = (s32)(((d1 | (d2 << 7)) * 65535u) / 16383u);
        return;
    }
    if (st < 0x80 || st >= 0xF0)
        return;
    int ch = st & 15;
    u32 f = lock();
    switch (st & 0xF0) {
    case 0x80:
        note_off(ch, d1);
        break;
    case 0x90:
        if (d2)
            note_on(ch, d1, d2);
        else
            note_off(ch, d1);
        break;
    case 0xB0:
        control_change(ch, d1, d2);
        break;
    case 0xC0:
        chans[ch].program = d1;
        break;
    case 0xE0:
        chans[ch].bend = (s32)((d2 << 7) | d1) - 8192;
        for_channel_voices(ch, refresh_freq);
        break;
    }
    unlock(f);
}

void gm_init(void)
{
    chip = oplc_create();
    if (!chip)
        return;
    s32 l127 = snd_log2_q16(127);
    vol_steps[0] = 63;
    for (int x = 1; x < 128; x++) {
        s64 d = (s64)(l127 - snd_log2_q16(x)) * 1605 / 100;     /* 16.05 steps per octave */
        vol_steps[x] = (u8)MIN(63, (d + 32768) >> 16);
    }
    gm_reset();
}

bool gm_active(void) { return chip && oplc_active(chip); }

void gm_render(s32 *acc, int frames)
{
    if (!chip)
        return;
    while (frames > 0) {
        int n = MIN(frames, 64);
        u32 f = lock();
        if (oplc_active(chip))
            oplc_render(chip, acc, n, (512 * master_gm) >> 16);
        unlock(f);
        acc += n * 2;
        frames -= n;
    }
}
