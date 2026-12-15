/*
 * Waveform audio. Each open wave-out device owns one kernel PCM stream and a
 * worker thread. Queued headers are handed to the kernel in order without
 * ever blocking (the kernel ring holds about a quarter of a second); a
 * header is returned (WHDR_DONE + WOM_DONE) once the kernel reports that
 * its last byte has been heard. Loops (WHDR_BEGINLOOP .. WHDR_ENDLOOP) are
 * replayed by re-queuing the same buffers. There is no wave input device.
 */
#include "winmm.h"

#define WO_MAGIC 0x54554F57u    /* "WOUT" */
#define MAX_DONE 32

typedef struct WAVEOUT {
    DWORD magic;
    struct WAVEOUT *next;
    u32 ks;                     /* kernel stream handle */
    WAVEFORMATEX fmt;
    DWORD flags;
    DWORD_PTR cb, inst;
    CRITICAL_SECTION cs;
    WAVEHDR *head, *tail;       /* queued headers, in order */
    WAVEHDR *feed;              /* next header to hand to the kernel */
    DWORD feed_off;
    WAVEHDR *loop;              /* first header of the loop being played */
    DWORD loops_left;
    BOOL breakloop;
    u64 written;                /* bytes handed to the kernel */
    u64 base;                   /* kernel played count at position zero */
    BOOL paused;
    int quit;                   /* 1 = stop the worker, 2 = the worker frees the device */
    HANDLE thread, wake;
    DWORD tid;
    DWORD volume;
} WAVEOUT;

static WAVEOUT *wo_list;
static DWORD device_volume = 0xFFFFFFFF;

static WAVEOUT *wo_get(HWAVEOUT h)
{
    if (!h)
        return NULL;
    mm_lock();
    WAVEOUT *w = wo_list;
    while (w && (HWAVEOUT)w != h)
        w = w->next;
    mm_unlock();
    return w && w->magic == WO_MAGIC ? w : NULL;
}

static u64 ks_played(WAVEOUT *w)
{
    u32 st[4] = { 0 };
    SYSCALL(SYS_WAVE_STATUS, w->ks, (u32)st, 4);
    return st[0] | ((u64)st[2] << 32);
}

static void apply_volume(WAVEOUT *w)
{
    SYSCALL(SYS_WAVE_VOLUME, w->ks, w->volume & 0xFFFF, w->volume >> 16);
}

/* hand queued data to the kernel as far as its ring allows (never blocks) */
static void feed(WAVEOUT *w)
{
    while (w->feed) {
        WAVEHDR *h = w->feed;
        if (w->feed_off == 0 && (h->dwFlags & WHDR_BEGINLOOP) && !w->loop) {
            w->loop = h;
            w->loops_left = h->dwLoops ? h->dwLoops : 1;
            w->breakloop = FALSE;
        }
        DWORD left = h->dwBufferLength - w->feed_off;
        if (left) {
            u32 r = SYSCALL(SYS_WAVE_WRITE, w->ks, (u32)(h->lpData + w->feed_off), left, 0xFFFFFFFE);
            if (SYSERR(r))
                r = left;           /* unreadable buffer: skip it rather than stall */
            w->feed_off += r;
            w->written += r;
            if (r < left)
                return;             /* the kernel ring is full */
        }
        h->reserved = (DWORD_PTR)(u32)w->written;
        if (w->loop && (h->dwFlags & WHDR_ENDLOOP)) {
            if (w->loops_left > 1 && !w->breakloop) {
                if (w->loops_left != 0xFFFFFFFF)
                    w->loops_left--;
                w->feed = w->loop;
                w->feed_off = 0;
                continue;
            }
            for (WAVEHDR *x = w->loop; x; x = x->lpNext) {
                x->dwFlags |= WHDR_FINAL;
                if (x == h)
                    break;
            }
            w->loop = NULL;
            w->breakloop = FALSE;
        } else if (!w->loop) {
            h->dwFlags |= WHDR_FINAL;
        }
        w->feed = h->lpNext;
        w->feed_off = 0;
    }
}

static int collect_done(WAVEOUT *w, WAVEHDR **out, u64 played)
{
    int n = 0;
    while (n < MAX_DONE && w->head && (w->head->dwFlags & WHDR_FINAL) &&
           (s32)((u32)played - (u32)w->head->reserved) >= 0) {
        WAVEHDR *h = w->head;
        w->head = h->lpNext;
        if (!w->head)
            w->tail = NULL;
        h->lpNext = NULL;
        h->dwFlags = (h->dwFlags & ~(WHDR_INQUEUE | WHDR_FINAL)) | WHDR_DONE;
        out[n++] = h;
    }
    return n;
}

