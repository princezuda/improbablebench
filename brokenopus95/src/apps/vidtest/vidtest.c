/* Video subsystem self test.
 *
 * The kernel starts it when C:\INFINITY\VIDTEST.CFG exists:
 *     make image TESTCFG="VIDTEST.CFG"
 * It works on the procedural clips in C:\INFINITY\MEDIA (tools/mkvideo.py)
 * and on VIDSUM.TXT, which carries a checksum of every reference frame (FNV-1a
 * over R, G, B of each pixel, top-down), so every decode below is checked bit
 * for bit rather than by eye:
 *
 *   1. every AVI through AVIFile + IGetFrame (AVIStreamGetFrame, 32 bpp)
 *   2. Cinepak and Video 1 straight through the ICM (ICLocate / ICDecompress)
 *   3. the audio streams (PCM, IMA ADPCM, MS ADPCM) through AVIStreamRead
 *   4. the AVIFile writer: five frames written, read back and compared
 *   5. MCI "avivideo" by string: status / info / capability / where, a seek
 *      and "update hdc" into a memory DC (the frame compared bit for bit),
 *      step, and a timed "play notify" into our own window at 2x
 *   6. MCI "mpegvideo" by string: the system stream, the elementary stream
 *      and the VideoCD .DAT (first frame compared), and an audio-only .MP2
 *   7. MCI by structure (mciSendCommand, MCI_DGV_OPEN_PARMS, play wait)
 *   8. MCIWnd and DrawDib
 * then leaves an AVI and an MPEG looping on screen for the screenshots.
 * Results go to OutputDebugString ("VIDTEST: ...") and to the window. */
#include <windows.h>
#include <mmsystem.h>
#include <digitalv.h>
#include <vfw.h>

BOOL WINAPI InfUserStartSystem(HWND shell);

#define MEDIA "C:\\INFINITY\\MEDIA\\"

static HWND main_wnd, panel_avi, panel_mpg, panel_dd, log_wnd;
static HINSTANCE inst;
static int failures, passes;
static char lines[48][96];
static int nlines;
static volatile UINT notify_code, notify_id;
static volatile BOOL got_notify;

/* ------------------------------------------------------------------ log */
static void logf(const char *fmt, ...)
{
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    lstrcpyA(b, "VIDTEST: ");
    wvsprintfA(b + 9, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
    if (nlines == 48) {
        memmove(lines[0], lines[1], sizeof lines[0] * 47);
        nlines--;
    }
    lstrcpynA(lines[nlines++], b + 9, sizeof lines[0]);
    if (log_wnd)
        InvalidateRect(log_wnd, NULL, TRUE);
}

static void result(BOOL ok, const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    if (ok)
        passes++;
    else
        failures++;
    logf("%s %s", ok ? "ok  " : "FAIL", b);
}

static void pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    do {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        Sleep(10);
    } while ((LONG)(GetTickCount() - end) < 0);
}

/* ------------------------------------------------------------------ reference checksums */
typedef struct {
    char name[16];
    int w, h, n;
    DWORD sum[64];
} REF;
static REF refs[16];
static int nrefs;

static DWORD hexval(const char **pp)
{
    DWORD v = 0;
    const char *p = *pp;
    for (;; p++) {
        char c = *p;
        if (c >= '0' && c <= '9')
            v = v * 16 + c - '0';
        else if (c >= 'a' && c <= 'f')
            v = v * 16 + c - 'a' + 10;
        else
            break;
    }
    *pp = p;
    return v;
}

static int decval(const char **pp)
{
    int v = 0;
    const char *p = *pp;
    while (*p >= '0' && *p <= '9')
        v = v * 10 + *p++ - '0';
    *pp = p;
    return v;
}

static void load_refs(void)
{
    HANDLE h = CreateFileA(MEDIA "VIDSUM.TXT", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        result(FALSE, "no " MEDIA "VIDSUM.TXT");
        return;
    }
    static char text[16384];
    DWORD got = 0;
    ReadFile(h, text, sizeof text - 1, &got, NULL);
    CloseHandle(h);
    text[got] = 0;
    const char *p = text;
    while (*p && nrefs < 16) {
        REF *r = &refs[nrefs];
        int k = 0;
        while (*p && *p != ' ' && k < 15)
            r->name[k++] = *p++;
        r->name[k] = 0;
        while (*p == ' ') p++;
        r->w = decval(&p);
        while (*p == ' ') p++;
        r->h = decval(&p);
        while (*p == ' ') p++;
        r->n = decval(&p);
        for (k = 0; k < r->n && k < 64; k++) {
            while (*p == ' ') p++;
            r->sum[k] = hexval(&p);
        }
        while (*p && *p != '\n') p++;
        while (*p == '\r' || *p == '\n') p++;
        if (r->name[0])
            nrefs++;
    }
    logf("%d reference clips in VIDSUM.TXT", nrefs);
}

static REF *ref_for(const char *name)
{
    for (int i = 0; i < nrefs; i++)
        if (!lstrcmpiA(refs[i].name, name))
            return &refs[i];
    return NULL;
}

