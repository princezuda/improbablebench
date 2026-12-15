/*
 * DirectSound. The COM objects are plain C structures whose first member is
 * a vtable pointer. All playing secondary buffers of a process are mixed by
 * one thread into a single kernel PCM stream (44.1 kHz, 16-bit stereo),
 * which it keeps about 40 ms ahead of the listener: every 10 ms it tops the
 * stream up, resampling each buffer from its own rate with linear
 * interpolation and applying its volume and pan. With DSSCL_WRITEPRIMARY the
 * application writes the primary buffer itself and that is played instead.
 */
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include "sys.h"

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define OUT_RATE     44100
#define LEAD_FRAMES  (OUT_RATE * 40 / 1000)     /* kept ahead of the kernel mixer */
#define MAX_CHUNK    2048

/* interface identifiers (the published values of the DirectSound API) */
static const GUID iid_unknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID iid_ds = { 0x279AFA83, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const GUID iid_ds8 = { 0xC50A7E93, 0xF395, 0x4834, { 0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66 } };
static const GUID iid_dsb = { 0x279AFA85, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const GUID iid_dsb8 = { 0x6825A449, 0x7524, 0x4D82, { 0x92, 0x0F, 0x50, 0xE3, 0x6A, 0xB3, 0xAB, 0x1E } };
static const GUID iid_notify = { 0xB0210783, 0x89CD, 0x11D0, { 0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16 } };
static const GUID devid_default = { 0xDEF00000, 0x9C6D, 0x47ED, { 0xAA, 0xF1, 0x4D, 0xDA, 0x8F, 0x2B, 0x5C, 0x03 } };
/* this system's one output device */
static const GUID devid_infinity = { 0x1F95A0D1, 0x5E7B, 0x4C33, { 0x9A, 0x10, 0x49, 0x4E, 0x46, 0x39, 0x35, 0x01 } };

static BOOL same_guid(const GUID *a, const GUID *b) { return !memcmp(a, b, sizeof *a); }

/* ------------------------------------------------------------------ objects */
typedef struct DSOBJ DSOBJ;
typedef struct DSBUF DSBUF;

typedef struct {
    BYTE *mem;
    DWORD size;
    LONG refs;
} DSDATA;

struct DSBUF {
    const void *vtbl;
    LONG refs;
    struct { const void *vtbl; } notify_if;
    DSBUF *next;
    DSOBJ *ds;
    BOOL primary;
    DWORD flags;
    WAVEFORMATEX fmt;
    DSDATA *data;
    DWORD freq;
    LONG volume, pan;
    DWORD gain_l, gain_r;           /* Q16 */
    BOOL playing, looping;
    DWORD pos;                      /* byte offset of the next frame to mix */
    DWORD frac;                     /* Q16 fraction between pos and the next frame */
    DSBPOSITIONNOTIFY *notes;
    DWORD nnotes;
};

struct DSOBJ {
    const void *vtbl;
    LONG refs;
    DWORD level;
    DWORD speaker;
    BOOL init;
    DSBUF *primary;
};

/* per-process mixing device */
static CRITICAL_SECTION dev_cs;
static volatile LONG dev_ready;
static DSBUF *all_bufs;
static int users;
static u32 kstream;
static HANDLE mix_thread, mix_wake;
static volatile BOOL mix_quit;
static BOOL write_primary;
static DWORD prim_gain_l = 65536, prim_gain_r = 65536;
static DWORD gain_tab[256];         /* 2^(-i/256), Q16 */

static void dev_setup(void)
{
    if (dev_ready == 2)
        return;
    if (InterlockedCompareExchange(&dev_ready, 1, 0) == 0) {
        InitializeCriticalSection(&dev_cs);
        double g = 65536.0, step = 0.99729605686;      /* 2^(-1/256) */
        for (int i = 0; i < 256; i++) {
            gain_tab[i] = (DWORD)(int)(g + 0.5);
            g *= step;
        }
        dev_ready = 2;
    } else {
        while (dev_ready != 2)
            Sleep(0);
    }
}

/* hundredths of a decibel (<= 0) to a Q16 gain */
static DWORD mb_gain(LONG mb)
{
    if (mb >= 0)
        return 65536;
    if (mb <= DSBVOLUME_MIN)
        return 0;
    DWORD x = (DWORD)(-mb) * 256 * 100 / 60206;   /* 1/256 octaves (6.0206 dB each) */
    DWORD oct = x >> 8;
    return oct >= 16 ? 0 : gain_tab[x & 255] >> oct;
}

static void update_gain(DSBUF *b)
{
    DWORD g = mb_gain(b->volume);
    DWORD l = g, r = g;
    if (b->pan > 0)
        l = (DWORD)(((u64)g * mb_gain(-b->pan)) >> 16);
    else if (b->pan < 0)
        r = (DWORD)(((u64)g * mb_gain(b->pan)) >> 16);
    b->gain_l = l;
    b->gain_r = r;
    if (b->primary) {
        prim_gain_l = l;
        prim_gain_r = r;
    }
}

static void data_release(DSDATA *d)
{
    if (d && InterlockedDecrement(&d->refs) == 0) {
        HeapFree(GetProcessHeap(), 0, d->mem);
        HeapFree(GetProcessHeap(), 0, d);
    }
}

/* ------------------------------------------------------------------ mixing */
static inline void frame_at(DSBUF *b, DWORD pos, int *l, int *r)
{
    const BYTE *p = b->data->mem + pos;
    if (b->fmt.wBitsPerSample == 8) {
        *l = ((int)p[0] - 128) << 8;
        *r = b->fmt.nChannels == 2 ? ((int)p[1] - 128) << 8 : *l;
    } else {
        *l = (short)(p[0] | (p[1] << 8));
        *r = b->fmt.nChannels == 2 ? (short)(p[2] | (p[3] << 8)) : *l;
    }
}

static void fire_notes(DSBUF *b, DWORD from, DWORD to, BOOL wrapped)
{
    for (DWORD i = 0; i < b->nnotes; i++) {
        DWORD o = b->notes[i].dwOffset;
        if (o == DSBPN_OFFSETSTOP)
            continue;
        BOOL hit = wrapped ? (o >= from || o < to) : (o >= from && o < to);
        if (hit && b->notes[i].hEventNotify)
            SetEvent(b->notes[i].hEventNotify);
    }
}

static void stop_notes(DSBUF *b)
{
    for (DWORD i = 0; i < b->nnotes; i++)
        if (b->notes[i].dwOffset == DSBPN_OFFSETSTOP && b->notes[i].hEventNotify)
            SetEvent(b->notes[i].hEventNotify);
}

static void mix_buffer(DSBUF *b, int *acc, int n)
{
    DWORD fb = b->fmt.nBlockAlign, size = b->data->size - b->data->size % fb;
    if (!size)
        return;
    DWORD step = (DWORD)(((u64)b->freq << 16) / OUT_RATE);
    DWORD pos = b->pos, frac = b->frac, start = pos;
    BOOL wrapped = FALSE;
    int gl = (int)b->gain_l, gr = (int)b->gain_r;
    if (b->primary) {
        gl = gr = 65536;
    }
    for (int i = 0; i < n; i++) {
        int l0, r0, l1, r1;
        frame_at(b, pos, &l0, &r0);
        DWORD nxt = pos + fb;
        if (nxt >= size)
            nxt = b->looping ? 0 : pos;
        frame_at(b, nxt, &l1, &r1);
        int h = (int)(frac >> 1);
        int l = l0 + (((l1 - l0) * h) >> 15);
        int r = r0 + (((r1 - r0) * h) >> 15);
        acc[i * 2] += (int)(((s64)l * gl) >> 16);
        acc[i * 2 + 1] += (int)(((s64)r * gr) >> 16);
        frac += step;
        while (frac >= 65536) {
            frac -= 65536;
            pos += fb;
            if (pos >= size) {
                if (!b->looping) {
                    b->playing = FALSE;
                    b->pos = 0;
                    b->frac = 0;
                    fire_notes(b, start, size, FALSE);
                    stop_notes(b);
                    return;
                }
                pos = 0;
                wrapped = TRUE;
            }
        }
    }
    fire_notes(b, start, pos, wrapped);
    b->pos = pos;
    b->frac = frac;
}

/* bytes written but not yet heard, and bytes the kernel mixer has not taken yet */
static u32 queued_out(void)
{
    u32 st[2] = { 0, 0 };
    if (kstream)
        SYSCALL(SYS_WAVE_STATUS, kstream, (u32)st, 2);
    return st[1];
}

static u32 unmixed_out(void)
{
    u32 st[5] = { 0, 0, 0, 0, 0 };
    if (kstream)
        SYSCALL(SYS_WAVE_STATUS, kstream, (u32)st, 5);
    return st[4];
}

static DWORD WINAPI mixer(LPVOID arg)
{
    static int acc[MAX_CHUNK * 2];
    static short out[MAX_CHUNK * 2];
    while (!mix_quit) {
        EnterCriticalSection(&dev_cs);
        BOOL any = FALSE;
        for (DSBUF *b = all_bufs; b; b = b->next)
            if (b->playing && (write_primary ? b->primary : !b->primary))
                any = TRUE;
        if (any && !kstream) {
            u32 k = SYSCALL(SYS_WAVE_OPEN, OUT_RATE, 2, 16);
            if (!SYSERR(k))
                kstream = k;
        }
        if (any && kstream) {
            u32 have = unmixed_out() / 4;
            int n = have < LEAD_FRAMES ? (int)MIN(LEAD_FRAMES - have, (u32)MAX_CHUNK) : 0;
            if (n > 0) {
                memset(acc, 0, n * 2 * sizeof acc[0]);
                for (DSBUF *b = all_bufs; b; b = b->next)
                    if (b->playing && (write_primary ? b->primary : !b->primary))
                        mix_buffer(b, acc, n);
                for (int i = 0; i < n; i++) {
                    int l = (int)(((s64)acc[i * 2] * (int)prim_gain_l) >> 16);
                    int r = (int)(((s64)acc[i * 2 + 1] * (int)prim_gain_r) >> 16);
                    out[i * 2] = (short)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
                    out[i * 2 + 1] = (short)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
                }
                SYSCALL(SYS_WAVE_WRITE, kstream, (u32)out, n * 4, 0xFFFFFFFE);
            }
        }
        LeaveCriticalSection(&dev_cs);
        WaitForSingleObject(mix_wake, any ? 10 : 200);
    }
    return 0;
}

/* where the listener is, in the buffer: the mix position minus what is still queued */
static void cursors(DSBUF *b, DWORD *play, DWORD *write)
{
    DWORD fb = b->fmt.nBlockAlign, size = b->data->size - b->data->size % fb;
    DWORD w = b->pos, p = b->pos;
    if (b->playing && size) {
        u32 lag_frames = (u32)((u64)(queued_out() / 4) * b->freq / OUT_RATE);
        DWORD lag = (lag_frames * fb) % size;
        p = b->looping ? (b->pos + size - lag) % size : (b->pos > lag ? b->pos - lag : 0);
        w = (b->pos + fb * (b->freq / 100)) % size;     /* 10 ms past the mix point */
    }
    if (play)
        *play = p;
    if (write)
        *write = w;
}

/* ------------------------------------------------------------------ IDirectSoundNotify */
#define BUF_OF_NOTIFY(p) ((DSBUF *)((BYTE *)(p) - offsetof(DSBUF, notify_if)))
static ULONG WINAPI dsb_AddRef(DSBUF *b);
static ULONG WINAPI dsb_Release(DSBUF *b);
static HRESULT WINAPI dsb_QueryInterface(DSBUF *b, REFIID iid, void **out);

static HRESULT WINAPI ntf_QueryInterface(void *self, REFIID iid, void **out)
{
    return dsb_QueryInterface(BUF_OF_NOTIFY(self), iid, out);
}
static ULONG WINAPI ntf_AddRef(void *self) { return dsb_AddRef(BUF_OF_NOTIFY(self)); }
static ULONG WINAPI ntf_Release(void *self) { return dsb_Release(BUF_OF_NOTIFY(self)); }

static HRESULT WINAPI ntf_SetNotificationPositions(void *self, DWORD n, LPCDSBPOSITIONNOTIFY list)
{
    DSBUF *b = BUF_OF_NOTIFY(self);
    if (n && !list)
        return DSERR_INVALIDPARAM;
    if (b->playing)
        return DSERR_INVALIDCALL;
    for (DWORD i = 0; i < n; i++)
        if (list[i].dwOffset != DSBPN_OFFSETSTOP && list[i].dwOffset >= b->data->size)
            return DSERR_INVALIDPARAM;
    DSBPOSITIONNOTIFY *copy = NULL;
    if (n) {
        copy = HeapAlloc(GetProcessHeap(), 0, n * sizeof *copy);
        if (!copy)
            return DSERR_OUTOFMEMORY;
        memcpy(copy, list, n * sizeof *copy);
    }
    EnterCriticalSection(&dev_cs);
    DSBPOSITIONNOTIFY *old = b->notes;
    b->notes = copy;
    b->nnotes = n;
    LeaveCriticalSection(&dev_cs);
    if (old)
        HeapFree(GetProcessHeap(), 0, old);
    return DS_OK;
}

static const struct {
    void *qi, *addref, *release, *set;
} notify_vtbl = { ntf_QueryInterface, ntf_AddRef, ntf_Release, ntf_SetNotificationPositions };

/* ------------------------------------------------------------------ IDirectSoundBuffer */
static HRESULT WINAPI dsb_QueryInterface(DSBUF *b, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (same_guid(iid, &iid_unknown) || same_guid(iid, &iid_dsb) || same_guid(iid, &iid_dsb8))
        *out = b;
    else if (same_guid(iid, &iid_notify) && !b->primary)
        *out = &b->notify_if;
    else
        return E_NOINTERFACE;
    dsb_AddRef(b);
    return S_OK;
}

static ULONG WINAPI dsb_AddRef(DSBUF *b) { return InterlockedIncrement(&b->refs); }

static ULONG WINAPI dsb_Release(DSBUF *b)
{
    LONG r = InterlockedDecrement(&b->refs);
    if (r > 0)
        return r;
    if (b->primary) {
        b->refs = 0;            /* the primary lives as long as its DirectSound object */
        return 0;
    }
    EnterCriticalSection(&dev_cs);
    for (DSBUF **pp = &all_bufs; *pp; pp = &(*pp)->next)
        if (*pp == b) {
            *pp = b->next;
            break;
        }
    LeaveCriticalSection(&dev_cs);
    data_release(b->data);
    if (b->notes)
        HeapFree(GetProcessHeap(), 0, b->notes);
    HeapFree(GetProcessHeap(), 0, b);
    return 0;
}

static HRESULT WINAPI dsb_GetCaps(DSBUF *b, LPDSBCAPS caps)
{
    if (!caps || caps->dwSize < sizeof(DSBCAPS))
        return DSERR_INVALIDPARAM;
    caps->dwFlags = b->flags | DSBCAPS_LOCSOFTWARE;
    caps->dwBufferBytes = b->data->size;
    caps->dwUnlockTransferRate = 0;
    caps->dwPlayCpuOverhead = 0;
    return DS_OK;
}

static HRESULT WINAPI dsb_GetCurrentPosition(DSBUF *b, LPDWORD play, LPDWORD write)
{
    EnterCriticalSection(&dev_cs);
    cursors(b, play, write);
    LeaveCriticalSection(&dev_cs);
    return DS_OK;
}

static HRESULT WINAPI dsb_GetFormat(DSBUF *b, LPWAVEFORMATEX f, DWORD size, LPDWORD written)
{
    DWORD need = sizeof(WAVEFORMATEX);
    if (!f) {
        if (!written)
            return DSERR_INVALIDPARAM;
        *written = need;
        return DS_OK;
    }
    memcpy(f, &b->fmt, MIN(size, need));
    if (written)
        *written = MIN(size, need);
    return DS_OK;
}

static HRESULT WINAPI dsb_GetVolume(DSBUF *b, LPLONG v)
{
    if (!v)
        return DSERR_INVALIDPARAM;
    *v = b->volume;
    return DS_OK;
}

static HRESULT WINAPI dsb_GetPan(DSBUF *b, LPLONG p)
{
    if (!p)
        return DSERR_INVALIDPARAM;
    *p = b->pan;
    return DS_OK;
}

static HRESULT WINAPI dsb_GetFrequency(DSBUF *b, LPDWORD f)
{
    if (!f)
        return DSERR_INVALIDPARAM;
    *f = b->freq;
    return DS_OK;
}

static HRESULT WINAPI dsb_GetStatus(DSBUF *b, LPDWORD st)
{
    if (!st)
        return DSERR_INVALIDPARAM;
    *st = (b->playing ? DSBSTATUS_PLAYING : 0) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0);
    return DS_OK;
}

static HRESULT WINAPI dsb_Initialize(DSBUF *b, LPDIRECTSOUND ds, LPCDSBUFFERDESC desc) { return DSERR_ALREADYINITIALIZED; }

static HRESULT WINAPI dsb_Lock(DSBUF *b, DWORD off, DWORD bytes, LPVOID *p1, LPDWORD b1, LPVOID *p2, LPDWORD b2,
                               DWORD flags)
{
    if (b->primary && !write_primary)
        return DSERR_PRIOLEVELNEEDED;
    if (!p1 || !b1)
        return DSERR_INVALIDPARAM;
    DWORD size = b->data->size;
    if (flags & DSBLOCK_FROMWRITECURSOR)
        cursors(b, NULL, &off);
    if (flags & DSBLOCK_ENTIREBUFFER)
        bytes = size;
    if (off >= size || bytes > size || !bytes)
        return DSERR_INVALIDPARAM;
    DWORD first = MIN(bytes, size - off);
    *p1 = b->data->mem + off;
    *b1 = first;
    if (p2)
        *p2 = bytes > first ? b->data->mem : NULL;
    if (b2)
        *b2 = bytes - first;
    return DS_OK;
}

static HRESULT WINAPI dsb_Play(DSBUF *b, DWORD r1, DWORD prio, DWORD flags)
{
    if (b->primary && !(flags & DSBPLAY_LOOPING))
        return DSERR_INVALIDPARAM;
    EnterCriticalSection(&dev_cs);
    b->looping = (flags & DSBPLAY_LOOPING) != 0;
    b->playing = TRUE;
    LeaveCriticalSection(&dev_cs);
    SetEvent(mix_wake);
    return DS_OK;
}

static HRESULT WINAPI dsb_SetCurrentPosition(DSBUF *b, DWORD pos)
{
    if (pos >= b->data->size)
        return DSERR_INVALIDPARAM;
    EnterCriticalSection(&dev_cs);
    b->pos = pos - pos % b->fmt.nBlockAlign;
    b->frac = 0;
    LeaveCriticalSection(&dev_cs);
    return DS_OK;
}

static BOOL fmt_ok(const WAVEFORMATEX *f)
{
    return f && f->wFormatTag == WAVE_FORMAT_PCM && (f->nChannels == 1 || f->nChannels == 2) &&
           (f->wBitsPerSample == 8 || f->wBitsPerSample == 16) && f->nSamplesPerSec >= DSBFREQUENCY_MIN &&
           f->nSamplesPerSec <= DSBFREQUENCY_MAX;
}

static HRESULT WINAPI dsb_SetFormat(DSBUF *b, LPCWAVEFORMATEX f)
{
    if (!b->primary)
        return DSERR_INVALIDCALL;
    if (!fmt_ok(f))
        return DSERR_BADFORMAT;
    if (b->ds->level < DSSCL_PRIORITY)
        return DSERR_PRIOLEVELNEEDED;
    EnterCriticalSection(&dev_cs);
    b->fmt = *f;
    b->fmt.cbSize = 0;
    b->fmt.nBlockAlign = f->nChannels * f->wBitsPerSample / 8;
    b->fmt.nAvgBytesPerSec = f->nSamplesPerSec * b->fmt.nBlockAlign;
    b->freq = f->nSamplesPerSec;
    b->pos = 0;
    LeaveCriticalSection(&dev_cs);
    return DS_OK;
}

static HRESULT WINAPI dsb_SetVolume(DSBUF *b, LONG v)
{
    if (v > DSBVOLUME_MAX || v < DSBVOLUME_MIN)
        return DSERR_INVALIDPARAM;
    b->volume = v;
    update_gain(b);
    return DS_OK;
}

static HRESULT WINAPI dsb_SetPan(DSBUF *b, LONG p)
{
    if (p > DSBPAN_RIGHT || p < DSBPAN_LEFT)
        return DSERR_INVALIDPARAM;
    b->pan = p;
    update_gain(b);
    return DS_OK;
}

static HRESULT WINAPI dsb_SetFrequency(DSBUF *b, DWORD f)
{
    if (b->primary)
        return DSERR_CONTROLUNAVAIL;
    if (f == DSBFREQUENCY_ORIGINAL)
        f = b->fmt.nSamplesPerSec;
    if (f < DSBFREQUENCY_MIN || f > DSBFREQUENCY_MAX)
        return DSERR_INVALIDPARAM;
    b->freq = f;
    return DS_OK;
}

static HRESULT WINAPI dsb_Stop(DSBUF *b)
{
    EnterCriticalSection(&dev_cs);
    BOOL was = b->playing;
    b->playing = FALSE;
    LeaveCriticalSection(&dev_cs);
    if (was)
        stop_notes(b);
    return DS_OK;
}

static HRESULT WINAPI dsb_Unlock(DSBUF *b, LPVOID p1, DWORD n1, LPVOID p2, DWORD n2)
{
    BYTE *m = b->data->mem;
    if (!p1 || (BYTE *)p1 < m || (BYTE *)p1 + n1 > m + b->data->size)
        return DSERR_INVALIDPARAM;
    return DS_OK;
}

static HRESULT WINAPI dsb_Restore(DSBUF *b) { return DS_OK; }
static HRESULT WINAPI dsb_SetFX(DSBUF *b, DWORD n, void *d, LPDWORD r) { return DSERR_CONTROLUNAVAIL; }
static HRESULT WINAPI dsb_AcquireResources(DSBUF *b, DWORD f, DWORD n, LPDWORD r) { return DS_OK; }
static HRESULT WINAPI dsb_GetObjectInPath(DSBUF *b, REFGUID g, DWORD i, REFGUID iid, void **o) { return DSERR_OBJECTNOTFOUND; }

static void *const dsb_vtbl[] = {
    dsb_QueryInterface, dsb_AddRef, dsb_Release, dsb_GetCaps, dsb_GetCurrentPosition, dsb_GetFormat,
    dsb_GetVolume, dsb_GetPan, dsb_GetFrequency, dsb_GetStatus, dsb_Initialize, dsb_Lock, dsb_Play,
    dsb_SetCurrentPosition, dsb_SetFormat, dsb_SetVolume, dsb_SetPan, dsb_SetFrequency, dsb_Stop, dsb_Unlock,
    dsb_Restore, dsb_SetFX, dsb_AcquireResources, dsb_GetObjectInPath,
};

static DSBUF *new_buffer(DSOBJ *ds, BOOL primary, DWORD flags, const WAVEFORMATEX *f, DSDATA *data)
{
    DSBUF *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *b);
    if (!b)
        return NULL;
    b->vtbl = dsb_vtbl;
    b->notify_if.vtbl = &notify_vtbl;
    b->refs = 1;
    b->ds = ds;
    b->primary = primary;
    b->flags = flags;
    b->fmt = *f;
    b->fmt.cbSize = 0;
    b->fmt.nBlockAlign = f->nChannels * f->wBitsPerSample / 8;
    b->fmt.nAvgBytesPerSec = f->nSamplesPerSec * b->fmt.nBlockAlign;
    b->freq = f->nSamplesPerSec;
    b->data = data;
    update_gain(b);
    EnterCriticalSection(&dev_cs);
    b->next = all_bufs;
    all_bufs = b;
    LeaveCriticalSection(&dev_cs);
    return b;
}

