/*
 * Infinity Player (the "∞ Player"): plays video (.avi, .mpg, .m1v, .dat),
 * sound (.wav, .mp2) and MIDI (.mid, .rmi) through MCI, the way the classic
 * media player does, so it exercises exactly the path programs use.
 *
 *   INFPLAY.EXE [/play] [/close] [file]
 *     /play    start playing once the file is open
 *     /close   exit when it has played to the end
 *
 * The window: the video (embedded with "window handle" and scaled with "put
 * destination"), a trackbar with a scale in seconds or frames, and a row of
 * transport buttons with the position on the right. Menus: File (Open,
 * Close, Exit), Device (the device types, Properties, zoom, full screen,
 * auto repeat, auto rewind), Scale (Time, Frames) and Help. The trackbar and
 * the buttons are drawn here; nothing needs COMCTL32.
 */
#include <windows.h>
#include <mmsystem.h>
#include <digitalv.h>
#include <vfw.h>

#define APPNAME "Infinity Player"
#define ALIAS "infplay"
#define MEDIA_DIR "C:\\INFINITY\\MEDIA"

enum { IDM_OPEN = 100, IDM_CLOSE, IDM_EXIT, IDM_DEV_AVI, IDM_DEV_MPEG, IDM_DEV_WAVE, IDM_DEV_MIDI, IDM_PROPS,
       IDM_ZOOM1, IDM_ZOOM2, IDM_FULL, IDM_REPEAT, IDM_REWIND, IDM_TIME, IDM_FRAMES, IDM_ABOUT };
enum { B_PLAY, B_STOP, B_EJECT, B_START, B_REW, B_FWD, B_END, NBTN };

#define TRACK_H 48
#define BAR_H 32
#define MIN_W 440
#define TIMER_POS 1

static HINSTANCE inst;
static HWND main_wnd, video_wnd, track_wnd, btn_wnd[NBTN];
static HMENU menu_bar, menu_dev, menu_scale;
static HICON icon_big, icon_small;

/* the open device */
static BOOL opened, has_video, is_digital;
static char file_path[MAX_PATH], file_title[MAX_PATH], dev_type[32];
static int vid_w, vid_h, zoom = 1;
static BOOL zoom_chosen;         /* the user picked a size: keep it */
static BOOL frames_scale, repeat_on, rewind_on;
static DWORD len_units, pos_units, fps1000;
static UINT mode = MCI_MODE_NOT_READY;
static BOOL playing_notify;     /* a "play ... notify" is outstanding */
static BOOL opt_play, opt_close;
static BOOL dragging;
static BOOL was_playing_before_drag;
static int pressed_btn = -1;

/* ------------------------------------------------------------------ small helpers */
static DWORD num(const char *s)
{
    DWORD v = 0;
    while (*s == ' ')
        s++;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + *s++ - '0';
    return v;
}

static MCIERROR mci(char *ret, int n, const char *fmt, ...)
{
    char cmd[MAX_PATH + 128];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(cmd, fmt, ap);
    va_end(ap);
    if (ret && n)
        ret[0] = 0;
    return mciSendStringA(cmd, ret, n, main_wnd);
}

static DWORD mci_num(const char *what)
{
    char r[64];
    if (mci(r, sizeof r, "status " ALIAS " %s", what))
        return 0;
    return num(r);
}

static void mci_error(MCIERROR e, const char *what)
{
    char s[256], m[MAX_PATH + 300];
    if (!mciGetErrorStringA(e, s, sizeof s))
        wsprintfA(s, "MCI error %u", (unsigned)e);
    wsprintfA(m, "%s\n\n%s", what, s);
    MessageBoxA(main_wnd, m, APPNAME, MB_OK | MB_ICONEXCLAMATION);
}

/* "0:01.2" style time, or the frame number */
static void fmt_pos(char *out, DWORD v)
{
    if (frames_scale)
        wsprintfA(out, "%u", (unsigned)v);
    else
        wsprintfA(out, "%u:%02u.%u", (unsigned)(v / 60000), (unsigned)(v / 1000 % 60), (unsigned)(v / 100 % 10));
}

/* ------------------------------------------------------------------ the ∞ mark */
/* sine and cosine for the lemniscate, from a short series after range reduction */
static double dsin(double x)
{
    const double pi = 3.14159265358979323846;
    while (x > pi)
        x -= 2 * pi;
    while (x < -pi)
        x += 2 * pi;
    if (x > pi / 2)
        x = pi - x;
    else if (x < -pi / 2)
        x = -pi - x;
    double x2 = x * x;
    return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72 * (1 - x2 / 110)))));
}
static double dcos(double x) { return dsin(x + 1.57079632679489661923); }

/* a lemniscate of Bernoulli filling the box, as a closed polyline */
static int lemniscate(POINT *pt, int n, int x, int y, int w, int h)
{
    for (int i = 0; i < n; i++) {
        double t = 6.28318530717958647692 * i / n;
        double s = dsin(t), c = dcos(t), d = 1 + s * s;
        pt[i].x = x + (int)(w / 2 + (w / 2 - 1) * c / d);
        pt[i].y = y + (int)(h / 2 + (h - 2) * s * c / d);
    }
    pt[n] = pt[0];
    return n + 1;
}

static void draw_mark(HDC dc, int x, int y, int w, int h, int thick, COLORREF left, COLORREF right)
{
    POINT pt[97];
    int n = lemniscate(pt, 96, x, y, w, h);
    HPEN pl = CreatePen(PS_SOLID, thick, left), pr = CreatePen(PS_SOLID, thick, right);
    /* the points start at the right end: the first and last quarters are the right loop */
    HGDIOBJ old = SelectObject(dc, pr);
    Polyline(dc, pt, n / 4 + 1);
    Polyline(dc, pt + 3 * (n - 1) / 4, n - 3 * (n - 1) / 4);
    SelectObject(dc, pl);
    Polyline(dc, pt + n / 4, (n - 1) / 2 + 1);
    SelectObject(dc, old);
    DeleteObject(pl);
    DeleteObject(pr);
}

