/*
 * Win32 half of the sound self test. Started by the kernel after its own
 * part when C:\INFINITY\SNDTEST.CFG exists. Plays through WINMM (waveOut,
 * midiOut, PlaySound of a file written with mmio, the MCI sequencer) and
 * DirectSound, exercises timers, the mixer API and ACM conversion, and logs
 * each audible step with the output frame it starts at so that
 * apps/sndtest/sndcheck.py can check a recording.
 */
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <mmreg.h>
#include <msacm.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
static int failures, checks;
static const GUID iid_notify = { 0xB0210783, 0x89CD, 0x11D0, { 0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16 } };

static void say(const char *fmt, ...)
{
    char buf[300];
    va_list ap;
    va_start(ap, fmt);
    int rtl_vsnprintf(char *, size_t, const char *, va_list);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static void check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failures++;
    say("sndtest.exe: %-44s %s", what, ok ? "ok" : "FAILED");
}

static void mark(const char *what)
{
    u32 info[6] = { 0 };
    SYSCALL(SYS_SOUND_INFO, (u32)info, 6);
    say("sndtest.exe: %s at frame %u (t=%u ms)", what, info[4], timeGetTime());
}

/* sine by a rotating phasor (cos/sin of the step from their series) */
typedef struct { double c, s, x, y; } OSC;
static void osc_init(OSC *o, double hz, double rate)
{
    double a = 2 * 3.14159265358979 * hz / rate, a2 = a * a;
    o->c = 1 - a2 / 2 + a2 * a2 / 24 - a2 * a2 * a2 / 720;
    o->s = a - a * a2 / 6 + a * a2 * a2 / 120 - a * a2 * a2 * a2 / 5040;
    o->x = 1;
    o->y = 0;
}
static double osc_next(OSC *o)
{
    double nx = o->x * o->c - o->y * o->s;
    o->y = o->x * o->s + o->y * o->c;
    o->x = nx;
    return o->y;
}

/* ------------------------------------------------------------------ waveOut */
static volatile LONG opens, dones, closes;
static HANDLE done_ev;

static void CALLBACK wave_cb(HWAVEOUT h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2)
{
    if (msg == WOM_OPEN)
        InterlockedIncrement(&opens);
    else if (msg == WOM_DONE) {
        if (InterlockedIncrement(&dones) == 4)
            SetEvent(done_ev);
    } else if (msg == WOM_CLOSE)
        InterlockedIncrement(&closes);
}

