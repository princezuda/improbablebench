/* ChooseColor: 48 basic colours and 16 custom ones, and, behind "Define
 * Custom Colors >>", a hue/saturation spectrum, a luminosity bar, the
 * colour/solid preview and hue/sat/lum and red/green/blue boxes, with "Add
 * to Custom Colors". HLS runs 0-240 like the original. The swatches, the
 * spectrum and the bar are painted by the dialog itself. */
#include "cdlg.h"
#include <colordlg.h>

#define HLSMAX 240
#define RGBMAX 255

static const COLORREF basic[48] = {
    RGB(255, 128, 128), RGB(255, 255, 128), RGB(128, 255, 128), RGB(0, 255, 128), RGB(128, 255, 255), RGB(0, 128, 255),
    RGB(255, 128, 192), RGB(255, 128, 255), RGB(255, 0, 0), RGB(255, 255, 0), RGB(128, 255, 0), RGB(0, 255, 64),
    RGB(0, 255, 255), RGB(0, 128, 192), RGB(128, 128, 192), RGB(255, 0, 255), RGB(128, 64, 64), RGB(255, 128, 64),
    RGB(0, 255, 0), RGB(0, 128, 128), RGB(0, 64, 128), RGB(128, 128, 255), RGB(128, 0, 64), RGB(255, 0, 128),
    RGB(128, 0, 0), RGB(255, 128, 0), RGB(0, 128, 0), RGB(0, 128, 64), RGB(0, 0, 255), RGB(0, 0, 160),
    RGB(128, 0, 128), RGB(128, 0, 255), RGB(64, 0, 0), RGB(128, 64, 0), RGB(0, 64, 0), RGB(0, 64, 64),
    RGB(0, 0, 128), RGB(0, 0, 64), RGB(64, 0, 64), RGB(64, 0, 128), RGB(0, 0, 0), RGB(128, 128, 0),
    RGB(128, 128, 64), RGB(128, 128, 128), RGB(64, 128, 128), RGB(192, 192, 192), RGB(64, 0, 64), RGB(255, 255, 255),
};

typedef struct {
    CHOOSECOLORA *cc;
    void *hook_cc;
    HWND dlg;
    COLORREF color;
    int h, l, s;
    int sel_basic, sel_custom;  /* -1 none */
    int next_custom;
    BOOL full;
    BOOL updating;
    RECT r_basic, r_custom, r_rainbow, r_lum, r_current;
    DWORD *rainbow;
    int rw, rh;
    int drag;                   /* 1 rainbow, 2 luminosity */
    UINT msg_ok, msg_setrgb;
    LPCCHOOKPROC hook;
    int cx_small, cx_full;
} CC;

static const char ccprop[] = "CD32ColorDlg";

/* ------------------------------------------------------------------ HLS */
static void rgb_to_hls(COLORREF c, int *H, int *L, int *S)
{
    int r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
    int mx = CD_MAX(r, CD_MAX(g, b)), mn = CD_MIN(r, CD_MIN(g, b));
    *L = ((mx + mn) * HLSMAX + RGBMAX) / (2 * RGBMAX);
    if (mx == mn) {
        *S = 0;
        *H = 160;   /* undefined hue: the original shows 160 */
        return;
    }
    int d = mx - mn;
    if (*L <= HLSMAX / 2)
        *S = (d * HLSMAX + (mx + mn) / 2) / (mx + mn);
    else
        *S = (d * HLSMAX + (2 * RGBMAX - mx - mn) / 2) / (2 * RGBMAX - mx - mn);
    int rd = ((mx - r) * (HLSMAX / 6) + d / 2) / d;
    int gd = ((mx - g) * (HLSMAX / 6) + d / 2) / d;
    int bd = ((mx - b) * (HLSMAX / 6) + d / 2) / d;
    int h;
    if (r == mx)
        h = bd - gd;
    else if (g == mx)
        h = HLSMAX / 3 + rd - bd;
    else
        h = 2 * HLSMAX / 3 + gd - rd;
    if (h < 0)
        h += HLSMAX;
    if (h >= HLSMAX)
        h -= HLSMAX;
    *H = h;
}