static HICON make_icon(int size)
{
    HDC sdc = GetDC(NULL);
    HDC dc = CreateCompatibleDC(sdc);
    HBITMAP color = CreateCompatibleBitmap(sdc, size, size);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    ReleaseDC(NULL, sdc);
    /* colour: a dark rounded screen with the mark on it */
    HGDIOBJ old = SelectObject(dc, color);
    RECT r = { 0, 0, size, size };
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    HBRUSH scr = CreateSolidBrush(RGB(0, 40, 110));
    HPEN edge = CreatePen(PS_SOLID, 1, RGB(160, 170, 190));
    HGDIOBJ ob = SelectObject(dc, scr), op = SelectObject(dc, edge);
    RoundRect(dc, 0, size / 8, size, size - size / 8, size / 4, size / 4);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(scr);
    DeleteObject(edge);
    draw_mark(dc, size / 8, size * 5 / 16, size * 3 / 4, size * 3 / 8, size >= 32 ? 3 : 2, RGB(255, 200, 40),
              RGB(80, 220, 255));
    /* mask: the rounded screen is opaque */
    SelectObject(dc, mask);
    FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
    ob = SelectObject(dc, GetStockObject(BLACK_BRUSH));
    op = SelectObject(dc, GetStockObject(BLACK_PEN));
    RoundRect(dc, 0, size / 8, size, size - size / 8, size / 4, size / 4);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    SelectObject(dc, old);
    DeleteDC(dc);
    /* outside the screen the colour must be black for the mask to leave the background alone */
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON h = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return h;
}

/* ------------------------------------------------------------------ layout */
static int video_area_h(void) { return has_video ? vid_h * zoom : 0; }

static void layout(void)
{
    RECT c;
    GetClientRect(main_wnd, &c);
    int vh = c.bottom - TRACK_H - BAR_H;
    if (vh < 0)
        vh = 0;
    if (has_video) {
        MoveWindow(video_wnd, 0, 0, c.right, vh, TRUE);
        ShowWindow(video_wnd, SW_SHOW);
        /* the picture: as zoomed, or shrunk to fit, keeping its shape, centred */
        int w = vid_w * zoom, h = vid_h * zoom;
        if (w > c.right || h > vh) {
            if (vid_w * vh > vid_h * c.right) {
                w = c.right;
                h = vid_h * c.right / vid_w;
            } else {
                h = vh;
                w = vid_w * vh / vid_h;
            }
        }
        mci(NULL, 0, "put " ALIAS " destination at %d %d %d %d", (c.right - w) / 2, (vh - h) / 2, w, h);
        InvalidateRect(video_wnd, NULL, TRUE);
    } else {
        ShowWindow(video_wnd, SW_HIDE);
    }
    MoveWindow(track_wnd, 0, vh, c.right, TRACK_H, TRUE);
    int x = 6;
    for (int i = 0; i < NBTN; i++) {
        if (i == B_START)
            x += 8;
        MoveWindow(btn_wnd[i], x, vh + TRACK_H + 4, 26, 24, TRUE);
        x += 26;
    }
    RECT pr = { x + 8, vh + TRACK_H, c.right, c.bottom };
    InvalidateRect(main_wnd, &pr, TRUE);
}

