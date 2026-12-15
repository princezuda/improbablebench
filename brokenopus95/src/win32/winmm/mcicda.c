/*
 * MCI "cdaudio": Red Book audio of any CD-ROM drive (ATAPI or a virtual
 * .cue/.bin disc), played by the kernel (SYS_CD_*): digitally through the
 * mixer, or on the drive's own audio output. mci.c routes every command for
 * a cdaudio device here, in both forms (mciSendCommand structures and
 * mciSendString words).
 *
 * Time formats: milliseconds and MSF are absolute disc addresses (the first
 * track normally starts at 00:02:00 = 2000 ms); TMSF is track + offset in
 * the track. "status length" is reported in MSF when the format is TMSF,
 * and, like Windows 95, the last track (and so the disc) is one frame
 * shorter than the TOC says.
 *
 * Also the auxiliary "CD Audio" device (aux id 1) for auxSetVolume.
 */
#include "winmm.h"
#include <mmddk.h>

typedef struct CDA {
    UINT id;
    u32 unit;                   /* drive letter, given to the kernel as the unit */
    DWORD timefmt;
    HWND notify;                /* pending play notification */
    u32 notify_done;            /* plays_done when that play started */
    u32 notify_req;
    HANDLE watcher;
    volatile BOOL quit;
    CRITICAL_SECTION cs;
    u32 saved_vol;
    BOOL muted;
} CDA;

#define FPS 75
#define ABS(lba) ((lba) + 150)          /* absolute Red Book frame of an LBA */

static int toc(CDA *c, struct inf_cdtrack *t, int max)
{
    int n = (int)SYSCALL(SYS_CD_TOC, c->unit, (u32)t, max);
    return n < 0 ? -1 : n;
}

static BOOL cd_status(CDA *c, struct inf_cdstatus *s)
{
    memset(s, 0, sizeof *s);
    return !SYSERR(SYSCALL(SYS_CD_STATUS, c->unit, (u32)s));
}

static u32 leadout(CDA *c)
{
    struct inf_cdinfo i;
    memset(&i, 0, sizeof i);
    i.size = sizeof i;
    if (SYSERR(SYSCALL(SYS_CD_INFO, c->unit, (u32)&i)))
        return 0;
    return i.leadout;
}

/* ------------------------------------------------------------------ time */
/* caller's value -> LBA */
static BOOL to_lba(CDA *c, DWORD v, u32 *lba)
{
    struct inf_cdtrack t[99];
    switch (c->timefmt) {
    case MCI_FORMAT_MILLISECONDS: {
        u32 f = (u32)((u64)v * FPS / 1000);
        *lba = f >= 150 ? f - 150 : 0;
        return TRUE;
    }
    case MCI_FORMAT_MSF: {
        u32 f = MCI_MSF_MINUTE(v) * 60 * FPS + MCI_MSF_SECOND(v) * FPS + MCI_MSF_FRAME(v);
        *lba = f >= 150 ? f - 150 : 0;
        return TRUE;
    }
    case MCI_FORMAT_TMSF: {
        int n = toc(c, t, 99);
        u32 tr = MCI_TMSF_TRACK(v);
        for (int i = 0; i < n; i++)
            if (t[i].number == tr) {
                *lba = t[i].start + MCI_TMSF_MINUTE(v) * 60 * FPS + MCI_TMSF_SECOND(v) * FPS + MCI_TMSF_FRAME(v);
                return TRUE;
            }
        /* "to <last track + 1>" means the end of the disc */
        if (n > 0 && tr == t[n - 1].number + 1u && !MCI_TMSF_MINUTE(v) && !MCI_TMSF_SECOND(v)) {
            *lba = leadout(c);
            return TRUE;
        }
        return FALSE;
    }
    }
    return FALSE;
}

