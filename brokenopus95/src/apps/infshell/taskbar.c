/* The taskbar: the Start button with the ∞ mark, one button per program
 * window (pressed for the active one, flashing on request, a right-click
 * window menu), paging arrows when they do not fit, and the tray with the
 * clock. It never takes the activation away from the program being worked
 * in (WS_EX_NOACTIVATE), which is what lets a click on the active program's
 * button minimise it. It is also the shell window USER sends its hook
 * notifications to. In the middle sits the skin's helper character, which
 * slides up with tips. */
#include "shell.h"
#include <shellapi.h>
#include "infshell.h"

/* the class name programs look for (FindWindow("Shell_TrayWnd")) */
#define TB_CLASS "Shell_TrayWnd"
#define TIP_CLASS "InfShellTip"
#define CHAR_CLASS "InfShellCharacter"
#define MAXTASKS 64
#define BTN_MAX 160
#define BTN_MIN 44
#define CHAR_SLOT 36

typedef struct {
    HWND h;
    char title[160];
    HICON icon;
    int flash;                  /* remaining half-periods */
    BOOL hung, iconic;
} TASK;

static TASK tasks[MAXTASKS];
static int ntasks;
static HWND active_task;
static CANVAS tcv;
static RECT start_r, tray_r, area_r, char_r, page_up_r, page_dn_r;

/* notification-area icons added with Shell_NotifyIcon (SHELL32 sends them
 * as WM_COPYDATA 'INSI', see win32/include/infshell.h) */
#define MAX_TRAY 24
typedef struct {
    HWND owner;
    UINT id, cbmsg;
    HICON icon;
    BOOL hidden;
    char tip[128];
    RECT r;
} TRAYICON;
static TRAYICON tray[MAX_TRAY];
static int ntray;

static int tray_visible(void)
{
    int n = 0;
    for (int i = 0; i < ntray; i++)
        if (!tray[i].hidden && tray[i].icon)
            n++;
    return n;
}

static int tray_find(HWND owner, UINT id)
{
    for (int i = 0; i < ntray; i++)
        if (tray[i].owner == owner && tray[i].id == id)
            return i;
    return -1;
}

static void tray_remove(int i)
{
    if (tray[i].icon)
        DestroyIcon(tray[i].icon);
    for (int k = i; k < ntray - 1; k++)
        tray[k] = tray[k + 1];
    ntray--;
}

static void tray_apply(TRAYICON *t, const INFTRAYDATA *d)
{
    if (d->uFlags & NIF_MESSAGE)
        t->cbmsg = d->uCallbackMessage;
    if (d->uFlags & NIF_ICON) {
        if (t->icon)
            DestroyIcon(t->icon);
        t->icon = d->hIcon ? CopyIcon((HICON)(ULONG_PTR)d->hIcon) : NULL;
    }
    if (d->uFlags & NIF_TIP)
        WideCharToMultiByte(CP_ACP, 0, d->szTip, -1, t->tip, sizeof t->tip, NULL, NULL);
    if (d->uFlags & 8 /* NIF_STATE */)
        t->hidden = (d->dwState & d->dwStateMask & 1 /* NIS_HIDDEN */) != 0;
}

static BOOL tray_message(const INFTRAYDATA *d)
{
    HWND owner = (HWND)(ULONG_PTR)d->hWnd;
    int i = tray_find(owner, d->uID);
    switch (d->dwMessage) {
    case NIM_ADD:
        if (i >= 0 || ntray >= MAX_TRAY || !IsWindow(owner))
            return FALSE;
        memset(&tray[ntray], 0, sizeof tray[ntray]);
        tray[ntray].owner = owner;
        tray[ntray].id = d->uID;
        tray_apply(&tray[ntray], d);
        ntray++;
        break;
    case NIM_MODIFY:
        if (i < 0)
            return FALSE;
        tray_apply(&tray[i], d);
        break;
    case NIM_DELETE:
        if (i < 0)
            return FALSE;
        tray_remove(i);
        break;
    default:
        return i >= 0;
    }
    return TRUE;
}

/* icons whose owner window is gone go away (a program that crashed) */
static BOOL tray_prune(void)
{
    BOOL changed = FALSE;
    for (int i = ntray - 1; i >= 0; i--)
        if (!IsWindow(tray[i].owner)) {
            tray_remove(i);
            changed = TRUE;
        }
    return changed;
}

static int tray_hit(POINT p)
{
    for (int i = 0; i < ntray; i++)
        if (!tray[i].hidden && tray[i].icon && PtInRect(&tray[i].r, p))
            return i;
    return -1;
}

static void tray_notify(int i, UINT mouse_msg)
{
    if (i >= 0 && tray[i].cbmsg)
        PostMessageA(tray[i].owner, tray[i].cbmsg, tray[i].id, mouse_msg);
}
static RECT btn_r[MAXTASKS];
static int first_visible, visible_count;
static BOOL paging;
static BOOL start_pressed;
static int pressed_btn = -1;
static char clock_text[32];
static int hover_what = -1;     /* 0 start, 1 clock, 2 volume, 3 network, 4 character, 10+i task */
static DWORD hover_since;
static BOOL tip_shown;
static RECT vol_r, net_r, clock_r;

/* ------------------------------------------------------------------ the task list */
static BOOL is_task(HWND h)
{
    DWORD style = 0, ex = 0;
    HWND owner = NULL;
    if (!InfGetWindowInfo(h, &style, &ex, &owner, NULL))
        return FALSE;
    /* as on Windows: a captionless WS_POPUP (a full-screen game) has a button too */
    if (!(style & WS_VISIBLE) || (ex & WS_EX_TOOLWINDOW))
        return FALSE;
    if (owner && !(ex & WS_EX_APPWINDOW))
        return FALSE;
    if (h == g_desktop || h == g_taskbar)
        return FALSE;
    return TRUE;
}

