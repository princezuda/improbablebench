/*
 * PlaySound / sndPlaySound. One sound plays at a time per process, on a
 * player thread (SND_ASYNC) or on the caller's thread (SND_SYNC). Sounds
 * come from memory, a WAVE resource, a file, or a system alias looked up in
 * the registry (HKCU\AppEvents\Schemes\Apps\.Default\<alias>\.Current) when
 * ADVAPI32 is available. When nothing can be found the built-in chime is
 * played unless SND_NODEFAULT is given.
 */
#include "winmm.h"

typedef struct {
    BYTE *own;                  /* allocation to free, if any */
    const BYTE *pcm;
    DWORD len;
    WAVEFORMATEX fmt;
    BOOL loop;
} SOUND;

static CRITICAL_SECTION ps_cs;
static volatile LONG ps_init;
static HANDLE ps_thread;
static volatile BOOL ps_stop;
static BYTE *chime;
static DWORD chime_size;

static void ps_setup(void)
{
    if (ps_init == 2)
        return;
    if (InterlockedCompareExchange(&ps_init, 1, 0) == 0) {
        InitializeCriticalSection(&ps_cs);
        ps_init = 2;
    } else {
        while (ps_init != 2)
            Sleep(0);
    }
}

static void wr16(BYTE *p, WORD v) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); }
static void wr32(BYTE *p, DWORD v) { wr16(p, (WORD)v); wr16(p + 2, (WORD)(v >> 16)); }

/* a RIFF WAVE image around 16-bit mono samples */
static BYTE *make_wave(DWORD rate, DWORD samples, DWORD *size)
{
    DWORD data = samples * 2;
    BYTE *p = mm_alloc(44 + data);
    if (!p)
        return NULL;
    memcpy(p, "RIFF", 4);
    wr32(p + 4, 36 + data);
    memcpy(p + 8, "WAVEfmt ", 8);
    wr32(p + 16, 16);
    wr16(p + 20, WAVE_FORMAT_PCM);
    wr16(p + 22, 1);
    wr32(p + 24, rate);
    wr32(p + 28, rate * 2);
    wr16(p + 32, 2);
    wr16(p + 34, 16);
    memcpy(p + 36, "data", 4);
    wr32(p + 40, data);
    *size = 44 + data;
    return p;
}

/* the default sound: two decaying partials, synthesised once with a
 * rotating-phasor oscillator */
static void make_chime(void)
{
    if (chime)
        return;
    const DWORD rate = 22050, n = rate * 45 / 100;
    DWORD size;
    BYTE *w = make_wave(rate, n, &size);
    if (!w)
        return;
    short *s = (short *)(w + 44);
    static const double freq[2] = { 1318.5, 1975.5 }, amp[2] = { 9000.0, 4500.0 };
    double c[2], sn[2], x[2], y[2];
    for (int k = 0; k < 2; k++) {
        /* cos/sin of the per-sample angle by series (small angle) */
        double a = 2 * 3.14159265358979 * freq[k] / rate, a2 = a * a;
        c[k] = 1 - a2 / 2 + a2 * a2 / 24 - a2 * a2 * a2 / 720;
        sn[k] = a - a * a2 / 6 + a * a2 * a2 / 120 - a * a2 * a2 * a2 / 5040;
        x[k] = 1;
        y[k] = 0;
    }
    double env = 1.0, decay = 0.99975;
    for (DWORD i = 0; i < n; i++) {
        double v = 0;
        for (int k = 0; k < 2; k++) {
            double nx = x[k] * c[k] - y[k] * sn[k];
            y[k] = x[k] * sn[k] + y[k] * c[k];
            x[k] = nx;
            v += y[k] * amp[k] * (k ? env * env : env);
        }
        double attack = i < 64 ? i / 64.0 : 1.0;
        s[i] = (short)(int)(v * attack);
        env *= decay;
    }
    chime = w;
    chime_size = size;
}

/* ------------------------------------------------------------------ locating a sound */
typedef LONG(WINAPI *REGOPEN)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI *REGQUERY)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *REGCLOSE)(HKEY);