/* LBA -> caller's format (positions) */
static DWORD from_lba(CDA *c, u32 lba)
{
    u32 f = ABS(lba);
    switch (c->timefmt) {
    case MCI_FORMAT_MSF:
        return MCI_MAKE_MSF(f / (60 * FPS), (f / FPS) % 60, f % FPS);
    case MCI_FORMAT_TMSF: {
        struct inf_cdtrack t[99];
        int n = toc(c, t, 99);
        for (int i = n - 1; i >= 0; i--)
            if (lba >= t[i].start) {
                u32 r = lba - t[i].start;
                return MCI_MAKE_TMSF(t[i].number, r / (60 * FPS), (r / FPS) % 60, r % FPS);
            }
        return MCI_MAKE_TMSF(n > 0 ? t[0].number : 1, 0, 0, 0);
    }
    default:
        return (DWORD)((u64)f * 1000 / FPS);
    }
}

/* a duration in frames -> caller's format (lengths: MSF for TMSF) */
static DWORD from_frames(CDA *c, u32 f)
{
    if (c->timefmt == MCI_FORMAT_MILLISECONDS)
        return (DWORD)((u64)f * 1000 / FPS);
    return MCI_MAKE_MSF(f / (60 * FPS), (f / FPS) % 60, f % FPS);
}

/* ------------------------------------------------------------------ notification */
static DWORD WINAPI watcher(LPVOID arg)
{
    CDA *c = arg;
    while (!c->quit) {
        Sleep(40);
        EnterCriticalSection(&c->cs);
        HWND h = c->notify;
        if (h) {
            struct inf_cdstatus s;
            if (cd_status(c, &s) && s.mode != CDS_PLAYING && s.mode != CDS_PAUSED) {
                BOOL ok = s.plays_done != c->notify_done && (s.flags & CDSF_COMPLETED);
                c->notify = NULL;
                LeaveCriticalSection(&c->cs);
                mm_post_message(h, MM_MCINOTIFY, ok ? MCI_NOTIFY_SUCCESSFUL : MCI_NOTIFY_FAILURE, c->id);
                continue;
            }
        }
        LeaveCriticalSection(&c->cs);
    }
    return 0;
}

static void drop_notify(CDA *c, UINT code)
{
    EnterCriticalSection(&c->cs);
    HWND h = c->notify;
    c->notify = NULL;
    LeaveCriticalSection(&c->cs);
    if (h)
        mm_post_message(h, MM_MCINOTIFY, code, c->id);
}

/* ------------------------------------------------------------------ open / close */
static int first_cd_letter(void)
{
    for (u32 u = 0; u < 16; u++) {
        struct inf_cdinfo i;
        memset(&i, 0, sizeof i);
        i.size = sizeof i;
        u32 r = SYSCALL(SYS_CD_INFO, u, (u32)&i);
        if ((int)r == -259)
            break;
        if (!SYSERR(r) && i.letter)
            return i.letter;
    }
    return 0;
}

MCIERROR mcicda_open(void **out, UINT id, const char *element)
{
    int letter = 0;
    if (element && element[0]) {
        char l = element[0];
        if (l >= 'a' && l <= 'z')
            l -= 32;
        if (l < 'A' || l > 'Z' || (element[1] && element[1] != ':'))
            return MCIERR_INVALID_FILE;
        letter = l;
        struct inf_cdinfo i;
        memset(&i, 0, sizeof i);
        i.size = sizeof i;
        if (SYSERR(SYSCALL(SYS_CD_INFO, (u32)letter, (u32)&i)))
            return MCIERR_INVALID_FILE;
    } else {
        letter = first_cd_letter();
    }
    if (!letter)
        return MCIERR_DEVICE_NOT_INSTALLED;
    CDA *c = mm_alloc(sizeof *c);
    if (!c)
        return MCIERR_OUT_OF_MEMORY;
    c->id = id;
    c->unit = (u32)letter;
    c->timefmt = MCI_FORMAT_MSF;
    InitializeCriticalSection(&c->cs);
    c->watcher = CreateThread(NULL, 0, watcher, c, 0, NULL);
    *out = c;
    return 0;
}

void mcicda_close(void *p)
{
    CDA *c = p;
    if (!c)
        return;
    drop_notify(c, MCI_NOTIFY_ABORTED);
    c->quit = TRUE;
    if (c->watcher) {
        WaitForSingleObject(c->watcher, 2000);
        CloseHandle(c->watcher);
    }
    DeleteCriticalSection(&c->cs);
    mm_free(c);
}

