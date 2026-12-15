/* BUTTON and STATIC controls: push buttons (default, flat, bitmap/icon,
 * multiline), check boxes, radio buttons, three-state boxes, group boxes,
 * owner-drawn buttons; static text, icons, bitmaps, frames and rectangles. */
#include "user.h"

typedef struct {
    int state;          /* BST_CHECKED/INDETERMINATE | BST_PUSHED | BST_FOCUS */
    HFONT font;
    HANDLE image;
    BOOL tracking;
} BTN;

static BTN *btn_state(HWND h)
{
    BTN *b = (BTN *)GetWindowLongA(h, 0);
    if (!b) {
        b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *b);
        SetWindowLongA(h, 0, (LONG)b);
    }
    return b;
}

static UINT btn_type(DWORD style) { return style & BS_TYPEMASK; }

static void notify_parent(HWND h, WORD code)
{
    HWND p = GetParent(h);
    if (p)
        SendMessageA(p, WM_COMMAND, MAKEWPARAM(GetWindowLongA(h, GWL_ID), code), (LPARAM)h);
}

static HBRUSH ctl_brush(HWND h, HDC dc, UINT msg)
{
    HWND p = GetParent(h);
    HBRUSH b = p ? (HBRUSH)SendMessageA(p, msg, (WPARAM)dc, (LPARAM)h) : NULL;
    if (!b)
        b = (HBRUSH)DefWindowProcA(h, msg, (WPARAM)dc, (LPARAM)h);
    return b;
}

static void button_text_rect(HWND h, HDC dc, DWORD style, RECT *r, UINT *fmt)
{
    UINT f = DT_NOCLIP;
    if (!(style & BS_MULTILINE))
        f |= DT_SINGLELINE;
    else
        f |= DT_WORDBREAK;
    UINT type = btn_type(style);
    BOOL push = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || (style & BS_PUSHLIKE);
    switch (style & BS_CENTER) {
    case BS_LEFT: f |= DT_LEFT; break;
    case BS_RIGHT: f |= DT_RIGHT; break;
    case BS_CENTER: f |= DT_CENTER; break;
    default: f |= push ? DT_CENTER : DT_LEFT; break;
    }
    switch (style & BS_VCENTER) {
    case BS_TOP: f |= DT_TOP; break;
    case BS_BOTTOM: f |= DT_BOTTOM; break;
    default: f |= DT_VCENTER; break;
    }
    if ((f & DT_WORDBREAK) && (f & (DT_VCENTER | DT_BOTTOM))) {
        /* multi-line text is centred by measuring it */
        char text[512];
        GetWindowTextA(h, text, sizeof text);
        RECT m = *r;
        DrawTextA(dc, text, -1, &m, (f & ~(DT_VCENTER | DT_BOTTOM)) | DT_CALCRECT);
        int th = m.bottom - m.top;
        if (f & DT_VCENTER)
            r->top += (r->bottom - r->top - th) / 2;
        else
            r->top = r->bottom - th;
        f &= ~(DT_VCENTER | DT_BOTTOM);
    }
    *fmt = f;
}

static void draw_label(HWND h, HDC dc, DWORD style, RECT *r, BTN *b, BOOL disabled)
{
    if ((style & (BS_BITMAP | BS_ICON)) && b->image) {
        int w = 0, hh = 0;
        if (style & BS_ICON) {
            ICONOBJ *ic = icon_get((HICON)b->image);
            if (ic) {
                w = ic->w;
                hh = ic->h;
            }
        } else {
            BITMAP bm;
            if (GetObjectA(b->image, sizeof bm, &bm)) {
                w = bm.bmWidth;
                hh = bm.bmHeight;
            }
        }
        int x = r->left + (r->right - r->left - w) / 2, y = r->top + (r->bottom - r->top - hh) / 2;
        DrawStateA(dc, NULL, NULL, (LPARAM)b->image, 0, x, y, w, hh,
                   ((style & BS_ICON) ? DST_ICON : DST_BITMAP) | (disabled ? DSS_DISABLED : 0));
        return;
    }
    char text[512];
    int n = GetWindowTextA(h, text, sizeof text);
    if (!n)
        return;
    UINT fmt;
    button_text_rect(h, dc, style, r, &fmt);
    SetBkMode(dc, TRANSPARENT);
    if (disabled) {
        /* embossed grey like the original */
        RECT s = *r;
        OffsetRect(&s, 1, 1);
        SetTextColor(dc, GetSysColor(COLOR_3DHILIGHT));
        DrawTextA(dc, text, n, &s, fmt);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    }
    DrawTextA(dc, text, n, r, fmt);
}