static void destroy(WAVEOUT *w)
{
    SYSCALL(SYS_WAVE_CLOSE, w->ks);
    mm_notify(w->flags, w->cb, (HANDLE)w, WOM_CLOSE, w->inst, 0, 0);
    DeleteCriticalSection(&w->cs);
    CloseHandle(w->wake);
    w->magic = 0;
    mm_free(w);
}

static DWORD WINAPI wo_thread(LPVOID arg)
{
    WAVEOUT *w = arg;
    for (;;) {
        WAVEHDR *done[MAX_DONE];
        EnterCriticalSection(&w->cs);
        if (w->quit) {
            int q = w->quit;
            LeaveCriticalSection(&w->cs);
            if (q == 2) {
                CloseHandle(w->thread);
                destroy(w);
            }
            return 0;
        }
        if (!w->paused)
            feed(w);
        int n = collect_done(w, done, ks_played(w));
        BOOL busy = w->head != NULL;
        LeaveCriticalSection(&w->cs);
        for (int i = 0; i < n; i++)
            mm_notify(w->flags, w->cb, (HANDLE)w, WOM_DONE, w->inst, (DWORD_PTR)done[i], 0);
        if (n == MAX_DONE || (n && w->quit))
            continue;
        WaitForSingleObject(w->wake, busy ? 10 : INFINITE);
    }
}

static BOOL is_device_id(HWAVEOUT h) { return (UINT_PTR)h < 16 || (UINT_PTR)h == (UINT_PTR)WAVE_MAPPER; }

/* ------------------------------------------------------------------ caps */
UINT WINAPI waveOutGetNumDevs(void) { return 1; }