static BOOL alias_file(const char *alias, char *path, DWORD n)
{
    HMODULE adv = GetModuleHandleA("ADVAPI32.DLL");
    if (!adv)
        adv = LoadLibraryA("ADVAPI32.DLL");
    if (!adv)
        return FALSE;
    REGOPEN ro = (REGOPEN)GetProcAddress(adv, "RegOpenKeyExA");
    REGQUERY rq = (REGQUERY)GetProcAddress(adv, "RegQueryValueExA");
    REGCLOSE rc = (REGCLOSE)GetProcAddress(adv, "RegCloseKey");
    if (!ro || !rq || !rc)
        return FALSE;
    char key[256];
    rtl_snprintf(key, sizeof key, "AppEvents\\Schemes\\Apps\\.Default\\%s\\.Current", alias);
    HKEY k;
    if (ro(HKEY_CURRENT_USER, key, 0, KEY_READ, &k))
        return FALSE;
    DWORD type = 0, len = n;
    LONG r = rq(k, NULL, NULL, &type, (LPBYTE)path, &len);
    rc(k);
    return r == 0 && (type == REG_SZ || type == REG_EXPAND_SZ) && len > 1 && path[0];
}

static const char *alias_from_id(LPCSTR id)
{
    switch ((UINT_PTR)id) {
    case SND_ALIAS_SYSTEMASTERISK: return "SystemAsterisk";
    case SND_ALIAS_SYSTEMQUESTION: return "SystemQuestion";
    case SND_ALIAS_SYSTEMHAND: return "SystemHand";
    case SND_ALIAS_SYSTEMEXIT: return "SystemExit";
    case SND_ALIAS_SYSTEMSTART: return "SystemStart";
    case SND_ALIAS_SYSTEMWELCOME: return "SystemWelcome";
    case SND_ALIAS_SYSTEMEXCLAMATION: return "SystemExclamation";
    case SND_ALIAS_SYSTEMDEFAULT: return "SystemDefault";
    }
    return NULL;
}

static BOOL from_image(SOUND *s, const BYTE *img, DWORD size)
{
    const WAVEFORMATEX *f;
    DWORD flen;
    if (!mm_parse_wave(img, size, &f, &flen, &s->pcm, &s->len))
        return FALSE;
    memset(&s->fmt, 0, sizeof s->fmt);
    memcpy(&s->fmt, f, MIN(flen, (DWORD)sizeof(PCMWAVEFORMAT)));
    s->fmt.nBlockAlign = s->fmt.nChannels * s->fmt.wBitsPerSample / 8;
    return mm_format_supported(&s->fmt);
}

static BOOL from_file(SOUND *s, const char *path)
{
    BYTE *d;
    DWORD n;
    if (!mm_read_file(path, &d, &n))
        return FALSE;
    if (!from_image(s, d, n)) {
        mm_free(d);
        return FALSE;
    }
    s->own = d;
    return TRUE;
}

static BOOL from_alias(SOUND *s, const char *alias, BOOL dflt)
{
    char path[MAX_PATH];
    if (alias_file(alias, path, sizeof path) && from_file(s, path))
        return TRUE;
    if (!dflt && mm_stricmp(alias, "SystemDefault") && mm_stricmp(alias, ".Default") &&
        mm_strnicmp(alias, "System", 6))
        return FALSE;
    make_chime();
    return chime && from_image(s, chime, chime_size);
}

/* ------------------------------------------------------------------ playing */
static void play(SOUND *s)
{
    u32 ks = SYSCALL(SYS_WAVE_OPEN, s->fmt.nSamplesPerSec, s->fmt.nChannels, s->fmt.wBitsPerSample);
    if (!SYSERR(ks)) {
        DWORD block = s->fmt.nBlockAlign ? s->fmt.nBlockAlign : 1;
        DWORD len = s->len - s->len % block;
        do {
            for (DWORD off = 0; off < len && !ps_stop;) {
                u32 r = SYSCALL(SYS_WAVE_WRITE, ks, (u32)(s->pcm + off), MIN(len - off, 8192u), 50);
                if (SYSERR(r))
                    break;
                off += r;
            }
        } while (s->loop && !ps_stop && len);
        for (;;) {
            u32 st[2] = { 0, 0 };
            SYSCALL(SYS_WAVE_STATUS, ks, (u32)st, 2);
            if (!st[1] || ps_stop)
                break;
            Sleep(10);
        }
        if (ps_stop)
            SYSCALL(SYS_WAVE_RESET, ks, 0);
        SYSCALL(SYS_WAVE_CLOSE, ks);
    }
    mm_free(s->own);
    mm_free(s);
}

static DWORD WINAPI player(LPVOID arg)
{
    play(arg);
    return 0;
}

