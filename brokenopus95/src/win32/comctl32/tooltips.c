/* tooltips_class32: a borderless-looking topmost popup in the info colours
 * that appears after the pointer rests over a registered tool. Tools are
 * windows (TTF_IDISHWND) or rectangles within a window; mouse messages
 * arrive through TTM_RELAYEVENT or by subclassing the tool (TTF_SUBCLASS).
 * Text comes from the tool, a string resource, or TTN_NEEDTEXT. Tracking
 * tooltips (TTF_TRACK) are positioned by the application. */
#include "cc.h"

typedef struct {
    UINT flags;
    HWND hwnd;
    UINT_PTR id;
    RECT rect;
    HINSTANCE hinst;
    char *text;             /* heap string, CC_CALLBACK, or MAKEINTRESOURCE id */
    LPARAM lparam;
} TOOL;

typedef struct {
    TOOL *tools;
    int ntools;
    int cur;                /* tool under the pointer, -1 none */
    int shown;              /* tool whose tip is showing, -1 none */
    BOOL active;
    int delay_initial, delay_autopop, delay_reshow;
    int maxwidth;
    COLORREF bk, fg;
    RECT margin;
    HFONT font;
    char buf[1024];
    POINT last;
    int tracking;           /* tracked tool, -1 none */
    POINT trackpos;
} TIPS;

enum { T_SHOW = 1, T_POP = 2, T_LEAVE = 3 };

static LRESULT CALLBACK tool_subclass(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref);

static BOOL same_tool(TOOL *t, HWND h, UINT_PTR id) { return t->hwnd == h && t->id == id; }

static int find_tool(TIPS *t, HWND h, UINT_PTR id)
{
    for (int i = 0; i < t->ntools; i++)
        if (same_tool(&t->tools[i], h, id))
            return i;
    return -1;
}

static void free_text(TOOL *t)
{
    if (t->text && !CC_ISCALLBACK(t->text) && !IS_INTRESOURCE(t->text))
        CC_FREE(t->text);
    t->text = NULL;
}

static void store_text(TOOL *t, const char *s, BOOL wide)
{
    free_text(t);
    if (!s)
        t->text = NULL;
    else if (s == LPSTR_TEXTCALLBACKA || (wide && (const WCHAR *)s == LPSTR_TEXTCALLBACKW))
        t->text = CC_CALLBACK;
    else if (IS_INTRESOURCE(s))
        t->text = (char *)s;
    else
        t->text = wide ? cc_strdup_w((const WCHAR *)s) : cc_strdup(s);
}

/* the leading fields TOOLINFOA and TOOLINFOW share */
static void read_toolinfo(TOOL *d, const TTTOOLINFOA *ti, BOOL wide)
{
    d->flags = ti->uFlags;
    d->hwnd = ti->hwnd;
    d->id = ti->uId;
    d->rect = ti->rect;
    d->hinst = ti->hinst;
    store_text(d, ti->lpszText, wide);
    d->lparam = ti->cbSize >= offsetof(TTTOOLINFOA, lpReserved) ? ti->lParam : 0;
}

static void write_toolinfo(TTTOOLINFOA *ti, TOOL *s, BOOL wide, BOOL with_text)
{
    ti->uFlags = s->flags;
    ti->hwnd = s->hwnd;
    ti->uId = s->id;
    ti->rect = s->rect;
    ti->hinst = s->hinst;
    if (ti->cbSize >= offsetof(TTTOOLINFOA, lpReserved))
        ti->lParam = s->lparam;
    if (with_text && ti->lpszText) {
        if (CC_ISCALLBACK(s->text))
            ti->lpszText = wide ? (LPSTR)LPSTR_TEXTCALLBACKW : LPSTR_TEXTCALLBACKA;
        else if (IS_INTRESOURCE(s->text))
            ti->lpszText = s->text;
        else if (wide)
            cc_a2w(s->text ? s->text : "", (WCHAR *)ti->lpszText, 80);
        else
            lstrcpynA(ti->lpszText, s->text ? s->text : "", 80);
    }
}

static void tool_screen_rect(TOOL *t, RECT *r)
{
    if (t->flags & TTF_IDISHWND) {
        GetWindowRect((HWND)t->id, r);
    } else {
        *r = t->rect;
        MapWindowPoints(t->hwnd, NULL, (POINT *)r, 2);
    }
}