#define FNV0 0x811C9DC5u
static DWORD fnv(DWORD h, BYTE v) { return (h ^ v) * 0x01000193u; }

/* checksum of a packed DIB (header, colour table, bits) or of a header + separate bits */
static DWORD hash_dib(const BITMAPINFOHEADER *bi, const BYTE *bits)
{
    int w = bi->biWidth, h = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    int bpp = bi->biBitCount;
    const RGBQUAD *pal = (const RGBQUAD *)((const BYTE *)bi + bi->biSize);
    if (!bits) {
        int ncol = bpp <= 8 ? (bi->biClrUsed ? (int)bi->biClrUsed : 1 << bpp) : 0;
        bits = (const BYTE *)pal + ncol * 4 + (bi->biCompression == BI_BITFIELDS ? 12 : 0);
    }
    int stride = ((w * bpp + 31) / 32) * 4;
    DWORD s = FNV0;
    for (int y = 0; y < h; y++) {
        const BYTE *row = bits + (size_t)(bi->biHeight < 0 ? y : h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            BYTE r, g, b;
            if (bpp == 32)
                b = row[x * 4], g = row[x * 4 + 1], r = row[x * 4 + 2];
            else if (bpp == 24)
                b = row[x * 3], g = row[x * 3 + 1], r = row[x * 3 + 2];
            else if (bpp == 8)
                b = pal[row[x]].rgbBlue, g = pal[row[x]].rgbGreen, r = pal[row[x]].rgbRed;
            else
                return 0;
            s = fnv(fnv(fnv(s, r), g), b);
        }
    }
    return s;
}

/* ------------------------------------------------------------------ 1. AVIFile + IGetFrame */
static void test_getframe(const REF *r)
{
    char path[MAX_PATH];
    wsprintfA(path, MEDIA "%s", r->name);
    PAVIFILE pf;
    HRESULT hr = AVIFileOpenA(&pf, path, OF_READ | OF_SHARE_DENY_WRITE, NULL);
    if (hr) {
        result(FALSE, "AVIFileOpen %s: %08x", r->name, (unsigned)hr);
        return;
    }
    AVIFILEINFOA fi;
    AVIFileInfoA(pf, &fi, sizeof fi);
    PAVISTREAM ps;
    hr = AVIFileGetStream(pf, &ps, streamtypeVIDEO, 0);
    if (hr) {
        result(FALSE, "%s: no video stream (%08x)", r->name, (unsigned)hr);
        AVIFileRelease(pf);
        return;
    }
    AVISTREAMINFOA si;
    AVIStreamInfoA(ps, &si, sizeof si);
    LONG start = AVIStreamStart(ps), len = AVIStreamLength(ps);
    BITMAPINFOHEADER want;
    memset(&want, 0, sizeof want);
    want.biSize = sizeof want;
    want.biWidth = r->w;
    want.biHeight = -r->h;
    want.biPlanes = 1;
    want.biBitCount = 32;
    want.biCompression = BI_RGB;
    PGETFRAME gf = AVIStreamGetFrameOpen(ps, &want);
    if (!gf) {
        result(FALSE, "%s: AVIStreamGetFrameOpen refused 32 bpp", r->name);
    } else {
        int good = 0, n = len < r->n ? len : r->n, first_bad = -1;
        DWORD t0 = GetTickCount();
        for (int k = 0; k < n; k++) {
            BITMAPINFOHEADER *bi = AVIStreamGetFrame(gf, start + k);
            DWORD s = bi ? hash_dib(bi, NULL) : 0;
            if (s == r->sum[k])
                good++;
            else if (first_bad < 0)
                first_bad = k;
        }
        DWORD dt = GetTickCount() - t0;
        char fcc[5];
        memcpy(fcc, &si.fccHandler, 4);
        fcc[4] = 0;
        for (int i = 0; i < 4; i++)
            if (fcc[i] < ' ')
                fcc[i] = ' ';
        result(good == n && len == r->n, "GetFrame %-12s '%s' %dx%d %ld frames: %d/%d bit exact, %u ms/frame%s", r->name,
               fcc, (int)(si.rcFrame.right - si.rcFrame.left), (int)(si.rcFrame.bottom - si.rcFrame.top), len, good, n,
               (unsigned)(n ? dt / n : 0), first_bad >= 0 ? " (first mismatch below)" : "");
        if (first_bad >= 0)
            logf("     frame %d differs", first_bad);
        /* random access: a late frame first, then an early one (key frame logic) */
        if (n > 4) {
            BITMAPINFOHEADER *bi = AVIStreamGetFrame(gf, start + n - 1);
            BOOL ok = bi && hash_dib(bi, NULL) == r->sum[n - 1];
            bi = AVIStreamGetFrame(gf, start + 1);
            ok = ok && bi && hash_dib(bi, NULL) == r->sum[1];
            result(ok, "GetFrame %-12s random access (frame %d then frame 1)", r->name, n - 1);
        }
        AVIStreamGetFrameClose(gf);
    }
    AVIStreamRelease(ps);
    AVIFileRelease(pf);
}