static BOOL busy(void) { return ps_thread && WaitForSingleObject(ps_thread, 0) == WAIT_TIMEOUT; }

static void stop_current(void)
{
    if (!ps_thread)
        return;
    ps_stop = TRUE;
    WaitForSingleObject(ps_thread, 3000);
    CloseHandle(ps_thread);
    ps_thread = NULL;
    ps_stop = FALSE;
}

BOOL WINAPI PlaySoundA(LPCSTR name, HMODULE mod, DWORD flags)
{
    ps_setup();
    EnterCriticalSection(&ps_cs);
    if (!name || (flags & SND_PURGE)) {
        stop_current();
        LeaveCriticalSection(&ps_cs);
        return TRUE;
    }
    if ((flags & SND_NOSTOP) && busy()) {
        LeaveCriticalSection(&ps_cs);
        return FALSE;
    }
    SOUND *s = mm_alloc(sizeof *s);
    BOOL found = FALSE;
    BOOL dflt = !(flags & SND_NODEFAULT);
    if (s) {
        if ((flags & SND_ALIAS_ID) == SND_ALIAS_ID) {
            const char *a = alias_from_id(name);
            found = a && from_alias(s, a, dflt);
        } else if ((flags & SND_RESOURCE) == SND_RESOURCE) {
            HRSRC r = FindResourceA(mod, name, "WAVE");
            HGLOBAL g = r ? LoadResource(mod, r) : NULL;
            const BYTE *p = g ? LockResource(g) : NULL;
            found = p && from_image(s, p, SizeofResource(mod, r));
        } else if (flags & SND_MEMORY) {
            found = from_image(s, (const BYTE *)name, 0x7FFFFFFF);
        } else if (flags & SND_FILENAME) {
            found = from_file(s, name);
        } else if (flags & SND_ALIAS) {
            found = from_alias(s, name, FALSE);
        } else {
            found = from_alias(s, name, FALSE) || from_file(s, name);
        }
        if (!found && dflt) {
            mm_free(s->own);
            memset(s, 0, sizeof *s);
            found = from_alias(s, "SystemDefault", TRUE);
        }
    }
    if (!found) {
        mm_free(s);
        LeaveCriticalSection(&ps_cs);
        return FALSE;
    }
    stop_current();
    s->loop = (flags & (SND_LOOP | SND_ASYNC)) == (SND_LOOP | SND_ASYNC);
    if (flags & SND_ASYNC) {
        if ((flags & SND_RESOURCE) == SND_MEMORY) {
            /* the caller may free its memory once we return: keep a copy */
            BYTE *copy = mm_alloc(s->len);
            if (copy) {
                memcpy(copy, s->pcm, s->len);
                mm_free(s->own);
                s->own = copy;
                s->pcm = copy;
            }
        }
        ps_thread = CreateThread(NULL, 0, player, s, 0, NULL);
        BOOL ok = ps_thread != NULL;
        if (!ok) {
            mm_free(s->own);
            mm_free(s);
        }
        LeaveCriticalSection(&ps_cs);
        return ok;
    }
    LeaveCriticalSection(&ps_cs);
    play(s);
    return TRUE;
}

static BOOL is_string_name(LPCWSTR name, DWORD flags)
{
    if (!name || (flags & SND_MEMORY) || (flags & SND_ALIAS_ID) == SND_ALIAS_ID)
        return FALSE;
    return (UINT_PTR)name >= 0x10000;
}

BOOL WINAPI PlaySoundW(LPCWSTR name, HMODULE mod, DWORD flags)
{
    if (!is_string_name(name, flags))
        return PlaySoundA((LPCSTR)name, mod, flags);
    char *a = mm_w2a_dup(name);
    BOOL r = PlaySoundA(a, mod, flags);
    mm_free(a);
    return r;
}

#undef PlaySound
BOOL WINAPI PlaySound(LPCSTR name, HMODULE mod, DWORD flags) { return PlaySoundA(name, mod, flags); }

BOOL WINAPI sndPlaySoundA(LPCSTR name, UINT flags)
{
    return PlaySoundA(name, NULL, flags & (SND_ASYNC | SND_NODEFAULT | SND_MEMORY | SND_LOOP | SND_NOSTOP));
}

BOOL WINAPI sndPlaySoundW(LPCWSTR name, UINT flags)
{
    return PlaySoundW(name, NULL, flags & (SND_ASYNC | SND_NODEFAULT | SND_MEMORY | SND_LOOP | SND_NOSTOP));
}
