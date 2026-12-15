/* DefWindowProc and the non-client area: frame widths, caption and its
 * buttons, hit testing, WM_NCPAINT, WM_SYSCOMMAND (move, size, minimise,
 * maximise, close, menus) and the default handling of every standard
 * message. */
#include "user.h"

void wnd_set_text(HWND h, const char *s);
LRESULT user_call_ansi(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp);
void shell_notify(UINT code, HWND h);

/* ------------------------------------------------------------------ geometry */
void nc_border_size(WND *w, int *bx, int *by)
{
    int b = 0;
    DWORD s = w->style, ex = w->exstyle;
    if (s & WS_THICKFRAME)
        b = sys_metrics[SM_CXFRAME];
    else if ((ex & WS_EX_DLGMODALFRAME) || (s & WS_DLGFRAME))
        b = sys_metrics[SM_CXDLGFRAME];
    else if (s & WS_BORDER)
        b = sys_metrics[SM_CXBORDER];
    if (ex & WS_EX_CLIENTEDGE)
        b += sys_metrics[SM_CXEDGE];
    if (ex & WS_EX_STATICEDGE)
        b += 1;
    *bx = *by = b;
}

/* the outer frame only (without client/static edges) */
static int frame_width(WND *w)
{
    DWORD s = w->style, ex = w->exstyle;
    if (s & WS_THICKFRAME)
        return sys_metrics[SM_CXFRAME];
    if ((ex & WS_EX_DLGMODALFRAME) || (s & WS_DLGFRAME))
        return sys_metrics[SM_CXDLGFRAME];
    if (s & WS_BORDER)
        return 1;
    return 0;
}

static BOOL has_caption(WND *w) { return (w->style & WS_CAPTION) == WS_CAPTION; }
static BOOL has_menu(WND *w) { return !(w->style & WS_CHILD) && w->id && menu_is_valid((HMENU)w->id); }

int nc_caption_height(WND *w)
{
    if (!has_caption(w))
        return 0;
    return (w->exstyle & WS_EX_TOOLWINDOW) ? sys_metrics[SM_CYSMCAPTION] : sys_metrics[SM_CYCAPTION];
}

typedef struct {
    RECT frame;         /* inside the outer frame */
    RECT caption;
    RECT menu;
    RECT edge;          /* inside the client edge */
    RECT hscroll, vscroll, grip;
    RECT client;
    RECT sysicon, close, max, min, help;
} NCLAYOUT;

/* everything in window coordinates (0,0 = window top-left) */
static void nc_layout(WND *w, int W, int H, NCLAYOUT *L)
{
    memset(L, 0, sizeof *L);
    int f = frame_width(w);
    RECT r = { f, f, W - f, H - f };
    L->frame = r;
    int ch = nc_caption_height(w);
    if (ch) {
        SetRect(&L->caption, r.left, r.top, r.right, r.top + ch - 1);
        r.top += ch;
        /* buttons */
        BOOL tool = (w->exstyle & WS_EX_TOOLWINDOW) != 0;
        int bh = ch - 5, bw = tool ? bh : bh + 2;
        int y = L->caption.top + 2, x = L->caption.right - 2;
        if (w->style & WS_SYSMENU) {
            SetRect(&L->close, x - bw, y, x, y + bh);
            x -= bw + 2;
            if (!tool && (w->style & (WS_MAXIMIZEBOX | WS_MINIMIZEBOX))) {
                SetRect(&L->max, x - bw, y, x, y + bh);
                x -= bw;
                SetRect(&L->min, x - bw, y, x, y + bh);
                x -= bw + 2;
            } else if (!tool && (w->exstyle & WS_EX_CONTEXTHELP)) {
                SetRect(&L->help, x - bw, y, x, y + bh);
                x -= bw + 2;
            }
            if (!tool && !(w->exstyle & WS_EX_DLGMODALFRAME))
                SetRect(&L->sysicon, L->caption.left + 2, L->caption.top + 1, L->caption.left + 2 + 16,
                        L->caption.top + 1 + 16);
        }
    }
    if (has_menu(w) && !(w->style & WS_MINIMIZE)) {
        int mh = menu_bar_height(w, rect_w(&r));
        if (mh > 0) {
            SetRect(&L->menu, r.left, r.top, r.right, r.top + mh);
            r.top += mh;
        }
    }
    if (w->exstyle & WS_EX_CLIENTEDGE)
        InflateRect(&r, -sys_metrics[SM_CXEDGE], -sys_metrics[SM_CYEDGE]);
    else if (w->exstyle & WS_EX_STATICEDGE)
        InflateRect(&r, -1, -1);
    L->edge = r;
    BOOL vs = (w->style & WS_VSCROLL) && rect_w(&r) >= sys_metrics[SM_CXVSCROLL];
    BOOL hs = (w->style & WS_HSCROLL) && rect_h(&r) >= sys_metrics[SM_CYHSCROLL];
    if (vs) {
        SetRect(&L->vscroll, r.right - sys_metrics[SM_CXVSCROLL], r.top, r.right,
                r.bottom - (hs ? sys_metrics[SM_CYHSCROLL] : 0));
        r.right -= sys_metrics[SM_CXVSCROLL];
    }
    if (hs) {
        SetRect(&L->hscroll, r.left, r.bottom - sys_metrics[SM_CYHSCROLL], r.right, r.bottom);
        r.bottom -= sys_metrics[SM_CYHSCROLL];
    }
    if (vs && hs)
        SetRect(&L->grip, L->vscroll.left, L->hscroll.top, L->vscroll.right, L->hscroll.bottom);
    if (r.right < r.left)
        r.right = r.left;
    if (r.bottom < r.top)
        r.bottom = r.top;
    L->client = r;
}

void nc_calcsize(WND *w, RECT *r)
{
    NCLAYOUT L;
    if (w->style & WS_MINIMIZE) {
        /* a minimised window is all caption */
        r->right = r->left;
        r->bottom = r->top;
        return;
    }
    nc_layout(w, rect_w(r), rect_h(r), &L);
    int x = r->left, y = r->top;
    *r = L.client;
    OffsetRect(r, x, y);
}