static int hit_tool(TIPS *t, HWND over, POINT screen)
{
    for (int i = 0; i < t->ntools; i++) {
        TOOL *tl = &t->tools[i];
        if (tl->flags & TTF_TRACK)
            continue;
        RECT r;
        tool_screen_rect(tl, &r);
        if (!PtInRect(&r, screen))
            continue;
        if (tl->flags & TTF_IDISHWND) {
            if (over == (HWND)tl->id || IsChild((HWND)tl->id, over))
                return i;
        } else if (over == tl->hwnd || !over)
            return i;
    }
    return -1;
}

/* resolve the tool's text into t->buf */
static const char *tool_text(HWND h, TIPS *t, int i)
{
    TOOL *tl = &t->tools[i];
    t->buf[0] = 0;
    if (CC_ISCALLBACK(tl->text)) {
        HWND to = tl->hwnd;
        BOOL uni = cc_parent_unicode(h, to);
        if (uni) {
            NMTTDISPINFOW di;
            memset(&di, 0, sizeof di);
            di.lpszText = di.szText;
            di.uFlags = tl->flags;
            di.lParam = tl->lparam;
            di.hdr.hwndFrom = h;
            di.hdr.idFrom = tl->id;
            di.hdr.code = TTN_GETDISPINFOW;
            SendMessageA(to, WM_NOTIFY, tl->id, (LPARAM)&di);
            if (di.hinst && IS_INTRESOURCE(di.lpszText))
                LoadStringA(di.hinst, (UINT)(UINT_PTR)di.lpszText, t->buf, sizeof t->buf);
            else if (di.lpszText && di.lpszText != LPSTR_TEXTCALLBACKW)
                cc_w2a(di.lpszText, t->buf, sizeof t->buf);
            if (di.uFlags & TTF_DI_SETITEM)
                store_text(tl, t->buf, FALSE);
        } else {
            NMTTDISPINFOA di;
            memset(&di, 0, sizeof di);
            di.lpszText = di.szText;
            di.uFlags = tl->flags;
            di.lParam = tl->lparam;
            di.hdr.hwndFrom = h;
            di.hdr.idFrom = tl->id;
            di.hdr.code = TTN_GETDISPINFOA;
            SendMessageA(to, WM_NOTIFY, tl->id, (LPARAM)&di);
            if (di.hinst && IS_INTRESOURCE(di.lpszText))
                LoadStringA(di.hinst, (UINT)(UINT_PTR)di.lpszText, t->buf, sizeof t->buf);
            else if (di.lpszText && di.lpszText != LPSTR_TEXTCALLBACKA)
                lstrcpynA(t->buf, di.lpszText, sizeof t->buf);
            if (di.uFlags & TTF_DI_SETITEM)
                store_text(tl, t->buf, FALSE);
        }
    } else if (IS_INTRESOURCE(tl->text) && tl->text) {
        LoadStringA(tl->hinst, (UINT)(UINT_PTR)tl->text, t->buf, sizeof t->buf);
    } else if (tl->text)
        lstrcpynA(t->buf, tl->text, sizeof t->buf);
    return t->buf;
}

static UINT text_format(TIPS *t) { return DT_NOPREFIX | (t->maxwidth > 0 ? DT_WORDBREAK : DT_SINGLELINE) | DT_EXPANDTABS; }

static SIZE tip_size(HWND h, TIPS *t, const char *text)
{
    HDC dc = GetDC(h);
    HGDIOBJ o = SelectObject(dc, t->font ? t->font : cc_gui_font());
    RECT r = { 0, 0, t->maxwidth > 0 ? t->maxwidth : 2000, 0 };
    DrawTextA(dc, text, -1, &r, text_format(t) | DT_CALCRECT);
    SelectObject(dc, o);
    ReleaseDC(h, dc);
    SIZE s = { r.right + 2 * 3 + t->margin.left + t->margin.right + 2,
               r.bottom + 2 * 1 + t->margin.top + t->margin.bottom + 2 };
    return s;
}

static void notify_tool(HWND h, TIPS *t, int i, UINT code)
{
    if (i < 0 || i >= t->ntools)
        return;
    NMHDR nm;
    nm.hwndFrom = h;
    nm.idFrom = t->tools[i].id;
    nm.code = code;
    SendMessageA(t->tools[i].hwnd, WM_NOTIFY, nm.idFrom, (LPARAM)&nm);
}

