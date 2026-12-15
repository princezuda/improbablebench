/*
 * The MCI digital-video engine (see engine.h). Threading: the caller's
 * thread (inside WINMM's mciSendCommand) only records requests and waits for
 * the worker to acknowledge them; the worker thread owns the default and
 * full-screen windows, decodes, draws, feeds waveOut and posts the
 * notifications. The caller never waits on anything that needs its own
 * message queue, so "play wait" and drawing into the caller's window work.
 */
#include "engine.h"

#define DEV_MAGIC 0x4D434944u      /* "DICM" */
#define NBUF 6
#define BUF_MS 90

enum { C_PLAY = 1, C_STOP = 2, C_PAUSE = 4, C_RESUME = 8, C_SEEK = 16, C_REDRAW = 32, C_QUIT = 64, C_WINDOW = 128,
       C_PUTWIN = 256 };

typedef struct dev {
    DWORD magic;
    const eng_driver *drv;
    MCIDEVICEID id;
    media *m;
    char path[MAX_PATH];
    CRITICAL_SECTION cs, pic;
    HANDLE thread, wake, ack, done;
    DWORD tid;                  /* the worker thread */
    volatile LONG req, reqseq, doneseq;
    /* state (cs) */
    UINT mode;
    vs64 pos_us;                /* position when not playing */
    vs64 from_us, to_us, seek_us;
    BOOL repeat, fullscreen, reverse;
    HWND notify;                /* the pending play notification */
    DWORD timefmt;
    BOOL audio_on, video_on;
    DWORD speed;
    /* windows */
    HWND defwnd, appwnd, fswnd;
    int show_cmd;               /* pending ShowWindow for the default window, -1 none */
    char caption[128];
    BOOL caption_set;
    RECT putwin;                /* pending window rectangle (x, y, w, h) */
    DWORD wstyle;
    HWND parent;
    RECT src, dst;              /* x, y, w, h */
    BOOL dst_set, src_set;
    vu32 *scratch;
    int scratch_size;
    /* playback (worker) */
    HWAVEOUT wo;
    WAVEHDR hdr[NBUF];
    vs16 *abuf[NBUF];
    int abuf_frames;
    BOOL audio_eof, wave_ok;
    DWORD t0;                   /* tick clock origin */
    vs64 clock0;                /* media time at t0 / at wave position 0 */
    DWORD last_wpos, last_wpos_tick;
    BOOL paused;
    DWORD pause_tick;
    vs64 cur_us;                /* current clock while playing */
    vu32 skipped;
} dev;

static HINSTANCE eng_inst;

void *eng_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void eng_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
void *vc_malloc(size_t n) { return eng_alloc(n); }
void vc_free(void *p) { eng_free(p); }

vs64 eng_frame_us(const media *m, vs64 k)
{
    if (!m->fps_num)
        return 0;
    vs64 x = (vs64)m->fps_den * 1000000;
    return (k * x + m->fps_num - 1) / m->fps_num;
}

vs64 eng_us_frame(const media *m, vs64 us)
{
    if (!m->fps_den)
        return 0;
    return us * m->fps_num / ((vs64)m->fps_den * 1000000);
}

static vs64 frame_len_us(const media *m) { return m->fps_num ? (vs64)m->fps_den * 1000000 / m->fps_num : 40000; }

/* ------------------------------------------------------------------ units */
static vs64 to_us(dev *d, DWORD v) { return d->timefmt == MCI_FORMAT_FRAMES ? eng_frame_us(d->m, v) : (vs64)v * 1000; }
static DWORD from_us(dev *d, vs64 us)
{
    if (us < 0)
        us = 0;
    return d->timefmt == MCI_FORMAT_FRAMES ? (DWORD)eng_us_frame(d->m, us) : (DWORD)(us / 1000);
}
static DWORD length_units(dev *d)
{
    if (d->timefmt == MCI_FORMAT_FRAMES)
        return d->m->nframes;
    return (DWORD)(d->m->length_us / 1000);
}

/* ------------------------------------------------------------------ requests to the worker */
/* Wait for an object in the caller's thread while still answering messages
 * other threads send to it: the worker creates, moves and destroys windows
 * that are children of the caller's, and those send WM_PARENTNOTIFY and
 * friends back to this thread. A plain wait would deadlock on them. */
static DWORD eng_wait(HANDLE h, DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    for (;;) {
        LONG left = (LONG)(end - GetTickCount());
        if (left < 0)
            left = 0;
        DWORD r = MsgWaitForMultipleObjects(1, &h, FALSE, (DWORD)left, QS_SENDMESSAGE);
        if (r != WAIT_OBJECT_0 + 1)
            return r;
        MSG m;
        PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE);     /* serves the sent messages */
        GetQueueStatus(QS_SENDMESSAGE);                 /* and clears their "changed" bit */
        if (!left)
            return WaitForSingleObject(h, 0);
    }
}

static void request(dev *d, LONG what, BOOL wait)
{
    EnterCriticalSection(&d->cs);
    d->req |= what;
    LONG seq = ++d->reqseq;
    LeaveCriticalSection(&d->cs);
    SetEvent(d->wake);
    if (!wait || GetCurrentThreadId() == d->tid)
        return;
    while (d->doneseq < seq)
        if (eng_wait(d->ack, 2000) == WAIT_TIMEOUT && WaitForSingleObject(d->thread, 0) == WAIT_OBJECT_0)
            break;
}

/* ------------------------------------------------------------------ drawing */
static HWND target(dev *d)
{
    if (d->fswnd)
        return d->fswnd;
    return d->appwnd ? d->appwnd : d->defwnd;
}

static void dest_rect(dev *d, HWND w, RECT *r)
{
    media *m = d->m;
    if (w == d->fswnd) {
        int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        int z = 1;
        while ((z + 1) * m->w <= sw && (z + 1) * m->h <= sh)
            z++;
        int dw = m->w * z, dh = m->h * z;
        if (dw > sw || dh > sh) {
            dw = sw;
            dh = m->h * sw / (m->w ? m->w : 1);
        }
        SetRect(r, (sw - dw) / 2, (sh - dh) / 2, dw, dh);
        return;
    }
    if (d->dst_set) {
        *r = d->dst;
        return;
    }
    if (w == d->defwnd) {
        RECT c;
        GetClientRect(w, &c);
        SetRect(r, 0, 0, c.right, c.bottom);
        return;
    }
    SetRect(r, 0, 0, m->w, m->h);
}