void scroll_nc_rects(WND *w, RECT *h, RECT *v);

/* ------------------------------------------------------------------ hit testing */
LRESULT nc_hittest(WND *w, POINT pt)
{
    RECT wr;
    wnd_screen_rect(w, &wr);
    if (!PtInRect(&wr, pt))
        return HTNOWHERE;
    RECT cr;
    wnd_client_screen(w, &cr);
    if (PtInRect(&cr, pt))
        return HTCLIENT;
    int x = pt.x - wr.left, y = pt.y - wr.top;
    int W = rect_w(&wr), H = rect_h(&wr);
    POINT p = { x, y };
    if (w->style & WS_MINIMIZE) {
        NCLAYOUT L;
        nc_layout(w, W, H, &L);
        if (PtInRect(&L.close, p))
            return HTCLOSE;
        if (PtInRect(&L.max, p))
            return HTMAXBUTTON;
        if (PtInRect(&L.min, p))
            return HTMINBUTTON;
        return HTCAPTION;
    }
    NCLAYOUT L;
    nc_layout(w, W, H, &L);
    if (!PtInRect(&L.frame, p)) {
        if (!(w->style & WS_THICKFRAME) || (w->style & WS_MAXIMIZE))
            return HTBORDER;
        int c = sys_metrics[SM_CYCAPTION] + sys_metrics[SM_CYFRAME];
        if (y < L.frame.top) {
            if (x < c)
                return HTTOPLEFT;
            if (x >= W - c)
                return HTTOPRIGHT;
            return HTTOP;
        }
        if (y >= L.frame.bottom) {
            if (x < c)
                return HTBOTTOMLEFT;
            if (x >= W - c)
                return HTBOTTOMRIGHT;
            return HTBOTTOM;
        }
        if (x < L.frame.left) {
            if (y < c)
                return HTTOPLEFT;
            if (y >= H - c)
                return HTBOTTOMLEFT;
            return HTLEFT;
        }
        if (y < c)
            return HTTOPRIGHT;
        if (y >= H - c)
            return HTBOTTOMRIGHT;
        return HTRIGHT;
    }
    if (PtInRect(&L.caption, p) || (L.caption.bottom && y < L.caption.bottom + 1 && y >= L.caption.top)) {
        if (PtInRect(&L.sysicon, p) || (L.sysicon.right && x < L.sysicon.right + 1))
            return HTSYSMENU;
        if (PtInRect(&L.close, p))
            return HTCLOSE;
        if (PtInRect(&L.max, p))
            return (w->style & WS_MAXIMIZEBOX) ? HTMAXBUTTON : HTCAPTION;
        if (PtInRect(&L.min, p))
            return (w->style & WS_MINIMIZEBOX) ? HTMINBUTTON : HTCAPTION;
        if (PtInRect(&L.help, p))
            return HTHELP;
        return HTCAPTION;
    }
    if (PtInRect(&L.menu, p))
        return HTMENU;
    if (PtInRect(&L.grip, p))
        return (w->style & WS_THICKFRAME) && !(w->style & WS_MAXIMIZE) ? HTBOTTOMRIGHT : HTGROWBOX;
    if (PtInRect(&L.vscroll, p))
        return HTVSCROLL;
    if (PtInRect(&L.hscroll, p))
        return HTHSCROLL;
    return HTBORDER;
}

/* ------------------------------------------------------------------ painting */
static void draw_caption_buttons(HDC dc, WND *w, const NCLAYOUT *L, int pressed)
{
    if (L->close.right)
        DrawFrameControl(dc, (RECT *)&L->close, DFC_CAPTION, DFCS_CAPTIONCLOSE | (pressed == HTCLOSE ? DFCS_PUSHED : 0));
    if (L->max.right) {
        UINT st = (w->style & WS_MAXIMIZE) || (w->style & WS_MINIMIZE) ? DFCS_CAPTIONRESTORE : DFCS_CAPTIONMAX;
        if (!(w->style & WS_MAXIMIZEBOX))
            st |= DFCS_INACTIVE;
        DrawFrameControl(dc, (RECT *)&L->max, DFC_CAPTION, st | (pressed == HTMAXBUTTON ? DFCS_PUSHED : 0));
    }
    if (L->min.right) {
        UINT st = (w->style & WS_MINIMIZE) ? DFCS_CAPTIONRESTORE : DFCS_CAPTIONMIN;
        if (!(w->style & WS_MINIMIZEBOX))
            st |= DFCS_INACTIVE;
        DrawFrameControl(dc, (RECT *)&L->min, DFC_CAPTION, st | (pressed == HTMINBUTTON ? DFCS_PUSHED : 0));
    }
    if (L->help.right)
        DrawFrameControl(dc, (RECT *)&L->help, DFC_CAPTION, DFCS_CAPTIONHELP | (pressed == HTHELP ? DFCS_PUSHED : 0));
}

static HICON window_small_icon(WND *w)
{
    HICON ic = w->icon_sm ? w->icon_sm : w->cls->iconsm;
    if (!ic)
        ic = w->icon ? w->icon : w->cls->icon;
    if (!ic)
        ic = icon_system((int)(ULONG_PTR)IDI_APPLICATION);
    return ic;
}

void nc_draw_caption(HDC dc, WND *w, const RECT *r, BOOL active)
{
    COLORREF bg = GetSysColor(active ? COLOR_ACTIVECAPTION : COLOR_INACTIVECAPTION);
    COLORREF fg = GetSysColor(active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT);
    HBRUSH b = CreateSolidBrush(bg);
    FillRect(dc, r, b);
    DeleteObject(b);
}

