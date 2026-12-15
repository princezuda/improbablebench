/*
 * MCIWnd: a window class that plays anything MCI can open (video through
 * MCIAVI / MCIMPEG, sound through WINMM's own devices). The movie draws
 * into the window itself ("window <alias> handle"), above a play bar with a
 * play/stop button, a menu button and a trackbar, all drawn here. The
 * MCIWNDM_* messages and the MCI_* shortcuts of vfw.h are handled.
 */
#include "vfwint.h"
#include <commdlg.h>

#define BAR_H 26
#define BTN 22
#define TIMER_ID 0x4D57

typedef struct {
    HWND hwnd, owner;
    DWORD styles;               /* MCIWNDF_* */
    char alias[32];
    char file[MAX_PATH];
    char device[40];
    MCIDEVICEID id;
    BOOL open, video, repeat;
    int vw, vh;                 /* source size */
    int zoom;                   /* percent */
    LONG length, start;
    LONG pos;
    UINT mode;
    UINT active_ms, inactive_ms;
    MCIERROR err;
    char errtext[128];
    BOOL dragging, pressed;
    int track_x0, track_x1;
    char timefmt[16];
    int volume, speed;
    BOOL unicode_notify;
} MW;

static MCIERROR cmd(MW *m, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    extern int rtl_vsnprintf(char *, size_t, const char *, va_list);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    m->err = mciSendStringA(buf, NULL, 0, NULL);
    return m->err;
}

static MCIERROR query(MW *m, char *out, int n, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    extern int rtl_vsnprintf(char *, size_t, const char *, va_list);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    out[0] = 0;
    m->err = mciSendStringA(buf, out, n, m->hwnd);
    return m->err;
}

