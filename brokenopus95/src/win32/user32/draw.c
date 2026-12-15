/* Drawing helpers of USER: rectangles, 3-D edges, frame controls (buttons,
 * check boxes, caption and scroll glyphs), DrawText, tabbed text, DrawState
 * and GrayString; plus wsprintf and the character-class functions. */
#include "user.h"

/* ------------------------------------------------------------------ rectangles */
BOOL WINAPI SetRect(LPRECT r, int l, int t, int rr, int b)
{
    if (!r)
        return FALSE;
    r->left = l;
    r->top = t;
    r->right = rr;
    r->bottom = b;
    return TRUE;
}
BOOL WINAPI SetRectEmpty(LPRECT r)
{
    if (!r)
        return FALSE;
    r->left = r->top = r->right = r->bottom = 0;
    return TRUE;
}
BOOL WINAPI CopyRect(LPRECT d, const RECT *s)
{
    if (!d || !s)
        return FALSE;
    *d = *s;
    return TRUE;
}
BOOL WINAPI IsRectEmpty(const RECT *r) { return !r || r->left >= r->right || r->top >= r->bottom; }
BOOL WINAPI InflateRect(LPRECT r, int dx, int dy)
{
    if (!r)
        return FALSE;
    r->left -= dx;
    r->right += dx;
    r->top -= dy;
    r->bottom += dy;
    return TRUE;
}
BOOL WINAPI OffsetRect(LPRECT r, int dx, int dy)
{
    if (!r)
        return FALSE;
    r->left += dx;
    r->right += dx;
    r->top += dy;
    r->bottom += dy;
    return TRUE;
}
BOOL WINAPI IntersectRect(LPRECT d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b)
        return FALSE;
    RECT t;
    t.left = imax(a->left, b->left);
    t.top = imax(a->top, b->top);
    t.right = imin(a->right, b->right);
    t.bottom = imin(a->bottom, b->bottom);
    if (t.left >= t.right || t.top >= t.bottom) {
        SetRectEmpty(d);
        return FALSE;
    }
    *d = t;
    return TRUE;
}
BOOL WINAPI UnionRect(LPRECT d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b)
        return FALSE;
    if (IsRectEmpty(a)) {
        if (IsRectEmpty(b)) {
            SetRectEmpty(d);
            return FALSE;
        }
        *d = *b;
        return TRUE;
    }
    if (IsRectEmpty(b)) {
        *d = *a;
        return TRUE;
    }
    RECT t = { imin(a->left, b->left), imin(a->top, b->top), imax(a->right, b->right), imax(a->bottom, b->bottom) };
    *d = t;
    return TRUE;
}
BOOL WINAPI SubtractRect(LPRECT d, const RECT *a, const RECT *b)
{
    if (!d || !a || !b)
        return FALSE;
    RECT i;
    if (!IntersectRect(&i, a, b)) {
        *d = *a;
        return !IsRectEmpty(a);
    }
    RECT r = *a;
    if (i.top == r.top && i.bottom == r.bottom) {
        if (i.left == r.left)
            r.left = i.right;
        else if (i.right == r.right)
            r.right = i.left;
    } else if (i.left == r.left && i.right == r.right) {
        if (i.top == r.top)
            r.top = i.bottom;
        else if (i.bottom == r.bottom)
            r.bottom = i.top;
    }
    *d = r;
    if (IsRectEmpty(&r)) {
        SetRectEmpty(d);
        return FALSE;
    }
    return TRUE;
}
BOOL WINAPI EqualRect(const RECT *a, const RECT *b)
{
    if (!a || !b)
        return FALSE;
    return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom;
}
BOOL WINAPI PtInRect(const RECT *r, POINT p)
{
    return r && p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom;
}

/* ------------------------------------------------------------------ fills */
static HBRUSH real_brush(HBRUSH b)
{
    if ((ULONG_PTR)b > 0 && (ULONG_PTR)b <= COLOR_GRADIENTINACTIVECAPTION + 1)
        return GetSysColorBrush((int)(ULONG_PTR)b - 1);
    return b;
}

int WINAPI FillRect(HDC dc, const RECT *r, HBRUSH b)
{
    if (!r)
        return 0;
    HGDIOBJ o = SelectObject(dc, real_brush(b));
    PatBlt(dc, r->left, r->top, r->right - r->left, r->bottom - r->top, PATCOPY);
    SelectObject(dc, o);
    return 1;
}

int WINAPI FrameRect(HDC dc, const RECT *r, HBRUSH b)
{
    if (!r || r->right <= r->left || r->bottom <= r->top)
        return 0;
    HGDIOBJ o = SelectObject(dc, real_brush(b));
    int w = r->right - r->left, h = r->bottom - r->top;
    PatBlt(dc, r->left, r->top, w, 1, PATCOPY);
    PatBlt(dc, r->left, r->bottom - 1, w, 1, PATCOPY);
    PatBlt(dc, r->left, r->top, 1, h, PATCOPY);
    PatBlt(dc, r->right - 1, r->top, 1, h, PATCOPY);
    SelectObject(dc, o);
    return 1;
}

BOOL WINAPI InvertRect(HDC dc, const RECT *r)
{
    if (!r)
        return FALSE;
    return PatBlt(dc, r->left, r->top, r->right - r->left, r->bottom - r->top, DSTINVERT);
}

BOOL WINAPI DrawFocusRect(HDC dc, const RECT *r)
{
    if (!r)
        return FALSE;
    /* dotted XOR rectangle: every other pixel */
    static const WORD dots[8] = { 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA };
    HBITMAP bm = CreateBitmap(8, 8, 1, 1, dots);
    HBRUSH b = CreatePatternBrush(bm);
    HGDIOBJ o = SelectObject(dc, b);
    COLORREF otext = SetTextColor(dc, RGB(0, 0, 0)), obk = SetBkColor(dc, RGB(255, 255, 255));
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w > 0 && h > 0) {
        PatBlt(dc, r->left, r->top, w, 1, PATINVERT);
        if (h > 1)
            PatBlt(dc, r->left, r->bottom - 1, w, 1, PATINVERT);
        if (h > 2) {
            PatBlt(dc, r->left, r->top + 1, 1, h - 2, PATINVERT);
            if (w > 1)
                PatBlt(dc, r->right - 1, r->top + 1, 1, h - 2, PATINVERT);
        }
    }
    SetTextColor(dc, otext);
    SetBkColor(dc, obk);
    SelectObject(dc, o);
    DeleteObject(b);
    DeleteObject(bm);
    return TRUE;
}

void fill_rect_color(HDC dc, const RECT *r, COLORREF c)
{
    COLORREF o = SetBkColor(dc, c);
    ExtTextOutA(dc, 0, 0, ETO_OPAQUE, r, NULL, 0, NULL);
    SetBkColor(dc, o);
}

void fill_rect_sys(HDC dc, const RECT *r, int idx) { fill_rect_color(dc, r, GetSysColor(idx)); }

static void hline(HDC dc, int x0, int x1, int y, COLORREF c)
{
    if (x1 <= x0)
        return;
    RECT r = { x0, y, x1, y + 1 };
    fill_rect_color(dc, &r, c);
}

static void vline(HDC dc, int x, int y0, int y1, COLORREF c)
{
    if (y1 <= y0)
        return;
    RECT r = { x, y0, x + 1, y1 };
    fill_rect_color(dc, &r, c);
}

/* ------------------------------------------------------------------ DrawEdge */
static void edge_ring(HDC dc, RECT *r, UINT flags, COLORREF tl, COLORREF br)
{
    if (flags & BF_TOP)
        hline(dc, r->left, r->right - 1, r->top, tl);
    if (flags & BF_LEFT)
        vline(dc, r->left, r->top, r->bottom - 1, tl);
    if (flags & BF_BOTTOM)
        hline(dc, r->left, r->right, r->bottom - 1, br);
    if (flags & BF_RIGHT)
        vline(dc, r->right - 1, r->top, r->bottom, br);
    if (flags & BF_TOP)
        r->top++;
    if (flags & BF_LEFT)
        r->left++;
    if (flags & BF_BOTTOM)
        r->bottom--;
    if (flags & BF_RIGHT)
        r->right--;
}