static void test_waveout(void)
{
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0 };
    check("waveOutGetNumDevs", waveOutGetNumDevs() == 1);
    WAVEOUTCAPSA caps;
    check("waveOutGetDevCaps", waveOutGetDevCapsA(0, &caps, sizeof caps) == 0 && caps.wChannels == 2);
    check("WAVE_FORMAT_QUERY accepts 22 kHz 16-bit",
          waveOutOpen(NULL, WAVE_MAPPER, &f, 0, 0, WAVE_FORMAT_QUERY) == MMSYSERR_NOERROR);
    WAVEFORMATEX bad = f;
    bad.wFormatTag = 2;
    check("WAVE_FORMAT_QUERY rejects ADPCM", waveOutOpen(NULL, 0, &bad, 0, 0, WAVE_FORMAT_QUERY) == WAVERR_BADFORMAT);
    check("waveIn has no devices", waveInGetNumDevs() == 0);
    done_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HWAVEOUT wo;
    MMRESULT r = waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)wave_cb, 0, CALLBACK_FUNCTION);
    check("waveOutOpen CALLBACK_FUNCTION", r == 0 && opens == 1);
    if (r)
        return;
    static short pcm[22050];
    OSC o;
    osc_init(&o, 880, 22050);
    for (int i = 0; i < 22050; i++)
        pcm[i] = (short)(int)(osc_next(&o) * 14000);
    WAVEHDR h[4];
    for (int i = 0; i < 4; i++) {
        memset(&h[i], 0, sizeof h[i]);
        h[i].lpData = (LPSTR)(pcm + i * 22050 / 4);
        h[i].dwBufferLength = 22050 / 4 * 2;
        waveOutPrepareHeader(wo, &h[i], sizeof h[i]);
    }
    mark("waveOut 880Hz start");
    DWORD t0 = timeGetTime();
    for (int i = 0; i < 4; i++)
        waveOutWrite(wo, &h[i], sizeof h[i]);
    Sleep(300);
    MMTIME mt;
    mt.wType = TIME_MS;
    waveOutGetPosition(wo, &mt, sizeof mt);
    DWORD mid = mt.u.ms;
    BOOL finished = WaitForSingleObject(done_ev, 5000) == WAIT_OBJECT_0;
    DWORD t1 = timeGetTime();
    mt.wType = TIME_BYTES;
    waveOutGetPosition(wo, &mt, sizeof mt);
    say("sndtest.exe: waveOut 1 s of audio returned in %u ms, position %u ms after 300 ms, %u bytes at the end",
        t1 - t0, mid, mt.u.cb);
    check("waveOut WOM_DONE for all 4 buffers", finished && dones == 4);
    check("waveOut buffers marked WHDR_DONE", (h[0].dwFlags & h[3].dwFlags & WHDR_DONE) != 0);
    check("waveOut takes about a second", t1 - t0 >= 900 && t1 - t0 <= 1600);
    check("waveOutGetPosition bytes", mt.u.cb == 4 * (22050 / 4 * 2));
    check("waveOutGetPosition mid-play", mid >= 100 && mid <= 400);
    for (int i = 0; i < 4; i++)
        waveOutUnprepareHeader(wo, &h[i], sizeof h[i]);
    /* reset returns queued buffers at once */
    waveOutPause(wo);
    dones = 0;
    ResetEvent(done_ev);
    for (int i = 0; i < 4; i++) {
        waveOutPrepareHeader(wo, &h[i], sizeof h[i]);
        waveOutWrite(wo, &h[i], sizeof h[i]);
    }
    Sleep(100);
    check("waveOutPause holds buffers", dones == 0);
    waveOutReset(wo);
    check("waveOutReset returns every buffer", dones == 4);
    mt.wType = TIME_SAMPLES;
    waveOutGetPosition(wo, &mt, sizeof mt);
    check("position is zero after reset", mt.u.sample == 0);
    for (int i = 0; i < 4; i++)
        waveOutUnprepareHeader(wo, &h[i], sizeof h[i]);
    DWORD vol = 0;
    waveOutSetVolume(wo, 0x80008000);
    waveOutGetVolume(wo, &vol);
    check("waveOut volume round trip", vol == 0x80008000);
    check("waveOutClose", waveOutClose(wo) == 0 && closes == 1);
}