typedef struct {
    HWND list[MAXTASKS];
    int n;
} ENUMCTX;

static BOOL CALLBACK enum_task(HWND h, LPARAM lp)
{
    ENUMCTX *c = (ENUMCTX *)lp;
    if (c->n < MAXTASKS && is_task(h))
        c->list[c->n++] = h;
    return TRUE;
}

static BOOL refresh_tasks(void)
{
    ENUMCTX c;
    c.n = 0;
    EnumWindows(enum_task, (LPARAM)&c);
    BOOL changed = FALSE;
    /* keep the order buttons already have; drop the gone; append the new */
    TASK nt[MAXTASKS];
    int n = 0;
    for (int i = 0; i < ntasks; i++) {
        BOOL still = FALSE;
        for (int k = 0; k < c.n; k++)
            if (c.list[k] == tasks[i].h)
                still = TRUE;
        if (still)
            nt[n++] = tasks[i];
        else
            changed = TRUE;
    }
    /* new windows go on the end, oldest first (handles grow with creation) */
    HWND fresh[MAXTASKS];
    int nf = 0;
    for (int k = 0; k < c.n; k++) {
        BOOL known = FALSE;
        for (int i = 0; i < n; i++)
            if (nt[i].h == c.list[k])
                known = TRUE;
        if (!known)
            fresh[nf++] = c.list[k];
    }
    for (int i = 1; i < nf; i++) {
        HWND t = fresh[i];
        int j = i - 1;
        while (j >= 0 && (u32)fresh[j] > (u32)t) {
            fresh[j + 1] = fresh[j];
            j--;
        }
        fresh[j + 1] = t;
    }
    for (int k = 0; k < nf && n < MAXTASKS; k++) {
        memset(&nt[n], 0, sizeof nt[n]);
        nt[n++].h = fresh[k];
        changed = TRUE;
    }
    for (int i = 0; i < n; i++) {
        char t[160];
        if (!GetWindowTextA(nt[i].h, t, sizeof t))
            t[0] = 0;
        if (lstrcmpA(t, nt[i].title)) {
            scopy(nt[i].title, t, sizeof nt[i].title);
            changed = TRUE;
        }
        HICON ic = NULL;
        InfGetWindowInfo(nt[i].h, NULL, NULL, NULL, &ic);
        if (ic != nt[i].icon) {
            nt[i].icon = ic;
            changed = TRUE;
        }
        BOOL hung = IsHungAppWindow(nt[i].h), iconic = IsIconic(nt[i].h);
        if (hung != nt[i].hung || iconic != nt[i].iconic)
            changed = TRUE;
        nt[i].hung = hung;
        nt[i].iconic = iconic;
    }
    memcpy(tasks, nt, n * sizeof(TASK));
    ntasks = n;
    HWND fg = GetForegroundWindow(), act = NULL;
    for (int i = 0; i < ntasks; i++)
        if (tasks[i].h == fg)
            act = fg;
    if (act != active_task) {
        active_task = act;
        changed = TRUE;
    }
    return changed;
}

/* ------------------------------------------------------------------ layout */
static COLORREF face(void) { return g_skin.have_tb ? g_skin.tb_face : sysc(COLOR_3DFACE); }
static COLORREF text_col(void) { return g_skin.have_tb ? g_skin.tb_text : sysc(COLOR_BTNTEXT); }

static BOOL have_character(void);

static void layout(void)
{
    HDC dc = tcv.dc;
    if (!dc)
        return;
    SelectObject(dc, g_font_bold);
    int sw = tx_width(dc, "Start", 5);
    SelectObject(dc, g_font);
    int stw = 6 + 30 + 2 + sw + 7;
    if (g_start_img) {
        int ih = 20, iw = g_start_img_w * ih / (g_start_img_h ? g_start_img_h : 1);
        if (iw > 90)
            iw = 90;
        stw = iw + 10;
    }
    SetRect(&start_r, 2, 4, 2 + stw, TASKBAR_H - 2);
    int cw = tx_width(dc, clock_text[0] ? clock_text : "12:00 PM", -1);
    int ntv = tray_visible();
    int trw = 4 + 18 * ntv + 18 + 18 + 6 + cw + 10;
    SetRect(&tray_r, g_sw - 2 - trw, 4, g_sw - 2, TASKBAR_H - 2);
    int tx = tray_r.left + 4;
    for (int i = 0; i < ntray; i++) {
        if (tray[i].hidden || !tray[i].icon) {
            SetRectEmpty(&tray[i].r);
            continue;
        }
        SetRect(&tray[i].r, tx, 6, tx + 16, 22);
        tx += 18;
    }
    SetRect(&vol_r, tx, 6, tx + 16, 22);
    SetRect(&net_r, tx + 18, 6, tx + 34, 22);
    SetRect(&clock_r, tx + 38, 4, tray_r.right - 2, TASKBAR_H - 2);
    SetRect(&area_r, start_r.right + 6, 4, tray_r.left - 6, TASKBAR_H - 2);
    SetRectEmpty(&char_r);
    int W = area_r.right - area_r.left;
    BOOL chr = have_character();
    if (chr)
        W -= CHAR_SLOT;
    int n = ntasks;
    paging = FALSE;
    int bw = n ? (W - (n - 1) * 3) / n : BTN_MAX;
    if (bw > BTN_MAX)
        bw = BTN_MAX;
    first_visible = first_visible < 0 ? 0 : first_visible;
    visible_count = n;
    if (n && bw < BTN_MIN) {
        paging = TRUE;
        W -= 20;
        visible_count = (W + 3) / (BTN_MIN + 3);
        if (visible_count < 1)
            visible_count = 1;
        bw = (W - (visible_count - 1) * 3) / visible_count;
        if (first_visible > n - visible_count)
            first_visible = n - visible_count;
        if (first_visible < 0)
            first_visible = 0;
    } else
        first_visible = 0;
    /* buttons flow left to right, stepping over the character slot in the middle */
    int mid = area_r.left + (area_r.right - area_r.left) / 2;
    if (chr)
        SetRect(&char_r, mid - CHAR_SLOT / 2, 1, mid + CHAR_SLOT / 2, TASKBAR_H);
    int x = area_r.left;
    for (int i = 0; i < n; i++) {
        SetRectEmpty(&btn_r[i]);
        if (i < first_visible || i >= first_visible + visible_count)
            continue;
        if (chr && x < char_r.right && x + bw > char_r.left)
            x = char_r.right + 2;
        SetRect(&btn_r[i], x, 4, x + bw, TASKBAR_H - 2);
        x += bw + 3;
    }
    if (paging) {
        int px = area_r.right - 16;
        SetRect(&page_up_r, px, 3, px + 16, 14);
        SetRect(&page_dn_r, px, 14, px + 16, 25);
    }
}

