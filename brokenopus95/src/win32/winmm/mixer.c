/*
 * Audio mixer API: one mixer ("Infinity Mixer") with one destination line,
 * the speakers, carrying a master volume control and a mute switch. Both
 * act on the kernel's master volume, so they affect every sound source.
 */
#include "winmm.h"

#define MX_MAGIC 0x5849584Du    /* "MIXX" */
#define LINE_ID  0xFFFF0000u
#define CTL_VOLUME 1
#define CTL_MUTE   2

typedef struct MIXDEV {
    DWORD magic;
    struct MIXDEV *next;
    DWORD flags;
    DWORD_PTR cb, inst;
} MIXDEV;

static MIXDEV *mx_list;
static BOOL muted;
static DWORD saved_volume;          /* master volume while muted */

static MIXDEV *mx_get(HANDLE h)
{
    if (!h)
        return NULL;
    mm_lock();
    MIXDEV *m = mx_list;
    while (m && (HANDLE)m != h)
        m = m->next;
    mm_unlock();
    return m;
}

/* any object naming the one mixer: its id, a mixer handle, a wave/midi/aux id or handle */
static BOOL valid_object(HMIXEROBJ obj, DWORD flags)
{
    DWORD kind = flags & 0xF0000000;
    if (kind == MIXER_OBJECTF_HMIXER)
        return mx_get((HANDLE)obj) != NULL;
    if (kind == MIXER_OBJECTF_MIXER || kind == MIXER_OBJECTF_WAVEOUT || kind == MIXER_OBJECTF_MIDIOUT ||
        kind == MIXER_OBJECTF_AUX)
        return (UINT_PTR)obj == 0;
    if (kind == MIXER_OBJECTF_HWAVEOUT || kind == MIXER_OBJECTF_HMIDIOUT)
        return obj != NULL;
    return FALSE;                   /* wave/MIDI input: there are none */
}

static DWORD current_volume(void) { return muted ? saved_volume : ks_master(); }

static void notify_change(DWORD ctl)
{
    mm_lock();
    for (MIXDEV *m = mx_list; m; m = m->next)
        if ((m->flags & CALLBACK_TYPEMASK) == CALLBACK_WINDOW && m->cb)
            mm_post_message((HWND)m->cb, MM_MIXM_CONTROL_CHANGE, (WPARAM)m, ctl);
    mm_unlock();
}

UINT WINAPI mixerGetNumDevs(void) { return 1; }

