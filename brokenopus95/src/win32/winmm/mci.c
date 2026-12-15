/*
 * Media Control Interface: the "waveaudio" device (WAV files through
 * waveOut) and the "sequencer" device (Standard MIDI Files, format 0 and 1,
 * through midiOut). There is no CD audio device. Commands arrive as
 * structures (mciSendCommand) or as strings (mciSendString, which parses
 * them into the same structures). Completion notifications are posted as
 * MM_MCINOTIFY to the window given with MCI_NOTIFY.
 *
 * Any other device type is served by an installable MCI driver (a DLL
 * exporting DriverProc), found in HKLM\System\CurrentControlSet\control\
 * MediaResources\mci\<type> "Driver", the [mci] section of SYSTEM.INI, or
 * the built-in defaults (avivideo = MCIAVI.DRV, mpegvideo = MCIMPEG.DRV).
 * File extensions map to types through [mci extensions] in WIN.INI or the
 * defaults (.wav, .mid/.rmi, .avi, .mpg/.mpeg/.mpe/.m1v). The driver gets
 * DRV_LOAD, DRV_ENABLE, DRV_OPEN (lParam1 = parameter string, wide;
 * lParam2 = MCI_OPEN_DRIVER_PARMS), then MCI_OPEN_DRIVER with the caller's
 * flags and MCI_OPEN_PARMSA; every later command is forwarded as the MCI
 * message with the caller's flags and its ANSI parameter block (the W entry
 * MCI_CLOSE as MCI_CLOSE_DRIVER followed by
 * DRV_CLOSE, DRV_DISABLE and DRV_FREE. The driver sends its own
 * notifications with mciDriverNotify.
 *
 * "cdaudio" is built in too (mcicda.c) unless the registry or SYSTEM.INI
 * names a driver for it: commands for such a device go to mcicda_command,
 * strings to mcicda_string.
 */
#include "winmm.h"
#include <mmddk.h>
#include <digitalv.h>
#include <mciavi.h>

#define MAX_DEV 16

typedef struct {
    DWORD tick, ms;
    DWORD msg;                  /* short message, or 0xFFxxxxxx = tempo (internal) */
} SEQEV;

typedef struct MCIDEV {
    UINT id;                    /* 0 = free */
    UINT type;                  /* MCI_DEVTYPE_WAVEFORM_AUDIO or MCI_DEVTYPE_SEQUENCER */
    char alias[64];
    char element[MAX_PATH];
    DWORD timefmt;
    CRITICAL_SECTION cs;
    /* media */
    BYTE *file;
    const BYTE *pcm;
    DWORD pcm_len;
    WAVEFORMATEX fmt;
    SEQEV *ev;
    DWORD nev, length_ms, division, tempo0;
    /* playback: positions in bytes (wave) or milliseconds (sequencer) */
    DWORD pos, play_to;
    DWORD mode;
    HANDLE thread, wake;
    volatile BOOL abort, paused;
    HWND notify;
    HWAVEOUT wo;
    /* installable driver */
    HDRVR drv;
    DWORD_PTR drvdata;
    void *cda;                  /* built-in cdaudio device (mcicda.c) */
} MCIDEV;

static MCIDEV devs[MAX_DEV];
static CRITICAL_SECTION mci_cs;
static volatile LONG mci_init;

static void setup(void)
{
    if (mci_init == 2)
        return;
    if (InterlockedCompareExchange(&mci_init, 1, 0) == 0) {
        InitializeCriticalSection(&mci_cs);
        mci_init = 2;
    } else {
        while (mci_init != 2)
            Sleep(0);
    }
}

static MCIDEV *dev_get(MCIDEVICEID id)
{
    if (id < 1 || id > MAX_DEV || !devs[id - 1].id)
        return NULL;
    return &devs[id - 1];
}

static void post_notify(HWND h, UINT code, UINT id)
{
    if (h)
        mm_post_message(h, MM_MCINOTIFY, code, id);
}

/* ------------------------------------------------------------------ time formats */
static DWORD to_units(MCIDEV *d, DWORD v)       /* caller's time format -> bytes / ms */
{
    if (d->type == MCI_DEVTYPE_SEQUENCER)
        return v;
    switch (d->timefmt) {
    case MCI_FORMAT_BYTES:
        return v - v % MAX(d->fmt.nBlockAlign, 1);
    case MCI_FORMAT_SAMPLES:
        return v * d->fmt.nBlockAlign;
    default:
        return (DWORD)((u64)v * d->fmt.nAvgBytesPerSec / 1000) / MAX(d->fmt.nBlockAlign, 1) * d->fmt.nBlockAlign;
    }
}

static DWORD from_units(MCIDEV *d, DWORD v)
{
    if (d->type == MCI_DEVTYPE_SEQUENCER)
        return v;
    switch (d->timefmt) {
    case MCI_FORMAT_BYTES:
        return v;
    case MCI_FORMAT_SAMPLES:
        return v / MAX(d->fmt.nBlockAlign, 1);
    default:
        return d->fmt.nAvgBytesPerSec ? (DWORD)((u64)v * 1000 / d->fmt.nAvgBytesPerSec) : 0;
    }
}

static DWORD length_units(MCIDEV *d) { return d->type == MCI_DEVTYPE_SEQUENCER ? d->length_ms : d->pcm_len; }