static DSDATA *new_data(DWORD size)
{
    DSDATA *d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *d);
    if (!d)
        return NULL;
    d->mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (!d->mem) {
        HeapFree(GetProcessHeap(), 0, d);
        return NULL;
    }
    d->size = size;
    d->refs = 1;
    return d;
}

/* ------------------------------------------------------------------ IDirectSound */
static ULONG WINAPI ds_AddRef(DSOBJ *ds) { return InterlockedIncrement(&ds->refs); }

static HRESULT WINAPI ds_QueryInterface(DSOBJ *ds, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!same_guid(iid, &iid_unknown) && !same_guid(iid, &iid_ds) && !same_guid(iid, &iid_ds8))
        return E_NOINTERFACE;
    *out = ds;
    ds_AddRef(ds);
    return S_OK;
}

static void device_release(void)
{
    EnterCriticalSection(&dev_cs);
    BOOL last = --users == 0;
    LeaveCriticalSection(&dev_cs);
    if (!last)
        return;
    mix_quit = TRUE;
    SetEvent(mix_wake);
    WaitForSingleObject(mix_thread, 2000);
    CloseHandle(mix_thread);
    CloseHandle(mix_wake);
    mix_thread = mix_wake = NULL;
    mix_quit = FALSE;
    if (kstream) {
        SYSCALL(SYS_WAVE_CLOSE, kstream);
        kstream = 0;
    }
}