static void hide_tip(HWND h, TIPS *t)
{
    KillTimer(h, T_POP);
    if (t->shown >= 0) {
        int i = t->shown;
        t->shown = -1;
        ShowWindow(h, SW_HIDE);
        notify_tool(h, t, i, TTN_POP);
    }
}

static void show_tip(HWND h, TIPS *t, int i, BOOL track)
{
    if (i < 0 || i >= t->ntools)
        return;
    const char *text = tool_text(h, t, i);
    if (!text[0]) {
        hide_tip(h, t);
        return;
    }
    char copy[1024];
    lstrcpynA(copy, text, sizeof copy);
    SetWindowTextA(h, copy);
    SIZE sz = tip_size(h, t, copy);
    TOOL *tl = &t->tools[i];
    POINT pos;
    if (track) {
        pos = t->trackpos;
        if (!(tl->flags & TTF_ABSOLUTE)) {
            pos.x += 0;
            pos.y += 0;
        }
    } else if (tl->flags & TTF_CENTERTIP) {
        RECT r;
        tool_screen_rect(tl, &r);
        pos.x = (r.left + r.right - sz.cx) / 2;
        pos.y = r.bottom + 2;
    } else {
        GetCursorPos(&pos);
        pos.y += 20;
    }
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (pos.x + sz.cx > sw)
        pos.x = sw - sz.cx;
    if (pos.x < 0)
        pos.x = 0;
    if (pos.y + sz.cy > sh)
        pos.y -= sz.cy + 24;
    if (pos.y < 0)
        pos.y = 0;
    BOOL was = t->shown >= 0;
    t->shown = i;
    SetWindowPos(h, HWND_TOPMOST, pos.x, pos.y, sz.cx, sz.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(h, NULL, TRUE);
    if (!was || t->shown != i)
        notify_tool(h, t, i, TTN_SHOW);
    if (!track)
        SetTimer(h, T_POP, t->delay_autopop, NULL);
}

static void relay(HWND h, TIPS *t, const MSG *m)
{
    if (!t->active || !m)
        return;
    switch (m->message) {
    case WM_MOUSEMOVE: {
        POINT pt;
        GetCursorPos(&pt);
        if (pt.x == t->last.x && pt.y == t->last.y)
            return;
        t->last = pt;
        HWND over = WindowFromPoint(pt);
        int i = hit_tool(t, over ? over : m->hwnd, pt);
        if (i == t->cur)
            return;
        t->cur = i;
        if (i < 0) {
            KillTimer(h, T_SHOW);
            hide_tip(h, t);
            return;
        }
        if (t->shown >= 0) {
            /* moving between tools while a tip is up: reshow quickly */
            hide_tip(h, t);
            SetTimer(h, T_SHOW, t->delay_reshow, NULL);
        } else
            SetTimer(h, T_SHOW, t->delay_initial, NULL);
        SetTimer(h, T_LEAVE, 100, NULL);
        break;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_NCMOUSEMOVE:
        KillTimer(h, T_SHOW);
        hide_tip(h, t);
        break;
    }
}

static void add_subclass(HWND h, TOOL *tl)
{
    if (!(tl->flags & TTF_SUBCLASS))
        return;
    HWND w = (tl->flags & TTF_IDISHWND) ? (HWND)tl->id : tl->hwnd;
    if (w)
        SetWindowSubclass(w, tool_subclass, (UINT_PTR)h, (DWORD_PTR)h);
}

static void remove_subclass(HWND h, TIPS *t, TOOL *tl)
{
    if (!(tl->flags & TTF_SUBCLASS))
        return;
    HWND w = (tl->flags & TTF_IDISHWND) ? (HWND)tl->id : tl->hwnd;
    /* another tool may still need the same window */
    for (int i = 0; i < t->ntools; i++) {
        TOOL *o = &t->tools[i];
        if (o != tl && (o->flags & TTF_SUBCLASS) && ((o->flags & TTF_IDISHWND) ? (HWND)o->id : o->hwnd) == w)
            return;
    }
    if (w && IsWindow(w))
        RemoveWindowSubclass(w, tool_subclass, (UINT_PTR)h);
}

static LRESULT CALLBACK tool_subclass(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    HWND tip = (HWND)ref;
    if ((m >= WM_MOUSEFIRST && m <= WM_MBUTTONDBLCLK) || m == WM_NCMOUSEMOVE) {
        if (IsWindow(tip)) {
            MSG msg;
            msg.hwnd = w;
            msg.message = m;
            msg.wParam = wp;
            msg.lParam = lp;
            SendMessageA(tip, TTM_RELAYEVENT, 0, (LPARAM)&msg);
        }
    }
    return DefSubclassProc(w, m, wp, lp);
}

static void tips_paint(HWND h, HDC dc, TIPS *t)
{
    RECT rc;
    GetClientRect(h, &rc);
    cc_fill(dc, &rc, t->bk == CLR_DEFAULT ? GetSysColor(COLOR_INFOBK) : t->bk);
    char text[1024];
    GetWindowTextA(h, text, sizeof text);
    HGDIOBJ o = SelectObject(dc, t->font ? t->font : cc_gui_font());
    SetTextColor(dc, t->fg == CLR_DEFAULT ? GetSysColor(COLOR_INFOTEXT) : t->fg);
    SetBkMode(dc, TRANSPARENT);
    rc.left += 3 + t->margin.left;
    rc.top += 1 + t->margin.top;
    rc.right -= 3 + t->margin.right;
    rc.bottom -= 1 + t->margin.bottom;
    DrawTextA(dc, text, -1, &rc, text_format(t));
    SelectObject(dc, o);
}

static LRESULT tool_op(HWND h, TIPS *t, UINT msg, WPARAM wp, LPARAM lp, BOOL wide)
{
    TTTOOLINFOA *ti = (TTTOOLINFOA *)lp;
    switch (msg) {
    case TTM_ADDTOOLA: {
        if (!ti)
            return FALSE;
        TOOL *n = CC_REALLOC(t->tools, (t->ntools + 1) * sizeof(TOOL));
        if (!n)
            return FALSE;
        t->tools = n;
        TOOL *tl = &t->tools[t->ntools];
        memset(tl, 0, sizeof *tl);
        read_toolinfo(tl, ti, wide);
        t->ntools++;
        add_subclass(h, tl);
        return TRUE;
    }
    case TTM_DELTOOLA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i < 0)
            return 0;
        if (t->shown == i)
            hide_tip(h, t);
        remove_subclass(h, t, &t->tools[i]);
        free_text(&t->tools[i]);
        memmove(&t->tools[i], &t->tools[i + 1], (t->ntools - i - 1) * sizeof(TOOL));
        t->ntools--;
        if (t->cur == i)
            t->cur = -1;
        else if (t->cur > i)
            t->cur--;
        if (t->shown > i)
            t->shown--;
        if (t->tracking == i)
            t->tracking = -1;
        return 0;
    }
    case TTM_NEWTOOLRECTA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i >= 0)
            t->tools[i].rect = ti->rect;
        return 0;
    }
    case TTM_GETTOOLINFOA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i < 0)
            return FALSE;
        write_toolinfo(ti, &t->tools[i], wide, TRUE);
        return TRUE;
    }
    case TTM_SETTOOLINFOA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i < 0)
            return 0;
        remove_subclass(h, t, &t->tools[i]);
        read_toolinfo(&t->tools[i], ti, wide);
        add_subclass(h, &t->tools[i]);
        if (t->shown == i)
            show_tip(h, t, i, t->tracking == i);
        return 0;
    }
    case TTM_UPDATETIPTEXTA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i < 0)
            return 0;
        t->tools[i].hinst = ti->hinst;
        store_text(&t->tools[i], ti->lpszText, wide);
        if (t->shown == i)
            show_tip(h, t, i, t->tracking == i);
        return 0;
    }
    case TTM_GETTEXTA: {
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (i < 0 || !ti->lpszText)
            return 0;
        const char *s = tool_text(h, t, i);
        if (wide)
            cc_a2w(s, (WCHAR *)ti->lpszText, 80);
        else
            lstrcpynA(ti->lpszText, s, 80);
        return 0;
    }
    case TTM_HITTESTA: {
        TTHITTESTINFOA *hi = (TTHITTESTINFOA *)lp;
        if (!hi)
            return FALSE;
        POINT pt = hi->pt;
        ClientToScreen(hi->hwnd, &pt);
        for (int i = 0; i < t->ntools; i++) {
            TOOL *tl = &t->tools[i];
            if (tl->hwnd != hi->hwnd && !((tl->flags & TTF_IDISHWND) && (HWND)tl->id == hi->hwnd))
                continue;
            RECT r;
            tool_screen_rect(tl, &r);
            if (PtInRect(&r, pt)) {
                hi->ti.cbSize = wide ? sizeof(TTTOOLINFOW) : sizeof(TTTOOLINFOA);
                hi->ti.lpszText = NULL;
                write_toolinfo(&hi->ti, tl, wide, FALSE);
                return TRUE;
            }
        }
        return FALSE;
    }
    case TTM_ENUMTOOLSA:
        if ((int)wp < 0 || (int)wp >= t->ntools || !ti)
            return FALSE;
        write_toolinfo(ti, &t->tools[wp], wide, TRUE);
        return TRUE;
    case TTM_GETCURRENTTOOLA: {
        int i = t->shown >= 0 ? t->shown : t->cur;
        if (i < 0)
            return FALSE;
        if (ti)
            write_toolinfo(ti, &t->tools[i], wide, TRUE);
        return TRUE;
    }
    }
    return 0;
}