BOOL WINAPI DrawEdge(HDC dc, LPRECT rc, UINT edge, UINT flags)
{
    if (!rc)
        return FALSE;
    RECT r = *rc;
    COLORREF light = GetSysColor(COLOR_3DLIGHT), hi = GetSysColor(COLOR_3DHILIGHT), sh = GetSysColor(COLOR_3DSHADOW),
             dk = GetSysColor(COLOR_3DDKSHADOW), face = GetSysColor(COLOR_3DFACE);
    if (flags & BF_DIAGONAL) {
        /* a single diagonal line in the edge colour */
        COLORREF c = (edge & (BDR_RAISEDOUTER | BDR_RAISEDINNER)) ? hi : sh;
        HPEN p = CreatePen(PS_SOLID, 1, c);
        HGDIOBJ o = SelectObject(dc, p);
        int x0 = r.left, y0 = r.bottom - 1, x1 = r.right - 1, y1 = r.top;
        if ((flags & BF_DIAGONAL_ENDTOPLEFT) == BF_DIAGONAL_ENDTOPLEFT) {
            x0 = r.right - 1;
            y0 = r.bottom - 1;
            x1 = r.left;
            y1 = r.top;
        } else if ((flags & BF_DIAGONAL_ENDBOTTOMRIGHT) == BF_DIAGONAL_ENDBOTTOMRIGHT) {
            x0 = r.left;
            y0 = r.top;
            x1 = r.right - 1;
            y1 = r.bottom - 1;
        }
        MoveToEx(dc, x0, y0, NULL);
        LineTo(dc, x1, y1);
        SelectObject(dc, o);
        DeleteObject(p);
        return TRUE;
    }
    if (flags & BF_MONO) {
        COLORREF f = GetSysColor(COLOR_WINDOWFRAME);
        if (edge & (BDR_RAISEDOUTER | BDR_SUNKENOUTER))
            edge_ring(dc, &r, flags, f, f);
        if (edge & (BDR_RAISEDINNER | BDR_SUNKENINNER))
            edge_ring(dc, &r, flags, GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOW));
    } else if (flags & BF_FLAT) {
        if (edge & (BDR_RAISEDOUTER | BDR_SUNKENOUTER))
            edge_ring(dc, &r, flags, sh, sh);
        if (edge & (BDR_RAISEDINNER | BDR_SUNKENINNER))
            edge_ring(dc, &r, flags, face, face);
    } else {
        BOOL soft = (flags & BF_SOFT) != 0;
        if (edge & BDR_RAISEDOUTER)
            edge_ring(dc, &r, flags, soft ? hi : light, dk);
        else if (edge & BDR_SUNKENOUTER)
            edge_ring(dc, &r, flags, soft ? dk : sh, hi);
        if (edge & BDR_RAISEDINNER)
            edge_ring(dc, &r, flags, soft ? light : hi, sh);
        else if (edge & BDR_SUNKENINNER)
            edge_ring(dc, &r, flags, soft ? sh : dk, light);
    }
    if ((flags & BF_MIDDLE) && r.right > r.left && r.bottom > r.top)
        fill_rect_color(dc, &r, (flags & BF_MONO) ? GetSysColor(COLOR_WINDOW) : face);
    if (flags & BF_ADJUST)
        *rc = r;
    return TRUE;
}

void draw_3d_rect(HDC dc, const RECT *r, COLORREF tl, COLORREF br)
{
    RECT t = *r;
    edge_ring(dc, &t, BF_RECT, tl, br);
}

void draw_edge_raised(HDC dc, RECT *r, BOOL outer) { DrawEdge(dc, r, outer ? EDGE_RAISED : BDR_RAISEDINNER, BF_RECT | BF_ADJUST); }

/* ------------------------------------------------------------------ glyphs */
/* a filled triangle pointing in 'dir' (0 up, 1 down, 2 left, 3 right) centred in r */
static void triangle(HDC dc, const RECT *r, int dir, COLORREF c, int dx, int dy)
{
    int w = r->right - r->left, h = r->bottom - r->top;
    int n = imin(w, h) / 4 + 1;     /* half base */
    if (n < 2)
        n = 2;
    if (n > 8)
        n = 8;
    int cx = r->left + w / 2 + dx, cy = r->top + h / 2 + dy;
    for (int i = 0; i < n; i++) {
        int len = 2 * (n - i) - 1;
        switch (dir) {
        case 0: hline(dc, cx - (n - i - 1), cx - (n - i - 1) + len, cy + n / 2 - i, c); break;
        case 1: hline(dc, cx - (n - i - 1), cx - (n - i - 1) + len, cy - n / 2 + i, c); break;
        case 2: vline(dc, cx + n / 2 - i, cy - (n - i - 1), cy - (n - i - 1) + len, c); break;
        case 3: vline(dc, cx - n / 2 + i, cy - (n - i - 1), cy - (n - i - 1) + len, c); break;
        }
    }
}

void draw_arrow(HDC dc, const RECT *r, int dir, BOOL disabled)
{
    if (disabled) {
        triangle(dc, r, dir, GetSysColor(COLOR_3DHILIGHT), 1, 1);
        triangle(dc, r, dir, GetSysColor(COLOR_3DSHADOW), 0, 0);
    } else
        triangle(dc, r, dir, GetSysColor(COLOR_BTNTEXT), 0, 0);
}

/* a 7x7 check mark */
static void check_mark(HDC dc, int x, int y, COLORREF c)
{
    static const BYTE rows[7] = { 0x02, 0x06, 0x8E, 0xDC, 0xF8, 0x70, 0x20 };
    for (int j = 0; j < 7; j++)
        for (int i = 0; i < 7; i++)
            if (rows[j] & (0x40 >> i))
                SetPixelV(dc, x + i, y + j, c);
}

static void glyph_x(HDC dc, const RECT *r, COLORREF c, int dx)
{
    int w = r->right - r->left, h = r->bottom - r->top;
    int s = imin(w, h) - 6;
    if (s < 4)
        s = 4;
    int x = r->left + (w - s) / 2 + dx, y = r->top + (h - s) / 2 + dx;
    for (int i = 0; i < s; i++) {
        RECT a = { x + i, y + i, x + i + 2, y + i + 1 };
        fill_rect_color(dc, &a, c);
        RECT b = { x + s - 2 - i, y + i, x + s - i, y + i + 1 };
        fill_rect_color(dc, &b, c);
    }
}