static ULONG WINAPI ds_Release(DSOBJ *ds)
{
    LONG r = InterlockedDecrement(&ds->refs);
    if (r > 0)
        return r;
    /* secondary buffers belonging to this object stop playing */
    EnterCriticalSection(&dev_cs);
    for (DSBUF *b = all_bufs; b; b = b->next)
        if (b->ds == ds)
            b->playing = FALSE;
    DSBUF *p = ds->primary;
    if (p) {
        for (DSBUF **pp = &all_bufs; *pp; pp = &(*pp)->next)
            if (*pp == p) {
                *pp = p->next;
                break;
            }
    }
    if (ds->level == DSSCL_WRITEPRIMARY)
        write_primary = FALSE;
    LeaveCriticalSection(&dev_cs);
    if (p) {
        data_release(p->data);
        HeapFree(GetProcessHeap(), 0, p);
    }
    if (ds->init)
        device_release();
    HeapFree(GetProcessHeap(), 0, ds);
    return 0;
}

static HRESULT WINAPI ds_Initialize(DSOBJ *ds, LPCGUID guid)
{
    if (ds->init)
        return DSERR_ALREADYINITIALIZED;
    if (guid && !same_guid(guid, &devid_default) && !same_guid(guid, &devid_infinity))
        return DSERR_NODRIVER;
    dev_setup();
    EnterCriticalSection(&dev_cs);
    if (users++ == 0) {
        mix_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
        mix_thread = CreateThread(NULL, 0, mixer, NULL, 0, NULL);
        if (mix_thread)
            SetThreadPriority(mix_thread, THREAD_PRIORITY_TIME_CRITICAL);
    }
    LeaveCriticalSection(&dev_cs);
    /* the primary buffer: 22.05 kHz 8-bit stereo until SetFormat, like the original */
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, 22050, 44100, 2, 8, 0 };
    DSDATA *d = new_data(8192);
    ds->primary = d ? new_buffer(ds, TRUE, DSBCAPS_PRIMARYBUFFER, &f, d) : NULL;
    if (ds->primary)
        ds->primary->refs = 0;
    ds->level = DSSCL_NORMAL;
    ds->speaker = DSSPEAKER_STEREO;
    ds->init = TRUE;
    return DS_OK;
}