/* ------------------------------------------------------------------ DirectSound */
static void test_dsound(void)
{
    LPDIRECTSOUND ds = NULL;
    HRESULT r = DirectSoundCreate(NULL, &ds, NULL);
    check("DirectSoundCreate", r == DS_OK && ds);
    if (r != DS_OK)
        return;
    IDirectSound_SetCooperativeLevel(ds, NULL, DSSCL_PRIORITY);
    DSCAPS caps;
    caps.dwSize = sizeof caps;
    check("IDirectSound::GetCaps", IDirectSound_GetCaps(ds, &caps) == DS_OK);
    DSBUFFERDESC pd;
    memset(&pd, 0, sizeof pd);
    pd.dwSize = sizeof pd;
    pd.dwFlags = DSBCAPS_PRIMARYBUFFER;
    LPDIRECTSOUNDBUFFER prim = NULL;
    check("primary buffer", IDirectSound_CreateSoundBuffer(ds, &pd, &prim, NULL) == DS_OK);
    WAVEFORMATEX pf = { WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0 };
    if (prim)
        check("primary SetFormat 44 kHz 16-bit", IDirectSoundBuffer_SetFormat(prim, &pf) == DS_OK);
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0 };
    DSBUFFERDESC d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.dwFlags = DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLPAN | DSBCAPS_CTRLFREQUENCY | DSBCAPS_CTRLPOSITIONNOTIFY;
    d.dwBufferBytes = 44100 / 2 * 4;        /* half a second: exactly 165 cycles of 330 Hz */
    d.lpwfxFormat = &f;
    LPDIRECTSOUNDBUFFER b = NULL;
    r = IDirectSound_CreateSoundBuffer(ds, &d, &b, NULL);
    check("secondary buffer", r == DS_OK && b);
    if (r != DS_OK) {
        IDirectSound_Release(ds);
        return;
    }
    void *p1, *p2;
    DWORD n1, n2;
    r = IDirectSoundBuffer_Lock(b, 0, 0, &p1, &n1, &p2, &n2, DSBLOCK_ENTIREBUFFER);
    check("Lock entire buffer", r == DS_OK && n1 == d.dwBufferBytes && !n2);
    OSC o;
    osc_init(&o, 330, 44100);
    short *s = p1;
    for (DWORD i = 0; i < n1 / 4; i++)
        s[i * 2] = s[i * 2 + 1] = (short)(int)(osc_next(&o) * 14000);
    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
    r = IDirectSoundBuffer_Lock(b, d.dwBufferBytes - 100, 200, &p1, &n1, &p2, &n2, 0);
    check("Lock wraps around", r == DS_OK && n1 == 100 && n2 == 100);
    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
    LPDIRECTSOUNDNOTIFY nt = NULL;
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (IDirectSoundBuffer_QueryInterface(b, &iid_notify, (void **)&nt) == DS_OK && nt) {
        DSBPOSITIONNOTIFY pn = { d.dwBufferBytes / 2, ev };
        check("IDirectSoundNotify", IDirectSoundNotify_SetNotificationPositions(nt, 1, &pn) == DS_OK);
        IDirectSoundNotify_Release(nt);
    } else {
        check("IDirectSoundNotify", FALSE);
    }
    mark("dsound 330Hz start");
    IDirectSoundBuffer_Play(b, 0, 0, DSBPLAY_LOOPING);
    DWORD st = 0, pc1 = 0, pc2 = 0, wc = 0;
    Sleep(150);
    IDirectSoundBuffer_GetCurrentPosition(b, &pc1, &wc);
    BOOL notified = WaitForSingleObject(ev, 600) == WAIT_OBJECT_0;
    Sleep(250);
    IDirectSoundBuffer_GetCurrentPosition(b, &pc2, NULL);
    IDirectSoundBuffer_GetStatus(b, &st);
    Sleep(1000 - 150 - 250 - 100);
    IDirectSoundBuffer_Stop(b);
    say("sndtest.exe: dsound cursors play %u -> %u, write %u, status %x", pc1, pc2, wc, st);
    check("buffer playing and looping", (st & DSBSTATUS_PLAYING) && (st & DSBSTATUS_LOOPING));
    check("play cursor moves", pc1 != pc2);
    check("position notification", notified);
    IDirectSoundBuffer_GetStatus(b, &st);
    check("Stop", !(st & DSBSTATUS_PLAYING));
    LPDIRECTSOUNDBUFFER dup = NULL;
    check("DuplicateSoundBuffer", IDirectSound_DuplicateSoundBuffer(ds, b, &dup) == DS_OK && dup);
    if (dup)
        IDirectSoundBuffer_Release(dup);
    IDirectSoundBuffer_Release(b);
    if (prim)
        IDirectSoundBuffer_Release(prim);
    check("IDirectSound::Release", IDirectSound_Release(ds) == 0);
    CloseHandle(ev);
}