MMRESULT WINAPI waveOutGetDevCapsA(UINT_PTR id, LPWAVEOUTCAPSA caps, UINT size)
{
    if (id != 0 && id != (UINT_PTR)WAVE_MAPPER && !wo_get((HWAVEOUT)id))
        return MMSYSERR_BADDEVICEID;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    u32 info[4] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info);
    WAVEOUTCAPSA c;
    memset(&c, 0, sizeof c);
    c.wMid = MM_MICROSOFT;
    c.wPid = MM_WAVE_MAPPER;
    c.vDriverVersion = 0x0400;
    mm_strlcpy(c.szPname, (info[0] & SNDINFO_HARDWARE) ? "Infinity Wave Output (SB16)" : "Infinity Wave Output",
               sizeof c.szPname);
    c.dwFormats = WAVE_FORMAT_1M08 | WAVE_FORMAT_1S08 | WAVE_FORMAT_1M16 | WAVE_FORMAT_1S16 | WAVE_FORMAT_2M08 |
                  WAVE_FORMAT_2S08 | WAVE_FORMAT_2M16 | WAVE_FORMAT_2S16 | WAVE_FORMAT_4M08 | WAVE_FORMAT_4S08 |
                  WAVE_FORMAT_4M16 | WAVE_FORMAT_4S16;
    c.wChannels = 2;
    c.dwSupport = WAVECAPS_VOLUME | WAVECAPS_LRVOLUME | WAVECAPS_SAMPLEACCURATE;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutGetDevCapsW(UINT_PTR id, LPWAVEOUTCAPSW caps, UINT size)
{
    WAVEOUTCAPSA a;
    MMRESULT r = waveOutGetDevCapsA(id, &a, sizeof a);
    if (r)
        return r;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    WAVEOUTCAPSW c;
    memset(&c, 0, sizeof c);
    c.wMid = a.wMid;
    c.wPid = a.wPid;
    c.vDriverVersion = a.vDriverVersion;
    mm_a2w(a.szPname, c.szPname, MAXPNAMELEN);
    c.dwFormats = a.dwFormats;
    c.wChannels = a.wChannels;
    c.dwSupport = a.dwSupport;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ open / close */
MMRESULT WINAPI waveOutOpen(LPHWAVEOUT phwo, UINT id, LPCWAVEFORMATEX fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    if (id != 0 && id != WAVE_MAPPER)
        return MMSYSERR_BADDEVICEID;
    if (!fmt)
        return MMSYSERR_INVALPARAM;
    DWORD ct = flags & CALLBACK_TYPEMASK;
    if (ct != CALLBACK_NULL && ct != CALLBACK_WINDOW && ct != CALLBACK_THREAD && ct != CALLBACK_FUNCTION &&
        ct != CALLBACK_EVENT)
        return MMSYSERR_INVALFLAG;
    WAVEFORMATEX f = *fmt;
    if (f.wFormatTag == WAVE_FORMAT_PCM)
        f.nBlockAlign = f.nChannels * f.wBitsPerSample / 8;
    if (!mm_format_supported(&f))
        return WAVERR_BADFORMAT;
    if (flags & WAVE_FORMAT_QUERY)
        return MMSYSERR_NOERROR;
    if (!phwo)
        return MMSYSERR_INVALPARAM;
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    f.cbSize = 0;
    u32 ks = SYSCALL(SYS_WAVE_OPEN, f.nSamplesPerSec, f.nChannels, f.wBitsPerSample);
    if (SYSERR(ks))
        return MMSYSERR_ALLOCATED;
    WAVEOUT *w = mm_alloc(sizeof *w);
    if (!w) {
        SYSCALL(SYS_WAVE_CLOSE, ks);
        return MMSYSERR_NOMEM;
    }
    w->magic = WO_MAGIC;
    w->ks = ks;
    w->fmt = f;
    w->flags = flags;
    w->cb = cb;
    w->inst = inst;
    w->volume = device_volume;
    InitializeCriticalSection(&w->cs);
    w->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    apply_volume(w);
    w->thread = CreateThread(NULL, 0, wo_thread, w, 0, &w->tid);
    if (!w->thread) {
        SYSCALL(SYS_WAVE_CLOSE, ks);
        CloseHandle(w->wake);
        DeleteCriticalSection(&w->cs);
        mm_free(w);
        return MMSYSERR_NOMEM;
    }
    SetThreadPriority(w->thread, THREAD_PRIORITY_HIGHEST);
    mm_lock();
    w->next = wo_list;
    wo_list = w;
    mm_unlock();
    *phwo = (HWAVEOUT)w;
    mm_notify(flags, cb, (HANDLE)w, WOM_OPEN, inst, 0, 0);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutClose(HWAVEOUT h)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&w->cs);
    if (w->head) {
        LeaveCriticalSection(&w->cs);
        return WAVERR_STILLPLAYING;
    }
    BOOL self = GetCurrentThreadId() == w->tid;
    w->quit = self ? 2 : 1;
    LeaveCriticalSection(&w->cs);
    mm_lock();
    for (WAVEOUT **pp = &wo_list; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    mm_unlock();
    SetEvent(w->wake);
    if (self)
        return MMSYSERR_NOERROR;    /* closed from its own callback: the worker finishes the job */
    WaitForSingleObject(w->thread, 5000);
    CloseHandle(w->thread);
    destroy(w);
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ buffers */
MMRESULT WINAPI waveOutPrepareHeader(HWAVEOUT h, LPWAVEHDR hdr, UINT size)
{
    if (!wo_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof(WAVEHDR) || !hdr->lpData)
        return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE)
        return WAVERR_STILLPLAYING;
    hdr->dwFlags |= WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutUnprepareHeader(HWAVEOUT h, LPWAVEHDR hdr, UINT size)
{
    if (!wo_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof(WAVEHDR))
        return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE)
        return WAVERR_STILLPLAYING;
    hdr->dwFlags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutWrite(HWAVEOUT h, LPWAVEHDR hdr, UINT size)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof(WAVEHDR))
        return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & WHDR_PREPARED))
        return WAVERR_UNPREPARED;
    if (hdr->dwFlags & WHDR_INQUEUE)
        return WAVERR_STILLPLAYING;
    EnterCriticalSection(&w->cs);
    hdr->dwFlags = (hdr->dwFlags & ~(WHDR_DONE | WHDR_FINAL)) | WHDR_INQUEUE;
    hdr->lpNext = NULL;
    hdr->reserved = 0;
    if (w->tail)
        w->tail->lpNext = hdr;
    else
        w->head = hdr;
    w->tail = hdr;
    if (!w->feed) {
        w->feed = hdr;
        w->feed_off = 0;
    }
    if (!w->paused)
        feed(w);
    LeaveCriticalSection(&w->cs);
    SetEvent(w->wake);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutReset(HWAVEOUT h)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&w->cs);
    SYSCALL(SYS_WAVE_RESET, w->ks, 0);
    int n = 0;
    for (WAVEHDR *x = w->head; x; x = x->lpNext)
        n++;
    WAVEHDR **list = n ? mm_alloc(n * sizeof *list) : NULL;
    int k = 0;
    for (WAVEHDR *x = w->head; x;) {
        WAVEHDR *nx = x->lpNext;
        x->lpNext = NULL;
        x->dwFlags = (x->dwFlags & ~(WHDR_INQUEUE | WHDR_FINAL)) | WHDR_DONE;
        if (list)
            list[k++] = x;
        x = nx;
    }
    w->head = w->tail = w->feed = NULL;
    w->feed_off = 0;
    w->loop = NULL;
    w->breakloop = FALSE;
    w->base = ks_played(w);
    w->written = w->base;
    LeaveCriticalSection(&w->cs);
    for (int i = 0; i < k; i++)
        mm_notify(w->flags, w->cb, (HANDLE)w, WOM_DONE, w->inst, (DWORD_PTR)list[i], 0);
    mm_free(list);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutPause(HWAVEOUT h)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&w->cs);
    w->paused = TRUE;
    SYSCALL(SYS_WAVE_RESET, w->ks, 1);
    LeaveCriticalSection(&w->cs);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutRestart(HWAVEOUT h)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&w->cs);
    w->paused = FALSE;
    SYSCALL(SYS_WAVE_RESET, w->ks, 2);
    feed(w);
    LeaveCriticalSection(&w->cs);
    SetEvent(w->wake);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutBreakLoop(HWAVEOUT h)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&w->cs);
    if (w->loop)
        w->breakloop = TRUE;
    LeaveCriticalSection(&w->cs);
    SetEvent(w->wake);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutGetPosition(HWAVEOUT h, LPMMTIME t, UINT size)
{
    WAVEOUT *w = wo_get(h);
    if (!w)
        return MMSYSERR_INVALHANDLE;
    if (!t || size < sizeof(MMTIME))
        return MMSYSERR_INVALPARAM;
    EnterCriticalSection(&w->cs);
    u64 p = ks_played(w);
    p = p > w->base ? p - w->base : 0;
    LeaveCriticalSection(&w->cs);
    switch (t->wType) {
    case TIME_SAMPLES:
        t->u.sample = (DWORD)(p / w->fmt.nBlockAlign);
        break;
    case TIME_MS:
        t->u.ms = (DWORD)(p * 1000 / w->fmt.nAvgBytesPerSec);
        break;
    default:
        t->wType = TIME_BYTES;
        t->u.cb = (DWORD)p;
        break;
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutGetVolume(HWAVEOUT h, LPDWORD vol)
{
    if (!vol)
        return MMSYSERR_INVALPARAM;
    WAVEOUT *w = wo_get(h);
    if (w)
        *vol = w->volume;
    else if (is_device_id(h))
        *vol = device_volume;
    else
        return MMSYSERR_INVALHANDLE;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutSetVolume(HWAVEOUT h, DWORD vol)
{
    WAVEOUT *w = wo_get(h);
    if (w) {
        w->volume = vol;
        apply_volume(w);
        return MMSYSERR_NOERROR;
    }
    if (!is_device_id(h))
        return MMSYSERR_INVALHANDLE;
    /* the device volume: every stream of this process follows it */
    device_volume = vol;
    mm_lock();
    for (w = wo_list; w; w = w->next) {
        w->volume = vol;
        apply_volume(w);
    }
    mm_unlock();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutGetPitch(HWAVEOUT h, LPDWORD p) { return wo_get(h) ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveOutSetPitch(HWAVEOUT h, DWORD p) { return wo_get(h) ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveOutGetPlaybackRate(HWAVEOUT h, LPDWORD p)
{
    return wo_get(h) ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE;
}
MMRESULT WINAPI waveOutSetPlaybackRate(HWAVEOUT h, DWORD p)
{
    return wo_get(h) ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE;
}

MMRESULT WINAPI waveOutGetID(HWAVEOUT h, LPUINT id)
{
    if (!wo_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!id)
        return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI waveOutMessage(HWAVEOUT h, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    if (!wo_get(h) && !is_device_id(h))
        return MMSYSERR_INVALHANDLE;
    return MMSYSERR_NOTSUPPORTED;
}

/* ------------------------------------------------------------------ error text */
static const char *mm_error_text(MMRESULT e)
{
    switch (e) {
    case MMSYSERR_NOERROR: return "The command completed successfully.";
    case MMSYSERR_ERROR: return "An unspecified error occurred.";
    case MMSYSERR_BADDEVICEID: return "The device identifier is out of range.";
    case MMSYSERR_NOTENABLED: return "The driver is not enabled.";
    case MMSYSERR_ALLOCATED: return "The device is already in use or no more streams can be opened.";
    case MMSYSERR_INVALHANDLE: return "The device handle is not valid.";
    case MMSYSERR_NODRIVER: return "There is no driver installed for this device.";
    case MMSYSERR_NOMEM: return "There is not enough memory for the request.";
    case MMSYSERR_NOTSUPPORTED: return "The device does not support this function.";
    case MMSYSERR_BADERRNUM: return "The error number is not defined.";
    case MMSYSERR_INVALFLAG: return "A flag passed to the function is not valid.";
    case MMSYSERR_INVALPARAM: return "A parameter passed to the function is not valid.";
    case MMSYSERR_HANDLEBUSY: return "The handle is being used by another thread.";
    case WAVERR_BADFORMAT: return "The device cannot play or record in this format.";
    case WAVERR_STILLPLAYING: return "Buffers are still queued on the device.";
    case WAVERR_UNPREPARED: return "The buffer header has not been prepared.";
    case WAVERR_SYNC: return "The device is synchronous and cannot be opened without WAVE_ALLOWSYNC.";
    case MIDIERR_UNPREPARED: return "The MIDI header has not been prepared.";
    case MIDIERR_STILLPLAYING: return "MIDI buffers are still queued.";
    case MIDIERR_NOMAP: return "There is no MIDI map.";
    case MIDIERR_NOTREADY: return "The MIDI port is busy.";
    case MIDIERR_NODEVICE: return "The MIDI device is not present.";
    case MIDIERR_INVALIDSETUP: return "The MIDI setup is not valid.";
    case MIDIERR_BADOPENMODE: return "The operation is not allowed in this open mode.";
    case MIDIERR_DONT_CONTINUE: return "The MIDI callback asked to stop.";
    }
    return NULL;
}

static MMRESULT error_text_a(MMRESULT e, LPSTR s, UINT n)
{
    if (!s || !n)
        return MMSYSERR_INVALPARAM;
    const char *t = mm_error_text(e);
    mm_strlcpy(s, t ? t : "The error number is not defined.", n);
    return t ? MMSYSERR_NOERROR : MMSYSERR_BADERRNUM;
}

static MMRESULT error_text_w(MMRESULT e, LPWSTR s, UINT n)
{
    char a[160];
    MMRESULT r = error_text_a(e, a, sizeof a);
    if (!s || !n)
        return MMSYSERR_INVALPARAM;
    mm_a2w(a, s, n);
    return r;
}

MMRESULT WINAPI waveOutGetErrorTextA(MMRESULT e, LPSTR s, UINT n) { return error_text_a(e, s, n); }
MMRESULT WINAPI waveOutGetErrorTextW(MMRESULT e, LPWSTR s, UINT n) { return error_text_w(e, s, n); }
MMRESULT WINAPI waveInGetErrorTextA(MMRESULT e, LPSTR s, UINT n) { return error_text_a(e, s, n); }
MMRESULT WINAPI waveInGetErrorTextW(MMRESULT e, LPWSTR s, UINT n) { return error_text_w(e, s, n); }
MMRESULT WINAPI midiOutGetErrorTextA(MMRESULT e, LPSTR s, UINT n) { return error_text_a(e, s, n); }
MMRESULT WINAPI midiOutGetErrorTextW(MMRESULT e, LPWSTR s, UINT n) { return error_text_w(e, s, n); }
MMRESULT WINAPI midiInGetErrorTextA(MMRESULT e, LPSTR s, UINT n) { return error_text_a(e, s, n); }
MMRESULT WINAPI midiInGetErrorTextW(MMRESULT e, LPWSTR s, UINT n) { return error_text_w(e, s, n); }

/* ------------------------------------------------------------------ wave input: none */
UINT WINAPI waveInGetNumDevs(void) { return 0; }
MMRESULT WINAPI waveInGetDevCapsA(UINT_PTR id, LPWAVEINCAPSA c, UINT n) { return MMSYSERR_BADDEVICEID; }
MMRESULT WINAPI waveInGetDevCapsW(UINT_PTR id, LPWAVEINCAPSW c, UINT n) { return MMSYSERR_BADDEVICEID; }
MMRESULT WINAPI waveInOpen(LPHWAVEIN ph, UINT id, LPCWAVEFORMATEX f, DWORD_PTR cb, DWORD_PTR inst, DWORD fl)
{
    if (ph)
        *ph = NULL;
    return MMSYSERR_BADDEVICEID;
}
MMRESULT WINAPI waveInClose(HWAVEIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInPrepareHeader(HWAVEIN h, LPWAVEHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInUnprepareHeader(HWAVEIN h, LPWAVEHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInAddBuffer(HWAVEIN h, LPWAVEHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInStart(HWAVEIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInStop(HWAVEIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInReset(HWAVEIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInGetPosition(HWAVEIN h, LPMMTIME t, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInGetID(HWAVEIN h, LPUINT id) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI waveInMessage(HWAVEIN h, UINT m, DWORD_PTR a, DWORD_PTR b) { return MMSYSERR_INVALHANDLE; }