RECT taskbar_start_rect(void)
{
    RECT r = start_r;
    OffsetRect(&r, 0, g_sh - TASKBAR_H);
    return r;
}

/* ------------------------------------------------------------------ painting */
static void draw_button_face(CANVAS *c, const RECT *r, BOOL down, BOOL active)
{
    fill(c->dc, r, face());
    if (active) {
        /* the Win95 checkerboard of a latched button */
        GdiFlush();
        u32 a = px_rgb(sysc(COLOR_3DHILIGHT));
        for (int y = r->top + 2; y < r->bottom - 2; y++)
            for (int x = r->left + 2 + ((y + r->left) & 1); x < r->right - 2; x += 2)
                if (x >= 0 && x < c->w && y >= 0 && y < c->h)
                    c->px[y * c->w + x] = a;
    }
    if (down || active)
        edge_pressed(c->dc, r);
    else
        edge_raised(c->dc, r);
}

static void paint(HDC dc)
{
    if (!cv_ensure(&tcv, g_sw, TASKBAR_H))
        return;
    layout();
    CANVAS *c = &tcv;
    RECT all = { 0, 0, g_sw, TASKBAR_H };
    fill(c->dc, &all, face());
    hline(c->dc, 0, g_sw, 0, sysc(COLOR_3DLIGHT));
    hline(c->dc, 0, g_sw, 1, sysc(COLOR_3DHILIGHT));
    /* Start */
    draw_button_face(c, &start_r, start_pressed, FALSE);
    int off = start_pressed ? 1 : 0;
    if (g_start_img) {
        int ih = start_r.bottom - start_r.top - 6, iw = g_start_img_w * ih / (g_start_img_h ? g_start_img_h : 1);
        if (iw > start_r.right - start_r.left - 8)
            iw = start_r.right - start_r.left - 8;
        u32 *s = img_scale(g_start_img, g_start_img_w, g_start_img_h, iw, ih);
        if (s) {
            blend_argb(c, start_r.left + (start_r.right - start_r.left - iw) / 2 + off, start_r.top + 3 + off, s, iw, ih);
            xfree(s);
        }
    } else {
        int ix = start_r.left + 5 + off, iy = start_r.top + 6 + off;
        COLORREF ic = g_skin.have_tb ? g_skin.start_text : RGB(0, 128, 128);
        draw_inf(c, ix - 1, iy - 2, 30, 13, RGB(0, 0, 0), 40);
        draw_inf(c, ix - 1, iy - 2, 30, 13, ic, 24);
        SelectObject(c->dc, g_font_bold);
        RECT tr = { start_r.left + 37 + off, start_r.top + off, start_r.right, start_r.bottom + off };
        tx_rect(c, &tr, "Start", text_col(), DT_LEFT);
        SelectObject(c->dc, g_font);
    }
    /* program buttons */
    for (int i = 0; i < ntasks; i++) {
        if (IsRectEmpty(&btn_r[i]))
            continue;
        TASK *t = &tasks[i];
        RECT r = btn_r[i];
        BOOL act = t->h == active_task && !t->iconic;
        BOOL flash_on = t->flash > 0 && (t->flash & 1);
        if (flash_on) {
            fill(c->dc, &r, sysc(COLOR_HIGHLIGHT));
            edge_raised(c->dc, &r);
        } else
            draw_button_face(c, &r, pressed_btn == i, act);
        int o = (act || pressed_btn == i) ? 1 : 0;
        HICON ic = t->icon ? t->icon : icon_stock(IC_APP, 16);
        draw_icon(c, ic, r.left + 4 + o, r.top + (r.bottom - r.top - 16) / 2 + o, 16);
        SelectObject(c->dc, act ? g_font_bold : g_font);
        RECT tr = { r.left + 24 + o, r.top + o, r.right - 4 + o, r.bottom + o };
        char title[180];
        wsprintfA(title, t->hung ? "%s (Not responding)" : "%s", t->title);
        if (tr.right > tr.left + 6)
            tx_rect(c, &tr, title, flash_on ? sysc(COLOR_HIGHLIGHTTEXT) : text_col(), DT_LEFT);
        SelectObject(c->dc, g_font);
    }
    if (paging) {
        draw_button_face(c, &page_up_r, FALSE, FALSE);
        draw_button_face(c, &page_dn_r, FALSE, FALSE);
        BOOL can_up = first_visible > 0, can_dn = first_visible + visible_count < ntasks;
        draw_arrow_up(c->dc, page_up_r.left + 4, page_up_r.top + 3, can_up ? text_col() : sysc(COLOR_GRAYTEXT));
        draw_arrow_down(c->dc, page_dn_r.left + 4, page_dn_r.top + 3, can_dn ? text_col() : sysc(COLOR_GRAYTEXT));
    }
    /* the character's peek */
    if (!IsRectEmpty(&char_r) && g_skin.character[0]) {
        extern u32 *char_small;
        extern int char_small_w, char_small_h;
        if (char_small)
            blend_argb(c, char_r.left + (CHAR_SLOT - char_small_w) / 2, TASKBAR_H - char_small_h - 1, char_small,
                       char_small_w, char_small_h);
    }
    /* tray */
    edge_thin_sunken(c->dc, &tray_r);
    for (int i = 0; i < ntray; i++)
        if (!tray[i].hidden && tray[i].icon)
            draw_icon(c, tray[i].icon, tray[i].r.left, tray[i].r.top, 16);
    draw_icon(c, icon_stock(IC_VOLUME, 16), vol_r.left, vol_r.top, 16);
    draw_icon(c, icon_stock(IC_NETWORK, 16), net_r.left, net_r.top, 16);
    tx_rect(c, &clock_r, clock_text, text_col(), DT_CENTER);
    BitBlt(dc, 0, 0, g_sw, TASKBAR_H, c->dc, 0, 0, SRCCOPY);
}