/* ------------------------------------------------------------------ Standard MIDI Files */
static DWORD be32(const BYTE *p) { return ((DWORD)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static DWORD vlq(const BYTE **pp, const BYTE *end)
{
    DWORD v = 0;
    for (int i = 0; i < 4 && *pp < end; i++) {
        BYTE b = *(*pp)++;
        v = (v << 7) | (b & 0x7F);
        if (!(b & 0x80))
            break;
    }
    return v;
}

static int ev_cmp(const SEQEV *a, const SEQEV *b) { return a->tick < b->tick ? -1 : a->tick > b->tick; }

static void merge_sort(SEQEV *a, SEQEV *tmp, DWORD n)
{
    if (n < 2)
        return;
    DWORD m = n / 2;
    merge_sort(a, tmp, m);
    merge_sort(a + m, tmp, n - m);
    DWORD i = 0, j = m, k = 0;
    while (i < m && j < n)
        tmp[k++] = ev_cmp(&a[j], &a[i]) < 0 ? a[j++] : a[i++];     /* stable */
    while (i < m)
        tmp[k++] = a[i++];
    while (j < n)
        tmp[k++] = a[j++];
    memcpy(a, tmp, n * sizeof *a);
}

/* SMPTE division: the high byte is minus the frame rate (29 is 29.97 drop
 * frame), the low byte the ticks per frame */
static u64 smpte_us(DWORD dt, WORD division)
{
    int fps = -(signed char)(division >> 8);
    u64 rate = fps == 29 ? 2997ull * (division & 0xFF) : 100ull * fps * (division & 0xFF);   /* ticks per 100 s */
    return rate ? (u64)dt * 100000000ull / rate : 0;
}

static BOOL parse_smf(MCIDEV *d, const BYTE *p, DWORD size)
{
    if (size < 14 || memcmp(p, "MThd", 4) || be32(p + 4) < 6)
        return FALSE;
    WORD ntracks = (p[10] << 8) | p[11];
    WORD division = (p[12] << 8) | p[13];
    d->division = division;
    DWORD cap = 1024, n = 0;
    SEQEV *ev = mm_alloc(cap * sizeof *ev);
    if (!ev)
        return FALSE;
    DWORD pos = 8 + be32(p + 4);
    DWORD end_tick = 0;         /* the latest end of track: the song lasts until then, not until its last note */
    for (WORD t = 0; t < ntracks && pos + 8 <= size; t++) {
        DWORD len = be32(p + pos + 4);
        const BYTE *q = p + pos + 8, *end = q + MIN(len, size - pos - 8);
        BOOL is_track = !memcmp(p + pos, "MTrk", 4);
        pos += 8 + len;
        if (!is_track)
            continue;
        DWORD tick = 0;
        BYTE run = 0;
        while (q < end) {
            tick += vlq(&q, end);
            if (q >= end)
                break;
            BYTE b = *q;
            DWORD msg = 0;
            BOOL keep = FALSE;
            if (b == 0xFF) {                            /* meta event */
                if (q + 2 > end)
                    break;
                BYTE type = q[1];
                q += 2;
                DWORD l = vlq(&q, end);
                if (type == 0x51 && l >= 3 && q + 3 <= end) {
                    msg = 0xFF000000u | (q[0] << 16) | (q[1] << 8) | q[2];
                    keep = TRUE;
                }
                q += l;
                if (type == 0x2F)
                    break;
            } else if (b == 0xF0 || b == 0xF7) {        /* system exclusive */
                q++;
                DWORD l = vlq(&q, end);
                q += l;
            } else {
                if (b & 0x80) {
                    run = b;
                    q++;
                }
                if (!run)
                    break;
                int need = ((run & 0xE0) == 0xC0) ? 1 : 2;
                if (q + need > end)
                    break;
                msg = run | (q[0] << 8) | (need == 2 ? q[1] << 16 : 0);
                q += need;
                keep = TRUE;
            }
            if (keep) {
                if (n == cap) {
                    SEQEV *ne = mm_realloc(ev, cap * 2 * sizeof *ev);
                    if (!ne)
                        break;
                    ev = ne;
                    cap *= 2;
                }
                ev[n].tick = tick;
                ev[n].msg = msg;
                n++;
            }
        }
        if (tick > end_tick)
            end_tick = tick;
    }
    SEQEV *tmp = mm_alloc((n ? n : 1) * sizeof *tmp);
    if (tmp) {
        merge_sort(ev, tmp, n);
        mm_free(tmp);
    }
    /* tick -> milliseconds through the tempo map, measured from the last tempo
     * change so the rounding does not pile up event by event (96 ticks a
     * quarter at 120 bpm is 5208.3 us a tick: summed tick by tick, a one-second
     * file came out 999 ms long) */
    DWORD tempo = 500000, out = 0, seg_tick = 0;
    u64 seg_us = 0;
    d->tempo0 = 0;
#define TICK_US(t)                                                                                                     \
    (seg_us + ((division & 0x8000) ? smpte_us((t) - seg_tick, division) : division ? (u64)((t) - seg_tick) * tempo / division : 0))
    for (DWORD i = 0; i < n; i++) {
        u64 us = TICK_US(ev[i].tick);
        if ((ev[i].msg >> 24) == 0xFF) {
            seg_us = us;
            seg_tick = ev[i].tick;
            tempo = ev[i].msg & 0xFFFFFF;
            if (!tempo)
                tempo = 500000;
            if (!d->tempo0)
                d->tempo0 = tempo;
            continue;
        }
        ev[out] = ev[i];
        ev[out].ms = (DWORD)(us / 1000);
        out++;
    }
    /* the song lasts to the end of the longest track */
    u64 end_us = TICK_US(end_tick > (n ? ev[n - 1].tick : 0) ? end_tick : (n ? ev[n - 1].tick : 0));
#undef TICK_US
    if (!d->tempo0)
        d->tempo0 = 500000;
    d->ev = ev;
    d->nev = out;
    d->length_ms = (DWORD)((end_us + 500) / 1000);
    return TRUE;
}

/* ------------------------------------------------------------------ playback threads */
static void finish(MCIDEV *d, BOOL completed)
{
    EnterCriticalSection(&d->cs);
    HWND h = d->notify;
    d->notify = NULL;
    d->mode = MCI_MODE_STOP;
    d->paused = FALSE;
    LeaveCriticalSection(&d->cs);
    post_notify(h, completed ? MCI_NOTIFY_SUCCESSFUL : MCI_NOTIFY_ABORTED, d->id);
}

static DWORD WINAPI wave_thread(LPVOID arg)
{
    MCIDEV *d = arg;
    DWORD from = d->pos, to = d->play_to;
    HWAVEOUT wo;
    BOOL done = FALSE;
    if (waveOutOpen(&wo, WAVE_MAPPER, &d->fmt, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
        WAVEHDR h;
        memset(&h, 0, sizeof h);
        h.lpData = (LPSTR)(d->pcm + from);
        h.dwBufferLength = to - from;
        waveOutPrepareHeader(wo, &h, sizeof h);
        EnterCriticalSection(&d->cs);
        d->wo = wo;
        if (d->paused)
            waveOutPause(wo);
        LeaveCriticalSection(&d->cs);
        waveOutWrite(wo, &h, sizeof h);
        while (!(h.dwFlags & WHDR_DONE) && !d->abort) {
            WaitForSingleObject(d->wake, 10);
            MMTIME t;
            t.wType = TIME_BYTES;
            if (waveOutGetPosition(wo, &t, sizeof t) == MMSYSERR_NOERROR)
                d->pos = MIN(from + t.u.cb, to);
        }
        done = !d->abort;
        EnterCriticalSection(&d->cs);
        d->wo = NULL;
        LeaveCriticalSection(&d->cs);
        waveOutReset(wo);
        if (done)
            d->pos = to;
        waveOutUnprepareHeader(wo, &h, sizeof h);
        waveOutClose(wo);
    }
    finish(d, done);
    return 0;
}

static DWORD WINAPI seq_thread(LPVOID arg)
{
    MCIDEV *d = arg;
    HMIDIOUT mo;
    BOOL done = FALSE;
    if (midiOutOpen(&mo, MIDI_MAPPER, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
        DWORD from = d->pos, to = d->play_to;
        DWORD i = 0;
        while (i < d->nev && d->ev[i].ms < from)
            i++;
        /* bring the controllers up to date for the starting point */
        for (DWORD k = 0; k < i; k++)
            if ((d->ev[k].msg & 0xF0) != 0x90 && (d->ev[k].msg & 0xF0) != 0x80)
                midiOutShortMsg(mo, d->ev[k].msg);
        DWORD t0 = timeGetTime() - from;
        while (!d->abort) {
            if (d->paused) {
                DWORD at = d->pos;
                mm_all_notes_off();
                while (d->paused && !d->abort)
                    WaitForSingleObject(d->wake, 50);
                t0 = timeGetTime() - at;
                continue;
            }
            DWORD now = timeGetTime() - t0;
            d->pos = MIN(now, to);
            if (now >= to || i >= d->nev) {
                if (now >= to || now >= d->length_ms) {
                    done = TRUE;
                    d->pos = to;
                    break;
                }
                WaitForSingleObject(d->wake, MIN(to - now, 50u));
                continue;
            }
            if (d->ev[i].ms > now) {
                WaitForSingleObject(d->wake, MIN(d->ev[i].ms - now, 50u));
                continue;
            }
            midiOutShortMsg(mo, d->ev[i].msg);
            i++;
        }
        midiOutReset(mo);
        midiOutClose(mo);
    }
    finish(d, done);
    return 0;
}

static void stop_playback(MCIDEV *d)
{
    if (!d->thread)
        return;
    d->abort = TRUE;
    d->paused = FALSE;
    SetEvent(d->wake);
    WaitForSingleObject(d->thread, 5000);
    CloseHandle(d->thread);
    d->thread = NULL;
    d->abort = FALSE;
}

/* ------------------------------------------------------------------ commands */
static UINT type_from_name(const char *s)
{
    if (!s)
        return 0;
    if (!mm_stricmp(s, "waveaudio"))
        return MCI_DEVTYPE_WAVEFORM_AUDIO;
    if (!mm_stricmp(s, "sequencer"))
        return MCI_DEVTYPE_SEQUENCER;
    if (!mm_stricmp(s, "cdaudio"))
        return MCI_DEVTYPE_CD_AUDIO;
    if (!mm_stricmp(s, "avivideo") || !mm_stricmp(s, "videodisc") || !mm_stricmp(s, "vcr") ||
        !mm_stricmp(s, "overlay") || !mm_stricmp(s, "scanner") || !mm_stricmp(s, "dat") ||
        !mm_stricmp(s, "digitalvideo") || !mm_stricmp(s, "mmmovie"))
        return 1;               /* known kind, no driver */
    return 0;
}

/* type name for a file extension: WIN.INI [mci extensions] first, then the defaults */
static BOOL type_name_for_file(const char *f, char *out, int n)
{
    const char *dot = NULL;
    for (const char *p = f; *p; p++)
        if (*p == '.')
            dot = p;
        else if (*p == '\\' || *p == '/')
            dot = NULL;
    if (!dot || !dot[1])
        return FALSE;
    GetProfileStringA("mci extensions", dot + 1, "", out, n);
    if (out[0])
        return TRUE;
    static const char *map[][2] = {
        { "wav", "waveaudio" }, { "mid", "sequencer" }, { "midi", "sequencer" }, { "rmi", "sequencer" },
        { "avi", "avivideo" }, { "mpg", "mpegvideo" }, { "mpeg", "mpegvideo" }, { "mpe", "mpegvideo" },
        { "m1v", "mpegvideo" }, { "dat", "mpegvideo" }, { "mp2", "mpegvideo" },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!mm_stricmp(dot + 1, map[i][0])) {
            mm_strlcpy(out, map[i][1], n);
            return TRUE;
        }
    return FALSE;
}

/* driver file for an MCI device type */
static BOOL driver_for_type(const char *type, char *file, int n)
{
    char key[160];
    file[0] = 0;
    rtl_snprintf(key, sizeof key, "System\\CurrentControlSet\\control\\MediaResources\\mci\\%s", type);
    if (mm_reg_string(HKEY_LOCAL_MACHINE, key, "Driver", file, n))
        return TRUE;
    GetPrivateProfileStringA("mci", type, "", file, n, "system.ini");
    if (file[0])
        return TRUE;
    if (!mm_stricmp(type, "avivideo"))
        mm_strlcpy(file, "MCIAVI.DRV", n);
    else if (!mm_stricmp(type, "mpegvideo"))
        mm_strlcpy(file, "MCIMPEG.DRV", n);
    return file[0] != 0;
}

static const char *name_of_type_id(UINT id)
{
    switch (id) {
    case MCI_DEVTYPE_WAVEFORM_AUDIO: return "waveaudio";
    case MCI_DEVTYPE_SEQUENCER: return "sequencer";
    case MCI_DEVTYPE_CD_AUDIO: return "cdaudio";
    case MCI_DEVTYPE_DIGITAL_VIDEO: return "avivideo";
    case MCI_DEVTYPE_VIDEODISC: return "videodisc";
    case MCI_DEVTYPE_VCR: return "vcr";
    case MCI_DEVTYPE_OVERLAY: return "overlay";
    case MCI_DEVTYPE_ANIMATION: return "animation";
    case MCI_DEVTYPE_SCANNER: return "scanner";
    case MCI_DEVTYPE_DAT: return "dat";
    }
    return "other";
}

static UINT type_from_file(const char *f)
{
    const char *dot = NULL;
    for (const char *p = f; *p; p++)
        if (*p == '.')
            dot = p;
        else if (*p == '\\' || *p == '/')
            dot = NULL;
    if (!dot)
        return 0;
    if (!mm_stricmp(dot, ".wav"))
        return MCI_DEVTYPE_WAVEFORM_AUDIO;
    if (!mm_stricmp(dot, ".mid") || !mm_stricmp(dot, ".midi") || !mm_stricmp(dot, ".rmi"))
        return MCI_DEVTYPE_SEQUENCER;
    return 0;
}

static MCIERROR load_element(MCIDEV *d)
{
    BYTE *data;
    DWORD size;
    if (!mm_read_file(d->element, &data, &size))
        return MCIERR_FILE_NOT_FOUND;
    if (d->type == MCI_DEVTYPE_WAVEFORM_AUDIO) {
        const WAVEFORMATEX *f;
        DWORD flen;
        if (!mm_parse_wave(data, size, &f, &flen, &d->pcm, &d->pcm_len)) {
            mm_free(data);
            return MCIERR_INVALID_FILE;
        }
        memset(&d->fmt, 0, sizeof d->fmt);
        memcpy(&d->fmt, f, MIN(flen, (DWORD)sizeof(PCMWAVEFORMAT)));
        d->fmt.nBlockAlign = d->fmt.nChannels * d->fmt.wBitsPerSample / 8;
        d->fmt.nAvgBytesPerSec = d->fmt.nSamplesPerSec * d->fmt.nBlockAlign;
        if (!mm_format_supported(&d->fmt)) {
            mm_free(data);
            return MCIERR_WAVE_OUTPUTSUNSUITABLE;
        }
        d->pcm_len -= d->pcm_len % d->fmt.nBlockAlign;
        d->file = data;
        return 0;
    }
    /* RIFF RMID wraps a standard MIDI file in a 'data' chunk */
    const BYTE *smf = data;
    DWORD smf_len = size;
    if (size > 20 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "RMID", 4)) {
        for (DWORD pos = 12; pos + 8 <= size;) {
            DWORD l = data[pos + 4] | (data[pos + 5] << 8) | (data[pos + 6] << 16) | ((DWORD)data[pos + 7] << 24);
            if (!memcmp(data + pos, "data", 4)) {
                smf = data + pos + 8;
                smf_len = MIN(l, size - pos - 8);
                break;
            }
            pos += 8 + l + (l & 1);
        }
    }
    BOOL ok = parse_smf(d, smf, smf_len);
    mm_free(data);
    return ok ? 0 : MCIERR_INVALID_FILE;
}

static MCIDEV *alloc_dev(const char *alias)
{
    EnterCriticalSection(&mci_cs);
    for (int i = 0; i < MAX_DEV; i++)
        if (devs[i].id && alias && !mm_stricmp(devs[i].alias, alias)) {
            LeaveCriticalSection(&mci_cs);
            return (MCIDEV *)-1;
        }
    MCIDEV *d = NULL;
    for (int i = 0; i < MAX_DEV; i++)
        if (!devs[i].id) {
            d = &devs[i];
            memset(d, 0, sizeof *d);
            d->id = i + 1;
            break;
        }
    LeaveCriticalSection(&mci_cs);
    return d;
}

static MCIERROR open_external(MCIDEV *d, const char *type, DWORD flags, MCI_OPEN_PARMSA *p)
{
    char file[MAX_PATH];
    if (!driver_for_type(type, file, sizeof file))
        return MCIERR_DEVICE_NOT_INSTALLED;
    /* "file.drv parameters" */
    WCHAR params[MAX_PATH] = { 0 };
    for (char *c = file; *c; c++)
        if (*c == ' ') {
            *c = 0;
            mm_a2w(c + 1, params, MAX_PATH);
            break;
        }
    MCI_OPEN_DRIVER_PARMS odp;
    odp.wDeviceID = d->id;
    odp.lpstrParams = params;
    odp.wCustomCommandTable = MCI_NO_COMMAND_TABLE;
    odp.wType = (!mm_stricmp(type, "avivideo") || !mm_stricmp(type, "mpegvideo")) ? MCI_DEVTYPE_DIGITAL_VIDEO
                                                                                  : MCI_DEVTYPE_OTHER;
    d->type = odp.wType;
    HDRVR h = mm_open_driver_file(file, params, (LPARAM)&odp);
    if (!h)
        return MCIERR_CANNOT_LOAD_DRIVER;
    d->drv = h;
    MCI_DGV_OPEN_PARMSA op;             /* style / parent follow the base block when flagged */
    memset(&op, 0, sizeof op);
    memcpy(&op, p, sizeof(MCI_OPEN_PARMSA));
    if (flags & (MCI_DGV_OPEN_WS | MCI_DGV_OPEN_PARENT))
        op.dwStyle = ((MCI_DGV_OPEN_PARMSA *)p)->dwStyle;
    if (flags & MCI_DGV_OPEN_PARENT)
        op.hWndParent = ((MCI_DGV_OPEN_PARMSA *)p)->hWndParent;
    op.wDeviceID = d->id;
    MCIERROR e = LOWORD(mm_driver_message(h, MCI_OPEN_DRIVER, flags, (LPARAM)&op));
    if (e) {
        mm_close_driver(h, 0, 0);
        d->drv = NULL;
        return e;
    }
    return 0;
}

static MCIERROR cmd_open(DWORD flags, MCI_OPEN_PARMSA *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    char typename_[64] = "", element[MAX_PATH] = "";
    if (flags & MCI_OPEN_TYPE) {
        if (flags & MCI_OPEN_TYPE_ID) {
            mm_strlcpy(typename_, name_of_type_id(LOWORD((DWORD_PTR)p->lpstrDeviceType)), sizeof typename_);
        } else if (p->lpstrDeviceType) {
            mm_strlcpy(typename_, p->lpstrDeviceType, sizeof typename_);
            char *bang = NULL;
            for (char *c = typename_; *c; c++)
                if (*c == '!')
                    bang = c;
            if (bang) {                                 /* "type!element" */
                *bang = 0;
                mm_strlcpy(element, bang + 1, sizeof element);
            }
        }
    }
    if ((flags & MCI_OPEN_ELEMENT) && p->lpstrElementName) {
        if (flags & MCI_OPEN_ELEMENT_ID)
            return MCIERR_UNSUPPORTED_FUNCTION;
        mm_strlcpy(element, p->lpstrElementName, sizeof element);
    }
    if (!typename_[0] && element[0] && !type_name_for_file(element, typename_, sizeof typename_))
        return MCIERR_EXTENSION_NOT_FOUND;
    if (!typename_[0])
        return MCIERR_INVALID_DEVICE_NAME;
    UINT type = type_from_name(typename_);
    BOOL internal = type == MCI_DEVTYPE_WAVEFORM_AUDIO || type == MCI_DEVTYPE_SEQUENCER;
    char cdadrv[MAX_PATH];
    BOOL cda = type == MCI_DEVTYPE_CD_AUDIO && !driver_for_type(typename_, cdadrv, sizeof cdadrv);
    internal = internal || cda;
    const char *alias = (flags & MCI_OPEN_ALIAS) && p->lpstrAlias ? p->lpstrAlias : NULL;
    MCIDEV *d = alloc_dev(alias);
    if (d == (MCIDEV *)-1)
        return MCIERR_DUPLICATE_ALIAS;
    if (!d)
        return MCIERR_OUT_OF_MEMORY;
    d->type = type;
    d->timefmt = MCI_FORMAT_MILLISECONDS;
    d->mode = MCI_MODE_STOP;
    mm_strlcpy(d->element, element, sizeof d->element);
    mm_strlcpy(d->alias, alias ? alias : element[0] ? element : typename_, sizeof d->alias);
    InitializeCriticalSection(&d->cs);
    d->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    MCIERROR e = 0;
    if (!internal) {
        MCI_DGV_OPEN_PARMSA q;
        memset(&q, 0, sizeof q);
        memcpy(&q, p, sizeof(MCI_OPEN_PARMSA));
        if (flags & (MCI_DGV_OPEN_WS | MCI_DGV_OPEN_PARENT))
            q.dwStyle = ((MCI_DGV_OPEN_PARMSA *)p)->dwStyle;
        if (flags & MCI_DGV_OPEN_PARENT)
            q.hWndParent = ((MCI_DGV_OPEN_PARMSA *)p)->hWndParent;
        DWORD f = flags;
        if (element[0] && !(flags & MCI_OPEN_ELEMENT)) {
            q.lpstrElementName = d->element;        /* element taken from "type!element" */
            f |= MCI_OPEN_ELEMENT;
        }
        e = open_external(d, typename_, f, (MCI_OPEN_PARMSA *)&q);
    } else if (cda) {
        e = mcicda_open(&d->cda, d->id, element);
    } else if (element[0]) {
        e = load_element(d);
    }
    if (e) {
        DeleteCriticalSection(&d->cs);
        CloseHandle(d->wake);
        EnterCriticalSection(&mci_cs);
        d->id = 0;
        LeaveCriticalSection(&mci_cs);
        return e;
    }
    p->wDeviceID = d->id;
    return 0;
}

static void close_dev(MCIDEV *d)
{
    if (d->drv) {
        MCI_GENERIC_PARMS g = { 0 };
        mm_driver_message(d->drv, MCI_CLOSE_DRIVER, 0, (LPARAM)&g);
        mm_close_driver(d->drv, 0, 0);
        d->drv = NULL;
    }
    if (d->cda) {
        mcicda_close(d->cda);
        d->cda = NULL;
    }
    stop_playback(d);
    mm_free(d->file);
    mm_free(d->ev);
    DeleteCriticalSection(&d->cs);
    CloseHandle(d->wake);
    EnterCriticalSection(&mci_cs);
    d->id = 0;
    LeaveCriticalSection(&mci_cs);
}

static MCIERROR cmd_play(MCIDEV *d, DWORD flags, MCI_PLAY_PARMS *p)
{
    if (d->type == MCI_DEVTYPE_WAVEFORM_AUDIO ? !d->pcm : !d->ev)
        return MCIERR_UNSUPPORTED_FUNCTION;     /* nothing loaded */
    DWORD len = length_units(d);
    DWORD from = d->pos, to = len;
    if ((flags & MCI_FROM) && p)
        from = to_units(d, p->dwFrom);
    if ((flags & MCI_TO) && p)
        to = to_units(d, p->dwTo);
    if (from > len || to > len)
        return MCIERR_OUTOFRANGE;
    if (from >= to && (flags & MCI_TO))
        return MCIERR_OUTOFRANGE;
    if (from >= len)
        from = 0;                               /* playing from the end restarts */
    stop_playback(d);
    d->pos = from;
    d->play_to = to;
    d->mode = MCI_MODE_PLAY;
    d->paused = FALSE;
    d->notify = (flags & MCI_NOTIFY) && p ? (HWND)p->dwCallback : NULL;
    d->thread = CreateThread(NULL, 0, d->type == MCI_DEVTYPE_WAVEFORM_AUDIO ? wave_thread : seq_thread, d, 0, NULL);
    if (!d->thread) {
        d->mode = MCI_MODE_STOP;
        return MCIERR_OUT_OF_MEMORY;
    }
    if (flags & MCI_WAIT)
        WaitForSingleObject(d->thread, INFINITE);
    return 0;
}

static MCIERROR cmd_status(MCIDEV *d, DWORD flags, MCI_STATUS_PARMS *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_STATUS_ITEM))
        return MCIERR_MISSING_PARAMETER;
    DWORD r = 0;
    /* device-specific items share numbers (MCI_SEQ_STATUS_TEMPO is MCI_WAVE_STATUS_CHANNELS):
     * the sequencer's are answered before the wave ones can catch them */
    if (d->type == MCI_DEVTYPE_SEQUENCER && p->dwItem >= 0x4001 && p->dwItem <= 0x400C) {
        switch (p->dwItem) {
        case MCI_SEQ_STATUS_TEMPO:
            if (d->division & 0x8000)
                r = (DWORD)-(signed char)(d->division >> 8);    /* frames per second */
            else
                r = d->tempo0 ? 60000000 / d->tempo0 : 120;    /* beats per minute */
            break;
        case MCI_SEQ_STATUS_PORT:
            r = MCI_SEQ_MAPPER;
            break;
        case MCI_SEQ_STATUS_SLAVE:
        case MCI_SEQ_STATUS_MASTER:
            r = MCI_SEQ_NONE;
            break;
        case MCI_SEQ_STATUS_OFFSET:
            r = 0;
            break;
        case MCI_SEQ_STATUS_DIVTYPE:
            if (!(d->division & 0x8000))
                r = MCI_SEQ_DIV_PPQN;
            else
                switch (-(signed char)(d->division >> 8)) {
                case 24: r = MCI_SEQ_DIV_SMPTE_24; break;
                case 25: r = MCI_SEQ_DIV_SMPTE_25; break;
                case 29: r = MCI_SEQ_DIV_SMPTE_30DROP; break;
                default: r = MCI_SEQ_DIV_SMPTE_30; break;
                }
            break;
        default:
            return MCIERR_UNSUPPORTED_FUNCTION;
        }
        p->dwReturn = r;
        return 0;
    }
    if (d->type != MCI_DEVTYPE_WAVEFORM_AUDIO && p->dwItem >= MCI_WAVE_STATUS_FORMATTAG &&
        p->dwItem <= MCI_WAVE_STATUS_BITSPERSAMPLE)
        return MCIERR_UNSUPPORTED_FUNCTION;
    switch (p->dwItem) {
    case MCI_STATUS_LENGTH:
        r = from_units(d, length_units(d));
        break;
    case MCI_STATUS_POSITION:
        r = (flags & MCI_STATUS_START) ? 0 : from_units(d, d->pos);
        break;
    case MCI_STATUS_MODE:
        r = d->mode == MCI_MODE_PLAY && d->paused ? MCI_MODE_PAUSE : d->mode;
        break;
    case MCI_STATUS_READY:
    case MCI_STATUS_MEDIA_PRESENT:
        r = TRUE;
        break;
    case MCI_STATUS_TIME_FORMAT:
        r = d->timefmt;
        break;
    case MCI_STATUS_NUMBER_OF_TRACKS:
    case MCI_STATUS_CURRENT_TRACK:
        r = 1;
        break;
    case MCI_WAVE_STATUS_FORMATTAG:
        r = d->fmt.wFormatTag;
        break;
    case MCI_WAVE_STATUS_CHANNELS:
        r = d->fmt.nChannels;
        break;
    case MCI_WAVE_STATUS_SAMPLESPERSEC:
        r = d->fmt.nSamplesPerSec;
        break;
    case MCI_WAVE_STATUS_AVGBYTESPERSEC:
        r = d->fmt.nAvgBytesPerSec;
        break;
    case MCI_WAVE_STATUS_BLOCKALIGN:
        r = d->fmt.nBlockAlign;
        break;
    case MCI_WAVE_STATUS_BITSPERSAMPLE:
        r = d->fmt.wBitsPerSample;
        break;
    default:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
    p->dwReturn = r;
    return 0;
}

static MCIERROR cmd_set(MCIDEV *d, DWORD flags, MCI_SET_PARMS *p)
{
    if (flags & (MCI_SET_DOOR_OPEN | MCI_SET_DOOR_CLOSED))
        return MCIERR_UNSUPPORTED_FUNCTION;
    if (flags & MCI_SET_TIME_FORMAT) {
        if (!p)
            return MCIERR_NULL_PARAMETER_BLOCK;
        DWORD f = p->dwTimeFormat;
        BOOL ok = f == MCI_FORMAT_MILLISECONDS ||
                  (d->type == MCI_DEVTYPE_WAVEFORM_AUDIO && (f == MCI_FORMAT_BYTES || f == MCI_FORMAT_SAMPLES));
        if (!ok)
            return MCIERR_BAD_TIME_FORMAT;
        d->timefmt = f;
    }
    return 0;
}

static MCIERROR cmd_seek(MCIDEV *d, DWORD flags, MCI_SEEK_PARMS *p)
{
    stop_playback(d);
    if (flags & MCI_SEEK_TO_START)
        d->pos = 0;
    else if (flags & MCI_SEEK_TO_END)
        d->pos = length_units(d);
    else if ((flags & MCI_TO) && p) {
        DWORD v = to_units(d, p->dwTo);
        if (v > length_units(d))
            return MCIERR_OUTOFRANGE;
        d->pos = v;
    } else
        return MCIERR_MISSING_PARAMETER;
    d->mode = MCI_MODE_STOP;
    return 0;
}

static MCIERROR cmd_devcaps(MCIDEV *d, DWORD flags, MCI_GETDEVCAPS_PARMS *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_GETDEVCAPS_ITEM))
        return MCIERR_MISSING_PARAMETER;
    switch (p->dwItem) {
    case MCI_GETDEVCAPS_CAN_PLAY:
    case MCI_GETDEVCAPS_HAS_AUDIO:
    case MCI_GETDEVCAPS_USES_FILES:
    case MCI_GETDEVCAPS_COMPOUND_DEVICE:
        p->dwReturn = TRUE;
        break;
    case MCI_GETDEVCAPS_CAN_RECORD:
    case MCI_GETDEVCAPS_HAS_VIDEO:
    case MCI_GETDEVCAPS_CAN_EJECT:
    case MCI_GETDEVCAPS_CAN_SAVE:
        p->dwReturn = FALSE;
        break;
    case MCI_GETDEVCAPS_DEVICE_TYPE:
        p->dwReturn = d->type;
        break;
    default:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
    return 0;
}

static MCIERROR copy_text(LPSTR out, DWORD n, const char *s)
{
    if (!out || !n)
        return MCIERR_PARAM_OVERFLOW;
    if (strlen(s) >= n)
        return MCIERR_PARAM_OVERFLOW;
    mm_strlcpy(out, s, n);
    return 0;
}

static MCIERROR cmd_info(MCIDEV *d, DWORD flags, MCI_INFO_PARMSA *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (flags & MCI_INFO_PRODUCT)
        return copy_text(p->lpstrReturn, p->dwRetSize,
                         d->type == MCI_DEVTYPE_SEQUENCER ? "Infinity MIDI Sequencer" : "Infinity Wave Audio");
    if (flags & MCI_INFO_FILE)
        return copy_text(p->lpstrReturn, p->dwRetSize, d->element);
    return MCIERR_MISSING_PARAMETER;
}

static MCIERROR cmd_sysinfo(DWORD flags, MCI_SYSINFO_PARMSA *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    static const char *names[3] = { "waveaudio", "sequencer", "cdaudio" };
    DWORD nnames = mm_cd_letter() ? 3 : 2;
    UINT want = p->wDeviceType;
    if (flags & MCI_SYSINFO_QUANTITY) {
        DWORD n = 0;
        if (flags & MCI_SYSINFO_OPEN) {
            for (int i = 0; i < MAX_DEV; i++)
                if (devs[i].id && (!want || devs[i].type == want))
                    n++;
        } else {
            n = !want ? nnames : (want == MCI_DEVTYPE_WAVEFORM_AUDIO || want == MCI_DEVTYPE_SEQUENCER ||
                                  (want == MCI_DEVTYPE_CD_AUDIO && nnames == 3));
        }
        if (!p->lpstrReturn || p->dwRetSize < 4)
            return MCIERR_PARAM_OVERFLOW;
        *(DWORD *)p->lpstrReturn = n;
        return 0;
    }
    if (flags & MCI_SYSINFO_NAME) {
        DWORD k = p->dwNumber;
        if (flags & MCI_SYSINFO_OPEN) {
            for (int i = 0; i < MAX_DEV; i++)
                if (devs[i].id && (!want || devs[i].type == want) && --k == 0)
                    return copy_text(p->lpstrReturn, p->dwRetSize, devs[i].alias);
            return MCIERR_OUTOFRANGE;
        }
        if (want == MCI_DEVTYPE_SEQUENCER)
            return k == 1 ? copy_text(p->lpstrReturn, p->dwRetSize, names[1]) : MCIERR_OUTOFRANGE;
        if (want == MCI_DEVTYPE_WAVEFORM_AUDIO)
            return k == 1 ? copy_text(p->lpstrReturn, p->dwRetSize, names[0]) : MCIERR_OUTOFRANGE;
        if (want == MCI_DEVTYPE_CD_AUDIO)
            return k == 1 && nnames == 3 ? copy_text(p->lpstrReturn, p->dwRetSize, names[2]) : MCIERR_OUTOFRANGE;
        return k >= 1 && k <= nnames ? copy_text(p->lpstrReturn, p->dwRetSize, names[k - 1]) : MCIERR_OUTOFRANGE;
    }
    return MCIERR_MISSING_PARAMETER;
}

static MCIERROR dispatch(MCIDEVICEID id, UINT msg, DWORD flags, DWORD_PTR parm)
{
    setup();
    MCI_GENERIC_PARMS *g = (MCI_GENERIC_PARMS *)parm;
    HWND cb = (flags & MCI_NOTIFY) && g ? (HWND)g->dwCallback : NULL;
    MCIERROR e;
    if (msg == MCI_OPEN) {
        e = cmd_open(flags, (MCI_OPEN_PARMSA *)parm);
        if (!e)
            post_notify(cb, MCI_NOTIFY_SUCCESSFUL, ((MCI_OPEN_PARMSA *)parm)->wDeviceID);
        return e;
    }
    if (msg == MCI_SYSINFO)
        return cmd_sysinfo(flags, (MCI_SYSINFO_PARMSA *)parm);
    if (msg == MCI_CLOSE && id == MCI_ALL_DEVICE_ID) {
        for (int i = 0; i < MAX_DEV; i++)
            if (devs[i].id)
                close_dev(&devs[i]);
        return 0;
    }
    MCIDEV *d = dev_get(id);
    if (!d)
        return MCIERR_INVALID_DEVICE_ID;
    if (d->drv) {
        /* an installable driver: it answers and notifies by itself */
        if (msg == MCI_CLOSE) {
            MCIERROR r = LOWORD(mm_driver_message(d->drv, MCI_CLOSE_DRIVER, flags, parm));
            mm_close_driver(d->drv, 0, 0);
            d->drv = NULL;
            close_dev(d);
            return r;
        }
        return LOWORD(mm_driver_message(d->drv, msg, flags, parm));
    }
    if (d->cda && msg != MCI_CLOSE) {
        e = mcicda_command(d->cda, msg, flags, parm);
        if (!e && msg != MCI_PLAY)
            post_notify(cb, MCI_NOTIFY_SUCCESSFUL, id);
        return e;
    }
    switch (msg) {
    case MCI_CLOSE:
        close_dev(d);
        post_notify(cb, MCI_NOTIFY_SUCCESSFUL, id);
        return 0;
    case MCI_PLAY:
        return cmd_play(d, flags, (MCI_PLAY_PARMS *)parm);
    case MCI_STOP:
        stop_playback(d);
        d->mode = MCI_MODE_STOP;
        e = 0;
        break;
    case MCI_PAUSE:
        EnterCriticalSection(&d->cs);
        if (d->mode == MCI_MODE_PLAY) {
            d->paused = TRUE;
            if (d->wo)
                waveOutPause(d->wo);
        }
        LeaveCriticalSection(&d->cs);
        SetEvent(d->wake);
        e = 0;
        break;
    case MCI_RESUME:
        EnterCriticalSection(&d->cs);
        if (d->paused) {
            d->paused = FALSE;
            if (d->wo)
                waveOutRestart(d->wo);
        }
        LeaveCriticalSection(&d->cs);
        SetEvent(d->wake);
        e = 0;
        break;
    case MCI_SEEK:
        e = cmd_seek(d, flags, (MCI_SEEK_PARMS *)parm);
        break;
    case MCI_STATUS:
        e = cmd_status(d, flags, (MCI_STATUS_PARMS *)parm);
        break;
    case MCI_SET:
        e = cmd_set(d, flags, (MCI_SET_PARMS *)parm);
        break;
    case MCI_GETDEVCAPS:
        e = cmd_devcaps(d, flags, (MCI_GETDEVCAPS_PARMS *)parm);
        break;
    case MCI_INFO:
        e = cmd_info(d, flags, (MCI_INFO_PARMSA *)parm);
        break;
    case MCI_BREAK:
    case MCI_CUE:
        e = 0;
        break;
    case MCI_RECORD:
    case MCI_SAVE:
        e = MCIERR_UNSUPPORTED_FUNCTION;
        break;
    default:
        e = MCIERR_UNRECOGNIZED_COMMAND;
        break;
    }
    if (!e)
        post_notify(cb, MCI_NOTIFY_SUCCESSFUL, id);
    return e;
}

MCIERROR WINAPI mciSendCommandA(MCIDEVICEID id, UINT msg, DWORD_PTR flags, DWORD_PTR parm)
{
    return dispatch(id, msg, (DWORD)flags, parm);
}

MCIERROR WINAPI mciSendCommandW(MCIDEVICEID id, UINT msg, DWORD_PTR flags, DWORD_PTR parm)
{
    if (msg == MCI_OPEN && parm) {
        MCI_OPEN_PARMSW *w = (MCI_OPEN_PARMSW *)parm;
        MCI_DGV_OPEN_PARMSA a;
        memset(&a, 0, sizeof a);
        if (flags & (MCI_DGV_OPEN_WS | MCI_DGV_OPEN_PARENT))
            a.dwStyle = ((MCI_DGV_OPEN_PARMSW *)parm)->dwStyle;
        if (flags & MCI_DGV_OPEN_PARENT)
            a.hWndParent = ((MCI_DGV_OPEN_PARMSW *)parm)->hWndParent;
        a.dwCallback = w->dwCallback;
        a.wDeviceID = 0;
        BOOL type_str = (flags & MCI_OPEN_TYPE) && !(flags & MCI_OPEN_TYPE_ID);
        a.lpstrDeviceType = type_str ? mm_w2a_dup(w->lpstrDeviceType) : (LPSTR)w->lpstrDeviceType;
        a.lpstrElementName = (flags & MCI_OPEN_ELEMENT) ? mm_w2a_dup(w->lpstrElementName) : NULL;
        a.lpstrAlias = (flags & MCI_OPEN_ALIAS) ? mm_w2a_dup(w->lpstrAlias) : NULL;
        MCIERROR e = dispatch(id, msg, (DWORD)flags, (DWORD_PTR)&a);
        w->wDeviceID = a.wDeviceID;
        if (type_str)
            mm_free((void *)a.lpstrDeviceType);
        mm_free((void *)a.lpstrElementName);
        mm_free((void *)a.lpstrAlias);
        return e;
    }
    if ((msg == MCI_INFO || msg == MCI_SYSINFO) && parm) {
        /* same layout for both: callback, return buffer, size */
        MCI_INFO_PARMSW *w = (MCI_INFO_PARMSW *)parm;
        char buf[512];
        MCI_SYSINFO_PARMSA a;
        memset(&a, 0, sizeof a);
        a.dwCallback = w->dwCallback;
        a.lpstrReturn = buf;
        a.dwRetSize = sizeof buf;
        if (msg == MCI_SYSINFO) {
            MCI_SYSINFO_PARMSW *sw = (MCI_SYSINFO_PARMSW *)parm;
            a.dwNumber = sw->dwNumber;
            a.wDeviceType = sw->wDeviceType;
        }
        MCIERROR e = dispatch(id, msg, (DWORD)flags, (DWORD_PTR)&a);
        if (e)
            return e;
        if (msg == MCI_SYSINFO && (flags & MCI_SYSINFO_QUANTITY)) {
            if (w->dwRetSize < 4)
                return MCIERR_PARAM_OVERFLOW;
            *(DWORD *)w->lpstrReturn = *(DWORD *)buf;
            return 0;
        }
        if (!w->lpstrReturn || strlen(buf) >= w->dwRetSize)
            return MCIERR_PARAM_OVERFLOW;
        mm_a2w(buf, w->lpstrReturn, w->dwRetSize);
        return 0;
    }
    return dispatch(id, msg, (DWORD)flags, parm);
}

MCIDEVICEID WINAPI mciGetDeviceIDA(LPCSTR name)
{
    setup();
    if (!name)
        return 0;
    if (!mm_stricmp(name, "all"))
        return MCI_ALL_DEVICE_ID;
    for (int i = 0; i < MAX_DEV; i++)
        if (devs[i].id && (!mm_stricmp(devs[i].alias, name) || !mm_stricmp(devs[i].element, name)))
            return devs[i].id;
    return 0;
}

MCIDEVICEID WINAPI mciGetDeviceIDW(LPCWSTR name)
{
    char a[MAX_PATH];
    mm_w2a(name, a, sizeof a);
    return name ? mciGetDeviceIDA(a) : 0;
}

MCIDEVICEID WINAPI mciGetDeviceIDFromElementIDA(DWORD elem, LPCSTR type) { return 0; }
MCIDEVICEID WINAPI mciGetDeviceIDFromElementIDW(DWORD elem, LPCWSTR type) { return 0; }
WINBOOL WINAPI mciSetYieldProc(MCIDEVICEID id, YIELDPROC proc, DWORD data) { return dev_get(id) != NULL; }
YIELDPROC WINAPI mciGetYieldProc(MCIDEVICEID id, LPDWORD data) { return NULL; }
HTASK WINAPI mciGetCreatorTask(MCIDEVICEID id) { return dev_get(id) ? (HTASK)(UINT_PTR)GetCurrentThreadId() : NULL; }

/* ------------------------------------------------------------------ error strings */
static const char *mci_error(MCIERROR e)
{
    switch (e) {
    case 0: return "The specified command was carried out.";
    case MCIERR_INVALID_DEVICE_ID: return "The device identifier is not valid; open the device first.";
    case MCIERR_UNRECOGNIZED_KEYWORD: return "A keyword in the command is not recognized.";
    case MCIERR_UNRECOGNIZED_COMMAND: return "The command is not recognized.";
    case MCIERR_HARDWARE: return "The device reported a hardware problem.";
    case MCIERR_INVALID_DEVICE_NAME: return "The device name is not known.";
    case MCIERR_OUT_OF_MEMORY: return "There is not enough memory for this command.";
    case MCIERR_DEVICE_OPEN: return "The device is already open.";
    case MCIERR_CANNOT_LOAD_DRIVER: return "The device driver could not be loaded.";
    case MCIERR_MISSING_COMMAND_STRING: return "No command was given.";
    case MCIERR_PARAM_OVERFLOW: return "The return string does not fit in the buffer.";
    case MCIERR_MISSING_STRING_ARGUMENT: return "A keyword needs a string argument.";
    case MCIERR_BAD_INTEGER: return "A number in the command is not valid.";
    case MCIERR_UNSUPPORTED_FUNCTION: return "The device cannot carry out this command.";
    case MCIERR_FILE_NOT_FOUND: return "The file cannot be found.";
    case MCIERR_DEVICE_NOT_READY: return "The device is not ready.";
    case MCIERR_INTERNAL: return "An internal error occurred.";
    case MCIERR_MISSING_PARAMETER: return "The command needs a parameter that is missing.";
    case MCIERR_OUTOFRANGE: return "A value is out of range.";
    case MCIERR_BAD_TIME_FORMAT: return "The time format is not supported by this device.";
    case MCIERR_DUPLICATE_ALIAS: return "The alias is already in use.";
    case MCIERR_EXTENSION_NOT_FOUND: return "No device is associated with this file extension.";
    case MCIERR_INVALID_FILE: return "The file is not in a format this device can play.";
    case MCIERR_NULL_PARAMETER_BLOCK: return "The parameter block is missing.";
    case MCIERR_DEVICE_NOT_INSTALLED: return "The device is not installed.";
    case MCIERR_WAVE_OUTPUTSUNSUITABLE: return "The wave output device cannot play this format.";
    case MCIERR_MISSING_DEVICE_NAME: return "No device name was given.";
    case MCIERR_NO_CLOSING_QUOTE: return "A closing quotation mark is missing.";
    }
    return NULL;
}

WINBOOL WINAPI mciGetErrorStringA(MCIERROR e, LPSTR s, UINT n)
{
    const char *t = mci_error(e);
    if (!s || !n)
        return FALSE;
    mm_strlcpy(s, t ? t : "Unknown MCI error.", n);
    return t != NULL;
}

WINBOOL WINAPI mciGetErrorStringW(MCIERROR e, LPWSTR s, UINT n)
{
    char a[160];
    BOOL r = mciGetErrorStringA(e, a, sizeof a);
    if (!s || !n)
        return FALSE;
    mm_a2w(a, s, n);
    return r;
}

/* ------------------------------------------------------------------ command strings */
#define MAXTOK 24

static int tokenize(const char *s, char tok[MAXTOK][MAX_PATH], MCIERROR *err)
{
    int n = 0;
    *err = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s)
            break;
        if (n == MAXTOK) {
            *err = MCIERR_PARSER_INTERNAL;
            return n;
        }
        int k = 0;
        if (*s == '"') {
            s++;
            while (*s && *s != '"')
                if (k < MAX_PATH - 1)
                    tok[n][k++] = *s++;
                else
                    s++;
            if (*s != '"') {
                *err = MCIERR_NO_CLOSING_QUOTE;
                return n;
            }
            s++;
        } else {
            while (*s && *s != ' ' && *s != '\t')
                if (k < MAX_PATH - 1)
                    tok[n][k++] = *s++;
                else
                    s++;
        }
        tok[n][k] = 0;
        n++;
    }
    return n;
}

