/* msctls_updown32: a pair of arrow buttons, usually glued to the side of a
 * buddy edit whose text it keeps in step (UDS_SETBUDDYINT). Holding a button
 * repeats with the acceleration table; the buddy's arrow keys step too. */
#include "cc.h"

typedef struct {
    int lower, upper, pos;
    int base;
    HWND buddy;
    WNDPROC buddy_orig;
    UDACCEL *accel;
    int naccel;
    int pressed;            /* 0 none, 1 up/right, 2 down/left */
    BOOL hot_inside;
    DWORD press_time;
    HWND notify;
} UPDOWN;

static const char udprop[] = "CC32UpDownBuddy";

static BOOL horz(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & UDS_HORZ) != 0; }

static void buddy_text(HWND h, UPDOWN *u)
{
    if (!u->buddy || !(GetWindowLongA(h, GWL_STYLE) & UDS_SETBUDDYINT))
        return;
    char buf[40];
    if (u->base == 16)
        wsprintfA(buf, "0x%04X", u->pos);
    else {
        char tmp[32];
        int n = u->pos < 0 ? -u->pos : u->pos, k = 0, digits = 0;
        BOOL sep = !(GetWindowLongA(h, GWL_STYLE) & UDS_NOTHOUSANDS);
        do {
            if (sep && digits && digits % 3 == 0)
                tmp[k++] = ',';
            tmp[k++] = '0' + n % 10;
            n /= 10;
            digits++;
        } while (n);
        int j = 0;
        if (u->pos < 0)
            buf[j++] = '-';
        while (k)
            buf[j++] = tmp[--k];
        buf[j] = 0;
    }
    SetWindowTextA(u->buddy, buf);
}

/* the buddy's text, if it holds a number, wins over the stored position */
static BOOL buddy_read(HWND h, UPDOWN *u)
{
    if (!u->buddy || !(GetWindowLongA(h, GWL_STYLE) & UDS_SETBUDDYINT))
        return TRUE;
    char buf[64];
    if (!GetWindowTextA(u->buddy, buf, sizeof buf))
        return FALSE;
    const char *s = buf;
    while (*s == ' ')
        s++;
    int neg = 0, v = 0, any = 0;
    if (u->base == 16) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
            s += 2;
        for (; *s; s++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
            if (d < 0)
                return FALSE;
            v = v * 16 + d;
            any = 1;
        }
    } else {
        if (*s == '-') {
            neg = 1;
            s++;
        }
        for (; *s; s++) {
            if (*s == ',')
                continue;
            if (*s < '0' || *s > '9')
                return FALSE;
            v = v * 10 + (*s - '0');
            any = 1;
        }
    }
    if (!any)
        return FALSE;
    v = neg ? -v : v;
    int lo = CC_MIN(u->lower, u->upper), hi = CC_MAX(u->lower, u->upper);
    if (v < lo || v > hi)
        return FALSE;
    u->pos = v;
    return TRUE;
}

static void step(HWND h, UPDOWN *u, int dir, int amount)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    buddy_read(h, u);
    int delta = amount * dir * (u->upper >= u->lower ? 1 : -1);
    NMUPDOWN nm;
    nm.iPos = u->pos;
    nm.iDelta = delta;
    if (cc_notify(h, u->notify, UDN_DELTAPOS, &nm.hdr))
        return;
    delta = nm.iDelta;
    int lo = CC_MIN(u->lower, u->upper), hi = CC_MAX(u->lower, u->upper);
    int np = u->pos + delta;
    if (np > hi)
        np = (style & UDS_WRAP) ? lo + (np - hi - 1) % (hi - lo + 1) : hi;
    if (np < lo)
        np = (style & UDS_WRAP) ? hi - (lo - np - 1) % (hi - lo + 1) : lo;
    if (np == u->pos && !(style & UDS_WRAP))
        return;
    u->pos = np;
    buddy_text(h, u);
    if (u->notify)
        SendMessageA(u->notify, horz(h) ? WM_HSCROLL : WM_VSCROLL, MAKEWPARAM(SB_THUMBPOSITION, u->pos), (LPARAM)h);
}

static int accel_amount(UPDOWN *u)
{
    DWORD secs = (GetTickCount() - u->press_time) / 1000;
    int inc = 1;
    for (int i = 0; i < u->naccel; i++)
        if (secs >= u->accel[i].nSec)
            inc = u->accel[i].nInc;
    return inc;
}

