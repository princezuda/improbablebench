/* The smaller built-in modules: KEYBOARD, SOUND, MMSYSTEM (-> WINMM),
 * COMMDLG (-> COMDLG32 when present), SHELL, WIN87EM (the real FPU),
 * TOOLHELP, VER, LZEXPAND, DDEML and WING (-> DIB sections). The 32-bit
 * DLLs that may be absent on a given system are loaded dynamically, so a
 * missing one makes a call fail cleanly instead of stopping the host. */
#include "w16.h"

#define A(name) static u32 name(struct ctx16 *c, u32 *a)
#define V(name, val) static u32 name(struct ctx16 *c, u32 *a) { (void)c; (void)a; return (val); }
#define STR(i) ((const char *)a[i])
#define PTR(i) ((void *)a[i])
#define HD(i) ((HDC)H32((u16)a[i]))
#define S(i) ((int)(s16)a[i])

V(M_Zero, 0)
V(M_One, 1)

static FARPROC dllproc(const char *dll, const char *name)
{
    HMODULE m = GetModuleHandleA(dll);
    if (!m)
        m = LoadLibraryA(dll);
    return m ? GetProcAddress(m, name) : NULL;
}
#define DYN(ret, dll, name, proto, ...)                                                                                 \
    ({                                                                                                                  \
        typedef ret(WINAPI * _t) proto;                                                                                 \
        static _t _p;                                                                                                   \
        static int _tried;                                                                                              \
        if (!_tried) {                                                                                                  \
            _tried = 1;                                                                                                 \
            _p = (_t)dllproc(dll, name);                                                                                \
            if (!_p)                                                                                                    \
                w16_log("WIN16: %s!%s is not available", dll, name);                                                   \
        }                                                                                                               \
        _p ? _p(__VA_ARGS__) : (ret)0;                                                                                  \
    })

FARPROC user32_proc(const char *name) { return dllproc("USER32.DLL", name); }

/* ------------------------------------------------------------------ KEYBOARD */
A(KB_ToAscii)
{
    WORD out = 0;
    int r = ToAscii((u16)a[0], (u16)a[1], PTR(2), &out, (u16)a[4]);
    if (a[3])
        *(u32 *)PTR(3) = out;
    return (u16)r;
}
A(KB_AnsiToOem) { if (a[0] && a[1]) CharToOemA(STR(0), PTR(1)); return 1; }
A(KB_OemToAnsi) { if (a[0] && a[1]) OemToCharA(STR(0), PTR(1)); return 1; }
A(KB_AnsiToOemBuff) { if (a[0] && a[1]) CharToOemBuffA(STR(0), PTR(1), (u16)a[2] ? (u16)a[2] : 65536); return 0; }
A(KB_OemToAnsiBuff) { if (a[0] && a[1]) OemToCharBuffA(STR(0), PTR(1), (u16)a[2] ? (u16)a[2] : 65536); return 0; }
A(KB_OemKeyScan) { return OemKeyScan((u16)a[0]); }
A(KB_VkKeyScan) { return (u16)VkKeyScanA((char)a[0]); }
A(KB_GetKeyboardType) { return GetKeyboardType(S(0)); }
A(KB_MapVirtualKey) { return MapVirtualKeyA((u16)a[0], (u16)a[1]); }
A(KB_GetKBCodePage) { return 437; }
A(KB_GetKeyNameText) { return a[1] ? GetKeyNameTextA(a[0], PTR(1), S(2)) : 0; }
A(KB_Inquire)
{
    u8 *k = PTR(0);
    if (k) {
        memset(k, 0, 6);
        k[0] = 4;                   /* enhanced keyboard */
        k[1] = 4;
        *(u16 *)(k + 2) = 12;       /* function keys */
    }
    return 6;
}

static const struct api16 keyboard_apis[] = {
    { 1, "Inquire", "p", KB_Inquire },
    { 2, "Enable", "Pp", M_One, AF_NOLOG },
    { 3, "Disable", "", M_One, AF_NOLOG },
    { 4, "ToAscii", "wwppw", KB_ToAscii },
    { 5, "AnsiToOem", "pp", KB_AnsiToOem },
    { 6, "OemToAnsi", "pp", KB_OemToAnsi },
    { 7, "SetSpeed", "s", M_Zero, AF_NOLOG },
    { 100, "ScreenSwitchEnable", "w", M_Zero, AF_NOLOG },
    { 126, "GetTableSeg", "", M_Zero, AF_NOLOG },
    { 127, "NewTable", "", M_Zero, AF_NOLOG },
    { 128, "OemKeyScan", "w", KB_OemKeyScan },
    { 129, "VkKeyScan", "w", KB_VkKeyScan },
    { 130, "GetKeyboardType", "s", KB_GetKeyboardType },
    { 131, "MapVirtualKey", "ww", KB_MapVirtualKey },
    { 132, "GetKBCodePage", "", KB_GetKBCodePage },
    { 133, "GetKeyNameText", "lps", KB_GetKeyNameText },
    { 134, "AnsiToOemBuff", "ppw", KB_AnsiToOemBuff },
    { 135, "OemToAnsiBuff", "ppw", KB_OemToAnsiBuff },
    { 136, "EnableKBSysReq", "w", M_Zero, AF_NOLOG },
};

/* ------------------------------------------------------------------ SOUND
 * The Windows 1-3 voice queue: notes are queued per voice and StartSound
 * plays voice 1 through the PC speaker on a helper thread. */
struct note { u32 freq; u32 ms; };
static struct note notes[256];
static volatile int nnotes, playing;
static int tempo = 120, notelen = 4;