static void paint_button(HWND h, HDC dc)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BTN *b = btn_state(h);
    RECT rc;
    GetClientRect(h, &rc);
    UINT type = btn_type(style);
    BOOL disabled = (style & WS_DISABLED) != 0;
    HGDIOBJ of = SelectObject(dc, b->font ? b->font : GetStockObject(DEFAULT_GUI_FONT));
    if (type == BS_OWNERDRAW) {
        DRAWITEMSTRUCT di;
        di.CtlType = ODT_BUTTON;
        di.CtlID = GetWindowLongA(h, GWL_ID);
        di.itemID = 0;
        di.itemAction = ODA_DRAWENTIRE;
        di.itemState = (disabled ? ODS_DISABLED : 0) | ((b->state & BST_PUSHED) ? ODS_SELECTED : 0) |
                       ((b->state & BST_FOCUS) ? ODS_FOCUS : 0);
        di.hwndItem = h;
        di.hDC = dc;
        di.rcItem = rc;
        di.itemData = 0;
        ctl_brush(h, dc, WM_CTLCOLORBTN);
        HWND p = GetParent(h);
        if (p)
            SendMessageA(p, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        SelectObject(dc, of);
        return;
    }
    if (type == BS_GROUPBOX) {
        HBRUSH br = ctl_brush(h, dc, WM_CTLCOLORSTATIC);
        char text[256];
        int n = GetWindowTextA(h, text, sizeof text);
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        RECT fr = rc;
        fr.top += tm.tmHeight / 2;
        DrawEdge(dc, &fr, EDGE_ETCHED, BF_RECT);
        if (n) {
            SIZE sz;
            GetTextExtentPoint32A(dc, text, n, &sz);
            RECT tr = { rc.left + 8, rc.top, rc.left + 8 + sz.cx + 4, rc.top + tm.tmHeight };
            if (style & BS_RIGHT)
                OffsetRect(&tr, rc.right - 16 - sz.cx - 4 - rc.left, 0);
            else if ((style & BS_CENTER) == BS_CENTER)
                OffsetRect(&tr, (rc.right - rc.left - sz.cx) / 2 - 8, 0);
            FillRect(dc, &tr, br);
            SetBkMode(dc, TRANSPARENT);
            if (disabled)
                SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
            RECT t2 = tr;
            t2.left += 2;
            DrawTextA(dc, text, n, &t2, DT_SINGLELINE | DT_LEFT | DT_TOP);
        }
        SelectObject(dc, of);
        return;
    }
    BOOL push = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || (style & BS_PUSHLIKE) || type == BS_USERBUTTON;
    if (push) {
        ctl_brush(h, dc, WM_CTLCOLORBTN);
        RECT r = rc;
        BOOL def = type == BS_DEFPUSHBUTTON;
        BOOL pressed = (b->state & BST_PUSHED) || ((style & BS_PUSHLIKE) && (b->state & BST_CHECKED));
        if (def) {
            FrameRect(dc, &r, GetSysColorBrush(COLOR_WINDOWFRAME));
            InflateRect(&r, -1, -1);
        }
        UINT st = DFCS_BUTTONPUSH | (style & BS_FLAT ? DFCS_FLAT : 0);
        if (pressed)
            st |= (style & BS_PUSHLIKE) && (b->state & BST_CHECKED) && !(b->state & BST_PUSHED) ? DFCS_CHECKED
                                                                                               : DFCS_PUSHED;
        DrawFrameControl(dc, &r, DFC_BUTTON, st);
        RECT tr = rc;
        InflateRect(&tr, -4, -4);
        if (pressed)
            OffsetRect(&tr, 1, 1);
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        draw_label(h, dc, style, &tr, b, disabled);
        if (b->state & BST_FOCUS) {
            RECT f = rc;
            InflateRect(&f, -4, -4);
            DrawFocusRect(dc, &f);
        }
        SelectObject(dc, of);
        return;
    }
    /* check boxes and radio buttons */
    HBRUSH br = ctl_brush(h, dc, WM_CTLCOLORSTATIC);
    FillRect(dc, &rc, br);
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    int box = 13;
    BOOL right = (style & BS_LEFTTEXT) || (style & BS_RIGHTBUTTON);
    RECT br_ = rc;
    if (right)
        br_.left = rc.right - box;
    else
        br_.right = rc.left + box;
    if (!(style & BS_MULTILINE)) {
        br_.top = rc.top + (rc.bottom - rc.top - box) / 2;
        br_.bottom = br_.top + box;
    } else {
        br_.top = rc.top + (rc.bottom - rc.top - box) / 2;
        br_.bottom = br_.top + box;
    }
    UINT st;
    BOOL radio = type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
    if (radio)
        st = DFCS_BUTTONRADIO;
    else if (type == BS_3STATE || type == BS_AUTO3STATE)
        st = (b->state & BST_INDETERMINATE) ? DFCS_BUTTON3STATE | DFCS_CHECKED : DFCS_BUTTONCHECK;
    else
        st = DFCS_BUTTONCHECK;
    if (b->state & BST_CHECKED)
        st |= DFCS_CHECKED;
    if (b->state & BST_PUSHED)
        st |= DFCS_PUSHED;
    if (disabled)
        st |= DFCS_INACTIVE;
    if (style & BS_FLAT)
        st |= DFCS_MONO;
    DrawFrameControl(dc, &br_, DFC_BUTTON, st);
    RECT tr = rc;
    if (right)
        tr.right = br_.left - 4;
    else
        tr.left = br_.right + 4;
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    HWND p = GetParent(h);
    (void)p;
    RECT label = tr;
    draw_label(h, dc, style & ~(BS_CENTER | BS_VCENTER), &label, b, disabled);
    if (b->state & BST_FOCUS) {
        char text[256];
        int n = GetWindowTextA(h, text, sizeof text);
        RECT f = tr;
        if (n) {
            DrawTextA(dc, text, n, &f, DT_CALCRECT | DT_SINGLELINE);
            f.top = rc.top + (rc.bottom - rc.top - (f.bottom - f.top)) / 2;
            f.bottom = f.top + tm.tmHeight;
        }
        InflateRect(&f, 1, 1);
        f.right += 1;
        DrawFocusRect(dc, &f);
    }
    SelectObject(dc, of);
}