static int hue_to_rgb(int n1, int n2, int hue)
{
    if (hue < 0)
        hue += HLSMAX;
    if (hue > HLSMAX)
        hue -= HLSMAX;
    if (hue < HLSMAX / 6)
        return n1 + ((n2 - n1) * hue + HLSMAX / 12) / (HLSMAX / 6);
    if (hue < HLSMAX / 2)
        return n2;
    if (hue < HLSMAX * 2 / 3)
        return n1 + ((n2 - n1) * (HLSMAX * 2 / 3 - hue) + HLSMAX / 12) / (HLSMAX / 6);
    return n1;
}

static COLORREF hls_to_rgb(int h, int l, int s)
{
    if (!s) {
        int v = l * RGBMAX / HLSMAX;
        return RGB(v, v, v);
    }
    int m2 = l <= HLSMAX / 2 ? (l * (HLSMAX + s) + HLSMAX / 2) / HLSMAX : l + s - (l * s + HLSMAX / 2) / HLSMAX;
    int m1 = 2 * l - m2;
    int r = (hue_to_rgb(m1, m2, h + HLSMAX / 3) * RGBMAX + HLSMAX / 2) / HLSMAX;
    int g = (hue_to_rgb(m1, m2, h) * RGBMAX + HLSMAX / 2) / HLSMAX;
    int b = (hue_to_rgb(m1, m2, h - HLSMAX / 3) * RGBMAX + HLSMAX / 2) / HLSMAX;
    return RGB(CD_MIN(r, 255), CD_MIN(g, 255), CD_MIN(b, 255));
}

/* ------------------------------------------------------------------ geometry */
static RECT du(HWND dlg, int x, int y, int cx, int cy)
{
    RECT r = { x, y, x + cx, y + cy };
    MapDialogRect(dlg, &r);
    return r;
}

static RECT swatch(CC *c, BOOL custom, int i)
{
    RECT area = custom ? c->r_custom : c->r_basic;
    int rows = custom ? 2 : 6;
    int w = (area.right - area.left) / 8, h = (area.bottom - area.top) / rows;
    RECT r;
    SetRect(&r, area.left + (i % 8) * w, area.top + (i / 8) * h, area.left + (i % 8 + 1) * w, area.top + (i / 8 + 1) * h);
    return r;
}

static void invalidate_all(CC *c) { InvalidateRect(c->dlg, NULL, FALSE); }

/* ------------------------------------------------------------------ state */
static void show_values(CC *c)
{
    c->updating = TRUE;
    SetDlgItemInt(c->dlg, COLOR_HUE, c->h, FALSE);
    SetDlgItemInt(c->dlg, COLOR_SAT, c->s, FALSE);
    SetDlgItemInt(c->dlg, COLOR_LUM, c->l, FALSE);
    SetDlgItemInt(c->dlg, COLOR_RED, GetRValue(c->color), FALSE);
    SetDlgItemInt(c->dlg, COLOR_GREEN, GetGValue(c->color), FALSE);
    SetDlgItemInt(c->dlg, COLOR_BLUE, GetBValue(c->color), FALSE);
    c->updating = FALSE;
}

static void set_rgb(CC *c, COLORREF rgb)
{
    c->color = rgb & 0xFFFFFF;
    rgb_to_hls(c->color, &c->h, &c->l, &c->s);
    show_values(c);
    invalidate_all(c);
}

static void set_hls(CC *c, int h, int l, int s)
{
    c->h = CD_MAX(0, CD_MIN(h, HLSMAX - 1));
    c->l = CD_MAX(0, CD_MIN(l, HLSMAX));
    c->s = CD_MAX(0, CD_MIN(s, HLSMAX));
    c->color = hls_to_rgb(c->h, c->l, c->s);
    show_values(c);
    invalidate_all(c);
}