static void paint_caption(HDC dc, WND *w, const NCLAYOUT *L, BOOL active)
{
    if (!L->caption.right)
        return;
    nc_draw_caption(dc, w, &L->caption, active);
    int x = L->caption.left + 3;
    if (L->sysicon.right) {
        ICONOBJ *ic = icon_get(window_small_icon(w));
        if (ic)
            icon_draw(dc, L->sysicon.left, L->sysicon.top, ic, 16, 16, DI_NORMAL);
        x = L->sysicon.right + 3;
    }
    int right = L->caption.right - 2;
    if (L->min.right)
        right = L->min.left - 2;
    else if (L->help.right)
        right = L->help.left - 2;
    else if (L->close.right)
        right = L->close.left - 2;
    char title[256];
    lstrcpynA(title, w->text ? w->text : "", sizeof title);
    if (title[0] && right > x) {
        HFONT f = (w->exstyle & WS_EX_TOOLWINDOW) ? font_gui_h : font_caption_h;
        HGDIOBJ of = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT));
        RECT tr = { x, L->caption.top, right, L->caption.bottom };
        DrawTextA(dc, title, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, of);
    }
    draw_caption_buttons(dc, w, L, 0);
}

static void paint_frame(HDC dc, WND *w, int W, int H, BOOL active)
{
    RECT r = { 0, 0, W, H };
    DWORD s = w->style, ex = w->exstyle;
    if ((s & WS_THICKFRAME) || (ex & WS_EX_DLGMODALFRAME) || (s & WS_DLGFRAME)) {
        /* raised 3-D edge, then face-coloured fill up to the frame width */
        DrawEdge(dc, &r, EDGE_RAISED, BF_RECT | BF_ADJUST);
        int f = frame_width(w) - 2;
        if (f > 0) {
            HBRUSH b = GetSysColorBrush((s & WS_THICKFRAME) ? (active ? COLOR_ACTIVEBORDER : COLOR_INACTIVEBORDER)
                                                            : COLOR_BTNFACE);
            RECT t;
            SetRect(&t, r.left, r.top, r.right, r.top + f);
            FillRect(dc, &t, b);
            SetRect(&t, r.left, r.bottom - f, r.right, r.bottom);
            FillRect(dc, &t, b);
            SetRect(&t, r.left, r.top + f, r.left + f, r.bottom - f);
            FillRect(dc, &t, b);
            SetRect(&t, r.right - f, r.top + f, r.right, r.bottom - f);
            FillRect(dc, &t, b);
        }
    } else if (s & WS_BORDER) {
        HBRUSH b = GetSysColorBrush(COLOR_WINDOWFRAME);
        FrameRect(dc, &r, b);
    }
}

static void paint_edges(HDC dc, WND *w, const NCLAYOUT *L)
{
    RECT e = L->edge;
    if (w->exstyle & WS_EX_CLIENTEDGE) {
        InflateRect(&e, sys_metrics[SM_CXEDGE], sys_metrics[SM_CYEDGE]);
        DrawEdge(dc, &e, EDGE_SUNKEN, BF_RECT);
    } else if (w->exstyle & WS_EX_STATICEDGE) {
        InflateRect(&e, 1, 1);
        DrawEdge(dc, &e, BDR_SUNKENOUTER, BF_RECT);
    }
    if (L->caption.right && L->menu.bottom == 0 && !(w->style & WS_MINIMIZE)) {
        /* the gap line between caption and client in the frame colour */
        RECT g = { L->caption.left, L->caption.bottom, L->caption.right, L->caption.bottom + 1 };
        FillRect(dc, &g, GetSysColorBrush(COLOR_BTNFACE));
    } else if (L->caption.right && !(w->style & WS_MINIMIZE)) {
        RECT g = { L->caption.left, L->caption.bottom, L->caption.right, L->caption.bottom + 1 };
        FillRect(dc, &g, GetSysColorBrush(COLOR_BTNFACE));
    }
}

void nc_paint(WND *wl, HRGN rgn, BOOL force_active)
{
    HWND h = wl->self;
    LOCK();
    WND *w = wnd_get(h);
    if (!w || !wnd_is_visible(w)) {
        UNLOCK();
        return;
    }
    RECT wr;
    wnd_screen_rect(w, &wr);
    int W = rect_w(&wr), H = rect_h(&wr);
    NCLAYOUT L;
    nc_layout(w, W, H, &L);
    RECT cr = L.client;
    if (EqualRect(&cr, &(RECT){ 0, 0, W, H }) && !(w->style & WS_MINIMIZE)) {
        UNLOCK();
        return;
    }
    BOOL active = force_active || (w->flags & WF_ACTIVEFRAME) != 0;
    UNLOCK();
    HDC dc = GetDCEx(h, NULL, DCX_WINDOW | DCX_USESTYLE);
    if (!dc)
        return;
    /* never draw over the client area */
    if (!(w->style & WS_MINIMIZE))
        ExcludeClipRect(dc, cr.left, cr.top, cr.right, cr.bottom);
    LOCK();
    w = wnd_get(h);
    if (w) {
        paint_frame(dc, w, W, H, active);
        paint_caption(dc, w, &L, active);
        paint_edges(dc, w, &L);
        if (L.menu.bottom) {
            RECT mr = L.menu;
            menu_draw_bar(dc, w, &mr);
        }
        if (L.grip.right) {
            FillRect(dc, &L.grip, GetSysColorBrush(COLOR_BTNFACE));
            if ((w->style & WS_THICKFRAME) && !(w->style & WS_MAXIMIZE) && !(w->style & WS_CHILD))
                DrawFrameControl(dc, &L.grip, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
        }
    }
    UNLOCK();
    if (L.vscroll.right)
        scroll_draw_nc(dc, h, SB_VERT);
    if (L.hscroll.right)
        scroll_draw_nc(dc, h, SB_HORZ);
    ReleaseDC(h, dc);
}

/* press-and-hold on a caption button: returns TRUE when released over it */
static BOOL track_button(HWND h, int ht)
{
    LOCK();
    WND *w = wnd_get(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    RECT wr;
    wnd_screen_rect(w, &wr);
    NCLAYOUT L;
    nc_layout(w, rect_w(&wr), rect_h(&wr), &L);
    RECT br = ht == HTCLOSE ? L.close : ht == HTMAXBUTTON ? L.max : ht == HTMINBUTTON ? L.min : L.help;
    UNLOCK();
    if (!br.right)
        return FALSE;
    HDC dc = GetDCEx(h, NULL, DCX_WINDOW | DCX_USESTYLE);
    BOOL down = TRUE, done = FALSE;
    LOCK();
    if ((w = wnd_get(h)))
        draw_caption_buttons(dc, w, &L, ht);
    UNLOCK();
    SetCapture(h);
    while (!done && IsWindow(h)) {
        MSG m;
        if (!msg_peek(&m, NULL, 0, 0, PM_REMOVE, TRUE, FALSE))
            continue;
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message >= WM_MOUSEFIRST && m.message <= WM_MOUSELAST) {
            POINT p = m.pt;
            p.x -= wr.left;
            p.y -= wr.top;
            BOOL in = PtInRect(&br, p);
            if (m.message == WM_LBUTTONUP) {
                done = TRUE;
                down = in;
                break;
            }
            if (in != down) {
                down = in;
                LOCK();
                if ((w = wnd_get(h)))
                    draw_caption_buttons(dc, w, &L, in ? ht : 0);
                UNLOCK();
            }
            continue;
        }
        if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) {
            down = FALSE;
            break;
        }
        if (m.message == WM_CANCELMODE) {
            down = FALSE;
            break;
        }
        DispatchMessageA(&m);
    }
    ReleaseCapture();
    if (IsWindow(h)) {
        LOCK();
        if ((w = wnd_get(h)))
            draw_caption_buttons(dc, w, &L, 0);
        UNLOCK();
    }
    ReleaseDC(h, dc);
    return down;
}