/* ------------------------------------------------------------------ commands */
static MCIERROR kerr(u32 r)
{
    if (!SYSERR(r))
        return 0;
    int e = -(int)r;
    if (e == 21 || e == 1110)
        return MCIERR_DEVICE_NOT_READY;
    if (e == 27)
        return MCIERR_OUTOFRANGE;
    if (e == 5)
        return MCIERR_HARDWARE;
    return MCIERR_HARDWARE;
}

static MCIERROR need_disc(CDA *c)
{
    struct inf_cdstatus s;
    if (!cd_status(c, &s))
        return MCIERR_DEVICE_NOT_READY;
    return s.mode == CDS_NO_DISC || s.mode == CDS_OPEN ? MCIERR_DEVICE_NOT_READY : 0;
}

static MCIERROR do_play(CDA *c, DWORD flags, MCI_PLAY_PARMS *p)
{
    MCIERROR e = need_disc(c);
    if (e)
        return e;
    struct inf_cdstatus s;
    cd_status(c, &s);
    u32 from = s.position, to = 0;
    if ((flags & MCI_FROM) && p && !to_lba(c, p->dwFrom, &from))
        return MCIERR_OUTOFRANGE;
    if ((flags & MCI_TO) && p && !to_lba(c, p->dwTo, &to))
        return MCIERR_OUTOFRANGE;
    u32 lo = leadout(c);
    if (from > lo || to > lo || ((flags & MCI_TO) && to <= from))
        return MCIERR_OUTOFRANGE;
    if (from >= lo)
        from = 0;
    drop_notify(c, MCI_NOTIFY_SUPERSEDED);
    u32 r = SYSCALL(SYS_CD_CONTROL, c->unit, CDC_PLAY, from, to);
    if (SYSERR(r))
        return (int)r == -1 ? MCIERR_HARDWARE : (-(int)r == 27 ? MCIERR_OUTOFRANGE : kerr(r));
    if (flags & MCI_WAIT) {
        for (int guard = 0; guard < 20 * 60 * 80; guard++) {    /* at most 80 minutes */
            Sleep(50);
            if (!cd_status(c, &s) || (s.mode != CDS_PLAYING && s.mode != CDS_PAUSED))
                break;
        }
        if ((flags & MCI_NOTIFY) && p)
            mm_post_message((HWND)p->dwCallback, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, c->id);
        return 0;
    }
    if ((flags & MCI_NOTIFY) && p) {
        cd_status(c, &s);
        EnterCriticalSection(&c->cs);
        c->notify = (HWND)p->dwCallback;
        c->notify_done = s.plays_done;
        LeaveCriticalSection(&c->cs);
    }
    return 0;
}