/* ------------------------------------------------------------------ 2. the ICM directly */
static void test_icm(const REF *r)
{
    char path[MAX_PATH];
    wsprintfA(path, MEDIA "%s", r->name);
    PAVISTREAM ps;
    if (AVIStreamOpenFromFileA(&ps, path, streamtypeVIDEO, 0, OF_READ, NULL)) {
        result(FALSE, "AVIStreamOpenFromFile %s", r->name);
        return;
    }
    LONG cb = 0;
    AVIStreamReadFormat(ps, 0, NULL, &cb);
    BITMAPINFOHEADER *in = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb + 1024);
    AVIStreamReadFormat(ps, 0, in, &cb);
    BITMAPINFOHEADER out;
    memset(&out, 0, sizeof out);
    out.biSize = sizeof out;
    out.biWidth = in->biWidth;
    out.biHeight = in->biHeight;
    out.biPlanes = 1;
    out.biBitCount = 32;
    out.biSizeImage = in->biWidth * 4 * in->biHeight;
    HIC hic = ICLocate(ICTYPE_VIDEO, 0, in, &out, ICMODE_DECOMPRESS);
    if (!hic) {
        result(FALSE, "ICLocate %s: no decompressor", r->name);
    } else {
        ICINFO ii;
        memset(&ii, 0, sizeof ii);
        ICGetInfo(hic, &ii, sizeof ii);
        char desc[64];
        WideCharToMultiByte(CP_ACP, 0, ii.szDescription, -1, desc, sizeof desc, NULL, NULL);
        BYTE *bits = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, out.biSizeImage);
        BYTE *data = HeapAlloc(GetProcessHeap(), 0, 1 << 20);
        DWORD e = ICDecompressBegin(hic, in, &out);
        int good = 0, n = r->n;
        for (int k = 0; k < n && !e; k++) {
            LONG bytes = 0, samples = 0;
            AVIStreamRead(ps, k, 1, data, 1 << 20, &bytes, &samples);
            in->biSizeImage = bytes;
            if (bytes)
                e = ICDecompress(hic, 0, in, data, &out, bits);
            if (!e && hash_dib(&out, bits) == r->sum[k])
                good++;
        }
        ICDecompressEnd(hic);
        ICClose(hic);
        result(good == n, "ICDecompress %-12s via \"%s\": %d/%d bit exact", r->name, desc, good, n);
        HeapFree(GetProcessHeap(), 0, bits);
        HeapFree(GetProcessHeap(), 0, data);
    }
    HeapFree(GetProcessHeap(), 0, in);
    AVIStreamRelease(ps);
}

/* ------------------------------------------------------------------ 3. audio streams */
static void test_audio(const char *name, WORD tag)
{
    char path[MAX_PATH];
    wsprintfA(path, MEDIA "%s", name);
    PAVISTREAM ps;
    if (AVIStreamOpenFromFileA(&ps, path, streamtypeAUDIO, 0, OF_READ, NULL)) {
        result(FALSE, "%s: no audio stream", name);
        return;
    }
    BYTE fmt[256];
    LONG cb = sizeof fmt;
    AVIStreamReadFormat(ps, 0, fmt, &cb);
    WAVEFORMATEX *wf = (WAVEFORMATEX *)fmt;
    LONG len = AVIStreamLength(ps), total = 0, got_s = 0;
    static BYTE buf[65536];
    for (LONG pos = 0; pos < len;) {
        LONG bytes = 0, samples = 0;
        if (AVIStreamRead(ps, pos, AVISTREAMREAD_CONVENIENT, buf, sizeof buf, &bytes, &samples) || !samples)
            break;
        pos += samples;
        got_s += samples;
        total += bytes;
    }
    LONG ms = AVIStreamSampleToTime(ps, len);
    result(wf->wFormatTag == tag && got_s == len && total > 0,
           "audio %-12s tag %u, %u ch, %u Hz, block %u: %ld blocks / %ld bytes read, %ld ms", name, wf->wFormatTag,
           wf->nChannels, (unsigned)wf->nSamplesPerSec, wf->nBlockAlign, got_s, total, ms);
    AVIStreamRelease(ps);
}