void nc_track_button(WND *w, int ht) { (void)w; (void)ht; }

LRESULT nc_lbuttondown(WND *wl, WPARAM ht, POINT pt)
{
    HWND h = wl->self;
    switch (ht) {
    case HTCAPTION: {
        HWND top = GetAncestor(h, GA_ROOT);
        if (top && top != GetForegroundWindow())
            SetForegroundWindow(top);
        if (!IsZoomed(h) || (GetWindowLongA(h, GWL_STYLE) & WS_CHILD))
            SendMessageA(h, WM_SYSCOMMAND, SC_MOVE + HTCAPTION, MAKELPARAM(pt.x, pt.y));
        break;
    }
    case HTSYSMENU:
        if (GetWindowLongA(h, GWL_STYLE) & WS_SYSMENU)
            SendMessageA(h, WM_SYSCOMMAND, SC_MOUSEMENU + HTSYSMENU, MAKELPARAM(pt.x, pt.y));
        break;
    case HTMENU:
        SendMessageA(h, WM_SYSCOMMAND, SC_MOUSEMENU, MAKELPARAM(pt.x, pt.y));
        break;
    case HTHSCROLL:
        SendMessageA(h, WM_SYSCOMMAND, SC_HSCROLL + HTHSCROLL, MAKELPARAM(pt.x, pt.y));
        break;
    case HTVSCROLL:
        SendMessageA(h, WM_SYSCOMMAND, SC_VSCROLL + HTVSCROLL, MAKELPARAM(pt.x, pt.y));
        break;
    case HTMINBUTTON:
        if (track_button(h, HTMINBUTTON))
            SendMessageA(h, WM_SYSCOMMAND, IsIconic(h) ? SC_RESTORE : SC_MINIMIZE, MAKELPARAM(pt.x, pt.y));
        break;
    case HTMAXBUTTON:
        if (track_button(h, HTMAXBUTTON))
            SendMessageA(h, WM_SYSCOMMAND, (IsZoomed(h) || IsIconic(h)) ? SC_RESTORE : SC_MAXIMIZE,
                         MAKELPARAM(pt.x, pt.y));
        break;
    case HTCLOSE:
        if (track_button(h, HTCLOSE))
            SendMessageA(h, WM_SYSCOMMAND, SC_CLOSE, MAKELPARAM(pt.x, pt.y));
        break;
    case HTHELP:
        if (track_button(h, HTHELP))
            SendMessageA(h, WM_SYSCOMMAND, SC_CONTEXTHELP, MAKELPARAM(pt.x, pt.y));
        break;
    case HTLEFT:
    case HTRIGHT:
    case HTTOP:
    case HTTOPLEFT:
    case HTTOPRIGHT:
    case HTBOTTOM:
    case HTBOTTOMLEFT:
    case HTBOTTOMRIGHT: {
        HWND top = GetAncestor(h, GA_ROOT);
        if (top && top != GetForegroundWindow())
            SetForegroundWindow(top);
        SendMessageA(h, WM_SYSCOMMAND, SC_SIZE + ht - HTLEFT + WMSZ_LEFT, MAKELPARAM(pt.x, pt.y));
        break;
    }
    }
    return 0;
}

LRESULT nc_lbuttondblclk(WND *wl, WPARAM ht, POINT pt)
{
    HWND h = wl->self;
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    switch (ht) {
    case HTCAPTION:
        if (style & WS_MINIMIZE)
            SendMessageA(h, WM_SYSCOMMAND, SC_RESTORE, MAKELPARAM(pt.x, pt.y));
        else if (style & WS_MAXIMIZEBOX)
            SendMessageA(h, WM_SYSCOMMAND, (style & WS_MAXIMIZE) ? SC_RESTORE : SC_MAXIMIZE, MAKELPARAM(pt.x, pt.y));
        break;
    case HTSYSMENU:
        if (style & WS_SYSMENU)
            SendMessageA(h, WM_SYSCOMMAND, SC_CLOSE, MAKELPARAM(pt.x, pt.y));
        break;
    case HTHSCROLL:
    case HTVSCROLL:
        return nc_lbuttondown(wl, ht, pt);
    }
    return 0;
}