/* kind: 0 integer, 3 mm:ss:ff, 4 tt:mm:ss:ff, 1 boolean, 2 mode, 5 time format, 6 track type */
static MCIERROR do_status(CDA *c, DWORD flags, DWORD item, DWORD track, DWORD *val, int *kind)
{
    struct inf_cdstatus s;
    struct inf_cdtrack t[99];
    *kind = 0;
    cd_status(c, &s);
    BOOL disc = s.mode != CDS_NO_DISC && s.mode != CDS_OPEN;
    switch (item) {
    case MCI_STATUS_MODE:
        *kind = 2;
        *val = s.mode == CDS_PLAYING ? MCI_MODE_PLAY : s.mode == CDS_PAUSED ? MCI_MODE_PAUSE
               : s.mode == CDS_OPEN ? MCI_MODE_OPEN : s.mode == CDS_NO_DISC ? MCI_MODE_NOT_READY : MCI_MODE_STOP;
        return 0;
    case MCI_STATUS_MEDIA_PRESENT:
    case MCI_STATUS_READY:
        *kind = 1;
        *val = disc;
        return 0;
    case MCI_STATUS_TIME_FORMAT:
        *kind = 5;
        *val = c->timefmt;
        return 0;
    }
    if (!disc)
        return MCIERR_DEVICE_NOT_READY;
    int n = toc(c, t, 99);
    if (n <= 0)
        return MCIERR_DEVICE_NOT_READY;
    int ti = -1;
    if (flags & MCI_TRACK) {
        for (int i = 0; i < n; i++)
            if (t[i].number == track)
                ti = i;
        if (ti < 0)
            return MCIERR_OUTOFRANGE;
    }
    switch (item) {
    case MCI_STATUS_NUMBER_OF_TRACKS:
        *val = n;
        return 0;
    case MCI_STATUS_CURRENT_TRACK:
        *val = s.track ? s.track : t[0].number;
        return 0;
    case MCI_STATUS_LENGTH: {
        u32 f;
        if (ti >= 0)
            f = t[ti].length - (ti == n - 1 ? 1 : 0);
        else
            f = t[n - 1].start + t[n - 1].length - t[0].start - 1;
        *val = from_frames(c, f);
        *kind = c->timefmt == MCI_FORMAT_MILLISECONDS ? 0 : 3;
        return 0;
    }
    case MCI_STATUS_POSITION: {
        u32 lba = s.position;
        if (ti >= 0)
            lba = t[ti].start;
        else if (flags & MCI_STATUS_START)
            lba = t[0].start;
        *val = from_lba(c, lba);
        *kind = c->timefmt == MCI_FORMAT_TMSF ? 4 : c->timefmt == MCI_FORMAT_MSF ? 3 : 0;
        return 0;
    }
    case MCI_CDA_STATUS_TYPE_TRACK:
        if (ti < 0)
            return MCIERR_MISSING_PARAMETER;
        *kind = 6;
        *val = t[ti].is_data ? MCI_CDA_TRACK_OTHER : MCI_CDA_TRACK_AUDIO;
        return 0;
    }
    return MCIERR_UNSUPPORTED_FUNCTION;
}

static MCIERROR do_seek(CDA *c, DWORD flags, DWORD to)
{
    MCIERROR e = need_disc(c);
    if (e)
        return e;
    struct inf_cdtrack t[99];
    int n = toc(c, t, 99);
    u32 lba;
    if (flags & MCI_SEEK_TO_START)
        lba = n > 0 ? t[0].start : 0;
    else if (flags & MCI_SEEK_TO_END)
        lba = leadout(c);
    else if (flags & MCI_TO) {
        if (!to_lba(c, to, &lba))
            return MCIERR_OUTOFRANGE;
    } else
        return MCIERR_MISSING_PARAMETER;
    drop_notify(c, MCI_NOTIFY_ABORTED);
    return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_SEEK, lba));
}

static MCIERROR do_set(CDA *c, DWORD flags, MCI_SET_PARMS *p)
{
    if (flags & MCI_SET_DOOR_OPEN) {
        drop_notify(c, MCI_NOTIFY_ABORTED);
        return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_EJECT));
    }
    if (flags & MCI_SET_DOOR_CLOSED)
        return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_LOAD));
    if (flags & MCI_SET_TIME_FORMAT) {
        if (!p)
            return MCIERR_NULL_PARAMETER_BLOCK;
        DWORD f = p->dwTimeFormat;
        if (f != MCI_FORMAT_MILLISECONDS && f != MCI_FORMAT_MSF && f != MCI_FORMAT_TMSF)
            return MCIERR_BAD_TIME_FORMAT;
        c->timefmt = f;
    }
    if (flags & MCI_SET_AUDIO) {
        BOOL off = (flags & MCI_SET_OFF) != 0;
        struct inf_cdstatus s;
        cd_status(c, &s);
        if (off && !c->muted) {
            c->saved_vol = s.volume;
            c->muted = TRUE;
            SYSCALL(SYS_CD_CONTROL, c->unit, CDC_VOLUME, 0, 0);
        } else if (!off && c->muted) {
            c->muted = FALSE;
            SYSCALL(SYS_CD_CONTROL, c->unit, CDC_VOLUME, c->saved_vol & 0xFFFF, c->saved_vol >> 16);
        }
    }
    return 0;
}

static MCIERROR copy_out(LPSTR out, DWORD n, const char *s)
{
    if (!out || !n || strlen(s) >= n)
        return MCIERR_PARAM_OVERFLOW;
    mm_strlcpy(out, s, n);
    return 0;
}