/* ------------------------------------------------------------------ MIDI */
static void test_midi(void)
{
    MIDIOUTCAPSA caps;
    check("midiOutGetNumDevs", midiOutGetNumDevs() == 1);
    check("midiOut caps name", midiOutGetDevCapsA(0, &caps, sizeof caps) == 0 && !lstrcmpA(caps.szPname, "Infinity FM Synth"));
    HMIDIOUT mo;
    if (midiOutOpen(&mo, MIDI_MAPPER, 0, 0, CALLBACK_NULL)) {
        check("midiOutOpen", FALSE);
        return;
    }
    /* GM reset by system exclusive, then an ocarina note */
    static BYTE gm_on[] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
    MIDIHDR h;
    memset(&h, 0, sizeof h);
    h.lpData = (LPSTR)gm_on;
    h.dwBufferLength = sizeof gm_on;
    midiOutPrepareHeader(mo, &h, sizeof h);
    check("midiOutLongMsg (GM reset)", midiOutLongMsg(mo, &h, sizeof h) == 0 && (h.dwFlags & MHDR_DONE));
    midiOutUnprepareHeader(mo, &h, sizeof h);
    midiOutShortMsg(mo, 0x004FC0);             /* program 79: ocarina */
    midiOutShortMsg(mo, 0x7F07B0);
    mark("midiOut 587Hz start");
    midiOutShortMsg(mo, 0x704A90);             /* D5 */
    Sleep(700);
    midiOutShortMsg(mo, 0x004A80);
    check("midiOutReset", midiOutReset(mo) == 0);
    check("midiOutClose", midiOutClose(mo) == 0);
    Sleep(400);
    /* a MIDI stream: three quarter notes at 120 bpm, timed by the stream thread */
    HMIDISTRM ms;
    UINT dev = 0;
    if (midiStreamOpen(&ms, &dev, 1, 0, 0, CALLBACK_NULL)) {
        check("midiStreamOpen", FALSE);
        return;
    }
    MIDIPROPTIMEDIV td = { sizeof td, 96 };
    midiStreamProperty(ms, (LPBYTE)&td, MIDIPROP_SET | MIDIPROP_TIMEDIV);
    static DWORD ev[] = {
        0, 0, 0x0000C0,  0, 0, 0x604890,  48, 0, 0x004880,  0, 0, 0x604C90,  48, 0, 0x004C80,
        0, 0, 0x604F90,  48, 0, 0x004F80,
    };
    MIDIHDR sh;
    memset(&sh, 0, sizeof sh);
    sh.lpData = (LPSTR)ev;
    sh.dwBufferLength = sh.dwBytesRecorded = sizeof ev;
    midiOutPrepareHeader((HMIDIOUT)ms, &sh, sizeof sh);
    midiStreamOut(ms, &sh, sizeof sh);
    DWORD t0 = timeGetTime();
    midiStreamRestart(ms);
    while (!(sh.dwFlags & MHDR_DONE) && timeGetTime() - t0 < 3000)
        Sleep(10);
    DWORD took = timeGetTime() - t0;
    say("sndtest.exe: midi stream of 3 x 48 ticks at 96 ppq, 120 bpm took %u ms", took);
    check("midiStream plays at tempo (750 ms)", (sh.dwFlags & MHDR_DONE) && took >= 700 && took <= 900);
    midiStreamStop(ms);
    midiOutUnprepareHeader((HMIDIOUT)ms, &sh, sizeof sh);
    check("midiStreamClose", midiStreamClose(ms) == 0);
}