/* size the window to the clip at the current zoom */
static void fit_window(void)
{
    RECT r = { 0, 0, MIN_W, TRACK_H + BAR_H };
    if (has_video) {
        if (vid_w * zoom > r.right)
            r.right = vid_w * zoom;
        r.bottom += vid_h * zoom;
    }
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
    SetWindowPos(main_wnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    layout();
}

/* ------------------------------------------------------------------ state */
static void set_title(void)
{
    char t[MAX_PATH + 64];
    const char *m = mode == MCI_MODE_PLAY ? " (playing)" : mode == MCI_MODE_PAUSE ? " (paused)" : "";
    if (opened)
        wsprintfA(t, "%s - " APPNAME "%s", file_title, m);
    else
        lstrcpyA(t, APPNAME);
    char old[MAX_PATH + 64];
    GetWindowTextA(main_wnd, old, sizeof old);
    if (lstrcmpA(old, t))
        SetWindowTextA(main_wnd, t);
}

static void update_menus(void)
{
    EnableMenuItem(menu_bar, IDM_CLOSE, opened ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(menu_dev, IDM_PROPS, opened ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(menu_dev, IDM_ZOOM1, has_video ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(menu_dev, IDM_ZOOM2, has_video ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(menu_dev, IDM_FULL, has_video ? MF_ENABLED : MF_GRAYED);
    CheckMenuRadioItem(menu_dev, IDM_ZOOM1, IDM_ZOOM2, zoom == 2 ? IDM_ZOOM2 : IDM_ZOOM1, MF_BYCOMMAND);
    CheckMenuItem(menu_dev, IDM_REPEAT, repeat_on ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(menu_dev, IDM_REWIND, rewind_on ? MF_CHECKED : MF_UNCHECKED);
    EnableMenuItem(menu_scale, IDM_FRAMES, is_digital ? MF_ENABLED : MF_GRAYED);
    CheckMenuRadioItem(menu_scale, IDM_TIME, IDM_FRAMES, frames_scale ? IDM_FRAMES : IDM_TIME, MF_BYCOMMAND);
    DrawMenuBar(main_wnd);
}

static void refresh_buttons(void)
{
    for (int i = 0; i < NBTN; i++) {
        BOOL en = opened && (i != B_STOP || mode == MCI_MODE_PLAY || mode == MCI_MODE_PAUSE || pos_units);
        if (i == B_EJECT)
            en = opened;
        EnableWindow(btn_wnd[i], en);
        InvalidateRect(btn_wnd[i], NULL, FALSE);
    }
}

static void poll(void)
{
    if (!opened)
        return;
    char r[64];
    UINT old_mode = mode;
    DWORD old_pos = pos_units;
    if (!mci(r, sizeof r, "status " ALIAS " mode"))
        mode = !lstrcmpA(r, "playing") ? MCI_MODE_PLAY : !lstrcmpA(r, "paused") ? MCI_MODE_PAUSE
               : !lstrcmpA(r, "seeking") ? MCI_MODE_SEEK : MCI_MODE_STOP;
    if (!dragging)
        pos_units = mci_num("position");
    if (mode != old_mode) {
        set_title();
        refresh_buttons();
    }
    if (pos_units != old_pos) {
        InvalidateRect(track_wnd, NULL, FALSE);
        RECT c;
        GetClientRect(main_wnd, &c);
        RECT pr = { 0, c.bottom - BAR_H, c.right, c.bottom };
        InvalidateRect(main_wnd, &pr, FALSE);
    }
}

static void set_scale(BOOL frames)
{
    frames_scale = frames && is_digital;
    if (opened) {
        mci(NULL, 0, "set " ALIAS " time format %s", frames_scale ? "frames" : "ms");
        len_units = mci_num("length");
        pos_units = mci_num("position");
    }
    update_menus();
    InvalidateRect(track_wnd, NULL, TRUE);
    InvalidateRect(main_wnd, NULL, TRUE);
}

static void close_media(void)
{
    if (opened) {
        mci(NULL, 0, "close " ALIAS);
        KillTimer(main_wnd, TIMER_POS);
    }
    opened = has_video = is_digital = FALSE;
    playing_notify = FALSE;
    mode = MCI_MODE_NOT_READY;
    len_units = pos_units = 0;
    file_title[0] = 0;
    set_title();
    update_menus();
    refresh_buttons();
    fit_window();
    InvalidateRect(track_wnd, NULL, TRUE);
}

static BOOL open_media(const char *path, const char *type)
{
    close_media();
    char full[MAX_PATH];
    char *fp;
    if (!GetFullPathNameA(path, MAX_PATH, full, &fp))
        lstrcpynA(full, path, MAX_PATH);
    MCIERROR e = type ? mci(NULL, 0, "open \"%s\" type %s alias " ALIAS, full, type)
                      : mci(NULL, 0, "open \"%s\" alias " ALIAS, full);
    if (e) {
        char what[MAX_PATH + 32];
        wsprintfA(what, "Cannot open %s.", full);
        mci_error(e, what);
        return FALSE;
    }
    opened = TRUE;
    lstrcpynA(file_path, full, sizeof file_path);
    const char *base = full;
    for (const char *p = full; *p; p++)
        if (*p == '\\')
            base = p + 1;
    lstrcpynA(file_title, base, sizeof file_title);
    char r[64];
    mci(dev_type, sizeof dev_type, "capability " ALIAS " device type");
    is_digital = !lstrcmpiA(dev_type, "digitalvideo");
    has_video = FALSE;
    if (is_digital && !mci(r, sizeof r, "capability " ALIAS " has video") && !lstrcmpiA(r, "true") &&
        !mci(r, sizeof r, "where " ALIAS " source")) {
        const char *p = r;
        DWORD v[4];
        for (int i = 0; i < 4; i++) {
            v[i] = num(p);
            while (*p == ' ')
                p++;
            while (*p >= '0' && *p <= '9')
                p++;
        }
        vid_w = (int)v[2];
        vid_h = (int)v[3];
        has_video = vid_w > 0 && vid_h > 0;
    }
    if (has_video)
        mci(NULL, 0, "window " ALIAS " handle %u", (unsigned)(UINT_PTR)video_wnd);
    if (has_video && !zoom_chosen)
        zoom = vid_w <= 240 && vid_h <= 180 ? 2 : 1;    /* postage-stamp clips open at double size */
    fps1000 = is_digital ? mci_num("frame rate") : 0;
    mode = MCI_MODE_STOP;
    set_scale(frames_scale);
    set_title();
    update_menus();
    refresh_buttons();
    fit_window();
    SetTimer(main_wnd, TIMER_POS, 100, NULL);
    return TRUE;
}

/* ------------------------------------------------------------------ transport */
static void play(void)
{
    if (!opened)
        return;
    if (mode == MCI_MODE_PAUSE) {
        mci(NULL, 0, "resume " ALIAS);
    } else {
        if (len_units && pos_units >= len_units)
            mci(NULL, 0, "seek " ALIAS " to start");
        MCIERROR e = mci(NULL, 0, "play " ALIAS " notify");
        if (e) {
            mci_error(e, "Cannot play.");
            return;
        }
        playing_notify = TRUE;
    }
    poll();
}

static void do_pause(void)
{
    if (opened && mode == MCI_MODE_PLAY)
        mci(NULL, 0, "pause " ALIAS);
    poll();
}

static void stop(void)
{
    if (!opened)
        return;
    playing_notify = FALSE;
    mci(NULL, 0, "stop " ALIAS);
    mci(NULL, 0, "seek " ALIAS " to start");
    poll();
}

static void seek_to(LONG v)
{
    if (!opened)
        return;
    if (v < 0)
        v = 0;
    if ((DWORD)v > len_units)
        v = (LONG)len_units;
    BOOL was = mode == MCI_MODE_PLAY;
    playing_notify = FALSE;
    mci(NULL, 0, "seek " ALIAS " to %ld", v);
    pos_units = (DWORD)v;
    if (was) {
        mci(NULL, 0, "play " ALIAS " notify");
        playing_notify = TRUE;
    }
    poll();
    InvalidateRect(track_wnd, NULL, FALSE);
}

/* a jump of about a tenth of the clip, at least a second or a frame */
static LONG big_step(void)
{
    LONG s = (LONG)(len_units / 10);
    LONG min = frames_scale ? 1 : 1000;
    return s < min ? min : s;
}

static void button(int b)
{
    switch (b) {
    case B_PLAY:
        if (mode == MCI_MODE_PLAY)
            do_pause();
        else
            play();
        break;
    case B_STOP:
        stop();
        break;
    case B_EJECT:
        close_media();
        break;
    case B_START:
        seek_to(0);
        break;
    case B_END:
        seek_to((LONG)len_units);
        break;
    case B_REW:
        seek_to((LONG)pos_units - big_step());
        break;
    case B_FWD:
        seek_to((LONG)pos_units + big_step());
        break;
    }
}

/* ------------------------------------------------------------------ open dialog */
static void choose(int which)
{
    static const char all[] =
        "All media files\0*.avi;*.mpg;*.mpeg;*.mpe;*.m1v;*.dat;*.mp2;*.wav;*.mid;*.rmi\0"
        "Video for Windows (*.avi)\0*.avi\0"
        "MPEG video (*.mpg;*.mpeg;*.m1v;*.dat)\0*.mpg;*.mpeg;*.mpe;*.m1v;*.dat\0"
        "Sound (*.wav;*.mp2)\0*.wav;*.mp2\0"
        "MIDI Sequencer (*.mid;*.rmi)\0*.mid;*.rmi\0"
        "All files (*.*)\0*.*\0";
    static const char avi[] = "Video for Windows (*.avi)\0*.avi\0All files (*.*)\0*.*\0";
    static const char mpg[] = "MPEG video (*.mpg;*.mpeg;*.m1v;*.dat)\0*.mpg;*.mpeg;*.mpe;*.m1v;*.dat\0All files (*.*)\0*.*\0";
    static const char wav[] = "Sound (*.wav)\0*.wav\0All files (*.*)\0*.*\0";
    static const char mid[] = "MIDI Sequencer (*.mid;*.rmi)\0*.mid;*.rmi\0All files (*.*)\0*.*\0";
    static const char *const filters[] = { all, avi, mpg, wav, mid };
    static const char *const types[] = { NULL, "avivideo", "mpegvideo", "waveaudio", "sequencer" };
    static const char *const titles[] = { "Open", "Open Video for Windows file", "Open MPEG video file",
                                          "Open sound file", "Open MIDI file" };
    char file[MAX_PATH] = "";
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o;
    o.hwndOwner = main_wnd;
    o.lpstrFilter = filters[which];
    o.nFilterIndex = 1;
    o.lpstrFile = file;
    o.nMaxFile = sizeof file;
    o.lpstrTitle = titles[which];
    o.lpstrInitialDir = opened ? NULL : MEDIA_DIR;
    if (opened) {
        lstrcpynA(file, file_path, sizeof file);
    }
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (GetOpenFileNamePreviewA(&o))
        open_media(file, types[which]);
}

/* ------------------------------------------------------------------ properties / about */
static void properties(void)
{
    if (!opened)
        return;
    char product[128] = "", m[1024];
    mci(product, sizeof product, "info " ALIAS " product");
    DWORD ms;
    mci(NULL, 0, "set " ALIAS " time format ms");
    ms = mci_num("length");
    int n = wsprintfA(m, "File:\t%s\nDevice:\t%s\nDriver:\t%s\nLength:\t%u.%03u seconds", file_path, dev_type,
                      product, (unsigned)(ms / 1000), (unsigned)(ms % 1000));
    if (is_digital) {
        mci(NULL, 0, "set " ALIAS " time format frames");
        DWORD frames = mci_num("length");
        char a[16] = "";
        mci(a, sizeof a, "capability " ALIAS " has audio");
        if (has_video)
            n += wsprintfA(m + n, "\nPicture:\t%d x %d pixels", vid_w, vid_h);
        n += wsprintfA(m + n, "\nFrames:\t%u at %u.%03u per second\nSound:\t%s", (unsigned)frames,
                       (unsigned)(fps1000 / 1000), (unsigned)(fps1000 % 1000), lstrcmpiA(a, "true") ? "none" : "yes");
    }
    set_scale(frames_scale);
    MessageBoxA(main_wnd, m, "Properties", MB_OK | MB_ICONINFORMATION);
}

static LRESULT CALLBACK about_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        RECT top = { 0, 0, c.right, 96 };
        HBRUSH navy = CreateSolidBrush(RGB(0, 30, 90));
        FillRect(dc, &top, navy);
        DeleteObject(navy);
        draw_mark(dc, 24, 22, 110, 52, 7, RGB(255, 200, 40), RGB(80, 220, 255));
        SetBkMode(dc, TRANSPARENT);
        HFONT big = CreateFontA(-26, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, 0, 0, "Arial");
        HGDIOBJ of = SelectObject(dc, big);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutA(dc, 150, 32, "Player", 6);
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        DeleteObject(big);
        SetTextColor(dc, RGB(0, 0, 0));
        static const char *const text[] = {
            "Infinity Player, version 1.0",
            "Video for Windows (AVI): Cinepak, Video 1, RLE, uncompressed, YUV",
            "MPEG-1 video and audio, VideoCD .DAT files",
            "Wave sound, MIDI sequencer",
        };
        for (int i = 0; i < 4; i++)
            TextOutA(dc, 20, 110 + i * 18, text[i], lstrlenA(text[i]));
        (void)of;
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
            DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        EnableWindow(main_wnd, TRUE);
        SetActiveWindow(main_wnd);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void about(void)
{
    static BOOL reg;
    if (!reg) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = about_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "InfPlayAbout";
        RegisterClassA(&wc);
        reg = TRUE;
    }
    RECT pr;
    GetWindowRect(main_wnd, &pr);
    RECT r = { 0, 0, 380, 220 };
    AdjustWindowRectEx(&r, WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME);
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND a = CreateWindowExA(WS_EX_DLGMODALFRAME, "InfPlayAbout", "About " APPNAME, WS_POPUP | WS_CAPTION | WS_SYSMENU,
                             pr.left + 30, pr.top + 30, w, h, main_wnd, NULL, inst, NULL);
    HWND ok = CreateWindowA("Button", "OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 290, 184, 76, 24, a,
                            (HMENU)IDOK, inst, NULL);
    SendMessageA(ok, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    EnableWindow(main_wnd, FALSE);
    ShowWindow(a, SW_SHOW);
    SetFocus(ok);
}

/* ------------------------------------------------------------------ the trackbar */
#define TB_MARGIN 12

static int tb_x(int width, DWORD v)
{
    int span = width - 2 * TB_MARGIN;
    return TB_MARGIN + (len_units ? (int)((unsigned long long)v * span / len_units) : 0);
}

static DWORD tb_value(int width, int x)
{
    int span = width - 2 * TB_MARGIN;
    if (x <= TB_MARGIN || span <= 0)
        return 0;
    if (x >= width - TB_MARGIN)
        return len_units;
    return (DWORD)((unsigned long long)(x - TB_MARGIN) * len_units / span);
}

/* a tick step of 1, 2 or 5 times a power of ten, so the labels do not crowd */
static DWORD tick_step(int width)
{
    if (!len_units)
        return 0;
    int room = (width - 2 * TB_MARGIN) / 44;
    if (room < 1)
        room = 1;
    DWORD step = 1;
    static const DWORD m[] = { 1, 2, 5 };
    for (DWORD p = 1; p < 100000000; p *= 10)
        for (int i = 0; i < 3; i++) {
            step = m[i] * p;
            if (len_units / step <= (DWORD)room)
                return step;
        }
    return step;
}

static void tb_paint(HWND h, HDC dc)
{
    RECT c;
    GetClientRect(h, &c);
    /* double buffered */
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, c.right, c.bottom);
    HGDIOBJ ob = SelectObject(mem, bm);
    FillRect(mem, &c, GetSysColorBrush(COLOR_BTNFACE));
    /* the channel */
    RECT ch = { TB_MARGIN - 4, 12, c.right - TB_MARGIN + 4, 16 };
    FillRect(mem, &ch, (HBRUSH)GetStockObject(opened ? WHITE_BRUSH : LTGRAY_BRUSH));
    DrawEdge(mem, &ch, EDGE_SUNKEN, BF_RECT);
    /* ticks and their labels */
    SelectObject(mem, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, GetSysColor(opened ? COLOR_BTNTEXT : COLOR_GRAYTEXT));
    DWORD step = tick_step(c.right);
    HPEN tick = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNTEXT));
    HGDIOBJ op = SelectObject(mem, tick);
    if (opened && step) {
        for (DWORD v = 0;; v += step) {
            if (v > len_units)
                v = len_units;
            int x = tb_x(c.right, v);
            MoveToEx(mem, x, 27, NULL);
            LineTo(mem, x, 31);
            char lab[24];
            if (frames_scale)
                wsprintfA(lab, "%u", (unsigned)v);
            else if (step >= 1000)
                wsprintfA(lab, "%u", (unsigned)(v / 1000));
            else
                wsprintfA(lab, "%u.%02u", (unsigned)(v / 1000), (unsigned)(v % 1000 / 10));
            SIZE sz;
            GetTextExtentPoint32A(mem, lab, lstrlenA(lab), &sz);
            int lx = x - sz.cx / 2;
            if (lx < 1)
                lx = 1;
            if (lx + sz.cx > c.right - 1)
                lx = c.right - 1 - sz.cx;
            /* the end label only when it does not run into the previous one */
            if (v == len_units && v % step && x - tb_x(c.right, v - v % step) < sz.cx + 14) {
                break;
            }
            TextOutA(mem, lx, 32, lab, lstrlenA(lab));
            if (v >= len_units)
                break;
        }
        const char *unit = frames_scale ? "frames" : "sec";
        (void)unit;
    }
    SelectObject(mem, op);
    DeleteObject(tick);
    /* the thumb: a raised block with a pointed foot */
    int x = tb_x(c.right, opened ? pos_units : 0);
    POINT t[5] = { { x - 5, 3 }, { x + 5, 3 }, { x + 5, 19 }, { x, 24 }, { x - 5, 19 } };
    HBRUSH face = GetSysColorBrush(COLOR_BTNFACE);
    HPEN none = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNFACE));
    SelectObject(mem, face);
    op = SelectObject(mem, none);
    Polygon(mem, t, 5);
    HPEN hi = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNHIGHLIGHT));
    HPEN sh = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
    HPEN dk = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DDKSHADOW));
    SelectObject(mem, hi);
    MoveToEx(mem, x - 5, 19, NULL);
    LineTo(mem, x - 5, 3);
    LineTo(mem, x + 5, 3);
    MoveToEx(mem, x - 5, 19, NULL);
    LineTo(mem, x, 24);
    SelectObject(mem, dk);
    MoveToEx(mem, x + 5, 3, NULL);
    LineTo(mem, x + 5, 19);
    LineTo(mem, x - 1, 25);
    SelectObject(mem, sh);
    MoveToEx(mem, x + 4, 4, NULL);
    LineTo(mem, x + 4, 19);
    LineTo(mem, x - 1, 24);
    SelectObject(mem, op);
    DeleteObject(none);
    DeleteObject(hi);
    DeleteObject(sh);
    DeleteObject(dk);
    if (GetFocus() == h) {
        RECT f = { 2, 1, c.right - 2, 26 };
        DrawFocusRect(mem, &f);
    }
    BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bm);
    DeleteDC(mem);
}