static MCIERROR do_info(CDA *c, DWORD flags, LPSTR out, DWORD n)
{
    if (flags & MCI_INFO_PRODUCT)
        return copy_out(out, n, "Infinity CD Audio");
    struct inf_cdinfo i;
    memset(&i, 0, sizeof i);
    i.size = sizeof i;
    if (SYSERR(SYSCALL(SYS_CD_INFO, c->unit, (u32)&i)) || !(i.flags & CDI_MEDIA))
        return MCIERR_DEVICE_NOT_READY;
    char b[32];
    if (flags & MCI_INFO_MEDIA_IDENTITY) {
        rtl_snprintf(b, sizeof b, "%08x", i.disc_id);
        return copy_out(out, n, b);
    }
    if (flags & MCI_INFO_MEDIA_UPC)
        return i.upc[0] ? copy_out(out, n, i.upc) : MCIERR_NO_IDENTITY;
    return MCIERR_MISSING_PARAMETER;
}

static MCIERROR do_caps(CDA *c, DWORD item, DWORD *val)
{
    switch (item) {
    case MCI_GETDEVCAPS_CAN_PLAY:
    case MCI_GETDEVCAPS_HAS_AUDIO:
    case MCI_GETDEVCAPS_CAN_EJECT:
        *val = TRUE;
        return 0;
    case MCI_GETDEVCAPS_CAN_RECORD:
    case MCI_GETDEVCAPS_HAS_VIDEO:
    case MCI_GETDEVCAPS_USES_FILES:
    case MCI_GETDEVCAPS_COMPOUND_DEVICE:
    case MCI_GETDEVCAPS_CAN_SAVE:
        *val = FALSE;
        return 0;
    case MCI_GETDEVCAPS_DEVICE_TYPE:
        *val = MCI_DEVTYPE_CD_AUDIO;
        return 0;
    }
    return MCIERR_UNSUPPORTED_FUNCTION;
}

/* mciSendCommand form; completion notifications (except PLAY's) are posted by mci.c */
MCIERROR mcicda_command(void *p, UINT msg, DWORD flags, DWORD_PTR parm)
{
    CDA *c = p;
    switch (msg) {
    case MCI_PLAY:
        return do_play(c, flags, (MCI_PLAY_PARMS *)parm);
    case MCI_STOP:
        drop_notify(c, MCI_NOTIFY_ABORTED);
        return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_STOP));
    case MCI_PAUSE: {
        struct inf_cdstatus s;
        cd_status(c, &s);
        if (s.mode != CDS_PLAYING)
            return s.mode == CDS_PAUSED ? 0 : need_disc(c);
        return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_PAUSE));
    }
    case MCI_RESUME: {
        struct inf_cdstatus s;
        cd_status(c, &s);
        if (s.mode != CDS_PAUSED)
            return s.mode == CDS_PLAYING ? 0 : need_disc(c) ? need_disc(c) : MCIERR_NONAPPLICABLE_FUNCTION;
        return kerr(SYSCALL(SYS_CD_CONTROL, c->unit, CDC_RESUME));
    }
    case MCI_SEEK: {
        MCI_SEEK_PARMS *sp = (MCI_SEEK_PARMS *)parm;
        return do_seek(c, flags, sp ? sp->dwTo : 0);
    }
    case MCI_STATUS: {
        MCI_STATUS_PARMS *sp = (MCI_STATUS_PARMS *)parm;
        if (!sp)
            return MCIERR_NULL_PARAMETER_BLOCK;
        if (!(flags & MCI_STATUS_ITEM))
            return MCIERR_MISSING_PARAMETER;
        int kind;
        DWORD v = 0;
        MCIERROR e = do_status(c, flags, sp->dwItem, sp->dwTrack, &v, &kind);
        if (!e)
            sp->dwReturn = v;
        return e;
    }
    case MCI_SET:
        return do_set(c, flags, (MCI_SET_PARMS *)parm);
    case MCI_INFO: {
        MCI_INFO_PARMSA *ip = (MCI_INFO_PARMSA *)parm;
        if (!ip)
            return MCIERR_NULL_PARAMETER_BLOCK;
        return do_info(c, flags, ip->lpstrReturn, ip->dwRetSize);
    }
    case MCI_GETDEVCAPS: {
        MCI_GETDEVCAPS_PARMS *gp = (MCI_GETDEVCAPS_PARMS *)parm;
        if (!gp)
            return MCIERR_NULL_PARAMETER_BLOCK;
        if (!(flags & MCI_GETDEVCAPS_ITEM))
            return MCIERR_MISSING_PARAMETER;
        return do_caps(c, gp->dwItem, &gp->dwReturn);
    }
    case MCI_CUE:
    case MCI_BREAK:
        return 0;
    case MCI_RECORD:
    case MCI_SAVE:
    case MCI_LOAD:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
    return MCIERR_UNRECOGNIZED_COMMAND;
}

