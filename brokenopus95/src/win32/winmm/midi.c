/*
 * MIDI output: one device, the kernel's General MIDI FM synthesiser
 * ("Infinity FM Synth"). Short messages go straight to the kernel; long
 * messages understand the GM/GS/XG reset and GM master volume system
 * exclusives and any embedded channel messages. MIDI streams (midiStream*)
 * are played by a per-stream thread that times MIDIEVENT buffers against
 * the stream's tempo and time division. There are no MIDI inputs.
 */
#include "winmm.h"

#define MD_MAGIC 0x4944494Du    /* "MIDI" */

typedef struct MIDIDEV {
    DWORD magic;
    struct MIDIDEV *next;
    BOOL stream;
    DWORD flags;
    DWORD_PTR cb, inst;
    /* streams only */
    CRITICAL_SECTION cs;
    MIDIHDR *head, *tail;
    DWORD timediv, tempo;       /* ticks per quarter (or SMPTE), microseconds per quarter */
    BOOL paused;
    int quit;
    HANDLE thread, wake;
    DWORD tid;
    u64 pos_us;                 /* stream time of the last event played */
    DWORD pos_ticks;
    u64 base_pos_us;            /* stream time at real time base_ms */
    DWORD base_ms;
    u64 paused_us;              /* stream time when paused */
} MIDIDEV;

static MIDIDEV *md_list;
static DWORD midi_volume = 0xFFFFFFFF;

static MIDIDEV *md_get(HANDLE h)
{
    if (!h)
        return NULL;
    mm_lock();
    MIDIDEV *m = md_list;
    while (m && (HANDLE)m != h)
        m = m->next;
    mm_unlock();
    return m && m->magic == MD_MAGIC ? m : NULL;
}

static inline void short_msg(DWORD msg) { SYSCALL(SYS_MIDI_SHORT, msg); }

UINT mm_midi_volume(void) { return midi_volume; }

void mm_all_notes_off(void)
{
    for (int ch = 0; ch < 16; ch++) {
        short_msg(0xB0 | ch | (64 << 8));           /* sustain off */
        short_msg(0xB0 | ch | (123 << 8));          /* all notes off */
    }
}

static void set_master(DWORD vol)
{
    u32 level = ((vol & 0xFFFF) + (vol >> 16)) / 2;     /* 0..65535 */
    u32 v14 = level >> 2;
    short_msg(0xF4 | ((v14 & 0x7F) << 8) | ((v14 >> 7) << 16));
}

static void sysex(const BYTE *p, DWORD n)
{
    static const BYTE gm_on[] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
    static const BYTE gs_reset[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    static const BYTE xg_on[] = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E, 0x00, 0xF7 };
    if ((n == sizeof gm_on && !memcmp(p, gm_on, n)) || (n >= 10 && !memcmp(p, gs_reset, 7) && p[7] == 0x7F) ||
        (n == sizeof xg_on && !memcmp(p, xg_on, n))) {
        short_msg(0xFF);
        set_master(midi_volume);
        return;
    }
    if (n == 8 && p[1] == 0x7F && p[3] == 0x04 && p[4] == 0x01) {      /* GM master volume */
        u32 v = p[5] | (p[6] << 7);
        midi_volume = (v << 2) | (v << 18);
        short_msg(0xF4 | (p[5] << 8) | (p[6] << 16));
    }
}