static void caption_glyph(HDC dc, const RECT *r, UINT type, COLORREF c, int d)
{
    int w = r->right - r->left, h = r->bottom - r->top;
    switch (type) {
    case DFCS_CAPTIONCLOSE:
        glyph_x(dc, r, c, d);
        break;
    case DFCS_CAPTIONMIN: {
        RECT b = { r->left + w / 4 + d, r->bottom - h / 4 - 2 + d, r->left + w / 4 + imax(6, w / 2 - 1) + d,
                   r->bottom - h / 4 + d };
        fill_rect_color(dc, &b, c);
        break;
    }
    case DFCS_CAPTIONMAX: {
        int s = imin(w, h) - 5;
        int x = r->left + (w - s) / 2 + d, y = r->top + (h - s) / 2 + d - 1;
        RECT t = { x, y, x + s, y + 2 };
        fill_rect_color(dc, &t, c);
        vline(dc, x, y, y + s, c);
        vline(dc, x + s - 1, y, y + s, c);
        hline(dc, x, x + s, y + s - 1, c);
        break;
    }
    case DFCS_CAPTIONRESTORE: {
        int s = imin(w, h) - 7;
        int x = r->left + (w - s) / 2 + d, y = r->top + (h - s) / 2 + d - 1;
        /* back window */
        RECT t = { x + 2, y - 1, x + s + 2, y + 1 };
        fill_rect_color(dc, &t, c);
        vline(dc, x + s + 1, y - 1, y + s - 2, c);
        hline(dc, x + s - 1, x + s + 2, y + s - 3, c);
        /* front window */
        RECT f = { x, y + 2, x + s, y + 4 };
        fill_rect_color(dc, &f, c);
        vline(dc, x, y + 2, y + s + 2, c);
        vline(dc, x + s - 1, y + 2, y + s + 2, c);
        hline(dc, x, x + s, y + s + 1, c);
        break;
    }
    case DFCS_CAPTIONHELP: {
        HFONT f = CreateFontA(h - 2, 0, 0, 0, FW_BOLD, 0, 0, 0, 0, 0, 0, 0, 0, "MS Sans Serif");
        HGDIOBJ o = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        COLORREF ot = SetTextColor(dc, c);
        RECT tr = *r;
        OffsetRect(&tr, d, d);
        DrawTextA(dc, "?", 1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(dc, ot);
        SelectObject(dc, o);
        DeleteObject(f);
        break;
    }
    }
}

static void draw_push(HDC dc, RECT *r, UINT state)
{
    if (state & DFCS_FLAT) {
        DrawEdge(dc, r, (state & DFCS_PUSHED) ? BDR_SUNKENOUTER : BDR_RAISEDINNER, BF_RECT | BF_MIDDLE | BF_ADJUST);
        return;
    }
    if (state & (DFCS_PUSHED | DFCS_CHECKED)) {
        if (state & DFCS_CHECKED && !(state & DFCS_PUSHED)) {
            DrawEdge(dc, r, EDGE_SUNKEN, BF_RECT | BF_ADJUST);
            /* checked (latched) buttons show a dithered face */
            static const WORD pat[8] = { 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA };
            HBITMAP bm = CreateBitmap(8, 8, 1, 1, pat);
            HBRUSH b = CreatePatternBrush(bm);
            COLORREF ot = SetTextColor(dc, GetSysColor(COLOR_3DFACE)), ob = SetBkColor(dc, GetSysColor(COLOR_3DHILIGHT));
            FillRect(dc, r, b);
            SetTextColor(dc, ot);
            SetBkColor(dc, ob);
            DeleteObject(b);
            DeleteObject(bm);
        } else {
            /* pressed: dark frame, shadow inside */
            FrameRect(dc, r, GetSysColorBrush(COLOR_WINDOWFRAME));
            InflateRect(r, -1, -1);
            FrameRect(dc, r, GetSysColorBrush(COLOR_3DSHADOW));
            InflateRect(r, -1, -1);
            FillRect(dc, r, GetSysColorBrush(COLOR_3DFACE));
        }
    } else
        DrawEdge(dc, r, EDGE_RAISED, BF_RECT | BF_SOFT | BF_MIDDLE | BF_ADJUST);
}

static void draw_checkbox(HDC dc, const RECT *rc, UINT state)
{
    int s = imin(13, imin(rc->right - rc->left, rc->bottom - rc->top));
    RECT r = { rc->left, rc->top + (rc->bottom - rc->top - s) / 2, rc->left + s, 0 };
    r.bottom = r.top + s;
    if (state & DFCS_MONO)
        FrameRect(dc, &r, GetSysColorBrush(COLOR_WINDOWFRAME));
    else
        DrawEdge(dc, &r, EDGE_SUNKEN, BF_RECT);
    RECT in = r;
    InflateRect(&in, -2, -2);
    BOOL grey = (state & (DFCS_INACTIVE | DFCS_PUSHED)) != 0;
    fill_rect_sys(dc, &in, grey ? COLOR_3DFACE : COLOR_WINDOW);
    if (state & DFCS_CHECKED) {
        COLORREF c = (state & DFCS_INACTIVE) ? GetSysColor(COLOR_GRAYTEXT) : GetSysColor(COLOR_WINDOWTEXT);
        if ((state & 0xFF) == DFCS_BUTTON3STATE)
            c = GetSysColor(COLOR_3DSHADOW);
        check_mark(dc, in.left + (in.right - in.left - 7) / 2, in.top + (in.bottom - in.top - 7) / 2, c);
    }
}

/* a 12x12 radio button drawn from its arcs */
static void draw_radio(HDC dc, const RECT *rc, UINT state)
{
    static const char *outer[12] = {
        "....tttt....", "..tt....bb..", ".t........b.", ".t........b.", "t..........b", "t..........b",
        "t..........b", "t..........b", ".t........b.", ".t........b.", "..bb....bb..", "....bbbb....",
    };
    static const char *inner[12] = {
        "............", "....tttt....", "..tt....ll..", "..t......l..", ".t........l.", ".t........l.",
        ".t........l.", ".t........l.", "..t......l..", "..ll....ll..", "....llll....", "............",
    };
    int s = 12;
    int x = rc->left, y = rc->top + (rc->bottom - rc->top - s) / 2;
    BOOL grey = (state & (DFCS_INACTIVE | DFCS_PUSHED)) != 0;
    COLORREF face = grey ? GetSysColor(COLOR_3DFACE) : GetSysColor(COLOR_WINDOW);
    for (int j = 0; j < 12; j++) {
        /* interior */
        int first = -1, last = -1;
        for (int i = 0; i < 12; i++)
            if (inner[j][i] != '.' || outer[j][i] != '.') {
                if (first < 0)
                    first = i;
                last = i;
            }
        if (first >= 0)
            hline(dc, x + first, x + last + 1, y + j, face);
        for (int i = 0; i < 12; i++) {
            char o = outer[j][i], n = inner[j][i];
            if (o == 't')
                SetPixelV(dc, x + i, y + j, GetSysColor(COLOR_3DSHADOW));
            else if (o == 'b')
                SetPixelV(dc, x + i, y + j, GetSysColor(COLOR_3DHILIGHT));
            if (n == 't')
                SetPixelV(dc, x + i, y + j, GetSysColor(COLOR_3DDKSHADOW));
            else if (n == 'l')
                SetPixelV(dc, x + i, y + j, GetSysColor(COLOR_3DLIGHT));
        }
    }
    if (state & DFCS_CHECKED) {
        COLORREF c = (state & DFCS_INACTIVE) ? GetSysColor(COLOR_GRAYTEXT) : GetSysColor(COLOR_WINDOWTEXT);
        RECT d1 = { x + 5, y + 4, x + 7, y + 8 };
        RECT d2 = { x + 4, y + 5, x + 8, y + 7 };
        fill_rect_color(dc, &d1, c);
        fill_rect_color(dc, &d2, c);
    }
}

BOOL WINAPI DrawFrameControl(HDC dc, LPRECT rc, UINT type, UINT state)
{
    if (!rc)
        return FALSE;
    RECT r = *rc;
    switch (type) {
    case DFC_BUTTON:
        switch (state & 0xFF) {
        case DFCS_BUTTONPUSH:
            draw_push(dc, &r, state);
            return TRUE;
        case DFCS_BUTTONCHECK:
        case DFCS_BUTTON3STATE:
            draw_checkbox(dc, &r, state);
            return TRUE;
        case DFCS_BUTTONRADIO:
        case DFCS_BUTTONRADIOIMAGE:
        case DFCS_BUTTONRADIOMASK:
            draw_radio(dc, &r, state);
            return TRUE;
        }
        return FALSE;
    case DFC_CAPTION: {
        draw_push(dc, &r, state & ~DFCS_CHECKED);
        int d = (state & DFCS_PUSHED) ? 1 : 0;
        UINT g = state & 0xFF;
        if (state & DFCS_INACTIVE) {
            caption_glyph(dc, &r, g, GetSysColor(COLOR_3DHILIGHT), d + 1);
            caption_glyph(dc, &r, g, GetSysColor(COLOR_3DSHADOW), d);
        } else
            caption_glyph(dc, &r, g, GetSysColor(COLOR_BTNTEXT), d);
        return TRUE;
    }
    case DFC_MENU: {
        COLORREF c = GetTextColor(dc);
        int w = r.right - r.left, h = r.bottom - r.top;
        switch (state & 0xFF) {
        case DFCS_MENUCHECK:
            check_mark(dc, r.left + (w - 7) / 2, r.top + (h - 7) / 2, c);
            break;
        case DFCS_MENUBULLET: {
            int cx = r.left + w / 2, cy = r.top + h / 2;
            RECT a = { cx - 2, cy - 1, cx + 2, cy + 1 }, b = { cx - 1, cy - 2, cx + 1, cy + 2 };
            fill_rect_color(dc, &a, c);
            fill_rect_color(dc, &b, c);
            break;
        }
        case DFCS_MENUARROW:
            triangle(dc, &r, 3, c, 0, 0);
            break;
        case DFCS_MENUARROWRIGHT:
            triangle(dc, &r, 2, c, 0, 0);
            break;
        }
        return TRUE;
    }
    case DFC_SCROLL: {
        UINT g = state & 0xFF;
        if (g == DFCS_SCROLLSIZEGRIP || g == DFCS_SCROLLSIZEGRIPRIGHT) {
            fill_rect_sys(dc, &r, COLOR_3DFACE);
            for (int k = 0; k < 3; k++) {
                int o = 4 * k + 2;
                HPEN hp = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DHILIGHT));
                HPEN sp = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DSHADOW));
                HGDIOBJ old = SelectObject(dc, hp);
                MoveToEx(dc, r.right - 1, r.bottom - 1 - o - 2, NULL);
                LineTo(dc, r.right - 1 - o - 2, r.bottom - 1);
                SelectObject(dc, sp);
                MoveToEx(dc, r.right - 1, r.bottom - 1 - o - 1, NULL);
                LineTo(dc, r.right - 1 - o - 1, r.bottom - 1);
                MoveToEx(dc, r.right - 1, r.bottom - 1 - o, NULL);
                LineTo(dc, r.right - 1 - o, r.bottom - 1);
                SelectObject(dc, old);
                DeleteObject(hp);
                DeleteObject(sp);
            }
            return TRUE;
        }
        draw_push(dc, &r, state & ~DFCS_CHECKED);
        int dir = g == DFCS_SCROLLUP ? 0 : g == DFCS_SCROLLDOWN || g == DFCS_SCROLLCOMBOBOX ? 1 : g == DFCS_SCROLLLEFT ? 2 : 3;
        int d = (state & DFCS_PUSHED) ? 1 : 0;
        RECT gr = *rc;
        OffsetRect(&gr, d, d);
        draw_arrow(dc, &gr, dir, (state & DFCS_INACTIVE) != 0);
        return TRUE;
    }
    }
    return FALSE;
}