/* ------------------------------------------------------------------ strings */
static BOOL eq(const char *a, const char *b) { return !mm_stricmp(a, b); }

/* "2", "2:30", "01:02:03:04": colon separated fields packed low byte first */
static BOOL colon_number(const char *s, DWORD *v)
{
    DWORD r = 0, cur = 0;
    int field = 0;
    BOOL any = FALSE;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            cur = cur * 10 + (*s - '0');
            any = TRUE;
        } else if (*s == ':' || !*s) {
            if (!any || field > 3)
                return FALSE;
            if (field == 0 && !*s) {
                r = cur;            /* a plain number */
            } else {
                if (cur > 255)
                    return FALSE;
                r |= cur << (8 * field);
            }
            if (!*s)
                break;
            field++;
            cur = 0;
            any = FALSE;
        } else {
            return FALSE;
        }
    }
    *v = r;
    return TRUE;
}

static MCIERROR ret_s(LPSTR out, UINT n, const char *s) { return out ? copy_out(out, n, s) : 0; }

static MCIERROR ret_value(LPSTR out, UINT n, DWORD v, int kind, CDA *c)
{
    char b[32];
    switch (kind) {
    case 1:
        return ret_s(out, n, v ? "true" : "false");
    case 2:
        return ret_s(out, n, v == MCI_MODE_PLAY ? "playing" : v == MCI_MODE_PAUSE ? "paused" : v == MCI_MODE_OPEN ? "open"
                             : v == MCI_MODE_NOT_READY ? "not ready" : "stopped");
    case 3:
        rtl_snprintf(b, sizeof b, "%02u:%02u:%02u", (unsigned)(v & 0xFF), (unsigned)((v >> 8) & 0xFF),
                     (unsigned)((v >> 16) & 0xFF));
        return ret_s(out, n, b);
    case 4:
        rtl_snprintf(b, sizeof b, "%02u:%02u:%02u:%02u", (unsigned)(v & 0xFF), (unsigned)((v >> 8) & 0xFF),
                     (unsigned)((v >> 16) & 0xFF), (unsigned)(v >> 24));
        return ret_s(out, n, b);
    case 5:
        return ret_s(out, n, v == MCI_FORMAT_TMSF ? "tmsf" : v == MCI_FORMAT_MSF ? "msf" : "milliseconds");
    case 6:
        return ret_s(out, n, v == MCI_CDA_TRACK_AUDIO ? "audio" : "other");
    }
    rtl_snprintf(b, sizeof b, "%u", (unsigned)v);
    return ret_s(out, n, b);
}