/* a buffer of MIDI bytes: system exclusives and channel messages (running status allowed) */
static void send_long(const BYTE *p, DWORD n)
{
    BYTE run = 0;
    DWORD i = 0;
    while (i < n) {
        BYTE b = p[i];
        if (b == 0xF0) {
            DWORD j = i + 1;
            while (j < n && p[j] != 0xF7)
                j++;
            sysex(p + i, (j < n ? j + 1 : n) - i);
            i = j + 1;
            run = 0;
            continue;
        }
        if (b >= 0xF8) {            /* real time bytes */
            if (b == 0xFF)
                short_msg(0xFF);
            i++;
            continue;
        }
        if (b >= 0xF0) {            /* system common: skip it and its data */
            i++;
            run = 0;
            while (i < n && p[i] < 0x80)
                i++;
            continue;
        }
        if (b & 0x80) {
            run = b;
            i++;
        } else if (!run) {
            i++;
            continue;
        }
        int need = ((run & 0xE0) == 0xC0) ? 1 : 2;
        if (i + need > n)
            break;
        DWORD m = run | (p[i] << 8);
        if (need == 2)
            m |= p[i + 1] << 16;
        short_msg(m);
        i += need;
    }
}

/* ------------------------------------------------------------------ caps */
UINT WINAPI midiOutGetNumDevs(void) { return 1; }