static void tb_drag_to(HWND h, int x)
{
    RECT c;
    GetClientRect(h, &c);
    DWORD v = tb_value(c.right, x);
    if (v != pos_units) {
        pos_units = v;
        mci(NULL, 0, "seek " ALIAS " to %u", (unsigned)v);
        InvalidateRect(h, NULL, FALSE);
        UpdateWindow(h);
        RECT m;
        GetClientRect(main_wnd, &m);
        RECT pr = { 0, m.bottom - BAR_H, m.right, m.bottom };
        InvalidateRect(main_wnd, &pr, FALSE);
    }
}

static LRESULT CALLBACK track_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        tb_paint(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
        if (!opened)
            return 0;
        SetFocus(h);
        SetCapture(h);
        dragging = TRUE;
        was_playing_before_drag = mode == MCI_MODE_PLAY;
        if (was_playing_before_drag) {
            playing_notify = FALSE;
            mci(NULL, 0, "pause " ALIAS);
        }
        tb_drag_to(h, (short)LOWORD(lp));
        return 0;
    case WM_MOUSEMOVE:
        if (dragging)
            tb_drag_to(h, (short)LOWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        if (dragging) {
            tb_drag_to(h, (short)LOWORD(lp));
            dragging = FALSE;
            ReleaseCapture();
            if (was_playing_before_drag) {
                mci(NULL, 0, "play " ALIAS " notify");
                playing_notify = TRUE;
            }
            poll();
        }
        return 0;
    case WM_KEYDOWN: {
        LONG small = frames_scale ? 1 : (LONG)(len_units / 100 > 100 ? len_units / 100 : 100);
        switch (wp) {
        case VK_LEFT: seek_to((LONG)pos_units - small); break;
        case VK_RIGHT: seek_to((LONG)pos_units + small); break;
        case VK_PRIOR: seek_to((LONG)pos_units - big_step()); break;
        case VK_NEXT: seek_to((LONG)pos_units + big_step()); break;
        case VK_HOME: seek_to(0); break;
        case VK_END: seek_to((LONG)len_units); break;
        }
        return 0;
    }
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ the buttons */
static void glyph(HDC dc, int b, int cx, int cy, BOOL enabled)
{
    COLORREF col = enabled ? RGB(0, 0, 0) : GetSysColor(COLOR_GRAYTEXT);
    HBRUSH br = CreateSolidBrush(col);
    HPEN pen = CreatePen(PS_SOLID, 1, col);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    POINT p[4];
#define TRI(x0, y0, x1, y1, x2, y2) (p[0].x = (x0), p[0].y = (y0), p[1].x = (x1), p[1].y = (y1), \
                                     p[2].x = (x2), p[2].y = (y2), Polygon(dc, p, 3))
#define BOX(l, t, r, bt) Rectangle(dc, (l), (t), (r), (bt))
    switch (b) {
    case B_PLAY:
        if (mode == MCI_MODE_PLAY) {
            BOX(cx - 4, cy - 5, cx - 1, cy + 5);
            BOX(cx + 1, cy - 5, cx + 4, cy + 5);
        } else
            TRI(cx - 3, cy - 6, cx - 3, cy + 6, cx + 4, cy);
        break;
    case B_STOP:
        BOX(cx - 4, cy - 4, cx + 5, cy + 5);
        break;
    case B_EJECT:
        TRI(cx - 5, cy + 1, cx + 5, cy + 1, cx, cy - 5);
        BOX(cx - 5, cy + 3, cx + 6, cy + 6);
        break;
    case B_START:
        BOX(cx - 6, cy - 5, cx - 4, cy + 6);
        TRI(cx + 1, cy - 5, cx + 1, cy + 5, cx - 4, cy);
        TRI(cx + 6, cy - 5, cx + 6, cy + 5, cx + 1, cy);
        break;
    case B_REW:
        TRI(cx, cy - 5, cx, cy + 5, cx - 5, cy);
        TRI(cx + 5, cy - 5, cx + 5, cy + 5, cx, cy);
        break;
    case B_FWD:
        TRI(cx - 5, cy - 5, cx - 5, cy + 5, cx, cy);
        TRI(cx, cy - 5, cx, cy + 5, cx + 5, cy);
        break;
    case B_END:
        TRI(cx - 6, cy - 5, cx - 6, cy + 5, cx - 1, cy);
        TRI(cx - 1, cy - 5, cx - 1, cy + 5, cx + 4, cy);
        BOX(cx + 4, cy - 5, cx + 6, cy + 6);
        break;
    }
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static LRESULT CALLBACK button_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    int b = GetDlgCtrlID(h) - 1000;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        BOOL down = pressed_btn == b;
        FillRect(dc, &c, GetSysColorBrush(COLOR_BTNFACE));
        DrawEdge(dc, &c, down ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT);
        glyph(dc, b, c.right / 2 + down, c.bottom / 2 + down, IsWindowEnabled(h));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
        pressed_btn = b;
        SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() == h) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            RECT c;
            GetClientRect(h, &c);
            int nb = PtInRect(&c, pt) ? b : -1;
            if (nb != pressed_btn) {
                pressed_btn = nb;
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == h) {
            ReleaseCapture();
            BOOL hit = pressed_btn == b;
            pressed_btn = -1;
            InvalidateRect(h, NULL, FALSE);
            if (hit)
                button(b);
        }
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ the video area */
static LRESULT CALLBACK video_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c, r;
        GetClientRect(h, &c);
        char ret[64] = "";
        LONG v[4] = { 0, 0, 0, 0 };
        if (opened && !mci(ret, sizeof ret, "where " ALIAS " destination")) {
            const char *p = ret;
            for (int i = 0; i < 4; i++) {
                while (*p == ' ')
                    p++;
                BOOL neg = *p == '-';
                if (neg)
                    p++;
                while (*p >= '0' && *p <= '9')
                    v[i] = v[i] * 10 + *p++ - '0';
                if (neg)
                    v[i] = -v[i];
            }
        }
        /* black around the picture, the picture from the driver */
        HBRUSH blk = (HBRUSH)GetStockObject(BLACK_BRUSH);
        SetRect(&r, 0, 0, c.right, v[1]);
        FillRect(dc, &r, blk);
        SetRect(&r, 0, v[1] + v[3], c.right, c.bottom);
        FillRect(dc, &r, blk);
        SetRect(&r, 0, v[1], v[0], v[1] + v[3]);
        FillRect(dc, &r, blk);
        SetRect(&r, v[0] + v[2], v[1], c.right, v[1] + v[3]);
        FillRect(dc, &r, blk);
        if (opened)
            mci(NULL, 0, "update " ALIAS " hdc %u", (unsigned)(UINT_PTR)dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDBLCLK:
        if (has_video)
            SendMessageA(main_wnd, WM_COMMAND, IDM_FULL, 0);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(main_wnd);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ the main window */
static void paint_bar(HDC dc)
{
    RECT c;
    GetClientRect(main_wnd, &c);
    RECT bar = { 0, c.bottom - BAR_H, c.right, c.bottom };
    FillRect(dc, &bar, GetSysColorBrush(COLOR_BTNFACE));
    /* a groove between the trackbar and the buttons, like the original */
    RECT g = { 0, bar.top, c.right, bar.top + 2 };
    DrawEdge(dc, &g, EDGE_ETCHED, BF_TOP);
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    char t[80];
    if (opened) {
        char a[24], b[24];
        fmt_pos(a, pos_units);
        fmt_pos(b, len_units);
        wsprintfA(t, frames_scale ? "Frame %s of %s" : "%s / %s", a, b);
    } else {
        lstrcpyA(t, "No media open");
    }
    SIZE sz;
    GetTextExtentPoint32A(dc, t, lstrlenA(t), &sz);
    int x = c.right - sz.cx - 10, minx = 6 + NBTN * 26 + 16;
    if (x < minx)
        x = minx;
    /* a recessed readout */
    RECT box = { x - 6, bar.top + 6, c.right - 4, bar.top + 26 };
    FillRect(dc, &box, GetSysColorBrush(COLOR_BTNFACE));
    DrawEdge(dc, &box, BDR_SUNKENOUTER, BF_RECT);
    TextOutA(dc, x, bar.top + 9, t, lstrlenA(t));
    /* the mark, small, left of the readout when there is room and nothing is open */
    if (!opened && x - minx > 40)
        draw_mark(dc, x - 38, bar.top + 10, 26, 12, 2, RGB(210, 150, 0), RGB(0, 140, 190));
}

static void build_menus(void)
{
    menu_bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    AppendMenuA(file, MF_STRING, IDM_OPEN, "&Open...\tCtrl+O");
    AppendMenuA(file, MF_STRING, IDM_CLOSE, "&Close");
    AppendMenuA(file, MF_SEPARATOR, 0, NULL);
    AppendMenuA(file, MF_STRING, IDM_EXIT, "E&xit");
    menu_dev = CreatePopupMenu();
    AppendMenuA(menu_dev, MF_STRING, IDM_DEV_AVI, "&Video for Windows...");
    AppendMenuA(menu_dev, MF_STRING, IDM_DEV_MPEG, "&MPEG Video...");
    AppendMenuA(menu_dev, MF_STRING, IDM_DEV_WAVE, "&Sound...");
    AppendMenuA(menu_dev, MF_STRING, IDM_DEV_MIDI, "MIDI &Sequencer...");
    AppendMenuA(menu_dev, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu_dev, MF_STRING, IDM_PROPS, "&Properties...");
    AppendMenuA(menu_dev, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu_dev, MF_STRING, IDM_ZOOM1, "&Original Size\tCtrl+1");
    AppendMenuA(menu_dev, MF_STRING, IDM_ZOOM2, "&Double Size\tCtrl+2");
    AppendMenuA(menu_dev, MF_STRING, IDM_FULL, "&Full Screen\tAlt+Enter");
    AppendMenuA(menu_dev, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu_dev, MF_STRING, IDM_REPEAT, "Auto &Repeat");
    AppendMenuA(menu_dev, MF_STRING, IDM_REWIND, "Auto Re&wind");
    menu_scale = CreatePopupMenu();
    AppendMenuA(menu_scale, MF_STRING, IDM_TIME, "&Time");
    AppendMenuA(menu_scale, MF_STRING, IDM_FRAMES, "&Frames");
    HMENU help = CreatePopupMenu();
    AppendMenuA(help, MF_STRING, IDM_ABOUT, "&About " APPNAME "...");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)file, "&File");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)menu_dev, "&Device");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)menu_scale, "&Scale");
    AppendMenuA(menu_bar, MF_POPUP, (UINT_PTR)help, "&Help");
}