static void blit(dev *d, HDC dc, RECT *dr)
{
    media *m = d->m;
    if (!m->has_video || !m->have_picture || dr->right <= 0 || dr->bottom <= 0)
        return;
    int sx = 0, sy = 0, sw = m->w, sh = m->h;
    if (d->src_set) {
        sx = d->src.left;
        sy = d->src.top;
        sw = d->src.right;
        sh = d->src.bottom;
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
        if (sx + sw > m->w) sw = m->w - sx;
        if (sy + sh > m->h) sh = m->h - sy;
        if (sw <= 0 || sh <= 0)
            return;
    }
    int dx = dr->right, dy = dr->bottom;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    EnterCriticalSection(&d->pic);
    if (dx == sw && dy == sh && sx == 0 && sw == m->w) {
        bmi.bmiHeader.biWidth = m->w;
        bmi.bmiHeader.biHeight = -dy;
        SetDIBitsToDevice(dc, dr->left, dr->top, dx, dy, 0, 0, 0, dy, m->rgb + (size_t)sy * m->w, &bmi,
                          DIB_RGB_COLORS);
        LeaveCriticalSection(&d->pic);
        return;
    }
    if (d->scratch_size < dx * dy) {
        eng_free(d->scratch);
        d->scratch = eng_alloc((size_t)dx * dy * 4 + dx * 4);
        d->scratch_size = d->scratch ? dx * dy : 0;
        if (!d->scratch) {
            LeaveCriticalSection(&d->pic);
            return;
        }
    }
    vu32 *out = d->scratch;
    int *xmap = (int *)(out + dx * dy);
    for (int i = 0; i < dx; i++)
        xmap[i] = sx + (int)((vs64)i * sw / dx);
    int prev = -1;
    for (int j = 0; j < dy; j++) {
        int yy = sy + (int)((vs64)j * sh / dy);
        vu32 *o = out + (size_t)j * dx;
        if (yy == prev) {
            memcpy(o, o - dx, dx * 4);
            continue;
        }
        const vu32 *s = m->rgb + (size_t)yy * m->w;
        for (int i = 0; i < dx; i++)
            o[i] = s[xmap[i]];
        prev = yy;
    }
    bmi.bmiHeader.biWidth = dx;
    bmi.bmiHeader.biHeight = -dy;
    SetDIBitsToDevice(dc, dr->left, dr->top, dx, dy, 0, 0, 0, dy, out, &bmi, DIB_RGB_COLORS);
    LeaveCriticalSection(&d->pic);
}

static void draw(dev *d)
{
    if (!d->video_on)
        return;
    HWND w = target(d);
    if (!w || !IsWindow(w) || !IsWindowVisible(w))
        return;
    HDC dc = GetDC(w);
    if (!dc)
        return;
    RECT r;
    dest_rect(d, w, &r);
    blit(d, dc, &r);
    ReleaseDC(w, dc);
}