/* ------------------------------------------------------------------ 4. writer */
static void test_writer(void)
{
    const int w = 40, h = 30, n = 5;
    const char *path = "C:\\INFINITY\\TEMP\\VTOUT.AVI";
    CreateDirectoryA("C:\\INFINITY\\TEMP", NULL);
    DeleteFileA(path);
    PAVIFILE pf;
    HRESULT hr = AVIFileOpenA(&pf, path, OF_CREATE | OF_WRITE, NULL);
    if (hr) {
        result(FALSE, "AVIFileOpen(OF_CREATE): %08x", (unsigned)hr);
        return;
    }
    AVISTREAMINFOA si;
    memset(&si, 0, sizeof si);
    si.fccType = streamtypeVIDEO;
    si.fccHandler = mmioFOURCC('D', 'I', 'B', ' ');
    si.dwScale = 1;
    si.dwRate = 10;
    si.dwSuggestedBufferSize = w * h * 3;
    SetRect(&si.rcFrame, 0, 0, w, h);
    lstrcpyA(si.szName, "Test pattern");
    PAVISTREAM ps;
    hr = AVIFileCreateStreamA(pf, &ps, &si);
    BITMAPINFOHEADER bi;
    memset(&bi, 0, sizeof bi);
    bi.biSize = sizeof bi;
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biSizeImage = w * h * 3;
    if (!hr)
        hr = AVIStreamSetFormat(ps, 0, &bi, sizeof bi);
    static BYTE px[40 * 30 * 3];
    DWORD sums[5];
    for (int k = 0; k < n && !hr; k++) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                BYTE *p = px + ((h - 1 - y) * w + x) * 3;     /* bottom-up */
                p[2] = (BYTE)(x * 6 + k * 40);
                p[1] = (BYTE)(y * 8);
                p[0] = (BYTE)((x ^ y) * 5 + k);
            }
        sums[k] = hash_dib(&bi, px);
        hr = AVIStreamWrite(ps, k, 1, px, sizeof px, AVIIF_KEYFRAME, NULL, NULL);
    }
    if (ps)
        AVIStreamRelease(ps);
    AVIFileRelease(pf);
    if (hr) {
        result(FALSE, "AVIFile writer: %08x", (unsigned)hr);
        return;
    }
    int good = 0;
    LONG len = 0;
    if (!AVIStreamOpenFromFileA(&ps, path, streamtypeVIDEO, 0, OF_READ, NULL)) {
        len = AVIStreamLength(ps);
        PGETFRAME gf = AVIStreamGetFrameOpen(ps, NULL);
        for (int k = 0; gf && k < n; k++) {
            BITMAPINFOHEADER *b = AVIStreamGetFrame(gf, k);
            if (b && hash_dib(b, NULL) == sums[k])
                good++;
        }
        if (gf)
            AVIStreamGetFrameClose(gf);
        AVIStreamRelease(ps);
    }
    result(good == n && len == n, "AVIFile writer: %d frames written to %s, %d/%d read back exactly", n, path, good, n);
}

/* ------------------------------------------------------------------ MCI helpers */
static MCIERROR mci(const char *fmt, ...)
{
    char cmd[300], ret[128];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(cmd, fmt, ap);
    va_end(ap);
    ret[0] = 0;
    MCIERROR e = mciSendStringA(cmd, ret, sizeof ret, main_wnd);
    if (e) {
        char es[128];
        mciGetErrorStringA(e, es, sizeof es);
        result(FALSE, "\"%s\": %u %s", cmd, (unsigned)e, es);
    }
    return e;
}

/* a query whose answer must equal "want" (NULL: only logged) */
static void ask(const char *cmd, const char *want)
{
    char ret[128];
    ret[0] = 0;
    MCIERROR e = mciSendStringA(cmd, ret, sizeof ret, main_wnd);
    if (e) {
        char es[128];
        mciGetErrorStringA(e, es, sizeof es);
        result(FALSE, "\"%s\": %u %s", cmd, (unsigned)e, es);
    } else if (want)
        result(!lstrcmpiA(ret, want), "\"%s\" = \"%s\"%s%s", cmd, ret, lstrcmpiA(ret, want) ? ", want " : "",
               lstrcmpiA(ret, want) ? want : "");
    else
        logf("     \"%s\" = \"%s\"", cmd, ret);
}

static DWORD ask_num(const char *cmd)
{
    char ret[64];
    ret[0] = 0;
    if (mciSendStringA(cmd, ret, sizeof ret, main_wnd))
        return (DWORD)-1;
    DWORD v = 0;
    for (const char *p = ret; *p >= '0' && *p <= '9'; p++)
        v = v * 10 + *p - '0';
    return v;
}

/* seek, draw the current frame into a 32 bpp memory DC at native size and compare */
static void check_frame(const char *alias, const REF *r, int frame, const char *what)
{
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = r->w;
    bmi.bmiHeader.biHeight = -r->h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HDC sdc = GetDC(NULL);
    HDC dc = CreateCompatibleDC(sdc);
    HBITMAP bm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, sdc);
    if (!bm || !bits) {
        result(FALSE, "CreateDIBSection for %s", what);
        DeleteDC(dc);
        return;
    }
    HGDIOBJ old = SelectObject(dc, bm);
    memset(bits, 0x55, r->w * r->h * 4);
    char cmd[128];
    wsprintfA(cmd, "update %s hdc %u at 0 0 %d %d", alias, (unsigned)(UINT_PTR)dc, r->w, r->h);
    if (!mci("%s", cmd)) {
        GdiFlush();
        DWORD s = hash_dib(&bmi.bmiHeader, bits);
        result(s == r->sum[frame], "%s: \"update hdc\" of frame %d is bit exact (%08x)", what, frame, (unsigned)s);
    }
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

