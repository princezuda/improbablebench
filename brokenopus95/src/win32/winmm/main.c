/*
 * WINMM.DLL core: DLL entry, helpers shared by the multimedia modules,
 * callback delivery, installable-driver stubs and auxiliary audio (the
 * joystick functions are in joystick.c).
 *
 * USER32 is not imported: window and thread callbacks look up PostMessageA
 * and PostThreadMessageA the first time they are needed, so WINMM also works
 * in processes (and systems) without a window manager.
 */
#include "winmm.h"

static HANDLE heap;
static CRITICAL_SECTION biglock;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        heap = GetProcessHeap();
        InitializeCriticalSection(&biglock);
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

/* ------------------------------------------------------------------ helpers */
void *mm_alloc(size_t n) { return HeapAlloc(heap ? heap : GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void *mm_realloc(void *p, size_t n)
{
    if (!p)
        return mm_alloc(n);
    return HeapReAlloc(heap, HEAP_ZERO_MEMORY, p, n ? n : 1);
}
void mm_free(void *p)
{
    if (p)
        HeapFree(heap, 0, p);
}

char *mm_strdup(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *d = mm_alloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int mm_stricmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int d = lower((unsigned char)*a) - lower((unsigned char)*b);
        if (d || !*a)
            return d;
    }
}

int mm_strnicmp(const char *a, const char *b, int n)
{
    for (; n > 0; a++, b++, n--) {
        int d = lower((unsigned char)*a) - lower((unsigned char)*b);
        if (d || !*a)
            return d;
    }
    return 0;
}

void mm_strlcpy(char *d, const char *s, int n)
{
    if (n <= 0)
        return;
    int i = 0;
    if (s)
        for (; i < n - 1 && s[i]; i++)
            d[i] = s[i];
    d[i] = 0;
}

void mm_w2a(LPCWSTR w, char *a, int n)
{
    if (n <= 0)
        return;
    if (!w) {
        a[0] = 0;
        return;
    }
    if (!WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL))
        a[n - 1] = 0;
}

void mm_a2w(const char *a, LPWSTR w, int n)
{
    if (n <= 0)
        return;
    if (!a) {
        w[0] = 0;
        return;
    }
    if (!MultiByteToWideChar(CP_ACP, 0, a, -1, w, n))
        w[n - 1] = 0;
}

char *mm_w2a_dup(LPCWSTR w)
{
    if (!w)
        return NULL;
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0)
        n = 1;
    char *a = mm_alloc(n);
    if (a)
        mm_w2a(w, a, n);
    return a;
}

void mm_lock(void) { EnterCriticalSection(&biglock); }
void mm_unlock(void) { LeaveCriticalSection(&biglock); }

BOOL mm_read_file(const char *path, BYTE **data, DWORD *size)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD n = GetFileSize(f, NULL), got = 0;
    BYTE *p = n != INVALID_FILE_SIZE ? mm_alloc(n) : NULL;
    BOOL ok = p && ReadFile(f, p, n, &got, NULL) && got == n;
    CloseHandle(f);
    if (!ok) {
        mm_free(p);
        return FALSE;
    }
    *data = p;
    *size = n;
    return TRUE;
}

static DWORD rd32(const BYTE *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((DWORD)p[3] << 24); }

