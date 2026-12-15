/* msctls_statusbar32 and DrawStatusText: a bar along the bottom (or top) of
 * its parent, split into sunken parts, each with left/centred/right text
 * separated by tabs, an optional icon, owner-drawn parts, a simple
 * single-part mode (menu help) and a size grip. */
#include "cc.h"

#define MAXPARTS 256
#define SIMPLE_ID 255

typedef struct {
    int right;
    char *text;             /* or owner-draw data */
    UINT flags;             /* SBT_* */
    HICON icon;
} PART;

typedef struct {
    int nparts;
    PART parts[MAXPARTS];
    PART simple;
    BOOL is_simple;
    HFONT font;
    int minheight;
    COLORREF bk;
    HWND notify;
    BOOL unicode;
} STATUS;

#define HBORDER 0
#define VBORDER 2
#define GAP     2

static void draw_part_text(HDC dc, const char *text, RECT *r)
{
    if (!text || !*text)
        return;
    /* up to three tab-separated pieces: left, centred, right */
    const char *piece[3] = { text, NULL, NULL };
    int len[3] = { 0, 0, 0 };
    int k = 0;
    const char *p = text;
    for (; *p; p++)
        if (*p == '\t' && k < 2)
            piece[++k] = p + 1;
    for (int i = 0; i <= k; i++) {
        const char *e = piece[i];
        while (*e && *e != '\t')
            e++;
        len[i] = (int)(e - piece[i]);
    }
    static const UINT align[3] = { DT_LEFT, DT_CENTER, DT_RIGHT };
    int mode = SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i <= k; i++)
        if (len[i])
            DrawTextA(dc, piece[i], len[i], r, align[i] | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SetBkMode(dc, mode);
}