static HRESULT WINAPI ds_CreateSoundBuffer(DSOBJ *ds, LPCDSBUFFERDESC desc, LPDIRECTSOUNDBUFFER *out, IUnknown *outer)
{
    if (!ds->init)
        return DSERR_UNINITIALIZED;
    if (!desc || !out || desc->dwSize < sizeof(DSBUFFERDESC1))
        return DSERR_INVALIDPARAM;
    if (outer)
        return DSERR_NOAGGREGATION;
    *out = NULL;
    if (desc->dwFlags & DSBCAPS_PRIMARYBUFFER) {
        if (desc->lpwfxFormat || desc->dwBufferBytes)
            return DSERR_INVALIDPARAM;
        if (!ds->primary)
            return DSERR_OUTOFMEMORY;
        ds->primary->flags = desc->dwFlags;
        dsb_AddRef(ds->primary);
        *out = (LPDIRECTSOUNDBUFFER)ds->primary;
        return DS_OK;
    }
    const WAVEFORMATEX *f = desc->lpwfxFormat;
    if (!fmt_ok(f))
        return DSERR_BADFORMAT;
    DWORD block = f->nChannels * f->wBitsPerSample / 8;
    if (desc->dwBufferBytes < DSBSIZE_MIN || desc->dwBufferBytes > DSBSIZE_MAX)
        return DSERR_INVALIDPARAM;
    DSDATA *d = new_data(desc->dwBufferBytes - desc->dwBufferBytes % block);
    if (!d)
        return DSERR_OUTOFMEMORY;
    DSBUF *b = new_buffer(ds, FALSE, desc->dwFlags & ~DSBCAPS_LOCHARDWARE, f, d);
    if (!b) {
        data_release(d);
        return DSERR_OUTOFMEMORY;
    }
    *out = (LPDIRECTSOUNDBUFFER)b;
    return DS_OK;
}

