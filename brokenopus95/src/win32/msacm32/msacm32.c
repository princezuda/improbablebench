/*
 * Audio Compression Manager, minimal: no installable codecs, but PCM to PCM
 * conversion streams (any rate, 8/16-bit, mono/stereo, with linear
 * interpolation carried across calls), format suggestion and the PCM format
 * tag and format enumeration that programs use to find what they can open.
 */
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <msacm.h>
#include "sys.h"

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

#define AS_MAGIC 0x4D524341u    /* "ACMR" */

typedef struct {
    DWORD magic;
    WAVEFORMATEX src, dst;
    DWORD step;                 /* source frames per output frame, Q16 */
    DWORD frac;
    int cur[2], nxt[2];
    BOOL have_cur, have_nxt;
} ACMSTRM;

static BOOL pcm_ok(const WAVEFORMATEX *f)
{
    return f && f->wFormatTag == WAVE_FORMAT_PCM && (f->nChannels == 1 || f->nChannels == 2) &&
           (f->wBitsPerSample == 8 || f->wBitsPerSample == 16) && f->nSamplesPerSec >= 100 &&
           f->nSamplesPerSec <= 192000;
}

static void normalise(WAVEFORMATEX *f)
{
    f->nBlockAlign = f->nChannels * f->wBitsPerSample / 8;
    f->nAvgBytesPerSec = f->nSamplesPerSec * f->nBlockAlign;
    f->cbSize = 0;
}

DWORD WINAPI acmGetVersion(void) { return 0x03320000; }       /* 3.50, retail */