static void set_check(HWND h, int v)
{
    BTN *b = btn_state(h);
    int old = b->state & 3;
    if (old == v)
        return;
    b->state = (b->state & ~3) | (v & 3);
    InvalidateRect(h, NULL, FALSE);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    UINT type = btn_type(style);
    /* a checked radio button takes the tab stop */
    if ((type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON) && v == BST_CHECKED)
        SetWindowLongA(h, GWL_STYLE, style | WS_TABSTOP);
    else if ((type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON) && v == 0)
        SetWindowLongA(h, GWL_STYLE, style & ~WS_TABSTOP);
}

/* an auto radio button unchecks the others of its group */
static void radio_group_click(HWND h)
{
    HWND parent = GetParent(h);
    if (!parent)
        return;
    HWND start = h;
    /* back to the start of the group */
    for (HWND w = h; w; w = GetWindow(w, GW_HWNDPREV)) {
        start = w;
        if (GetWindowLongA(w, GWL_STYLE) & WS_GROUP)
            break;
    }
    for (HWND w = start; w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (w != start && (GetWindowLongA(w, GWL_STYLE) & WS_GROUP))
            break;
        if (w != h && btn_type(GetWindowLongA(w, GWL_STYLE)) == BS_AUTORADIOBUTTON)
            SendMessageA(w, BM_SETCHECK, BST_UNCHECKED, 0);
    }
    SendMessageA(h, BM_SETCHECK, BST_CHECKED, 0);
}