BOOL mm_parse_wave(const BYTE *data, DWORD size, const WAVEFORMATEX **fmt, DWORD *fmt_len, const BYTE **pcm,
                   DWORD *pcm_len)
{
    if (!data || size < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
        return FALSE;
    DWORD end = MIN(size, rd32(data + 4) + 8);
    const WAVEFORMATEX *f = NULL;
    DWORD flen = 0;
    for (DWORD pos = 12; pos + 8 <= end;) {
        DWORD len = rd32(data + pos + 4);
        const BYTE *body = data + pos + 8;
        if (len > end - pos - 8)
            len = end - pos - 8;            /* truncated file: take what is there */
        if (!memcmp(data + pos, "fmt ", 4) && len >= 14) {
            f = (const WAVEFORMATEX *)body;
            flen = len;
        } else if (!memcmp(data + pos, "data", 4) && f) {
            *fmt = f;
            *fmt_len = flen;
            *pcm = body;
            *pcm_len = len;
            return TRUE;
        }
        pos += 8 + len + (len & 1);
    }
    return FALSE;
}

BOOL mm_format_supported(const WAVEFORMATEX *f)
{
    if (!f || f->wFormatTag != WAVE_FORMAT_PCM)
        return FALSE;
    if (f->nChannels < 1 || f->nChannels > 2 || (f->wBitsPerSample != 8 && f->wBitsPerSample != 16))
        return FALSE;
    if (f->nSamplesPerSec < 4000 || f->nSamplesPerSec > 48000)
        return FALSE;
    return f->nBlockAlign == f->nChannels * f->wBitsPerSample / 8;
}

/* ------------------------------------------------------------------ callbacks */
typedef BOOL(WINAPI *POSTMSG)(HWND, UINT, WPARAM, LPARAM);
typedef BOOL(WINAPI *POSTTHREADMSG)(DWORD, UINT, WPARAM, LPARAM);
static POSTMSG post_message;
static POSTTHREADMSG post_thread_message;
static volatile LONG user_loaded;

static void load_user(void)
{
    if (user_loaded)
        return;
    HMODULE u = GetModuleHandleA("USER32.DLL");
    if (!u)
        u = LoadLibraryA("USER32.DLL");
    if (u) {
        post_message = (POSTMSG)GetProcAddress(u, "PostMessageA");
        post_thread_message = (POSTTHREADMSG)GetProcAddress(u, "PostThreadMessageA");
    }
    user_loaded = 1;
}

BOOL mm_post_message(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    load_user();
    return post_message ? post_message(h, msg, wp, lp) : FALSE;
}

BOOL mm_post_thread_message(DWORD tid, UINT msg, WPARAM wp, LPARAM lp)
{
    load_user();
    return post_thread_message ? post_thread_message(tid, msg, wp, lp) : FALSE;
}

BOOL APIENTRY DriverCallback(DWORD_PTR cb, DWORD flags, HDRVR dev, DWORD msg, DWORD_PTR user, DWORD_PTR p1,
                             DWORD_PTR p2)
{
    switch (flags & DCB_TYPEMASK) {
    case DCB_NULL:
        return TRUE;
    case DCB_WINDOW:
        return cb ? mm_post_message((HWND)cb, msg, (WPARAM)dev, (LPARAM)p1) : FALSE;
    case DCB_TASK:
        return cb ? mm_post_thread_message((DWORD)cb, msg, (WPARAM)dev, (LPARAM)p1) : FALSE;
    case DCB_FUNCTION:
        if (!cb)
            return FALSE;
        ((void(CALLBACK *)(HDRVR, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR))cb)(dev, msg, user, p1, p2);
        return TRUE;
    case DCB_EVENT:
        return cb ? SetEvent((HANDLE)cb) : FALSE;
    }
    return FALSE;
}

void mm_notify(DWORD open_flags, DWORD_PTR cb, HANDLE dev, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2)
{
    DriverCallback(cb, (open_flags >> 16) & DCB_TYPEMASK, (HDRVR)dev, msg, inst, p1, p2);
}

/* ------------------------------------------------------------------ misc */
UINT WINAPI mmsystemGetVersion(void) { return 0x030A; }

LRESULT WINAPI DefDriverProc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM lp1, LPARAM lp2)
{
    switch (msg) {
    case DRV_LOAD:
    case DRV_FREE:
    case DRV_OPEN:
    case DRV_CLOSE:
    case DRV_ENABLE:
    case DRV_DISABLE:
    case DRV_INSTALL:
    case DRV_REMOVE:
        return 1;
    case DRV_QUERYCONFIGURE:
        return 0;
    case DRV_CONFIGURE:
        return DRVCNF_OK;
    }
    return 0;
}

/* ------------------------------------------------------------------ auxiliary audio */
/* aux 0: the master output level of the mixer; aux 1 (with a CD-ROM drive):
 * CD audio, whose level is that of the CD stream in the mix */
#define AUX_CD 1
UINT WINAPI auxGetNumDevs(void) { return mm_cd_letter() ? 2 : 1; }

MMRESULT WINAPI auxGetDevCapsA(UINT_PTR id, LPAUXCAPSA caps, UINT size)
{
    if (id == (UINT_PTR)-1)
        id = 0;
    if (id != 0 && !(id == AUX_CD && mm_cd_letter()))
        return MMSYSERR_BADDEVICEID;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    AUXCAPSA c;
    memset(&c, 0, sizeof c);
    c.wMid = MM_MICROSOFT;
    c.wPid = id == AUX_CD ? 2 : 1;
    c.vDriverVersion = 0x0400;
    mm_strlcpy(c.szPname, id == AUX_CD ? "CD Audio" : "Infinity Master Volume", sizeof c.szPname);
    c.wTechnology = id == AUX_CD ? AUXCAPS_CDAUDIO : AUXCAPS_AUXIN;
    c.dwSupport = AUXCAPS_VOLUME | AUXCAPS_LRVOLUME;
    memcpy(caps, &c, MIN(size, sizeof c));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI auxGetDevCapsW(UINT_PTR id, LPAUXCAPSW caps, UINT size)
{
    AUXCAPSA a;
    MMRESULT r = auxGetDevCapsA(id, &a, sizeof a);
    if (r)
        return r;
    if (!caps)
        return MMSYSERR_INVALPARAM;
    AUXCAPSW w;
    memset(&w, 0, sizeof w);
    w.wMid = a.wMid;
    w.wPid = a.wPid;
    w.vDriverVersion = a.vDriverVersion;
    mm_a2w(a.szPname, w.szPname, MAXPNAMELEN);
    w.wTechnology = a.wTechnology;
    w.dwSupport = a.dwSupport;
    memcpy(caps, &w, MIN(size, sizeof w));
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI auxGetVolume(UINT id, LPDWORD vol)
{
    if (!vol)
        return MMSYSERR_INVALPARAM;
    if (id == AUX_CD)
        return mm_cd_aux_volume(FALSE, vol);
    if (id != 0 && id != (UINT)-1)
        return MMSYSERR_BADDEVICEID;
    *vol = ks_master();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI auxSetVolume(UINT id, DWORD vol)
{
    if (id == AUX_CD)
        return mm_cd_aux_volume(TRUE, &vol);
    if (id != 0 && id != (UINT)-1)
        return MMSYSERR_BADDEVICEID;
    ks_set_master(vol & 0xFFFF, vol >> 16);
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI auxOutMessage(UINT id, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    return id > (mm_cd_letter() ? 1u : 0u) ? MMSYSERR_BADDEVICEID : MMSYSERR_NOTSUPPORTED;
}

/* joystick: joystick.c */