void draw_frame_button(HDC dc, RECT *r, BOOL pushed) { draw_push(dc, r, pushed ? DFCS_PUSHED : 0); }
void draw_glyph_close(HDC dc, const RECT *r, BOOL disabled) { caption_glyph(dc, r, DFCS_CAPTIONCLOSE, GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_BTNTEXT), 0); }

/* ------------------------------------------------------------------ DrawText */
typedef struct {
    int tabw;
    int left_margin, right_margin;
    int drawn;
} DTCTX;

/* width of a run with tabs expanded (x is the run's starting offset from the line start) */
static int run_width(HDC dc, const char *s, int n, UINT fmt, int x0, const DTCTX *c, BOOL prefix)
{
    int x = x0;
    int start = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || (s[i] == '\t' && (fmt & DT_EXPANDTABS)) || (prefix && s[i] == '&')) {
            if (i > start) {
                SIZE sz;
                GetTextExtentPoint32A(dc, s + start, i - start, &sz);
                x += sz.cx;
            }
            if (i < n && s[i] == '\t')
                x = c->tabw > 0 ? ((x / c->tabw) + 1) * c->tabw : x;
            else if (i < n && s[i] == '&' && i + 1 < n && s[i + 1] == '&') {
                SIZE sz;
                GetTextExtentPoint32A(dc, "&", 1, &sz);
                x += sz.cx;
                i++;
            }
            start = i + 1;
        }
    }
    return x - x0;
}

/* draw one line; returns nothing. Handles tabs and the & prefix */
static void draw_line(HDC dc, const char *s, int n, int x, int y, UINT fmt, const DTCTX *c, const RECT *clip,
                      int ascent, BOOL prefix)
{
    int line_x = x;
    int start = 0;
    int ul_x = -1, ul_w = 0;
    UINT eto = (fmt & DT_NOCLIP) ? 0 : ETO_CLIPPED;
    for (int i = 0; i <= n; i++) {
        BOOL tab = i < n && s[i] == '\t' && (fmt & DT_EXPANDTABS);
        BOOL amp = i < n && prefix && s[i] == '&';
        if (i == n || tab || amp) {
            if (i > start) {
                if (!(fmt & DT_PREFIXONLY))
                    ExtTextOutA(dc, x, y, eto, clip, s + start, i - start, NULL);
                SIZE sz;
                GetTextExtentPoint32A(dc, s + start, i - start, &sz);
                x += sz.cx;
            }
            if (tab)
                x = line_x + (c->tabw > 0 ? (((x - line_x) / c->tabw) + 1) * c->tabw : 0);
            else if (amp) {
                if (i + 1 < n && s[i + 1] == '&') {
                    if (!(fmt & DT_PREFIXONLY))
                        ExtTextOutA(dc, x, y, eto, clip, "&", 1, NULL);
                    SIZE sz;
                    GetTextExtentPoint32A(dc, "&", 1, &sz);
                    x += sz.cx;
                    i++;
                } else if (i + 1 < n && ul_x < 0) {
                    SIZE sz;
                    GetTextExtentPoint32A(dc, s + i + 1, 1, &sz);
                    ul_x = x;
                    ul_w = sz.cx;
                }
            }
            start = i + 1;
        }
    }
    if (ul_x >= 0 && !(fmt & DT_HIDEPREFIX)) {
        HPEN p = CreatePen(PS_SOLID, 1, GetTextColor(dc));
        HGDIOBJ o = SelectObject(dc, p);
        MoveToEx(dc, ul_x, y + ascent + 1, NULL);
        LineTo(dc, ul_x + ul_w, y + ascent + 1);
        SelectObject(dc, o);
        DeleteObject(p);
    }
}

/* the longest prefix of s that fits into width, ending at a word break when asked */
static int fit_chars(HDC dc, const char *s, int n, int width, UINT fmt, const DTCTX *c, BOOL prefix, BOOL words,
                     int *next)
{
    int lastbreak = -1;
    int i;
    for (i = 0; i < n; i++) {
        if (s[i] == ' ' || s[i] == '\t')
            lastbreak = i;
        if (run_width(dc, s, i + 1, fmt, 0, c, prefix) > width)
            break;
    }
    if (i == n) {
        *next = n;
        return n;
    }
    if (words && lastbreak > 0) {
        int end = lastbreak;
        int nx = lastbreak;
        while (nx < n && s[nx] == ' ')
            nx++;
        *next = nx;
        while (end > 0 && s[end - 1] == ' ')
            end--;
        return end;
    }
    if (i == 0)
        i = 1;   /* always make progress */
    *next = i;
    return i;
}