static void status_draw(HDC dc, const RECT *lprc, const char *text, UINT flags, HICON icon)
{
    RECT r = *lprc;
    if (!(flags & SBT_NOBORDERS))
        DrawEdge(dc, &r, (flags & SBT_POPOUT) ? BDR_RAISEDINNER : BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    r.left += 3;
    r.right -= 2;
    if (icon) {
        int s = CC_MIN(16, r.bottom - r.top);
        DrawIconEx(dc, r.left, r.top + (r.bottom - r.top - s) / 2, icon, s, s, 0, NULL, DI_NORMAL);
        r.left += s + 2;
    }
    COLORREF o = SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    draw_part_text(dc, text, &r);
    SetTextColor(dc, o);
}

void WINAPI DrawStatusTextA(HDC dc, LPCRECT r, LPCSTR text, UINT flags)
{
    if (dc && r)
        status_draw(dc, r, text, flags, NULL);
}

void WINAPI DrawStatusTextW(HDC dc, LPCRECT r, LPCWSTR text, UINT flags)
{
    char *a = cc_strdup_w(text);
    DrawStatusTextA(dc, r, a, flags);
    CC_FREE(a);
}

static BOOL has_grip(HWND h)
{
    if (!(GetWindowLongA(h, GWL_STYLE) & SBARS_SIZEGRIP))
        return FALSE;
    HWND p = GetParent(h);
    return !p || !IsZoomed(p);
}

static int grip_size(HWND h)
{
    RECT rc;
    GetClientRect(h, &rc);
    return CC_MIN(GetSystemMetrics(SM_CXVSCROLL), rc.bottom);
}

static void part_rect(HWND h, STATUS *s, int i, RECT *r)
{
    RECT rc;
    GetClientRect(h, &rc);
    r->top = rc.top + VBORDER;
    r->bottom = rc.bottom;
    if (s->is_simple || i == SIMPLE_ID) {
        r->left = rc.left;
        r->right = rc.right;
        return;
    }
    r->left = i == 0 ? rc.left + HBORDER : s->parts[i - 1].right + GAP;
    int right = s->parts[i].right;
    if (right < 0 || right > rc.right)
        right = rc.right;
    if (has_grip(h) && right > rc.right - grip_size(h))
        right = rc.right - grip_size(h);
    r->right = right;
    if (i > 0 && r->left > r->right)
        r->left = r->right;
}

static int bar_height(HWND h, STATUS *s)
{
    int th = cc_font_height(h, s->font);
    int ht = CC_MAX(th, s->minheight) + 2 * VBORDER + 3;
    if (ht < 18)
        ht = 18;
    return ht;
}

static void reposition(HWND h, STATUS *s)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    HWND p = GetParent(h);
    if (!p || (style & CCS_NOPARENTALIGN) || (style & CCS_NORESIZE) == CCS_NORESIZE)
        return;
    RECT pr;
    GetClientRect(p, &pr);
    int ht = bar_height(h, s);
    int y = (style & CCS_TOP) == CCS_TOP ? 0 : pr.bottom - ht;
    SetWindowPos(h, NULL, 0, y, pr.right, ht, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void status_paint(HWND h, HDC dc, STATUS *s)
{
    RECT rc;
    GetClientRect(h, &rc);
    if (s->bk == CLR_DEFAULT)
        cc_fill_sys(dc, &rc, COLOR_3DFACE);
    else
        cc_fill(dc, &rc, s->bk);
    HGDIOBJ of = SelectObject(dc, s->font ? s->font : cc_gui_font());
    int n = s->is_simple ? 1 : s->nparts;
    for (int i = 0; i < n; i++) {
        PART *p = s->is_simple ? &s->simple : &s->parts[i];
        RECT r;
        part_rect(h, s, s->is_simple ? SIMPLE_ID : i, &r);
        if (r.right <= r.left && i)
            continue;
        if ((p->flags & SBT_OWNERDRAW) && !s->is_simple) {
            RECT in = r;
            if (!(p->flags & SBT_NOBORDERS))
                DrawEdge(dc, &in, (p->flags & SBT_POPOUT) ? BDR_RAISEDINNER : BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
            DRAWITEMSTRUCT di;
            memset(&di, 0, sizeof di);
            di.CtlID = GetWindowLongA(h, GWL_ID);
            di.itemID = i;
            di.itemAction = ODA_DRAWENTIRE;
            di.hwndItem = h;
            di.hDC = dc;
            di.rcItem = in;
            di.itemData = (ULONG_PTR)p->text;
            SendMessageA(s->notify, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        } else
            status_draw(dc, &r, CC_ISCALLBACK(p->text) ? NULL : p->text, p->flags, p->icon);
    }
    if (has_grip(h)) {
        RECT g = rc;
        g.left = g.right - grip_size(h);
        g.top = g.bottom - grip_size(h);
        DrawFrameControl(dc, &g, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
    }
    SelectObject(dc, of);
}

static void set_text(HWND h, STATUS *s, int part, UINT flags, const char *text)
{
    PART *p = part == SIMPLE_ID ? &s->simple : (part >= 0 && part < s->nparts ? &s->parts[part] : NULL);
    if (!p)
        return;
    if (!(p->flags & SBT_OWNERDRAW))
        CC_FREE(p->text);
    p->text = (flags & SBT_OWNERDRAW) ? (char *)text : cc_strdup(text ? text : "");
    p->flags = flags;
    RECT r;
    part_rect(h, s, part, &r);
    InvalidateRect(h, &r, TRUE);
}

static LRESULT get_text(STATUS *s, int part, char *buf, BOOL w)
{
    PART *p = part == SIMPLE_ID ? &s->simple : (part >= 0 && part < s->nparts ? &s->parts[part] : NULL);
    if (!p)
        return 0;
    if (p->flags & SBT_OWNERDRAW)
        return (LRESULT)p->text;
    const char *t = p->text ? p->text : "";
    int len = lstrlenA(t);
    if (buf) {
        if (w)
            MultiByteToWideChar(CP_ACP, 0, t, -1, (WCHAR *)buf, len + 1);
        else
            lstrcpyA(buf, t);
    }
    return MAKELONG(len, p->flags & 0xFF00);
}

static void mouse_notify(HWND h, STATUS *s, UINT code)
{
    NMHDR nm;
    cc_notify(h, s->notify, code, &nm);
}

static LRESULT CALLBACK status_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    STATUS *s = CC_GETSTATE(h);
    if (!s && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        s = CC_ALLOC(sizeof *s);
        if (!s)
            return FALSE;
        s->nparts = 1;
        s->parts[0].right = -1;
        s->bk = CLR_DEFAULT;
        s->notify = cs->hwndParent;
        CC_SETSTATE(h, s);
        /* the grip needs the class cursor left alone; the text is part 0 */
        s->parts[0].text = cc_strdup(IsWindowUnicode(h) && cs->lpszName ? "" : (cs->lpszName ? cs->lpszName : ""));
        if (IsWindowUnicode(h) && cs->lpszName) {
            CC_FREE(s->parts[0].text);
            s->parts[0].text = cc_strdup_w((const WCHAR *)cs->lpszName);
        }
        s->simple.text = cc_strdup("");
        break;
    }
    case WM_CREATE:
        reposition(h, s);
        return 0;
    case WM_NCDESTROY:
        for (int i = 0; i < s->nparts; i++)
            if (!(s->parts[i].flags & SBT_OWNERDRAW))
                CC_FREE(s->parts[i].text);
        CC_FREE(s->simple.text);
        CC_FREE(s);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        status_paint(h, dc, s);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        reposition(h, s);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_SETFONT:
        s->font = (HFONT)wp;
        reposition(h, s);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)s->font;
    case WM_SETTEXT:
        set_text(h, s, 0, s->nparts ? s->parts[0].flags & ~SBT_OWNERDRAW : 0, (const char *)lp);
        return TRUE;
    case WM_GETTEXTLENGTH:
        return LOWORD(get_text(s, 0, NULL, FALSE));
    case WM_GETTEXT: {
        const char *t = s->parts[0].text && !(s->parts[0].flags & SBT_OWNERDRAW) ? s->parts[0].text : "";
        if (!wp)
            return 0;
        lstrcpynA((char *)lp, t, (int)wp);
        return lstrlenA((char *)lp);
    }
    case WM_NCHITTEST:
        if (has_grip(h)) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(h, &pt);
            RECT rc;
            GetClientRect(h, &rc);
            if (pt.x >= rc.right - grip_size(h) && pt.y >= rc.bottom - grip_size(h))
                return (GetWindowLongA(GetParent(h), GWL_STYLE) & WS_THICKFRAME) ? HTBOTTOMRIGHT : HTCLIENT;
        }
        break;
    case WM_NCLBUTTONDOWN:
        if (wp == HTBOTTOMRIGHT) {
            /* resize the parent from the grip */
            return SendMessageA(GetParent(h), WM_NCLBUTTONDOWN, HTBOTTOMRIGHT, lp);
        }
        break;
    case WM_LBUTTONUP:
        mouse_notify(h, s, NM_CLICK);
        return 0;
    case WM_LBUTTONDBLCLK:
        mouse_notify(h, s, NM_DBLCLK);
        return 0;
    case WM_RBUTTONUP:
        mouse_notify(h, s, NM_RCLICK);
        return 0;
    case WM_RBUTTONDBLCLK:
        mouse_notify(h, s, NM_RDBLCLK);
        return 0;
    case SB_SETPARTS: {
        int n = (int)wp;
        if (n < 1 || n > MAXPARTS || !lp)
            return FALSE;
        for (int i = n; i < s->nparts; i++)
            if (!(s->parts[i].flags & SBT_OWNERDRAW))
                CC_FREE(s->parts[i].text);
        for (int i = s->nparts; i < n; i++) {
            memset(&s->parts[i], 0, sizeof s->parts[i]);
            s->parts[i].text = cc_strdup("");
        }
        s->nparts = n;
        for (int i = 0; i < n; i++)
            s->parts[i].right = ((const int *)lp)[i];
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    case SB_GETPARTS: {
        if (lp)
            for (int i = 0; i < (int)wp && i < s->nparts; i++)
                ((int *)lp)[i] = s->parts[i].right;
        return s->nparts;
    }
    case SB_SETTEXTA:
        set_text(h, s, LOWORD(wp) & 0xFF, wp & 0xFF00, (const char *)lp);
        return TRUE;
    case SB_SETTEXTW: {
        if (wp & SBT_OWNERDRAW) {
            set_text(h, s, LOWORD(wp) & 0xFF, wp & 0xFF00, (const char *)lp);
            return TRUE;
        }
        char *a = cc_strdup_w((const WCHAR *)lp);
        set_text(h, s, LOWORD(wp) & 0xFF, wp & 0xFF00, a);
        CC_FREE(a);
        return TRUE;
    }
    case SB_GETTEXTA:
        return get_text(s, (int)wp, (char *)lp, FALSE);
    case SB_GETTEXTW:
        return get_text(s, (int)wp, (char *)lp, TRUE);
    case SB_GETTEXTLENGTHA:
    case SB_GETTEXTLENGTHW:
        return get_text(s, (int)wp, NULL, FALSE);
    case SB_SETMINHEIGHT:
        s->minheight = (int)wp;
        reposition(h, s);
        return TRUE;
    case SB_SIMPLE:
        if (s->is_simple != (wp != 0)) {
            s->is_simple = wp != 0;
            InvalidateRect(h, NULL, TRUE);
            NMHDR nm;
            cc_notify(h, s->notify, SBN_SIMPLEMODECHANGE, &nm);
        }
        return 0;
    case SB_ISSIMPLE:
        return s->is_simple;
    case SB_GETBORDERS:
        if (lp) {
            ((int *)lp)[0] = HBORDER;
            ((int *)lp)[1] = VBORDER;
            ((int *)lp)[2] = GAP;
        }
        return TRUE;
    case SB_GETRECT:
        if (!lp || (int)wp < 0 || (int)wp >= s->nparts)
            return FALSE;
        part_rect(h, s, (int)wp, (RECT *)lp);
        return TRUE;
    case SB_SETICON:
        if ((int)wp == -1)
            s->simple.icon = (HICON)lp;
        else if ((int)wp >= 0 && (int)wp < s->nparts)
            s->parts[wp].icon = (HICON)lp;
        else
            return FALSE;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case SB_GETICON:
        if ((int)wp == -1)
            return (LRESULT)s->simple.icon;
        return (int)wp >= 0 && (int)wp < s->nparts ? (LRESULT)s->parts[wp].icon : 0;
    case SB_SETBKCOLOR: {
        COLORREF o = s->bk;
        s->bk = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case SB_SETTIPTEXTA:
    case SB_SETTIPTEXTW:
    case SB_GETTIPTEXTA:
    case SB_GETTIPTEXTW:
        return 0;
    case CCM_SETUNICODEFORMAT: {
        BOOL o = s->unicode;
        s->unicode = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return s->unicode;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void status_register(void)
{
    cc_register(STATUSCLASSNAMEA, status_proc, CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW, NULL, NULL, 0);
}