static void command(int id)
{
    switch (id) {
    case IDM_OPEN: choose(0); break;
    case IDM_DEV_AVI: choose(1); break;
    case IDM_DEV_MPEG: choose(2); break;
    case IDM_DEV_WAVE: choose(3); break;
    case IDM_DEV_MIDI: choose(4); break;
    case IDM_CLOSE: close_media(); break;
    case IDM_EXIT: DestroyWindow(main_wnd); break;
    case IDM_PROPS: properties(); break;
    case IDM_ZOOM1:
    case IDM_ZOOM2:
        zoom = id == IDM_ZOOM2 ? 2 : 1;
        zoom_chosen = TRUE;
        update_menus();
        fit_window();
        break;
    case IDM_FULL:
        if (has_video) {
            if (mode == MCI_MODE_PAUSE || (len_units && pos_units >= len_units))
                mci(NULL, 0, "seek " ALIAS " to start");
            if (!mci(NULL, 0, "play " ALIAS " fullscreen notify"))
                playing_notify = TRUE;
            poll();
        }
        break;
    case IDM_REPEAT:
        repeat_on = !repeat_on;
        update_menus();
        break;
    case IDM_REWIND:
        rewind_on = !rewind_on;
        update_menus();
        break;
    case IDM_TIME:
    case IDM_FRAMES:
        set_scale(id == IDM_FRAMES);
        break;
    case IDM_ABOUT: about(); break;
    }
}