static BOOL wait_notify(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    while (!got_notify && (LONG)(GetTickCount() - end) < 0)
        pump(10);
    return got_notify;
}

static void timed_play(const char *alias, const char *extra, DWORD expect_ms, const char *what)
{
    got_notify = FALSE;
    DWORD t0 = GetTickCount();
    if (mci("play %s from 0 %s notify", alias, extra))
        return;
    char mode[32] = "";
    pump(150);
    char q[64];
    wsprintfA(q, "status %s mode", alias);
    mciSendStringA(q, mode, sizeof mode, NULL);
    BOOL ok = wait_notify(expect_ms * 3 + 3000);
    DWORD dt = GetTickCount() - t0;
    wsprintfA(q, "status %s frames skipped", alias);
    DWORD skipped = ask_num(q);
    result(ok && notify_code == MCI_NOTIFY_SUCCESSFUL && dt + 150 >= expect_ms && dt < expect_ms * 2 + 1500,
           "%s: played in %u ms (clip %u ms), mode while playing \"%s\", notify %u, %d frames dropped", what,
           (unsigned)dt, (unsigned)expect_ms, mode, ok ? notify_code : 0, (int)skipped);
}

/* ------------------------------------------------------------------ 5. MCI avivideo */
static void test_mci_avi(void)
{
    REF *r = ref_for("CINEPAK.AVI");
    if (!r)
        return;
    if (mci("open " MEDIA "CINEPAK.AVI alias avi1"))
        return;
    ask("status avi1 time format", "frames");
    char want[32];
    wsprintfA(want, "%d", r->n);
    ask("status avi1 length", want);
    ask("status avi1 frame rate", "15000");
    ask("capability avi1 device type", "digitalvideo");
    ask("capability avi1 has video", "true");
    ask("capability avi1 has audio", "true");
    ask("capability avi1 can stretch", "true");
    ask("info avi1 product", NULL);
    ask("where avi1 source", "0 0 160 120");
    ask("status avi1 mode", "stopped");
    char cmd[128];
    wsprintfA(cmd, "window avi1 handle %u", (unsigned)(UINT_PTR)panel_avi);
    mci("%s", cmd);
    ask("where avi1 destination", "0 0 160 120");
    mci("put avi1 destination at 0 0 320 240");
    ask("where avi1 destination", "0 0 320 240");
    wsprintfA(want, "%u", (unsigned)(UINT_PTR)panel_avi);
    ask("status avi1 window handle", want);
    mci("seek avi1 to 10");
    ask("status avi1 position", "10");
    check_frame("avi1", r, 10, "avivideo seek to 10");
    mci("seek avi1 to start");
    mci("step avi1 by 5");
    ask("status avi1 position", "5");
    mci("step avi1 reverse");
    ask("status avi1 position", "4");
    check_frame("avi1", r, 4, "avivideo step");
    mci("set avi1 time format ms");
    ask("status avi1 time format", "milliseconds");
    ask("status avi1 length", "3000");
    mci("set avi1 time format frames");
    mci("set avi1 audio all off");
    ask("status avi1 audio", "off");
    mci("set avi1 audio all on");
    ask("status avi1 audio", "on");
    timed_play("avi1", "", 3000, "avivideo CINEPAK.AVI (Cinepak + IMA ADPCM) at 2x in our window");
    wsprintfA(want, "%d", r->n);
    ask("status avi1 position", want);
    /* a superseded notification: play, then seek while it plays */
    got_notify = FALSE;
    mci("play avi1 from 0 notify");
    pump(300);
    mci("seek avi1 to 20");
    wait_notify(2000);
    result(got_notify && notify_code == MCI_NOTIFY_SUPERSEDED, "seek during play: notify %u (superseded %u)",
           got_notify ? notify_code : 0, MCI_NOTIFY_SUPERSEDED);
    check_frame("avi1", r, 20, "avivideo seek during play");
}