void taskbar_repaint(void)
{
    if (g_taskbar)
        InvalidateRect(g_taskbar, NULL, FALSE);
}

void taskbar_set_start_pressed(BOOL p)
{
    if (start_pressed != p) {
        start_pressed = p;
        taskbar_repaint();
    }
}

static BOOL update_clock(void)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    char t[32];
    int h = st.wHour % 12;
    wsprintfA(t, "%d:%02d %s", h ? h : 12, st.wMinute, st.wHour < 12 ? "AM" : "PM");
    if (lstrcmpA(t, clock_text)) {
        lstrcpyA(clock_text, t);
        return TRUE;
    }
    return FALSE;
}

void taskbar_refresh(void)
{
    BOOL a = refresh_tasks();
    BOOL b = update_clock();
    if (a || b)
        taskbar_repaint();
}

/* ------------------------------------------------------------------ tooltips */
static HWND tip_wnd;
static char tip_text[300];

static LRESULT CALLBACK tip_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        static CANVAS c;
        if (cv_ensure(&c, r.right, r.bottom)) {
            fill(c.dc, &r, sysc(COLOR_INFOBK));
            HBRUSH b = CreateSolidBrush(RGB(0, 0, 0));
            FrameRect(c.dc, &r, b);
            DeleteObject(b);
            RECT t = { 4, 1, r.right - 3, r.bottom - 1 };
            tx_rect(&c, &t, tip_text, sysc(COLOR_INFOTEXT), DT_LEFT);
            BitBlt(dc, 0, 0, r.right, r.bottom, c.dc, 0, 0, SRCCOPY);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void tip_show(HWND owner, int x, int y, const char *text)
{
    scopy(tip_text, text, sizeof tip_text);
    HDC dc = CreateCompatibleDC(NULL);
    SelectObject(dc, g_font);
    int w = tx_width(dc, text, -1) + 9, h = tx_height(dc) + 4;
    DeleteDC(dc);
    x -= w / 2;
    if (x + w > g_sw - 2)
        x = g_sw - 2 - w;
    if (x < 2)
        x = 2;
    y -= h;
    if (!tip_wnd)
        tip_wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, TIP_CLASS, "", WS_POPUP, x, y, w,
                                  h, NULL, NULL, g_inst, NULL);
    SetWindowPos(tip_wnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(tip_wnd, NULL, FALSE);
    tip_shown = TRUE;
}

void tip_hide(void)
{
    if (tip_wnd && IsWindowVisible(tip_wnd))
        ShowWindow(tip_wnd, SW_HIDE);
    tip_shown = FALSE;
}

/* ------------------------------------------------------------------ the helper character */
u32 *char_small;
int char_small_w, char_small_h;
static u32 *char_big;
static int char_big_w, char_big_h;
static HWND char_wnd;
static char char_text[400];
static int char_offset, char_target, char_x, char_y, char_w, char_h;
static DWORD char_hide_at;
static int tip_index;
static CANVAS ccv;

static BOOL have_character(void) { return char_small != NULL; }

void character_reload(void)
{
    xfree(char_small);
    xfree(char_big);
    char_small = char_big = NULL;
    if (char_wnd) {
        DestroyWindow(char_wnd);
        char_wnd = NULL;
    }
    if (!g_skin.character[0])
        return;
    int w = 0, h = 0;
    u32 *img = img_load(g_skin.character, &w, &h);
    if (!img) {
        slog("character image %s could not be loaded", g_skin.character);
        return;
    }
    int bh = h > 96 ? 96 : h, bw = w * bh / h;
    if (bw > 120) {
        bw = 120;
        bh = h * bw / w;
    }
    char_big = (bw == w && bh == h) ? img : img_scale(img, w, h, bw, bh);
    char_big_w = bw;
    char_big_h = bh;
    int sh = 24, sw2 = w * sh / h;
    if (sw2 > CHAR_SLOT - 2) {
        sw2 = CHAR_SLOT - 2;
        sh = h * sw2 / w;
    }
    char_small = img_scale(img, w, h, sw2, sh);
    char_small_w = sw2;
    char_small_h = sh;
    if (char_big != img)
        xfree(img);
    slog("character %s loaded (%dx%d)", g_skin.character, w, h);
}

static void char_region(void)
{
    /* the shape: the character's opaque pixels plus the speech bubble */
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    int cy0 = char_h - char_big_h;
    for (int y = 0; y < char_big_h; y++) {
        int x = 0;
        while (x < char_big_w) {
            while (x < char_big_w && (char_big[y * char_big_w + x] >> 24) < 100)
                x++;
            int s = x;
            while (x < char_big_w && (char_big[y * char_big_w + x] >> 24) >= 100)
                x++;
            if (x > s) {
                HRGN r = CreateRectRgn(s, cy0 + y, x, cy0 + y + 1);
                CombineRgn(rgn, rgn, r, RGN_OR);
                DeleteObject(r);
            }
        }
    }
    if (char_text[0]) {
        HRGN b = CreateRoundRectRgn(char_big_w + 10, 0, char_w, char_h - 30, 14, 14);
        CombineRgn(rgn, rgn, b, RGN_OR);
        DeleteObject(b);
        POINT tri[3] = { { char_big_w - 2, char_h - 44 }, { char_big_w + 16, char_h - 56 }, { char_big_w + 16, char_h - 40 } };
        HRGN t = CreatePolygonRgn(tri, 3, WINDING);
        CombineRgn(rgn, rgn, t, RGN_OR);
        DeleteObject(t);
    }
    SetWindowRgn(char_wnd, rgn, TRUE);
}

static void char_paint(HDC dc)
{
    if (!cv_ensure(&ccv, char_w, char_h))
        return;
    RECT r = { 0, 0, char_w, char_h };
    fill(ccv.dc, &r, sysc(COLOR_BACKGROUND));
    blend_argb(&ccv, 0, char_h - char_big_h, char_big, char_big_w, char_big_h);
    if (char_text[0]) {
        RECT b = { char_big_w + 10, 0, char_w, char_h - 30 };
        HBRUSH fb = CreateSolidBrush(sysc(COLOR_INFOBK));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
        HGDIOBJ ob = SelectObject(ccv.dc, fb), op = SelectObject(ccv.dc, pen);
        RoundRect(ccv.dc, b.left, b.top, b.right, b.bottom, 14, 14);
        POINT tri[3] = { { char_big_w - 2, char_h - 44 }, { char_big_w + 16, char_h - 56 }, { char_big_w + 16, char_h - 40 } };
        Polygon(ccv.dc, tri, 3);
        SelectObject(ccv.dc, ob);
        SelectObject(ccv.dc, op);
        DeleteObject(fb);
        DeleteObject(pen);
        hline(ccv.dc, char_big_w + 11, char_big_w + 17, char_h - 55, sysc(COLOR_INFOBK));
        fillr(ccv.dc, char_big_w + 11, char_h - 54, 6, 13, sysc(COLOR_INFOBK));
        RECT t = { b.left + 8, b.top + 6, b.right - 8, b.bottom - 4 };
        SelectObject(ccv.dc, g_font_bold);
        char head[80];
        wsprintfA(head, "%s says:", g_skin.char_name[0] ? g_skin.char_name : "Helper");
        tx_out(&ccv, t.left, t.top, head, -1, sysc(COLOR_INFOTEXT));
        SelectObject(ccv.dc, g_font);
        t.top += tx_height(ccv.dc) + 2;
        tx_paragraph(&ccv, &t, char_text, sysc(COLOR_INFOTEXT));
    }
    BitBlt(dc, 0, 0, char_w, char_h, ccv.dc, 0, 0, SRCCOPY);
}

static LRESULT CALLBACK char_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        char_paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONUP:
        char_target = char_h;       /* slide back down */
        SetTimer(h, 1, 20, NULL);
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            if (char_offset != char_target) {
                int step = char_target > char_offset ? 10 : -10;
                char_offset += step;
                if ((step > 0 && char_offset > char_target) || (step < 0 && char_offset < char_target))
                    char_offset = char_target;
                SetWindowPos(h, g_taskbar, char_x, char_y + char_offset, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            } else {
                KillTimer(h, 1);
                if (char_offset >= char_h)
                    ShowWindow(h, SW_HIDE);
            }
        } else if (wp == 2 && char_hide_at && GetTickCount() > char_hide_at) {
            char_hide_at = 0;
            char_target = char_h;
            SetTimer(h, 1, 20, NULL);
        }
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void character_say(const char *text)
{
    if (!have_character() || !char_big)
        return;
    scopy(char_text, text, sizeof char_text);
    HDC dc = CreateCompatibleDC(NULL);
    SelectObject(dc, g_font);
    int st[20], ln[20];
    int lines = tx_wrap(dc, text, 190, st, ln, 20);
    int th = tx_height(dc);
    DeleteDC(dc);
    int bubble_h = (lines + 1) * th + 18;
    char_w = char_big_w + 10 + 210;
    char_h = bubble_h + 30 > char_big_h ? bubble_h + 30 : char_big_h;
    RECT cr = char_r;
    int mid = (cr.left + cr.right) / 2;
    char_x = mid - char_big_w / 2;
    if (char_x + char_w > g_sw)
        char_x = g_sw - char_w;
    char_y = g_sh - TASKBAR_H - char_h + 4;
    if (!char_wnd)
        char_wnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CHAR_CLASS, "", WS_POPUP, char_x,
                                   char_y + char_h, char_w, char_h, NULL, NULL, g_inst, NULL);
    if (!char_wnd)
        return;
    BOOL was_visible = IsWindowVisible(char_wnd);
    if (!was_visible)
        char_offset = char_h;
    SetWindowPos(char_wnd, g_taskbar, char_x, char_y + char_offset, char_w, char_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    char_region();
    InvalidateRect(char_wnd, NULL, FALSE);
    char_target = 0;
    SetTimer(char_wnd, 1, 20, NULL);
    SetTimer(char_wnd, 2, 500, NULL);
    char_hide_at = GetTickCount() + 8000;
    slog("character: %s", text);
}

static const char *default_tips[] = {
    "Press Ctrl+Esc or the logo key to open the Start menu, then just start typing to search.",
    "Win+R opens Run. Type a program, a folder or a document and press Enter.",
    "Put Windows 95 programs and games in the winapps folder on the desktop. They show up in Start, Programs, Games.",
    "Right-click a taskbar button to restore, minimise, maximise or close that window.",
    "Pick a whole new look in Start, Settings, Skins. You can drop your own picture of me into a skin folder.",
    "A program stopped answering? Press Ctrl+Alt+Del and choose End Task.",
    "Drag desktop icons to arrange them. Drop a file on Deleted Items to throw it away.",
};

static void next_tip(void)
{
    char tips[1024];
    scopy(tips, g_skin.tips, sizeof tips);
    const char *list[24];
    int n = 0;
    if (tips[0]) {
        char *p = tips;
        while (*p && n < 24) {
            list[n++] = p;
            while (*p && *p != '|')
                p++;
            if (*p)
                *p++ = 0;
        }
    }
    for (unsigned i = 0; i < sizeof default_tips / sizeof default_tips[0] && n < 24; i++)
        list[n++] = default_tips[i];
    character_say(list[tip_index++ % n]);
}

void character_event(const char *text)
{
    if (have_character())
        character_say(text);
}

/* ------------------------------------------------------------------ Print Screen */
static void print_screen(void)
{
    HDC sdc = GetDC(NULL);
    HDC mem = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, g_sw, g_sh);
    HGDIOBJ o = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, g_sw, g_sh, sdc, 0, 0, SRCCOPY);
    SelectObject(mem, o);
    DeleteDC(mem);
    ReleaseDC(NULL, sdc);
    if (OpenClipboard(g_taskbar)) {
        EmptyClipboard();
        SetClipboardData(CF_BITMAP, bmp);
        CloseClipboard();
        slog("print screen: %dx%d copied to the clipboard", g_sw, g_sh);
    } else
        DeleteObject(bmp);
}