MCIERROR mcicda_string(void *p, UINT id, char (*tok)[MAX_PATH], int n, DWORD flags, LPSTR ret, UINT retlen, HWND cb)
{
    CDA *c = p;
    const char *verb = tok[0];
    int i;
    MCIERROR e;
    if (eq(verb, "play")) {
        MCI_PLAY_PARMS pp;
        memset(&pp, 0, sizeof pp);
        pp.dwCallback = (DWORD_PTR)cb;
        for (i = 2; i < n; i++) {
            if (eq(tok[i], "from") && i + 1 < n) {
                if (!colon_number(tok[++i], &pp.dwFrom))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_FROM;
            } else if (eq(tok[i], "to") && i + 1 < n) {
                if (!colon_number(tok[++i], &pp.dwTo))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_TO;
            } else if (!eq(tok[i], "notify") && !eq(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        return do_play(c, flags, &pp);
    }
    if (eq(verb, "stop") || eq(verb, "pause") || eq(verb, "resume") || eq(verb, "cue")) {
        UINT m = eq(verb, "stop") ? MCI_STOP : eq(verb, "pause") ? MCI_PAUSE : eq(verb, "resume") ? MCI_RESUME : MCI_CUE;
        e = mcicda_command(c, m, flags, 0);
        if (!e && (flags & MCI_NOTIFY))
            mm_post_message(cb, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, id);
        return e;
    }
    if (eq(verb, "seek")) {
        DWORD to = 0;
        for (i = 2; i < n; i++) {
            if (eq(tok[i], "to") && i + 1 < n) {
                i++;
                if (eq(tok[i], "start"))
                    flags |= MCI_SEEK_TO_START;
                else if (eq(tok[i], "end"))
                    flags |= MCI_SEEK_TO_END;
                else if (colon_number(tok[i], &to))
                    flags |= MCI_TO;
                else
                    return MCIERR_BAD_INTEGER;
            } else if (!eq(tok[i], "notify") && !eq(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        e = do_seek(c, flags, to);
        if (!e && (flags & MCI_NOTIFY))
            mm_post_message(cb, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, id);
        return e;
    }
    if (eq(verb, "status")) {
        const char *w = n > 2 ? tok[2] : "", *w2 = n > 3 ? tok[3] : "";
        DWORD item, track = 0;
        int k = 3;
        if (eq(w, "length"))
            item = MCI_STATUS_LENGTH;
        else if (eq(w, "position"))
            item = MCI_STATUS_POSITION;
        else if (eq(w, "start") && eq(w2, "position")) {
            item = MCI_STATUS_POSITION;
            flags |= MCI_STATUS_START;
            k = 4;
        } else if (eq(w, "number") && eq(w2, "of") && n > 4 && eq(tok[4], "tracks")) {
            item = MCI_STATUS_NUMBER_OF_TRACKS;
            k = 5;
        } else if (eq(w, "current") && eq(w2, "track")) {
            item = MCI_STATUS_CURRENT_TRACK;
            k = 4;
        } else if (eq(w, "mode"))
            item = MCI_STATUS_MODE;
        else if (eq(w, "media") && eq(w2, "present")) {
            item = MCI_STATUS_MEDIA_PRESENT;
            k = 4;
        } else if (eq(w, "ready"))
            item = MCI_STATUS_READY;
        else if (eq(w, "time") && eq(w2, "format")) {
            item = MCI_STATUS_TIME_FORMAT;
            k = 4;
        } else if (eq(w, "type"))
            item = MCI_CDA_STATUS_TYPE_TRACK;
        else
            return MCIERR_UNRECOGNIZED_KEYWORD;
        for (i = k; i < n; i++) {
            if (eq(tok[i], "track") && i + 1 < n) {
                if (!colon_number(tok[++i], &track))
                    return MCIERR_BAD_INTEGER;
                flags |= MCI_TRACK;
            } else if (!eq(tok[i], "notify") && !eq(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        DWORD v;
        int kind;
        e = do_status(c, flags, item, track, &v, &kind);
        if (e)
            return e;
        if (flags & MCI_NOTIFY)
            mm_post_message(cb, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, id);
        return ret_value(ret, retlen, v, kind, c);
    }
    if (eq(verb, "set")) {
        MCI_SET_PARMS sp;
        memset(&sp, 0, sizeof sp);
        for (i = 2; i < n; i++) {
            if (eq(tok[i], "time") && i + 2 < n && eq(tok[i + 1], "format")) {
                const char *f = tok[i + 2];
                i += 2;
                flags |= MCI_SET_TIME_FORMAT;
                if (eq(f, "milliseconds") || eq(f, "ms"))
                    sp.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
                else if (eq(f, "msf"))
                    sp.dwTimeFormat = MCI_FORMAT_MSF;
                else if (eq(f, "tmsf"))
                    sp.dwTimeFormat = MCI_FORMAT_TMSF;
                else
                    return MCIERR_BAD_TIME_FORMAT;
            } else if (eq(tok[i], "door") && i + 1 < n) {
                i++;
                if (eq(tok[i], "open"))
                    flags |= MCI_SET_DOOR_OPEN;
                else if (eq(tok[i], "closed"))
                    flags |= MCI_SET_DOOR_CLOSED;
                else
                    return MCIERR_UNRECOGNIZED_KEYWORD;
            } else if (eq(tok[i], "audio")) {
                flags |= MCI_SET_AUDIO;
                for (i++; i < n; i++)
                    if (eq(tok[i], "off"))
                        flags |= MCI_SET_OFF;
                    else if (eq(tok[i], "on"))
                        flags |= MCI_SET_ON;
            } else if (!eq(tok[i], "notify") && !eq(tok[i], "wait")) {
                return MCIERR_UNRECOGNIZED_KEYWORD;
            }
        }
        e = do_set(c, flags, &sp);
        if (!e && (flags & MCI_NOTIFY))
            mm_post_message(cb, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, id);
        return e;
    }
    if (eq(verb, "info")) {
        const char *w = n > 2 ? tok[2] : "";
        char b[64];
        DWORD f = eq(w, "product") ? MCI_INFO_PRODUCT : eq(w, "identity") ? MCI_INFO_MEDIA_IDENTITY
                  : eq(w, "upc") ? MCI_INFO_MEDIA_UPC : 0;
        if (!f)
            return MCIERR_UNRECOGNIZED_KEYWORD;
        e = do_info(c, f, b, sizeof b);
        return e ? e : ret_s(ret, retlen, b);
    }
    if (eq(verb, "capability")) {
        const char *w = n > 2 ? tok[2] : "", *w2 = n > 3 ? tok[3] : "";
        DWORD item;
        if (eq(w, "can") && eq(w2, "play")) item = MCI_GETDEVCAPS_CAN_PLAY;
        else if (eq(w, "can") && eq(w2, "record")) item = MCI_GETDEVCAPS_CAN_RECORD;
        else if (eq(w, "can") && eq(w2, "eject")) item = MCI_GETDEVCAPS_CAN_EJECT;
        else if (eq(w, "can") && eq(w2, "save")) item = MCI_GETDEVCAPS_CAN_SAVE;
        else if (eq(w, "has") && eq(w2, "audio")) item = MCI_GETDEVCAPS_HAS_AUDIO;
        else if (eq(w, "has") && eq(w2, "video")) item = MCI_GETDEVCAPS_HAS_VIDEO;
        else if (eq(w, "uses") && eq(w2, "files")) item = MCI_GETDEVCAPS_USES_FILES;
        else if (eq(w, "compound") && eq(w2, "device")) item = MCI_GETDEVCAPS_COMPOUND_DEVICE;
        else if (eq(w, "device") && eq(w2, "type")) {
            return ret_s(ret, retlen, "cdaudio");
        } else
            return MCIERR_UNRECOGNIZED_KEYWORD;
        DWORD v;
        e = do_caps(c, item, &v);
        return e ? e : ret_s(ret, retlen, v ? "true" : "false");
    }
    return MCIERR_UNRECOGNIZED_COMMAND;
}

/* ------------------------------------------------------------------ aux "CD Audio" */
int mm_cd_letter(void) { return first_cd_letter(); }

MMRESULT mm_cd_aux_volume(BOOL set, DWORD *vol)
{
    int l = first_cd_letter();
    if (!l)
        return MMSYSERR_BADDEVICEID;
    if (set)
        return SYSERR(SYSCALL(SYS_CD_CONTROL, (u32)l, CDC_VOLUME, *vol & 0xFFFF, *vol >> 16)) ? MMSYSERR_ERROR : 0;
    struct inf_cdstatus s;
    memset(&s, 0, sizeof s);
    if (SYSERR(SYSCALL(SYS_CD_STATUS, (u32)l, (u32)&s)))
        return MMSYSERR_ERROR;
    *vol = s.volume;
    return 0;
}