static HRESULT WINAPI ds_GetCaps(DSOBJ *ds, LPDSCAPS caps)
{
    if (!ds->init)
        return DSERR_UNINITIALIZED;
    if (!caps || caps->dwSize < sizeof(DSCAPS))
        return DSERR_INVALIDPARAM;
    DWORD sz = caps->dwSize;
    memset(caps, 0, sizeof *caps);
    caps->dwSize = sz;
    caps->dwFlags = DSCAPS_PRIMARYMONO | DSCAPS_PRIMARYSTEREO | DSCAPS_PRIMARY8BIT | DSCAPS_PRIMARY16BIT |
                    DSCAPS_CONTINUOUSRATE | DSCAPS_SECONDARYMONO | DSCAPS_SECONDARYSTEREO |
                    DSCAPS_SECONDARY8BIT | DSCAPS_SECONDARY16BIT;
    caps->dwMinSecondarySampleRate = DSBFREQUENCY_MIN;
    caps->dwMaxSecondarySampleRate = DSBFREQUENCY_MAX;
    caps->dwPrimaryBuffers = 1;
    caps->dwMaxHwMixingAllBuffers = caps->dwMaxHwMixingStaticBuffers = caps->dwMaxHwMixingStreamingBuffers = 0;
    caps->dwFreeHwMixingAllBuffers = 0;
    caps->dwTotalHwMemBytes = caps->dwFreeHwMemBytes = 0;
    caps->dwUnlockTransferRateHwBuffers = 0;
    caps->dwPlayCpuOverheadSwBuffers = 1;
    return DS_OK;
}