/* ------------------------------------------------------------------ 6. MCI mpegvideo */
static void test_mci_mpeg(void)
{
    REF *r = ref_for("DEMO.MPG");
    if (!r)
        return;
    char cmd[200];
    wsprintfA(cmd, "open " MEDIA "DEMO.MPG alias mpg1 style child parent %u", (unsigned)(UINT_PTR)panel_mpg);
    if (mci("%s", cmd))
        return;
    ask("status mpg1 time format", "milliseconds");
    ask("status mpg1 length", "1500");
    ask("capability mpg1 device type", "digitalvideo");
    ask("capability mpg1 has audio", "true");
    ask("where mpg1 source", "0 0 176 128");
    ask("info mpg1 product", NULL);
    mci("put mpg1 window at 0 0 352 256");
    mci("window mpg1 state show");
    ask("status mpg1 window visible", "true");
    mci("seek mpg1 to start");
    check_frame("mpg1", r, 0, "mpegvideo DEMO.MPG");
    mci("set mpg1 time format frames");
    wsprintfA(cmd, "%d", r->n);
    ask("status mpg1 length", cmd);
    mci("seek mpg1 to 13");
    check_frame("mpg1", r, 13, "mpegvideo seek to frame 13 (P picture)");
    mci("seek mpg1 to %d", r->n - 1);
    check_frame("mpg1", r, r->n - 1, "mpegvideo seek to the last frame");
    mci("seek mpg1 to 5");
    check_frame("mpg1", r, 5, "mpegvideo seek back to frame 5 (B picture)");
    mci("set mpg1 time format ms");
    timed_play("mpg1", "", 1500, "mpegvideo DEMO.MPG (MPEG-1 system, MP2 audio) at 2x");
    /* the elementary stream and the VideoCD file: open, length, first frame */
    static const char *const others[] = { "DEMO.M1V", "DEMO.DAT" };
    for (int i = 0; i < 2; i++) {
        REF *o = ref_for(others[i]);
        if (!o)
            continue;
        if (mci("open " MEDIA "%s alias mx", others[i]))
            continue;
        DWORD len = ask_num("status mx length");
        result(len >= 1400 && len <= 1600, "%s: length %u ms", others[i], (unsigned)len);
        mci("seek mx to start");
        check_frame("mx", o, 0, others[i]);
        mci("set mx time format frames");
        mci("seek mx to 30");
        check_frame("mx", o, 30, others[i]);
        mci("close mx");
    }
    /* audio only */
    if (!mci("open " MEDIA "DEMO.MP2 type mpegvideo alias mp2")) {
        ask("capability mp2 has video", "false");
        DWORD len = ask_num("status mp2 length");
        DWORD t0 = GetTickCount();
        MCIERROR e = mci("play mp2 wait");
        DWORD dt = GetTickCount() - t0;
        result(!e && dt + 100 >= len && dt < len * 2 + 1500, "DEMO.MP2 (layer II only): \"play wait\" %u ms of %u ms",
               (unsigned)dt, (unsigned)len);
        mci("close mp2");
    }
}

/* ------------------------------------------------------------------ 7. by structure */
static void test_mci_struct(void)
{
    MCI_DGV_OPEN_PARMSA op;
    memset(&op, 0, sizeof op);
    op.lpstrDeviceType = "avivideo";
    op.lpstrElementName = MEDIA "RLE8.AVI";
    op.lpstrAlias = "rle";
    op.dwStyle = WS_CHILD;
    op.hWndParent = panel_dd;
    MCIERROR e = mciSendCommandA(0, MCI_OPEN, MCI_OPEN_TYPE | MCI_OPEN_ELEMENT | MCI_OPEN_ALIAS | MCI_DGV_OPEN_WS |
                                 MCI_DGV_OPEN_PARENT, (DWORD_PTR)&op);
    if (e) {
        result(FALSE, "MCI_OPEN (structure) RLE8.AVI: %u", (unsigned)e);
        return;
    }
    MCIDEVICEID id = op.wDeviceID;
    MCI_DGV_STATUS_PARMSA st;
    memset(&st, 0, sizeof st);
    st.dwItem = MCI_STATUS_LENGTH;
    e = mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    MCI_DGV_STATUS_PARMSA hw;
    memset(&hw, 0, sizeof hw);
    hw.dwItem = MCI_DGV_STATUS_HWND;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&hw);
    HWND vw = (HWND)(UINT_PTR)hw.dwReturn;
    result(!e && st.dwReturn == 16 && vw && GetParent(vw) == panel_dd,
           "MCI_OPEN with MCI_DGV_OPEN_PARENT: device %u, length %u frames, window %p child of the panel: %s",
           (unsigned)id, (unsigned)st.dwReturn, vw, vw && GetParent(vw) == panel_dd ? "yes" : "no");
    MCI_DGV_RECT_PARMS rp;
    memset(&rp, 0, sizeof rp);
    SetRect(&rp.rc, 0, 0, 320, 240);
    mciSendCommandA(id, MCI_PUT, MCI_DGV_PUT_WINDOW | MCI_DGV_RECT, (DWORD_PTR)&rp);
    MCI_DGV_WINDOW_PARMSA wp;
    memset(&wp, 0, sizeof wp);
    wp.nCmdShow = SW_SHOW;
    mciSendCommandA(id, MCI_WINDOW, MCI_DGV_WINDOW_STATE, (DWORD_PTR)&wp);
    MCI_PLAY_PARMS pp;
    memset(&pp, 0, sizeof pp);
    DWORD t0 = GetTickCount();
    e = mciSendCommandA(id, MCI_PLAY, MCI_WAIT, (DWORD_PTR)&pp);
    DWORD dt = GetTickCount() - t0;
    memset(&st, 0, sizeof st);
    st.dwItem = MCI_STATUS_POSITION;
    mciSendCommandA(id, MCI_STATUS, MCI_STATUS_ITEM, (DWORD_PTR)&st);
    result(!e && st.dwReturn == 16 && dt >= 1400, "MCI_PLAY | MCI_WAIT RLE8.AVI (palette change, MS ADPCM): %u ms, at %u",
           (unsigned)dt, (unsigned)st.dwReturn);
    MCI_GENERIC_PARMS gp = { 0 };
    e = mciSendCommandA(id, MCI_CLOSE, 0, (DWORD_PTR)&gp);
    result(!e && !IsWindow(vw), "MCI_CLOSE: %u, window destroyed: %s", (unsigned)e, IsWindow(vw) ? "no" : "yes");
}