MMRESULT WINAPI midiOutGetDevCapsA(UINT_PTR id, LPMIDIOUTCAPSA caps, UINT size)
{
    if (id != 0 && id != (UINT_PTR)MIDI_MAPPER && !md_get((HANDLE)id))
        return MMSYSERR_BADDEVICEID;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    MIDIOUTCAPSA c;
    memset(&c, 0, sizeof c);
    c.wMid = MM_MICROSOFT;
    c.wPid = MM_MIDI_MAPPER;
    c.vDriverVersion = 0x0400;
    mm_strlcpy(c.szPname, "Infinity FM Synth", sizeof c.szPname);
    c.wTechnology = MOD_FMSYNTH;
    c.wVoices = 18;
    c.wNotes = 18;
    c.wChannelMask = 0xFFFF;
    c.dwSupport = MIDICAPS_VOLUME | MIDICAPS_LRVOLUME | MIDICAPS_STREAM;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutGetDevCapsW(UINT_PTR id, LPMIDIOUTCAPSW caps, UINT size)
{
    MIDIOUTCAPSA a;
    MMRESULT r = midiOutGetDevCapsA(id, &a, sizeof a);
    if (r)
        return r;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    MIDIOUTCAPSW c;
    memset(&c, 0, sizeof c);
    c.wMid = a.wMid;
    c.wPid = a.wPid;
    c.vDriverVersion = a.vDriverVersion;
    mm_a2w(a.szPname, c.szPname, MAXPNAMELEN);
    c.wTechnology = a.wTechnology;
    c.wVoices = a.wVoices;
    c.wNotes = a.wNotes;
    c.wChannelMask = a.wChannelMask;
    c.dwSupport = a.dwSupport;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

static MMRESULT check_callback(DWORD flags)
{
    DWORD ct = flags & CALLBACK_TYPEMASK;
    if (ct != CALLBACK_NULL && ct != CALLBACK_WINDOW && ct != CALLBACK_THREAD && ct != CALLBACK_FUNCTION &&
        ct != CALLBACK_EVENT)
        return MMSYSERR_INVALFLAG;
    return MMSYSERR_NOERROR;
}

static void md_link(MIDIDEV *m)
{
    mm_lock();
    m->next = md_list;
    md_list = m;
    mm_unlock();
}

static void md_unlink(MIDIDEV *m)
{
    mm_lock();
    for (MIDIDEV **pp = &md_list; *pp; pp = &(*pp)->next)
        if (*pp == m) {
            *pp = m->next;
            break;
        }
    mm_unlock();
}

/* ------------------------------------------------------------------ midiOut */
MMRESULT WINAPI midiOutOpen(LPHMIDIOUT ph, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    if (!ph)
        return MMSYSERR_INVALPARAM;
    if (id != 0 && id != MIDI_MAPPER)
        return MMSYSERR_BADDEVICEID;
    if (check_callback(flags))
        return MMSYSERR_INVALFLAG;
    MIDIDEV *m = mm_alloc(sizeof *m);
    if (!m)
        return MMSYSERR_NOMEM;
    m->magic = MD_MAGIC;
    m->flags = flags;
    m->cb = cb;
    m->inst = inst;
    md_link(m);
    *ph = (HMIDIOUT)m;
    mm_notify(flags, cb, (HANDLE)m, MOM_OPEN, inst, 0, 0);
    return MMSYSERR_NOERROR;
}

static void stream_stop(MIDIDEV *m);
static void stream_close(MIDIDEV *m);

MMRESULT WINAPI midiOutClose(HMIDIOUT h)
{
    MIDIDEV *m = md_get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (m->stream) {
        stream_close(m);
        return MMSYSERR_NOERROR;
    }
    md_unlink(m);
    mm_notify(m->flags, m->cb, (HANDLE)m, MOM_CLOSE, m->inst, 0, 0);
    m->magic = 0;
    mm_free(m);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutShortMsg(HMIDIOUT h, DWORD msg)
{
    if (!md_get(h))
        return MMSYSERR_INVALHANDLE;
    if ((msg & 0xFF) == 0xF0)
        return MMSYSERR_INVALPARAM;
    short_msg(msg);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutPrepareHeader(HMIDIOUT h, LPMIDIHDR hdr, UINT size)
{
    if (!md_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < offsetof(MIDIHDR, dwOffset) || !hdr->lpData)
        return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & MHDR_INQUEUE)
        return MIDIERR_STILLPLAYING;
    hdr->dwFlags |= MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutUnprepareHeader(HMIDIOUT h, LPMIDIHDR hdr, UINT size)
{
    if (!md_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < offsetof(MIDIHDR, dwOffset))
        return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & MHDR_INQUEUE)
        return MIDIERR_STILLPLAYING;
    hdr->dwFlags &= ~MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutLongMsg(HMIDIOUT h, LPMIDIHDR hdr, UINT size)
{
    MIDIDEV *m = md_get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < offsetof(MIDIHDR, dwOffset))
        return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & MHDR_PREPARED))
        return MIDIERR_UNPREPARED;
    if (hdr->dwFlags & MHDR_INQUEUE)
        return MIDIERR_STILLPLAYING;
    hdr->dwFlags &= ~MHDR_DONE;
    send_long((const BYTE *)hdr->lpData, hdr->dwBufferLength);
    hdr->dwFlags |= MHDR_DONE;
    mm_notify(m->flags, m->cb, (HANDLE)m, MOM_DONE, m->inst, (DWORD_PTR)hdr, 0);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutReset(HMIDIOUT h)
{
    MIDIDEV *m = md_get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    if (m->stream)
        stream_stop(m);
    mm_all_notes_off();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutGetVolume(HMIDIOUT h, LPDWORD vol)
{
    if (!vol)
        return MMSYSERR_INVALPARAM;
    *vol = midi_volume;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutSetVolume(HMIDIOUT h, DWORD vol)
{
    midi_volume = vol;
    set_master(vol);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutCachePatches(HMIDIOUT h, UINT bank, LPWORD pw, UINT fl)
{
    return md_get(h) ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE;
}

MMRESULT WINAPI midiOutCacheDrumPatches(HMIDIOUT h, UINT patch, LPWORD pw, UINT fl)
{
    return md_get(h) ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE;
}

MMRESULT WINAPI midiOutGetID(HMIDIOUT h, LPUINT id)
{
    if (!md_get(h))
        return MMSYSERR_INVALHANDLE;
    if (!id)
        return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutMessage(HMIDIOUT h, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    return md_get(h) || (UINT_PTR)h < 16 ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE;
}

MMRESULT WINAPI midiConnect(HMIDI in, HMIDIOUT out, LPVOID r) { return MMSYSERR_NOTSUPPORTED; }
MMRESULT WINAPI midiDisconnect(HMIDI in, HMIDIOUT out, LPVOID r) { return MMSYSERR_NOTSUPPORTED; }

/* ------------------------------------------------------------------ streams */
static u64 ticks_to_us(MIDIDEV *m, DWORD ticks)
{
    DWORD div = m->timediv & 0xFFFF;
    if (div & 0x8000) {             /* SMPTE: -frames per second, ticks per frame */
        int fps = -(signed char)(div >> 8);
        int tpf = div & 0xFF;
        u64 rate = fps == 29 ? 2997 * (u64)tpf : 100 * (u64)fps * tpf;   /* ticks per 100 s */
        return rate ? (u64)ticks * 100000000ull / rate : 0;
    }
    return div ? (u64)ticks * m->tempo / div : 0;
}

static u64 stream_now(MIDIDEV *m)
{
    if (m->paused)
        return m->paused_us;
    return m->base_pos_us + (u64)(DWORD)(timeGetTime() - m->base_ms) * 1000;
}

static void complete(MIDIDEV *m, MIDIHDR *h)
{
    h->dwFlags = (h->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
    mm_notify(m->flags, m->cb, (HANDLE)m, MOM_DONE, m->inst, (DWORD_PTR)h, 0);
}

static DWORD WINAPI stream_thread(LPVOID arg)
{
    MIDIDEV *m = arg;
    for (;;) {
        EnterCriticalSection(&m->cs);
        if (m->quit) {
            LeaveCriticalSection(&m->cs);
            return 0;
        }
        MIDIHDR *h = m->head;
        if (m->paused || !h) {
            LeaveCriticalSection(&m->cs);
            WaitForSingleObject(m->wake, INFINITE);
            continue;
        }
        DWORD len = h->dwBytesRecorded ? h->dwBytesRecorded : h->dwBufferLength;
        if (h->dwOffset + 12 > len) {
            m->head = h->lpNext;
            if (!m->head)
                m->tail = NULL;
            h->lpNext = NULL;
            LeaveCriticalSection(&m->cs);
            complete(m, h);
            continue;
        }
        const MIDIEVENT *e = (const MIDIEVENT *)(h->lpData + h->dwOffset);
        u64 due = m->pos_us + ticks_to_us(m, e->dwDeltaTime);
        u64 now = stream_now(m);
        if (due > now) {
            DWORD ms = (DWORD)((due - now + 999) / 1000);
            LeaveCriticalSection(&m->cs);
            WaitForSingleObject(m->wake, ms);
            continue;
        }
        m->pos_us = due;
        m->pos_ticks += e->dwDeltaTime;
        DWORD ev = e->dwEvent;
        DWORD size = 12;
        if (ev & MEVT_F_LONG)
            size += ((ev & 0xFFFFFF) + 3) & ~3u;
        h->dwOffset += size;
        BYTE type = (BYTE)((ev >> 24) & ~(MEVT_F_CALLBACK >> 24));   /* MEVT_LONGMSG keeps its 0x80 */
        if (type == MEVT_TEMPO && (ev & 0xFFFFFF))
            m->tempo = ev & 0xFFFFFF;
        LeaveCriticalSection(&m->cs);
        if (type == MEVT_SHORTMSG)
            short_msg(ev & 0xFFFFFF);
        else if (type == MEVT_LONGMSG && (ev & MEVT_F_LONG) && h->dwOffset <= len)
            send_long((const BYTE *)e->dwParms, MIN(ev & 0xFFFFFF, len - (h->dwOffset - size) - 12));
        if (ev & MEVT_F_CALLBACK)
            mm_notify(m->flags, m->cb, (HANDLE)m, MOM_POSITIONCB, m->inst, (DWORD_PTR)h, 0);
    }
}

MMRESULT WINAPI midiStreamOpen(LPHMIDISTRM ph, LPUINT pid, DWORD cmidi, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    if (!ph || !pid || cmidi != 1)
        return MMSYSERR_INVALPARAM;
    if (*pid != 0 && *pid != MIDI_MAPPER)
        return MMSYSERR_BADDEVICEID;
    if (check_callback(flags))
        return MMSYSERR_INVALFLAG;
    MIDIDEV *m = mm_alloc(sizeof *m);
    if (!m)
        return MMSYSERR_NOMEM;
    m->magic = MD_MAGIC;
    m->stream = TRUE;
    m->flags = flags;
    m->cb = cb;
    m->inst = inst;
    m->timediv = 96;
    m->tempo = 500000;
    m->paused = TRUE;               /* a new stream waits for midiStreamRestart */
    InitializeCriticalSection(&m->cs);
    m->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    m->thread = CreateThread(NULL, 0, stream_thread, m, 0, &m->tid);
    if (!m->thread) {
        CloseHandle(m->wake);
        DeleteCriticalSection(&m->cs);
        mm_free(m);
        return MMSYSERR_NOMEM;
    }
    SetThreadPriority(m->thread, THREAD_PRIORITY_TIME_CRITICAL);
    md_link(m);
    *ph = (HMIDISTRM)m;
    mm_notify(flags, cb, (HANDLE)m, MOM_OPEN, inst, 0, 0);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiStreamOut(HMIDISTRM hs, LPMIDIHDR hdr, UINT size)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    if (!hdr || size < offsetof(MIDIHDR, dwOffset) + sizeof(DWORD))
        return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & MHDR_PREPARED))
        return MIDIERR_UNPREPARED;
    if (hdr->dwFlags & MHDR_INQUEUE)
        return MIDIERR_STILLPLAYING;
    EnterCriticalSection(&m->cs);
    hdr->dwFlags = (hdr->dwFlags & ~MHDR_DONE) | MHDR_INQUEUE | MHDR_ISSTRM;
    hdr->dwOffset = 0;
    hdr->lpNext = NULL;
    if (!m->head && !m->paused) {
        /* the stream ran dry: continue from now rather than catch up in a burst */
        u64 now = stream_now(m);
        if (m->pos_us < now)
            m->pos_us = now;
    }
    if (m->tail)
        m->tail->lpNext = hdr;
    else
        m->head = hdr;
    m->tail = hdr;
    LeaveCriticalSection(&m->cs);
    SetEvent(m->wake);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiStreamRestart(HMIDISTRM hs)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&m->cs);
    if (m->paused) {
        m->base_ms = timeGetTime();
        m->base_pos_us = m->paused_us;
        m->paused = FALSE;
    }
    LeaveCriticalSection(&m->cs);
    SetEvent(m->wake);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiStreamPause(HMIDISTRM hs)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    EnterCriticalSection(&m->cs);
    if (!m->paused) {
        m->paused_us = stream_now(m);
        m->paused = TRUE;
    }
    LeaveCriticalSection(&m->cs);
    mm_all_notes_off();
    SetEvent(m->wake);
    return MMSYSERR_NOERROR;
}

static void stream_stop(MIDIDEV *m)
{
    EnterCriticalSection(&m->cs);
    MIDIHDR *list = m->head;
    m->head = m->tail = NULL;
    m->paused = TRUE;
    m->paused_us = 0;
    m->pos_us = 0;
    m->pos_ticks = 0;
    LeaveCriticalSection(&m->cs);
    SetEvent(m->wake);
    mm_all_notes_off();
    while (list) {
        MIDIHDR *nx = list->lpNext;
        list->lpNext = NULL;
        complete(m, list);
        list = nx;
    }
}

MMRESULT WINAPI midiStreamStop(HMIDISTRM hs)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    stream_stop(m);
    return MMSYSERR_NOERROR;
}

static void stream_close(MIDIDEV *m)
{
    stream_stop(m);
    EnterCriticalSection(&m->cs);
    m->quit = 1;
    LeaveCriticalSection(&m->cs);
    SetEvent(m->wake);
    md_unlink(m);
    if (GetCurrentThreadId() != m->tid)
        WaitForSingleObject(m->thread, 5000);
    CloseHandle(m->thread);
    CloseHandle(m->wake);
    mm_notify(m->flags, m->cb, (HANDLE)m, MOM_CLOSE, m->inst, 0, 0);
    if (GetCurrentThreadId() != m->tid) {
        DeleteCriticalSection(&m->cs);
        m->magic = 0;
        mm_free(m);
    }
}

MMRESULT WINAPI midiStreamClose(HMIDISTRM hs)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    stream_close(m);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiStreamProperty(HMIDISTRM hs, LPBYTE data, DWORD prop)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    if (!data || !(prop & (MIDIPROP_GET | MIDIPROP_SET)))
        return MMSYSERR_INVALPARAM;
    BOOL set = (prop & MIDIPROP_SET) != 0;
    MMRESULT r = MMSYSERR_NOERROR;
    EnterCriticalSection(&m->cs);
    if (prop & MIDIPROP_TIMEDIV) {
        MIDIPROPTIMEDIV *p = (MIDIPROPTIMEDIV *)data;
        if (p->cbStruct < sizeof *p)
            r = MMSYSERR_INVALPARAM;
        else if (set)
            m->timediv = p->dwTimeDiv;
        else
            p->dwTimeDiv = m->timediv;
    } else if (prop & MIDIPROP_TEMPO) {
        MIDIPROPTEMPO *p = (MIDIPROPTEMPO *)data;
        if (p->cbStruct < sizeof *p)
            r = MMSYSERR_INVALPARAM;
        else if (set)
            m->tempo = p->dwTempo ? p->dwTempo : m->tempo;
        else
            p->dwTempo = m->tempo;
    } else {
        r = MMSYSERR_INVALPARAM;
    }
    LeaveCriticalSection(&m->cs);
    return r;
}

MMRESULT WINAPI midiStreamPosition(HMIDISTRM hs, LPMMTIME t, UINT size)
{
    MIDIDEV *m = md_get(hs);
    if (!m || !m->stream)
        return MMSYSERR_INVALHANDLE;
    if (!t || size < sizeof(MMTIME))
        return MMSYSERR_INVALPARAM;
    EnterCriticalSection(&m->cs);
    u64 now = stream_now(m);
    if (t->wType == TIME_TICKS) {
        DWORD extra = 0;
        u64 per = ticks_to_us(m, 1000);         /* microseconds per 1000 ticks */
        if (now > m->pos_us && per)
            extra = (DWORD)((now - m->pos_us) * 1000 / per);
        t->u.ticks = m->pos_ticks + extra;
    } else {
        t->wType = TIME_MS;
        t->u.ms = (DWORD)(now / 1000);
    }
    LeaveCriticalSection(&m->cs);
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ MIDI input: none */
UINT WINAPI midiInGetNumDevs(void) { return 0; }
MMRESULT WINAPI midiInGetDevCapsA(UINT_PTR id, LPMIDIINCAPSA c, UINT n) { return MMSYSERR_BADDEVICEID; }
MMRESULT WINAPI midiInGetDevCapsW(UINT_PTR id, LPMIDIINCAPSW c, UINT n) { return MMSYSERR_BADDEVICEID; }
MMRESULT WINAPI midiInOpen(LPHMIDIIN ph, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD fl)
{
    if (ph)
        *ph = NULL;
    return MMSYSERR_BADDEVICEID;
}
MMRESULT WINAPI midiInClose(HMIDIIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInPrepareHeader(HMIDIIN h, LPMIDIHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInUnprepareHeader(HMIDIIN h, LPMIDIHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInAddBuffer(HMIDIIN h, LPMIDIHDR p, UINT n) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInStart(HMIDIIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInStop(HMIDIIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInReset(HMIDIIN h) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInGetID(HMIDIIN h, LPUINT id) { return MMSYSERR_INVALHANDLE; }
MMRESULT WINAPI midiInMessage(HMIDIIN h, UINT m, DWORD_PTR a, DWORD_PTR b) { return MMSYSERR_INVALHANDLE; }