static void click(HWND h)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BTN *b = btn_state(h);
    switch (btn_type(style)) {
    case BS_AUTOCHECKBOX:
        SendMessageA(h, BM_SETCHECK, (b->state & BST_CHECKED) ? BST_UNCHECKED : BST_CHECKED, 0);
        break;
    case BS_AUTO3STATE:
        SendMessageA(h, BM_SETCHECK, (b->state & BST_INDETERMINATE) ? BST_UNCHECKED
                                     : (b->state & BST_CHECKED)     ? BST_INDETERMINATE
                                                                    : BST_CHECKED,
                     0);
        break;
    case BS_AUTORADIOBUTTON:
        radio_group_click(h);
        break;
    }
    notify_parent(h, BN_CLICKED);
}

LRESULT WINAPI ButtonWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    UINT type = btn_type(style);
    switch (msg) {
    case WM_CREATE: {
        BTN *b = btn_state(h);
        if (!b)
            return -1;
        if (type == BS_PUSHBOX)
            SetWindowLongA(h, GWL_STYLE, (style & ~BS_TYPEMASK) | BS_PUSHBUTTON);
        return 0;
    }
    case WM_NCDESTROY: {
        BTN *b = (BTN *)GetWindowLongA(h, 0);
        if (b)
            HeapFree(GetProcessHeap(), 0, b);
        SetWindowLongA(h, 0, 0);
        break;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        paint_button(h, dc);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_button(h, (HDC)wp);
        return 0;
    case WM_NCHITTEST:
        if (type == BS_GROUPBOX)
            return HTTRANSPARENT;
        break;
    case WM_GETDLGCODE:
        switch (type) {
        case BS_DEFPUSHBUTTON: return DLGC_BUTTON | DLGC_DEFPUSHBUTTON;
        case BS_PUSHBUTTON: return DLGC_BUTTON | DLGC_UNDEFPUSHBUTTON;
        case BS_RADIOBUTTON:
        case BS_AUTORADIOBUTTON: return DLGC_BUTTON | DLGC_RADIOBUTTON;
        case BS_GROUPBOX: return DLGC_STATIC;
        default: return DLGC_BUTTON;
        }
    case WM_SETFONT: {
        BTN *b = btn_state(h);
        b->font = (HFONT)wp;
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_GETFONT:
        return (LRESULT)btn_state(h)->font;
    case WM_SETTEXT: {
        LRESULT r = DefWindowProcA(h, msg, wp, lp);
        InvalidateRect(h, NULL, TRUE);
        return r;
    }
    case WM_ENABLE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_SETFOCUS: {
        BTN *b = btn_state(h);
        b->state |= BST_FOCUS;
        InvalidateRect(h, NULL, FALSE);
        if (style & BS_NOTIFY)
            notify_parent(h, BN_SETFOCUS);
        /* focus arriving by keyboard on an auto radio button selects it */
        if (type == BS_AUTORADIOBUTTON && !(b->state & BST_CHECKED) && !(GetKeyState(VK_LBUTTON) & 0x8000) &&
            !b->tracking)
            click(h);
        return 0;
    }
    case WM_KILLFOCUS: {
        BTN *b = btn_state(h);
        b->state &= ~BST_FOCUS;
        if (b->state & BST_PUSHED) {
            b->state &= ~BST_PUSHED;
            if (GetCapture() == h)
                ReleaseCapture();
        }
        InvalidateRect(h, NULL, FALSE);
        if (style & BS_NOTIFY)
            notify_parent(h, BN_KILLFOCUS);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        if (type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON || type == BS_OWNERDRAW || (style & BS_NOTIFY)) {
            notify_parent(h, BN_DOUBLECLICKED);
            if (type != BS_OWNERDRAW)
                return 0;
        }
        /* fall through */
    case WM_LBUTTONDOWN: {
        if (type == BS_GROUPBOX)
            return 0;
        BTN *b = btn_state(h);
        b->tracking = TRUE;
        SetCapture(h);
        SetFocus(h);
        b->tracking = TRUE;
        SendMessageA(h, BM_SETSTATE, TRUE, 0);
        return 0;
    }
    case WM_MOUSEMOVE: {
        BTN *b = btn_state(h);
        if (GetCapture() == h && b->tracking) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            RECT r;
            GetClientRect(h, &r);
            SendMessageA(h, BM_SETSTATE, PtInRect(&r, pt), 0);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        BTN *b = btn_state(h);
        if (!b->tracking)
            return 0;
        b->tracking = FALSE;
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        RECT r;
        GetClientRect(h, &r);
        BOOL in = PtInRect(&r, pt) && (b->state & BST_PUSHED);
        SendMessageA(h, BM_SETSTATE, FALSE, 0);
        ReleaseCapture();
        if (in)
            click(h);
        return 0;
    }
    case WM_CAPTURECHANGED: {
        BTN *b = btn_state(h);
        if (b->tracking && (HWND)lp != h) {
            b->tracking = FALSE;
            SendMessageA(h, BM_SETSTATE, FALSE, 0);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_SPACE && !(lp & 0x40000000)) {
            SendMessageA(h, BM_SETSTATE, TRUE, 0);
            SetCapture(h);
            btn_state(h)->tracking = FALSE;
            return 0;
        }
        break;
    case WM_KEYUP:
        if (wp == VK_SPACE) {
            BTN *b = btn_state(h);
            BOOL was = (b->state & BST_PUSHED) != 0;
            SendMessageA(h, BM_SETSTATE, FALSE, 0);
            if (GetCapture() == h)
                ReleaseCapture();
            if (was)
                click(h);
            return 0;
        }
        break;
    case WM_SYSKEYUP:
        break;
    case BM_GETCHECK:
        return btn_state(h)->state & 3;
    case BM_SETCHECK:
        if (type == BS_CHECKBOX || type == BS_AUTOCHECKBOX || type == BS_RADIOBUTTON ||
            type == BS_AUTORADIOBUTTON || type == BS_3STATE || type == BS_AUTO3STATE || (style & BS_PUSHLIKE)) {
            int v = (int)wp;
            if (v == BST_INDETERMINATE && type != BS_3STATE && type != BS_AUTO3STATE)
                v = BST_CHECKED;
            set_check(h, v & 3);
        }
        return 0;
    case BM_GETSTATE:
        return btn_state(h)->state;
    case BM_SETSTATE: {
        BTN *b = btn_state(h);
        int old = b->state;
        if (wp)
            b->state |= BST_PUSHED;
        else
            b->state &= ~BST_PUSHED;
        if (old != b->state) {
            if (type == BS_OWNERDRAW || type == BS_USERBUTTON || (style & BS_NOTIFY))
                notify_parent(h, wp ? BN_HILITE : BN_UNHILITE);
            InvalidateRect(h, NULL, FALSE);
            UpdateWindow(h);
        }
        return 0;
    }
    case BM_SETSTYLE: {
        DWORD ns = (style & ~0xFFFF) | (wp & 0xFFFF);
        SetWindowLongA(h, GWL_STYLE, ns);
        if (lp)
            InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case BM_CLICK:
        SendMessageA(h, WM_LBUTTONDOWN, 0, 0);
        SendMessageA(h, WM_LBUTTONUP, 0, 0);
        return 0;
    case BM_GETIMAGE:
        return (LRESULT)btn_state(h)->image;
    case BM_SETIMAGE: {
        BTN *b = btn_state(h);
        HANDLE o = b->image;
        b->image = (HANDLE)lp;
        InvalidateRect(h, NULL, TRUE);
        return (LRESULT)o;
    }
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ STATIC */
typedef struct {
    HFONT font;
    HANDLE image;
    BOOL owned_image;
} STC;

static STC *stc_state(HWND h)
{
    STC *s = (STC *)GetWindowLongA(h, 0);
    if (!s) {
        s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *s);
        SetWindowLongA(h, 0, (LONG)s);
    }
    return s;
}

static void static_load_image(HWND h, const char *name)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    STC *s = stc_state(h);
    HINSTANCE inst = (HINSTANCE)GetWindowLongA(h, GWL_HINSTANCE);
    UINT t = style & SS_TYPEMASK;
    HANDLE img = NULL;
    if (!name || (!is_intresource(name) && !name[0]))
        return;
    if (t == SS_ICON) {
        img = LoadIconA(inst, name);
        if (!img)
            img = LoadIconA(NULL, name);
        if (!img)
            img = LoadCursorA(inst, name);
    } else if (t == SS_BITMAP)
        img = LoadBitmapA(inst, name);
    if (img) {
        s->image = img;
        s->owned_image = t == SS_BITMAP;
        if (!(style & SS_CENTERIMAGE) && !(style & SS_REALSIZEIMAGE)) {
            int w = 32, hh = 32;
            if (t == SS_ICON) {
                ICONOBJ *ic = icon_get((HICON)img);
                if (ic) {
                    w = ic->w;
                    hh = ic->h;
                }
            } else {
                BITMAP bm;
                if (GetObjectA(img, sizeof bm, &bm)) {
                    w = bm.bmWidth;
                    hh = bm.bmHeight;
                }
            }
            SetWindowPos(h, 0, 0, 0, w, hh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

static void paint_static(HWND h, HDC dc)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    STC *s = stc_state(h);
    RECT rc;
    GetClientRect(h, &rc);
    UINT type = style & SS_TYPEMASK;
    BOOL disabled = (style & WS_DISABLED) != 0;
    HWND parent = GetParent(h);
    switch (type) {
    case SS_BLACKRECT: FillRect(dc, &rc, GetSysColorBrush(COLOR_3DDKSHADOW)); return;
    case SS_GRAYRECT: FillRect(dc, &rc, GetSysColorBrush(COLOR_3DSHADOW)); return;
    case SS_WHITERECT: FillRect(dc, &rc, GetSysColorBrush(COLOR_3DHILIGHT)); return;
    case SS_BLACKFRAME: FrameRect(dc, &rc, GetSysColorBrush(COLOR_3DDKSHADOW)); return;
    case SS_GRAYFRAME: FrameRect(dc, &rc, GetSysColorBrush(COLOR_3DSHADOW)); return;
    case SS_WHITEFRAME: FrameRect(dc, &rc, GetSysColorBrush(COLOR_3DHILIGHT)); return;
    case SS_ETCHEDHORZ: DrawEdge(dc, &rc, EDGE_ETCHED, BF_TOP); return;
    case SS_ETCHEDVERT: DrawEdge(dc, &rc, EDGE_ETCHED, BF_LEFT); return;
    case SS_ETCHEDFRAME: DrawEdge(dc, &rc, EDGE_ETCHED, BF_RECT); return;
    case SS_OWNERDRAW: {
        DRAWITEMSTRUCT di;
        memset(&di, 0, sizeof di);
        di.CtlType = ODT_STATIC;
        di.CtlID = GetWindowLongA(h, GWL_ID);
        di.itemAction = ODA_DRAWENTIRE;
        di.itemState = disabled ? ODS_DISABLED : 0;
        di.hwndItem = h;
        di.hDC = dc;
        di.rcItem = rc;
        if (parent)
            SendMessageA(parent, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        return;
    }
    }
    HBRUSH br = parent ? (HBRUSH)SendMessageA(parent, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)h) : NULL;
    if (!br)
        br = (HBRUSH)DefWindowProcA(h, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)h);
    if (type == SS_ICON || type == SS_BITMAP) {
        FillRect(dc, &rc, br);
        if (!s->image)
            return;
        int w = 32, hh = 32;
        if (type == SS_ICON) {
            ICONOBJ *ic = icon_get((HICON)s->image);
            if (ic) {
                w = ic->w;
                hh = ic->h;
            }
        } else {
            BITMAP bm;
            if (GetObjectA(s->image, sizeof bm, &bm)) {
                w = bm.bmWidth;
                hh = bm.bmHeight;
            }
        }
        int x = rc.left, y = rc.top;
        if (style & SS_CENTERIMAGE) {
            x = (rc.right - w) / 2;
            y = (rc.bottom - hh) / 2;
        }
        DrawStateA(dc, NULL, NULL, (LPARAM)s->image, 0, x, y, w, hh,
                   (type == SS_ICON ? DST_ICON : DST_BITMAP) | (disabled ? DSS_DISABLED : 0));
        return;
    }
    if (type == SS_ENHMETAFILE)
        return;
    /* text */
    if (type != SS_SIMPLE || 1)
        FillRect(dc, &rc, br);
    char text[1024];
    int n = GetWindowTextA(h, text, sizeof text);
    HGDIOBJ of = SelectObject(dc, s->font ? s->font : GetStockObject(DEFAULT_GUI_FONT));
    UINT fmt = DT_EXPANDTABS;
    switch (type) {
    case SS_LEFT: fmt |= DT_LEFT | DT_WORDBREAK; break;
    case SS_CENTER: fmt |= DT_CENTER | DT_WORDBREAK; break;
    case SS_RIGHT: fmt |= DT_RIGHT | DT_WORDBREAK; break;
    case SS_SIMPLE: fmt |= DT_LEFT | DT_SINGLELINE; break;
    case SS_LEFTNOWORDWRAP: fmt |= DT_LEFT; break;
    default: fmt |= DT_LEFT | DT_WORDBREAK; break;
    }
    if (style & SS_NOPREFIX)
        fmt |= DT_NOPREFIX;
    if (style & SS_CENTERIMAGE)
        fmt = (fmt & ~DT_WORDBREAK) | DT_SINGLELINE | DT_VCENTER;
    switch (style & SS_ELLIPSISMASK) {
    case SS_ENDELLIPSIS: fmt |= DT_END_ELLIPSIS; break;
    case SS_PATHELLIPSIS: fmt |= DT_PATH_ELLIPSIS; break;
    case SS_WORDELLIPSIS: fmt |= DT_WORD_ELLIPSIS; break;
    }
    SetBkMode(dc, TRANSPARENT);
    if (disabled) {
        RECT sh = rc;
        OffsetRect(&sh, 1, 1);
        COLORREF o = SetTextColor(dc, GetSysColor(COLOR_3DHILIGHT));
        DrawTextA(dc, text, n, &sh, fmt);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        DrawTextA(dc, text, n, &rc, fmt);
        SetTextColor(dc, o);
    } else
        DrawTextA(dc, text, n, &rc, fmt);
    SelectObject(dc, of);
}

LRESULT WINAPI StaticWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    UINT type = style & SS_TYPEMASK;
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        stc_state(h);
        if (cs && (type == SS_ICON || type == SS_BITMAP)) {
            /* the "title" names the image; the window text stays empty */
            if (cs->lpszName)
                static_load_image(h, cs->lpszName);
            return TRUE;
        }
        if (style & SS_SUNKEN)
            SetWindowLongA(h, GWL_EXSTYLE, GetWindowLongA(h, GWL_EXSTYLE) | WS_EX_STATICEDGE);
        return DefWindowProcA(h, msg, wp, lp);
    }
    case WM_NCDESTROY: {
        STC *s = (STC *)GetWindowLongA(h, 0);
        if (s) {
            if (s->owned_image && s->image)
                DeleteObject(s->image);
            HeapFree(GetProcessHeap(), 0, s);
        }
        SetWindowLongA(h, 0, 0);
        break;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        paint_static(h, dc);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_static(h, (HDC)wp);
        return 0;
    case WM_NCHITTEST:
        return (style & SS_NOTIFY) ? HTCLIENT : HTTRANSPARENT;
    case WM_GETDLGCODE:
        return DLGC_STATIC;
    case WM_SETFONT:
        stc_state(h)->font = (HFONT)wp;
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)stc_state(h)->font;
    case WM_SETTEXT:
        if (type == SS_ICON || type == SS_BITMAP) {
            static_load_image(h, (const char *)lp);
            InvalidateRect(h, NULL, TRUE);
            return TRUE;
        }
        DefWindowProcA(h, msg, wp, lp);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case WM_ENABLE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (style & SS_NOTIFY) {
            HWND p = GetParent(h);
            if (p)
                SendMessageA(p, WM_COMMAND,
                             MAKEWPARAM(GetWindowLongA(h, GWL_ID), msg == WM_LBUTTONDOWN ? STN_CLICKED : STN_DBLCLK),
                             (LPARAM)h);
        }
        return 0;
    case STM_SETICON:
    case STM_SETIMAGE: {
        STC *s = stc_state(h);
        HANDLE o = s->image;
        s->image = (HANDLE)(msg == STM_SETICON ? wp : lp);
        s->owned_image = FALSE;
        InvalidateRect(h, NULL, TRUE);
        return (LRESULT)o;
    }
    case STM_GETICON:
    case STM_GETIMAGE:
        return (LRESULT)stc_state(h)->image;
    }
    return DefWindowProcA(h, msg, wp, lp);
}