static int drawtext_impl(HDC dc, const char *str, int count, RECT *rc, UINT fmt, DTCTX *c)
{
    if (!str || !rc)
        return 0;
    if (count < 0)
        count = lstrlenA(str);
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    int lh = tm.tmHeight + ((fmt & DT_EXTERNALLEADING) ? tm.tmExternalLeading : 0);
    BOOL prefix = !(fmt & DT_NOPREFIX);
    if (fmt & DT_TABSTOP)
        c->tabw = ((fmt >> 8) & 0xFF) * tm.tmAveCharWidth;
    else if (!c->tabw)
        c->tabw = 8 * tm.tmAveCharWidth;
    if (fmt & DT_TABSTOP)
        fmt &= ~0xFF00;
    RECT r = *rc;
    r.left += c->left_margin;
    r.right -= c->right_margin;
    int width = r.right - r.left;
    int y = r.top, maxw = 0;
    const char *p = str;
    int left = count;
    BOOL single = (fmt & DT_SINGLELINE) != 0;
    BOOL wrap = (fmt & DT_WORDBREAK) && !single;
    char ell[1024];
    int lines = 0;
    while (left > 0 || lines == 0) {
        int len = 0, next = 0;
        if (single) {
            len = left;
            next = left;
        } else {
            while (len < left && p[len] != '\n' && p[len] != '\r')
                len++;
            next = len;
            if (next < left && p[next] == '\r')
                next++;
            if (next < left && p[next] == '\n')
                next++;
        }
        const char *line = p;
        int ln = len;
        if (wrap && run_width(dc, p, len, fmt, 0, c, prefix) > width) {
            int nx;
            ln = fit_chars(dc, p, len, width, fmt, c, prefix, TRUE, &nx);
            next = nx;
        }
        /* ellipsis for lines that do not fit */
        if ((fmt & (DT_END_ELLIPSIS | DT_PATH_ELLIPSIS | DT_WORD_ELLIPSIS)) && !(fmt & DT_CALCRECT) &&
            run_width(dc, line, ln, fmt, 0, c, prefix) > width && ln < (int)sizeof ell - 4) {
            SIZE e;
            GetTextExtentPoint32A(dc, "...", 3, &e);
            if (fmt & DT_PATH_ELLIPSIS) {
                /* keep the last path component */
                int bs = ln - 1;
                while (bs > 0 && line[bs] != '\\' && line[bs] != '/')
                    bs--;
                int tail = ln - bs;
                int avail = width - e.cx - run_width(dc, line + bs, tail, fmt, 0, c, prefix);
                int keep = 0;
                while (keep < bs && run_width(dc, line, keep + 1, fmt, 0, c, prefix) <= avail)
                    keep++;
                memcpy(ell, line, keep);
                memcpy(ell + keep, "...", 3);
                memcpy(ell + keep + 3, line + bs, tail);
                line = ell;
                ln = keep + 3 + tail;
            } else {
                int keep = 0;
                while (keep < ln && run_width(dc, line, keep + 1, fmt, 0, c, prefix) + e.cx <= width)
                    keep++;
                if ((fmt & DT_WORD_ELLIPSIS)) {
                    int k = keep;
                    while (k > 0 && line[k - 1] != ' ')
                        k--;
                    if (k > 0)
                        keep = k;
                }
                memcpy(ell, line, keep);
                memcpy(ell + keep, "...", 3);
                line = ell;
                ln = keep + 3;
            }
            if ((fmt & DT_MODIFYSTRING) && !single)
                ;
        }
        int lw = run_width(dc, line, ln, fmt, 0, c, prefix);
        if (lw > maxw)
            maxw = lw;
        if (!(fmt & DT_CALCRECT)) {
            int x = r.left;
            if (fmt & DT_CENTER)
                x = r.left + (width - lw) / 2;
            else if (fmt & DT_RIGHT)
                x = r.right - lw;
            int yy = y;
            if (single) {
                if (fmt & DT_VCENTER)
                    yy = r.top + (r.bottom - r.top - lh) / 2;
                else if (fmt & DT_BOTTOM)
                    yy = r.bottom - lh;
            }
            RECT clip = *rc;
            draw_line(dc, line, ln, x, yy, fmt, c, &clip, tm.tmAscent, prefix);
            if (single) {
                y = yy;
            }
        }
        y += lh;
        lines++;
        p += next;
        left -= next;
        if (single)
            break;
        if (!(fmt & DT_CALCRECT) && !(fmt & DT_NOCLIP) && y >= rc->bottom && !wrap)
            ;
    }
    c->drawn = count;
    if (fmt & DT_CALCRECT) {
        rc->right = rc->left + maxw + c->left_margin + c->right_margin;
        rc->bottom = rc->top + (y - r.top);
    }
    return y - rc->top;
}

int WINAPI DrawTextExA(HDC dc, LPSTR s, int n, LPRECT r, UINT fmt, LPDRAWTEXTPARAMS p)
{
    DTCTX c = { 0 };
    if (p) {
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        c.tabw = p->iTabLength * tm.tmAveCharWidth;
        c.left_margin = p->iLeftMargin;
        c.right_margin = p->iRightMargin;
    }
    int h = drawtext_impl(dc, s, n, r, fmt, &c);
    if (p)
        p->uiLengthDrawn = c.drawn;
    return h;
}

int WINAPI DrawTextA(HDC dc, LPCSTR s, int n, LPRECT r, UINT fmt)
{
    DTCTX c = { 0 };
    return drawtext_impl(dc, s, n, r, fmt, &c);
}

static char *w2a_tmp(LPCWSTR w, int n, int *outn)
{
    if (!w)
        return NULL;
    if (n < 0)
        n = lstrlenW(w);
    char *a = HeapAlloc(GetProcessHeap(), 0, n * 2 + 2);
    if (a)
        *outn = user_w2a_buf(w, n, a, n * 2 + 2);
    return a;
}

int WINAPI DrawTextW(HDC dc, LPCWSTR s, int n, LPRECT r, UINT fmt)
{
    int an = 0;
    char *a = w2a_tmp(s, n, &an);
    if (!a)
        return 0;
    int h = DrawTextA(dc, a, an, r, fmt & ~DT_MODIFYSTRING);
    HeapFree(GetProcessHeap(), 0, a);
    return h;
}

int WINAPI DrawTextExW(HDC dc, LPWSTR s, int n, LPRECT r, UINT fmt, LPDRAWTEXTPARAMS p)
{
    int an = 0;
    char *a = w2a_tmp(s, n, &an);
    if (!a)
        return 0;
    int h = DrawTextExA(dc, a, an, r, fmt & ~DT_MODIFYSTRING, p);
    HeapFree(GetProcessHeap(), 0, a);
    return h;
}

/* ------------------------------------------------------------------ tabbed text */
static LONG tabbed(HDC dc, int x, int y, LPCSTR s, int n, int ntabs, const INT *tabs, int origin, BOOL draw)
{
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    int def = 8 * tm.tmAveCharWidth;
    int cx = x;
    int start = 0;
    int ti = 0;
    for (int i = 0; i <= n; i++) {
        if (i == n || s[i] == '\t') {
            if (i > start) {
                if (draw)
                    TextOutA(dc, cx, y, s + start, i - start);
                SIZE sz;
                GetTextExtentPoint32A(dc, s + start, i - start, &sz);
                cx += sz.cx;
            }
            if (i < n) {
                int pos = cx - origin;
                if (!ntabs || !tabs) {
                    pos = (pos / def + 1) * def;
                } else if (ntabs == 1) {
                    int step = tabs[0] > 0 ? tabs[0] : def;
                    pos = (pos / step + 1) * step;
                } else {
                    while (ti < ntabs && tabs[ti] <= pos)
                        ti++;
                    if (ti < ntabs)
                        pos = tabs[ti];
                    else
                        pos += tm.tmAveCharWidth;
                }
                cx = origin + pos;
            }
            start = i + 1;
        }
    }
    return MAKELONG(cx - x, tm.tmHeight);
}

LONG WINAPI TabbedTextOutA(HDC dc, int x, int y, LPCSTR s, int n, int ntabs, const INT *tabs, int origin)
{
    if (!s)
        return 0;
    if (n < 0)
        n = lstrlenA(s);
    return tabbed(dc, x, y, s, n, ntabs, tabs, origin, TRUE);
}

