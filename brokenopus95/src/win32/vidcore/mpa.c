/*
 * MPEG-1 / MPEG-2 LSF audio, layers I and II, in integer arithmetic: bit
 * allocation, scale factors, grouped and plain requantisation, joint stereo,
 * and the 32-band polyphase synthesis filterbank (window from
 * tools/mpa_tables.py). Layer III frames decode as silence of the right
 * length, so timing through a stream stays correct.
 */
#include "vidcore.h"
#include "mpa_tables.h"

struct mpa_dec {
    vs32 v[2][1024];
    int voff[2];
    vs32 sb[2][3][32];          /* one granule: 3 slots of 32 subband samples (Q15) */
};

mpa_dec *mpa_open(void) { return vc_malloc(sizeof(mpa_dec)); }
void mpa_close(mpa_dec *d) { vc_free(d); }

static const short br_tab[2][3][15] = {
    { { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
      { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
      { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } },
    { { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
      { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
      { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } }
};
static const int sr_tab[3] = { 44100, 48000, 32000 };

typedef struct {
    int lsf, layer, crc, br, sr, pad, mode, modeext, len, samples, channels;
} mpa_hdr;

static int parse_hdr(const vu8 *p, mpa_hdr *h)
{
    vu32 v = VC_RB32(p);
    if ((v >> 21) != 0x7FF)
        return 0;
    int ver = (v >> 19) & 3;            /* 3 MPEG-1, 2 MPEG-2, 0 MPEG-2.5 */
    int lay = (v >> 17) & 3;
    int bri = (v >> 12) & 15, sri = (v >> 10) & 3;
    if (ver == 1 || lay == 0 || bri == 15 || bri == 0 || sri == 3)
        return 0;
    h->lsf = ver != 3;
    h->layer = 4 - lay;
    h->crc = !((v >> 16) & 1);
    h->br = br_tab[h->lsf][h->layer - 1][bri];
    h->sr = sr_tab[sri] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2);
    h->pad = (v >> 9) & 1;
    h->mode = (v >> 6) & 3;
    h->modeext = (v >> 4) & 3;
    h->channels = h->mode == 3 ? 1 : 2;
    if (h->layer == 1) {
        h->len = (12000 * h->br / h->sr + h->pad) * 4;
        h->samples = 384;
    } else if (h->layer == 2 || !h->lsf) {
        h->len = 144000 * h->br / h->sr + h->pad;
        h->samples = 1152;
    } else {
        h->len = 72000 * h->br / h->sr + h->pad;
        h->samples = 576;
    }
    return h->len;
}

int mpa_header(const vu8 *p, int *rate, int *channels, int *layer, int *samples)
{
    mpa_hdr h;
    if (!parse_hdr(p, &h))
        return 0;
    if (rate) *rate = h.sr;
    if (channels) *channels = h.channels;
    if (layer) *layer = h.layer;
    if (samples) *samples = h.samples;
    return h.len;
}

/* ------------------------------------------------------------------ bits */
typedef struct {
    const vu8 *p;
    int pos, end;
} mbits;

static inline vu32 getb(mbits *b, int n)
{
    if (!n)
        return 0;
    vu32 v = 0;
    for (int i = 0; i < n; i++) {
        int bit = b->pos < b->end ? (b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1 : 0;
        v = (v << 1) | bit;
        b->pos++;
    }
    return v;
}

/* ------------------------------------------------------------------ layer II allocation tables */
/* class index into mpa_levels: 0:3 1:5 2:7 3:9 4:15 5:31 6:63 7:127 8:255 9:511 10:1023 11:2047
 * 12:4095 13:8191 14:16383 15:32767 16:65535 */
static const vs8 q_a4a[16] = { -1, 0, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };  /* sb 0-2 */
static const vs8 q_a4b[16] = { -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16 };   /* sb 3-10 */
static const vs8 q_a3[8] = { -1, 0, 1, 2, 3, 4, 5, 16 };
static const vs8 q_a2[4] = { -1, 0, 1, 16 };
static const vs8 q_c4[16] = { -1, 0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static const vs8 q_c3[8] = { -1, 0, 1, 3, 4, 5, 6, 7 };
static const vs8 q_l4[16] = { -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
static const vs8 q_l3[8] = { -1, 0, 1, 3, 4, 5, 6, 7 };
static const vs8 q_l2[4] = { -1, 0, 1, 3 };

typedef struct {
    int nbal;
    const vs8 *cls;
} sbinfo;

static int layer2_table(const mpa_hdr *h, sbinfo *t)
{
    int sblimit;
    if (h->lsf) {
        sblimit = 30;
        for (int i = 0; i < 30; i++) {
            if (i < 4) { t[i].nbal = 4; t[i].cls = q_l4; }
            else if (i < 11) { t[i].nbal = 3; t[i].cls = q_l3; }
            else { t[i].nbal = 2; t[i].cls = q_l2; }
        }
        return sblimit;
    }
    int brc = h->channels == 2 ? h->br / 2 : h->br;
    int tab;
    if (brc <= 48)
        tab = h->sr == 32000 ? 3 : 2;
    else if (brc <= 80)
        tab = 0;
    else
        tab = h->sr == 48000 ? 0 : 1;
    if (tab <= 1) {
        sblimit = tab ? 30 : 27;
        for (int i = 0; i < sblimit; i++) {
            if (i < 3) { t[i].nbal = 4; t[i].cls = q_a4a; }
            else if (i < 11) { t[i].nbal = 4; t[i].cls = q_a4b; }
            else if (i < 23) { t[i].nbal = 3; t[i].cls = q_a3; }
            else { t[i].nbal = 2; t[i].cls = q_a2; }
        }
    } else {
        sblimit = tab == 2 ? 8 : 12;
        for (int i = 0; i < sblimit; i++) {
            if (i < 2) { t[i].nbal = 4; t[i].cls = q_c4; }
            else { t[i].nbal = 3; t[i].cls = q_c3; }
        }
    }
    return sblimit;
}

static int class_bits(int cls, int *grouped)
{
    int L = mpa_levels[cls];
    *grouped = L == 3 || L == 5 || L == 9;
    if (L == 3) return 5;
    if (L == 5) return 7;
    if (L == 9) return 10;
    int b = 0;
    while ((1 << b) <= L)
        b++;
    return b;
}

static inline vs32 dequant(int cls, int code, int sf)
{
    int L = mpa_levels[cls];
    return (vs32)((2 * code - (L - 1)) * mpa_mult[cls][sf]) >> 13;
}

/* ------------------------------------------------------------------ synthesis */
static void synth(mpa_dec *d, int ch, const vs32 *s, int nsb, vs16 *out, int stride)
{
    int off = d->voff[ch] = (d->voff[ch] - 64) & 1023;
    vs32 *v = d->v[ch];
    for (int i = 0; i < 64; i++) {
        vs64 acc = 0;
        const short *n = mpa_N[i];
        for (int k = 0; k < nsb; k++)
            acc += (vs64)s[k] * n[k];
        v[(off + i) & 1023] = (vs32)(acc >> 14);
    }
    for (int j = 0; j < 32; j++) {
        vs64 acc = 0;
        for (int i = 0; i < 8; i++) {
            acc += (vs64)v[(off + i * 128 + j) & 1023] * mpa_D[i * 64 + j];
            acc += (vs64)v[(off + i * 128 + 96 + j) & 1023] * mpa_D[i * 64 + 32 + j];
        }
        vs32 o = (vs32)(acc >> 14);
        if (o > 32767)
            o = 32767;
        else if (o < -32768)
            o = -32768;
        out[j * stride] = (vs16)o;
    }
}

/* ------------------------------------------------------------------ frame decode */
static int decode_l2(mpa_dec *d, const mpa_hdr *h, mbits *b, vs16 *out)
{
    sbinfo t[32];
    int sblimit = layer2_table(h, t);
    int nch = h->channels;
    int bound = h->mode == 1 ? (h->modeext + 1) * 4 : sblimit;
    if (bound > sblimit)
        bound = sblimit;
    int alloc[2][32] = { { 0 } }, scfsi[2][32] = { { 0 } }, sf[2][32][3] = { { { 0 } } };
    for (int sb = 0; sb < sblimit; sb++)
        for (int ch = 0; ch < (sb < bound ? nch : 1); ch++) {
            alloc[ch][sb] = getb(b, t[sb].nbal);
            if (sb >= bound)
                alloc[1][sb] = alloc[0][sb];
        }
    for (int sb = 0; sb < sblimit; sb++)
        for (int ch = 0; ch < nch; ch++)
            if (alloc[ch][sb])
                scfsi[ch][sb] = getb(b, 2);
    for (int sb = 0; sb < sblimit; sb++)
        for (int ch = 0; ch < nch; ch++) {
            if (!alloc[ch][sb])
                continue;
            int *s = sf[ch][sb];
            switch (scfsi[ch][sb]) {
            case 0: s[0] = getb(b, 6); s[1] = getb(b, 6); s[2] = getb(b, 6); break;
            case 1: s[0] = s[1] = getb(b, 6); s[2] = getb(b, 6); break;
            case 2: s[0] = s[1] = s[2] = getb(b, 6); break;
            case 3: s[0] = getb(b, 6); s[1] = s[2] = getb(b, 6); break;
            }
        }
    for (int gr = 0; gr < 12; gr++) {
        int part = gr >> 2;
        memset(d->sb, 0, sizeof d->sb);
        for (int sb = 0; sb < sblimit; sb++) {
            for (int ch = 0; ch < (sb < bound ? nch : 1); ch++) {
                int a = alloc[ch][sb];
                if (!a)
                    continue;
                int cls = t[sb].cls[a];
                if (cls < 0)
                    continue;
                int grouped, nb = class_bits(cls, &grouped);
                int c[3];
                if (grouped) {
                    int L = mpa_levels[cls];
                    int v = getb(b, nb);
                    c[0] = v % L; v /= L;
                    c[1] = v % L; v /= L;
                    c[2] = v % L;
                } else {
                    c[0] = getb(b, nb);
                    c[1] = getb(b, nb);
                    c[2] = getb(b, nb);
                }
                for (int k = 0; k < 3; k++) {
                    d->sb[ch][k][sb] = dequant(cls, c[k], sf[ch][sb][part]);
                    if (sb >= bound && nch == 2)
                        d->sb[1][k][sb] = dequant(cls, c[k], sf[1][sb][part]);
                }
            }
        }
        for (int k = 0; k < 3; k++)
            for (int ch = 0; ch < nch; ch++)
                synth(d, ch, d->sb[ch][k], sblimit, out + (gr * 96 + k * 32) * nch + ch, nch);
    }
    return 1152;
}

static int decode_l1(mpa_dec *d, const mpa_hdr *h, mbits *b, vs16 *out)
{
    int nch = h->channels;
    int bound = h->mode == 1 ? (h->modeext + 1) * 4 : 32;
    int alloc[2][32] = { { 0 } }, sf[2][32] = { { 0 } };
    for (int sb = 0; sb < 32; sb++)
        for (int ch = 0; ch < (sb < bound ? nch : 1); ch++) {
            alloc[ch][sb] = getb(b, 4);
            if (sb >= bound)
                alloc[1][sb] = alloc[0][sb];
        }
    for (int sb = 0; sb < 32; sb++)
        for (int ch = 0; ch < nch; ch++)
            if (alloc[ch][sb])
                sf[ch][sb] = getb(b, 6);
    for (int s = 0; s < 12; s++) {
        memset(d->sb, 0, sizeof d->sb);
        for (int sb = 0; sb < 32; sb++)
            for (int ch = 0; ch < (sb < bound ? nch : 1); ch++) {
                int a = alloc[ch][sb];
                if (!a || a == 15)
                    continue;
                int nb = a + 1;
                int L = (1 << nb) - 1;
                int cls = 0;
                while (mpa_levels[cls] != L)
                    cls++;
                int c = getb(b, nb);
                d->sb[ch][0][sb] = dequant(cls, c, sf[ch][sb]);
                if (sb >= bound && nch == 2)
                    d->sb[1][0][sb] = dequant(cls, c, sf[1][sb]);
            }
        for (int ch = 0; ch < nch; ch++)
            synth(d, ch, d->sb[ch][0], 32, out + s * 32 * nch + ch, nch);
    }
    return 384;
}

int mpa_decode_frame(mpa_dec *d, const vu8 *frame, int len, vs16 *out, int *channels, int *rate)
{
    mpa_hdr h;
    if (len < 4 || !parse_hdr(frame, &h))
        return 0;
    if (channels)
        *channels = h.channels;
    if (rate)
        *rate = h.sr;
    mbits b = { frame, 32 + (h.crc ? 16 : 0), (len < h.len ? len : h.len) * 8 };
    if (h.layer == 2)
        return decode_l2(d, &h, &b, out);
    if (h.layer == 1)
        return decode_l1(d, &h, &b, out);
    memset(out, 0, h.samples * h.channels * sizeof(vs16));
    return h.samples;
}