/* ------------------------------------------------------------------ windows (worker thread) */
static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    dev *d = (dev *)GetWindowLongA(h, GWL_USERDATA);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (d) {
            RECT c, r;
            GetClientRect(h, &c);
            dest_rect(d, h, &r);
            /* black around the picture */
            HBRUSH b = (HBRUSH)GetStockObject(BLACK_BRUSH);
            RECT t = { 0, 0, c.right, r.top };
            FillRect(dc, &t, b);
            SetRect(&t, 0, r.top + r.bottom, c.right, c.bottom);
            FillRect(dc, &t, b);
            SetRect(&t, 0, r.top, r.left, r.top + r.bottom);
            FillRect(dc, &t, b);
            SetRect(&t, r.left + r.right, r.top, c.right, r.top + r.bottom);
            FillRect(dc, &t, b);
            if (d->m->have_picture && d->video_on)
                blit(d, dc, &r);
            else {
                SetRect(&t, r.left, r.top, r.left + r.right, r.top + r.bottom);
                FillRect(dc, &t, b);
            }
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        if (d && h == d->defwnd) {
            ShowWindow(h, SW_HIDE);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        /* any key or click ends full-screen playback */
        if (d && h == d->fswnd) {
            EnterCriticalSection(&d->cs);
            d->req |= C_STOP;
            LeaveCriticalSection(&d->cs);
            SetEvent(d->wake);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (d && h == d->fswnd) {
            SetCursor(NULL);
            return TRUE;
        }
        break;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void register_class(const char *name)
{
    WNDCLASSA wc;
    if (GetClassInfoA(eng_inst, name, &wc))
        return;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = eng_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.lpszClassName = name;
    RegisterClassA(&wc);
}

static void create_default_window(dev *d)
{
    register_class(d->drv->wndclass);
    DWORD style = d->wstyle ? d->wstyle : WS_OVERLAPPEDWINDOW;
    int w = d->m->has_video ? d->m->w : 240, h = d->m->has_video ? d->m->h : 0;
    RECT r = { 0, 0, w, h };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    const char *base = d->path;
    for (const char *p = d->path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            base = p + 1;
    d->defwnd = CreateWindowExA(0, d->drv->wndclass, base, style & ~WS_VISIBLE,
                                (style & WS_CHILD) ? 0 : CW_USEDEFAULT, 0, r.right - r.left, r.bottom - r.top,
                                d->parent, NULL, eng_inst, NULL);
    if (d->defwnd)
        SetWindowLongA(d->defwnd, GWL_USERDATA, (LONG)d);
}

static void fullscreen_on(dev *d)
{
    if (d->fswnd || !d->m->has_video)
        return;
    register_class(d->drv->wndclass);
    d->fswnd = CreateWindowExA(WS_EX_TOPMOST, d->drv->wndclass, "", WS_POPUP, 0, 0, GetSystemMetrics(SM_CXSCREEN),
                               GetSystemMetrics(SM_CYSCREEN), NULL, NULL, eng_inst, NULL);
    if (d->fswnd) {
        SetWindowLongA(d->fswnd, GWL_USERDATA, (LONG)d);
        ShowWindow(d->fswnd, SW_SHOW);
        SetForegroundWindow(d->fswnd);
        SetFocus(d->fswnd);
        UpdateWindow(d->fswnd);
    }
}

static void fullscreen_off(dev *d)
{
    if (!d->fswnd)
        return;
    DestroyWindow(d->fswnd);
    d->fswnd = NULL;
}

/* ------------------------------------------------------------------ audio */
typedef MMRESULT(WINAPI *WOOPEN)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);

static void audio_close(dev *d)
{
    if (!d->wo)
        return;
    waveOutReset(d->wo);
    for (int i = 0; i < NBUF; i++)
        if (d->hdr[i].dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(d->wo, &d->hdr[i], sizeof d->hdr[i]);
    waveOutClose(d->wo);
    d->wo = NULL;
}

static void audio_fill(dev *d, WAVEHDR *h, int i)
{
    media *m = d->m;
    int n = d->audio_eof ? 0 : m->ops->audio_read(m, d->abuf[i], d->abuf_frames);
    if (n <= 0) {
        d->audio_eof = TRUE;
        return;
    }
    h->lpData = (LPSTR)d->abuf[i];
    h->dwBufferLength = n * m->achan * 2;
    h->dwFlags &= WHDR_PREPARED;
    if (!(h->dwFlags & WHDR_PREPARED))
        waveOutPrepareHeader(d->wo, h, sizeof *h);
    waveOutWrite(d->wo, h, sizeof *h);
}

static BOOL audio_open(dev *d)
{
    media *m = d->m;
    d->audio_eof = FALSE;
    d->wave_ok = FALSE;
    if (!m->has_audio || !d->audio_on || d->speed != 1000)
        return FALSE;
    WAVEFORMATEX f;
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = (WORD)m->achan;
    f.nSamplesPerSec = m->arate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = (WORD)(m->achan * 2);
    f.nAvgBytesPerSec = m->arate * f.nBlockAlign;
    f.cbSize = 0;
    if (waveOutOpen(&d->wo, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        d->wo = NULL;
        return FALSE;
    }
    d->abuf_frames = m->arate * BUF_MS / 1000;
    for (int i = 0; i < NBUF; i++) {
        if (!d->abuf[i])
            d->abuf[i] = eng_alloc((size_t)(m->arate * BUF_MS / 1000 + 64) * 2 * 2 + 64);
        memset(&d->hdr[i], 0, sizeof d->hdr[i]);
    }
    for (int i = 0; i < NBUF; i++)
        audio_fill(d, &d->hdr[i], i);
    d->wave_ok = TRUE;
    d->last_wpos = 0;
    d->last_wpos_tick = GetTickCount();
    return TRUE;
}

static void audio_pump(dev *d)
{
    if (!d->wo)
        return;
    for (int i = 0; i < NBUF; i++)
        if ((d->hdr[i].dwFlags & WHDR_DONE) || !(d->hdr[i].dwFlags & WHDR_PREPARED))
            if (!d->audio_eof)
                audio_fill(d, &d->hdr[i], i);
}

static BOOL audio_drained(dev *d)
{
    if (!d->wo)
        return TRUE;
    if (!d->audio_eof)
        return FALSE;
    for (int i = 0; i < NBUF; i++)
        if ((d->hdr[i].dwFlags & WHDR_PREPARED) && !(d->hdr[i].dwFlags & WHDR_DONE))
            return FALSE;
    return TRUE;
}

/* ------------------------------------------------------------------ playback (worker) */
static vs64 clock_now(dev *d)
{
    if (d->paused)
        return d->cur_us;
    DWORD now = GetTickCount();
    if (d->wo && d->wave_ok) {
        MMTIME t;
        t.wType = TIME_SAMPLES;
        if (waveOutGetPosition(d->wo, &t, sizeof t) == MMSYSERR_NOERROR) {
            DWORD s = t.wType == TIME_SAMPLES ? t.u.sample : t.wType == TIME_BYTES ? t.u.cb / (d->m->achan * 2)
                                                                                   : t.u.ms * (d->m->arate / 1000);
            if (s != d->last_wpos) {
                d->last_wpos = s;
                d->last_wpos_tick = now;
            } else if (now - d->last_wpos_tick > 600 && !audio_drained(d)) {
                /* the wave clock stalled: continue on the tick clock from here */
                d->wave_ok = FALSE;
                d->clock0 = d->clock0 + (vs64)s * 1000000 / d->m->arate;
                d->t0 = now;
                return d->clock0;
            }
            vs64 c = d->clock0 + (vs64)s * 1000000 / d->m->arate;
            /* between wave position updates, interpolate from the tick count */
            if (now - d->last_wpos_tick < 200)
                c += (vs64)(now - d->last_wpos_tick) * 1000;
            return c;
        }
    }
    return d->clock0 + (vs64)(now - d->t0) * d->speed;
}

static void post_notify(dev *d, UINT code)
{
    EnterCriticalSection(&d->cs);
    HWND h = d->notify;
    d->notify = NULL;
    LeaveCriticalSection(&d->cs);
    if (h)
        mciDriverNotify(h, d->id, code);
}

static void do_seek(dev *d, vs64 us)
{
    media *m = d->m;
    EnterCriticalSection(&d->pic);
    m->ops->seek(m, us);
    vs64 t;
    /* the source leaves the picture showing at `us` next */
    if (m->has_video && m->ops->video_peek(m, &t))
        m->ops->video_take(m, 1);
    LeaveCriticalSection(&d->pic);
}

static void start_play(dev *d)
{
    media *m = d->m;
    audio_close(d);
    vs64 from = d->from_us;
    EnterCriticalSection(&d->pic);
    m->ops->seek(m, from);
    LeaveCriticalSection(&d->pic);
    d->clock0 = from;
    d->t0 = GetTickCount();
    d->cur_us = from;
    d->paused = FALSE;
    audio_open(d);
    if (d->fullscreen)
        fullscreen_on(d);
    else if (!d->appwnd && d->defwnd && d->show_cmd < 0 && !IsWindowVisible(d->defwnd) && m->has_video)
        ShowWindow(d->defwnd, SW_SHOWNA);
}

static void end_play(dev *d, BOOL completed)
{
    audio_close(d);
    fullscreen_off(d);
    EnterCriticalSection(&d->cs);
    d->pos_us = d->cur_us;
    d->mode = MCI_MODE_STOP;
    LeaveCriticalSection(&d->cs);
    post_notify(d, completed ? MCI_NOTIFY_SUCCESSFUL : MCI_NOTIFY_ABORTED);
    SetEvent(d->done);
}

/* one step of playback: returns how long the worker may sleep (ms) */
static DWORD play_step(dev *d)
{
    media *m = d->m;
    if (d->paused)
        return INFINITE;
    audio_pump(d);
    vs64 clock = clock_now(d);
    vs64 end = d->to_us;
    if (clock > end)
        clock = end;
    d->cur_us = clock;
    vs64 fl = frame_len_us(m);
    BOOL video_done = !m->has_video;
    vs64 next = -1;
    if (m->has_video) {
        vs64 t;
        int drawn = 0;
        for (int guard = 0; guard < 64; guard++) {
            if (!m->ops->video_peek(m, &t) || t >= end) {
                video_done = TRUE;
                break;
            }
            if (t > clock) {
                next = t;
                break;
            }
            if (clock - t > 1500000) {
                m->ops->video_catchup(m, clock);
                continue;
            }
            /* late by more than two frames: drop this one */
            vs64 t2;
            BOOL late = clock - t > 2 * fl;
            EnterCriticalSection(&d->pic);
            m->ops->video_take(m, !late && d->video_on);
            LeaveCriticalSection(&d->pic);
            if (late) {
                d->skipped++;
                continue;
            }
            /* if the next one is already due too, keep going and draw the newest */
            if (m->ops->video_peek(m, &t2) && t2 <= clock && t2 < end && clock - t2 > fl / 2) {
                d->skipped++;
                continue;
            }
            draw(d);
            drawn++;
            break;
        }
        if (!drawn && d->video_on && !video_done && next < 0) {
            /* nothing due yet */
        }
    }
    BOOL audio_done = !d->wo || audio_drained(d);
    BOOL time_done = clock >= end && (!d->wo || audio_done);
    if ((video_done && audio_done) || time_done) {
        if (d->repeat) {
            d->from_us = d->from_us;
            start_play(d);
            return 1;
        }
        d->cur_us = video_done && end >= m->length_us ? m->length_us : clock;
        if (end < m->length_us)
            d->cur_us = end;
        end_play(d, TRUE);
        return INFINITE;
    }
    DWORD wait = 10;
    if (next >= 0) {
        vs64 ms = (next - clock) / 1000;
        wait = ms <= 1 ? 1 : ms > 20 ? 20 : (DWORD)ms;
    }
    return wait;
}

static void apply_window_requests(dev *d)
{
    EnterCriticalSection(&d->cs);
    int show = d->show_cmd;
    BOOL cap = d->caption_set;
    char caption[128];
    memcpy(caption, d->caption, sizeof caption);
    RECT pw = d->putwin;
    d->caption_set = FALSE;
    LeaveCriticalSection(&d->cs);
    if (!d->defwnd)
        return;
    if (show >= 0)
        ShowWindow(d->defwnd, show);
    if (cap)
        SetWindowTextA(d->defwnd, caption);
    (void)pw;
}

static DWORD WINAPI worker(LPVOID arg)
{
    dev *d = arg;
    create_default_window(d);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    /* the first picture, for "update" and the window */
    if (d->m->has_video)
        do_seek(d, 0);
    SetEvent(d->ack);
    DWORD wait = INFINITE;
    for (;;) {
        EnterCriticalSection(&d->cs);
        LONG r = d->req, seq = d->reqseq;
        d->req = 0;
        LeaveCriticalSection(&d->cs);
        if (r & C_QUIT)
            break;
        if (r & C_STOP) {
            if (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE) {
                d->cur_us = clock_now(d);
                end_play(d, FALSE);
            }
            wait = INFINITE;
        }
        if (r & C_SEEK) {
            if (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE) {
                d->cur_us = clock_now(d);
                end_play(d, FALSE);
            }
            do_seek(d, d->seek_us);
            EnterCriticalSection(&d->cs);
            d->pos_us = d->seek_us;
            d->mode = MCI_MODE_STOP;
            LeaveCriticalSection(&d->cs);
            draw(d);
            wait = INFINITE;
        }
        if (r & C_WINDOW)
            apply_window_requests(d);
        if (r & C_PUTWIN) {
            RECT p = d->putwin;
            if (d->defwnd)
                MoveWindow(d->defwnd, p.left, p.top, p.right, p.bottom, TRUE);
        }
        if (r & C_PLAY) {
            start_play(d);
            EnterCriticalSection(&d->cs);
            d->mode = MCI_MODE_PLAY;
            LeaveCriticalSection(&d->cs);
            wait = 0;
        }
        if (r & C_PAUSE) {
            if (d->mode == MCI_MODE_PLAY && !d->paused) {
                d->cur_us = clock_now(d);
                d->paused = TRUE;
                if (d->wo)
                    waveOutPause(d->wo);
                EnterCriticalSection(&d->cs);
                d->mode = MCI_MODE_PAUSE;
                LeaveCriticalSection(&d->cs);
            }
        }
        if (r & C_RESUME) {
            if (d->mode == MCI_MODE_PAUSE && d->paused) {
                d->paused = FALSE;
                if (d->wo) {
                    waveOutRestart(d->wo);
                    d->last_wpos_tick = GetTickCount();
                }
                d->clock0 = d->wo && d->wave_ok ? d->clock0 : d->cur_us;
                d->t0 = GetTickCount();
                EnterCriticalSection(&d->cs);
                d->mode = MCI_MODE_PLAY;
                LeaveCriticalSection(&d->cs);
                wait = 0;
            }
        }
        if (r & C_REDRAW)
            draw(d);
        if (r) {
            d->doneseq = seq;
            SetEvent(d->ack);
        }
        if (d->mode == MCI_MODE_PLAY)
            wait = play_step(d);
        else if (d->mode != MCI_MODE_PAUSE)
            wait = INFINITE;
        MsgWaitForMultipleObjects(1, &d->wake, FALSE, wait, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    if (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE)
        end_play(d, FALSE);
    audio_close(d);
    fullscreen_off(d);
    if (d->defwnd)
        DestroyWindow(d->defwnd);
    d->defwnd = NULL;
    d->doneseq = d->reqseq;
    SetEvent(d->ack);
    return 0;
}

/* ------------------------------------------------------------------ commands (caller's thread) */
static void supersede(dev *d, HWND newcb)
{
    EnterCriticalSection(&d->cs);
    HWND old = d->notify;
    d->notify = newcb;
    LeaveCriticalSection(&d->cs);
    if (old && old != newcb)
        mciDriverNotify(old, d->id, MCI_NOTIFY_SUPERSEDED);
}

static vs64 position_us(dev *d)
{
    EnterCriticalSection(&d->cs);
    vs64 p = (d->mode == MCI_MODE_PLAY || d->mode == MCI_MODE_PAUSE) ? d->cur_us : d->pos_us;
    LeaveCriticalSection(&d->cs);
    if (p > d->m->length_us)
        p = d->m->length_us;
    return p < 0 ? 0 : p;
}

static MCIERROR cmd_play(dev *d, DWORD flags, MCI_DGV_PLAY_PARMS *p)
{
    media *m = d->m;
    vs64 from = position_us(d), to = m->length_us;
    if ((flags & MCI_FROM) && p) {
        if (p->dwFrom > length_units(d))
            return MCIERR_OUTOFRANGE;
        from = to_us(d, p->dwFrom);
    }
    if ((flags & MCI_TO) && p) {
        if (p->dwTo > length_units(d))
            return MCIERR_OUTOFRANGE;
        to = to_us(d, p->dwTo);
    }
    if (to < from && (flags & MCI_TO))
        return MCIERR_OUTOFRANGE;
    if (from >= m->length_us && !(flags & MCI_FROM))
        from = m->length_us;
    supersede(d, (flags & MCI_NOTIFY) && p ? (HWND)p->dwCallback : NULL);
    ResetEvent(d->done);
    EnterCriticalSection(&d->cs);
    d->from_us = from;
    d->to_us = to;
    d->repeat = (flags & MCI_DGV_PLAY_REPEAT) != 0;
    d->reverse = (flags & MCI_DGV_PLAY_REVERSE) != 0;
    d->fullscreen = (flags & MCI_MCIAVI_PLAY_FULLSCREEN) != 0;
    if (flags & MCI_MCIAVI_PLAY_WINDOW)
        d->fullscreen = FALSE;
    d->cur_us = from;
    d->mode = MCI_MODE_PLAY;
    LeaveCriticalSection(&d->cs);
    request(d, C_PLAY, TRUE);
    if (flags & MCI_WAIT) {
        while (eng_wait(d->done, 100) == WAIT_TIMEOUT) {
            if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || WaitForSingleObject(d->thread, 0) == WAIT_OBJECT_0) {
                request(d, C_STOP, TRUE);
                break;
            }
        }
    }
    return 0;
}

static MCIERROR cmd_seek(dev *d, DWORD flags, MCI_SEEK_PARMS *p)
{
    vs64 us;
    if (flags & MCI_SEEK_TO_START)
        us = 0;
    else if (flags & MCI_SEEK_TO_END)
        us = d->m->length_us;
    else if ((flags & MCI_TO) && p) {
        if (p->dwTo > length_units(d))
            return MCIERR_OUTOFRANGE;
        us = to_us(d, p->dwTo);
    } else
        return MCIERR_MISSING_PARAMETER;
    supersede(d, NULL);
    EnterCriticalSection(&d->cs);
    d->seek_us = us;
    LeaveCriticalSection(&d->cs);
    request(d, C_SEEK, TRUE);
    return 0;
}

static MCIERROR cmd_status(dev *d, DWORD flags, MCI_DGV_STATUS_PARMSA *p)
{
    media *m = d->m;
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_STATUS_ITEM))
        return MCIERR_MISSING_PARAMETER;
    DWORD r = 0;
    switch (p->dwItem) {
    case MCI_STATUS_LENGTH: r = length_units(d); break;
    case MCI_STATUS_POSITION: r = (flags & MCI_STATUS_START) ? 0 : from_us(d, position_us(d)); break;
    case MCI_STATUS_MODE: r = d->mode; break;
    case MCI_STATUS_READY: r = TRUE; break;
    case MCI_STATUS_MEDIA_PRESENT: r = TRUE; break;
    case MCI_STATUS_TIME_FORMAT: r = d->timefmt; break;
    case MCI_STATUS_NUMBER_OF_TRACKS: r = 1; break;
    case MCI_STATUS_CURRENT_TRACK: r = 1; break;
    case MCI_DGV_STATUS_HWND: r = (DWORD)(UINT_PTR)(d->appwnd ? d->appwnd : d->defwnd); break;
    case MCI_DGV_STATUS_FRAME_RATE:
        r = m->fps_den ? (DWORD)((vs64)m->fps_num * 1000 / m->fps_den) : 0;
        if (!(flags & MCI_DGV_STATUS_NOMINAL))
            r = (DWORD)((vs64)r * d->speed / 1000);
        break;
    case MCI_DGV_STATUS_SPEED: r = d->speed; break;
    case MCI_DGV_STATUS_AUDIO: r = d->audio_on && m->has_audio ? MCI_ON : MCI_OFF; break;
    case MCI_DGV_STATUS_VIDEO: r = d->video_on && m->has_video ? MCI_ON : MCI_OFF; break;
    case MCI_DGV_STATUS_FORWARD: r = TRUE; break;
    case MCI_DGV_STATUS_BITSPERPEL: r = m->bpp ? m->bpp : 24; break;
    case MCI_DGV_STATUS_WINDOW_VISIBLE: r = d->defwnd && IsWindowVisible(d->defwnd); break;
    case MCI_DGV_STATUS_WINDOW_MINIMIZED: r = d->defwnd && IsIconic(d->defwnd); break;
    case MCI_DGV_STATUS_WINDOW_MAXIMIZED: r = d->defwnd && IsZoomed(d->defwnd); break;
    case MCI_DGV_STATUS_PAUSE_MODE: r = d->mode == MCI_MODE_PAUSE ? MCI_MODE_PLAY : 0; break;
    case MCI_DGV_STATUS_UNSAVED: r = FALSE; break;
    case MCI_AVI_STATUS_FRAMES_SKIPPED: r = d->skipped; break;
    case MCI_AVI_STATUS_AUDIO_BREAKS: r = 0; break;
    case MCI_AVI_STATUS_LAST_PLAY_SPEED: r = 1000; break;
    case MCI_DGV_STATUS_VOLUME: r = 1000; break;
    default: return MCIERR_UNSUPPORTED_FUNCTION;
    }
    p->dwReturn = r;
    return 0;
}

static MCIERROR cmd_set(dev *d, DWORD flags, MCI_DGV_SET_PARMS *p)
{
    if (flags & (MCI_SET_DOOR_OPEN | MCI_SET_DOOR_CLOSED))
        return MCIERR_UNSUPPORTED_FUNCTION;
    if (flags & MCI_SET_TIME_FORMAT) {
        if (!p)
            return MCIERR_NULL_PARAMETER_BLOCK;
        if (p->dwTimeFormat != MCI_FORMAT_MILLISECONDS && p->dwTimeFormat != MCI_FORMAT_FRAMES)
            return MCIERR_BAD_TIME_FORMAT;
        d->timefmt = p->dwTimeFormat;
    }
    if (flags & MCI_SET_AUDIO) {
        if (flags & MCI_SET_ON)
            d->audio_on = TRUE;
        else if (flags & MCI_SET_OFF)
            d->audio_on = FALSE;
    } else if (flags & MCI_SET_VIDEO) {
        if (flags & MCI_SET_ON)
            d->video_on = TRUE;
        else if (flags & MCI_SET_OFF)
            d->video_on = FALSE;
    }
    if ((flags & MCI_DGV_SET_SPEED) && p)
        d->speed = p->dwSpeed ? p->dwSpeed : 1000;
    return 0;
}

static MCIERROR cmd_window(dev *d, DWORD flags, MCI_DGV_WINDOW_PARMSA *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (flags & MCI_DGV_WINDOW_HWND) {
        HWND w = p->hWnd == MCI_DGV_WINDOW_DEFAULT ? NULL : p->hWnd;
        if (w && !IsWindow(w))
            return MCIERR_NO_WINDOW;
        d->appwnd = w;
        d->dst_set = FALSE;
        if (w && d->defwnd && IsWindowVisible(d->defwnd)) {
            EnterCriticalSection(&d->cs);
            d->show_cmd = SW_HIDE;
            LeaveCriticalSection(&d->cs);
            request(d, C_WINDOW, TRUE);
        }
        request(d, C_REDRAW, FALSE);
    }
    EnterCriticalSection(&d->cs);
    if (flags & MCI_DGV_WINDOW_STATE)
        d->show_cmd = p->nCmdShow;
    if ((flags & MCI_DGV_WINDOW_TEXT) && p->lpstrText) {
        lstrcpynA(d->caption, p->lpstrText, sizeof d->caption);
        d->caption_set = TRUE;
    }
    LeaveCriticalSection(&d->cs);
    if (flags & (MCI_DGV_WINDOW_STATE | MCI_DGV_WINDOW_TEXT))
        request(d, C_WINDOW | C_REDRAW, TRUE);
    return 0;
}

static MCIERROR cmd_put(dev *d, DWORD flags, MCI_DGV_RECT_PARMS *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (flags & MCI_DGV_PUT_DESTINATION) {
        if (flags & MCI_DGV_RECT)
            d->dst = p->rc, d->dst_set = TRUE;
        else
            d->dst_set = FALSE;
    }
    if (flags & MCI_DGV_PUT_SOURCE) {
        if (flags & MCI_DGV_RECT)
            d->src = p->rc, d->src_set = TRUE;
        else
            d->src_set = FALSE;
    }
    if ((flags & MCI_DGV_PUT_WINDOW) && (flags & MCI_DGV_RECT)) {
        d->putwin = p->rc;
        request(d, C_PUTWIN, TRUE);
    }
    request(d, C_REDRAW, FALSE);
    return 0;
}

static MCIERROR cmd_where(dev *d, DWORD flags, MCI_DGV_RECT_PARMS *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    media *m = d->m;
    if (flags & MCI_DGV_WHERE_SOURCE) {
        if (!m->has_video)
            SetRect(&p->rc, 0, 0, 0, 0);
        else if (d->src_set)
            p->rc = d->src;
        else
            SetRect(&p->rc, 0, 0, m->w, m->h);
    } else if (flags & MCI_DGV_WHERE_DESTINATION) {
        HWND w = d->appwnd ? d->appwnd : d->defwnd;
        if (!m->has_video)
            SetRect(&p->rc, 0, 0, 0, 0);
        else
            dest_rect(d, w, &p->rc);
    } else if (flags & MCI_DGV_WHERE_WINDOW) {
        RECT r = { 0, 0, 0, 0 };
        if (d->defwnd)
            GetWindowRect(d->defwnd, &r);
        SetRect(&p->rc, r.left, r.top, r.right - r.left, r.bottom - r.top);
    } else
        return MCIERR_MISSING_PARAMETER;
    return 0;
}

static MCIERROR copy_text(LPSTR out, DWORD n, const char *s)
{
    if (!out || !n)
        return MCIERR_PARAM_OVERFLOW;
    if ((DWORD)lstrlenA(s) >= n)
        return MCIERR_PARAM_OVERFLOW;
    lstrcpyA(out, s);
    return 0;
}

static MCIERROR cmd_info(dev *d, DWORD flags, MCI_DGV_INFO_PARMSA *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (flags & MCI_INFO_PRODUCT)
        return copy_text(p->lpstrReturn, p->dwRetSize, d->drv->product);
    if (flags & MCI_INFO_FILE)
        return copy_text(p->lpstrReturn, p->dwRetSize, d->path);
    if (flags & MCI_DGV_INFO_TEXT) {
        char t[128] = "";
        if (d->defwnd)
            GetWindowTextA(d->defwnd, t, sizeof t);
        return copy_text(p->lpstrReturn, p->dwRetSize, t);
    }
    if (flags & MCI_INFO_VERSION)
        return copy_text(p->lpstrReturn, p->dwRetSize, "1.10");
    return MCIERR_MISSING_PARAMETER;
}

static MCIERROR cmd_caps(dev *d, DWORD flags, MCI_GETDEVCAPS_PARMS *p)
{
    if (!p)
        return MCIERR_NULL_PARAMETER_BLOCK;
    if (!(flags & MCI_GETDEVCAPS_ITEM))
        return MCIERR_MISSING_PARAMETER;
    DWORD r;
    switch (p->dwItem) {
    case MCI_GETDEVCAPS_CAN_PLAY:
    case MCI_GETDEVCAPS_USES_FILES:
    case MCI_GETDEVCAPS_COMPOUND_DEVICE:
    case MCI_DGV_GETDEVCAPS_CAN_STRETCH:
    case MCI_DGV_GETDEVCAPS_HAS_STILL:
        r = TRUE;
        break;
    case MCI_GETDEVCAPS_HAS_AUDIO: r = d->m->has_audio; break;
    case MCI_GETDEVCAPS_HAS_VIDEO: r = d->m->has_video; break;
    case MCI_GETDEVCAPS_DEVICE_TYPE: r = MCI_DEVTYPE_DIGITAL_VIDEO; break;
    case MCI_GETDEVCAPS_CAN_RECORD:
    case MCI_GETDEVCAPS_CAN_EJECT:
    case MCI_GETDEVCAPS_CAN_SAVE:
    case MCI_DGV_GETDEVCAPS_CAN_FREEZE:
    case MCI_DGV_GETDEVCAPS_CAN_LOCK:
    case MCI_DGV_GETDEVCAPS_CAN_REVERSE:
    case MCI_DGV_GETDEVCAPS_CAN_STR_IN:
    case MCI_DGV_GETDEVCAPS_CAN_TEST:
        r = FALSE;
        break;
    case MCI_DGV_GETDEVCAPS_PALETTES: r = 1; break;
    case MCI_DGV_GETDEVCAPS_MAX_WINDOWS: r = 1; break;
    case MCI_DGV_GETDEVCAPS_MAXIMUM_RATE: r = 60000; break;
    case MCI_DGV_GETDEVCAPS_MINIMUM_RATE: r = 1; break;
    default: return MCIERR_UNSUPPORTED_FUNCTION;
    }
    p->dwReturn = r;
    return 0;
}

static MCIERROR cmd_update(dev *d, DWORD flags, MCI_DGV_UPDATE_PARMS *p)
{
    if (!p || !(flags & MCI_DGV_UPDATE_HDC) || !p->hDC) {
        request(d, C_REDRAW, FALSE);
        return 0;
    }
    HWND w = d->appwnd ? d->appwnd : d->defwnd;
    RECT r;
    if (flags & MCI_DGV_RECT)
        r = p->rc;                  /* x, y, w, h like every MCI rectangle */
    else
        dest_rect(d, w, &r);
    blit(d, p->hDC, &r);
    return 0;
}

static MCIERROR cmd_step(dev *d, DWORD flags, MCI_DGV_STEP_PARMS *p)
{
    media *m = d->m;
    vs64 n = (flags & MCI_DGV_STEP_FRAMES) && p ? p->dwFrames : 1;
    vs64 f = eng_us_frame(m, position_us(d)) + ((flags & MCI_DGV_STEP_REVERSE) ? -n : n);
    if (f < 0)
        f = 0;
    if (f > (vs64)m->nframes)
        f = m->nframes;
    supersede(d, NULL);
    EnterCriticalSection(&d->cs);
    d->seek_us = eng_frame_us(m, f);
    LeaveCriticalSection(&d->cs);
    request(d, C_SEEK, TRUE);
    return 0;
}

/* ------------------------------------------------------------------ open / close */
static MCIERROR dev_open(const eng_driver *drv, dev *d, DWORD flags, MCI_DGV_OPEN_PARMSA *p)
{
    if (!(flags & MCI_OPEN_ELEMENT) || !p || !p->lpstrElementName || !p->lpstrElementName[0])
        return MCIERR_UNSUPPORTED_FUNCTION;     /* nothing to play without a file */
    lstrcpynA(d->path, p->lpstrElementName, sizeof d->path);
    DWORD err = 0;
    d->m = drv->open(d->path, &err);
    if (!d->m)
        return err ? err : MCIERR_INVALID_FILE;
    if (flags & MCI_DGV_OPEN_WS)
        d->wstyle = p->dwStyle;
    if (flags & MCI_DGV_OPEN_PARENT)
        d->parent = p->hWndParent;
    if (d->parent && !(d->wstyle & (WS_CHILD | WS_POPUP)))
        d->wstyle |= WS_CHILD;
    inf_log("%s: %s: %dx%d, %u frames at %u/%u fps, %u ms%s%s", drv->product, d->path, d->m->w, d->m->h,
            d->m->nframes, d->m->fps_num, d->m->fps_den, (unsigned)(d->m->length_us / 1000),
            d->m->has_audio ? ", audio" : "", d->m->info);
    d->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    d->ack = CreateEventA(NULL, FALSE, FALSE, NULL);
    d->done = CreateEventA(NULL, TRUE, TRUE, NULL);
    d->thread = CreateThread(NULL, 0, worker, d, 0, &d->tid);
    if (!d->thread) {
        d->m->ops->close(d->m);
        d->m = NULL;
        return MCIERR_OUT_OF_MEMORY;
    }
    eng_wait(d->ack, 10000);                /* the worker is up, its window exists */
    return 0;
}

static void dev_close(dev *d)
{
    if (d->thread) {
        supersede(d, NULL);
        request(d, C_QUIT, FALSE);
        eng_wait(d->thread, 10000);
        CloseHandle(d->thread);
        d->thread = NULL;
    }
    if (d->m) {
        d->m->ops->close(d->m);
        d->m = NULL;
    }
    for (int i = 0; i < NBUF; i++) {
        eng_free(d->abuf[i]);
        d->abuf[i] = NULL;
    }
    eng_free(d->scratch);
    d->scratch = NULL;
    if (d->wake) CloseHandle(d->wake);
    if (d->ack) CloseHandle(d->ack);
    if (d->done) CloseHandle(d->done);
    d->wake = d->ack = d->done = NULL;
}

/* ------------------------------------------------------------------ DriverProc */
LRESULT eng_driver_proc(const eng_driver *drv, DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    dev *d = (dev *)id;
    switch (msg) {
    case DRV_LOAD:
    case DRV_FREE:
    case DRV_ENABLE:
    case DRV_DISABLE:
        return 1;
    case DRV_INSTALL:
    case DRV_REMOVE:
        return DRVCNF_OK;
    case DRV_QUERYCONFIGURE:
        return 0;
    case DRV_CONFIGURE:
        return DRVCNF_OK;
    case DRV_OPEN: {
        MCI_OPEN_DRIVER_PARMS *op = (MCI_OPEN_DRIVER_PARMS *)p2;
        if (!op)
            return 1;       /* opened as a plain driver (configuration) */
        dev *n = eng_alloc(sizeof *n);
        if (!n)
            return 0;
        n->magic = DEV_MAGIC;
        n->drv = drv;
        n->id = op->wDeviceID;
        n->mode = MCI_MODE_STOP;
        n->timefmt = drv->timefmt;
        n->audio_on = n->video_on = TRUE;
        n->speed = 1000;
        n->show_cmd = -1;
        InitializeCriticalSection(&n->cs);
        InitializeCriticalSection(&n->pic);
        op->wCustomCommandTable = MCI_NO_COMMAND_TABLE;
        op->wType = MCI_DEVTYPE_DIGITAL_VIDEO;
        return (LRESULT)n;
    }
    case DRV_CLOSE:
        if (d && id != 1 && d->magic == DEV_MAGIC) {
            dev_close(d);
            DeleteCriticalSection(&d->cs);
            DeleteCriticalSection(&d->pic);
            d->magic = 0;
            eng_free(d);
        }
        return 1;
    }
    if (!d || id == 1 || d->magic != DEV_MAGIC)
        return msg >= DRV_MCI_FIRST && msg <= DRV_MCI_LAST ? MCIERR_UNSUPPORTED_FUNCTION : 0;
    DWORD flags = (DWORD)p1;
    MCI_GENERIC_PARMS *g = (MCI_GENERIC_PARMS *)p2;
    HWND cb = (flags & MCI_NOTIFY) && g ? (HWND)g->dwCallback : NULL;
    MCIERROR e;
    if (msg == MCI_OPEN_DRIVER) {
        e = dev_open(drv, d, flags, (MCI_DGV_OPEN_PARMSA *)p2);
        if (!e && cb)
            mciDriverNotify(cb, d->id, MCI_NOTIFY_SUCCESSFUL);
        return e;
    }
    if (msg == MCI_CLOSE_DRIVER) {
        dev_close(d);
        if (cb)
            mciDriverNotify(cb, d->id, MCI_NOTIFY_SUCCESSFUL);
        return 0;
    }
    if (!d->m)
        return MCIERR_UNSUPPORTED_FUNCTION;
    switch (msg) {
    case MCI_PLAY:
        return cmd_play(d, flags, (MCI_DGV_PLAY_PARMS *)p2);        /* notifies when done */
    case MCI_STOP:
        supersede(d, NULL);
        request(d, C_STOP, TRUE);
        e = 0;
        break;
    case MCI_PAUSE:
        request(d, C_PAUSE, TRUE);
        e = 0;
        break;
    case MCI_RESUME:
        request(d, C_RESUME, TRUE);
        e = 0;
        break;
    case MCI_SEEK:
        e = cmd_seek(d, flags, (MCI_SEEK_PARMS *)p2);
        break;
    case MCI_STEP:
        e = cmd_step(d, flags, (MCI_DGV_STEP_PARMS *)p2);
        break;
    case MCI_STATUS:
        e = cmd_status(d, flags, (MCI_DGV_STATUS_PARMSA *)p2);
        break;
    case MCI_SET:
        e = cmd_set(d, flags, (MCI_DGV_SET_PARMS *)p2);
        break;
    case MCI_WINDOW:
        e = cmd_window(d, flags, (MCI_DGV_WINDOW_PARMSA *)p2);
        break;
    case MCI_PUT:
        e = cmd_put(d, flags, (MCI_DGV_RECT_PARMS *)p2);
        break;
    case MCI_WHERE:
        e = cmd_where(d, flags, (MCI_DGV_RECT_PARMS *)p2);
        break;
    case MCI_UPDATE:
        e = cmd_update(d, flags, (MCI_DGV_UPDATE_PARMS *)p2);
        break;
    case MCI_INFO:
        e = cmd_info(d, flags, (MCI_DGV_INFO_PARMSA *)p2);
        break;
    case MCI_GETDEVCAPS:
        e = cmd_caps(d, flags, (MCI_GETDEVCAPS_PARMS *)p2);
        break;
    case MCI_REALIZE:
    case MCI_CUE:
    case MCI_CONFIGURE:
    case MCI_SIGNAL:
    case MCI_SETAUDIO:
    case MCI_SETVIDEO:
    case MCI_BREAK:
        e = 0;
        break;
    case MCI_RECORD:
    case MCI_SAVE:
    case MCI_LOAD:
    case MCI_CUT:
    case MCI_COPY:
    case MCI_PASTE:
    case MCI_DELETE:
    case MCI_FREEZE:
    case MCI_UNFREEZE:
        return MCIERR_UNSUPPORTED_FUNCTION;
    default:
        return MCIERR_UNRECOGNIZED_COMMAND;
    }
    if (!e && cb)
        mciDriverNotify(cb, d->id, MCI_NOTIFY_SUCCESSFUL);
    return e;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        eng_inst = inst;
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}