static LONG num(const char *s)
{
    LONG v = 0;
    int neg = *s == '-';
    if (neg)
        s++;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

static void notify_parent(MW *m, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND p = m->owner ? m->owner : GetParent(m->hwnd);
    if (p)
        PostMessageA(p, msg, wp, lp);
}

static int bar_h(MW *m) { return (m->styles & MCIWNDF_NOPLAYBAR) ? 0 : BAR_H; }

static void update_status(MW *m)
{
    if (!m->open)
        return;
    char b[64];
    UINT old_mode = m->mode;
    LONG old_pos = m->pos;
    if (!query(m, b, sizeof b, "status %s mode", m->alias)) {
        m->mode = !vfw_stricmp(b, "playing") ? MCI_MODE_PLAY : !vfw_stricmp(b, "paused") ? MCI_MODE_PAUSE
                  : !vfw_stricmp(b, "seeking") ? MCI_MODE_SEEK : !vfw_stricmp(b, "not ready") ? MCI_MODE_NOT_READY
                                                                                           : MCI_MODE_STOP;
    }
    if (!query(m, b, sizeof b, "status %s position", m->alias))
        m->pos = num(b);
    if (m->mode != old_mode && (m->styles & MCIWNDF_NOTIFYMODE))
        notify_parent(m, MCIWNDM_NOTIFYMODE, (WPARAM)m->hwnd, m->mode);
    if (m->pos != old_pos && (m->styles & MCIWNDF_NOTIFYPOS))
        notify_parent(m, MCIWNDM_NOTIFYPOS, (WPARAM)m->hwnd, m->pos);
    if (m->styles & (MCIWNDF_SHOWNAME | MCIWNDF_SHOWMODE | MCIWNDF_SHOWPOS)) {
        char t[MAX_PATH + 64] = "";
        if (m->styles & MCIWNDF_SHOWNAME) {
            const char *base = m->file;
            for (const char *p = m->file; *p; p++)
                if (*p == '\\' || *p == '/' || *p == ':')
                    base = p + 1;
            vfw_strlcpy(t, base, sizeof t);
        }
        if (m->styles & MCIWNDF_SHOWMODE) {
            const char *mn = m->mode == MCI_MODE_PLAY ? "playing" : m->mode == MCI_MODE_PAUSE ? "paused" : "stopped";
            int l = lstrlenA(t);
            rtl_snprintf(t + l, sizeof t - l, "%s(%s)", l ? " " : "", mn);
        }
        if (m->styles & MCIWNDF_SHOWPOS) {
            int l = lstrlenA(t);
            rtl_snprintf(t + l, sizeof t - l, "%s%ld", l ? " " : "", (long)m->pos);
        }
        SetWindowTextA(m->hwnd, t);
    }
    if (!(m->styles & MCIWNDF_NOPLAYBAR) && (m->mode != old_mode || m->pos != old_pos)) {
        RECT r;
        GetClientRect(m->hwnd, &r);
        r.top = r.bottom - BAR_H;
        InvalidateRect(m->hwnd, &r, FALSE);
    }
}

/* size the window around the movie (and the play bar) */
static void autosize(MW *m)
{
    if (!m->open || (m->styles & MCIWNDF_NOAUTOSIZEWINDOW))
        return;
    int w = m->video ? m->vw * m->zoom / 100 : 240;
    int h = (m->video ? m->vh * m->zoom / 100 : 0) + bar_h(m);
    if (w < 160)
        w = 160;
    RECT r = { 0, 0, w, h };
    LONG style = GetWindowLongA(m->hwnd, GWL_STYLE), ex = GetWindowLongA(m->hwnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&r, style, FALSE, ex);
    SetWindowPos(m->hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (m->styles & MCIWNDF_NOTIFYSIZE)
        notify_parent(m, MCIWNDM_NOTIFYSIZE, (WPARAM)m->hwnd, 0);
}

static void place_movie(MW *m)
{
    if (!m->open || !m->video)
        return;
    RECT r;
    GetClientRect(m->hwnd, &r);
    int w = r.right, h = r.bottom - bar_h(m);
    if (m->styles & MCIWNDF_NOAUTOSIZEMOVIE) {
        w = m->vw * m->zoom / 100;
        h = m->vh * m->zoom / 100;
    }
    if (w > 0 && h > 0)
        cmd(m, "put %s destination at 0 0 %d %d", m->alias, w, h);
}

static void close_media(MW *m)
{
    if (!m->open)
        return;
    KillTimer(m->hwnd, TIMER_ID);
    cmd(m, "close %s", m->alias);
    m->open = FALSE;
    m->video = FALSE;
    m->id = 0;
    m->file[0] = 0;
    InvalidateRect(m->hwnd, NULL, TRUE);
}

static LONG open_media(MW *m, const char *file)
{
    close_media(m);
    if (!file || !*file)
        return MCIERR_FILE_NOT_FOUND;
    vfw_strlcpy(m->file, file, sizeof m->file);
    if (cmd(m, "open \"%s\" alias %s", file, m->alias)) {
        if (!(m->styles & MCIWNDF_NOERRORDLG)) {
            char t[160];
            mciGetErrorStringA(m->err, t, sizeof t);
            MessageBoxA(m->hwnd, t, "MCI", MB_OK | MB_ICONEXCLAMATION);
        }
        if (m->styles & MCIWNDF_NOTIFYERROR)
            notify_parent(m, MCIWNDM_NOTIFYERROR, (WPARAM)m->hwnd, m->err);
        m->file[0] = 0;
        return m->err;
    }
    m->open = TRUE;
    m->id = mciGetDeviceIDA(m->alias);
    char b[64];
    m->device[0] = 0;
    MCI_SYSINFO_PARMSA si;
    (void)si;
    /* is there a picture? */
    m->video = FALSE;
    if (!query(m, b, sizeof b, "where %s source", m->alias)) {
        const char *p = b;
        LONG v[4] = { 0 };
        for (int i = 0; i < 4 && *p; i++) {
            while (*p == ' ')
                p++;
            v[i] = num(p);
            while (*p && *p != ' ')
                p++;
        }
        if (v[2] > 0 && v[3] > 0) {
            m->video = TRUE;
            m->vw = v[2];
            m->vh = v[3];
            cmd(m, "window %s handle %u", m->alias, (unsigned)(UINT_PTR)m->hwnd);
        }
    }
    if (m->timefmt[0])
        cmd(m, "set %s time format %s", m->alias, m->timefmt);
    if (!query(m, b, sizeof b, "status %s length", m->alias))
        m->length = num(b);
    m->start = 0;
    if (!query(m, b, sizeof b, "status %s start position", m->alias))
        m->start = num(b);
    autosize(m);
    place_movie(m);
    update_status(m);
    SetTimer(m->hwnd, TIMER_ID, m->inactive_ms, NULL);
    if (m->styles & MCIWNDF_NOTIFYMEDIA) {
        if (m->unicode_notify) {
            static WCHAR w[MAX_PATH];
            MultiByteToWideChar(CP_ACP, 0, m->file, -1, w, MAX_PATH);
            notify_parent(m, MCIWNDM_NOTIFYMEDIA, (WPARAM)m->hwnd, (LPARAM)w);
        } else {
            notify_parent(m, MCIWNDM_NOTIFYMEDIA, (WPARAM)m->hwnd, (LPARAM)m->file);
        }
    }
    InvalidateRect(m->hwnd, NULL, TRUE);
    return 0;
}

static LONG open_dialog(MW *m)
{
    char file[MAX_PATH] = "";
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = m->hwnd;
    ofn.lpstrFilter = "Media files\0*.avi;*.mpg;*.mpeg;*.m1v;*.dat;*.wav;*.mid\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof file;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNamePreviewA(&ofn))
        return MCIERR_FILE_NOT_FOUND;
    return open_media(m, file);
}

static LONG play(MW *m, LONG from, LONG to, BOOL rev)
{
    if (!m->open)
        return MCIERR_INVALID_DEVICE_ID;
    char extra[64] = "";
    if (from >= 0)
        rtl_snprintf(extra, sizeof extra, " from %ld", (long)from);
    if (to >= 0) {
        int l = lstrlenA(extra);
        rtl_snprintf(extra + l, sizeof extra - l, " to %ld", (long)to);
    }
    /* playing from the end starts over */
    if (from < 0 && m->length && m->pos >= m->start + m->length)
        cmd(m, "seek %s to start", m->alias);
    LONG r = cmd(m, "play %s%s%s%s notify", m->alias, extra, m->repeat ? " repeat" : "", rev ? " reverse" : "");
    SetTimer(m->hwnd, TIMER_ID, m->active_ms, NULL);
    update_status(m);
    return r;
}

static LONG seek(MW *m, LONG pos)
{
    if (!m->open)
        return MCIERR_INVALID_DEVICE_ID;
    LONG r;
    if (pos == MCIWND_START)
        r = cmd(m, "seek %s to start", m->alias);
    else if (pos == MCIWND_END)
        r = cmd(m, "seek %s to end", m->alias);
    else
        r = cmd(m, "seek %s to %ld", m->alias, (long)pos);
    update_status(m);
    return r;
}

/* ------------------------------------------------------------------ the play bar */
static void glyph_play(HDC dc, RECT *r, BOOL playing)
{
    HBRUSH b = CreateSolidBrush(RGB(0, 0, 0));
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2;
    if (playing) {
        Rectangle(dc, cx - 4, cy - 4, cx + 5, cy + 5);
    } else {
        POINT p[3] = { { cx - 3, cy - 6 }, { cx + 4, cy }, { cx - 3, cy + 6 } };
        Polygon(dc, p, 3);
    }
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
}

static void glyph_menu(HDC dc, RECT *r)
{
    HBRUSH b = CreateSolidBrush(RGB(0, 0, 0));
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2;
    POINT p[3] = { { cx - 4, cy - 2 }, { cx + 5, cy - 2 }, { cx, cy + 3 } };
    Polygon(dc, p, 3);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
}

static void bar_layout(MW *m, RECT *client, RECT *play, RECT *menu, RECT *track)
{
    int top = client->bottom - BAR_H;
    SetRect(play, 2, top + 2, 2 + BTN, top + 2 + BTN);
    if (m->styles & MCIWNDF_NOMENU)
        SetRect(menu, play->right, top, play->right, top);
    else
        SetRect(menu, play->right + 2, top + 2, play->right + 2 + BTN, top + 2 + BTN);
    SetRect(track, menu->right + 8, top + 3, client->right - 8, top + BAR_H - 3);
}

static void paint(MW *m, HDC dc)
{
    RECT c;
    GetClientRect(m->hwnd, &c);
    int bh = bar_h(m);
    /* the movie area: the device draws the picture; clear what it does not cover */
    RECT v = c;
    v.bottom -= bh;
    if (!m->open || !m->video) {
        FillRect(dc, &v, GetSysColorBrush(COLOR_BTNFACE));
    } else {
        cmd(m, "update %s hdc %u", m->alias, (unsigned)(UINT_PTR)dc);
        if (m->err)
            FillRect(dc, &v, (HBRUSH)GetStockObject(BLACK_BRUSH));
    }
    if (!bh)
        return;
    RECT bar = c;
    bar.top = c.bottom - bh;
    FillRect(dc, &bar, GetSysColorBrush(COLOR_BTNFACE));
    HPEN hl = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNHIGHLIGHT));
    HGDIOBJ op = SelectObject(dc, hl);
    MoveToEx(dc, 0, bar.top, NULL);
    LineTo(dc, c.right, bar.top);
    SelectObject(dc, op);
    DeleteObject(hl);
    RECT pb, mb, tr;
    bar_layout(m, &c, &pb, &mb, &tr);
    DrawFrameControl(dc, &pb, DFC_BUTTON, DFCS_BUTTONPUSH | (m->pressed ? DFCS_PUSHED : 0));
    glyph_play(dc, &pb, m->mode == MCI_MODE_PLAY);
    if (!(m->styles & MCIWNDF_NOMENU)) {
        DrawFrameControl(dc, &mb, DFC_BUTTON, DFCS_BUTTONPUSH);
        glyph_menu(dc, &mb);
    }
    /* trackbar: a sunken channel, ticks, and the thumb */
    int cy = (tr.top + tr.bottom) / 2;
    RECT ch = { tr.left, cy - 2, tr.right, cy + 2 };
    DrawEdge(dc, &ch, EDGE_SUNKEN, BF_RECT);
    m->track_x0 = tr.left + 5;
    m->track_x1 = tr.right - 5;
    HPEN tp = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
    op = SelectObject(dc, tp);
    for (int i = 0; i <= 10; i++) {
        int x = m->track_x0 + (m->track_x1 - m->track_x0) * i / 10;
        MoveToEx(dc, x, tr.bottom - 3, NULL);
        LineTo(dc, x, tr.bottom);
    }
    SelectObject(dc, op);
    DeleteObject(tp);
    if (m->open && m->length > 0) {
        LONG p = m->pos - m->start;
        if (p < 0)
            p = 0;
        if (p > m->length)
            p = m->length;
        int x = m->track_x0 + (int)((long long)(m->track_x1 - m->track_x0) * p / m->length);
        RECT th = { x - 5, tr.top, x + 5, tr.bottom - 3 };
        DrawEdge(dc, &th, EDGE_RAISED, BF_RECT | BF_MIDDLE);
    }
}