/* ------------------------------------------------------------------ the logo key */
static BOOL logo_used;
static DWORD logo_start;

static BOOL logo_down(void) { return (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000); }

static const struct { int vk, cmd; } logo_keys[] = { { 'R', SHCMD_RUN }, { 'E', SHCMD_MYCOMPUTER }, { 'F', SHCMD_FIND },
                                                     { 'D', -1 }, { 'M', -1 } };

/* was one of the combination keys pressed (now, or since the last look)? */
static BOOL logo_combo(void)
{
    for (unsigned i = 0; i < sizeof logo_keys / sizeof logo_keys[0]; i++)
        if (GetAsyncKeyState(logo_keys[i].vk) & 0x8001) {
            logo_used = TRUE;
            slog("logo key + %c", logo_keys[i].vk);
            if (menu_is_open())
                menu_close_all();
            if (logo_keys[i].cmd > 0)
                shell_post(logo_keys[i].cmd, NULL);
            else
                for (int k = 0; k < ntasks; k++)
                    ShowWindowAsync(tasks[k].h, SW_MINIMIZE);
            return TRUE;
        }
    return FALSE;
}

static void logo_poll(void)
{
    if (!logo_used)
        logo_combo();
    if (!logo_down() || GetTickCount() - logo_start > 10000) {
        KillTimer(g_taskbar, 5);
        if (!logo_used)
            start_toggle();
    }
}