/* ------------------------------------------------------------------ cursors for WM_SETCURSOR */
static void set_cursor_for_ht(HWND h, int ht, UINT msg)
{
    LPCSTR id = IDC_ARROW;
    switch (ht) {
    case HTLEFT:
    case HTRIGHT:
        id = IDC_SIZEWE;
        break;
    case HTTOP:
    case HTBOTTOM:
        id = IDC_SIZENS;
        break;
    case HTTOPLEFT:
    case HTBOTTOMRIGHT:
        id = IDC_SIZENWSE;
        break;
    case HTTOPRIGHT:
    case HTBOTTOMLEFT:
        id = IDC_SIZENESW;
        break;
    }
    SetCursor(LoadCursorA(NULL, id));
}

/* ------------------------------------------------------------------ system commands */
static void sys_command(HWND h, WPARAM cmd, LPARAM lp)
{
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    if (hook_present(WH_CBT) && hook_call(WH_CBT, HCBT_SYSCOMMAND, cmd, lp))
        return;
    switch (cmd & 0xFFF0) {
    case SC_MOVE:
    case SC_SIZE: {
        LOCK();
        WND *w = wnd_get(h);
        if (w)
            win_move_size_loop(w, cmd, pt);
        UNLOCK();
        break;
    }
    case SC_MINIMIZE:
        if (style & WS_CHILD || GetWindowLongA(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
            ShowWindow(h, SW_MINIMIZE);
        else
            ShowWindow(h, SW_MINIMIZE);
        break;
    case SC_MAXIMIZE:
        ShowWindow(h, SW_MAXIMIZE);
        break;
    case SC_RESTORE:
        ShowWindow(h, SW_RESTORE);
        if (!(style & WS_CHILD))
            SetForegroundWindow(h);
        break;
    case SC_CLOSE:
        SendMessageA(h, WM_CLOSE, 0, 0);
        break;
    case SC_MOUSEMENU:
        menu_track_bar(h, (cmd & 0x000F) == HTSYSMENU ? HTSYSMENU : HTMENU, pt, 0);
        break;
    case SC_KEYMENU: {
        POINT none = { -1, -1 };
        UINT key = (UINT)lp;
        HWND target = h;
        /* a child without a system menu hands it to its parent */
        if ((style & WS_CHILD) && key != '-')
            target = GetAncestor(h, GA_ROOT);
        if (key == '-')
            key = ' ';
        menu_track_bar(target, key == ' ' ? HTSYSMENU : HTMENU, none, key);
        break;
    }
    case SC_HSCROLL:
    case SC_VSCROLL:
        scroll_nc_track(h, (cmd & 0xFFF0) == SC_HSCROLL ? SB_HORZ : SB_VERT, pt);
        break;
    case SC_NEXTWINDOW:
    case SC_PREVWINDOW: {
        HWND next = GetWindow(h, (cmd & 0xFFF0) == SC_NEXTWINDOW ? GW_HWNDLAST : GW_HWNDNEXT);
        if (next && next != h) {
            SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetForegroundWindow(next);
        }
        break;
    }
    case SC_TASKLIST:
        shell_notify(HSHELL_TASKMAN, h);
        break;
    case SC_SCREENSAVE:
    case SC_HOTKEY:
        if ((cmd & 0xFFF0) == SC_HOTKEY && lp)
            SetForegroundWindow((HWND)lp);
        break;
    case SC_ARRANGE:
    case SC_DEFAULT:
    case SC_MONITORPOWER:
        break;
    case SC_CONTEXTHELP:
        break;
    }
}

/* ------------------------------------------------------------------ DefWindowProc */
static HBRUSH class_background(HWND h)
{
    HBRUSH b = (HBRUSH)GetClassLongA(h, GCL_HBRBACKGROUND);
    if ((ULONG_PTR)b > 0 && (ULONG_PTR)b <= COLOR_GRADIENTINACTIVECAPTION + 1)
        b = GetSysColorBrush((int)(ULONG_PTR)b - 1);
    return b;
}

static LRESULT ctlcolor(HDC dc, UINT msg)
{
    switch (msg) {
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    case WM_CTLCOLORSCROLLBAR:
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_SCROLLBAR);
    default:
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
}

static BOOL alt_pressed_alone;
BOOL user_alt_released_alone(void);

LRESULT WINAPI DefWindowProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    LOCK();
    WND *w = wnd_get(h);
    if (!w) {
        UNLOCK();
        return 0;
    }
    DWORD style = w->style;
    UNLOCK();
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        if (cs && cs->lpszName && !is_intresource(cs->lpszName))
            wnd_set_text(h, cs->lpszName);
        if (style & (WS_HSCROLL | WS_VSCROLL)) {
            SCROLLINFO si = { sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS, 0, 100, 0, 0, 0 };
            if (style & WS_HSCROLL)
                SetScrollInfo(h, SB_HORZ, &si, FALSE);
            if (style & WS_VSCROLL)
                SetScrollInfo(h, SB_VERT, &si, FALSE);
        }
        return TRUE;
    }
    case WM_NCCALCSIZE: {
        RECT *r = (RECT *)lp;
        if (!r)
            return 0;
        LOCK();
        w = wnd_get(h);
        if (w) {
            RECT parent_off = *r;
            nc_calcsize(w, r);
            (void)parent_off;
        }
        UNLOCK();
        return 0;
    }
    case WM_NCHITTEST: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        LOCK();
        w = wnd_get(h);
        LRESULT r = w ? nc_hittest(w, pt) : HTNOWHERE;
        UNLOCK();
        return r;
    }
    case WM_NCPAINT: {
        WND tmp;
        tmp.self = h;
        nc_paint(&tmp, (HRGN)wp, FALSE);
        return 0;
    }
    case WM_NCACTIVATE: {
        LOCK();
        w = wnd_get(h);
        BOOL changed = FALSE;
        if (w) {
            BOOL was = (w->flags & WF_ACTIVEFRAME) != 0;
            if (wp)
                w->flags |= WF_ACTIVEFRAME;
            else
                w->flags &= ~WF_ACTIVEFRAME;
            changed = was != (wp != 0);
        }
        UNLOCK();
        if (changed && (style & WS_CAPTION) == WS_CAPTION) {
            WND tmp;
            tmp.self = h;
            nc_paint(&tmp, (HRGN)1, FALSE);
        }
        return TRUE;
    }
    case WM_NCLBUTTONDOWN: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        WND tmp;
        tmp.self = h;
        return nc_lbuttondown(&tmp, wp, pt);
    }
    case WM_NCLBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        WND tmp;
        tmp.self = h;
        return nc_lbuttondblclk(&tmp, wp, pt);
    }
    case WM_NCRBUTTONUP:
        if (wp == HTCAPTION || wp == HTSYSMENU)
            SendMessageA(h, WM_CONTEXTMENU, (WPARAM)h, lp);
        return 0;
    case WM_RBUTTONUP: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ClientToScreen(h, &pt);
        SendMessageA(h, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(pt.x, pt.y));
        return 0;
    }
    case WM_CONTEXTMENU:
        if (style & WS_CHILD) {
            HWND p = GetParent(h);
            if (p)
                SendMessageA(p, WM_CONTEXTMENU, wp, lp);
        } else {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            LOCK();
            w = wnd_get(h);
            LRESULT ht = w ? nc_hittest(w, pt) : HTNOWHERE;
            UNLOCK();
            if ((ht == HTCAPTION || ht == HTSYSMENU) && (style & WS_SYSMENU))
                menu_track_bar(h, HTSYSMENU, pt, 0);
        }
        return 0;
    case WM_NCMOUSEMOVE:
    case WM_NCLBUTTONUP:
    case WM_NCRBUTTONDOWN:
    case WM_NCMBUTTONDOWN:
    case WM_NCMBUTTONUP:
        return 0;
    case WM_SETCURSOR: {
        if (style & WS_CHILD) {
            HWND p = GetParent(h);
            if (p && SendMessageA(p, WM_SETCURSOR, wp, lp))
                return TRUE;
        }
        int ht = (short)LOWORD(lp);
        UINT mmsg = HIWORD(lp);
        if (ht == HTERROR) {
            if (mmsg == WM_LBUTTONDOWN || mmsg == WM_RBUTTONDOWN || mmsg == WM_MBUTTONDOWN) {
                /* a click on a window disabled by a modal popup: beep and bring the popup up */
                MessageBeep(0);
                HWND top = GetAncestor(h, GA_ROOT);
                HWND pop = top ? GetLastActivePopup(top) : NULL;
                if (!pop || pop == top)
                    pop = GetWindow(top, GW_ENABLEDPOPUP);
                if (pop && pop != top) {
                    SetForegroundWindow(pop);
                    FlashWindow(pop, TRUE);
                }
            }
            SetCursor(LoadCursorA(NULL, IDC_ARROW));
            return TRUE;
        }
        if (ht == HTCLIENT) {
            HCURSOR c = (HCURSOR)GetClassLongA(h, GCL_HCURSOR);
            if (c) {
                SetCursor(c);
                return TRUE;
            }
            return FALSE;
        }
        set_cursor_for_ht(h, ht, mmsg);
        return TRUE;
    }
    case WM_MOUSEACTIVATE:
        if (style & WS_CHILD) {
            HWND p = GetParent(h);
            if (p) {
                LRESULT r = SendMessageA(p, WM_MOUSEACTIVATE, wp, lp);
                if (r)
                    return r;
            }
        }
        return (LOWORD(lp) == HTCAPTION && HIWORD(lp) == WM_RBUTTONDOWN) ? MA_NOACTIVATE : MA_ACTIVATE;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE && !HIWORD(wp))
            SetFocus(h);
        return 0;
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND: {
        HBRUSH b = class_background(h);
        if (!b)
            return 0;
        RECT r;
        if (msg == WM_ICONERASEBKGND || GetClipBox((HDC)wp, &r) == ERROR)
            GetClientRect(h, &r);
        /* brush origin follows the window so patterns line up */
        FillRect((HDC)wp, &r, b);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dc && (style & WS_MINIMIZE)) {
            HICON ic = (HICON)GetClassLongA(h, GCL_HICON);
            if (ic) {
                RECT r;
                GetClientRect(h, &r);
                DrawIcon(dc, (r.right - 32) / 2, (r.bottom - 32) / 2, ic);
            }
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PAINTICON:
    case WM_SYNCPAINT:
        if (msg == WM_SYNCPAINT)
            RedrawWindow(h, NULL, NULL, RDW_ERASENOW | RDW_ALLCHILDREN);
        return 0;
    case WM_SETREDRAW:
        LOCK();
        w = wnd_get(h);
        if (w) {
            if (wp)
                w->style |= WS_VISIBLE;
            else
                w->style &= ~WS_VISIBLE;
            win_bump_vis();
        }
        UNLOCK();
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_QUERYENDSESSION:
    case WM_QUERYOPEN:
        return TRUE;
    case WM_QUERYDRAGICON:
        return (LRESULT)GetClassLongA(h, GCL_HICON);
    case WM_SYSCOMMAND:
        sys_command(h, wp, lp);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_MENU) {
            if (!(lp & 0x40000000))
                alt_pressed_alone = TRUE;
            return 0;
        }
        alt_pressed_alone = FALSE;
        if (wp == VK_F4 && (lp & 0x20000000)) {
            HWND top = GetAncestor(h, GA_ROOT);
            if (top && (GetWindowLongA(top, GWL_STYLE) & WS_SYSMENU))
                PostMessageA(top, WM_SYSCOMMAND, SC_CLOSE, 0);
            return 0;
        }
        if (wp == VK_F10) {
            alt_pressed_alone = TRUE;
            return 0;
        }
        return 0;
    case WM_KEYDOWN:
        alt_pressed_alone = FALSE;
        if (wp == VK_F10)
            alt_pressed_alone = TRUE;
        return 0;
    case WM_SYSKEYUP:
    case WM_KEYUP:
        if (wp == VK_MENU)
            alt_pressed_alone = alt_pressed_alone && user_alt_released_alone();
        if ((wp == VK_MENU || wp == VK_F10) && alt_pressed_alone) {
            alt_pressed_alone = FALSE;
            HWND top = GetAncestor(h, GA_ROOT);
            if (top)
                SendMessageA(top, WM_SYSCOMMAND, SC_KEYMENU, 0);
        }
        return 0;
    case WM_SYSCHAR: {
        alt_pressed_alone = FALSE;
        if (wp == VK_RETURN && (style & WS_MINIMIZE)) {
            SendMessageA(h, WM_SYSCOMMAND, SC_RESTORE, 0);
            return 0;
        }
        if ((lp & 0x20000000) && wp != VK_TAB && wp != VK_ESCAPE) {
            if (wp == ' ' && (style & WS_CHILD))
                SendMessageA(GetParent(h), msg, wp, lp);
            else
                SendMessageA(h, WM_SYSCOMMAND, SC_KEYMENU, wp);
        } else if (wp != VK_ESCAPE)
            MessageBeep(0);
        return 0;
    }
    case WM_CHAR:
        return 0;
    case WM_SETTEXT: {
        wnd_set_text(h, lp ? (const char *)lp : "");
        if ((style & WS_CAPTION) == WS_CAPTION) {
            WND tmp;
            tmp.self = h;
            nc_paint(&tmp, (HRGN)1, FALSE);
        }
        if (!(style & WS_CHILD) && shell_hwnd && h != shell_hwnd)
            shell_notify(HSHELL_REDRAW, h);
        return TRUE;
    }
    case WM_GETTEXT: {
        if (!wp || !lp)
            return 0;
        LOCK();
        w = wnd_get(h);
        int n = 0;
        if (w) {
            lstrcpynA((char *)lp, w->text ? w->text : "", (int)wp);
            n = lstrlenA((char *)lp);
        }
        UNLOCK();
        return n;
    }
    case WM_GETTEXTLENGTH: {
        LOCK();
        w = wnd_get(h);
        int n = w && w->text ? lstrlenA(w->text) : 0;
        UNLOCK();
        return n;
    }
    case WM_SETICON: {
        LOCK();
        w = wnd_get(h);
        HICON old = NULL;
        if (w) {
            if (wp == ICON_SMALL) {
                old = w->icon_sm;
                w->icon_sm = (HICON)lp;
            } else {
                old = w->icon;
                w->icon = (HICON)lp;
            }
        }
        UNLOCK();
        if ((style & WS_CAPTION) == WS_CAPTION) {
            WND tmp;
            tmp.self = h;
            nc_paint(&tmp, (HRGN)1, FALSE);
        }
        if (shell_hwnd && !(style & WS_CHILD))
            shell_notify(HSHELL_REDRAW, h);
        return (LRESULT)old;
    }
    case WM_GETICON: {
        LOCK();
        w = wnd_get(h);
        HICON r = w ? (wp == ICON_SMALL ? w->icon_sm : w->icon) : NULL;
        UNLOCK();
        return (LRESULT)r;
    }
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *wpos = (WINDOWPOS *)lp;
        if (wpos && !(wpos->flags & SWP_NOSIZE) && !(style & WS_MINIMIZE) &&
            ((style & WS_THICKFRAME) || !(style & (WS_POPUP | WS_CHILD)))) {
            MINMAXINFO mmi;
            LOCK();
            w = wnd_get(h);
            if (w)
                win_minmax_info(w, &mmi);
            UNLOCK();
            if (w) {
                SendMessageA(h, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
                if (!(style & WS_MAXIMIZE)) {
                    if (wpos->cx > mmi.ptMaxTrackSize.x)
                        wpos->cx = mmi.ptMaxTrackSize.x;
                    if (wpos->cy > mmi.ptMaxTrackSize.y)
                        wpos->cy = mmi.ptMaxTrackSize.y;
                }
                if (wpos->cx < mmi.ptMinTrackSize.x)
                    wpos->cx = mmi.ptMinTrackSize.x;
                if (wpos->cy < mmi.ptMinTrackSize.y)
                    wpos->cy = mmi.ptMinTrackSize.y;
            }
        }
        return 0;
    }
    case WM_WINDOWPOSCHANGED: {
        WINDOWPOS *wpos = (WINDOWPOS *)lp;
        if (!wpos)
            return 0;
        RECT rc;
        LOCK();
        w = wnd_get(h);
        if (w)
            rc = w->rc;
        DWORD st = w ? w->style : 0;
        UNLOCK();
        if (!w)
            return 0;
        if (!(wpos->flags & SWP_NOCLIENTMOVE) && !(wpos->flags & SWP_NOMOVE))
            SendMessageA(h, WM_MOVE, 0, MAKELPARAM(rc.left, rc.top));
        if (!(wpos->flags & SWP_NOCLIENTSIZE) && (!(wpos->flags & SWP_NOSIZE) || (wpos->flags & SWP_FRAMECHANGED))) {
            WPARAM t = (st & WS_MINIMIZE) ? SIZE_MINIMIZED : (st & WS_MAXIMIZE) ? SIZE_MAXIMIZED : SIZE_RESTORED;
            SendMessageA(h, WM_SIZE, t, MAKELPARAM(rect_w(&rc), rect_h(&rc)));
        }
        return 0;
    }
    case WM_GETMINMAXINFO:
    case WM_MOVE:
    case WM_SIZE:
    case WM_SHOWWINDOW:
    case WM_PARENTNOTIFY:
    case WM_CHILDACTIVATE:
    case WM_ENTERSIZEMOVE:
    case WM_EXITSIZEMOVE:
    case WM_ACTIVATEAPP:
    case WM_KILLFOCUS:
    case WM_SETFOCUS:
    case WM_ENABLE:
    case WM_TIMER:
    case WM_DESTROY:
    case WM_NCDESTROY:
    case WM_CREATE:
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_ENTERIDLE:
    case WM_INITMENU:
    case WM_INITMENUPOPUP:
    case WM_MENUSELECT:
    case WM_ENTERMENULOOP:
    case WM_EXITMENULOOP:
    case WM_CAPTURECHANGED:
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_DELETEITEM:
    case WM_HSCROLL:
    case WM_VSCROLL:
    case WM_ENDSESSION:
    case WM_PALETTECHANGED:
    case WM_QUERYNEWPALETTE:
    case WM_DROPFILES:
    case WM_FONTCHANGE:
    case WM_TIMECHANGE:
    case WM_DEVICECHANGE:
    case WM_POWERBROADCAST:
    case WM_MOUSELEAVE:
    case WM_NCMOUSELEAVE:
        return 0;
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR:
    case WM_CTLCOLORSTATIC:
        return ctlcolor((HDC)wp, msg);
    case WM_CTLCOLOR:
        return ctlcolor((HDC)wp, HIWORD(lp) + WM_CTLCOLORMSGBOX);
    case WM_VKEYTOITEM:
    case WM_CHARTOITEM:
        return -1;
    case WM_CANCELMODE:
        if (GetCapture() == h)
            ReleaseCapture();
        EndMenu();
        return 0;
    case WM_MOUSEWHEEL:
        if (style & WS_CHILD) {
            HWND p = GetParent(h);
            if (p)
                return SendMessageA(p, msg, wp, lp);
        }
        return 0;
    case WM_HELP:
        if (style & WS_CHILD) {
            HWND p = GetParent(h);
            if (p)
                return SendMessageA(p, msg, wp, lp);
        }
        return 0;
    case WM_NOTIFYFORMAT:
        return IsWindowUnicode(h) ? NFR_UNICODE : NFR_ANSI;
    case WM_GETFONT:
        return 0;
    case WM_GETDLGCODE:
        return 0;
    case WM_QUERYUISTATE:
        return 0;
    case WM_INF_SETWINDOWPOS: {
        WINDOWPOS *wpos = (WINDOWPOS *)lp;
        if (!wpos)
            return FALSE;
        return SetWindowPos(wpos->hwnd, wpos->hwndInsertAfter, wpos->x, wpos->y, wpos->cx, wpos->cy, wpos->flags);
    }
    case WM_INF_SHOWWINDOW:
        return ShowWindow(h, (int)wp);
    case WM_INF_ACTIVATE:
        LOCK();
        w = wnd_get((HWND)wp);
        if (w) {
            if (w->style & WS_MINIMIZE) {
                UNLOCK();
                ShowWindow((HWND)wp, SW_RESTORE);
                LOCK();
                w = wnd_get((HWND)wp);
            }
            if (w)
                win_activate(w, FALSE);
        }
        UNLOCK();
        return 0;
    case WM_INF_DEACTIVATE: {
        /* another thread took the foreground; stale if this window has
         * become the foreground window again since that was posted */
        LOCK();
        w = wnd_get(h);
        BOOL still = w && w->q && w->q == fg_queue && w->q->active == h;
        UNLOCK();
        if (w && !still) {
            SendMessageA(h, WM_NCACTIVATE, FALSE, 0);
            SendMessageA(h, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, IsIconic(h)), (LPARAM)wp);
        }
        return 0;
    }
    case WM_INF_DESTROY:
        return DestroyWindow(h);
    }
    return 0;
}