DWORD WINAPI GetTabbedTextExtentA(HDC dc, LPCSTR s, int n, int ntabs, const INT *tabs)
{
    if (!s)
        return 0;
    if (n < 0)
        n = lstrlenA(s);
    return tabbed(dc, 0, 0, s, n, ntabs, tabs, 0, FALSE);
}

LONG WINAPI TabbedTextOutW(HDC dc, int x, int y, LPCWSTR s, int n, int ntabs, const INT *tabs, int origin)
{
    int an = 0;
    char *a = w2a_tmp(s, n, &an);
    if (!a)
        return 0;
    LONG r = tabbed(dc, x, y, a, an, ntabs, tabs, origin, TRUE);
    HeapFree(GetProcessHeap(), 0, a);
    return r;
}

DWORD WINAPI GetTabbedTextExtentW(HDC dc, LPCWSTR s, int n, int ntabs, const INT *tabs)
{
    int an = 0;
    char *a = w2a_tmp(s, n, &an);
    if (!a)
        return 0;
    DWORD r = tabbed(dc, 0, 0, a, an, ntabs, tabs, 0, FALSE);
    HeapFree(GetProcessHeap(), 0, a);
    return r;
}

/* ------------------------------------------------------------------ DrawState / GrayString */
static BOOL draw_state(HDC dc, HBRUSH br, DRAWSTATEPROC proc, LPARAM lp, WPARAM wp, int x, int y, int cx, int cy,
                       UINT flags, BOOL unicode)
{
    UINT type = flags & 0x000F;
    if (!cx || !cy) {
        if (type == DST_TEXT || type == DST_PREFIXTEXT) {
            SIZE sz;
            if (unicode)
                GetTextExtentPoint32W(dc, (LPCWSTR)lp, wp ? (int)wp : lstrlenW((LPCWSTR)lp), &sz);
            else
                GetTextExtentPoint32A(dc, (LPCSTR)lp, wp ? (int)wp : lstrlenA((LPCSTR)lp), &sz);
            if (!cx)
                cx = sz.cx;
            if (!cy)
                cy = sz.cy;
        } else if (type == DST_ICON) {
            ICONOBJ *ic = icon_get((HICON)lp);
            if (!cx)
                cx = ic ? ic->w : 32;
            if (!cy)
                cy = ic ? ic->h : 32;
        } else if (type == DST_BITMAP) {
            BITMAP b;
            if (GetObjectA((HBITMAP)lp, sizeof b, &b)) {
                if (!cx)
                    cx = b.bmWidth;
                if (!cy)
                    cy = b.bmHeight;
            }
        }
    }
    /* render into a monochrome mask when a disabled/union look is needed */
    BOOL special = (flags & (DSS_DISABLED | DSS_UNION | DSS_MONO)) != 0;
    if (!special) {
        switch (type) {
        case DST_TEXT:
        case DST_PREFIXTEXT: {
            RECT r = { x, y, x + cx, y + cy };
            UINT f = DT_LEFT | DT_TOP | DT_SINGLELINE | (type == DST_TEXT ? DT_NOPREFIX : 0);
            int oldbk = SetBkMode(dc, TRANSPARENT);
            if (unicode)
                DrawTextW(dc, (LPCWSTR)lp, wp ? (int)wp : -1, &r, f);
            else
                DrawTextA(dc, (LPCSTR)lp, wp ? (int)wp : -1, &r, f);
            SetBkMode(dc, oldbk);
            return TRUE;
        }
        case DST_ICON:
            return DrawIconEx(dc, x, y, (HICON)lp, cx, cy, 0, NULL, DI_NORMAL);
        case DST_BITMAP: {
            HDC m = CreateCompatibleDC(dc);
            HGDIOBJ o = SelectObject(m, (HBITMAP)lp);
            BitBlt(dc, x, y, cx, cy, m, 0, 0, SRCCOPY);
            SelectObject(m, o);
            DeleteDC(m);
            return TRUE;
        }
        case DST_COMPLEX:
            return proc ? proc(dc, lp, wp, cx, cy) : FALSE;
        }
        return FALSE;
    }
    /* draw into a mono bitmap: black ink on white */
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bm = CreateBitmap(cx, cy, 1, 1, NULL);
    HGDIOBJ ob = SelectObject(mem, bm);
    PatBlt(mem, 0, 0, cx, cy, WHITENESS);
    SetTextColor(mem, RGB(0, 0, 0));
    SetBkColor(mem, RGB(255, 255, 255));
    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ of = SelectObject(mem, GetCurrentObject(dc, OBJ_FONT));
    switch (type) {
    case DST_TEXT:
    case DST_PREFIXTEXT: {
        RECT r = { 0, 0, cx, cy };
        UINT f = DT_LEFT | DT_TOP | DT_SINGLELINE | (type == DST_TEXT ? DT_NOPREFIX : 0);
        if (unicode)
            DrawTextW(mem, (LPCWSTR)lp, wp ? (int)wp : -1, &r, f);
        else
            DrawTextA(mem, (LPCSTR)lp, wp ? (int)wp : -1, &r, f);
        break;
    }
    case DST_ICON: {
        ICONOBJ *ic = icon_get((HICON)lp);
        if (ic)
            icon_draw(mem, 0, 0, ic, cx, cy, DI_MASK | 0x80000000u);
        break;
    }
    case DST_BITMAP: {
        HDC s = CreateCompatibleDC(dc);
        HGDIOBJ o = SelectObject(s, (HBITMAP)lp);
        SetBkColor(s, GetPixel(s, 0, 0));
        BitBlt(mem, 0, 0, cx, cy, s, 0, 0, SRCCOPY);
        SelectObject(s, o);
        DeleteDC(s);
        break;
    }
    case DST_COMPLEX:
        if (proc)
            proc(mem, lp, wp, cx, cy);
        break;
    }
    SelectObject(mem, of);
    /* paint the ink through the mask: ROP 0xB8074A = (dst ^ (pat & (src ^ dst))) style "PSDPxax" */
    COLORREF otext = SetTextColor(dc, RGB(0, 0, 0)), obk = SetBkColor(dc, RGB(255, 255, 255));
    if (flags & DSS_DISABLED) {
        HGDIOBJ o = SelectObject(dc, GetSysColorBrush(COLOR_3DHILIGHT));
        BitBlt(dc, x + 1, y + 1, cx, cy, mem, 0, 0, 0x00B8074A);
        SelectObject(dc, GetSysColorBrush(COLOR_3DSHADOW));
        BitBlt(dc, x, y, cx, cy, mem, 0, 0, 0x00B8074A);
        SelectObject(dc, o);
    } else {
        HBRUSH b = br ? br : GetSysColorBrush(COLOR_GRAYTEXT);
        if (flags & DSS_MONO)
            b = br ? br : (HBRUSH)GetStockObject(BLACK_BRUSH);
        HGDIOBJ o = SelectObject(dc, b);
        BitBlt(dc, x, y, cx, cy, mem, 0, 0, 0x00B8074A);
        SelectObject(dc, o);
    }
    SetTextColor(dc, otext);
    SetBkColor(dc, obk);
    SelectObject(mem, ob);
    DeleteObject(bm);
    DeleteDC(mem);
    return TRUE;
}

BOOL WINAPI DrawStateA(HDC dc, HBRUSH br, DRAWSTATEPROC proc, LPARAM lp, WPARAM wp, int x, int y, int cx, int cy,
                       UINT flags)
{
    return draw_state(dc, br, proc, lp, wp, x, y, cx, cy, flags, FALSE);
}

BOOL WINAPI DrawStateW(HDC dc, HBRUSH br, DRAWSTATEPROC proc, LPARAM lp, WPARAM wp, int x, int y, int cx, int cy,
                       UINT flags)
{
    return draw_state(dc, br, proc, lp, wp, x, y, cx, cy, flags, TRUE);
}