static HRESULT WINAPI ds_DuplicateSoundBuffer(DSOBJ *ds, LPDIRECTSOUNDBUFFER orig, LPDIRECTSOUNDBUFFER *out)
{
    DSBUF *o = (DSBUF *)orig;
    if (!o || !out)
        return DSERR_INVALIDPARAM;
    if (o->primary)
        return DSERR_INVALIDCALL;
    InterlockedIncrement(&o->data->refs);
    DSBUF *b = new_buffer(ds, FALSE, o->flags, &o->fmt, o->data);
    if (!b) {
        data_release(o->data);
        return DSERR_OUTOFMEMORY;
    }
    b->freq = o->freq;
    b->volume = o->volume;
    b->pan = o->pan;
    update_gain(b);
    *out = (LPDIRECTSOUNDBUFFER)b;
    return DS_OK;
}

static HRESULT WINAPI ds_SetCooperativeLevel(DSOBJ *ds, HWND h, DWORD level)
{
    if (level < DSSCL_NORMAL || level > DSSCL_WRITEPRIMARY)
        return DSERR_INVALIDPARAM;
    EnterCriticalSection(&dev_cs);
    ds->level = level;
    write_primary = level == DSSCL_WRITEPRIMARY;
    LeaveCriticalSection(&dev_cs);
    return DS_OK;
}