static LRESULT CALLBACK main_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        return 0;
    case WM_SIZE:
        if (video_wnd)
            layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        RECT r = { 0, 0, 300, TRACK_H + BAR_H };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint_bar(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        command(LOWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == TIMER_POS)
            poll();
        return 0;
    case MM_MCINOTIFY:
        /* only the notification of our last play counts; superseded and aborted ones are old */
        if (wp == MCI_NOTIFY_SUCCESSFUL && playing_notify) {
            playing_notify = FALSE;
            if (repeat_on) {
                mci(NULL, 0, "seek " ALIAS " to start");
                if (!mci(NULL, 0, "play " ALIAS " notify"))
                    playing_notify = TRUE;
            } else if (opt_close) {
                PostMessageA(h, WM_CLOSE, 0, 0);
            } else if (rewind_on) {
                mci(NULL, 0, "seek " ALIAS " to start");
            }
            poll();
        }
        return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_SPACE: button(B_PLAY); return 0;
        case VK_ESCAPE: stop(); return 0;
        case VK_LEFT: case VK_RIGHT: case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END:
            SendMessageA(track_wnd, WM_KEYDOWN, wp, lp);
            return 0;
        }
        break;
    case WM_SETFOCUS:
        SetFocus(track_wnd);
        return 0;
    case WM_DESTROY:
        if (opened)
            mci(NULL, 0, "close " ALIAS);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ start */