static DWORD WINAPI sound_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < nnotes && playing; i++) {
        if (notes[i].freq)
            Beep(notes[i].freq, notes[i].ms);
        else
            Sleep(notes[i].ms);
    }
    nnotes = 0;
    playing = 0;
    return 0;
}
A(SND_OpenSound) { nnotes = 0; return 1; }
A(SND_CloseSound) { playing = 0; nnotes = 0; return 0; }
A(SND_SetVoiceNote)
{
    /* value: 1..84 (C0..B6), 0 = rest; length: 1 whole .. 64; cdots */
    int v = S(1), len = S(2) ? S(2) : notelen, dots = S(3);
    u32 ms = (u32)(240000 / tempo / len);
    for (int d = 0, add = ms / 2; d < dots; d++, add /= 2)
        ms += add;
    u32 freq = 0;
    if (v > 0) {
        /* A4 (value 46) = 440 Hz; 12 steps per octave */
        static const u16 base[12] = { 262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494 };
        int n = v - 1;
        int oct = n / 12, k = n % 12;
        freq = base[k];
        for (int o = 3; o > oct; o--)
            freq /= 2;
        for (int o = 3; o < oct; o++)
            freq *= 2;
    }
    if (nnotes < 256) {
        notes[nnotes].freq = freq;
        notes[nnotes].ms = ms;
        nnotes++;
    }
    return 0;
}
A(SND_SetVoiceAccent) { tempo = S(1) ? S(1) : 120; return 0; }
A(SND_SetVoiceSound)
{
    u32 f = a[1] >> 16;
    if (nnotes < 256) {
        notes[nnotes].freq = f;
        notes[nnotes].ms = (u16)a[2];
        nnotes++;
    }
    return 0;
}
A(SND_StartSound)
{
    if (playing || !nnotes)
        return 0;
    playing = 1;
    HANDLE t = CreateThread(NULL, 0, sound_thread, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    return 0;
}
A(SND_StopSound) { playing = 0; return 0; }
A(SND_CountVoiceNotes) { return nnotes; }
A(SND_DoBeep) { MessageBeep(0); return 0; }

static const struct api16 sound_apis[] = {
    { 1, "OpenSound", "", SND_OpenSound },
    { 2, "CloseSound", "", SND_CloseSound },
    { 3, "SetVoiceQueueSize", "ss", M_Zero, AF_NOLOG },
    { 4, "SetVoiceNote", "ssss", SND_SetVoiceNote },
    { 5, "SetVoiceAccent", "sssss", SND_SetVoiceAccent },
    { 6, "SetVoiceEnvelope", "sss", M_Zero, AF_NOLOG },
    { 7, "SetSoundNoise", "ss", M_Zero, AF_NOLOG },
    { 8, "SetVoiceSound", "sls", SND_SetVoiceSound },
    { 9, "StartSound", "", SND_StartSound },
    { 10, "StopSound", "", SND_StopSound },
    { 11, "WaitSoundState", "s", M_Zero, AF_NOLOG },
    { 12, "SyncAllVoices", "", M_Zero, AF_NOLOG },
    { 13, "CountVoiceNotes", "s", SND_CountVoiceNotes },
    { 14, "GetThresholdEvent", "", M_Zero, AF_NOLOG },
    { 15, "GetThresholdStatus", "", M_Zero, AF_NOLOG },
    { 16, "SetVoiceThreshold", "ss", M_Zero, AF_NOLOG },
    { 17, "DoBeep", "", SND_DoBeep },
};

/* ------------------------------------------------------------------ MMSYSTEM */
#define WINMM "WINMM.DLL"
A(MM_sndPlaySound)
{
    SEGPTR p = a[0];
    u16 fl = (u16)a[1];
    const char *s = MapSL(p);
    return DYN(BOOL, WINMM, "sndPlaySoundA", (LPCSTR, UINT), p ? s : NULL, fl);
}
A(MM_PlaySound)
{
    return DYN(BOOL, WINMM, "PlaySoundA", (LPCSTR, HMODULE, DWORD), STR(0), NULL, a[2] & ~0x00040004u);
}
A(MM_GetVersion) { return 0x030A; }
A(MM_timeGetTime) { return DYN(DWORD, WINMM, "timeGetTime", (void)); }
A(MM_timeGetSystemTime)
{
    u8 *t = PTR(0);
    if (t) {
        *(u16 *)t = 1;              /* TIME_MS */
        *(u32 *)(t + 2) = DYN(DWORD, WINMM, "timeGetTime", (void));
    }
    return 0;
}
A(MM_timeGetDevCaps)
{
    u16 *t = PTR(0);
    if (t && (u16)a[1] >= 4) {
        t[0] = 1;
        t[1] = 65535;
    }
    return 0;
}
A(MM_timeBeginPeriod) { return 0; }
A(MM_timeSetEvent)
{
    void *cb = thunk32_for(a[2], CB_TIMEEVENT);
    return DYN(UINT, WINMM, "timeSetEvent", (UINT, UINT, void *, DWORD, UINT), (u16)a[0], (u16)a[1], cb, a[3],
               (u16)a[4] & 1);
}
A(MM_timeKillEvent) { return DYN(UINT, WINMM, "timeKillEvent", (UINT), (u16)a[0]); }

/* waveOut: 16-bit WAVEHDRs are mirrored by 32-bit ones */
#pragma pack(push, 1)
struct wavehdr16 { SEGPTR lpData; u32 dwBufferLength, dwBytesRecorded, dwUser, dwFlags, dwLoops; SEGPTR lpNext; u32 reserved; };
#pragma pack(pop)
struct wavemap { SEGPTR h16; WAVEHDR h32; bool used; };
static struct wavemap waves[64];
static struct wavemap *wave_of(SEGPTR p)
{
    for (int i = 0; i < 64; i++)
        if (waves[i].used && waves[i].h16 == p)
            return &waves[i];
    return NULL;
}
static void wave_sync(void)
{
    for (int i = 0; i < 64; i++)
        if (waves[i].used) {
            struct wavehdr16 *h = MapSL(waves[i].h16);
            if (h)
                h->dwFlags = waves[i].h32.dwFlags;
        }
}
A(MM_waveOutGetNumDevs) { return DYN(UINT, WINMM, "waveOutGetNumDevs", (void)); }
A(MM_waveOutGetDevCaps)
{
    WAVEOUTCAPSA wc;
    u8 *out = PTR(1);
    UINT r = DYN(UINT, WINMM, "waveOutGetDevCapsA", (UINT_PTR, LPWAVEOUTCAPSA, UINT), (u16)a[0], &wc, sizeof wc);
    if (!r && out) {
        u16 n = (u16)a[2];
        u8 tmp[52];
        memset(tmp, 0, sizeof tmp);
        *(u16 *)tmp = wc.wMid;
        *(u16 *)(tmp + 2) = wc.wPid;
        *(u16 *)(tmp + 4) = (u16)wc.vDriverVersion;
        memcpy(tmp + 6, wc.szPname, 32);
        *(u32 *)(tmp + 38) = wc.dwFormats;
        *(u16 *)(tmp + 42) = wc.wChannels;
        *(u32 *)(tmp + 44) = wc.dwSupport;
        memcpy(out, tmp, n < 48 ? n : 48);
    }
    return r;
}
A(MM_waveOutOpen)
{
    u16 *ph = PTR(0);
    u32 fl = a[5];
    DWORD_PTR cb = a[3];
    u32 type = fl & 0x70000;
    if (type == 0x10000)            /* CALLBACK_WINDOW */
        cb = (DWORD_PTR)HWND32(a[3]);
    else if (type == 0x30000)       /* CALLBACK_FUNCTION */
        cb = (DWORD_PTR)thunk32_for(a[3], CB_WAVE);
    else if (type)
        fl &= ~0x70000u;
    HWAVEOUT h = NULL;
    UINT dev = (u16)a[1] == 0xFFFF ? WAVE_MAPPER : (u16)a[1];
    UINT r = DYN(UINT, WINMM, "waveOutOpen", (LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD),
                 ph ? &h : NULL, dev, PTR(2), cb, a[4], fl);
    if (!r && ph)
        *ph = HU16(h);
    return r;
}
A(MM_waveOutClose) { return DYN(UINT, WINMM, "waveOutClose", (HWAVEOUT), (HWAVEOUT)HU32(a[0])); }
A(MM_waveOutPrepareHeader)
{
    struct wavehdr16 *h = MapSL(a[1]);
    if (!h)
        return 11;
    struct wavemap *w = wave_of(a[1]);
    for (int i = 0; !w && i < 64; i++)
        if (!waves[i].used)
            w = &waves[i];
    if (!w)
        return 7;
    memset(&w->h32, 0, sizeof w->h32);
    w->used = true;
    w->h16 = a[1];
    w->h32.lpData = MapSL(h->lpData);
    w->h32.dwBufferLength = h->dwBufferLength;
    w->h32.dwUser = h->dwUser;
    w->h32.dwFlags = h->dwFlags & 0xC;
    w->h32.dwLoops = h->dwLoops;
    UINT r = DYN(UINT, WINMM, "waveOutPrepareHeader", (HWAVEOUT, LPWAVEHDR, UINT), (HWAVEOUT)HU32(a[0]), &w->h32,
                 sizeof w->h32);
    h->dwFlags = w->h32.dwFlags;
    return r;
}
A(MM_waveOutUnprepareHeader)
{
    struct wavemap *w = wave_of(a[1]);
    if (!w)
        return 0;
    UINT r = DYN(UINT, WINMM, "waveOutUnprepareHeader", (HWAVEOUT, LPWAVEHDR, UINT), (HWAVEOUT)HU32(a[0]), &w->h32,
                 sizeof w->h32);
    struct wavehdr16 *h = MapSL(a[1]);
    if (h)
        h->dwFlags = w->h32.dwFlags;
    if (!r)
        w->used = false;
    return r;
}
A(MM_waveOutWrite)
{
    struct wavemap *w = wave_of(a[1]);
    if (!w)
        return 34;                  /* WAVERR_UNPREPARED */
    struct wavehdr16 *h = MapSL(a[1]);
    if (h) {
        w->h32.dwBufferLength = h->dwBufferLength;
        w->h32.lpData = MapSL(h->lpData);
    }
    UINT r = DYN(UINT, WINMM, "waveOutWrite", (HWAVEOUT, LPWAVEHDR, UINT), (HWAVEOUT)HU32(a[0]), &w->h32,
                 sizeof w->h32);
    wave_sync();
    return r;
}
A(MM_waveOutReset) { UINT r = DYN(UINT, WINMM, "waveOutReset", (HWAVEOUT), (HWAVEOUT)HU32(a[0])); wave_sync(); return r; }
A(MM_waveOutPause) { return DYN(UINT, WINMM, "waveOutPause", (HWAVEOUT), (HWAVEOUT)HU32(a[0])); }
A(MM_waveOutRestart) { return DYN(UINT, WINMM, "waveOutRestart", (HWAVEOUT), (HWAVEOUT)HU32(a[0])); }
A(MM_waveOutGetPosition)
{
    MMTIME t;
    u8 *out = PTR(1);
    memset(&t, 0, sizeof t);
    t.wType = out ? *(u16 *)out : TIME_BYTES;
    UINT r = DYN(UINT, WINMM, "waveOutGetPosition", (HWAVEOUT, LPMMTIME, UINT), (HWAVEOUT)HU32(a[0]), &t, sizeof t);
    wave_sync();
    if (out) {
        *(u16 *)out = (u16)t.wType;
        *(u32 *)(out + 2) = t.u.cb;
    }
    return r;
}
A(MM_waveOutSetVolume) { return DYN(UINT, WINMM, "waveOutSetVolume", (HWAVEOUT, DWORD), (HWAVEOUT)(u32)(u16)a[0], a[1]); }
A(MM_waveOutGetVolume)
{
    DWORD v = 0;
    UINT r = DYN(UINT, WINMM, "waveOutGetVolume", (HWAVEOUT, LPDWORD), (HWAVEOUT)(u32)(u16)a[0], &v);
    if (a[1])
        *(u32 *)PTR(1) = v;
    return r;
}
A(MM_midiOutGetNumDevs) { return DYN(UINT, WINMM, "midiOutGetNumDevs", (void)); }
A(MM_midiOutOpen)
{
    u16 *ph = PTR(0);
    HMIDIOUT h = NULL;
    UINT dev = (u16)a[1] == 0xFFFF ? MIDI_MAPPER : (u16)a[1];
    u32 fl = a[4] & 0x10000 ? a[4] : 0;
    DWORD_PTR cb = (fl & 0x70000) == 0x10000 ? (DWORD_PTR)HWND32(a[2]) : 0;
    UINT r = DYN(UINT, WINMM, "midiOutOpen", (LPHMIDIOUT, UINT, DWORD_PTR, DWORD_PTR, DWORD), &h, dev, cb, a[3], fl);
    if (!r && ph)
        *ph = HU16(h);
    return r;
}
A(MM_midiOutClose) { return DYN(UINT, WINMM, "midiOutClose", (HMIDIOUT), (HMIDIOUT)HU32(a[0])); }
A(MM_midiOutShortMsg) { return DYN(UINT, WINMM, "midiOutShortMsg", (HMIDIOUT, DWORD), (HMIDIOUT)HU32(a[0]), a[1]); }
A(MM_midiOutReset) { return DYN(UINT, WINMM, "midiOutReset", (HMIDIOUT), (HMIDIOUT)HU32(a[0])); }
A(MM_midiOutGetDevCaps)
{
    MIDIOUTCAPSA mc;
    u8 *out = PTR(1);
    UINT dev = (u16)a[0] == 0xFFFF ? MIDI_MAPPER : (u16)a[0];
    UINT r = DYN(UINT, WINMM, "midiOutGetDevCapsA", (UINT_PTR, LPMIDIOUTCAPSA, UINT), dev, &mc, sizeof mc);
    if (!r && out) {
        /* MIDIOUTCAPS16: wMid wPid vDriverVersion szPname[32] wTechnology wVoices wNotes wChannelMask dwSupport */
        u8 tmp[50];
        memset(tmp, 0, sizeof tmp);
        *(u16 *)tmp = mc.wMid;
        *(u16 *)(tmp + 2) = mc.wPid;
        *(u16 *)(tmp + 4) = (u16)mc.vDriverVersion;
        memcpy(tmp + 6, mc.szPname, 32);
        *(u16 *)(tmp + 38) = mc.wTechnology;
        *(u16 *)(tmp + 40) = mc.wVoices;
        *(u16 *)(tmp + 42) = mc.wNotes;
        *(u16 *)(tmp + 44) = mc.wChannelMask;
        *(u32 *)(tmp + 46) = mc.dwSupport;
        u16 n = (u16)a[2];
        memcpy(out, tmp, n < sizeof tmp ? n : sizeof tmp);
    }
    return r;
}
/* MIDIHDR16: lpData (far) dwBufferLength dwBytesRecorded dwUser dwFlags lpNext reserved */
#pragma pack(push, 1)
struct midihdr16 { SEGPTR lpData; u32 dwBufferLength, dwBytesRecorded, dwUser, dwFlags; SEGPTR lpNext; u32 reserved; };
#pragma pack(pop)
A(MM_midiOutPrepareHeader)
{
    struct midihdr16 *h = MapSL(a[1]);
    if (!h || !h->lpData)
        return MMSYSERR_INVALPARAM;
    h->dwFlags |= MHDR_PREPARED;
    return 0;
}
A(MM_midiOutUnprepareHeader)
{
    struct midihdr16 *h = MapSL(a[1]);
    if (!h)
        return MMSYSERR_INVALPARAM;
    h->dwFlags &= ~MHDR_PREPARED;
    return 0;
}
/* a long message (system exclusive) is sent at once: the 16-bit header is done when this returns */
A(MM_midiOutLongMsg)
{
    struct midihdr16 *h = MapSL(a[1]);
    if (!h)
        return MMSYSERR_INVALPARAM;
    if (!(h->dwFlags & MHDR_PREPARED))
        return MIDIERR_UNPREPARED;
    MIDIHDR m;
    memset(&m, 0, sizeof m);
    m.lpData = MapSL(h->lpData);
    m.dwBufferLength = h->dwBufferLength;
    HMIDIOUT mo = (HMIDIOUT)HU32(a[0]);
    UINT r = DYN(UINT, WINMM, "midiOutPrepareHeader", (HMIDIOUT, LPMIDIHDR, UINT), mo, &m, sizeof m);
    if (!r)
        r = DYN(UINT, WINMM, "midiOutLongMsg", (HMIDIOUT, LPMIDIHDR, UINT), mo, &m, sizeof m);
    DYN(UINT, WINMM, "midiOutUnprepareHeader", (HMIDIOUT, LPMIDIHDR, UINT), mo, &m, sizeof m);
    if (!r)
        h->dwFlags = (h->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
    return r;
}
A(MM_midiOutSetVolume) { return DYN(UINT, WINMM, "midiOutSetVolume", (HMIDIOUT, DWORD), (HMIDIOUT)HU32(a[0]), a[1]); }
A(MM_midiOutGetVolume)
{
    DWORD v = 0;
    UINT r = DYN(UINT, WINMM, "midiOutGetVolume", (HMIDIOUT, LPDWORD), (HMIDIOUT)HU32(a[0]), &v);
    if (a[1])
        *(u32 *)PTR(1) = v;
    return r;
}
A(MM_midiOutGetID)
{
    if (a[1])
        *(u16 *)PTR(1) = 0;
    return 0;
}
A(MM_mciSendString)
{
    return DYN(DWORD, WINMM, "mciSendStringA", (LPCSTR, LPSTR, UINT, HWND), STR(0), PTR(1), (u16)a[2], HWND32(a[3]));
}
A(MM_mciGetErrorString)
{
    return DYN(BOOL, WINMM, "mciGetErrorStringA", (DWORD, LPSTR, UINT), a[0], PTR(1), (u16)a[2]);
}
/* mciSendCommand: the 16-bit parameter blocks hold far pointers, 16-bit
 * window handles and 16-bit rectangles where the 32-bit ones hold flat
 * pointers, HWNDs and RECTs; the DWORD-only blocks (play, seek, set, status,
 * getdevcaps, the generic one) have the same layout and pass through, with
 * the notify window widened */
#pragma pack(push, 1)
struct mciopen16 { u32 cb; u16 id, res; SEGPTR type, element, alias; u32 style; u16 parent, res1; };
struct mciwindow16 { u32 cb; u16 hwnd, res1, show, res2; SEGPTR text; };
struct mcirect16 { u32 cb; s16 l, t, r, b; };
struct mciinfo16 { u32 cb; SEGPTR ret; u32 size; };
struct mcisysinfo16 { u32 cb; SEGPTR ret; u32 size, number; u16 type, res; };
struct mcibreak16 { u32 cb; s16 vk; u16 res; u16 hwnd, res1; };
#pragma pack(pop)

typedef MCIERROR(WINAPI *MCISEND)(MCIDEVICEID, UINT, DWORD_PTR, DWORD_PTR);
static MCIERROR mci32(UINT id, UINT msg, DWORD fl, void *p)
{
    return DYN(MCIERROR, WINMM, "mciSendCommandA", (MCIDEVICEID, UINT, DWORD_PTR, DWORD_PTR), id, msg, fl,
               (DWORD_PTR)p);
}

A(MM_mciSendCommand)
{
    UINT id = (u16)a[0], msg = (u16)a[1];
    DWORD fl = a[2];
    void *p16 = a[3] ? MapSL(a[3]) : NULL;
    u32 cb = p16 ? *(u32 *)p16 : 0;
    DWORD_PTR cb32 = (DWORD_PTR)HWND32((u16)cb);   /* MCI_NOTIFY's window */
    switch (msg) {
    case MCI_OPEN: {
        struct mciopen16 *o = p16;
        if (!o)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_ANIM_OPEN_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = cb32;
        if (fl & MCI_OPEN_TYPE)
            p.lpstrDeviceType = (fl & MCI_OPEN_TYPE_ID) ? (LPCSTR)(DWORD_PTR)o->type : MapSL(o->type);
        if (fl & MCI_OPEN_ELEMENT)
            p.lpstrElementName = (fl & MCI_OPEN_ELEMENT_ID) ? (LPCSTR)(DWORD_PTR)o->element : MapSL(o->element);
        if (fl & MCI_OPEN_ALIAS)
            p.lpstrAlias = MapSL(o->alias);
        if (fl & MCI_ANIM_OPEN_WS)
            p.dwStyle = o->style;
        if (fl & MCI_ANIM_OPEN_PARENT)
            p.hWndParent = HWND32(o->parent);
        MCIERROR e = mci32(id, msg, fl, &p);
        if (!e)
            o->id = (u16)p.wDeviceID;
        return e;
    }
    case MCI_WINDOW: {
        struct mciwindow16 *w = p16;
        if (!w)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_ANIM_WINDOW_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = cb32;
        p.hWnd = (fl & MCI_ANIM_WINDOW_HWND) ? HWND32(w->hwnd) : NULL;
        p.nCmdShow = w->show;
        p.lpstrText = (fl & MCI_ANIM_WINDOW_TEXT) ? MapSL(w->text) : NULL;
        return mci32(id, msg, fl, &p);
    }
    case MCI_PUT:
    case MCI_WHERE: {
        struct mcirect16 *r = p16;
        if (!r)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_ANIM_RECT_PARMS p;
        memset(&p, 0, sizeof p);
        p.dwCallback = cb32;
        p.rc.left = r->l, p.rc.top = r->t, p.rc.right = r->r, p.rc.bottom = r->b;
        MCIERROR e = mci32(id, msg, fl, &p);
        if (!e && msg == MCI_WHERE) {
            r->l = (s16)p.rc.left, r->t = (s16)p.rc.top, r->r = (s16)p.rc.right, r->b = (s16)p.rc.bottom;
        }
        return e;
    }
    case MCI_INFO: {
        struct mciinfo16 *i = p16;
        if (!i)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_INFO_PARMSA p = { cb32, MapSL(i->ret), i->size };
        return mci32(id, msg, fl, &p);
    }
    case MCI_SYSINFO: {
        struct mcisysinfo16 *s = p16;
        if (!s)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_SYSINFO_PARMSA p;
        memset(&p, 0, sizeof p);
        p.dwCallback = cb32;
        p.lpstrReturn = MapSL(s->ret);
        p.dwRetSize = s->size;
        p.dwNumber = s->number;
        p.wDeviceType = s->type;
        MCIERROR e = mci32(id, msg, fl, &p);
        return e;
    }
    case MCI_BREAK: {
        struct mcibreak16 *b = p16;
        if (!b)
            return MCIERR_NULL_PARAMETER_BLOCK;
        MCI_BREAK_PARMS p = { cb32, b->vk, HWND32(b->hwnd) };
        return mci32(id, msg, fl, &p);
    }
    default: {
        /* play, record, seek, set, status, getdevcaps, stop, pause, resume, close, cue, ...:
         * DWORDs only, as many as the command has; a copy keeps the 16-bit block's
         * notify window as it was */
        u32 blk[8];
        memset(blk, 0, sizeof blk);
        if (!p16)
            return mci32(id, msg, fl, NULL);
        int n;
        switch (msg) {
        case MCI_PLAY: case MCI_SET: case MCI_GETDEVCAPS: case MCI_RECORD: n = 3; break;
        case MCI_SEEK: n = 2; break;
        case MCI_STATUS: n = 4; break;
        default: n = 1; break;
        }
        if (msg == MCI_SET && (fl & (MCI_SEQ_SET_TEMPO | MCI_SEQ_SET_PORT | MCI_SEQ_SET_SLAVE | MCI_SEQ_SET_MASTER |
                                     MCI_SEQ_SET_OFFSET)))
            n = 8;                  /* MCI_SEQ_SET_PARMS */
        memcpy(blk, p16, n * 4);
        blk[0] = cb32;
        MCIERROR e = mci32(id, msg, fl, blk);
        if (!e && (msg == MCI_STATUS || msg == MCI_GETDEVCAPS))
            ((u32 *)p16)[1] = blk[1];                   /* dwReturn */
        return e;
    }
    }
}
A(MM_mciGetDeviceID) { return DYN(UINT, WINMM, "mciGetDeviceIDA", (LPCSTR), STR(0)); }

/* mmio: the RIFF reader games load their WAVs and resources with. A 16-bit
 * MMIOINFO, when given, only reports wErrorRet; buffering and custom I/O
 * procedures stay on the 32-bit side. */
A(MM_mmioOpen)
{
    u8 *info = PTR(1);
    MMIOINFO mi;
    memset(&mi, 0, sizeof mi);
    HMMIO h = DYN(HMMIO, WINMM, "mmioOpenA", (LPSTR, LPMMIOINFO, DWORD), (LPSTR)STR(0), info ? &mi : NULL, a[2]);
    if (info)
        *(u16 *)(info + 12) = (u16)mi.wErrorRet;   /* MMIOINFO16.wErrorRet follows dwFlags, fccIOProc, pIOProc */
    if (!h)
        return 0;
    if (a[2] & (MMIO_PARSE | MMIO_EXIST))
        return (u32)(UINT_PTR)h;    /* not a handle: TRUE / FALSE */
    return HU16(h);
}
A(MM_mmioClose) { return DYN(UINT, WINMM, "mmioClose", (HMMIO, UINT), (HMMIO)HU32(a[0]), (u16)a[1]); }
A(MM_mmioRead) { return DYN(LONG, WINMM, "mmioRead", (HMMIO, HPSTR, LONG), (HMMIO)HU32(a[0]), MapSL(a[1]), a[2]); }
A(MM_mmioWrite)
{
    return DYN(LONG, WINMM, "mmioWrite", (HMMIO, const char *, LONG), (HMMIO)HU32(a[0]), MapSL(a[1]), a[2]);
}
A(MM_mmioSeek) { return DYN(LONG, WINMM, "mmioSeek", (HMMIO, LONG, int), (HMMIO)HU32(a[0]), a[1], S(2)); }
A(MM_mmioDescend)
{
    return DYN(UINT, WINMM, "mmioDescend", (HMMIO, LPMMCKINFO, const MMCKINFO *, UINT), (HMMIO)HU32(a[0]), PTR(1),
               PTR(2), (u16)a[3]);
}
A(MM_mmioAscend)
{
    return DYN(UINT, WINMM, "mmioAscend", (HMMIO, LPMMCKINFO, UINT), (HMMIO)HU32(a[0]), PTR(1), (u16)a[2]);
}
A(MM_mmioCreateChunk)
{
    return DYN(UINT, WINMM, "mmioCreateChunk", (HMMIO, LPMMCKINFO, UINT), (HMMIO)HU32(a[0]), PTR(1), (u16)a[2]);
}
A(MM_mmioStringToFOURCC)
{
    return DYN(FOURCC, WINMM, "mmioStringToFOURCCA", (LPCSTR, UINT), STR(0), (u16)a[1]);
}
A(MM_joyGetNumDevs) { return 0; }
A(MM_joyGetPos) { return 167; /* JOYERR_UNPLUGGED */ }

static const struct api16 mmsystem_apis[] = {
    { 2, "sndPlaySound", "Pw", MM_sndPlaySound },
    { 3, "PlaySound", "pwl", MM_PlaySound },
    { 5, "mmsystemGetVersion", "", MM_GetVersion },
    { 101, "joyGetNumDevs", "", MM_joyGetNumDevs },
    { 102, "joyGetDevCaps", "wpw", MM_joyGetPos },
    { 103, "joyGetPos", "wp", MM_joyGetPos },
    { 104, "joyGetThreshold", "wp", MM_joyGetPos },
    { 105, "joyReleaseCapture", "w", MM_joyGetPos },
    { 106, "joySetCapture", "wwwp", MM_joyGetPos },
    { 107, "joySetThreshold", "ww", MM_joyGetPos },
    { 201, "midiOutGetNumDevs", "", MM_midiOutGetNumDevs },
    { 202, "midiOutGetDevCaps", "wpw", MM_midiOutGetDevCaps },
    { 204, "midiOutOpen", "pwlll", MM_midiOutOpen },
    { 205, "midiOutClose", "w", MM_midiOutClose },
    { 206, "midiOutPrepareHeader", "wPw", MM_midiOutPrepareHeader },
    { 207, "midiOutUnprepareHeader", "wPw", MM_midiOutUnprepareHeader },
    { 208, "midiOutShortMsg", "wl", MM_midiOutShortMsg },
    { 209, "midiOutLongMsg", "wPw", MM_midiOutLongMsg },
    { 210, "midiOutReset", "w", MM_midiOutReset },
    { 211, "midiOutGetVolume", "wp", MM_midiOutGetVolume },
    { 212, "midiOutSetVolume", "wl", MM_midiOutSetVolume },
    { 213, "midiOutCachePatches", "wwpw", M_Zero },
    { 214, "midiOutCacheDrumPatches", "wwpw", M_Zero },
    { 215, "midiOutGetID", "wp", MM_midiOutGetID },
    { 301, "midiInGetNumDevs", "", M_Zero, AF_NOLOG },
    { 401, "waveOutGetNumDevs", "", MM_waveOutGetNumDevs },
    { 402, "waveOutGetDevCaps", "wpw", MM_waveOutGetDevCaps },
    { 404, "waveOutOpen", "pwplll", MM_waveOutOpen },
    { 405, "waveOutClose", "w", MM_waveOutClose },
    { 406, "waveOutPrepareHeader", "wPw", MM_waveOutPrepareHeader },
    { 407, "waveOutUnprepareHeader", "wPw", MM_waveOutUnprepareHeader },
    { 408, "waveOutWrite", "wPw", MM_waveOutWrite },
    { 409, "waveOutPause", "w", MM_waveOutPause },
    { 410, "waveOutRestart", "w", MM_waveOutRestart },
    { 411, "waveOutReset", "w", MM_waveOutReset },
    { 412, "waveOutGetPosition", "wpw", MM_waveOutGetPosition },
    { 415, "waveOutGetVolume", "wp", MM_waveOutGetVolume },
    { 416, "waveOutSetVolume", "wl", MM_waveOutSetVolume },
    { 501, "waveInGetNumDevs", "", M_Zero, AF_NOLOG },
    { 601, "timeGetSystemTime", "pw", MM_timeGetSystemTime },
    { 602, "timeSetEvent", "wwPlw", MM_timeSetEvent },
    { 603, "timeKillEvent", "w", MM_timeKillEvent },
    { 604, "timeGetDevCaps", "pw", MM_timeGetDevCaps },
    { 605, "timeBeginPeriod", "w", MM_timeBeginPeriod },
    { 606, "timeEndPeriod", "w", MM_timeBeginPeriod },
    { 607, "timeGetTime", "", MM_timeGetTime },
    { 701, "mciSendCommand", "wwll", MM_mciSendCommand },
    { 702, "mciSendString", "ppww", MM_mciSendString },
    { 703, "mciGetDeviceID", "p", MM_mciGetDeviceID },
    { 706, "mciGetErrorString", "lpw", MM_mciGetErrorString },
    { 800, "mixerGetNumDevs", "", M_Zero, AF_NOLOG },
    { 1210, "mmioOpen", "ppl", MM_mmioOpen },
    { 1211, "mmioClose", "ww", MM_mmioClose },
    { 1212, "mmioRead", "wPl", MM_mmioRead },
    { 1213, "mmioWrite", "wPl", MM_mmioWrite },
    { 1214, "mmioSeek", "wls", MM_mmioSeek },
    { 1220, "mmioStringToFOURCC", "pw", MM_mmioStringToFOURCC },
    { 1223, "mmioDescend", "wppw", MM_mmioDescend },
    { 1224, "mmioAscend", "wpw", MM_mmioAscend },
    { 1225, "mmioCreateChunk", "wpw", MM_mmioCreateChunk },
};

/* ------------------------------------------------------------------ COMMDLG */
#pragma pack(push, 1)
struct ofn16 {
    u32 lStructSize;
    u16 hwndOwner, hInstance;
    SEGPTR lpstrFilter, lpstrCustomFilter;
    u32 nMaxCustFilter, nFilterIndex;
    SEGPTR lpstrFile;
    u32 nMaxFile;
    SEGPTR lpstrFileTitle;
    u32 nMaxFileTitle;
    SEGPTR lpstrInitialDir, lpstrTitle;
    u32 Flags;
    u16 nFileOffset, nFileExtension;
    SEGPTR lpstrDefExt;
    u32 lCustData;
    SEGPTR lpfnHook, lpTemplateName;
};
#pragma pack(pop)
static u32 filedlg(u32 *a, bool save)
{
    struct ofn16 *o = PTR(0);
    if (!o)
        return 0;
    OPENFILENAMEA f;
    memset(&f, 0, sizeof f);
    f.lStructSize = sizeof f;
    f.hwndOwner = HWND32(o->hwndOwner);
    f.lpstrFilter = MapSL(o->lpstrFilter);
    f.nFilterIndex = o->nFilterIndex;
    f.lpstrFile = MapSL(o->lpstrFile);
    f.nMaxFile = o->nMaxFile;
    f.lpstrFileTitle = MapSL(o->lpstrFileTitle);
    f.nMaxFileTitle = o->nMaxFileTitle;
    f.lpstrInitialDir = MapSL(o->lpstrInitialDir);
    f.lpstrTitle = MapSL(o->lpstrTitle);
    f.Flags = o->Flags & ~(OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE);
    f.lpstrDefExt = MapSL(o->lpstrDefExt);
    BOOL r = save ? DYN(BOOL, "COMDLG32.DLL", "GetSaveFileNameA", (LPOPENFILENAMEA), &f)
                  : DYN(BOOL, "COMDLG32.DLL", "GetOpenFileNameA", (LPOPENFILENAMEA), &f);
    if (r) {
        o->nFilterIndex = f.nFilterIndex;
        o->nFileOffset = f.nFileOffset;
        o->nFileExtension = f.nFileExtension;
        o->Flags = (o->Flags & (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE)) | (f.Flags & ~(OFN_ENABLEHOOK | OFN_ENABLETEMPLATE));
    }
    return r;
}
A(CD_GetOpenFileName) { return filedlg(a, false); }
A(CD_GetSaveFileName) { return filedlg(a, true); }
A(CD_GetFileTitle)
{
    const char *f = STR(0);
    char *out = PTR(1);
    if (!f || !out)
        return (u32)-1 & 0xFFFF;
    const char *b = f;
    for (const char *p = f; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            b = p + 1;
    int need = (int)strlen(b) + 1;
    if (need > (u16)a[2])
        return need;
    w16_strcpy(out, b);
    return 0;
}
A(CD_CommDlgExtendedError) { return DYN(DWORD, "COMDLG32.DLL", "CommDlgExtendedError", (void)); }

static const struct api16 commdlg_apis[] = {
    { 1, "GetOpenFileName", "p", CD_GetOpenFileName },
    { 2, "GetSaveFileName", "p", CD_GetSaveFileName },
    { 5, "ChooseColor", "p", M_Zero },
    { 11, "FindText", "p", M_Zero },
    { 12, "ReplaceText", "p", M_Zero },
    { 15, "ChooseFont", "p", M_Zero },
    { 20, "PrintDlg", "p", M_Zero },
    { 26, "CommDlgExtendedError", "", CD_CommDlgExtendedError },
    { 27, "GetFileTitle", "ppw", CD_GetFileTitle },
};

/* ------------------------------------------------------------------ SHELL */
#define ADV "ADVAPI32.DLL"
static HKEY hkey32(u32 h)
{
    if (h == 1 || h == 0x80000000u)
        return HKEY_CLASSES_ROOT;
    if (h >= 0x80000000u)
        return (HKEY)h;
    return (HKEY)h;
}
A(SH_RegOpenKey)
{
    HKEY k = NULL;
    LONG r = DYN(LONG, ADV, "RegOpenKeyA", (HKEY, LPCSTR, PHKEY), hkey32(a[0]), STR(1), &k);
    if (a[2])
        *(u32 *)PTR(2) = (u32)k;
    return r;
}
A(SH_RegCreateKey)
{
    HKEY k = NULL;
    LONG r = DYN(LONG, ADV, "RegCreateKeyA", (HKEY, LPCSTR, PHKEY), hkey32(a[0]), STR(1), &k);
    if (a[2])
        *(u32 *)PTR(2) = (u32)k;
    return r;
}
A(SH_RegCloseKey) { return DYN(LONG, ADV, "RegCloseKey", (HKEY), hkey32(a[0])); }
A(SH_RegDeleteKey) { return DYN(LONG, ADV, "RegDeleteKeyA", (HKEY, LPCSTR), hkey32(a[0]), STR(1)); }
A(SH_RegSetValue)
{
    return DYN(LONG, ADV, "RegSetValueA", (HKEY, LPCSTR, DWORD, LPCSTR, DWORD), hkey32(a[0]), STR(1), a[2], STR(3), a[4]);
}
A(SH_RegQueryValue)
{
    LONG n = a[3] ? *(s32 *)PTR(3) : 0;
    LONG r = DYN(LONG, ADV, "RegQueryValueA", (HKEY, LPCSTR, LPSTR, PLONG), hkey32(a[0]), STR(1), PTR(2), &n);
    if (a[3])
        *(s32 *)PTR(3) = n;
    return r;
}
A(SH_RegEnumKey) { return DYN(LONG, ADV, "RegEnumKeyA", (HKEY, DWORD, LPSTR, DWORD), hkey32(a[0]), a[1], PTR(2), a[3]); }
A(SH_ShellExecute)
{
    const char *op = STR(1), *file = STR(2), *par = STR(3), *dir = STR(4);
    if (!file)
        return 2;
    if (op && w16_stricmp(op, "open"))
        return 31;
    char cmd[512];
    rtl_snprintf(cmd, sizeof cmd, "\"%s\"%s%s", file, par && *par ? " " : "", par ? par : "");
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = (WORD)S(5);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi))
        return 31;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 33;
}
A(SH_ShellAbout)
{
    char b[400];
    rtl_snprintf(b, sizeof b, "%s\r\n\r\nInfinity 95 Win16 subsystem\r\n%s", STR(1) ? STR(1) : "", STR(2) ? STR(2) : "");
    w16_messagebox(HWND32(a[0]), b, "About", MB_OK | MB_ICONINFORMATION);
    return 1;
}
A(SH_FindExecutable) { if (a[2]) *(char *)PTR(2) = 0; return 31; }

static const struct api16 shell_apis[] = {
    { 1, "RegOpenKey", "lpp", SH_RegOpenKey },
    { 2, "RegCreateKey", "lpp", SH_RegCreateKey },
    { 3, "RegCloseKey", "l", SH_RegCloseKey },
    { 4, "RegDeleteKey", "lp", SH_RegDeleteKey },
    { 5, "RegSetValue", "lplpl", SH_RegSetValue },
    { 6, "RegQueryValue", "lppp", SH_RegQueryValue },
    { 7, "RegEnumKey", "llpl", SH_RegEnumKey },
    { 9, "DragAcceptFiles", "ww", M_Zero, AF_NOLOG },
    { 11, "DragQueryFile", "wwpw", M_Zero },
    { 12, "DragFinish", "w", M_Zero, AF_NOLOG },
    { 13, "DragQueryPoint", "wp", M_Zero },
    { 20, "ShellExecute", "wpppps", SH_ShellExecute },
    { 21, "FindExecutable", "ppp", SH_FindExecutable },
    { 22, "ShellAbout", "wppw", SH_ShellAbout },
    { 34, "ExtractIcon", "wpw", M_Zero },
};

/* ------------------------------------------------------------------ WIN87EM */
static SEGPTR fp_handler;
A(FP_fpMath)
{
    /* register based: BX = function */
    u16 fn = BX(c);
    u16 cw;
    switch (fn) {
    case 0:     /* initialise */
    case 1:     /* reset */
        __asm__ volatile("fninit");
        AX(c) = 0;
        break;
    case 2:     /* terminate */
        __asm__ volatile("fninit");
        break;
    case 3:     /* set the error handler DX:AX */
        fp_handler = MAKESEG(DX(c), AX(c));
        break;
    case 4:     /* load control word from AX */
        cw = AX(c);
        __asm__ volatile("fldcw %0" ::"m"(cw));
        break;
    case 5:     /* store control word */
        __asm__ volatile("fnstcw %0" : "=m"(cw));
        AX(c) = cw;
        break;
    case 6:     /* truncate ST to integer in DX:AX */
    case 7: {
        s32 v;
        __asm__ volatile("fistpl %0" : "=m"(v));
        AX(c) = (u16)v;
        DX(c) = (u16)(v >> 16);
        break;
    }
    case 8:     /* get status and clear exceptions */
        AX(c) = (u16)w16_fpu_sw();
        __asm__ volatile("fnclex");
        break;
    case 10:    /* number of pending stack entries */
        AX(c) = 0;
        break;
    default:
        AX(c) = 0;
        break;
    }
    c->f->eflags &= ~1u;
    return 0;
}
A(FP_Info)
{
    u16 *p = PTR(0);
    if (p && S(1) >= 8)
        memset(p, 0, 8), p[0] = 1, p[1] = 3;   /* a coprocessor is present */
    return 0;
}

static const struct api16 win87em_apis[] = {
    { 1, "__fpMath", "", FP_fpMath, AF_REGS },
    { 3, "__WinEm87Info", "ps", FP_Info },
    { 4, "__WinEm87Restore", "ps", M_Zero, AF_NOLOG },
    { 5, "__WinEm87Save", "ps", M_Zero, AF_NOLOG },
};

/* ------------------------------------------------------------------ TOOLHELP */
A(TH_TimerCount)
{
    u32 *t = PTR(0);
    if (t) {
        t[1] = GetTickCount();
        t[2] = t[1];
    }
    return 1;
}
A(TH_SystemHeapInfo)
{
    u8 *s = PTR(0);
    if (s) {
        *(u16 *)(s + 4) = 88;
        *(u16 *)(s + 6) = task.hinst;
        *(u16 *)(s + 8) = 88;
        *(u16 *)(s + 10) = task.hinst;
    }
    return 1;
}
A(TH_MemManInfo)
{
    u32 *m = PTR(0);
    if (m) {
        u32 f = global_free_space();
        m[1] = f;
        m[2] = f / 4096;
        m[3] = f / 4096;
        m[4] = f / 4096;
        m[5] = f / 4096;
        *(u16 *)&m[9] = 4096;
    }
    return 1;
}
A(TH_TerminateApp) { task_exit(0xFF); }

static const struct api16 toolhelp_apis[] = {
    { 50, "GlobalHandleToSel", "w", M_Zero },
    { 51, "GlobalFirst", "pw", M_Zero },
    { 52, "GlobalNext", "pw", M_Zero },
    { 53, "GlobalInfo", "p", M_Zero },
    { 59, "ModuleFirst", "p", M_Zero },
    { 60, "ModuleNext", "p", M_Zero },
    { 61, "ModuleFindName", "pp", M_Zero },
    { 62, "ModuleFindHandle", "pw", M_Zero },
    { 63, "TaskFirst", "p", M_Zero },
    { 64, "TaskNext", "p", M_Zero },
    { 65, "TaskFindHandle", "pw", M_Zero },
    { 66, "StackTraceFirst", "pw", M_Zero },
    { 68, "StackTraceNext", "p", M_Zero },
    { 69, "ClassFirst", "p", M_Zero },
    { 70, "ClassNext", "p", M_Zero },
    { 71, "SystemHeapInfo", "p", TH_SystemHeapInfo },
    { 72, "MemManInfo", "p", TH_MemManInfo },
    { 73, "NotifyRegister", "wPw", M_One },
    { 74, "NotifyUnregister", "w", M_One },
    { 75, "InterruptRegister", "wP", M_One },
    { 76, "InterruptUnRegister", "w", M_One },
    { 77, "TerminateApp", "ww", TH_TerminateApp },
    { 78, "MemoryRead", "wlPl", M_Zero },
    { 79, "MemoryWrite", "wlPl", M_Zero },
    { 80, "TimerCount", "p", TH_TimerCount },
};

/* ------------------------------------------------------------------ VER */
A(VER_LanguageName)
{
    char *out = PTR(1);
    const char *n = (u16)a[0] == 0x0409 ? "English (United States)" : "Language Neutral";
    if (out)
        w16_strncpy(out, n, (u16)a[2]);
    return (u32)strlen(n);
}
static const struct api16 ver_apis[] = {
    { 2, "GetFileResourceSize", "PPPp", M_Zero },
    { 3, "GetFileResource", "PPPllP", M_Zero },
    { 6, "GetFileVersionInfoSize", "pp", M_Zero },
    { 7, "GetFileVersionInfo", "plll", M_Zero },
    { 8, "VerFindFile", "wpppppp", M_Zero },
    { 9, "VerInstallFile", "wppppppp", M_Zero },
    { 10, "VerLanguageName", "wpw", VER_LanguageName },
    { 11, "VerQueryValue", "Pppp", M_Zero },
};

/* ------------------------------------------------------------------ LZEXPAND
 * Files made by COMPRESS.EXE ("SZDD") are expanded into memory when opened;
 * anything else reads straight through. */
struct lzfile { u8 *data; u32 size, pos; bool used; };
static struct lzfile lz[16];
#define LZ_BASE 400

static u8 *szdd_expand(const u8 *src, u32 n, u32 *outsize)
{
    if (n < 14 || memcmp(src, "SZDD\x88\xF0\x27\x33", 8))
        return NULL;
    u32 size = *(u32 *)(src + 10);
    if (size > 64 * 1024 * 1024)
        return NULL;
    u8 *out = HeapAlloc(GetProcessHeap(), 0, size + 1);
    if (!out)
        return NULL;
    u8 win[4096];
    memset(win, ' ', sizeof win);
    u32 wp = 4096 - 16, o = 0, i = 14;
    while (i < n && o < size) {
        u8 ctl = src[i++];
        for (int b = 0; b < 8 && i < n && o < size; b++, ctl >>= 1) {
            if (ctl & 1) {
                u8 ch = src[i++];
                out[o++] = ch;
                win[wp] = ch;
                wp = (wp + 1) & 4095;
            } else {
                if (i + 1 >= n)
                    break;
                u32 pos = src[i] | ((src[i + 1] & 0xF0) << 4);
                u32 len = (src[i + 1] & 0x0F) + 3;
                i += 2;
                for (u32 k = 0; k < len && o < size; k++) {
                    u8 ch = win[(pos + k) & 4095];
                    out[o++] = ch;
                    win[wp] = ch;
                    wp = (wp + 1) & 4095;
                }
            }
        }
    }
    *outsize = o;
    return out;
}

static u16 lz_from_fd(u16 fd)
{
    HANDLE h = dos_handle(fd);
    if (!h)
        return 0xFFFF;
    DWORD sz = GetFileSize(h, NULL);
    if (sz == 0xFFFFFFFF || sz > 64 * 1024 * 1024)
        return fd;
    u8 hdr[14];
    DWORD got = 0;
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    ReadFile(h, hdr, sizeof hdr, &got, NULL);
    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    if (got < 14 || memcmp(hdr, "SZDD", 4))
        return fd;
    u8 *raw = HeapAlloc(GetProcessHeap(), 0, sz);
    if (!raw)
        return fd;
    ReadFile(h, raw, sz, &got, NULL);
    u32 osz = 0;
    u8 *exp = szdd_expand(raw, got, &osz);
    HeapFree(GetProcessHeap(), 0, raw);
    if (!exp)
        return fd;
    for (int i = 0; i < 16; i++)
        if (!lz[i].used) {
            lz[i].used = true;
            lz[i].data = exp;
            lz[i].size = osz;
            lz[i].pos = 0;
            dos_close(fd);
            return LZ_BASE + i;
        }
    HeapFree(GetProcessHeap(), 0, exp);
    return fd;
}
static struct lzfile *lzf(u16 h) { return (h >= LZ_BASE && h < LZ_BASE + 16 && lz[h - LZ_BASE].used) ? &lz[h - LZ_BASE] : NULL; }

A(LZ_Init) { return lz_from_fd((u16)a[0]); }
A(LZ_OpenFile)
{
    OFSTRUCT16 *of = PTR(1);
    const char *n = STR(0);
    if (!n)
        return 0xFFFF;
    int fd = dos_open(n, (u16)a[2] & 3, ((u16)a[2] & 0x1000) != 0, 0);
    if (of) {
        memset(of, 0, sizeof *of);
        of->cBytes = sizeof *of;
        GetFullPathNameA(n, sizeof of->szPathName, of->szPathName, NULL);
    }
    if (fd < 0)
        return 0xFFFF;
    if ((u16)a[2] & 3)
        return fd;
    return lz_from_fd(fd);
}
A(LZ_Read)
{
    struct lzfile *f = lzf((u16)a[0]);
    u8 *buf = MapSL(a[1]);
    int n = S(2);
    if (!buf || n < 0)
        return 0xFFFF;
    if (!f) {
        HANDLE h = dos_handle((u16)a[0]);
        DWORD got = 0;
        if (!h || !ReadFile(h, buf, n, &got, NULL))
            return 0xFFFF;
        return got;
    }
    u32 left = f->size - f->pos;
    if ((u32)n > left)
        n = left;
    memcpy(buf, f->data + f->pos, n);
    f->pos += n;
    return n;
}
A(LZ_Seek)
{
    struct lzfile *f = lzf((u16)a[0]);
    if (!f) {
        HANDLE h = dos_handle((u16)a[0]);
        return h ? SetFilePointer(h, a[1], NULL, S(2)) : 0xFFFFFFFF;
    }
    s32 base = S(2) == 1 ? (s32)f->pos : S(2) == 2 ? (s32)f->size : 0;
    s32 np = base + (s32)a[1];
    if (np < 0 || (u32)np > f->size)
        return 0xFFFFFFFF;
    f->pos = np;
    return np;
}
A(LZ_Close)
{
    struct lzfile *f = lzf((u16)a[0]);
    if (f) {
        HeapFree(GetProcessHeap(), 0, f->data);
        f->used = false;
    } else
        dos_close((u16)a[0]);
    return 0;
}
A(LZ_Copy)
{
    u16 src = (u16)a[0], dst = (u16)a[1];
    HANDLE hd = dos_handle(dst);
    if (!hd)
        return (u32)-1;
    u16 s2 = lzf(src) ? src : lz_from_fd(src);
    struct lzfile *f = lzf(s2);
    DWORD put = 0, total = 0;
    if (f) {
        WriteFile(hd, f->data, f->size, &put, NULL);
        total = put;
        HeapFree(GetProcessHeap(), 0, f->data);
        f->used = false;
    } else {
        HANDLE hs = dos_handle(s2);
        u8 buf[4096];
        DWORD got;
        while (hs && ReadFile(hs, buf, sizeof buf, &got, NULL) && got) {
            WriteFile(hd, buf, got, &put, NULL);
            total += put;
        }
    }
    return total;
}
A(LZ_GetExpandedName)
{
    const char *s = STR(0);
    char *d = PTR(1);
    if (s && d)
        w16_strcpy(d, s);
    return 1;
}
static const struct api16 lzexpand_apis[] = {
    { 1, "LZCopy", "ww", LZ_Copy },
    { 2, "LZOpenFile", "ppw", LZ_OpenFile },
    { 3, "LZInit", "w", LZ_Init },
    { 4, "LZSeek", "wls", LZ_Seek },
    { 5, "LZRead", "wPs", LZ_Read },
    { 6, "LZClose", "w", LZ_Close },
    { 7, "LZStart", "", M_One },
    { 8, "CopyLZFile", "ww", LZ_Copy },
    { 9, "LZDone", "", M_Zero },
    { 10, "GetExpandedName", "pp", LZ_GetExpandedName },
};

/* ------------------------------------------------------------------ DDEML */
V(DDE_Fail, 0x400F)                                 /* DMLERR_SYS_ERROR: programs fall back */
static const struct api16 ddeml_apis[] = {
    { 2, "DdeInitialize", "pPll", DDE_Fail },
    { 3, "DdeUninitialize", "l", M_One },
    { 7, "DdeConnect", "lllp", M_Zero },
    { 8, "DdeDisconnect", "l", M_One },
    { 11, "DdeClientTransaction", "Pllllwlp", M_Zero },
    { 14, "DdeCreateDataHandle", "lPlllww", M_Zero },
    { 16, "DdeGetData", "lPll", M_Zero },
    { 19, "DdeFreeDataHandle", "l", M_One },
    { 20, "DdeGetLastError", "l", DDE_Fail },
    { 21, "DdeCreateStringHandle", "lps", M_Zero },
    { 22, "DdeFreeStringHandle", "ll", M_One },
    { 23, "DdeQueryString", "llpls", M_Zero },
    { 27, "DdeNameService", "lllw", M_Zero },
};

/* ------------------------------------------------------------------ WING
 * WinG bitmaps (and Win16 CreateDIBSection bitmaps) are DIB sections, and
 * the program gets their bits themselves: tiled selectors 8 apart over
 * GDI's shared memory, the huge pointer WinG returns. There is one copy of
 * the pixels, so what the program writes is what GDI blits and what GDI
 * draws into the bitmap the program reads, with no copying around calls.
 * (This used to be a private copy synchronised around every GDI call that
 * named a DC, which cost two copies of the bitmap per call and lost GDI's
 * drawing into a DC whose copy was written back first.) */
struct shadow { HBITMAP bmp; u8 *gdi; u16 sel; u16 nsel; u32 size; };
static struct shadow shadows[32];
int nshadows;           /* the dispatcher synchronises copies while this is non-zero: there are none now */
SEGPTR map_huge(void *p, u32 size);

static struct shadow *shadow_of_bmp(HBITMAP b)
{
    for (int i = 0; i < 32; i++)
        if (shadows[i].bmp == b)
            return &shadows[i];
    return NULL;
}

SEGPTR shadow_create(HBITMAP b, void *gdibits, u32 size)
{
    for (int i = 0; i < 32; i++)
        if (!shadows[i].bmp) {
            SEGPTR p = map_huge(gdibits, size ? size : 1);
            if (!p)
                return 0;
            shadows[i].bmp = b;
            shadows[i].gdi = gdibits;
            shadows[i].sel = (u16)(p >> 16);
            shadows[i].nsel = (u16)((size + 0xFFFF) >> 16 ? (size + 0xFFFF) >> 16 : 1);
            shadows[i].size = size;
            return p;
        }
    return 0;
}

void shadow_selected(HDC dc, HGDIOBJ obj, HGDIOBJ old) {}

void shadow_deleted(HGDIOBJ obj)
{
    struct shadow *s = shadow_of_bmp((HBITMAP)obj);
    if (!s)
        return;
    sel_free(s->sel, s->nsel);
    memset(s, 0, sizeof *s);
}

void shadow_to_gdi(HDC dc) {}
void shadow_from_gdi(HDC dc) {}

A(WG_CreateDC) { return H16(CreateCompatibleDC(NULL)); }
A(WG_RecommendDIBFormat)
{
    BITMAPINFOHEADER *h = PTR(0);
    if (!h)
        return 0;
    memset(h, 0, sizeof *h);
    h->biSize = sizeof *h;
    h->biWidth = 1;
    h->biHeight = -1;               /* top-down is the fast orientation */
    h->biPlanes = 1;
    h->biBitCount = 8;
    return 1;
}
A(WG_CreateBitmap)
{
    BITMAPINFO *bi = PTR(1);
    if (!bi)
        return 0;
    void *bits = NULL;
    HBITMAP b = CreateDIBSection(HD(0), bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b || !bits)
        return 0;
    BITMAPINFOHEADER *h = &bi->bmiHeader;
    u32 stride = ((h->biWidth * h->biBitCount + 31) / 32) * 4;
    u32 size = stride * (h->biHeight < 0 ? -h->biHeight : h->biHeight);
    SEGPTR p = shadow_create(b, bits, size);
    if (a[2])
        *(SEGPTR *)PTR(2) = p;
    return H16(b);
}
A(WG_GetDIBPointer)
{
    struct shadow *s = shadow_of_bmp((HBITMAP)H32((u16)a[0]));
    if (!s)
        return 0;
    if (a[1]) {
        DIBSECTION ds;
        if (GetObjectA(s->bmp, sizeof ds, &ds) >= (int)sizeof ds.dsBm)
            memcpy(PTR(1), &ds.dsBmih, sizeof ds.dsBmih);
    }
    return MAKESEG(s->sel, 0);
}
A(WG_GetDIBColorTable) { return GetDIBColorTable(HD(0), (u16)a[1], (u16)a[2], PTR(3)); }
A(WG_SetDIBColorTable) { return SetDIBColorTable(HD(0), (u16)a[1], (u16)a[2], PTR(3)); }
/* the halftone palette is WING32's: the 20 static colours around a colour cube
 * (this used to make up 20 grey "static" colours, so it never matched the screen) */
A(WG_CreateHalftonePalette) { return H16(DYN(HPALETTE, "WING32.DLL", "WinGCreateHalftonePalette", (void))); }
/* the rest is WING32's: one WinG, whichever side calls it */
#define WING "WING32.DLL"
A(WG_CreateHalftoneBrush)
{
    return H16(DYN(HBRUSH, WING, "WinGCreateHalftoneBrush", (HDC, COLORREF, int), HD(0), a[1], (u16)a[2]));
}
A(WG_StretchBlt)
{
    return DYN(BOOL, WING, "WinGStretchBlt", (HDC, int, int, int, int, HDC, int, int, int, int), HD(0), S(1), S(2),
               S(3), S(4), HD(5), S(6), S(7), S(8), S(9));
}
A(WG_BitBlt)
{
    return DYN(BOOL, WING, "WinGBitBlt", (HDC, int, int, int, int, HDC, int, int), HD(0), S(1), S(2), S(3), S(4),
               HD(5), S(6), S(7));
}
static const struct api16 wing_apis[] = {
    { 1001, "WinGCreateDC", "", WG_CreateDC },
    { 1002, "WinGRecommendDIBFormat", "p", WG_RecommendDIBFormat },
    { 1003, "WinGCreateBitmap", "wpp", WG_CreateBitmap },
    { 1004, "WinGGetDIBPointer", "wp", WG_GetDIBPointer },
    { 1005, "WinGGetDIBColorTable", "wwwp", WG_GetDIBColorTable },
    { 1006, "WinGSetDIBColorTable", "wwwp", WG_SetDIBColorTable },
    { 1007, "WinGCreateHalftonePalette", "", WG_CreateHalftonePalette },
    { 1008, "WinGCreateHalftoneBrush", "wlw", WG_CreateHalftoneBrush },
    { 1009, "WinGStretchBlt", "wsssswssss", WG_StretchBlt },
    { 1010, "WinGBitBlt", "wsssswss", WG_BitBlt },
};

/* ------------------------------------------------------------------ the module table */
const struct api16 *kernel_table(int *n);
const struct api16 *user_table(int *n);
const struct api16 *gdi_table(int *n);

#define T(a) a, (int)(sizeof a / sizeof a[0])
struct builtin16 builtin_modules_rw[16];
int nbuiltin_modules;

static void add(const char *name, const struct api16 *t, int n)
{
    struct builtin16 *b = &builtin_modules_rw[nbuiltin_modules++];
    b->name = name;
    b->apis = t;
    b->napis = n;
    int mx = 0;
    for (int i = 0; i < n; i++)
        if (t[i].ord > mx)
            mx = t[i].ord;
    /* leave room for the ordinals we do not list */
    b->maxord = mx < 200 ? 200 : mx + 16;
}

void builtins_init(void)
{
    int n;
    const struct api16 *t;
    t = kernel_table(&n);
    add("KERNEL", t, n);
    t = user_table(&n);
    add("USER", t, n);
    t = gdi_table(&n);
    add("GDI", t, n);
    add("KEYBOARD", T(keyboard_apis));
    add("SOUND", T(sound_apis));
    add("MMSYSTEM", T(mmsystem_apis));
    add("COMMDLG", T(commdlg_apis));
    add("SHELL", T(shell_apis));
    add("WIN87EM", T(win87em_apis));
    add("TOOLHELP", T(toolhelp_apis));
    add("VER", T(ver_apis));
    add("LZEXPAND", T(lzexpand_apis));
    add("DDEML", T(ddeml_apis));
    add("WING", T(wing_apis));
}