/* ------------------------------------------------------------------ 8. MCIWnd, DrawDib */
static HWND mciwnd;
static HDRAWDIB hdd;
static PGETFRAME dd_gf;
static PAVISTREAM dd_ps;
static int dd_frame;

static void test_mciwnd(void)
{
    mciwnd = MCIWndCreateA(main_wnd, inst, WS_CHILD | WS_VISIBLE | WS_BORDER | MCIWNDF_SHOWNAME | MCIWNDF_SHOWMODE,
                           MEDIA "CRAM16.AVI");
    if (!mciwnd) {
        result(FALSE, "MCIWndCreate");
        return;
    }
    SetWindowPos(mciwnd, NULL, 10, 290, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    LONG len = MCIWndGetLength(mciwnd);
    char dev[32] = "";
    MCIWndGetDevice(mciwnd, dev, sizeof dev);
    RECT r;
    GetWindowRect(mciwnd, &r);
    result(len == 16, "MCIWnd CRAM16.AVI: length %ld, device \"%s\", window %dx%d", len, dev, (int)(r.right - r.left),
           (int)(r.bottom - r.top));
    MCIWndSetRepeat(mciwnd, TRUE);
    MCIWndPlay(mciwnd);
}

static void test_drawdib(void)
{
    hdd = DrawDibOpen();
    if (AVIStreamOpenFromFileA(&dd_ps, MEDIA "RLE8.AVI", streamtypeVIDEO, 0, OF_READ, NULL)) {
        result(FALSE, "DrawDib: RLE8.AVI");
        return;
    }
    dd_gf = AVIStreamGetFrameOpen(dd_ps, NULL);         /* its own format: 8 bpp with the palette */
    BITMAPINFOHEADER *bi = dd_gf ? AVIStreamGetFrame(dd_gf, 8) : NULL;
    REF *r = ref_for("RLE8.AVI");
    result(hdd && bi && bi->biBitCount == 8 && r && hash_dib(bi, NULL) == r->sum[8],
           "DrawDib + GetFrame(NULL) RLE8.AVI frame 8: %d bpp, %d colours, bit exact", bi ? bi->biBitCount : 0,
           bi ? (int)bi->biClrUsed : 0);
    dd_frame = 8;
    InvalidateRect(panel_dd, NULL, FALSE);
}

/* ------------------------------------------------------------------ windows */
static LRESULT CALLBACK panel_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        if (h == panel_dd && hdd && dd_gf) {
            BITMAPINFOHEADER *bi = AVIStreamGetFrame(dd_gf, dd_frame);
            if (bi) {
                BYTE *bits = (BYTE *)bi + bi->biSize + bi->biClrUsed * 4;
                DrawDibDraw(hdd, dc, 0, 0, c.right, c.bottom, bi, bits, 0, 0, bi->biWidth, bi->biHeight, 0);
            }
        } else if (h == panel_avi) {
            char cmd[64];
            wsprintfA(cmd, "update avi1 hdc %u", (unsigned)(UINT_PTR)dc);
            FillRect(dc, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
            mciSendStringA(cmd, NULL, 0, NULL);
        } else
            FillRect(dc, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND)
        return 1;
    return DefWindowProcA(h, msg, wp, lp);
}

static LRESULT CALLBACK log_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        FillRect(dc, &c, (HBRUSH)GetStockObject(WHITE_BRUSH));
        SelectObject(dc, GetStockObject(ANSI_VAR_FONT));
        SetBkMode(dc, TRANSPARENT);
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        int lh = tm.tmHeight ? tm.tmHeight : 13;
        int first = nlines - c.bottom / lh;
        if (first < 0)
            first = 0;
        for (int i = first; i < nlines; i++) {
            SetTextColor(dc, lines[i][0] == 'F' ? RGB(192, 0, 0) : lines[i][0] == 'o' ? RGB(0, 110, 0) : RGB(0, 0, 0));
            TextOutA(dc, 4, (i - first) * lh, lines[i], lstrlenA(lines[i]));
        }
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static LRESULT CALLBACK main_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case MM_MCINOTIFY:
        notify_code = (UINT)wp;
        notify_id = (UINT)lp;
        got_notify = TRUE;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void make_windows(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpfnWndProc = main_proc;
    wc.lpszClassName = "VidTestMain";
    RegisterClassA(&wc);
    wc.lpfnWndProc = panel_proc;
    wc.lpszClassName = "VidTestPanel";
    wc.hbrBackground = NULL;
    RegisterClassA(&wc);
    wc.lpfnWndProc = log_proc;
    wc.lpszClassName = "VidTestLog";
    RegisterClassA(&wc);
    main_wnd = CreateWindowA("VidTestMain", "Video test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 8, 8, 1000, 720, NULL,
                             NULL, inst, NULL);
    panel_avi = CreateWindowA("VidTestPanel", "", WS_CHILD | WS_VISIBLE | WS_BORDER, 10, 10, 322, 242, main_wnd, NULL,
                              inst, NULL);
    panel_mpg = CreateWindowA("VidTestPanel", "", WS_CHILD | WS_VISIBLE | WS_BORDER, 342, 10, 354, 258, main_wnd,
                              NULL, inst, NULL);
    panel_dd = CreateWindowA("VidTestPanel", "", WS_CHILD | WS_VISIBLE | WS_BORDER, 342, 290, 322, 242, main_wnd, NULL,
                             inst, NULL);
    log_wnd = CreateWindowA("VidTestLog", "", WS_CHILD | WS_VISIBLE | WS_BORDER, 10, 540, 970, 140, main_wnd, NULL,
                            inst, NULL);
    ShowWindow(main_wnd, SW_SHOW);
    UpdateWindow(main_wnd);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmdline, int show)
{
    inst = hi;
    InfUserStartSystem(NULL);
    /* VIDTEST.CFG saying "player [file]" only starts the player on a clip, for screenshots:
     *     make image TESTCFG="VIDTEST.CFG=player"                                          */
    char cfg[MAX_PATH] = "";
    HANDLE ch = CreateFileA("C:\\INFINITY\\VIDTEST.CFG", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (ch != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        ReadFile(ch, cfg, sizeof cfg - 1, &got, NULL);
        CloseHandle(ch);
        cfg[got] = 0;
        for (int i = 0; cfg[i]; i++)
            if (cfg[i] == '\r' || cfg[i] == '\n')
                cfg[i] = 0;
    }
    if (!memcmp(cfg, "player", 6)) {
        char cmd[MAX_PATH + 64];
        wsprintfA(cmd, "C:\\INFINITY\\INFPLAY.EXE /play %s", cfg[6] == ' ' ? cfg + 7 : MEDIA "CINEPAK.AVI");
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        logf("started \"%s\": %s", cmd, ok ? "ok" : "failed");
        /* stay: this process started the window system */
        if (ok)
            WaitForSingleObject(pi.hProcess, INFINITE);
        for (;;)
            Sleep(60000);
    }
    make_windows();
    pump(200);
    DWORD v = VideoForWindowsVersion();
    logf("Video for Windows version %u.%u.%u", HIWORD(v) >> 8, HIWORD(v) & 255, LOWORD(v));
    ICINFO ii;
    for (int i = 0; ICInfo(ICTYPE_VIDEO, i, &ii); i++) {
        char d[64], fcc[5];
        WideCharToMultiByte(CP_ACP, 0, ii.szDescription, -1, d, sizeof d, NULL, NULL);
        memcpy(fcc, &ii.fccHandler, 4);
        fcc[4] = 0;
        logf("     codec %d: vidc.%s %s", i, fcc, d);
    }
    load_refs();
    AVIFileInit();
    for (int i = 0; i < nrefs; i++) {
        const char *n = refs[i].name;
        int l = lstrlenA(n);
        if (l > 4 && !lstrcmpiA(n + l - 4, ".AVI"))
            test_getframe(&refs[i]);
        pump(0);
    }
    if (ref_for("CINEPAK.AVI"))
        test_icm(ref_for("CINEPAK.AVI"));
    if (ref_for("CRAM16.AVI"))
        test_icm(ref_for("CRAM16.AVI"));
    test_audio("RAW24.AVI", WAVE_FORMAT_PCM);
    test_audio("CINEPAK.AVI", WAVE_FORMAT_IMA_ADPCM);
    test_audio("RLE8.AVI", WAVE_FORMAT_ADPCM);
    test_writer();
    pump(0);
    test_mci_avi();
    test_mci_mpeg();
    test_mci_struct();
    test_drawdib();
    test_mciwnd();
    /* leave the two players looping for the screenshots */
    mci("set avi1 audio all off");
    mci("play avi1 from 0 repeat");
    mci("set mpg1 audio all off");
    mci("play mpg1 from 0 repeat");
    logf("done: %d passed, %d failed", passes, failures);
    DWORD t_end = GetTickCount() + 600000;
    while ((LONG)(GetTickCount() - t_end) < 0) {
        pump(100);
        if (hdd && dd_gf && dd_ps) {
            static DWORD last;
            if (GetTickCount() - last > 100) {
                last = GetTickCount();
                dd_frame = (dd_frame + 1) % AVIStreamLength(dd_ps);
                InvalidateRect(panel_dd, NULL, FALSE);
            }
        }
    }
    mciSendStringA("close all", NULL, 0, NULL);
    return failures;
}