LRESULT WINAPI DefWindowProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    return user_call_ansi(DefWindowProcA, h, msg, wp, lp);
}

/* ------------------------------------------------------------------ helpers exported for others */
BOOL WINAPI DrawCaption(HWND h, HDC dc, const RECT *r, UINT flags)
{
    LOCK();
    WND *w = wnd_get(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    BOOL active = (flags & DC_ACTIVE) != 0;
    nc_draw_caption(dc, w, r, active);
    int x = r->left + 2;
    if (flags & DC_ICON) {
        ICONOBJ *ic = icon_get(window_small_icon(w));
        if (ic)
            icon_draw(dc, r->left + 1, r->top + (rect_h(r) - 16) / 2, ic, 16, 16, DI_NORMAL);
        x += 18;
    }
    char title[256];
    lstrcpynA(title, w->text ? w->text : "", sizeof title);
    UNLOCK();
    if (flags & DC_TEXT) {
        HGDIOBJ of = SelectObject(dc, (flags & DC_SMALLCAP) ? font_gui_h : font_caption_h);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT));
        RECT tr = { x, r->top, r->right - 2, r->bottom };
        DrawTextA(dc, title, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, of);
    }
    return TRUE;
}

BOOL WINAPI GetTitleBarInfo(HWND h, PTITLEBARINFO ti)
{
    if (!ti)
        return FALSE;
    LOCK();
    WND *w = wnd_get_valid(h);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    RECT wr;
    wnd_screen_rect(w, &wr);
    NCLAYOUT L;
    nc_layout(w, rect_w(&wr), rect_h(&wr), &L);
    ti->rcTitleBar = L.caption;
    OffsetRect(&ti->rcTitleBar, wr.left, wr.top);
    memset(ti->rgstate, 0, sizeof ti->rgstate);
    if (!L.caption.right)
        ti->rgstate[0] = STATE_SYSTEM_INVISIBLE;
    if (!L.min.right)
        ti->rgstate[2] = STATE_SYSTEM_INVISIBLE;
    if (!L.max.right)
        ti->rgstate[3] = STATE_SYSTEM_INVISIBLE;
    if (!L.help.right)
        ti->rgstate[4] = STATE_SYSTEM_INVISIBLE;
    if (!L.close.right)
        ti->rgstate[5] = STATE_SYSTEM_INVISIBLE;
    UNLOCK();
    return TRUE;
}