static LONG track_pos(MW *m, int x)
{
    if (m->track_x1 <= m->track_x0 || m->length <= 0)
        return m->start;
    if (x < m->track_x0)
        x = m->track_x0;
    if (x > m->track_x1)
        x = m->track_x1;
    return m->start + (LONG)((long long)(x - m->track_x0) * m->length / (m->track_x1 - m->track_x0));
}

enum { IDM_HALF = 100, IDM_NORMAL, IDM_DOUBLE, IDM_OPEN, IDM_CLOSE, IDM_REPEAT, IDM_COPY };

static void menu(MW *m, RECT *r)
{
    HMENU p = CreatePopupMenu();
    AppendMenuA(p, MF_STRING | (m->zoom == 50 ? MF_CHECKED : 0) | (m->video ? 0 : MF_GRAYED), IDM_HALF, "&Half size");
    AppendMenuA(p, MF_STRING | (m->zoom == 100 ? MF_CHECKED : 0) | (m->video ? 0 : MF_GRAYED), IDM_NORMAL,
                "&Normal size");
    AppendMenuA(p, MF_STRING | (m->zoom == 200 ? MF_CHECKED : 0) | (m->video ? 0 : MF_GRAYED), IDM_DOUBLE,
                "&Double size");
    AppendMenuA(p, MF_SEPARATOR, 0, NULL);
    AppendMenuA(p, MF_STRING | (m->repeat ? MF_CHECKED : 0), IDM_REPEAT, "&Repeat");
    if (!(m->styles & MCIWNDF_NOOPEN)) {
        AppendMenuA(p, MF_SEPARATOR, 0, NULL);
        AppendMenuA(p, MF_STRING, IDM_OPEN, "&Open...");
        AppendMenuA(p, MF_STRING | (m->open ? 0 : MF_GRAYED), IDM_CLOSE, "&Close");
    }
    POINT pt = { r->left, r->top };
    ClientToScreen(m->hwnd, &pt);
    int id = TrackPopupMenu(p, TPM_RETURNCMD | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, m->hwnd, NULL);
    DestroyMenu(p);
    switch (id) {
    case IDM_HALF: SendMessageA(m->hwnd, MCIWNDM_SETZOOM, 0, 50); break;
    case IDM_NORMAL: SendMessageA(m->hwnd, MCIWNDM_SETZOOM, 0, 100); break;
    case IDM_DOUBLE: SendMessageA(m->hwnd, MCIWNDM_SETZOOM, 0, 200); break;
    case IDM_REPEAT: m->repeat = !m->repeat; break;
    case IDM_OPEN: open_dialog(m); break;
    case IDM_CLOSE: close_media(m); break;
    }
}