static void build_rainbow(CC *c)
{
    int w = c->r_rainbow.right - c->r_rainbow.left - 2, h = c->r_rainbow.bottom - c->r_rainbow.top - 2;
    if (w <= 0 || h <= 0)
        return;
    CD_FREE(c->rainbow);
    c->rainbow = CD_ALLOC(w * h * 4);
    if (!c->rainbow)
        return;
    c->rw = w;
    c->rh = h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            COLORREF k = hls_to_rgb(x * (HLSMAX - 1) / CD_MAX(1, w - 1), HLSMAX / 2, HLSMAX - y * HLSMAX / CD_MAX(1, h - 1));
            c->rainbow[y * w + x] = (GetRValue(k) << 16) | (GetGValue(k) << 8) | GetBValue(k);
        }
}

/* ------------------------------------------------------------------ painting */
static void fill(HDC dc, const RECT *r, COLORREF col)
{
    HBRUSH b = CreateSolidBrush(col);
    FillRect(dc, r, b);
    DeleteObject(b);
}

static void draw_swatches(CC *c, HDC dc, BOOL custom)
{
    int n = custom ? 16 : 48;
    for (int i = 0; i < n; i++) {
        RECT r = swatch(c, custom, i);
        RECT in = r;
        InflateRect(&in, -3, -3);
        DrawEdge(dc, &in, EDGE_SUNKEN, BF_RECT | BF_ADJUST);
        COLORREF col = custom ? (c->cc->lpCustColors ? c->cc->lpCustColors[i] : RGB(255, 255, 255)) : basic[i];
        fill(dc, &in, col);
        BOOL sel = custom ? c->sel_custom == i : c->sel_basic == i;
        if (sel) {
            RECT f = r;
            InflateRect(&f, -1, -1);
            HGDIOBJ op = SelectObject(dc, GetStockObject(BLACK_PEN)), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, f.left, f.top, f.right, f.bottom);
            SelectObject(dc, op);
            SelectObject(dc, ob);
            if (GetFocus() == c->dlg || TRUE) {
                SetTextColor(dc, RGB(0, 0, 0));
                SetBkColor(dc, RGB(255, 255, 255));
            }
        }
    }
}