BOOL WINAPI GrayStringA(HDC dc, HBRUSH br, GRAYSTRINGPROC proc, LPARAM lp, int n, int x, int y, int cx, int cy)
{
    if (proc)
        return draw_state(dc, br, (DRAWSTATEPROC)proc, lp, n, x, y, cx, cy, DST_COMPLEX | DSS_UNION, FALSE);
    return draw_state(dc, br, NULL, lp, n, x, y, cx, cy, DST_TEXT | DSS_UNION, FALSE);
}

BOOL WINAPI GrayStringW(HDC dc, HBRUSH br, GRAYSTRINGPROC proc, LPARAM lp, int n, int x, int y, int cx, int cy)
{
    if (proc)
        return draw_state(dc, br, (DRAWSTATEPROC)proc, lp, n, x, y, cx, cy, DST_COMPLEX | DSS_UNION, TRUE);
    return draw_state(dc, br, NULL, lp, n, x, y, cx, cy, DST_TEXT | DSS_UNION, TRUE);
}

BOOL WINAPI DrawAnimatedRects(HWND h, int id, const RECT *from, const RECT *to) { return TRUE; }

/* ------------------------------------------------------------------ wsprintf */
static int fmt_num(char *out, int cap, unsigned long long v, BOOL neg, int base, BOOL upper, int width, int prec,
                   BOOL left, BOOL zero, BOOL alt)
{
    char tmp[40];
    int n = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (!v && prec != 0)
        tmp[n++] = '0';
    while (v) {
        tmp[n++] = digits[v % base];
        v /= base;
    }
    while (n < prec && n < 32)
        tmp[n++] = '0';
    char pre[4];
    int np = 0;
    if (neg)
        pre[np++] = '-';
    if (alt && base == 16) {
        pre[np++] = '0';
        pre[np++] = upper ? 'X' : 'x';
    }
    int total = n + np;
    int pad = width > total ? width - total : 0;
    int k = 0;
#define PUT(c)                                                                                                       \
    do {                                                                                                             \
        if (k < cap)                                                                                                 \
            out[k] = (c);                                                                                            \
        k++;                                                                                                         \
    } while (0)
    if (!left && !zero)
        while (pad-- > 0)
            PUT(' ');
    for (int i = 0; i < np; i++)
        PUT(pre[i]);
    if (!left && zero)
        while (pad-- > 0)
            PUT('0');
    while (n > 0)
        PUT(tmp[--n]);
    if (left)
        while (pad-- > 0)
            PUT(' ');
#undef PUT
    return k;
}

static int wvsprintf_impl(char *out, int cap, const char *fmt, BOOL fmt_wide, va_list ap, BOOL out_wide)
{
    /* works on narrow text; wide callers are converted around it */
    int k = 0;
    for (const char *p = fmt; *p;) {
        if (*p != '%') {
            if (k < cap - 1)
                out[k] = *p;
            k++;
            p++;
            continue;
        }
        p++;
        if (*p == '%') {
            if (k < cap - 1)
                out[k] = '%';
            k++;
            p++;
            continue;
        }
        BOOL left = FALSE, zero = FALSE, alt = FALSE;
        for (;; p++) {
            if (*p == '-')
                left = TRUE;
            else if (*p == '0')
                zero = TRUE;
            else if (*p == '#')
                alt = TRUE;
            else
                break;
        }
        int width = 0, prec = -1;
        while (*p >= '0' && *p <= '9')
            width = width * 10 + (*p++ - '0');
        if (*p == '.') {
            p++;
            prec = 0;
            while (*p >= '0' && *p <= '9')
                prec = prec * 10 + (*p++ - '0');
        }
        int size = 0;   /* 0 default, 'l', 'h', 'L' (I64) */
        if (*p == 'l') {
            size = 'l';
            p++;
        } else if (*p == 'h') {
            size = 'h';
            p++;
        } else if (p[0] == 'I' && p[1] == '6' && p[2] == '4') {
            size = 'L';
            p += 3;
        }
        char c = *p++;
        char buf[512];
        int n = 0;
        switch (c) {
        case 'd':
        case 'i': {
            long long v = size == 'L' ? va_arg(ap, long long) : (long long)va_arg(ap, int);
            if (size == 'h')
                v = (short)v;
            n = fmt_num(buf, sizeof buf, v < 0 ? -(unsigned long long)v : (unsigned long long)v, v < 0, 10, FALSE,
                        width, prec, left, zero, FALSE);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            unsigned long long v = size == 'L' ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned);
            if (size == 'h')
                v = (unsigned short)v;
            n = fmt_num(buf, sizeof buf, v, FALSE, c == 'u' ? 10 : 16, c == 'X', width, prec, left, zero, alt);
            break;
        }
        case 'p':
            n = fmt_num(buf, sizeof buf, (unsigned)va_arg(ap, void *), FALSE, 16, TRUE, 8, -1, FALSE, TRUE, FALSE);
            break;
        case 'c':
        case 'C': {
            int ch = va_arg(ap, int);
            buf[0] = (char)ch;
            n = 1;
            if (width > 1) {
                int pad = width - 1;
                if (left) {
                    memset(buf + 1, ' ', pad);
                } else {
                    memmove(buf + pad, buf, 1);
                    memset(buf, ' ', pad);
                }
                n = width;
            }
            break;
        }
        case 's':
        case 'S': {
            /* %s: the caller's width; %S: the other width; l/h override */
            BOOL wide = (c == 'S') ? !fmt_wide : fmt_wide;
            if (size == 'l')
                wide = TRUE;
            if (size == 'h')
                wide = FALSE;
            const void *sp = va_arg(ap, const void *);
            char sb[512];
            const char *s = "(null)";
            if (sp) {
                if (wide) {
                    user_w2a_buf((LPCWSTR)sp, -1, sb, sizeof sb);
                    s = sb;
                } else
                    s = (const char *)sp;
            }
            int len = lstrlenA(s);
            if (prec >= 0 && len > prec)
                len = prec;
            if (len > (int)sizeof buf - 1)
                len = sizeof buf - 1;
            int pad = width > len ? width - len : 0;
            if (pad > (int)sizeof buf - 1 - len)
                pad = sizeof buf - 1 - len;
            if (!left) {
                memset(buf, ' ', pad);
                memcpy(buf + pad, s, len);
            } else {
                memcpy(buf, s, len);
                memset(buf + len, ' ', pad);
            }
            n = len + pad;
            break;
        }
        default:
            buf[0] = '%';
            buf[1] = c;
            n = c ? 2 : 1;
            if (!c)
                p--;
            break;
        }
        for (int i = 0; i < n && i < (int)sizeof buf; i++) {
            if (k < cap - 1)
                out[k] = buf[i];
            k++;
        }
    }
    if (cap > 0)
        out[k < cap ? k : cap - 1] = 0;
    return k < cap ? k : cap - 1;
}

int WINAPI wvsprintfA(LPSTR out, LPCSTR fmt, va_list ap)
{
    if (!out || !fmt)
        return 0;
    return wvsprintf_impl(out, 1024, fmt, FALSE, ap, FALSE);
}

int WINAPIV wsprintfA(LPSTR out, LPCSTR fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = wvsprintfA(out, fmt, ap);
    va_end(ap);
    return r;
}

int WINAPI wvsprintfW(LPWSTR out, LPCWSTR fmt, va_list ap)
{
    if (!out || !fmt)
        return 0;
    char f[1024], o[1024];
    user_w2a_buf(fmt, -1, f, sizeof f);
    int n = wvsprintf_impl(o, sizeof o, f, TRUE, ap, TRUE);
    int k = MultiByteToWideChar(CP_ACP, 0, o, n, out, 1024);
    out[k < 1024 ? k : 1023] = 0;
    return k;
}

int WINAPIV wsprintfW(LPWSTR out, LPCWSTR fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = wvsprintfW(out, fmt, ap);
    va_end(ap);
    return r;
}