static BOOL is(const char *a, const char *b) { return !mm_stricmp(a, b); }

static void mm_strlcat(char *d, const char *s, int n)
{
    int l = (int)strlen(d);
    if (l < n)
        mm_strlcpy(d + l, s, n - l);
}

static BOOL strchr_(const char *s, char c)
{
    for (; *s; s++)
        if (*s == c)
            return TRUE;
    return FALSE;
}



static BOOL number(const char *s, DWORD *v)
{
    DWORD r = 0;
    if (!*s)
        return FALSE;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return FALSE;
        r = r * 10 + (*s - '0');
    }
    *v = r;
    return TRUE;
}

static BOOL snumber(const char *s, LONG *v)
{
    DWORD u;
    if (*s == '-') {
        if (!number(s + 1, &u))
            return FALSE;
        *v = -(LONG)u;
        return TRUE;
    }
    if (!number(s, &u))
        return FALSE;
    *v = (LONG)u;
    return TRUE;
}

static MCIERROR ret_num(LPSTR out, UINT n, DWORD v)
{
    char b[16];
    rtl_snprintf(b, sizeof b, "%u", (unsigned)v);
    return out ? copy_text(out, n, b) : 0;
}

static MCIERROR ret_str(LPSTR out, UINT n, const char *s) { return out ? copy_text(out, n, s) : 0; }