static void draw_full(CC *c, HDC dc)
{
    /* the spectrum with its cross-hair */
    RECT r = c->r_rainbow;
    DrawEdge(dc, &r, BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    if (!c->rainbow)
        build_rainbow(c);
    if (c->rainbow) {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = c->rw;
        bi.bmiHeader.biHeight = -c->rh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        SetDIBitsToDevice(dc, r.left, r.top, c->rw, c->rh, 0, 0, 0, c->rh, c->rainbow, &bi, DIB_RGB_COLORS);
    }
    int cx = r.left + c->h * (c->rw - 1) / (HLSMAX - 1), cy = r.top + (HLSMAX - c->s) * (c->rh - 1) / HLSMAX;
    HGDIOBJ op = SelectObject(dc, GetStockObject(BLACK_PEN));
    RECT arms[4] = { { cx - 9, cy - 1, cx - 3, cy + 2 }, { cx + 4, cy - 1, cx + 10, cy + 2 },
                     { cx - 1, cy - 9, cx + 2, cy - 3 }, { cx - 1, cy + 4, cx + 2, cy + 10 } };
    for (int i = 0; i < 4; i++) {
        RECT a;
        if (IntersectRect(&a, &arms[i], &r))
            fill(dc, &a, RGB(0, 0, 0));
    }
    SelectObject(dc, op);
    /* the luminosity bar for this hue and saturation, with the pointer to its right */
    RECT lb = c->r_lum;
    lb.right -= 8;
    DrawEdge(dc, &lb, BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    int h = lb.bottom - lb.top;
    for (int y = 0; y < h; y += 2) {
        RECT s = { lb.left, lb.top + y, lb.right, lb.top + CD_MIN(y + 2, h) };
        fill(dc, &s, hls_to_rgb(c->h, HLSMAX - y * HLSMAX / CD_MAX(1, h - 1), c->s));
    }
    RECT ar = { c->r_lum.right - 7, c->r_lum.top - 4, c->r_lum.right + 1, c->r_lum.bottom + 4 };
    FillRect(dc, &ar, GetSysColorBrush(COLOR_3DFACE));
    int py = lb.top + (HLSMAX - c->l) * (h - 1) / HLSMAX;
    POINT tri[3] = { { c->r_lum.right - 7, py }, { c->r_lum.right, py - 4 }, { c->r_lum.right, py + 4 } };
    HGDIOBJ ob = SelectObject(dc, GetStockObject(BLACK_BRUSH));
    Polygon(dc, tri, 3);
    SelectObject(dc, ob);
    /* colour | solid */
    RECT cur = c->r_current;
    DrawEdge(dc, &cur, BDR_SUNKENOUTER, BF_RECT | BF_ADJUST);
    RECT left = cur, right = cur;
    left.right = right.left = (cur.left + cur.right) / 2;
    fill(dc, &left, c->color);
    fill(dc, &right, GetNearestColor(dc, c->color));
}

static void paint(CC *c, HDC dc)
{
    draw_swatches(c, dc, FALSE);
    draw_swatches(c, dc, TRUE);
    if (c->full)
        draw_full(c, dc);
}

/* ------------------------------------------------------------------ interaction */
static void mouse(CC *c, POINT pt, BOOL down, BOOL dbl)
{
    if (down) {
        for (int k = 0; k < 2; k++) {
            RECT area = k ? c->r_custom : c->r_basic;
            if (!PtInRect(&area, pt))
                continue;
            for (int i = 0; i < (k ? 16 : 48); i++) {
                RECT r = swatch(c, k, i);
                if (!PtInRect(&r, pt))
                    continue;
                if (k) {
                    c->sel_custom = i;
                    c->next_custom = i;
                    c->sel_basic = -1;
                    set_rgb(c, c->cc->lpCustColors ? c->cc->lpCustColors[i] : RGB(255, 255, 255));
                } else {
                    c->sel_basic = i;
                    c->sel_custom = -1;
                    set_rgb(c, basic[i]);
                }
                if (dbl && !c->full)
                    PostMessageA(c->dlg, WM_COMMAND, IDOK, 0);
                return;
            }
        }
    }
    if (!c->full)
        return;
    if (down) {
        RECT lum = c->r_lum;
        InflateRect(&lum, 0, 4);
        c->drag = PtInRect(&c->r_rainbow, pt) ? 1 : PtInRect(&lum, pt) ? 2 : 0;
        if (c->drag)
            SetCapture(c->dlg);
    }
    if (c->drag == 1) {
        int x = CD_MAX(0, CD_MIN(pt.x - c->r_rainbow.left - 1, c->rw - 1));
        int y = CD_MAX(0, CD_MIN(pt.y - c->r_rainbow.top - 1, c->rh - 1));
        set_hls(c, x * (HLSMAX - 1) / CD_MAX(1, c->rw - 1), c->l, HLSMAX - y * HLSMAX / CD_MAX(1, c->rh - 1));
        c->sel_basic = c->sel_custom = -1;
    } else if (c->drag == 2) {
        int h = c->r_lum.bottom - c->r_lum.top - 2;
        int y = CD_MAX(0, CD_MIN(pt.y - c->r_lum.top - 1, h - 1));
        set_hls(c, c->h, HLSMAX - y * HLSMAX / CD_MAX(1, h - 1), c->s);
        c->sel_basic = c->sel_custom = -1;
    }
}

static void expand(CC *c)
{
    if (c->full)
        return;
    c->full = TRUE;
    RECT wr;
    GetWindowRect(c->dlg, &wr);
    SetWindowPos(c->dlg, NULL, 0, 0, wr.right - wr.left + c->cx_full - c->cx_small, wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    EnableWindow(GetDlgItem(c->dlg, COLOR_MIX), FALSE);
    static const int ids[] = { COLOR_HUE, COLOR_SAT, COLOR_LUM, COLOR_RED, COLOR_GREEN, COLOR_BLUE, COLOR_ADD, COLOR_SOLID,
                               COLOR_HUEACCEL, COLOR_SATACCEL, COLOR_LUMACCEL, COLOR_REDACCEL, COLOR_GREENACCEL,
                               COLOR_BLUEACCEL, COLOR_CURRENT };
    for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++)
        ShowWindow(GetDlgItem(c->dlg, ids[i]), SW_SHOW);
    invalidate_all(c);
    SetFocus(GetDlgItem(c->dlg, COLOR_HUE));
}

static const DLGTEMPLATE *build(DLGT *t, CC *c)
{
    dt_begin(t, WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_3DLOOK, 298, 184, "Color");
    dt_item(t, WS_VISIBLE, 0, 4, 4, 140, 9, COLOR_BOX1 + 100, DT_STATIC, "&Basic colors:");
    dt_item(t, WS_VISIBLE, 0, 4, 106, 140, 9, COLOR_CUSTOM1 + 100, DT_STATIC, "&Custom colors:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 4, 146, 138, 14, COLOR_MIX, DT_BUTTON,
            "&Define Custom Colors >>");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 4, 166, 44, 14, IDOK, DT_BUTTON, "OK");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 52, 166, 44, 14, IDCANCEL, DT_BUTTON, "Cancel");
    dt_item(t, WS_TABSTOP | BS_PUSHBUTTON, 0, 100, 166, 44, 14, pshHelp, DT_BUTTON, "&Help");
    /* the "define" half, hidden until opened */
    dt_item(t, 0, 0, 152, 151, 40, 9, COLOR_SOLID, DT_STATIC, "Color|Sol&id");
    static const struct { int id, acc; const char *label; int x, y; } fields[] = {
        { COLOR_HUE, COLOR_HUEACCEL, "Hu&e:", 194, 126 }, { COLOR_SAT, COLOR_SATACCEL, "&Sat:", 194, 140 },
        { COLOR_LUM, COLOR_LUMACCEL, "&Lum:", 194, 154 }, { COLOR_RED, COLOR_REDACCEL, "&Red:", 243, 126 },
        { COLOR_GREEN, COLOR_GREENACCEL, "&Green:", 243, 140 }, { COLOR_BLUE, COLOR_BLUEACCEL, "Bl&ue:", 243, 154 },
    };
    for (int i = 0; i < 6; i++) {
        dt_item(t, SS_RIGHT, 0, fields[i].x, fields[i].y + 2, 22, 9, fields[i].acc, DT_STATIC, fields[i].label);
        dt_item(t, WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, 0, fields[i].x + 24, fields[i].y, 20, 12,
                fields[i].id, DT_EDIT, "");
    }
    dt_item(t, WS_TABSTOP | BS_PUSHBUTTON, 0, 152, 166, 142, 14, COLOR_ADD, DT_BUTTON, "&Add to Custom Colors");
    return dt_get(t);
}