static UINT a_of_w(UINT msg)
{
    switch (msg) {
    case TTM_ADDTOOLW: return TTM_ADDTOOLA;
    case TTM_DELTOOLW: return TTM_DELTOOLA;
    case TTM_NEWTOOLRECTW: return TTM_NEWTOOLRECTA;
    case TTM_GETTOOLINFOW: return TTM_GETTOOLINFOA;
    case TTM_SETTOOLINFOW: return TTM_SETTOOLINFOA;
    case TTM_UPDATETIPTEXTW: return TTM_UPDATETIPTEXTA;
    case TTM_GETTEXTW: return TTM_GETTEXTA;
    case TTM_HITTESTW: return TTM_HITTESTA;
    case TTM_ENUMTOOLSW: return TTM_ENUMTOOLSA;
    case TTM_GETCURRENTTOOLW: return TTM_GETCURRENTTOOLA;
    }
    return 0;
}

static LRESULT CALLBACK tips_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    TIPS *t = CC_GETSTATE(h);
    if (!t && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        t = CC_ALLOC(sizeof *t);
        if (!t)
            return FALSE;
        t->cur = t->shown = t->tracking = -1;
        t->active = TRUE;
        t->delay_initial = GetDoubleClickTime();
        t->delay_autopop = t->delay_initial * 10;
        t->delay_reshow = t->delay_initial / 5;
        t->bk = t->fg = CLR_DEFAULT;
        CC_SETSTATE(h, t);
        /* always a topmost, non-activating popup with a thin border */
        SetWindowLongA(h, GWL_STYLE, (GetWindowLongA(h, GWL_STYLE) & ~(WS_CHILD | WS_CAPTION | WS_THICKFRAME)) |
                                         WS_POPUP | WS_BORDER);
        SetWindowLongA(h, GWL_EXSTYLE, GetWindowLongA(h, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_TOPMOST);
        break;
    case WM_NCDESTROY:
        for (int i = 0; i < t->ntools; i++) {
            remove_subclass(h, t, &t->tools[i]);
            free_text(&t->tools[i]);
        }
        CC_FREE(t->tools);
        CC_FREE(t);
        CC_SETSTATE(h, 0);
        break;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        tips_paint(h, dc, t);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == T_SHOW) {
            KillTimer(h, T_SHOW);
            if (t->cur >= 0 && t->active)
                show_tip(h, t, t->cur, FALSE);
        } else if (wp == T_POP) {
            hide_tip(h, t);
        } else if (wp == T_LEAVE) {
            /* the pointer may leave without a relayed message */
            POINT pt;
            GetCursorPos(&pt);
            HWND over = WindowFromPoint(pt);
            if (t->cur < 0 || hit_tool(t, over, pt) != t->cur) {
                KillTimer(h, T_LEAVE);
                KillTimer(h, T_SHOW);
                t->cur = -1;
                hide_tip(h, t);
            }
        }
        return 0;
    case WM_SETFONT:
        t->font = (HFONT)wp;
        return 0;
    case WM_GETFONT:
        return (LRESULT)t->font;
    case TTM_ACTIVATE:
        t->active = wp != 0;
        if (!t->active) {
            KillTimer(h, T_SHOW);
            hide_tip(h, t);
        }
        return 0;
    case TTM_RELAYEVENT:
        relay(h, t, (const MSG *)lp);
        return 0;
    case TTM_SETDELAYTIME: {
        int v = (short)LOWORD(lp);
        switch (wp) {
        case TTDT_AUTOMATIC:
            if (v < 0)
                v = GetDoubleClickTime();
            t->delay_initial = v;
            t->delay_autopop = v * 10;
            t->delay_reshow = v / 5;
            break;
        case TTDT_INITIAL: t->delay_initial = v < 0 ? (int)GetDoubleClickTime() : v; break;
        case TTDT_AUTOPOP: t->delay_autopop = v < 0 ? (int)GetDoubleClickTime() * 10 : v; break;
        case TTDT_RESHOW: t->delay_reshow = v < 0 ? (int)GetDoubleClickTime() / 5 : v; break;
        }
        return 0;
    }
    case TTM_GETDELAYTIME:
        return wp == TTDT_AUTOPOP ? t->delay_autopop : wp == TTDT_RESHOW ? t->delay_reshow : t->delay_initial;
    case TTM_GETTOOLCOUNT:
        return t->ntools;
    case TTM_WINDOWFROMPOINT:
        return (LRESULT)WindowFromPoint(*(POINT *)lp);
    case TTM_TRACKACTIVATE: {
        TTTOOLINFOA *ti = (TTTOOLINFOA *)lp;
        int i = ti ? find_tool(t, ti->hwnd, ti->uId) : -1;
        if (wp && i >= 0) {
            t->tracking = i;
            show_tip(h, t, i, TRUE);
        } else {
            t->tracking = -1;
            hide_tip(h, t);
        }
        return 0;
    }
    case TTM_TRACKPOSITION:
        t->trackpos.x = (short)LOWORD(lp);
        t->trackpos.y = (short)HIWORD(lp);
        if (t->tracking >= 0 && t->shown == t->tracking)
            show_tip(h, t, t->tracking, TRUE);
        return 0;
    case TTM_SETMAXTIPWIDTH: {
        int o = t->maxwidth;
        t->maxwidth = (int)lp;
        return o;
    }
    case TTM_GETMAXTIPWIDTH:
        return t->maxwidth;
    case TTM_SETTIPBKCOLOR:
        t->bk = (COLORREF)wp;
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case TTM_SETTIPTEXTCOLOR:
        t->fg = (COLORREF)wp;
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case TTM_GETTIPBKCOLOR:
        return t->bk == CLR_DEFAULT ? GetSysColor(COLOR_INFOBK) : t->bk;
    case TTM_GETTIPTEXTCOLOR:
        return t->fg == CLR_DEFAULT ? GetSysColor(COLOR_INFOTEXT) : t->fg;
    case TTM_SETMARGIN:
        if (lp)
            t->margin = *(RECT *)lp;
        return 0;
    case TTM_GETMARGIN:
        if (lp)
            *(RECT *)lp = t->margin;
        return 0;
    case TTM_POP:
        KillTimer(h, T_SHOW);
        hide_tip(h, t);
        return 0;
    case TTM_UPDATE:
        if (t->shown >= 0)
            show_tip(h, t, t->shown, t->tracking == t->shown);
        return 0;
    case TTM_ADDTOOLA:
    case TTM_DELTOOLA:
    case TTM_NEWTOOLRECTA:
    case TTM_GETTOOLINFOA:
    case TTM_SETTOOLINFOA:
    case TTM_UPDATETIPTEXTA:
    case TTM_GETTEXTA:
    case TTM_HITTESTA:
    case TTM_ENUMTOOLSA:
    case TTM_GETCURRENTTOOLA:
        return tool_op(h, t, msg, wp, lp, FALSE);
    default: {
        UINT a = a_of_w(msg);
        if (a)
            return tool_op(h, t, a, wp, lp, TRUE);
    }
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void tooltips_register(void)
{
    cc_register(TOOLTIPS_CLASSA, tips_proc, CS_DBLCLKS | CS_SAVEBITS, NULL, NULL, 0);
}