static HRESULT WINAPI ds_Compact(DSOBJ *ds) { return ds->init ? DS_OK : DSERR_UNINITIALIZED; }

static HRESULT WINAPI ds_GetSpeakerConfig(DSOBJ *ds, LPDWORD c)
{
    if (!c)
        return DSERR_INVALIDPARAM;
    *c = ds->speaker;
    return DS_OK;
}

static HRESULT WINAPI ds_SetSpeakerConfig(DSOBJ *ds, DWORD c)
{
    ds->speaker = c;
    return DS_OK;
}

static HRESULT WINAPI ds_VerifyCertification(DSOBJ *ds, LPDWORD c)
{
    if (!c)
        return DSERR_INVALIDPARAM;
    *c = DS_UNCERTIFIED;
    return DS_OK;
}

static void *const ds_vtbl[] = {
    ds_QueryInterface, ds_AddRef, ds_Release, ds_CreateSoundBuffer, ds_GetCaps, ds_DuplicateSoundBuffer,
    ds_SetCooperativeLevel, ds_Compact, ds_GetSpeakerConfig, ds_SetSpeakerConfig, ds_Initialize,
    ds_VerifyCertification,
};

/* ------------------------------------------------------------------ exports */
static HRESULT create(LPCGUID guid, void **out, LPUNKNOWN outer)
{
    if (!out)
        return DSERR_INVALIDPARAM;
    *out = NULL;
    if (outer)
        return DSERR_NOAGGREGATION;
    DSOBJ *ds = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *ds);
    if (!ds)
        return DSERR_OUTOFMEMORY;
    ds->vtbl = ds_vtbl;
    ds->refs = 1;
    HRESULT r = ds_Initialize(ds, guid);
    if (r != DS_OK) {
        HeapFree(GetProcessHeap(), 0, ds);
        return r;
    }
    *out = ds;
    return DS_OK;
}