static INT_PTR CALLBACK color_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    CC *c = GetPropA(dlg, ccprop);
    if (msg == WM_INITDIALOG) {
        c = (CC *)lp;
        c->dlg = dlg;
        SetPropA(dlg, ccprop, c);
        c->r_basic = du(dlg, 4, 14, 140, 86);
        c->r_custom = du(dlg, 4, 116, 140, 26);
        c->r_rainbow = du(dlg, 152, 4, 118, 116);
        c->r_lum = du(dlg, 280, 4, 16, 116);
        c->r_current = du(dlg, 152, 124, 40, 26);
        RECT small = du(dlg, 0, 0, 150, 0), full = du(dlg, 0, 0, 300, 0);
        c->cx_small = small.right;
        c->cx_full = full.right;
        CHOOSECOLORA *cc = c->cc;
        c->sel_basic = c->sel_custom = -1;
        if (cc->Flags & CC_RGBINIT) {
            for (int i = 0; i < 48; i++)
                if (basic[i] == (cc->rgbResult & 0xFFFFFF))
                    c->sel_basic = i;
            set_rgb(c, cc->rgbResult);
        } else {
            c->sel_basic = 40;
            set_rgb(c, RGB(0, 0, 0));
        }
        if (cc->Flags & CC_SHOWHELP)
            ShowWindow(GetDlgItem(dlg, pshHelp), SW_SHOW);
        if (cc->Flags & CC_PREVENTFULLOPEN)
            EnableWindow(GetDlgItem(dlg, COLOR_MIX), FALSE);
        /* collapsed to the swatches unless asked to open fully */
        RECT wr;
        GetWindowRect(dlg, &wr);
        SetWindowPos(dlg, NULL, 0, 0, wr.right - wr.left - (c->cx_full - c->cx_small), wr.bottom - wr.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if ((cc->Flags & CC_FULLOPEN) && !(cc->Flags & CC_PREVENTFULLOPEN))
            expand(c);
        cd_center(dlg, cc->hwndOwner);
        if (c->hook)
            return c->hook(dlg, msg, wp, (LPARAM)c->hook_cc);
        return TRUE;
    }
    if (!c)
        return FALSE;
    if (c->hook) {
        if (msg == c->msg_setrgb && c->msg_setrgb) {
            set_rgb(c, (COLORREF)lp);
            return TRUE;
        }
        INT_PTR r = c->hook(dlg, msg, wp, lp);
        if (r)
            return r;
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(dlg, &ps);
        paint(c, dc);
        EndPaint(dlg, &ps);
        return TRUE;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        mouse(c, pt, TRUE, msg == WM_LBUTTONDBLCLK);
        return TRUE;
    }
    case WM_MOUSEMOVE:
        if (c->drag) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            mouse(c, pt, FALSE, FALSE);
        }
        return TRUE;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (c->drag) {
            c->drag = 0;
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
        }
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK:
            if (c->hook && c->msg_ok && c->hook(dlg, c->msg_ok, 0, (LPARAM)c->hook_cc))
                return TRUE;
            c->cc->rgbResult = c->color;
            EndDialog(dlg, IDOK);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case COLOR_MIX:
            expand(c);
            return TRUE;
        case COLOR_ADD:
            if (c->cc->lpCustColors) {
                int i = c->sel_custom >= 0 ? c->sel_custom : c->next_custom;
                c->cc->lpCustColors[i] = c->color;
                c->sel_custom = i;
                c->next_custom = (i + 1) % 16;
                invalidate_all(c);
            }
            return TRUE;
        case pshHelp:
            if (c->cc->hwndOwner)
                SendMessageA(c->cc->hwndOwner, RegisterWindowMessageA(HELPMSGSTRINGA), (WPARAM)dlg, (LPARAM)c->hook_cc);
            return TRUE;
        case COLOR_HUE:
        case COLOR_SAT:
        case COLOR_LUM:
        case COLOR_RED:
        case COLOR_GREEN:
        case COLOR_BLUE:
            if (HIWORD(wp) == EN_CHANGE && !c->updating) {
                BOOL ok;
                int v = GetDlgItemInt(dlg, LOWORD(wp), &ok, FALSE);
                if (!ok)
                    return TRUE;
                int id = LOWORD(wp);
                c->updating = TRUE;
                if (id == COLOR_HUE || id == COLOR_SAT || id == COLOR_LUM) {
                    int h = c->h, l = c->l, s = c->s;
                    if (id == COLOR_HUE)
                        h = CD_MIN(v, HLSMAX - 1);
                    else if (id == COLOR_SAT)
                        s = CD_MIN(v, HLSMAX);
                    else
                        l = CD_MIN(v, HLSMAX);
                    c->h = h;
                    c->l = l;
                    c->s = s;
                    c->color = hls_to_rgb(h, l, s);
                    SetDlgItemInt(dlg, COLOR_RED, GetRValue(c->color), FALSE);
                    SetDlgItemInt(dlg, COLOR_GREEN, GetGValue(c->color), FALSE);
                    SetDlgItemInt(dlg, COLOR_BLUE, GetBValue(c->color), FALSE);
                } else {
                    int r = GetRValue(c->color), g = GetGValue(c->color), b = GetBValue(c->color);
                    v = CD_MIN(v, 255);
                    if (id == COLOR_RED)
                        r = v;
                    else if (id == COLOR_GREEN)
                        g = v;
                    else
                        b = v;
                    c->color = RGB(r, g, b);
                    rgb_to_hls(c->color, &c->h, &c->l, &c->s);
                    SetDlgItemInt(dlg, COLOR_HUE, c->h, FALSE);
                    SetDlgItemInt(dlg, COLOR_SAT, c->s, FALSE);
                    SetDlgItemInt(dlg, COLOR_LUM, c->l, FALSE);
                }
                c->updating = FALSE;
                c->sel_basic = c->sel_custom = -1;
                invalidate_all(c);
            }
            return TRUE;
        }
        break;
    case WM_DESTROY:
        RemovePropA(dlg, ccprop);
        return FALSE;
    }
    return FALSE;
}