static void parse_cmdline(char *file, int n)
{
    const char *p = GetCommandLineA();
    /* skip the program name */
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            p++;
        if (*p)
            p++;
    } else {
        while (*p && *p != ' ')
            p++;
    }
    file[0] = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        char tok[MAX_PATH];
        int k = 0;
        if (*p == '"') {
            p++;
            while (*p && *p != '"')
                if (k < MAX_PATH - 1)
                    tok[k++] = *p++;
                else
                    p++;
            if (*p)
                p++;
        } else {
            while (*p && *p != ' ' && *p != '\t')
                if (k < MAX_PATH - 1)
                    tok[k++] = *p++;
                else
                    p++;
        }
        tok[k] = 0;
        if ((tok[0] == '/' || tok[0] == '-') && !lstrcmpiA(tok + 1, "play"))
            opt_play = TRUE;
        else if ((tok[0] == '/' || tok[0] == '-') && !lstrcmpiA(tok + 1, "close"))
            opt_close = TRUE;
        else if ((tok[0] == '/' || tok[0] == '-') && (tok[1] == 'o' || tok[1] == 'O') && !tok[2])
            ;   /* /open: accepted, a file follows */
        else if (!file[0])
            lstrcpynA(file, tok, n);
    }
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmdline, int show)
{
    inst = hi;
    char file[MAX_PATH];
    parse_cmdline(file, sizeof file);
    icon_big = make_icon(32);
    icon_small = make_icon(16);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.hInstance = hi;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpfnWndProc = main_proc;
    wc.hIcon = icon_big;
    wc.lpszClassName = "InfinityPlayer";
    RegisterClassA(&wc);
    wc.hIcon = NULL;
    wc.lpfnWndProc = track_proc;
    wc.lpszClassName = "InfPlayTrack";
    RegisterClassA(&wc);
    wc.lpfnWndProc = button_proc;
    wc.lpszClassName = "InfPlayButton";
    RegisterClassA(&wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = video_proc;
    wc.lpszClassName = "InfPlayVideo";
    RegisterClassA(&wc);
    build_menus();
    RECT r = { 0, 0, MIN_W, TRACK_H + BAR_H };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
    main_wnd = CreateWindowA("InfinityPlayer", APPNAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                             CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, menu_bar, hi, NULL);
    SendMessageA(main_wnd, WM_SETICON, ICON_BIG, (LPARAM)icon_big);
    SendMessageA(main_wnd, WM_SETICON, ICON_SMALL, (LPARAM)icon_small);
    video_wnd = CreateWindowA("InfPlayVideo", "", WS_CHILD, 0, 0, 10, 10, main_wnd, NULL, hi, NULL);
    track_wnd = CreateWindowA("InfPlayTrack", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, TRACK_H, main_wnd,
                              NULL, hi, NULL);
    for (int i = 0; i < NBTN; i++)
        btn_wnd[i] = CreateWindowA("InfPlayButton", "", WS_CHILD | WS_VISIBLE, 0, 0, 26, 24, main_wnd,
                                   (HMENU)(UINT_PTR)(1000 + i), hi, NULL);
    update_menus();
    refresh_buttons();
    layout();
    ShowWindow(main_wnd, show ? show : SW_SHOWNORMAL);
    UpdateWindow(main_wnd);
    if (file[0] && open_media(file, NULL) && opt_play)
        play();
    else if (file[0] && opt_close && !opened)
        return 1;
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0)) {
        if (m.message == WM_KEYDOWN && (m.hwnd == main_wnd || IsChild(main_wnd, m.hwnd))) {
            BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (ctrl && m.wParam == 'O') {
                command(IDM_OPEN);
                continue;
            }
            if (ctrl && (m.wParam == '1' || m.wParam == '2')) {
                command(m.wParam == '1' ? IDM_ZOOM1 : IDM_ZOOM2);
                continue;
            }
            if (m.wParam == VK_SPACE && m.hwnd != main_wnd) {
                button(B_PLAY);
                continue;
            }
        }
        if (m.message == WM_SYSKEYDOWN && m.wParam == VK_RETURN) {
            command(IDM_FULL);
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}