MCIERROR WINAPI mciSendStringA(LPCSTR cmd, LPSTR ret, UINT retlen, HWND cb)
{
    setup();
    if (ret && retlen)
        ret[0] = 0;
    if (!cmd)
        return MCIERR_MISSING_COMMAND_STRING;
    static char tok[MAXTOK][MAX_PATH];     /* callers are serialised by mci_cs below */
    EnterCriticalSection(&mci_cs);
    MCIERROR err;
    int n = tokenize(cmd, tok, &err);
    LeaveCriticalSection(&mci_cs);
    if (err)
        return err;
    if (n < 1)
        return MCIERR_MISSING_COMMAND_STRING;
    if (n < 2)
        return MCIERR_MISSING_DEVICE_NAME;
    const char *verb = tok[0], *dev = tok[1];
    DWORD flags = 0;
    int i;
    /* notify/wait may appear anywhere after the device */
    for (i = 2; i < n; i++) {
        if (is(tok[i], "notify"))
            flags |= MCI_NOTIFY;
        else if (is(tok[i], "wait"))
            flags |= MCI_WAIT;
    }
    if (is(verb, "open")) {
        MCI_DGV_OPEN_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        char *type = NULL, *alias = NULL, *element = NULL;
        char buf[MAX_PATH];
        mm_strlcpy(buf, dev, sizeof buf);
        if (is(buf, "new")) {
            /* open new type waveaudio alias x */
        } else if (!strchr_(buf, '.') && !strchr_(buf, '\\') && !strchr_(buf, ':')) {
            type = buf;                     /* a device type (or "type!element") */
        } else {
            element = buf;
        }
        for (i = 2; i < n; i++) {
            if (is(tok[i], "type") && i + 1 < n)
                type = tok[++i];
            else if (is(tok[i], "alias") && i + 1 < n)
                alias = tok[++i];
            else if (is(tok[i], "shareable") || is(tok[i], "notify") || is(tok[i], "wait"))
                continue;
            else if (is(tok[i], "buffer") && i + 1 < n)
                i++;
            else if (is(tok[i], "parent") && i + 1 < n) {
                DWORD v;
                if (!number(tok[++i], &v))
                    return MCIERR_BAD_INTEGER;
                p.hWndParent = (HWND)(UINT_PTR)v;
                flags |= MCI_DGV_OPEN_PARENT;
            } else if (is(tok[i], "style") && i + 1 < n) {
                DWORD v;
                i++;
                if (is(tok[i], "child"))
                    v = WS_CHILD;
                else if (is(tok[i], "popup"))
                    v = WS_POPUP;
                else if (is(tok[i], "overlapped"))
                    v = WS_OVERLAPPED;
                else if (!number(tok[i], &v))
                    return MCIERR_BAD_INTEGER;
                p.dwStyle |= v;
                flags |= MCI_DGV_OPEN_WS;
            } else if (is(tok[i], "nostatic") || is(tok[i], "noshare") || is(tok[i], "exclusive"))
                continue;
            else
                return MCIERR_UNRECOGNIZED_KEYWORD;
        }
        if (type) {
            flags |= MCI_OPEN_TYPE;
            p.lpstrDeviceType = type;
        }
        if (element) {
            flags |= MCI_OPEN_ELEMENT;
            p.lpstrElementName = element;
        }
        if (alias) {
            flags |= MCI_OPEN_ALIAS;
            p.lpstrAlias = alias;
        }
        err = dispatch(0, MCI_OPEN, flags, (DWORD_PTR)&p);
        return err ? err : ret_num(ret, retlen, p.wDeviceID);
    }
    if (is(verb, "sysinfo")) {
        MCI_SYSINFO_PARMSA p;
        char buf[256];
        memset(&p, 0, sizeof p);
        p.lpstrReturn = buf;
        p.dwRetSize = sizeof buf;
        p.wDeviceType = is(dev, "all") ? 0 : type_from_name(dev);
        for (i = 2; i < n; i++) {
            if (is(tok[i], "quantity"))
                flags |= MCI_SYSINFO_QUANTITY;
            else if (is(tok[i], "open"))
                flags |= MCI_SYSINFO_OPEN;
            else if (is(tok[i], "name") && i + 1 < n && number(tok[i + 1], &p.dwNumber)) {
                flags |= MCI_SYSINFO_NAME;
                i++;
            }
        }
        err = dispatch(0, MCI_SYSINFO, flags, (DWORD_PTR)&p);
        if (err)
            return err;
        return (flags & MCI_SYSINFO_QUANTITY) ? ret_num(ret, retlen, *(DWORD *)buf) : ret_str(ret, retlen, buf);
    }
    MCIDEVICEID id = mciGetDeviceIDA(dev);
    if (!id)
        return is(verb, "close") && is(dev, "all") ? 0 : MCIERR_INVALID_DEVICE_NAME;
    MCIDEV *d = dev_get(id);
    if (d && d->cda && !is(verb, "close"))
        return mcicda_string(d->cda, id, tok, n, flags, ret, retlen, cb);
    if (is(verb, "close")) {
        MCI_GENERIC_PARMS p = { (DWORD_PTR)cb };
        return dispatch(id, MCI_CLOSE, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "play")) {
        MCI_PLAY_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            if (is(tok[i], "from") && i + 1 < n) {
                if (!number(tok[++i], &p.dwFrom))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_FROM;
            } else if (is(tok[i], "to") && i + 1 < n) {
                if (!number(tok[++i], &p.dwTo))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_TO;
            } else if (is(tok[i], "fullscreen")) {
                flags |= MCI_MCIAVI_PLAY_FULLSCREEN;
            } else if (is(tok[i], "window")) {
                flags |= MCI_MCIAVI_PLAY_WINDOW;
            } else if (is(tok[i], "repeat")) {
                flags |= MCI_DGV_PLAY_REPEAT;
            } else if (is(tok[i], "reverse")) {
                flags |= MCI_DGV_PLAY_REVERSE;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        return dispatch(id, MCI_PLAY, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "stop") || is(verb, "pause") || is(verb, "resume") || is(verb, "cue")) {
        MCI_GENERIC_PARMS p = { (DWORD_PTR)cb };
        UINT m = is(verb, "stop") ? MCI_STOP : is(verb, "pause") ? MCI_PAUSE : is(verb, "resume") ? MCI_RESUME : MCI_CUE;
        return dispatch(id, m, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "seek")) {
        MCI_SEEK_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            if (is(tok[i], "to") && i + 1 < n) {
                i++;
                if (is(tok[i], "start"))
                    flags |= MCI_SEEK_TO_START;
                else if (is(tok[i], "end"))
                    flags |= MCI_SEEK_TO_END;
                else if (number(tok[i], &p.dwTo))
                    flags |= MCI_TO;
                else
                    return MCIERR_BAD_INTEGER;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        return dispatch(id, MCI_SEEK, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "status")) {
        MCI_DGV_STATUS_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        flags |= MCI_STATUS_ITEM;
        /* the item is every word after the device except notify/wait and "track N" */
        char item[96] = "";
        for (i = 2; i < n; i++) {
            if (is(tok[i], "notify") || is(tok[i], "wait"))
                continue;
            if (is(tok[i], "track") && i + 1 < n && number(tok[i + 1], &p.dwTrack) && item[0]) {
                flags |= MCI_TRACK;
                i++;
                continue;
            }
            if (item[0])
                mm_strlcat(item, " ", sizeof item);
            mm_strlcat(item, tok[i], sizeof item);
        }
        enum { R_NUM, R_BOOL, R_MODE, R_FMT, R_ONOFF, R_TYPE };
        static const struct { const char *name; DWORD item, flag; BYTE kind; } items[] = {
            { "length", MCI_STATUS_LENGTH, 0, R_NUM },
            { "position", MCI_STATUS_POSITION, 0, R_NUM },
            { "start position", MCI_STATUS_POSITION, MCI_STATUS_START, R_NUM },
            { "mode", MCI_STATUS_MODE, 0, R_MODE },
            { "ready", MCI_STATUS_READY, 0, R_BOOL },
            { "time format", MCI_STATUS_TIME_FORMAT, 0, R_FMT },
            { "number of tracks", MCI_STATUS_NUMBER_OF_TRACKS, 0, R_NUM },
            { "current track", MCI_STATUS_CURRENT_TRACK, 0, R_NUM },
            { "media present", MCI_STATUS_MEDIA_PRESENT, 0, R_BOOL },
            { "channels", MCI_WAVE_STATUS_CHANNELS, 0, R_NUM },
            { "samplespersec", MCI_WAVE_STATUS_SAMPLESPERSEC, 0, R_NUM },
            { "bitspersample", MCI_WAVE_STATUS_BITSPERSAMPLE, 0, R_NUM },
            { "tempo", MCI_SEQ_STATUS_TEMPO, 0, R_NUM },
            { "frame rate", MCI_DGV_STATUS_FRAME_RATE, 0, R_NUM },
            { "nominal frame rate", MCI_DGV_STATUS_FRAME_RATE, MCI_DGV_STATUS_NOMINAL, R_NUM },
            { "window handle", MCI_DGV_STATUS_HWND, 0, R_NUM },
            { "speed", MCI_DGV_STATUS_SPEED, 0, R_NUM },
            { "audio", MCI_DGV_STATUS_AUDIO, 0, R_ONOFF },
            { "video", MCI_DGV_STATUS_VIDEO, 0, R_ONOFF },
            { "forward", MCI_DGV_STATUS_FORWARD, 0, R_BOOL },
            { "bitsperpel", MCI_DGV_STATUS_BITSPERPEL, 0, R_NUM },
            { "window visible", MCI_DGV_STATUS_WINDOW_VISIBLE, 0, R_BOOL },
            { "window minimized", MCI_DGV_STATUS_WINDOW_MINIMIZED, 0, R_BOOL },
            { "window maximized", MCI_DGV_STATUS_WINDOW_MAXIMIZED, 0, R_BOOL },
            { "volume", MCI_DGV_STATUS_VOLUME, 0, R_NUM },
            { "unsaved", MCI_DGV_STATUS_UNSAVED, 0, R_BOOL },
            { "pause mode", MCI_DGV_STATUS_PAUSE_MODE, 0, R_MODE },
            { "frames skipped", MCI_AVI_STATUS_FRAMES_SKIPPED, 0, R_NUM },
            { "audio breaks", MCI_AVI_STATUS_AUDIO_BREAKS, 0, R_NUM },
            { "play speed", MCI_AVI_STATUS_LAST_PLAY_SPEED, 0, R_NUM },
        };
        int k = -1;
        for (unsigned j = 0; j < sizeof items / sizeof items[0]; j++)
            if (is(item, items[j].name)) {
                k = j;
                break;
            }
        if (k < 0)
            return item[0] ? MCIERR_UNRECOGNIZED_KEYWORD : MCIERR_MISSING_PARAMETER;
        p.dwItem = items[k].item;
        flags |= items[k].flag;
        err = dispatch(id, MCI_STATUS, flags, (DWORD_PTR)&p);
        if (err)
            return err;
        DWORD r = p.dwReturn;
        switch (items[k].kind) {
        case R_MODE:
            r = LOWORD(r);                          /* drivers may return MAKEMCIRESOURCE(value, string id) */
            return ret_str(ret, retlen, r == MCI_MODE_PLAY ? "playing" : r == MCI_MODE_PAUSE ? "paused"
                                        : r == MCI_MODE_SEEK ? "seeking" : r == MCI_MODE_RECORD ? "recording"
                                        : r == MCI_MODE_NOT_READY ? "not ready" : r == MCI_MODE_OPEN ? "open"
                                        : "stopped");
        case R_BOOL:
            return ret_str(ret, retlen, LOWORD(r) ? "true" : "false");
        case R_ONOFF:
            return ret_str(ret, retlen, LOWORD(r) == MCI_ON ? "on" : "off");
        case R_FMT:
            r = LOWORD(r);
            return ret_str(ret, retlen, r == MCI_FORMAT_BYTES ? "bytes" : r == MCI_FORMAT_SAMPLES ? "samples"
                                        : r == MCI_FORMAT_FRAMES ? "frames" : r == MCI_FORMAT_HMS ? "hms"
                                        : r == MCI_FORMAT_MSF ? "msf" : r == MCI_FORMAT_TMSF ? "tmsf"
                                        : r == MCI_FORMAT_SMPTE_24 ? "smpte 24" : r == MCI_FORMAT_SMPTE_25 ? "smpte 25"
                                        : r == MCI_FORMAT_SMPTE_30 ? "smpte 30" : r == MCI_FORMAT_SMPTE_30DROP ? "smpte 30 drop"
                                        : "milliseconds");
        }
        return ret_num(ret, retlen, r);
    }
    if (is(verb, "set")) {
        MCI_DGV_SET_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            if (is(tok[i], "time") && i + 2 < n && is(tok[i + 1], "format")) {
                const char *f = tok[i + 2];
                i += 2;
                flags |= MCI_SET_TIME_FORMAT;
                if (is(f, "milliseconds") || is(f, "ms"))
                    p.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
                else if (is(f, "bytes"))
                    p.dwTimeFormat = MCI_FORMAT_BYTES;
                else if (is(f, "samples"))
                    p.dwTimeFormat = MCI_FORMAT_SAMPLES;
                else if (is(f, "frames"))
                    p.dwTimeFormat = MCI_FORMAT_FRAMES;
                else if (is(f, "hms"))
                    p.dwTimeFormat = MCI_FORMAT_HMS;
                else if (is(f, "msf"))
                    p.dwTimeFormat = MCI_FORMAT_MSF;
                else if (is(f, "tmsf"))
                    p.dwTimeFormat = MCI_FORMAT_TMSF;
                else
                    return MCIERR_BAD_TIME_FORMAT;
            } else if (is(tok[i], "door")) {
                return MCIERR_UNSUPPORTED_FUNCTION;
            } else if (is(tok[i], "audio") || is(tok[i], "video")) {
                /* set <dev> audio [all|left|right] on|off ; set <dev> video on|off */
                BOOL audio = is(tok[i], "audio");
                flags |= audio ? MCI_SET_AUDIO : MCI_SET_VIDEO;
                if (audio && i + 1 < n && (is(tok[i + 1], "all") || is(tok[i + 1], "left") || is(tok[i + 1], "right"))) {
                    i++;
                    p.dwAudio = is(tok[i], "left") ? MCI_SET_AUDIO_LEFT : is(tok[i], "right") ? MCI_SET_AUDIO_RIGHT
                                                                                            : MCI_SET_AUDIO_ALL;
                }
                if (i + 1 < n && is(tok[i + 1], "on"))
                    flags |= MCI_SET_ON, i++;
                else if (i + 1 < n && is(tok[i + 1], "off"))
                    flags |= MCI_SET_OFF, i++;
                else
                    return MCIERR_MISSING_PARAMETER;
            } else if (is(tok[i], "speed") && i + 1 < n) {
                if (!number(tok[++i], &p.dwSpeed))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_DGV_SET_SPEED;
            } else if (is(tok[i], "seek") && i + 2 < n && is(tok[i + 1], "exactly")) {
                i += 2;
                flags |= MCI_DGV_SET_SEEK_EXACTLY | (is(tok[i], "on") ? MCI_SET_ON : MCI_SET_OFF);
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        if (!d->drv && (flags & (MCI_SET_AUDIO | MCI_SET_VIDEO)))
            flags &= ~(MCI_SET_AUDIO | MCI_SET_VIDEO | MCI_SET_ON | MCI_SET_OFF);    /* accepted, no effect */
        return dispatch(id, MCI_SET, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "info")) {
        MCI_DGV_INFO_PARMSA p;
        char buf[MAX_PATH];
        memset(&p, 0, sizeof p);
        p.lpstrReturn = buf;
        p.dwRetSize = sizeof buf;
        buf[0] = 0;
        const char *w = n > 2 ? tok[2] : "", *w2 = n > 3 ? tok[3] : "";
        if (is(w, "product"))
            flags |= MCI_INFO_PRODUCT;
        else if (is(w, "file"))
            flags |= MCI_INFO_FILE;
        else if (is(w, "version"))
            flags |= MCI_INFO_VERSION;
        else if (is(w, "window") && is(w2, "text"))
            flags |= MCI_DGV_INFO_TEXT;
        else
            return MCIERR_UNRECOGNIZED_KEYWORD;
        err = dispatch(id, MCI_INFO, flags, (DWORD_PTR)&p);
        return err ? err : ret_str(ret, retlen, buf);
    }
    if (is(verb, "capability")) {
        MCI_GETDEVCAPS_PARMS p;
        memset(&p, 0, sizeof p);
        flags |= MCI_GETDEVCAPS_ITEM;
        const char *w = n > 2 ? tok[2] : "", *w2 = n > 3 ? tok[3] : "";
        if (is(w, "can") && is(w2, "play"))
            p.dwItem = MCI_GETDEVCAPS_CAN_PLAY;
        else if (is(w, "can") && is(w2, "record"))
            p.dwItem = MCI_GETDEVCAPS_CAN_RECORD;
        else if (is(w, "can") && is(w2, "eject"))
            p.dwItem = MCI_GETDEVCAPS_CAN_EJECT;
        else if (is(w, "can") && is(w2, "save"))
            p.dwItem = MCI_GETDEVCAPS_CAN_SAVE;
        else if (is(w, "has") && is(w2, "audio"))
            p.dwItem = MCI_GETDEVCAPS_HAS_AUDIO;
        else if (is(w, "has") && is(w2, "video"))
            p.dwItem = MCI_GETDEVCAPS_HAS_VIDEO;
        else if (is(w, "uses") && is(w2, "files"))
            p.dwItem = MCI_GETDEVCAPS_USES_FILES;
        else if (is(w, "compound") && is(w2, "device"))
            p.dwItem = MCI_GETDEVCAPS_COMPOUND_DEVICE;
        else if (is(w, "device") && is(w2, "type"))
            p.dwItem = MCI_GETDEVCAPS_DEVICE_TYPE;
        else if (is(w, "can") && is(w2, "stretch") && n > 4 && is(tok[4], "input"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_STR_IN;
        else if (is(w, "can") && is(w2, "stretch"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_STRETCH;
        else if (is(w, "can") && is(w2, "freeze"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_FREEZE;
        else if (is(w, "can") && is(w2, "lock"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_LOCK;
        else if (is(w, "can") && is(w2, "reverse"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_REVERSE;
        else if (is(w, "can") && is(w2, "test"))
            p.dwItem = MCI_DGV_GETDEVCAPS_CAN_TEST;
        else if (is(w, "has") && is(w2, "still"))
            p.dwItem = MCI_DGV_GETDEVCAPS_HAS_STILL;
        else if (is(w, "palettes"))
            p.dwItem = MCI_DGV_GETDEVCAPS_PALETTES;
        else if (is(w, "windows"))
            p.dwItem = MCI_DGV_GETDEVCAPS_MAX_WINDOWS;
        else if (is(w, "maximum") && is(w2, "play") && n > 4 && is(tok[4], "rate"))
            p.dwItem = MCI_DGV_GETDEVCAPS_MAXIMUM_RATE;
        else if (is(w, "minimum") && is(w2, "play") && n > 4 && is(tok[4], "rate"))
            p.dwItem = MCI_DGV_GETDEVCAPS_MINIMUM_RATE;
        else
            return MCIERR_UNRECOGNIZED_KEYWORD;
        err = dispatch(id, MCI_GETDEVCAPS, flags, (DWORD_PTR)&p);
        if (err)
            return err;
        if (p.dwItem == MCI_GETDEVCAPS_DEVICE_TYPE) {
            UINT t = LOWORD(p.dwReturn);
            return ret_str(ret, retlen, t == MCI_DEVTYPE_DIGITAL_VIDEO ? "digitalvideo" : name_of_type_id(t));
        }
        if (p.dwItem == MCI_DGV_GETDEVCAPS_PALETTES || p.dwItem == MCI_DGV_GETDEVCAPS_MAX_WINDOWS ||
            p.dwItem == MCI_DGV_GETDEVCAPS_MAXIMUM_RATE || p.dwItem == MCI_DGV_GETDEVCAPS_MINIMUM_RATE)
            return ret_num(ret, retlen, p.dwReturn);
        return ret_str(ret, retlen, LOWORD(p.dwReturn) ? "true" : "false");
    }
    if (is(verb, "window")) {
        /* window <dev> handle <hwnd> | state show/hide | text <caption> */
        MCI_ANIM_WINDOW_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            DWORD v;
            if (is(tok[i], "handle") && i + 1 < n) {
                i++;
                if (is(tok[i], "default"))
                    p.hWnd = NULL;
                else if (number(tok[i], &v))
                    p.hWnd = (HWND)(UINT_PTR)v;
                else
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_ANIM_WINDOW_HWND;
            } else if (is(tok[i], "state") && i + 1 < n) {
                i++;
                p.nCmdShow = is(tok[i], "hide") ? SW_HIDE : is(tok[i], "minimize") || is(tok[i], "iconic") ? SW_MINIMIZE
                             : is(tok[i], "maximize") || is(tok[i], "maximized") ? SW_MAXIMIZE
                             : is(tok[i], "restore") ? SW_RESTORE : is(tok[i], "normal") ? SW_SHOWNORMAL
                             : is(tok[i], "no") && i + 1 < n && is(tok[i + 1], "activate") ? (i++, SW_SHOWNA)
                             : is(tok[i], "minimized") ? SW_SHOWMINNOACTIVE : SW_SHOW;
                flags |= MCI_ANIM_WINDOW_STATE;
            } else if (is(tok[i], "text") && i + 1 < n) {
                p.lpstrText = tok[++i];
                flags |= MCI_ANIM_WINDOW_TEXT;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        return dispatch(id, MCI_WINDOW, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "put") || is(verb, "where")) {
        /* put <dev> destination|source [at x y w h]; where <dev> destination|source */
        MCI_ANIM_RECT_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        BOOL put = is(verb, "put");
        for (i = 2; i < n; i++) {
            if (is(tok[i], "destination"))
                flags |= put ? MCI_ANIM_PUT_DESTINATION : MCI_ANIM_WHERE_DESTINATION;
            else if (is(tok[i], "source"))
                flags |= put ? MCI_ANIM_PUT_SOURCE : MCI_ANIM_WHERE_SOURCE;
            else if (is(tok[i], "window"))
                flags |= put ? MCI_DGV_PUT_WINDOW : MCI_DGV_WHERE_WINDOW;
            else if (is(tok[i], "frame"))
                flags |= put ? MCI_DGV_PUT_FRAME : MCI_DGV_WHERE_FRAME;
            else if (is(tok[i], "video"))
                flags |= put ? MCI_DGV_PUT_VIDEO : MCI_DGV_WHERE_VIDEO;
            else if (is(tok[i], "client") && put)
                flags |= MCI_DGV_PUT_CLIENT;
            else if (is(tok[i], "max") && !put)
                flags |= MCI_DGV_WHERE_MAX;
            else if (is(tok[i], "at") && i + 4 < n) {
                LONG x, y, w, h;
                if (!snumber(tok[i + 1], &x) || !snumber(tok[i + 2], &y) || !snumber(tok[i + 3], &w) ||
                    !snumber(tok[i + 4], &h))
                    return MCIERR_BAD_INTEGER;
                p.rc.left = x;
                p.rc.top = y;
                p.rc.right = w;             /* MCI rectangles carry width and height */
                p.rc.bottom = h;
                flags |= MCI_ANIM_RECT;
                i += 4;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        err = dispatch(id, put ? MCI_PUT : MCI_WHERE, flags, (DWORD_PTR)&p);
        if (err || put)
            return err;
        char b[64];
        rtl_snprintf(b, sizeof b, "%d %d %d %d", (int)p.rc.left, (int)p.rc.top, (int)p.rc.right, (int)p.rc.bottom);
        return ret_str(ret, retlen, b);
    }
    if (is(verb, "update")) {
        /* update <dev> hdc <hdc> [at x y w h] [paint] */
        MCI_DGV_UPDATE_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            DWORD v;
            if (is(tok[i], "hdc") && i + 1 < n) {
                if (!number(tok[++i], &v))
                    return MCIERR_BAD_INTEGER;
                p.hDC = (HDC)(UINT_PTR)v;
                flags |= MCI_DGV_UPDATE_HDC;
            } else if (is(tok[i], "at") && i + 4 < n) {
                LONG x, y, w, h;
                if (!snumber(tok[i + 1], &x) || !snumber(tok[i + 2], &y) || !snumber(tok[i + 3], &w) ||
                    !snumber(tok[i + 4], &h))
                    return MCIERR_BAD_INTEGER;
                SetRect(&p.rc, x, y, w, h);
                flags |= MCI_DGV_RECT;
                i += 4;
            } else if (is(tok[i], "paint")) {
                flags |= MCI_DGV_UPDATE_PAINT;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        if (!d->drv)
            return MCIERR_UNSUPPORTED_FUNCTION;
        return dispatch(id, MCI_UPDATE, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "step")) {
        /* step <dev> [by <frames>] [reverse] */
        MCI_DGV_STEP_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            if (is(tok[i], "by") && i + 1 < n) {
                if (!number(tok[++i], &p.dwFrames))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_DGV_STEP_FRAMES;
            } else if (is(tok[i], "reverse")) {
                flags |= MCI_DGV_STEP_REVERSE;
            } else if (!is(tok[i], "notify") && !is(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        if (!d->drv)
            return MCIERR_UNSUPPORTED_FUNCTION;
        return dispatch(id, MCI_STEP, flags, (DWORD_PTR)&p);
    }
    if (is(verb, "realize") || is(verb, "configure") || is(verb, "signal")) {
        if (!d->drv)
            return MCIERR_UNSUPPORTED_FUNCTION;
        MCI_DGV_SIGNAL_PARMS p;                     /* the largest of the three */
        memset(&p, 0, sizeof p);
        p.dwCallback = (DWORD_PTR)cb;
        UINT m = is(verb, "realize") ? MCI_REALIZE : is(verb, "configure") ? MCI_CONFIGURE : MCI_SIGNAL;
        for (i = 2; i < n; i++) {
            if (m == MCI_REALIZE && is(tok[i], "background"))
                flags |= MCI_ANIM_REALIZE_BKGD;
            else if (m == MCI_REALIZE && is(tok[i], "normal"))
                flags |= MCI_ANIM_REALIZE_NORM;
            else if (m == MCI_SIGNAL && is(tok[i], "at") && i + 1 < n && number(tok[i + 1], &p.dwPosition))
                flags |= MCI_DGV_SIGNAL_AT, i++;
            else if (m == MCI_SIGNAL && is(tok[i], "every") && i + 1 < n && number(tok[i + 1], &p.dwPeriod))
                flags |= MCI_DGV_SIGNAL_EVERY, i++;
            else if (m == MCI_SIGNAL && is(tok[i], "uservalue") && i + 1 < n && number(tok[i + 1], &p.dwUserParm))
                flags |= MCI_DGV_SIGNAL_USERVAL, i++;
            else if (m == MCI_SIGNAL && is(tok[i], "cancel"))
                flags |= MCI_DGV_SIGNAL_CANCEL;
            else if (!is(tok[i], "notify") && !is(tok[i], "wait"))
                return MCIERR_UNRECOGNIZED_KEYWORD;
        }
        return dispatch(id, m, flags, (DWORD_PTR)&p);
    }
    return MCIERR_UNRECOGNIZED_COMMAND;
}

MCIERROR WINAPI mciSendStringW(LPCWSTR cmd, LPWSTR ret, UINT retlen, HWND cb)
{
    char *a = mm_w2a_dup(cmd);
    char buf[512];
    MCIERROR e = mciSendStringA(a, ret ? buf : NULL, ret ? MIN(retlen, (UINT)sizeof buf) : 0, cb);
    mm_free(a);
    if (ret && retlen)
        mm_a2w(e ? "" : buf, ret, retlen);
    return e;
}

WINBOOL WINAPI mciExecute(LPCSTR cmd) { return mciSendStringA(cmd, NULL, 0, NULL) == 0; }

/* ------------------------------------------------------------------ driver support */
DWORD_PTR APIENTRY mciGetDriverData(MCIDEVICEID id)
{
    MCIDEV *d = dev_get(id);
    return d ? d->drvdata : 0;
}

WINBOOL APIENTRY mciSetDriverData(MCIDEVICEID id, DWORD_PTR data)
{
    MCIDEV *d = dev_get(id);
    if (!d)
        return FALSE;
    d->drvdata = data;
    return TRUE;
}

UINT APIENTRY mciDriverYield(MCIDEVICEID id) { return 0; }

WINBOOL APIENTRY mciDriverNotify(HANDLE hwnd, MCIDEVICEID id, UINT status)
{
    return hwnd ? mm_post_message((HWND)hwnd, MM_MCINOTIFY, status, id) : FALSE;
}

/* no command tables are parsed here: the core commands are built in */
UINT APIENTRY mciLoadCommandResource(HANDLE inst, LPCWSTR name, UINT type) { return 1; }
WINBOOL APIENTRY mciFreeCommandResource(UINT table) { return TRUE; }