static BOOL choose_color(CHOOSECOLORA *cc, void *hook_cc, BOOL wide)
{
    cd_set_error(0);
    if (!cc)
        return FALSE;
    if (cc->lStructSize != sizeof(CHOOSECOLORA)) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    if (!cd_owner_ok(cc->hwndOwner)) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if ((cc->Flags & CC_ENABLEHOOK) && !cc->lpfnHook) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    CC *c = CD_ALLOC(sizeof *c);
    if (!c) {
        cd_set_error(CDERR_MEMALLOCFAILURE);
        return FALSE;
    }
    c->cc = cc;
    c->hook_cc = hook_cc;
    c->hook = (cc->Flags & CC_ENABLEHOOK) ? cc->lpfnHook : NULL;
    c->msg_ok = RegisterWindowMessageA(COLOROKSTRINGA);
    c->msg_setrgb = RegisterWindowMessageA(SETRGBSTRINGA);
    DLGT t;
    memset(&t, 0, sizeof t);
    const DLGTEMPLATE *tmpl;
    HINSTANCE ti = cd_inst;
    if (cc->Flags & (CC_ENABLETEMPLATE | CC_ENABLETEMPLATEHANDLE)) {
        tmpl = cd_app_template((HINSTANCE)cc->hInstance, cc->lpTemplateName, (cc->Flags & CC_ENABLETEMPLATEHANDLE) != 0, wide);
        ti = (HINSTANCE)cc->hInstance;
    } else
        tmpl = build(&t, c);
    INT_PTR r = tmpl ? DialogBoxIndirectParamA(ti, tmpl, cc->hwndOwner, color_proc, (LPARAM)c) : -1;
    dt_free(&t);
    CD_FREE(c->rainbow);
    CD_FREE(c);
    if (r == -1 && !CommDlgExtendedError())
        cd_set_error(CDERR_DIALOGFAILURE);
    return r == IDOK;
}

BOOL WINAPI ChooseColorA(LPCHOOSECOLORA cc) { return choose_color(cc, cc, FALSE); }

/* CHOOSECOLORW differs only in the template name */
BOOL WINAPI ChooseColorW(LPCHOOSECOLORW cc) { return choose_color((CHOOSECOLORA *)cc, cc, TRUE); }