static void logo_begin(void)
{
    logo_used = FALSE;
    logo_start = GetTickCount();
    /* forget presses from before the logo key went down, keep keys held now */
    for (unsigned i = 0; i < sizeof logo_keys / sizeof logo_keys[0]; i++)
        if ((GetAsyncKeyState(logo_keys[i].vk) & 0x8000) && !logo_used)
            logo_combo();
    SetTimer(g_taskbar, 5, 15, NULL);
}

/* ------------------------------------------------------------------ shell hooks */
void taskbar_shellhook(WPARAM code, HWND h)
{
    switch (code) {
    case HSHELL_TASKMAN:
        if (logo_down()) {
            /* the logo key: Start opens when it is released, unless it was
             * used as a modifier (Win+R, Win+E, Win+F, Win+D) meanwhile */
            logo_begin();
        } else
            start_toggle();
        break;
    case SHELLHOOK_PRINTSCREEN:
        print_screen();
        break;
    case HSHELL_FLASH:
        for (int i = 0; i < ntasks; i++)
            if (tasks[i].h == h) {
                tasks[i].flash = 9;
                SetTimer(g_taskbar, 2, 500, NULL);
            }
        taskbar_repaint();
        break;
    default:
        if (refresh_tasks())
            taskbar_repaint();
        break;
    }
}

/* ------------------------------------------------------------------ window menu of a task button */
enum { TM_RESTORE = 1, TM_MIN, TM_MAX, TM_CLOSE, TB_CASCADE, TB_TILEH, TB_TILEV, TB_MINALL, TB_TASKS, TB_PROPS };

static void task_cmd(MITEM *it, void *ctx)
{
    HWND h = (HWND)ctx;
    switch (it->cmd) {
    case TM_RESTORE:
        ShowWindowAsync(h, SW_RESTORE);
        SetForegroundWindow(h);
        break;
    case TM_MIN:
        ShowWindowAsync(h, SW_MINIMIZE);
        break;
    case TM_MAX:
        ShowWindowAsync(h, SW_MAXIMIZE);
        SetForegroundWindow(h);
        break;
    case TM_CLOSE:
        PostMessageA(h, WM_SYSCOMMAND, SC_CLOSE, 0);
        break;
    case TB_CASCADE:
        CascadeWindows(NULL, 0, NULL, 0, NULL);
        break;
    case TB_TILEH:
        TileWindows(NULL, MDITILE_HORIZONTAL, NULL, 0, NULL);
        break;
    case TB_TILEV:
        TileWindows(NULL, MDITILE_VERTICAL, NULL, 0, NULL);
        break;
    case TB_MINALL:
        for (int i = 0; i < ntasks; i++)
            ShowWindowAsync(tasks[i].h, SW_MINIMIZE);
        break;
    case TB_TASKS:
        shell_post(SHCMD_CLOSEPROG, NULL);
        break;
    case TB_PROPS:
        shell_post(SHCMD_SKINS, NULL);
        break;
    }
    PostMessageA(g_taskbar, WM_SH_TASKREFRESH, 0, 0);
}