MMRESULT WINAPI mixerGetDevCapsA(UINT_PTR id, LPMIXERCAPSA caps, UINT size)
{
    if (id != 0 && !mx_get((HANDLE)id))
        return MMSYSERR_BADDEVICEID;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    MIXERCAPSA c;
    memset(&c, 0, sizeof c);
    c.wMid = MM_MICROSOFT;
    c.wPid = 1;
    c.vDriverVersion = 0x0400;
    mm_strlcpy(c.szPname, "Infinity Mixer", sizeof c.szPname);
    c.cDestinations = 1;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerGetDevCapsW(UINT_PTR id, LPMIXERCAPSW caps, UINT size)
{
    MIXERCAPSA a;
    MMRESULT r = mixerGetDevCapsA(id, &a, sizeof a);
    if (r)
        return r;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    MIXERCAPSW c;
    memset(&c, 0, sizeof c);
    c.wMid = a.wMid;
    c.wPid = a.wPid;
    c.vDriverVersion = a.vDriverVersion;
    mm_a2w(a.szPname, c.szPname, MAXPNAMELEN);
    c.cDestinations = a.cDestinations;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerOpen(LPHMIXER ph, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    if (!ph)
        return MMSYSERR_INVALPARAM;
    if (!valid_object((HMIXEROBJ)(UINT_PTR)id, flags & 0xF0000000))
        return MMSYSERR_BADDEVICEID;
    DWORD ct = flags & CALLBACK_TYPEMASK;
    if (ct != CALLBACK_NULL && ct != CALLBACK_WINDOW)
        return MMSYSERR_INVALFLAG;
    MIXDEV *m = mm_alloc(sizeof *m);
    if (!m)
        return MMSYSERR_NOMEM;
    m->magic = MX_MAGIC;
    m->flags = flags;
    m->cb = cb;
    m->inst = inst;
    mm_lock();
    m->next = mx_list;
    mx_list = m;
    mm_unlock();
    *ph = (HMIXER)m;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerClose(HMIXER h)
{
    MIXDEV *m = mx_get(h);
    if (!m)
        return MMSYSERR_INVALHANDLE;
    mm_lock();
    for (MIXDEV **pp = &mx_list; *pp; pp = &(*pp)->next)
        if (*pp == m) {
            *pp = m->next;
            break;
        }
    mm_unlock();
    mm_free(m);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerGetID(HMIXEROBJ obj, UINT *id, DWORD flags)
{
    if (!id)
        return MMSYSERR_INVALPARAM;
    if (!valid_object(obj, flags))
        return MMSYSERR_NODRIVER;
    *id = 0;
    return MMSYSERR_NOERROR;
}

DWORD WINAPI mixerMessage(HMIXER h, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    return mx_get(h) || (UINT_PTR)h == 0 ? MMSYSERR_NOTSUPPORTED : MMSYSERR_INVALHANDLE;
}

/* ------------------------------------------------------------------ lines */
static void fill_line(MIXERLINEA *l)
{
    DWORD cb = l->cbStruct;
    memset(l, 0, sizeof *l);
    l->cbStruct = cb;
    l->dwDestination = 0;
    l->dwLineID = LINE_ID;
    l->fdwLine = MIXERLINE_LINEF_ACTIVE;
    l->dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
    l->cChannels = 2;
    l->cConnections = 0;
    l->cControls = 2;
    mm_strlcpy(l->szShortName, "Master", sizeof l->szShortName);
    mm_strlcpy(l->szName, "Master Volume", sizeof l->szName);
    l->Target.dwType = MIXERLINE_TARGETTYPE_WAVEOUT;
    l->Target.dwDeviceID = 0;
    l->Target.wMid = MM_MICROSOFT;
    l->Target.wPid = MM_WAVE_MAPPER;
    l->Target.vDriverVersion = 0x0400;
    mm_strlcpy(l->Target.szPname, "Infinity Wave Output", sizeof l->Target.szPname);
}

MMRESULT WINAPI mixerGetLineInfoA(HMIXEROBJ obj, LPMIXERLINEA l, DWORD flags)
{
    if (!l || l->cbStruct < sizeof(MIXERLINEA))
        return MMSYSERR_INVALPARAM;
    if (!valid_object(obj, flags))
        return MMSYSERR_INVALHANDLE;
    switch (flags & MIXER_GETLINEINFOF_QUERYMASK) {
    case MIXER_GETLINEINFOF_DESTINATION:
        if (l->dwDestination != 0)
            return MIXERR_INVALLINE;
        break;
    case MIXER_GETLINEINFOF_SOURCE:
        return MIXERR_INVALLINE;        /* the destination has no source lines */
    case MIXER_GETLINEINFOF_LINEID:
        if (l->dwLineID != LINE_ID)
            return MIXERR_INVALLINE;
        break;
    case MIXER_GETLINEINFOF_COMPONENTTYPE:
        if (l->dwComponentType != MIXERLINE_COMPONENTTYPE_DST_SPEAKERS)
            return MIXERR_INVALLINE;
        break;
    case MIXER_GETLINEINFOF_TARGETTYPE:
        if (l->Target.dwType != MIXERLINE_TARGETTYPE_WAVEOUT)
            return MIXERR_INVALLINE;
        break;
    default:
        return MMSYSERR_INVALFLAG;
    }
    fill_line(l);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerGetLineInfoW(HMIXEROBJ obj, LPMIXERLINEW l, DWORD flags)
{
    if (!l || l->cbStruct < sizeof(MIXERLINEW))
        return MMSYSERR_INVALPARAM;
    MIXERLINEA a;
    memset(&a, 0, sizeof a);
    a.cbStruct = sizeof a;
    a.dwDestination = l->dwDestination;
    a.dwSource = l->dwSource;
    a.dwLineID = l->dwLineID;
    a.dwComponentType = l->dwComponentType;
    a.Target.dwType = l->Target.dwType;
    MMRESULT r = mixerGetLineInfoA(obj, &a, flags);
    if (r)
        return r;
    DWORD cb = l->cbStruct;
    memset(l, 0, sizeof *l);
    l->cbStruct = cb;
    l->dwDestination = a.dwDestination;
    l->dwSource = a.dwSource;
    l->dwLineID = a.dwLineID;
    l->fdwLine = a.fdwLine;
    l->dwComponentType = a.dwComponentType;
    l->cChannels = a.cChannels;
    l->cConnections = a.cConnections;
    l->cControls = a.cControls;
    mm_a2w(a.szShortName, l->szShortName, MIXER_SHORT_NAME_CHARS);
    mm_a2w(a.szName, l->szName, MIXER_LONG_NAME_CHARS);
    l->Target.dwType = a.Target.dwType;
    l->Target.dwDeviceID = a.Target.dwDeviceID;
    l->Target.wMid = a.Target.wMid;
    l->Target.wPid = a.Target.wPid;
    l->Target.vDriverVersion = a.Target.vDriverVersion;
    mm_a2w(a.Target.szPname, l->Target.szPname, MAXPNAMELEN);
    return MMSYSERR_NOERROR;
}

/* ------------------------------------------------------------------ controls */
static void fill_control(MIXERCONTROLA *c, DWORD id)
{
    memset(c, 0, sizeof *c);
    c->cbStruct = sizeof *c;
    c->dwControlID = id;
    if (id == CTL_VOLUME) {
        c->dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        mm_strlcpy(c->szShortName, "Volume", sizeof c->szShortName);
        mm_strlcpy(c->szName, "Master Volume", sizeof c->szName);
        c->Bounds.dwMinimum = 0;
        c->Bounds.dwMaximum = 0xFFFF;
        c->Metrics.cSteps = 32;
    } else {
        c->dwControlType = MIXERCONTROL_CONTROLTYPE_MUTE;
        c->fdwControl = MIXERCONTROL_CONTROLF_UNIFORM;
        mm_strlcpy(c->szShortName, "Mute", sizeof c->szShortName);
        mm_strlcpy(c->szName, "Master Mute", sizeof c->szName);
        c->Bounds.dwMinimum = 0;
        c->Bounds.dwMaximum = 1;
    }
}

static MMRESULT line_controls(HMIXEROBJ obj, MIXERLINECONTROLSA *lc, DWORD flags, MIXERCONTROLA *out, int *count)
{
    if (!lc || lc->cbStruct < sizeof(MIXERLINECONTROLSA) || lc->cbmxctrl < sizeof(MIXERCONTROLA) - 0 ||
        !lc->pamxctrl)
        return MMSYSERR_INVALPARAM;
    if (!valid_object(obj, flags))
        return MMSYSERR_INVALHANDLE;
    switch (flags & MIXER_GETLINECONTROLSF_QUERYMASK) {
    case MIXER_GETLINECONTROLSF_ALL:
        if (lc->dwLineID != LINE_ID)
            return MIXERR_INVALLINE;
        if (lc->cControls != 2)
            return MMSYSERR_INVALPARAM;
        fill_control(&out[0], CTL_VOLUME);
        fill_control(&out[1], CTL_MUTE);
        *count = 2;
        return MMSYSERR_NOERROR;
    case MIXER_GETLINECONTROLSF_ONEBYID:
        if (lc->dwControlID != CTL_VOLUME && lc->dwControlID != CTL_MUTE)
            return MIXERR_INVALCONTROL;
        fill_control(&out[0], lc->dwControlID);
        lc->dwLineID = LINE_ID;
        *count = 1;
        return MMSYSERR_NOERROR;
    case MIXER_GETLINECONTROLSF_ONEBYTYPE:
        if (lc->dwLineID != LINE_ID)
            return MIXERR_INVALLINE;
        if (lc->dwControlType == MIXERCONTROL_CONTROLTYPE_VOLUME)
            fill_control(&out[0], CTL_VOLUME);
        else if (lc->dwControlType == MIXERCONTROL_CONTROLTYPE_MUTE)
            fill_control(&out[0], CTL_MUTE);
        else
            return MIXERR_INVALCONTROL;
        *count = 1;
        return MMSYSERR_NOERROR;
    }
    return MMSYSERR_INVALFLAG;
}

MMRESULT WINAPI mixerGetLineControlsA(HMIXEROBJ obj, LPMIXERLINECONTROLSA lc, DWORD flags)
{
    MIXERCONTROLA c[2];
    int n = 0;
    MMRESULT r = line_controls(obj, lc, flags, c, &n);
    if (r)
        return r;
    for (int i = 0; i < n; i++)
        memcpy((BYTE *)lc->pamxctrl + i * lc->cbmxctrl, &c[i], sizeof c[i]);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerGetLineControlsW(HMIXEROBJ obj, LPMIXERLINECONTROLSW lc, DWORD flags)
{
    if (!lc || lc->cbStruct < sizeof(MIXERLINECONTROLSW) || lc->cbmxctrl < sizeof(MIXERCONTROLW) || !lc->pamxctrl)
        return MMSYSERR_INVALPARAM;
    MIXERLINECONTROLSA a;
    MIXERCONTROLA tmp[2];
    memset(&a, 0, sizeof a);
    a.cbStruct = sizeof a;
    a.dwLineID = lc->dwLineID;
    a.dwControlID = lc->dwControlID;
    a.cControls = lc->cControls;
    a.cbmxctrl = sizeof(MIXERCONTROLA);
    a.pamxctrl = tmp;
    MIXERCONTROLA c[2];
    int n = 0;
    MMRESULT r = line_controls(obj, &a, flags, c, &n);
    if (r)
        return r;
    lc->dwLineID = a.dwLineID;
    for (int i = 0; i < n; i++) {
        MIXERCONTROLW w;
        memset(&w, 0, sizeof w);
        w.cbStruct = sizeof w;
        w.dwControlID = c[i].dwControlID;
        w.dwControlType = c[i].dwControlType;
        w.fdwControl = c[i].fdwControl;
        w.cMultipleItems = c[i].cMultipleItems;
        mm_a2w(c[i].szShortName, w.szShortName, MIXER_SHORT_NAME_CHARS);
        mm_a2w(c[i].szName, w.szName, MIXER_LONG_NAME_CHARS);
        memcpy(&w.Bounds, &c[i].Bounds, sizeof w.Bounds);
        memcpy(&w.Metrics, &c[i].Metrics, sizeof w.Metrics);
        memcpy((BYTE *)lc->pamxctrl + i * lc->cbmxctrl, &w, sizeof w);
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI mixerGetControlDetailsA(HMIXEROBJ obj, LPMIXERCONTROLDETAILS d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof(MIXERCONTROLDETAILS) || !d->paDetails)
        return MMSYSERR_INVALPARAM;
    if (!valid_object(obj, flags))
        return MMSYSERR_INVALHANDLE;
    if ((flags & MIXER_GETCONTROLDETAILSF_QUERYMASK) != MIXER_GETCONTROLDETAILSF_VALUE)
        return MMSYSERR_NOTSUPPORTED;       /* no multiple-item controls, so no list text */
    DWORD ch = d->cChannels ? d->cChannels : 1;
    if (d->dwControlID == CTL_VOLUME) {
        if (ch > 2 || d->cbDetails < sizeof(MIXERCONTROLDETAILS_UNSIGNED))
            return MMSYSERR_INVALPARAM;
        DWORD v = current_volume();
        MIXERCONTROLDETAILS_UNSIGNED *u = d->paDetails;
        if (ch == 1) {
            u[0].dwValue = MAX(v & 0xFFFF, v >> 16);
        } else {
            u[0].dwValue = v & 0xFFFF;
            ((MIXERCONTROLDETAILS_UNSIGNED *)((BYTE *)u + d->cbDetails))->dwValue = v >> 16;
        }
        return MMSYSERR_NOERROR;
    }
    if (d->dwControlID == CTL_MUTE) {
        if (d->cbDetails < sizeof(MIXERCONTROLDETAILS_BOOLEAN))
            return MMSYSERR_INVALPARAM;
        for (DWORD i = 0; i < ch; i++)
            ((MIXERCONTROLDETAILS_BOOLEAN *)((BYTE *)d->paDetails + i * d->cbDetails))->fValue = muted;
        return MMSYSERR_NOERROR;
    }
    return MIXERR_INVALCONTROL;
}

MMRESULT WINAPI mixerGetControlDetailsW(HMIXEROBJ obj, LPMIXERCONTROLDETAILS d, DWORD flags)
{
    return mixerGetControlDetailsA(obj, d, flags);
}

MMRESULT WINAPI mixerSetControlDetails(HMIXEROBJ obj, LPMIXERCONTROLDETAILS d, DWORD flags)
{
    if (!d || d->cbStruct < sizeof(MIXERCONTROLDETAILS) || !d->paDetails)
        return MMSYSERR_INVALPARAM;
    if (!valid_object(obj, flags))
        return MMSYSERR_INVALHANDLE;
    if ((flags & MIXER_SETCONTROLDETAILSF_QUERYMASK) != MIXER_SETCONTROLDETAILSF_VALUE)
        return MMSYSERR_NOTSUPPORTED;
    DWORD ch = d->cChannels ? d->cChannels : 1;
    if (d->dwControlID == CTL_VOLUME) {
        if (ch > 2 || d->cbDetails < sizeof(MIXERCONTROLDETAILS_UNSIGNED))
            return MMSYSERR_INVALPARAM;
        MIXERCONTROLDETAILS_UNSIGNED *u = d->paDetails;
        DWORD l = MIN(u[0].dwValue, 0xFFFFu);
        DWORD r = ch == 2 ? MIN(((MIXERCONTROLDETAILS_UNSIGNED *)((BYTE *)u + d->cbDetails))->dwValue, 0xFFFFu) : l;
        if (muted)
            saved_volume = l | (r << 16);
        else
            ks_set_master(l, r);
        notify_change(CTL_VOLUME);
        return MMSYSERR_NOERROR;
    }
    if (d->dwControlID == CTL_MUTE) {
        if (d->cbDetails < sizeof(MIXERCONTROLDETAILS_BOOLEAN))
            return MMSYSERR_INVALPARAM;
        BOOL m = ((MIXERCONTROLDETAILS_BOOLEAN *)d->paDetails)->fValue != 0;
        if (m && !muted) {
            saved_volume = ks_master();
            ks_set_master(0, 0);
        } else if (!m && muted) {
            ks_set_master(saved_volume & 0xFFFF, saved_volume >> 16);
        }
        muted = m;
        notify_change(CTL_MUTE);
        return MMSYSERR_NOERROR;
    }
    return MIXERR_INVALCONTROL;
}