HRESULT WINAPI DirectSoundCreate(LPCGUID guid, LPDIRECTSOUND *out, LPUNKNOWN outer)
{
    return create(guid, (void **)out, outer);
}

HRESULT WINAPI DirectSoundCreate8(LPCGUID guid, LPDIRECTSOUND8 *out, LPUNKNOWN outer)
{
    return create(guid, (void **)out, outer);
}

HRESULT WINAPI DirectSoundEnumerateA(LPDSENUMCALLBACKA cb, LPVOID ctx)
{
    if (!cb)
        return DSERR_INVALIDPARAM;
    if (cb(NULL, "Primary Sound Driver", "", ctx))
        cb((LPGUID)&devid_infinity, "Infinity Sound", "infsnd.drv", ctx);
    return DS_OK;
}

HRESULT WINAPI DirectSoundEnumerateW(LPDSENUMCALLBACKW cb, LPVOID ctx)
{
    static const WCHAR prim[] = { 'P', 'r', 'i', 'm', 'a', 'r', 'y', ' ', 'S', 'o', 'u', 'n', 'd', ' ', 'D', 'r', 'i', 'v', 'e', 'r', 0 };
    static const WCHAR name[] = { 'I', 'n', 'f', 'i', 'n', 'i', 't', 'y', ' ', 'S', 'o', 'u', 'n', 'd', 0 };
    static const WCHAR drv[] = { 'i', 'n', 'f', 's', 'n', 'd', '.', 'd', 'r', 'v', 0 };
    static const WCHAR empty[] = { 0 };
    if (!cb)
        return DSERR_INVALIDPARAM;
    if (cb(NULL, prim, empty, ctx))
        cb((LPGUID)&devid_infinity, name, drv, ctx);
    return DS_OK;
}

HRESULT WINAPI DirectSoundCaptureCreate(LPCGUID guid, LPDIRECTSOUNDCAPTURE *out, LPUNKNOWN outer)
{
    if (out)
        *out = NULL;
    return DSERR_NODRIVER;
}

HRESULT WINAPI DirectSoundCaptureCreate8(LPCGUID guid, LPDIRECTSOUNDCAPTURE8 *out, LPUNKNOWN outer)
{
    if (out)
        *out = NULL;
    return DSERR_NODRIVER;
}

HRESULT WINAPI DirectSoundCaptureEnumerateA(LPDSENUMCALLBACKA cb, LPVOID ctx) { return cb ? DS_OK : DSERR_INVALIDPARAM; }
HRESULT WINAPI DirectSoundCaptureEnumerateW(LPDSENUMCALLBACKW cb, LPVOID ctx) { return cb ? DS_OK : DSERR_INVALIDPARAM; }

HRESULT WINAPI DllCanUnloadNow(void) { return users ? S_FALSE : S_OK; }

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, LPVOID *out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        dev_setup();
    }
    return TRUE;
}