static void task_menu(int i, int sx, int sy)
{
    HWND h = tasks[i].h;
    BOOL ic = IsIconic(h), z = IsZoomed(h);
    MENU *m = menu_new(MK_POPUP);
    MITEM *a = menu_add(m, "Restore", -1, TM_RESTORE);
    MITEM *b = menu_add(m, "Minimize", -1, TM_MIN);
    MITEM *c = menu_add(m, "Maximize", -1, TM_MAX);
    if (!ic && !z)
        a->flags |= MI_DISABLED;
    if (ic)
        b->flags |= MI_DISABLED;
    if (z)
        c->flags |= MI_DISABLED;
    menu_add_sep(m);
    menu_add(m, "Close", -1, TM_CLOSE)->flags |= MI_BOLD;
    menu_popup(m, sx, sy, TRUE, task_cmd, h);
}

static void bar_menu(int sx, int sy)
{
    MENU *m = menu_new(MK_POPUP);
    menu_add(m, "Cascade Windows", -1, TB_CASCADE);
    menu_add(m, "Tile Horizontally", -1, TB_TILEH);
    menu_add(m, "Tile Vertically", -1, TB_TILEV);
    menu_add_sep(m);
    menu_add(m, "Minimize All Windows", -1, TB_MINALL);
    menu_add_sep(m);
    menu_add(m, "Close Program...", -1, TB_TASKS);
    menu_add(m, "Properties", -1, TB_PROPS);
    menu_popup(m, sx, sy, TRUE, task_cmd, NULL);
}

static void activate_task(int i)
{
    HWND h = tasks[i].h;
    if (!IsWindow(h)) {
        taskbar_refresh();
        return;
    }
    BOOL fg = GetForegroundWindow() == h;
    if (menu_is_open()) {
        HWND prev = menu_prev_foreground();
        fg = prev == h;
        menu_close_all();
    }
    if (IsIconic(h)) {
        slog("taskbar: restore %s", tasks[i].title);
        ShowWindowAsync(h, SW_RESTORE);
        SetForegroundWindow(h);
    } else if (fg) {
        slog("taskbar: minimize %s", tasks[i].title);
        ShowWindowAsync(h, SW_MINIMIZE);
    } else {
        slog("taskbar: activate %s", tasks[i].title);
        SetForegroundWindow(h);
    }
    PostMessageA(g_taskbar, WM_SH_TASKREFRESH, 0, 0);
}

static int hit_task(POINT p)
{
    for (int i = 0; i < ntasks; i++)
        if (PtInRect(&btn_r[i], p))
            return i;
    return -1;
}

static void hover_tip(void)
{
    POINT p;
    GetCursorPos(&p);
    RECT tb;
    GetWindowRect(g_taskbar, &tb);
    if (!PtInRect(&tb, p)) {
        hover_what = -1;
        if (tip_shown)
            tip_hide();
        return;
    }
    p.x -= tb.left;
    p.y -= tb.top;
    int what = -1;
    if (PtInRect(&start_r, p))
        what = 0;
    else if (PtInRect(&clock_r, p))
        what = 1;
    else if (PtInRect(&vol_r, p))
        what = 2;
    else if (PtInRect(&net_r, p))
        what = 3;
    else if (PtInRect(&char_r, p))
        what = 4;
    else if (tray_hit(p) >= 0)
        what = 1000 + tray_hit(p);
    else {
        int i = hit_task(p);
        if (i >= 0)
            what = 10 + i;
    }
    if (what != hover_what) {
        hover_what = what;
        hover_since = GetTickCount();
        if (tip_shown)
            tip_hide();
        return;
    }
    if (what < 0 || tip_shown || GetTickCount() - hover_since < 600 || menu_is_open())
        return;
    char t[300];
    int cx = tb.left + p.x;
    switch (what) {
    case 0:
        scopy(t, "Click here to begin.", sizeof t);
        break;
    case 1: {
        SYSTEMTIME st;
        GetLocalTime(&st);
        if (!GetDateFormatA(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, t, sizeof t)) {
            static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
            static const char *mon[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                         "September", "October", "November", "December" };
            wsprintfA(t, "%s, %s %d, %d", days[st.wDayOfWeek % 7], mon[(st.wMonth + 11) % 12], st.wDay, st.wYear);
        }
        break;
    }
    case 2:
        scopy(t, "Volume", sizeof t);
        break;
    case 3:
        scopy(t, "Network: connected", sizeof t);
        break;
    case 4:
        if (have_character() && !(char_wnd && IsWindowVisible(char_wnd)))
            next_tip();
        return;
    default: {
        if (what >= 1000) {
            int k = what - 1000;
            if (k >= ntray || !tray[k].tip[0])
                return;
            scopy(t, tray[k].tip, sizeof t);
            break;
        }
        int i = what - 10;
        if (i >= ntasks)
            return;
        scopy(t, tasks[i].title, sizeof t);
        break;
    }
    }
    tip_show(g_taskbar, cx, tb.top - 2, t);
}