/* ------------------------------------------------------------------ mmio + PlaySound */
static void test_mmio_playsound(void)
{
    const char *path = "C:\\INFINITY\\SNDTEST.WAV";
    HMMIO m = mmioOpenA((LPSTR)path, NULL, MMIO_CREATE | MMIO_WRITE | MMIO_ALLOCBUF);
    check("mmioOpen create", m != NULL);
    if (!m)
        return;
    MMCKINFO riff, ck;
    riff.fccType = mmioFOURCC('W', 'A', 'V', 'E');
    riff.cksize = 0;
    mmioCreateChunk(m, &riff, MMIO_CREATERIFF);
    ck.ckid = mmioFOURCC('f', 'm', 't', ' ');
    ck.cksize = sizeof(PCMWAVEFORMAT);
    mmioCreateChunk(m, &ck, 0);
    PCMWAVEFORMAT pf = { { WAVE_FORMAT_PCM, 1, 11025, 11025, 1 }, 8 };
    mmioWrite(m, (const char *)&pf, sizeof pf);
    mmioAscend(m, &ck, 0);
    ck.ckid = mmioFOURCC('d', 'a', 't', 'a');
    ck.cksize = 0;
    mmioCreateChunk(m, &ck, 0);
    OSC o;
    osc_init(&o, 740, 11025);
    for (int i = 0; i < 11025 * 6 / 10; i++) {
        char v = (char)(BYTE)(128 + (int)(osc_next(&o) * 100));
        mmioWrite(m, &v, 1);
    }
    mmioAscend(m, &ck, 0);
    mmioAscend(m, &riff, 0);
    mmioClose(m, 0);
    /* read it back */
    m = mmioOpenA((LPSTR)path, NULL, MMIO_READ | MMIO_ALLOCBUF);
    BOOL ok = m != NULL;
    MMCKINFO r2, c2;
    r2.fccType = mmioFOURCC('W', 'A', 'V', 'E');
    ok = ok && mmioDescend(m, &r2, NULL, MMIO_FINDRIFF) == 0;
    c2.ckid = mmioFOURCC('d', 'a', 't', 'a');
    ok = ok && mmioDescend(m, &c2, &r2, MMIO_FINDCHUNK) == 0;
    say("sndtest.exe: mmio read back RIFF size %u, data %u bytes at %u", r2.cksize, c2.cksize, c2.dwDataOffset);
    check("mmio RIFF round trip", ok && c2.cksize == 6615 && r2.cksize == 4 + 8 + 16 + 8 + 6616);
    if (m)
        mmioClose(m, 0);
    mark("PlaySound 740Hz start");
    DWORD t0 = timeGetTime();
    BOOL played = PlaySoundA(path, NULL, SND_FILENAME | SND_SYNC | SND_NODEFAULT);
    DWORD took = timeGetTime() - t0;
    say("sndtest.exe: PlaySound SND_SYNC of 600 ms returned after %u ms", took);
    check("PlaySound file, synchronous", played && took >= 550 && took <= 1200);
    check("PlaySound missing file + NODEFAULT fails",
          !PlaySoundA("C:\\NOPE.WAV", NULL, SND_FILENAME | SND_SYNC | SND_NODEFAULT));
}