/* copy an ANSI answer into the caller's buffer, converting for the W messages */
static LONG give(const char *s, WPARAM len, LPARAM buf, BOOL wide)
{
    if (!buf || !len)
        return 0;
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, s, -1, (WCHAR *)buf, (int)len);
    else
        vfw_strlcpy((char *)buf, s, (int)len);
    return 0;
}

static const char *ansi_arg(LPARAM lp, BOOL wide, char *tmp, int n)
{
    if (!lp)
        return NULL;
    if (!wide)
        return (const char *)lp;
    WideCharToMultiByte(CP_ACP, 0, (const WCHAR *)lp, -1, tmp, n, NULL, NULL);
    return tmp;
}

static LRESULT CALLBACK mciwnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    MW *m = (MW *)GetWindowLongA(hwnd, 0);
    if (msg == WM_NCCREATE) {
        m = vfw_alloc(sizeof *m);
        if (!m)
            return FALSE;
        m->hwnd = hwnd;
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        m->styles = cs->style & 0xFFFF;
        rtl_snprintf(m->alias, sizeof m->alias, "mciwnd%u", (unsigned)(UINT_PTR)hwnd);
        m->zoom = 100;
        m->active_ms = 250;
        m->inactive_ms = 1000;
        m->volume = 1000;
        m->speed = 1000;
        SetWindowLongA(hwnd, 0, (LONG)m);
    }
    if (!m)
        return DefWindowProcA(hwnd, msg, wp, lp);
    char tmp[MAX_PATH];
    BOOL wide = FALSE;
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (cs->lpCreateParams && *(const char *)cs->lpCreateParams)
            open_media(m, (const char *)cs->lpCreateParams);
        return 0;
    }
    case WM_DESTROY:
        close_media(m);
        return 0;
    case WM_NCDESTROY:
        vfw_free(m);
        SetWindowLongA(hwnd, 0, 0);
        return 0;
    case WM_SIZE:
        place_movie(m);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint(m, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wp == TIMER_ID) {
            UINT was = m->mode;
            update_status(m);
            if (was == MCI_MODE_PLAY && m->mode != MCI_MODE_PLAY)
                SetTimer(hwnd, TIMER_ID, m->inactive_ms, NULL);
        }
        return 0;
    case MM_MCINOTIFY:
        update_status(m);
        return 0;
    case WM_LBUTTONDOWN: {
        if (!bar_h(m))
            break;
        RECT c, pb, mb, tr;
        GetClientRect(hwnd, &c);
        bar_layout(m, &c, &pb, &mb, &tr);
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (PtInRect(&pb, pt)) {
            if (m->mode == MCI_MODE_PLAY)
                SendMessageA(hwnd, MCI_STOP, 0, 0);
            else
                SendMessageA(hwnd, MCI_PLAY, 0, 0);
        } else if (PtInRect(&mb, pt)) {
            menu(m, &mb);
        } else if (PtInRect(&tr, pt) && m->open) {
            if (m->mode == MCI_MODE_PLAY)
                cmd(m, "stop %s", m->alias);
            m->dragging = TRUE;
            SetCapture(hwnd);
            seek(m, track_pos(m, pt.x));
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (m->dragging)
            seek(m, track_pos(m, (short)LOWORD(lp)));
        return 0;
    case WM_LBUTTONUP:
        if (m->dragging) {
            m->dragging = FALSE;
            ReleaseCapture();
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_SPACE)
            SendMessageA(hwnd, m->mode == MCI_MODE_PLAY ? MCI_STOP : MCI_PLAY, 0, 0);
        else if (wp == VK_HOME)
            seek(m, MCIWND_START);
        else if (wp == VK_END)
            seek(m, MCIWND_END);
        else if (wp == VK_LEFT && m->open)
            cmd(m, "step %s reverse", m->alias), update_status(m);
        else if (wp == VK_RIGHT && m->open)
            cmd(m, "step %s", m->alias), update_status(m);
        return 0;
    /* the MCI_* shortcuts */
    case MCI_PLAY:
        return play(m, -1, -1, FALSE);
    case MCI_STOP:
        if (!m->open)
            return MCIERR_INVALID_DEVICE_ID;
        cmd(m, "stop %s", m->alias);
        update_status(m);
        return m->err;
    case MCI_PAUSE:
        cmd(m, "pause %s", m->alias);
        update_status(m);
        return m->err;
    case MCI_RESUME:
        cmd(m, "resume %s", m->alias);
        update_status(m);
        return m->err;
    case MCI_SEEK:
        return seek(m, (LONG)lp);
    case MCI_STEP:
        if (!m->open)
            return MCIERR_INVALID_DEVICE_ID;
        cmd(m, (LONG)lp < 0 ? "step %s by %ld reverse" : "step %s by %ld", m->alias,
            (long)((LONG)lp < 0 ? -(LONG)lp : (LONG)lp));
        update_status(m);
        return m->err;
    case MCI_CLOSE:
        close_media(m);
        return 0;
    case MCI_SAVE:
    case MCI_RECORD:
        return MCIERR_UNSUPPORTED_FUNCTION;
    case MCIWNDM_PLAYFROM:
        return play(m, (LONG)lp, -1, FALSE);
    case MCIWNDM_PLAYTO:
        return play(m, -1, (LONG)lp, FALSE);
    case MCIWNDM_PLAYREVERSE:
        return play(m, -1, -1, TRUE);
    case MCIWNDM_OPENW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_OPENA:
        if (lp == -1)
            return open_dialog(m);
        return open_media(m, ansi_arg(lp, wide, tmp, sizeof tmp));
    case MCIWNDM_NEWW:
    case MCIWNDM_NEWA:
        return MCIERR_UNSUPPORTED_FUNCTION;
    case MCIWNDM_GETDEVICEID:
        return m->open ? m->id : 0;
    case MCIWNDM_GETALIAS:
        return m->open ? m->id : 0;
    case MCIWNDM_GETSTART:
        return m->start;
    case MCIWNDM_GETLENGTH:
        return m->length;
    case MCIWNDM_GETEND:
        return m->start + m->length;
    case MCIWNDM_GETPOSITIONW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETPOSITIONA:
        update_status(m);
        if (lp && wp) {
            char b[32];
            rtl_snprintf(b, sizeof b, "%ld", (long)m->pos);
            give(b, wp, lp, wide);
        }
        return m->pos;
    case MCIWNDM_GETMODEW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETMODEA:
        update_status(m);
        if (lp && wp)
            give(!m->open ? "not ready" : m->mode == MCI_MODE_PLAY ? "playing" : m->mode == MCI_MODE_PAUSE ? "paused"
                                                                                                       : "stopped",
                 wp, lp, wide);
        return m->open ? m->mode : MCI_MODE_NOT_READY;
    case MCIWNDM_SENDSTRINGW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_SENDSTRINGA: {
        const char *s = ansi_arg(lp, wide, tmp, sizeof tmp);
        if (!s)
            return MCIERR_MISSING_COMMAND_STRING;
        m->err = mciSendStringA(s, m->errtext, sizeof m->errtext, hwnd);
        return m->err;
    }
    case MCIWNDM_RETURNSTRINGW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_RETURNSTRINGA:
        give(m->errtext, wp, lp, wide);
        return 0;
    case MCIWNDM_GETERRORW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETERRORA: {
        char t[160];
        mciGetErrorStringA(m->err, t, sizeof t);
        give(t, wp, lp, wide);
        return m->err;
    }
    case MCIWNDM_GETFILENAMEW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETFILENAMEA:
        give(m->file, wp, lp, wide);
        return 0;
    case MCIWNDM_GETDEVICEW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETDEVICEA: {
        char b[64] = "";
        if (m->open)
            query(m, b, sizeof b, "info %s product", m->alias);
        give(b, wp, lp, wide);
        return 0;
    }
    case MCIWNDM_SETTIMEFORMATW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_SETTIMEFORMATA: {
        const char *s = ansi_arg(lp, wide, tmp, sizeof tmp);
        if (!s)
            return MCIERR_MISSING_PARAMETER;
        vfw_strlcpy(m->timefmt, s, sizeof m->timefmt);
        if (m->open) {
            char b[32];
            cmd(m, "set %s time format %s", m->alias, s);
            if (!query(m, b, sizeof b, "status %s length", m->alias))
                m->length = num(b);
            update_status(m);
        }
        return m->err;
    }
    case MCIWNDM_GETTIMEFORMATW:
        wide = TRUE;
        /* fall through */
    case MCIWNDM_GETTIMEFORMATA: {
        char b[32] = "";
        if (m->open)
            query(m, b, sizeof b, "status %s time format", m->alias);
        give(b, wp, lp, wide);
        return !vfw_stricmp(b, "frames") ? MCI_FORMAT_FRAMES : MCI_FORMAT_MILLISECONDS;
    }
    case MCIWNDM_SETZOOM:
        m->zoom = lp > 0 ? (int)lp : 100;
        autosize(m);
        place_movie(m);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case MCIWNDM_GETZOOM:
        return m->zoom;
    case MCIWNDM_SETREPEAT:
        m->repeat = lp != 0;
        return 0;
    case MCIWNDM_GETREPEAT:
        return m->repeat;
    case MCIWNDM_SETVOLUME:
        m->volume = (int)lp;
        if (m->open)
            cmd(m, "setaudio %s volume to %d", m->alias, (int)lp);
        return 0;
    case MCIWNDM_GETVOLUME:
        return m->volume;
    case MCIWNDM_SETSPEED:
        m->speed = (int)lp;
        if (m->open)
            cmd(m, "set %s speed %d", m->alias, (int)lp);
        return m->err;
    case MCIWNDM_GETSPEED:
        return m->speed;
    case MCIWNDM_SETTIMERS:
        m->active_ms = wp ? (UINT)wp : 250;
        m->inactive_ms = lp ? (UINT)lp : 1000;
        return 0;
    case MCIWNDM_SETACTIVETIMER:
        m->active_ms = wp ? (UINT)wp : 250;
        return 0;
    case MCIWNDM_SETINACTIVETIMER:
        m->inactive_ms = wp ? (UINT)wp : 1000;
        return 0;
    case MCIWNDM_GETACTIVETIMER:
        return m->active_ms;
    case MCIWNDM_GETINACTIVETIMER:
        return m->inactive_ms;
    case MCIWNDM_GETSTYLES:
        return m->styles;
    case MCIWNDM_CHANGESTYLES:
        m->styles = (m->styles & ~(DWORD)wp) | ((DWORD)lp & (DWORD)wp);
        autosize(m);
        place_movie(m);
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case MCIWNDM_SETOWNER:
        m->owner = (HWND)wp;
        return 0;
    case MCIWNDM_GET_SOURCE:
    case MCIWNDM_GET_DEST: {
        RECT *r = (RECT *)lp;
        char b[64];
        if (!r || !m->open)
            return MCIERR_INVALID_DEVICE_ID;
        if (query(m, b, sizeof b, msg == MCIWNDM_GET_SOURCE ? "where %s source" : "where %s destination", m->alias))
            return m->err;
        LONG v[4] = { 0 };
        const char *p = b;
        for (int i = 0; i < 4 && *p; i++) {
            while (*p == ' ')
                p++;
            v[i] = num(p);
            while (*p && *p != ' ')
                p++;
        }
        SetRect(r, v[0], v[1], v[0] + v[2], v[1] + v[3]);
        return 0;
    }
    case MCIWNDM_PUT_SOURCE:
    case MCIWNDM_PUT_DEST: {
        RECT *r = (RECT *)lp;
        if (!r || !m->open)
            return MCIERR_INVALID_DEVICE_ID;
        return cmd(m, "put %s %s at %d %d %d %d", m->alias, msg == MCIWNDM_PUT_SOURCE ? "source" : "destination",
                   (int)r->left, (int)r->top, (int)(r->right - r->left), (int)(r->bottom - r->top));
    }
    case MCIWNDM_CAN_PLAY:
    case MCIWNDM_CAN_WINDOW:
        return m->open && (msg == MCIWNDM_CAN_PLAY || m->video);
    case MCIWNDM_CAN_RECORD:
    case MCIWNDM_CAN_SAVE:
    case MCIWNDM_CAN_EJECT:
    case MCIWNDM_CAN_CONFIG:
    case MCIWNDM_EJECT:
        return FALSE;
    case MCIWNDM_REALIZE:
        if (m->open)
            cmd(m, "realize %s %s", m->alias, wp ? "background" : "normal");
        return 0;
    case MCIWNDM_PALETTEKICK:
    case MCIWNDM_VALIDATEMEDIA:
        update_status(m);
        return 0;
    case MCIWNDM_GETPALETTE:
        return 0;
    case MCIWNDM_SETPALETTE:
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static volatile LONG registered;

BOOL vfw_register_mciwnd(void)
{
    if (registered)
        return TRUE;
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS | CS_GLOBALCLASS;
    wc.lpfnWndProc = mciwnd_proc;
    wc.cbWndExtra = sizeof(void *);
    wc.hInstance = vfw_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = "MCIWndClass";
    if (!RegisterClassA(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return FALSE;
    registered = 1;
    return TRUE;
}

BOOL WINAPIV MCIWndRegisterClass(void) { return vfw_register_mciwnd(); }

HWND WINAPIV MCIWndCreateA(HWND hwndParent, HINSTANCE hInstance, DWORD dwStyle, LPCSTR szFile)
{
    if (!vfw_register_mciwnd())
        return NULL;
    DWORD ws = dwStyle & 0xFFFF0000u;
    if (!ws)
        ws = hwndParent ? (WS_CHILD | WS_BORDER | WS_VISIBLE) : (WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    if (!hwndParent)
        ws &= ~WS_CHILD;
    return CreateWindowExA(0, "MCIWndClass", "", ws | (dwStyle & 0xFFFF), CW_USEDEFAULT, 0, 320, 100, hwndParent,
                           NULL, hInstance ? hInstance : vfw_inst, (LPVOID)(szFile ? szFile : ""));
}

HWND WINAPIV MCIWndCreateW(HWND hwndParent, HINSTANCE hInstance, DWORD dwStyle, LPCWSTR szFile)
{
    static char a[MAX_PATH];
    a[0] = 0;
    if (szFile)
        WideCharToMultiByte(CP_ACP, 0, szFile, -1, a, sizeof a, NULL, NULL);
    HWND h = MCIWndCreateA(hwndParent, hInstance, dwStyle, a);
    if (h) {
        MW *m = (MW *)GetWindowLongA(h, 0);
        if (m)
            m->unicode_notify = TRUE;
    }
    return h;
}
