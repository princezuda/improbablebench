/*
 * Audio format parsing and the two ADPCM block decoders found in AVI files:
 * IMA (DVI) ADPCM and Microsoft ADPCM. Output is interleaved 16-bit PCM.
 */
#include "vidcore.h"

static const vs16 ima_steps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const vs8 ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static const int ms_adapt[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230 };
static const vs16 ms_default_coef[7][2] = { { 256, 0 }, { 512, -256 }, { 0, 0 }, { 192, 64 },
                                             { 240, 0 }, { 460, -208 }, { 392, -232 } };

int vc_afmt_parse(vc_afmt *f, const vu8 *w, vu32 len)
{
    memset(f, 0, sizeof *f);
    if (len < 14)
        return 0;
    f->tag = VC_RL16(w);
    f->channels = VC_RL16(w + 2);
    f->rate = VC_RL32(w + 4);
    f->block_align = VC_RL16(w + 12);
    f->bits = len >= 16 ? VC_RL16(w + 14) : 8;
    if (f->channels < 1 || f->channels > 2 || !f->rate)
        return 0;
    int extra = len >= 18 ? VC_RL16(w + 16) : 0;
    if (f->tag == 0xFFFE && len >= 40)          /* WAVE_FORMAT_EXTENSIBLE: the subformat's first word */
        f->tag = VC_RL16(w + 24);
    switch (f->tag) {
    case VC_WAVE_PCM:
        if (f->bits != 8 && f->bits != 16)
            return 0;
        f->block_align = f->channels * f->bits / 8;
        return 1;
    case VC_WAVE_IMAADPCM:
        if (f->bits != 4 || f->block_align < 4 * f->channels + 4)
            return 0;
        f->samples_per_block = (f->block_align - 4 * f->channels) * 8 / (4 * f->channels) + 1;
        return 1;
    case VC_WAVE_MSADPCM:
        if (f->block_align < 7 * f->channels)
            return 0;
        f->samples_per_block = (f->block_align - 7 * f->channels) * 8 / (4 * f->channels) + 2;
        f->ms_ncoef = 7;
        memcpy(f->ms_coef, ms_default_coef, sizeof ms_default_coef);
        if (extra >= 4 && len >= 22) {
            int spb = VC_RL16(w + 18), nc = VC_RL16(w + 20);
            if (spb)
                f->samples_per_block = spb;
            if (nc > 32)
                nc = 32;
            if (nc >= 7 && len >= 22u + 4u * nc) {
                f->ms_ncoef = nc;
                for (int i = 0; i < nc; i++) {
                    f->ms_coef[i][0] = (vs16)VC_RL16(w + 22 + i * 4);
                    f->ms_coef[i][1] = (vs16)VC_RL16(w + 24 + i * 4);
                }
            }
        }
        return 1;
    case VC_WAVE_MPEG:
    case VC_WAVE_MP3:
        return 1;
    }
    return 0;
}

static inline int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

int vc_ima_block(const vc_afmt *f, const vu8 *in, vu32 len, vs16 *out)
{
    int nch = f->channels;
    if (len < (vu32)(4 * nch))
        return 0;
    int pred[2], idx[2];
    for (int c = 0; c < nch; c++) {
        pred[c] = (vs16)VC_RL16(in + c * 4);
        idx[c] = in[c * 4 + 2];
        if (idx[c] > 88)
            idx[c] = 88;
        out[c] = (vs16)pred[c];
    }
    const vu8 *p = in + 4 * nch, *end = in + len;
    int n = 1;
    /* 4-byte words alternate between channels; each word holds 8 samples */
    while (p + 4 * nch <= end) {
        for (int c = 0; c < nch; c++) {
            for (int i = 0; i < 8; i++) {
                int nib = (p[i >> 1] >> ((i & 1) * 4)) & 15;
                int step = ima_steps[idx[c]];
                int diff = step >> 3;
                if (nib & 1) diff += step >> 2;
                if (nib & 2) diff += step >> 1;
                if (nib & 4) diff += step;
                pred[c] = clamp16(nib & 8 ? pred[c] - diff : pred[c] + diff);
                idx[c] += ima_index[nib & 7];
                if (idx[c] < 0) idx[c] = 0;
                if (idx[c] > 88) idx[c] = 88;
                out[(n + i) * nch + c] = (vs16)pred[c];
            }
            p += 4;
        }
        n += 8;
    }
    return n;
}

int vc_msadpcm_block(const vc_afmt *f, const vu8 *in, vu32 len, vs16 *out)
{
    int nch = f->channels;
    if (len < (vu32)(7 * nch))
        return 0;
    int c1[2], c2[2], delta[2], s1[2], s2[2];
    const vu8 *p = in;
    for (int c = 0; c < nch; c++) {
        int k = *p++;
        if (k >= f->ms_ncoef)
            k = 0;
        c1[c] = f->ms_coef[k][0];
        c2[c] = f->ms_coef[k][1];
    }
    for (int c = 0; c < nch; c++, p += 2)
        delta[c] = (vs16)VC_RL16(p);
    for (int c = 0; c < nch; c++, p += 2)
        s1[c] = (vs16)VC_RL16(p);
    for (int c = 0; c < nch; c++, p += 2)
        s2[c] = (vs16)VC_RL16(p);
    for (int c = 0; c < nch; c++) {
        out[c] = (vs16)s2[c];
        out[nch + c] = (vs16)s1[c];
    }
    int n = 2 * nch;
    int total = f->samples_per_block * nch;
    const vu8 *end = in + len;
    int ch = 0;
    while (n < total && p < end) {
        for (int half = 0; half < 2 && n < total; half++) {
            int nib = half ? (*p & 15) : (*p >> 4);
            int sn = nib & 8 ? nib - 16 : nib;
            int pr = (s1[ch] * c1[ch] + s2[ch] * c2[ch]) >> 8;
            pr = clamp16(pr + sn * delta[ch]);
            s2[ch] = s1[ch];
            s1[ch] = pr;
            delta[ch] = (ms_adapt[nib] * delta[ch]) >> 8;
            if (delta[ch] < 16)
                delta[ch] = 16;
            out[n++] = (vs16)pr;
            ch = (ch + 1) % nch;
        }
        p++;
    }
    return n / nch;
}