/* ------------------------------------------------------------------ MCI */
static void test_mci(void)
{
    /* a format 0 standard MIDI file: tempo, program, three notes */
    static const BYTE smf[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 35,
        0x00, 0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20,       /* 500000 us per quarter */
        0x00, 0xC0, 0x00,
        0x00, 0x90, 0x3C, 0x60, 0x60, 0x80, 0x3C, 0x00,
        0x00, 0x90, 0x40, 0x60, 0x60, 0x80, 0x40, 0x00,
        0x00, 0x90, 0x43, 0x60, 0x60, 0x80, 0x43, 0x00,
        0x00, 0xFF, 0x2F, 0x00,
    };
    const char *mid = "C:\\INFINITY\\SNDTEST.MID";
    HANDLE f = CreateFileA(mid, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(f, smf, sizeof smf, &w, NULL);
    CloseHandle(f);
    char ret[128], cmd[160];
    rtl_snprintf(cmd, sizeof cmd, "open %s type sequencer alias tune", mid);
    MCIERROR e = mciSendStringA(cmd, ret, sizeof ret, NULL);
    check("mci open sequencer", e == 0);
    if (e) {
        char t[128];
        mciGetErrorStringA(e, t, sizeof t);
        say("sndtest.exe: mci error %u: %s", e, t);
        return;
    }
    mciSendStringA("status tune length", ret, sizeof ret, NULL);
    say("sndtest.exe: sequencer length %s ms", ret);
    check("sequencer length 1500 ms", !lstrcmpA(ret, "1500"));
    mark("mci sequencer start");
    DWORD t0 = timeGetTime();
    e = mciSendStringA("play tune wait", NULL, 0, NULL);
    DWORD took = timeGetTime() - t0;
    say("sndtest.exe: play tune wait returned %u after %u ms", e, took);
    check("mci play wait", e == 0 && took >= 1400 && took <= 1900);
    mciSendStringA("status tune mode", ret, sizeof ret, NULL);
    check("mode stopped after play", !lstrcmpA(ret, "stopped"));
    check("mci close", mciSendStringA("close tune", NULL, 0, NULL) == 0);
    /* cdaudio has its built-in driver now and avivideo its MCIAVI.DRV: what
     * must not happen is either of them being reported as not installed */
    e = mciSendStringA("open cdaudio alias cd", NULL, 0, NULL);
    say("sndtest.exe: open cdaudio returned %u", e);
    check("cdaudio has a driver", e != MCIERR_DEVICE_NOT_INSTALLED && e != MCIERR_CANNOT_LOAD_DRIVER);
    if (!e)
        mciSendStringA("close cd", NULL, 0, NULL);
    e = mciSendStringA("open C:\\NOPE.AVI alias v", NULL, 0, NULL);
    say("sndtest.exe: open a missing AVI returned %u", e);
    check("a missing AVI is a missing file, not a missing driver", e == MCIERR_FILE_NOT_FOUND);
    /* waveaudio through the command interface */
    MCI_OPEN_PARMSA op;
    memset(&op, 0, sizeof op);
    op.lpstrDeviceType = "waveaudio";
    op.lpstrElementName = "C:\\INFINITY\\SNDTEST.WAV";
    e = mciSendCommandA(0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_ELEMENT, (DWORD_PTR)&op);
    check("MCI_OPEN waveaudio", e == 0);
    if (!e) {
        MCI_STATUS_PARMS sp;
        memset(&sp, 0, sizeof sp);
        sp.dwItem = MCI_STATUS_LENGTH;
        mciSendCommandA(op.wDeviceID, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&sp);
        check("waveaudio length 600 ms", sp.dwReturn == 600);
        MCI_GENERIC_PARMS gp = { 0 };
        check("MCI_CLOSE", mciSendCommandA(op.wDeviceID, MCI_CLOSE, 0, (DWORD_PTR)&gp) == 0);
    }
}

/* ------------------------------------------------------------------ timers, mixer, ACM */
static volatile LONG ticks_seen;
static void CALLBACK tick(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR a, DWORD_PTR b) { InterlockedIncrement(&ticks_seen); }

static void test_misc(void)
{
    TIMECAPS tc;
    check("timeGetDevCaps", timeGetDevCaps(&tc, sizeof tc) == 0 && tc.wPeriodMin == 1);
    check("timeBeginPeriod(1)", timeBeginPeriod(1) == TIMERR_NOERROR);
    UINT id = timeSetEvent(10, 1, tick, 0, TIME_PERIODIC | TIME_CALLBACK_FUNCTION);
    Sleep(205);
    timeKillEvent(id);
    LONG n = ticks_seen;
    say("sndtest.exe: periodic 10 ms timer fired %d times in 205 ms", (int)n);
    check("periodic timer", n >= 17 && n <= 22);
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    DWORD t0 = timeGetTime();
    timeSetEvent(50, 1, (LPTIMECALLBACK)ev, 0, TIME_ONESHOT | TIME_CALLBACK_EVENT_SET);
    BOOL got = WaitForSingleObject(ev, 1000) == WAIT_OBJECT_0;
    DWORD dt = timeGetTime() - t0;
    check("one-shot TIME_CALLBACK_EVENT_SET", got && dt >= 45 && dt <= 120);
    timeEndPeriod(1);
    CloseHandle(ev);

    /* mixer: the master volume control */
    MIXERLINEA line;
    memset(&line, 0, sizeof line);
    line.cbStruct = sizeof line;
    line.dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
    BOOL ok = mixerGetLineInfoA(0, &line, MIXER_GETLINEINFOF_COMPONENTTYPE) == 0;
    MIXERCONTROLA ctl;
    MIXERLINECONTROLSA lc = { sizeof lc, line.dwLineID };
    lc.dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
    lc.cControls = 1;
    lc.cbmxctrl = sizeof ctl;
    lc.pamxctrl = &ctl;
    ok = ok && mixerGetLineControlsA(0, &lc, MIXER_GETLINECONTROLSF_ONEBYTYPE) == 0;
    MIXERCONTROLDETAILS_UNSIGNED v[2];
    MIXERCONTROLDETAILS cd = { sizeof cd, ctl.dwControlID, 2 };
    cd.cbDetails = sizeof v[0];
    cd.paDetails = v;
    ok = ok && mixerGetControlDetailsA(0, &cd, 0) == 0;
    DWORD before = v[0].dwValue;
    v[0].dwValue = v[1].dwValue = 30000;
    mixerSetControlDetails(0, &cd, 0);
    v[0].dwValue = 0;
    mixerGetControlDetailsA(0, &cd, 0);
    ok = ok && v[0].dwValue == 30000;
    v[0].dwValue = v[1].dwValue = before;
    mixerSetControlDetails(0, &cd, 0);
    check("mixer master volume round trip", ok);

    /* ACM: 22 kHz 8-bit mono to 44.1 kHz 16-bit stereo */
    WAVEFORMATEX src = { WAVE_FORMAT_PCM, 1, 22050, 22050, 1, 8, 0 };
    WAVEFORMATEX dst = { WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0 };
    HACMSTREAM as;
    ok = acmStreamOpen(&as, NULL, &src, &dst, NULL, 0, 0, 0) == 0;
    static BYTE in[2205];
    static BYTE out[2205 * 8 + 64];
    for (int i = 0; i < 2205; i++)
        in[i] = (BYTE)(i & 1 ? 200 : 56);
    DWORD need = 0;
    ok = ok && acmStreamSize(as, sizeof in, &need, ACM_STREAMSIZEF_SOURCE) == 0 && need <= sizeof out;
    ACMSTREAMHEADER sh;
    memset(&sh, 0, sizeof sh);
    sh.cbStruct = sizeof sh;
    sh.pbSrc = in;
    sh.cbSrcLength = sizeof in;
    sh.pbDst = out;
    sh.cbDstLength = sizeof out;
    ok = ok && acmStreamPrepareHeader(as, &sh, 0) == 0;
    ok = ok && acmStreamConvert(as, &sh, ACM_STREAMCONVERTF_START | ACM_STREAMCONVERTF_END) == 0;
    say("sndtest.exe: acm converted %u -> %u bytes (size estimate %u)", sh.cbSrcLengthUsed, sh.cbDstLengthUsed, need);
    ok = ok && sh.cbSrcLengthUsed == sizeof in && sh.cbDstLengthUsed >= 4410 * 4 - 8 && sh.cbDstLengthUsed <= need;
    acmStreamUnprepareHeader(as, &sh, 0);
    acmStreamClose(as, 0);
    check("ACM PCM conversion", ok);
    check("acmGetVersion", acmGetVersion() >= 0x03000000);

    JOYINFO ji;
    check("joystick unplugged", joyGetPos(0, &ji) == JOYERR_UNPLUGGED);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    say("sndtest.exe: starting");
    test_waveout();
    Sleep(500);
    test_dsound();
    Sleep(500);
    test_midi();
    Sleep(500);
    test_mmio_playsound();
    Sleep(500);
    test_mci();
    test_misc();
    /* the default system sound, asynchronously, then stopped */
    check("PlaySound SystemAsterisk async", PlaySoundA("SystemAsterisk", NULL, SND_ALIAS | SND_ASYNC));
    Sleep(300);
    PlaySoundA(NULL, NULL, 0);
    mark("win32 part done");
    say("sndtest.exe: finished, %d of %d checks failed", failures, checks);
    return failures;
}