MMRESULT WINAPI acmMetrics(HACMOBJ obj, UINT metric, LPVOID out)
{
    if (!out)
        return MMSYSERR_INVALPARAM;
    DWORD v;
    switch (metric) {
    case ACM_METRIC_COUNT_DRIVERS:
    case ACM_METRIC_COUNT_CODECS:
    case ACM_METRIC_COUNT_CONVERTERS:
    case ACM_METRIC_COUNT_FILTERS:
    case ACM_METRIC_COUNT_DISABLED:
    case ACM_METRIC_COUNT_HARDWARE:
    case ACM_METRIC_COUNT_LOCAL_DRIVERS:
    case ACM_METRIC_COUNT_LOCAL_CODECS:
    case ACM_METRIC_COUNT_LOCAL_CONVERTERS:
    case ACM_METRIC_COUNT_LOCAL_FILTERS:
    case ACM_METRIC_COUNT_LOCAL_DISABLED:
    case ACM_METRIC_MAX_SIZE_FILTER:
        v = 0;
        break;
    case ACM_METRIC_MAX_SIZE_FORMAT:
        v = sizeof(WAVEFORMATEX);
        break;
    case ACM_METRIC_DRIVER_SUPPORT:
    case ACM_METRIC_DRIVER_PRIORITY:
        return ACMERR_NOTPOSSIBLE;
    default:
        return ACMERR_NOTPOSSIBLE;
    }
    *(DWORD *)out = v;
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ drivers: none installed */
MMRESULT WINAPI acmDriverEnum(ACMDRIVERENUMCB cb, DWORD_PTR inst, DWORD flags)
{
    return cb ? MMSYSERR_NOERROR : MMSYSERR_INVALPARAM;
}
MMRESULT WINAPI acmDriverID(HACMOBJ obj, LPHACMDRIVERID id, DWORD flags) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverAddA(LPHACMDRIVERID id, HINSTANCE m, LPARAM lp, DWORD prio, DWORD flags) { return MMSYSERR_NOTSUPPORTED; }
MMRESULT WINAPI acmDriverAddW(LPHACMDRIVERID id, HINSTANCE m, LPARAM lp, DWORD prio, DWORD flags) { return MMSYSERR_NOTSUPPORTED; }
MMRESULT WINAPI acmDriverRemove(HACMDRIVERID id, DWORD flags) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverOpen(LPHACMDRIVER had, HACMDRIVERID id, DWORD flags) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverClose(HACMDRIVER had, DWORD flags) { return MMSYSERR_INVALHANDLE; }
LRESULT WINAPI acmDriverMessage(HACMDRIVER had, UINT msg, LPARAM a, LPARAM b) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverPriority(HACMDRIVERID id, DWORD prio, DWORD flags) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverDetailsA(HACMDRIVERID id, LPACMDRIVERDETAILSA d, DWORD flags) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI acmDriverDetailsW(HACMDRIVERID id, LPACMDRIVERDETAILSW d, DWORD flags) { return MMSYSERR_INVALHANDLE; }

/* ------------------------------------------------------------------ formats */
static void pcm_name(const WAVEFORMATEX *f, char *s, int n)
{
    rtl_snprintf(s, n, "%u.%03u kHz, %u Bit, %s", (unsigned)(f->nSamplesPerSec / 1000),
                 (unsigned)(f->nSamplesPerSec % 1000), f->wBitsPerSample, f->nChannels == 2 ? "Stereo" : "Mono");
}


MMRESULT WINAPI acmFormatTagDetailsA(HACMDRIVER had, LPACMFORMATTAGDETAILSA d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof *d)
        return MMSYSERR_INVALPARAM;
    DWORD q = flags & ACM_FORMATTAGDETAILSF_QUERYMASK;
    if ((q == ACM_FORMATTAGDETAILSF_INDEX && d->dwFormatTagIndex != 0) ||
        (q == ACM_FORMATTAGDETAILSF_FORMATTAG && d->dwFormatTag != WAVE_FORMAT_PCM))
        return ACMERR_NOTPOSSIBLE;
    d->dwFormatTagIndex = 0;
    d->dwFormatTag = WAVE_FORMAT_PCM;
    d->cbFormatSize = sizeof(PCMWAVEFORMAT);
    d->fdwSupport = ACMDRIVERDETAILS_SUPPORTF_CONVERTER;
    d->cStandardFormats = 16;
    lstrcpynA(d->szFormatTag, "PCM", sizeof d->szFormatTag);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatTagDetailsW(HACMDRIVER had, LPACMFORMATTAGDETAILSW d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof *d)
        return MMSYSERR_INVALPARAM;
    ACMFORMATTAGDETAILSA a;
    memset(&a, 0, sizeof a);
    a.cbStruct = sizeof a;
    a.dwFormatTagIndex = d->dwFormatTagIndex;
    a.dwFormatTag = d->dwFormatTag;
    MMRESULT r = acmFormatTagDetailsA(had, &a, flags);
    if (r)
        return r;
    d->dwFormatTagIndex = a.dwFormatTagIndex;
    d->dwFormatTag = a.dwFormatTag;
    d->cbFormatSize = a.cbFormatSize;
    d->fdwSupport = a.fdwSupport;
    d->cStandardFormats = a.cStandardFormats;
    MultiByteToWideChar(CP_ACP, 0, a.szFormatTag, -1, d->szFormatTag, ACMFORMATTAGDETAILS_FORMATTAG_CHARS);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatTagEnumA(HACMDRIVER had, LPACMFORMATTAGDETAILSA d, ACMFORMATTAGENUMCBA cb, DWORD_PTR inst,
                                  DWORD flags)
{
    if (!d || !cb)
        return MMSYSERR_INVALPARAM;
    d->dwFormatTagIndex = 0;
    if (acmFormatTagDetailsA(had, d, ACM_FORMATTAGDETAILSF_INDEX) == MMSYSERR_NOERROR)
        cb(NULL, d, inst, d->fdwSupport);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatTagEnumW(HACMDRIVER had, LPACMFORMATTAGDETAILSW d, ACMFORMATTAGENUMCBW cb, DWORD_PTR inst,
                                  DWORD flags)
{
    if (!d || !cb)
        return MMSYSERR_INVALPARAM;
    d->dwFormatTagIndex = 0;
    if (acmFormatTagDetailsW(had, d, ACM_FORMATTAGDETAILSF_INDEX) == MMSYSERR_NOERROR)
        cb(NULL, d, inst, d->fdwSupport);
    return MMSYSERR_NOERROR;
}

static const DWORD std_rates[4] = { 8000, 11025, 22050, 44100 };

static void std_format(DWORD i, WAVEFORMATEX *f)
{
    f->wFormatTag = WAVE_FORMAT_PCM;
    f->nSamplesPerSec = std_rates[i / 4];
    f->wBitsPerSample = (i & 2) ? 16 : 8;
    f->nChannels = (i & 1) ? 2 : 1;
    normalise(f);
}

MMRESULT WINAPI acmFormatDetailsA(HACMDRIVER had, LPACMFORMATDETAILSA d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof *d || !d->pwfx || d->cbwfx < sizeof(PCMWAVEFORMAT))
        return MMSYSERR_INVALPARAM;
    if (d->dwFormatTag != WAVE_FORMAT_PCM)
        return ACMERR_NOTPOSSIBLE;
    if ((flags & ACM_FORMATDETAILSF_QUERYMASK) == ACM_FORMATDETAILSF_INDEX) {
        if (d->dwFormatIndex >= 16)
            return ACMERR_NOTPOSSIBLE;
        WAVEFORMATEX f;
        std_format(d->dwFormatIndex, &f);
        memcpy(d->pwfx, &f, MIN(d->cbwfx, (DWORD)sizeof f));
    } else if (!pcm_ok(d->pwfx)) {
        return ACMERR_NOTPOSSIBLE;
    }
    d->fdwSupport = ACMDRIVERDETAILS_SUPPORTF_CONVERTER;
    pcm_name(d->pwfx, d->szFormat, sizeof d->szFormat);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatDetailsW(HACMDRIVER had, LPACMFORMATDETAILSW d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof *d)
        return MMSYSERR_INVALPARAM;
    ACMFORMATDETAILSA a;
    memset(&a, 0, sizeof a);
    a.cbStruct = sizeof a;
    a.dwFormatIndex = d->dwFormatIndex;
    a.dwFormatTag = d->dwFormatTag;
    a.pwfx = d->pwfx;
    a.cbwfx = d->cbwfx;
    MMRESULT r = acmFormatDetailsA(had, &a, flags);
    if (r)
        return r;
    d->fdwSupport = a.fdwSupport;
    MultiByteToWideChar(CP_ACP, 0, a.szFormat, -1, d->szFormat, ACMFORMATDETAILS_FORMAT_CHARS);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatEnumA(HACMDRIVER had, LPACMFORMATDETAILSA d, ACMFORMATENUMCBA cb, DWORD_PTR inst, DWORD flags)
{
    if (!d || !cb || !d->pwfx || d->cbwfx < sizeof(PCMWAVEFORMAT))
        return MMSYSERR_INVALPARAM;
    WAVEFORMATEX want = *d->pwfx;
    for (DWORD i = 0; i < 16; i++) {
        WAVEFORMATEX f;
        std_format(i, &f);
        if ((flags & ACM_FORMATENUMF_NCHANNELS) && f.nChannels != want.nChannels)
            continue;
        if ((flags & ACM_FORMATENUMF_NSAMPLESPERSEC) && f.nSamplesPerSec != want.nSamplesPerSec)
            continue;
        if ((flags & ACM_FORMATENUMF_WBITSPERSAMPLE) && f.wBitsPerSample != want.wBitsPerSample)
            continue;
        if ((flags & ACM_FORMATENUMF_WFORMATTAG) && want.wFormatTag != WAVE_FORMAT_PCM)
            break;
        memcpy(d->pwfx, &f, MIN(d->cbwfx, (DWORD)sizeof f));
        d->dwFormatIndex = i;
        d->dwFormatTag = WAVE_FORMAT_PCM;
        d->fdwSupport = ACMDRIVERDETAILS_SUPPORTF_CONVERTER;
        pcm_name(&f, d->szFormat, sizeof d->szFormat);
        if (!cb(NULL, d, inst, d->fdwSupport))
            break;
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatEnumW(HACMDRIVER had, LPACMFORMATDETAILSW d, ACMFORMATENUMCBW cb, DWORD_PTR inst, DWORD flags)
{
    if (!d || !cb || !d->pwfx || d->cbwfx < sizeof(PCMWAVEFORMAT))
        return MMSYSERR_INVALPARAM;
    WAVEFORMATEX want = *d->pwfx;
    for (DWORD i = 0; i < 16; i++) {
        WAVEFORMATEX f;
        std_format(i, &f);
        if ((flags & ACM_FORMATENUMF_NCHANNELS) && f.nChannels != want.nChannels)
            continue;
        if ((flags & ACM_FORMATENUMF_NSAMPLESPERSEC) && f.nSamplesPerSec != want.nSamplesPerSec)
            continue;
        if ((flags & ACM_FORMATENUMF_WBITSPERSAMPLE) && f.wBitsPerSample != want.wBitsPerSample)
            continue;
        memcpy(d->pwfx, &f, MIN(d->cbwfx, (DWORD)sizeof f));
        d->dwFormatIndex = i;
        d->dwFormatTag = WAVE_FORMAT_PCM;
        d->fdwSupport = ACMDRIVERDETAILS_SUPPORTF_CONVERTER;
        char a[64];
        pcm_name(&f, a, sizeof a);
        MultiByteToWideChar(CP_ACP, 0, a, -1, d->szFormat, ACMFORMATDETAILS_FORMAT_CHARS);
        if (!cb(NULL, d, inst, d->fdwSupport))
            break;
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmFormatSuggest(HACMDRIVER had, LPWAVEFORMATEX src, LPWAVEFORMATEX dst, DWORD cbdst, DWORD flags)
{
    if (!src || !dst || cbdst < sizeof(PCMWAVEFORMAT))
        return MMSYSERR_INVALPARAM;
    if (!pcm_ok(src))
        return ACMERR_NOTPOSSIBLE;
    WAVEFORMATEX f = *src;
    if ((flags & ACM_FORMATSUGGESTF_WFORMATTAG) && dst->wFormatTag != WAVE_FORMAT_PCM)
        return ACMERR_NOTPOSSIBLE;
    if (flags & ACM_FORMATSUGGESTF_NCHANNELS)
        f.nChannels = dst->nChannels;
    if (flags & ACM_FORMATSUGGESTF_NSAMPLESPERSEC)
        f.nSamplesPerSec = dst->nSamplesPerSec;
    if (flags & ACM_FORMATSUGGESTF_WBITSPERSAMPLE)
        f.wBitsPerSample = dst->wBitsPerSample;
    f.wFormatTag = WAVE_FORMAT_PCM;
    normalise(&f);
    if (!pcm_ok(&f))
        return ACMERR_NOTPOSSIBLE;
    memcpy(dst, &f, MIN(cbdst, (DWORD)sizeof f));
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ conversion streams */
static ACMSTRM *get(HACMSTREAM h)
{
    ACMSTRM *s = (ACMSTRM *)h;
    return s && s->magic == AS_MAGIC ? s : NULL;
}

MMRESULT WINAPI acmStreamOpen(LPHACMSTREAM ph, HACMDRIVER had, LPWAVEFORMATEX src, LPWAVEFORMATEX dst,
                              LPWAVEFILTER filter, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    if (!src || !dst)
        return MMSYSERR_INVALPARAM;
    if (filter || !pcm_ok(src) || !pcm_ok(dst))
        return ACMERR_NOTPOSSIBLE;
    if (flags & ACM_STREAMOPENF_QUERY)
        return MMSYSERR_NOERROR;
    if (!ph)
        return MMSYSERR_INVALPARAM;
    ACMSTRM *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *s);
    if (!s)
        return MMSYSERR_NOMEM;
    s->magic = AS_MAGIC;
    s->src = *src;
    s->dst = *dst;
    normalise(&s->src);
    normalise(&s->dst);
    s->step = (DWORD)(((u64)s->src.nSamplesPerSec << 16) / s->dst.nSamplesPerSec);
    *ph = (HACMSTREAM)s;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamClose(HACMSTREAM h, DWORD flags)
{
    ACMSTRM *s = get(h);
    if (!s)
        return MMSYSERR_INVALHANDLE;
    s->magic = 0;
    HeapFree(GetProcessHeap(), 0, s);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamSize(HACMSTREAM h, DWORD in, LPDWORD out, DWORD flags)
{
    ACMSTRM *s = get(h);
    if (!s)
        return MMSYSERR_INVALHANDLE;
    if (!out)
        return MMSYSERR_INVALPARAM;
    u64 sr = s->src.nSamplesPerSec, dr = s->dst.nSamplesPerSec;
    if ((flags & ACM_STREAMSIZEF_QUERYMASK) == ACM_STREAMSIZEF_DESTINATION) {
        u64 frames = in / s->dst.nBlockAlign;
        *out = (DWORD)((frames * sr + dr - 1) / dr) * s->src.nBlockAlign;
    } else {
        u64 frames = in / s->src.nBlockAlign;
        *out = (DWORD)((frames * dr + sr - 1) / sr + 1) * s->dst.nBlockAlign;
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamPrepareHeader(HACMSTREAM h, LPACMSTREAMHEADER hdr, DWORD flags)
{
    if (!get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof(ACMSTREAMHEADER))
        return MMSYSERR_INVALPARAM;
    hdr->fdwStatus = (hdr->fdwStatus & ~ACMSTREAMHEADER_STATUSF_INQUEUE) | ACMSTREAMHEADER_STATUSF_PREPARED |
                     ACMSTREAMHEADER_STATUSF_DONE;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamUnprepareHeader(HACMSTREAM h, LPACMSTREAMHEADER hdr, DWORD flags)
{
    if (!get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof(ACMSTREAMHEADER))
        return MMSYSERR_INVALPARAM;
    if (!(hdr->fdwStatus & ACMSTREAMHEADER_STATUSF_PREPARED))
        return ACMERR_UNPREPARED;
    hdr->fdwStatus &= ~ACMSTREAMHEADER_STATUSF_PREPARED;
    return MMSYSERR_NOERROR;
}

static void read_frame(const WAVEFORMATEX *f, const BYTE *p, int *l, int *r)
{
    if (f->wBitsPerSample == 8) {
        *l = ((int)p[0] - 128) << 8;
        *r = f->nChannels == 2 ? ((int)p[1] - 128) << 8 : *l;
    } else {
        *l = (short)(p[0] | (p[1] << 8));
        *r = f->nChannels == 2 ? (short)(p[2] | (p[3] << 8)) : *l;
    }
}

static void write_frame(const WAVEFORMATEX *f, BYTE *p, int l, int r)
{
    if (f->nChannels == 1)
        l = (l + r) / 2;
    for (int c = 0; c < f->nChannels; c++) {
        int v = c ? r : l;
        if (f->wBitsPerSample == 8) {
            p[c] = (BYTE)((v >> 8) + 128);
        } else {
            p[c * 2] = (BYTE)v;
            p[c * 2 + 1] = (BYTE)(v >> 8);
        }
    }
}

MMRESULT WINAPI acmStreamConvert(HACMSTREAM h, LPACMSTREAMHEADER hdr, DWORD flags)
{
    ACMSTRM *s = get(h);
    if (!s)
        return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof(ACMSTREAMHEADER))
        return MMSYSERR_INVALPARAM;
    if (!(hdr->fdwStatus & ACMSTREAMHEADER_STATUSF_PREPARED))
        return ACMERR_UNPREPARED;
    if (flags & ACM_STREAMCONVERTF_START) {
        s->have_cur = s->have_nxt = FALSE;
        s->frac = 0;
    }
    BOOL end = (flags & ACM_STREAMCONVERTF_END) != 0;
    DWORD sb = s->src.nBlockAlign, db = s->dst.nBlockAlign;
    DWORD in_frames = hdr->cbSrcLength / sb, out_frames = hdr->cbDstLength / db;
    const BYTE *in = hdr->pbSrc;
    BYTE *out = hdr->pbDst;
    DWORD ii = 0, oi = 0;
    BOOL hold = FALSE;
    for (;;) {
        if (!s->have_cur) {
            if (ii == in_frames)
                break;
            read_frame(&s->src, in + ii++ * sb, &s->cur[0], &s->cur[1]);
            s->have_cur = TRUE;
        }
        if (!s->have_nxt) {
            if (ii < in_frames) {
                read_frame(&s->src, in + ii++ * sb, &s->nxt[0], &s->nxt[1]);
                s->have_nxt = TRUE;
            } else if (end) {
                s->nxt[0] = s->cur[0];
                s->nxt[1] = s->cur[1];
                hold = TRUE;
            } else {
                break;
            }
        }
        if (oi == out_frames)
            break;
        int fr = (int)(s->frac >> 1);
        int l = s->cur[0] + (((s->nxt[0] - s->cur[0]) * fr) >> 15);
        int r = s->cur[1] + (((s->nxt[1] - s->cur[1]) * fr) >> 15);
        write_frame(&s->dst, out + oi++ * db, l, r);
        s->frac += s->step;
        while (s->frac >= 65536 && s->have_cur) {
            s->frac -= 65536;
            if (hold) {
                s->have_cur = FALSE;        /* the last frame has been spent */
                break;
            }
            s->cur[0] = s->nxt[0];
            s->cur[1] = s->nxt[1];
            s->have_nxt = FALSE;
            if (ii < in_frames) {
                read_frame(&s->src, in + ii++ * sb, &s->nxt[0], &s->nxt[1]);
                s->have_nxt = TRUE;
            } else if (end) {
                s->nxt[0] = s->cur[0];
                s->nxt[1] = s->cur[1];
                hold = TRUE;
            } else {
                break;
            }
        }
        if (!s->have_cur)
            break;
        if (s->frac >= 65536)
            break;                          /* waiting for more input */
    }
    if (end && hold) {
        s->have_cur = s->have_nxt = FALSE;
        s->frac = 0;
    }
    hdr->cbSrcLengthUsed = ii * sb;
    hdr->cbDstLengthUsed = oi * db;
    hdr->fdwStatus |= ACMSTREAMHEADER_STATUSF_DONE;
    hdr->fdwStatus &= ~ACMSTREAMHEADER_STATUSF_INQUEUE;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamReset(HACMSTREAM h, DWORD flags)
{
    ACMSTRM *s = get(h);
    if (!s)
        return MMSYSERR_INVALHANDLE;
    s->have_cur = s->have_nxt = FALSE;
    s->frac = 0;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI acmStreamMessage(HACMSTREAM h, UINT msg, LPARAM a, LPARAM b)
{
    return get(h) ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(inst);
    return TRUE;
}