static LRESULT CALLBACK tb_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *cd = (const COPYDATASTRUCT *)lp;
        if (!cd)
            return FALSE;
        if (cd->dwData == INFSHELL_COPYDATA_TRAY && cd->cbData >= sizeof(INFTRAYDATA)) {
            BOOL ok = tray_message((const INFTRAYDATA *)cd->lpData);
            if (ok)
                taskbar_repaint();
            return ok;
        }
        if (cd->dwData == INFSHELL_COPYDATA_APPBAR)
            return TRUE;    /* app bars are accepted; SHELL32 keeps them clear of the taskbar */
        return FALSE;
    }
    case WM_INF_SHELLHOOK:
        taskbar_shellhook(wp, (HWND)lp);
        return 0;
    case WM_SH_TASKREFRESH:
        taskbar_refresh();
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        tip_hide();
        if (tray_hit(p) >= 0) {
            tray_notify(tray_hit(p), WM_LBUTTONDOWN);
            return 0;
        }
        if (PtInRect(&start_r, p)) {
            start_toggle();
            return 0;
        }
        if (paging && PtInRect(&page_up_r, p)) {
            first_visible -= visible_count;
            if (first_visible < 0)
                first_visible = 0;
            taskbar_repaint();
            return 0;
        }
        if (paging && PtInRect(&page_dn_r, p)) {
            if (first_visible + visible_count < ntasks)
                first_visible += visible_count;
            taskbar_repaint();
            return 0;
        }
        if (PtInRect(&char_r, p)) {
            next_tip();
            return 0;
        }
        int i = hit_task(p);
        if (i >= 0) {
            pressed_btn = i;
            SetCapture(h);
            taskbar_repaint();
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (pressed_btn < 0) {
            POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
            tray_notify(tray_hit(p), WM_LBUTTONUP);
        }
        if (pressed_btn >= 0) {
            POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
            int i = pressed_btn;
            pressed_btn = -1;
            ReleaseCapture();
            if (hit_task(p) == i)
                activate_task(i);
            taskbar_repaint();
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (tray_hit(p) >= 0) {
            tray_notify(tray_hit(p), WM_LBUTTONDBLCLK);
            return 0;
        }
        if (PtInRect(&clock_r, p)) {
            SYSTEMTIME st;
            char t[200], d[100];
            GetLocalTime(&st);
            if (!GetDateFormatA(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, d, sizeof d))
                wsprintfA(d, "%d/%d/%d", st.wMonth, st.wDay, st.wYear);
            wsprintfA(t, "%s, %s", d, clock_text);
            msgbox(NULL, t, "Date/Time", MB_OK | MB_ICONINFORMATION);
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        tray_notify(tray_hit(p), WM_RBUTTONDOWN);
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        POINT s = p;
        ClientToScreen(h, &s);
        tip_hide();
        if (tray_hit(p) >= 0) {
            /* the icon's owner shows its own menu */
            tray_notify(tray_hit(p), WM_RBUTTONUP);
            return 0;
        }
        int i = hit_task(p);
        if (i >= 0)
            task_menu(i, s.x, g_sh - TASKBAR_H);
        else if (!PtInRect(&start_r, p))
            bar_menu(s.x, g_sh - TASKBAR_H);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        tray_notify(tray_hit(p), WM_MOUSEMOVE);
    }
        if (!tip_shown)
            hover_since = hover_since ? hover_since : GetTickCount();
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            if (GetShellWindow() != g_taskbar) {
                /* a program registered itself as the shell (UITEST does): take the hooks back */
                slog("the shell notifications went to window %p; reclaiming them", GetShellWindow());
                InfUserStartSystem(g_taskbar);
            }
            if (tray_prune())
                taskbar_repaint();
            taskbar_refresh();
            launch_poll();
        } else if (wp == 2) {
            BOOL any = FALSE;
            for (int i = 0; i < ntasks; i++)
                if (tasks[i].flash > 0) {
                    tasks[i].flash--;
                    any = TRUE;
                }
            if (!any)
                KillTimer(h, 2);
            taskbar_repaint();
        } else if (wp == 3)
            hover_tip();
        else if (wp == 5)
            logo_poll();
        else if (wp == 4) {
            KillTimer(h, 4);
            if (have_character()) {
                char t[200];
                wsprintfA(t, "Hi! I'm %s. Click me any time for a tip. Press Ctrl+Esc to open the Start menu.",
                          g_skin.char_name[0] ? g_skin.char_name : "your helper");
                character_say(t);
            }
        }
        return 0;
    case WM_HOTKEY:
        if (wp == 1)
            shell_post(SHCMD_RUN, NULL);
        else if (wp == 2)
            shell_post(SHCMD_MYCOMPUTER, NULL);
        else if (wp == 3)
            shell_post(SHCMD_FIND, NULL);
        return 0;
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
        taskbar_repaint();
        return 0;
    case WM_CLOSE:
        /* USER asks the shell to close when someone logs off: start over */
        slog("taskbar: WM_CLOSE (log off): the shell exits and is restarted");
        PostQuitMessage(0);
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void taskbar_create(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = tb_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = TB_CLASS;
    RegisterClassA(&wc);
    wc.style = 0;
    wc.lpfnWndProc = tip_proc;
    wc.lpszClassName = TIP_CLASS;
    RegisterClassA(&wc);
    wc.lpfnWndProc = char_proc;
    wc.lpszClassName = CHAR_CLASS;
    RegisterClassA(&wc);
    update_clock();
    g_taskbar = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, TB_CLASS, "Infinity Shell Taskbar",
                                WS_POPUP, 0, g_sh - TASKBAR_H, g_sw, TASKBAR_H, NULL, NULL, g_inst, NULL);
    cv_ensure(&tcv, g_sw, TASKBAR_H);
    RECT wa = { 0, 0, g_sw, g_sh - TASKBAR_H };
    SystemParametersInfoA(SPI_SETWORKAREA, 0, &wa, 0);
    ShowWindow(g_taskbar, SW_SHOWNA);
    SetTimer(g_taskbar, 1, 1000, NULL);
    SetTimer(g_taskbar, 3, 250, NULL);
    SetTimer(g_taskbar, 4, 2500, NULL);
    refresh_tasks();
}