/* ------------------------------------------------------------------ characters (code page 1252) */
static BOOL c_upper(BYTE c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || c == 0x8A || c == 0x8C || c == 0x8E || c == 0x9F; }
static BOOL c_lower(BYTE c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c != 0xF7) || c == 0x9A || c == 0x9C || c == 0x9E || c == 0x83 || c == 0xAA || c == 0xBA || c == 0xB5; }
static BYTE to_upper(BYTE c)
{
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    if (c == 0x9A || c == 0x9C || c == 0x9E)
        return c - 16;
    if (c == 0xFF)
        return 0x9F;
    return c;
}
static BYTE to_lower(BYTE c)
{
    if (c >= 'A' && c <= 'Z')
        return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c == 0x8A || c == 0x8C || c == 0x8E)
        return c + 16;
    if (c == 0x9F)
        return 0xFF;
    return c;
}

LPSTR WINAPI CharUpperA(LPSTR s)
{
    if (is_intresource(s))
        return (LPSTR)(ULONG_PTR)to_upper((BYTE)(ULONG_PTR)s);
    for (char *p = s; *p; p++)
        *p = (char)to_upper((BYTE)*p);
    return s;
}
LPSTR WINAPI CharLowerA(LPSTR s)
{
    if (is_intresource(s))
        return (LPSTR)(ULONG_PTR)to_lower((BYTE)(ULONG_PTR)s);
    for (char *p = s; *p; p++)
        *p = (char)to_lower((BYTE)*p);
    return s;
}
DWORD WINAPI CharUpperBuffA(LPSTR s, DWORD n)
{
    for (DWORD i = 0; i < n && s; i++)
        s[i] = (char)to_upper((BYTE)s[i]);
    return n;
}
DWORD WINAPI CharLowerBuffA(LPSTR s, DWORD n)
{
    for (DWORD i = 0; i < n && s; i++)
        s[i] = (char)to_lower((BYTE)s[i]);
    return n;
}
static WCHAR wupper(WCHAR c) { return c < 256 ? to_upper((BYTE)c) : (c >= 0x3B1 && c <= 0x3C9 ? c - 32 : c); }
static WCHAR wlower(WCHAR c) { return c < 256 ? to_lower((BYTE)c) : (c >= 0x391 && c <= 0x3A9 ? c + 32 : c); }
LPWSTR WINAPI CharUpperW(LPWSTR s)
{
    if (is_intresource((LPCSTR)s))
        return (LPWSTR)(ULONG_PTR)wupper((WCHAR)(ULONG_PTR)s);
    for (WCHAR *p = s; *p; p++)
        *p = wupper(*p);
    return s;
}
LPWSTR WINAPI CharLowerW(LPWSTR s)
{
    if (is_intresource((LPCSTR)s))
        return (LPWSTR)(ULONG_PTR)wlower((WCHAR)(ULONG_PTR)s);
    for (WCHAR *p = s; *p; p++)
        *p = wlower(*p);
    return s;
}
DWORD WINAPI CharUpperBuffW(LPWSTR s, DWORD n)
{
    for (DWORD i = 0; i < n && s; i++)
        s[i] = wupper(s[i]);
    return n;
}
DWORD WINAPI CharLowerBuffW(LPWSTR s, DWORD n)
{
    for (DWORD i = 0; i < n && s; i++)
        s[i] = wlower(s[i]);
    return n;
}
LPSTR WINAPI CharNextA(LPCSTR s) { return (LPSTR)(s && *s ? s + 1 : s); }
LPSTR WINAPI CharPrevA(LPCSTR start, LPCSTR s) { return (LPSTR)(s > start ? s - 1 : start); }
LPSTR WINAPI CharNextExA(WORD cp, LPCSTR s, DWORD f) { return CharNextA(s); }
LPSTR WINAPI CharPrevExA(WORD cp, LPCSTR start, LPCSTR s, DWORD f) { return CharPrevA(start, s); }
LPWSTR WINAPI CharNextW(LPCWSTR s) { return (LPWSTR)(s && *s ? s + 1 : s); }
LPWSTR WINAPI CharPrevW(LPCWSTR start, LPCWSTR s) { return (LPWSTR)(s > start ? s - 1 : start); }
BOOL WINAPI IsCharAlphaA(CHAR c) { return c_upper((BYTE)c) || c_lower((BYTE)c); }
BOOL WINAPI IsCharAlphaNumericA(CHAR c) { return IsCharAlphaA(c) || (c >= '0' && c <= '9'); }
BOOL WINAPI IsCharUpperA(CHAR c) { return c_upper((BYTE)c); }
BOOL WINAPI IsCharLowerA(CHAR c) { return c_lower((BYTE)c); }
BOOL WINAPI IsCharAlphaW(WCHAR c) { return c < 256 ? IsCharAlphaA((CHAR)c) : (c >= 0x370 && c < 0x2000); }
BOOL WINAPI IsCharAlphaNumericW(WCHAR c) { return IsCharAlphaW(c) || (c >= '0' && c <= '9'); }
BOOL WINAPI IsCharUpperW(WCHAR c) { return c < 256 ? c_upper((BYTE)c) : wlower(c) != c; }
BOOL WINAPI IsCharLowerW(WCHAR c) { return c < 256 ? c_lower((BYTE)c) : wupper(c) != c; }

/* OEM (437) <-> ANSI (1252) through Unicode */
static void convert_cp(const char *s, char *d, int n, UINT from, UINT to)
{
    for (int i = 0; i < n; i++) {
        BYTE c = (BYTE)s[i];
        if (c < 0x80) {
            d[i] = (char)c;
            continue;
        }
        WCHAR w = 0;
        char out[4];
        MultiByteToWideChar(from, 0, (const char *)&c, 1, &w, 1);
        BOOL used = FALSE;
        int k = WideCharToMultiByte(to, 0, &w, 1, out, sizeof out, "?", &used);
        d[i] = k > 0 ? out[0] : '?';
    }
}
BOOL WINAPI CharToOemBuffA(LPCSTR s, LPSTR d, DWORD n)
{
    if (!s || !d)
        return FALSE;
    convert_cp(s, d, n, CP_ACP, CP_OEMCP);
    return TRUE;
}
BOOL WINAPI OemToCharBuffA(LPCSTR s, LPSTR d, DWORD n)
{
    if (!s || !d)
        return FALSE;
    convert_cp(s, d, n, CP_OEMCP, CP_ACP);
    return TRUE;
}
BOOL WINAPI CharToOemA(LPCSTR s, LPSTR d)
{
    if (!s || !d)
        return FALSE;
    return CharToOemBuffA(s, d, lstrlenA(s) + 1);
}
BOOL WINAPI OemToCharA(LPCSTR s, LPSTR d)
{
    if (!s || !d)
        return FALSE;
    return OemToCharBuffA(s, d, lstrlenA(s) + 1);
}
BOOL WINAPI CharToOemBuffW(LPCWSTR s, LPSTR d, DWORD n)
{
    if (!s || !d)
        return FALSE;
    WideCharToMultiByte(CP_OEMCP, 0, s, n, d, n, "?", NULL);
    return TRUE;
}
BOOL WINAPI CharToOemW(LPCWSTR s, LPSTR d)
{
    if (!s || !d)
        return FALSE;
    return CharToOemBuffW(s, d, lstrlenW(s) + 1);
}
BOOL WINAPI OemToCharBuffW(LPCSTR s, LPWSTR d, DWORD n)
{
    if (!s || !d)
        return FALSE;
    MultiByteToWideChar(CP_OEMCP, 0, s, n, d, n);
    return TRUE;
}
BOOL WINAPI OemToCharW(LPCSTR s, LPWSTR d)
{
    if (!s || !d)
        return FALSE;
    return OemToCharBuffW(s, d, lstrlenA(s) + 1);
}