static void place_with_buddy(HWND h, UPDOWN *u)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    if (!u->buddy || !(style & (UDS_ALIGNLEFT | UDS_ALIGNRIGHT)))
        return;
    RECT br, mr;
    GetWindowRect(u->buddy, &br);
    GetWindowRect(h, &mr);
    HWND parent = GetParent(u->buddy);
    MapWindowPoints(NULL, parent, (POINT *)&br, 2);
    int w = mr.right - mr.left;
    if (w <= 0 || w > 40)
        w = 16;
    /* overlap the buddy's border by two pixels, as the original does */
    if (style & UDS_ALIGNRIGHT) {
        SetWindowPos(u->buddy, NULL, 0, 0, br.right - br.left - w + 2, br.bottom - br.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(h, NULL, br.right - w, br.top, w, br.bottom - br.top, SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        SetWindowPos(u->buddy, NULL, br.left + w - 2, br.top, br.right - br.left - w + 2, br.bottom - br.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(h, NULL, br.left, br.top, w, br.bottom - br.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static LRESULT CALLBACK buddy_proc(HWND b, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND ud = GetPropA(b, udprop);
    UPDOWN *u = ud ? CC_GETSTATE(ud) : NULL;
    WNDPROC orig = u ? u->buddy_orig : NULL;
    if (!orig)
        return DefWindowProcA(b, msg, wp, lp);
    if (msg == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN) && IsWindowEnabled(ud)) {
        step(ud, u, wp == VK_UP ? 1 : -1, 1);
        return 0;
    }
    if (msg == WM_KEYUP && (wp == VK_UP || wp == VK_DOWN)) {
        if (u->notify)
            SendMessageA(u->notify, horz(ud) ? WM_HSCROLL : WM_VSCROLL, MAKEWPARAM(SB_ENDSCROLL, u->pos), (LPARAM)ud);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongA(b, GWL_WNDPROC, (LONG)orig);
        RemovePropA(b, udprop);
        u->buddy_orig = NULL;
        u->buddy = NULL;
    }
    return CallWindowProcA(orig, b, msg, wp, lp);
}

static void unhook_buddy(UPDOWN *u)
{
    if (u->buddy && u->buddy_orig && IsWindow(u->buddy)) {
        if ((WNDPROC)GetWindowLongA(u->buddy, GWL_WNDPROC) == buddy_proc)
            SetWindowLongA(u->buddy, GWL_WNDPROC, (LONG)u->buddy_orig);
        RemovePropA(u->buddy, udprop);
    }
    u->buddy_orig = NULL;
}

static HWND set_buddy(HWND h, UPDOWN *u, HWND b)
{
    HWND old = u->buddy;
    unhook_buddy(u);
    u->buddy = b && IsWindow(b) ? b : NULL;
    if (!u->buddy)
        return old;
    if (GetWindowLongA(h, GWL_STYLE) & UDS_ARROWKEYS) {
        SetPropA(b, udprop, h);
        u->buddy_orig = (WNDPROC)SetWindowLongA(b, GWL_WNDPROC, (LONG)buddy_proc);
    }
    place_with_buddy(h, u);
    return old;
}

static void updown_rects(HWND h, RECT *up, RECT *down)
{
    RECT rc;
    GetClientRect(h, &rc);
    *up = *down = rc;
    if (horz(h)) {
        /* left arrow decrements, right increments */
        down->right = rc.right / 2;
        up->left = down->right;
    } else {
        up->bottom = rc.bottom / 2;
        down->top = up->bottom;
    }
}

static void updown_paint(HWND h, HDC dc, UPDOWN *u)
{
    RECT up, down;
    updown_rects(h, &up, &down);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BOOL dis = (style & WS_DISABLED) || (u->buddy && !IsWindowEnabled(u->buddy));
    BOOL hz = horz(h);
    int lo = CC_MIN(u->lower, u->upper), hi = CC_MAX(u->lower, u->upper);
    BOOL wrap = (style & UDS_WRAP) != 0;
    UINT fu = (hz ? DFCS_SCROLLRIGHT : DFCS_SCROLLUP) | (u->pressed == 1 && u->hot_inside ? DFCS_PUSHED : 0);
    UINT fd = (hz ? DFCS_SCROLLLEFT : DFCS_SCROLLDOWN) | (u->pressed == 2 && u->hot_inside ? DFCS_PUSHED : 0);
    if (dis || lo == hi) {
        fu |= DFCS_INACTIVE;
        fd |= DFCS_INACTIVE;
    } else if (!wrap) {
        int top = u->upper >= u->lower ? hi : lo;
        if (u->pos == top)
            fu |= DFCS_INACTIVE;
        if (u->pos == (top == hi ? lo : hi))
            fd |= DFCS_INACTIVE;
    }
    DrawFrameControl(dc, &up, DFC_SCROLL, fu);
    DrawFrameControl(dc, &down, DFC_SCROLL, fd);
}

static LRESULT CALLBACK updown_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    UPDOWN *u = CC_GETSTATE(h);
    if (!u && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE: {
        u = CC_ALLOC(sizeof *u);
        if (!u)
            return FALSE;
        static const UDACCEL def[] = { { 0, 1 }, { 2, 5 }, { 5, 20 } };
        u->lower = 100;
        u->upper = 0;
        u->base = 10;
        u->naccel = 3;
        u->accel = CC_ALLOC(sizeof def);
        if (u->accel)
            memcpy(u->accel, def, sizeof def);
        else
            u->naccel = 0;
        u->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        CC_SETSTATE(h, u);
        SetWindowLongA(h, GWL_EXSTYLE, GetWindowLongA(h, GWL_EXSTYLE) & ~WS_EX_CLIENTEDGE);
        break;
    }
    case WM_CREATE:
        if (GetWindowLongA(h, GWL_STYLE) & UDS_AUTOBUDDY)
            set_buddy(h, u, GetWindow(h, GW_HWNDPREV));
        return 0;
    case WM_NCDESTROY:
        unhook_buddy(u);
        CC_FREE(u->accel);
        CC_FREE(u);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        updown_paint(h, dc, u);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_ENABLE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        RECT up, down;
        updown_rects(h, &up, &down);
        if (u->buddy && GetFocus() != u->buddy && (GetWindowLongA(u->buddy, GWL_STYLE) & WS_TABSTOP))
            SetFocus(u->buddy);
        u->pressed = PtInRect(&up, pt) ? 1 : PtInRect(&down, pt) ? 2 : 0;
        if (!u->pressed)
            return 0;
        u->hot_inside = TRUE;
        u->press_time = GetTickCount();
        SetCapture(h);
        step(h, u, u->pressed == 1 ? 1 : -1, 1);
        InvalidateRect(h, NULL, FALSE);
        SetTimer(h, 1, 500, NULL);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (u->pressed) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            RECT up, down;
            updown_rects(h, &up, &down);
            BOOL in = PtInRect(u->pressed == 1 ? &up : &down, pt);
            if (in != u->hot_inside) {
                u->hot_inside = in;
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case WM_TIMER:
        if (wp == 1 && u->pressed) {
            SetTimer(h, 1, 100, NULL);
            if (u->hot_inside) {
                step(h, u, u->pressed == 1 ? 1 : -1, accel_amount(u));
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (u->pressed) {
            u->pressed = 0;
            KillTimer(h, 1);
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            InvalidateRect(h, NULL, FALSE);
            if (u->notify)
                SendMessageA(u->notify, horz(h) ? WM_HSCROLL : WM_VSCROLL, MAKEWPARAM(SB_ENDSCROLL, u->pos), (LPARAM)h);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_UP || wp == VK_DOWN || wp == VK_LEFT || wp == VK_RIGHT) {
            step(h, u, (wp == VK_UP || wp == VK_RIGHT) ? 1 : -1, 1);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case UDM_SETRANGE:
        u->upper = (short)LOWORD(lp);
        u->lower = (short)HIWORD(lp);
        goto clamp;
    case UDM_SETRANGE32:
        u->lower = (int)wp;
        u->upper = (int)lp;
    clamp: {
        int lo = CC_MIN(u->lower, u->upper), hi = CC_MAX(u->lower, u->upper);
        if (u->pos < lo)
            u->pos = lo;
        if (u->pos > hi)
            u->pos = hi;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case UDM_GETRANGE:
        return MAKELONG(u->upper, u->lower);
    case UDM_GETRANGE32:
        if (wp)
            *(int *)wp = u->lower;
        if (lp)
            *(int *)lp = u->upper;
        return 0;
    case UDM_SETPOS: {
        int old = u->pos;
        int lo = CC_MIN(u->lower, u->upper), hi = CC_MAX(u->lower, u->upper);
        int np = (short)LOWORD(lp);
        u->pos = np < lo ? lo : np > hi ? hi : np;
        buddy_text(h, u);
        InvalidateRect(h, NULL, FALSE);
        return old;
    }
    case UDM_GETPOS: {
        BOOL ok = buddy_read(h, u);
        return MAKELONG(u->pos, ok ? 0 : 1);
    }
    case UDM_SETBUDDY: {
        HWND old = set_buddy(h, u, (HWND)wp);
        buddy_text(h, u);
        /* the buddy was resized and given new text: repaint it frame and all */
        if (u->buddy)
            RedrawWindow(u->buddy, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ERASE);
        return (LRESULT)old;
    }
    case UDM_GETBUDDY:
        return (LRESULT)u->buddy;
    case UDM_SETACCEL: {
        if (!wp || !lp)
            return FALSE;
        UDACCEL *a = CC_ALLOC(wp * sizeof(UDACCEL));
        if (!a)
            return FALSE;
        memcpy(a, (void *)lp, wp * sizeof(UDACCEL));
        CC_FREE(u->accel);
        u->accel = a;
        u->naccel = (int)wp;
        return TRUE;
    }
    case UDM_GETACCEL:
        if (lp && wp)
            memcpy((void *)lp, u->accel, CC_MIN((int)wp, u->naccel) * sizeof(UDACCEL));
        return u->naccel;
    case UDM_SETBASE: {
        if (wp != 10 && wp != 16)
            return 0;
        int o = u->base;
        u->base = (int)wp;
        buddy_text(h, u);
        return o;
    }
    case UDM_GETBASE:
        return u->base;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void updown_register(void) { cc_register(UPDOWN_CLASSA, updown_proc, CS_DBLCLKS, NULL, NULL, 0); }
