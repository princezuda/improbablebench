/* ToolbarWindow32: a strip of bitmap buttons (push, check, check groups,
 * drop-downs, separators) with optional text labels, tooltips, wrapping,
 * flat hot-tracking (TBSTYLE_FLAT) and the built-in standard, view and
 * history images. Buttons send WM_COMMAND to the owner like menu items. */
#include "cc.h"

typedef struct {
    int bitmap;
    int cmd;
    BYTE state, style;
    DWORD_PTR data;
    INT_PTR string;         /* index into the string pool, or -1 */
    char *text;             /* own text (TB_SETBUTTONINFO or a string pointer) */
    int cx;                 /* explicit width (TBBUTTONINFO), 0 = default */
    RECT rc;
} TBTN;

typedef struct {
    HINSTANCE inst;
    UINT_PTR id;
    int first, count;
} TBSRC;

typedef struct {
    TBTN *b;
    int n;
    char **strings;
    int nstrings;
    HIMAGELIST il;          /* the list images are drawn from */
    BOOL own_il;
    HIMAGELIST hot_il, dis_il;
    TBSRC *src;
    int nsrc;
    int bmp_cx, bmp_cy;
    int btn_cx, btn_cy;     /* explicit TB_SETBUTTONSIZE, 0 = computed */
    int cur_cx, cur_cy;     /* computed button size */
    int structsize;
    HWND notify, tooltips;
    int pressed;            /* index held with the mouse, -1 */
    BOOL pressed_in;
    int hot;
    int rows;
    int indent;
    int maxtextrows;
    DWORD exstyle;
    HFONT font;
    BOOL unicode_parent;
    BOOL in_size;
    BOOL tracking_leave;
    DWORD drawtextflags;
} TOOLBAR;

#define SEP_W 8

static BOOL flat(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & TBSTYLE_FLAT) != 0; }
static BOOL list(HWND h) { return (GetWindowLongA(h, GWL_STYLE) & TBSTYLE_LIST) != 0; }

static const char *btn_text(TOOLBAR *t, TBTN *b)
{
    if (b->text)
        return b->text;
    if (b->string >= 0 && b->string < t->nstrings)
        return t->strings[b->string];
    return NULL;
}

static BOOL any_text(TOOLBAR *t)
{
    if (!t->maxtextrows)
        return FALSE;
    for (int i = 0; i < t->n; i++)
        if (!(t->b[i].style & TBSTYLE_SEP) && btn_text(t, &t->b[i]))
            return TRUE;
    return FALSE;
}

static int text_h(HWND h, TOOLBAR *t) { return cc_font_height(h, t->font); }

static void compute_size(HWND h, TOOLBAR *t)
{
    int w = t->bmp_cx + 7, ht = t->bmp_cy + 7;
    if (any_text(t)) {
        HDC dc = GetDC(h);
        HGDIOBJ o = SelectObject(dc, t->font ? t->font : cc_gui_font());
        int tw = 0;
        for (int i = 0; i < t->n; i++)
            if (!(t->b[i].style & TBSTYLE_SEP)) {
                const char *s = btn_text(t, &t->b[i]);
                if (s)
                    tw = CC_MAX(tw, cc_text_width(dc, s));
            }
        SelectObject(dc, o);
        ReleaseDC(h, dc);
        if (list(h)) {
            w = t->bmp_cx + tw + 7 + 6;
        } else {
            w = CC_MAX(w, tw + 6);
            ht += text_h(h, t) + 1;
        }
    }
    t->cur_cx = t->btn_cx ? t->btn_cx : w;
    t->cur_cy = t->btn_cy ? t->btn_cy : ht;
}

static int dd_arrow_w(TOOLBAR *t, TBTN *b)
{
    return (b->style & TBSTYLE_DROPDOWN) && (t->exstyle & TBSTYLE_EX_DRAWDDARROWS) ? 14 : 0;
}

static int btn_width(HWND h, TOOLBAR *t, TBTN *b)
{
    if (b->style & TBSTYLE_SEP)
        return b->bitmap > 0 ? b->bitmap : SEP_W;
    if (b->cx)
        return b->cx;
    int w = t->cur_cx;
    if ((b->style & TBSTYLE_AUTOSIZE) && list(h)) {
        const char *s = btn_text(t, b);
        HDC dc = GetDC(h);
        HGDIOBJ o = SelectObject(dc, t->font ? t->font : cc_gui_font());
        w = t->bmp_cx + 7 + (s ? cc_text_width(dc, s) + 6 : 0);
        SelectObject(dc, o);
        ReleaseDC(h, dc);
    }
    return w + dd_arrow_w(t, b);
}

static void layout(HWND h, TOOLBAR *t)
{
    compute_size(h, t);
    RECT rc;
    GetClientRect(h, &rc);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    BOOL wrap = (style & TBSTYLE_WRAPABLE) != 0;
    int top = 2;
    int x = t->indent, y = top;
    t->rows = 1;
    BOOL row_empty = TRUE;
    for (int i = 0; i < t->n; i++) {
        TBTN *b = &t->b[i];
        if (b->state & TBSTATE_HIDDEN) {
            SetRectEmpty(&b->rc);
            continue;
        }
        int w = btn_width(h, t, b);
        if (wrap && !row_empty && x + w > rc.right && !(b->style & TBSTYLE_SEP)) {
            x = t->indent;
            y += t->cur_cy;
            t->rows++;
            row_empty = TRUE;
        }
        SetRect(&b->rc, x, y, x + w, y + t->cur_cy);
        x += w;
        row_empty = FALSE;
        if ((b->state & TBSTATE_WRAP) && i < t->n - 1) {
            x = t->indent;
            y += t->cur_cy;
            if (b->style & TBSTYLE_SEP)
                y += w * 2 / 3;   /* a wrapping separator adds a gap between the rows */
            t->rows++;
            row_empty = TRUE;
        }
    }
    /* keep the tooltip tools on top of their buttons */
    if (t->tooltips)
        for (int i = 0; i < t->n; i++) {
            TBTN *b = &t->b[i];
            if (b->style & TBSTYLE_SEP)
                continue;
            TTTOOLINFOA ti;
            memset(&ti, 0, sizeof ti);
            ti.cbSize = sizeof ti;
            ti.hwnd = h;
            ti.uId = b->cmd;
            ti.rect = b->rc;
            SendMessageA(t->tooltips, TTM_NEWTOOLRECTA, 0, (LPARAM)&ti);
        }
}

static int total_height(HWND h, TOOLBAR *t)
{
    int bottom = 0;
    for (int i = 0; i < t->n; i++)
        if (!(t->b[i].state & TBSTATE_HIDDEN))
            bottom = CC_MAX(bottom, t->b[i].rc.bottom);
    if (!bottom)
        bottom = 2 + t->cur_cy;
    return bottom + 2;
}

static void autosize(HWND h, TOOLBAR *t)
{
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    layout(h, t);
    if ((style & CCS_NORESIZE) == CCS_NORESIZE)
        return;
    HWND p = GetParent(h);
    if (!p)
        return;
    RECT pr, wr;
    GetClientRect(p, &pr);
    GetWindowRect(h, &wr);
    MapWindowPoints(NULL, p, (POINT *)&wr, 2);
    int ht = total_height(h, t);
    /* the window's non-client border counts too */
    RECT cr;
    GetClientRect(h, &cr);
    ht += (wr.bottom - wr.top) - cr.bottom;
    t->in_size = TRUE;
    if (style & CCS_NOPARENTALIGN)
        SetWindowPos(h, NULL, 0, 0, (style & CCS_NORESIZE) ? wr.right - wr.left : pr.right, ht,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    else {
        int y = (style & CCS_BOTTOM) == CCS_BOTTOM ? pr.bottom - ht : 0;
        SetWindowPos(h, NULL, 0, y, pr.right, ht, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    t->in_size = FALSE;
    layout(h, t);
}

static int index_of_cmd(TOOLBAR *t, int cmd)
{
    for (int i = 0; i < t->n; i++)
        if (t->b[i].cmd == cmd)
            return i;
    return -1;
}

static int hit(TOOLBAR *t, POINT pt)
{
    for (int i = 0; i < t->n; i++)
        if (!(t->b[i].state & TBSTATE_HIDDEN) && PtInRect(&t->b[i].rc, pt))
            return i;
    return -1;
}

static void inval(HWND h, TOOLBAR *t, int i)
{
    if (i >= 0 && i < t->n)
        InvalidateRect(h, &t->b[i].rc, TRUE);
}

/* ------------------------------------------------------------------ painting */
static void draw_arrow(HDC dc, int x, int y, BOOL disabled)
{
    COLORREF c = GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_BTNTEXT);
    for (int k = 0; k < 3; k++) {
        RECT r = { x + k, y + k, x + 5 - k, y + k + 1 };
        cc_fill(dc, &r, c);
    }
}

static void draw_button(HWND h, TOOLBAR *t, HDC dc, int i)
{
    TBTN *b = &t->b[i];
    RECT r = b->rc;
    if (IsRectEmpty(&r))
        return;
    BOOL fl = flat(h);
    if (b->style & TBSTYLE_SEP) {
        if (fl && !(b->state & TBSTATE_WRAP)) {
            RECT s = { r.left + (r.right - r.left) / 2 - 1, r.top, 0, r.bottom };
            s.right = s.left + 2;
            DrawEdge(dc, &s, EDGE_ETCHED, BF_LEFT);
        }
        return;
    }
    BOOL enabled = (b->state & TBSTATE_ENABLED) != 0;
    BOOL pressed = (b->state & TBSTATE_PRESSED) != 0;
    BOOL checked = (b->state & TBSTATE_CHECKED) != 0;
    BOOL indet = (b->state & TBSTATE_INDETERMINATE) != 0;
    BOOL hot = fl && i == t->hot && enabled;
    int ddw = dd_arrow_w(t, b);
    RECT face = r;
    face.right -= ddw;
    if (!(GetWindowLongA(h, GWL_STYLE) & TBSTYLE_TRANSPARENT) || !fl)
        cc_fill_sys(dc, &r, COLOR_3DFACE);
    if (checked && !pressed) {
        RECT d = face;
        InflateRect(&d, -2, -2);
        cc_draw_dither(dc, &d, GetSysColor(COLOR_3DFACE), GetSysColor(COLOR_3DHILIGHT));
    }
    if (fl) {
        if (pressed || checked)
            DrawEdge(dc, &face, BDR_SUNKENOUTER, BF_RECT);
        else if (hot)
            DrawEdge(dc, &face, BDR_RAISEDINNER, BF_RECT);
    } else
        DrawEdge(dc, &face, (pressed || checked) ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT | BF_SOFT);
    if (ddw) {
        RECT a = r;
        a.left = face.right;
        if (!fl)
            DrawEdge(dc, &a, EDGE_RAISED, BF_RECT | BF_SOFT);
        else if (hot || pressed)
            DrawEdge(dc, &a, BDR_RAISEDINNER, BF_RECT);
        draw_arrow(dc, a.left + (a.right - a.left - 5) / 2, a.top + (a.bottom - a.top - 3) / 2, !enabled);
    }
    int off = (pressed || checked) ? 1 : 0;
    const char *text = t->maxtextrows ? btn_text(t, b) : NULL;
    BOOL lst = list(h);
    int ix, iy;
    if (lst) {
        ix = face.left + 3;
        iy = face.top + (face.bottom - face.top - t->bmp_cy) / 2;
    } else {
        ix = face.left + (face.right - face.left - t->bmp_cx) / 2;
        iy = face.top + 3;
        if (!text)
            iy = face.top + (face.bottom - face.top - t->bmp_cy) / 2;
    }
    HIMAGELIST il = hot && t->hot_il ? t->hot_il : t->il;
    if (il && b->bitmap >= 0 && b->bitmap != I_IMAGENONE) {
        if (!enabled && t->dis_il)
            ImageList_Draw(t->dis_il, b->bitmap, dc, ix + off, iy + off, ILD_TRANSPARENT);
        else
            imagelist_draw_state(il, b->bitmap, dc, ix + off, iy + off, ILD_NORMAL, !enabled || indet);
    }
    if (text) {
        RECT tr = face;
        UINT fmt = DT_SINGLELINE | DT_END_ELLIPSIS | ((b->style & TBSTYLE_NOPREFIX) ? DT_NOPREFIX : 0);
        if (lst) {
            tr.left = ix + t->bmp_cx + 3;
            fmt |= DT_LEFT | DT_VCENTER;
        } else {
            tr.top = iy + t->bmp_cy + 1;
            tr.bottom = face.bottom - 2;
            InflateRect(&tr, -2, 0);
            fmt |= DT_CENTER | DT_TOP;
        }
        OffsetRect(&tr, off, off);
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        cc_draw_text(dc, text, &tr, fmt, !enabled);
    }
}

static void toolbar_paint(HWND h, HDC dc, TOOLBAR *t, const RECT *upd)
{
    RECT rc;
    GetClientRect(h, &rc);
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    NMCUSTOMDRAW cd;
    memset(&cd, 0, sizeof cd);
    cd.hdc = dc;
    cd.rc = rc;
    cd.dwDrawStage = CDDS_PREERASE;
    LRESULT cdr = (style & TBSTYLE_CUSTOMERASE) ? cc_notify(h, t->notify, NM_CUSTOMDRAW, &cd.hdr) : 0;
    if (!(cdr & CDRF_SKIPDEFAULT) && !((style & TBSTYLE_TRANSPARENT) && flat(h)))
        cc_fill_sys(dc, &rc, COLOR_3DFACE);
    if (!(style & CCS_NODIVIDER)) {
        RECT d = rc;
        d.bottom = 2;
        DrawEdge(dc, &d, EDGE_ETCHED, BF_TOP);
    }
    HGDIOBJ of = SelectObject(dc, t->font ? t->font : cc_gui_font());
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < t->n; i++) {
        RECT x;
        if (!upd || IntersectRect(&x, upd, &t->b[i].rc))
            draw_button(h, t, dc, i);
    }
    SelectObject(dc, of);
}

/* ------------------------------------------------------------------ images and strings */
static void ensure_il(TOOLBAR *t)
{
    if (!t->il) {
        t->il = ImageList_Create(t->bmp_cx, t->bmp_cy, ILC_MASK | ILC_COLOR32, 16, 16);
        t->own_il = TRUE;
    }
}

static int add_bitmap(HWND h, TOOLBAR *t, int count, const TBADDBITMAP *ab)
{
    if (!ab)
        return -1;
    for (int i = 0; i < t->nsrc; i++)
        if (t->src[i].inst == ab->hInst && t->src[i].id == ab->nID && ab->hInst)
            return t->src[i].first;
    ensure_il(t);
    if (!t->il)
        return -1;
    int first = -1, n = 0;
    if (ab->hInst == HINST_COMMCTRL) {
        first = cc_std_images((int)ab->nID, t->il);
        n = cc_std_count((int)ab->nID);
    } else {
        HBITMAP bm = ab->hInst ? (HBITMAP)LoadImageA(ab->hInst, (LPCSTR)ab->nID, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION)
                               : (HBITMAP)ab->nID;
        if (!bm)
            return -1;
        BITMAP info;
        GetObjectA(bm, sizeof info, &info);
        first = ImageList_AddMasked(t->il, bm, RGB(192, 192, 192));
        n = info.bmWidth / t->bmp_cx;
        if (ab->hInst)
            DeleteObject(bm);
    }
    if (first < 0)
        return -1;
    (void)count;
    TBSRC *ns = CC_REALLOC(t->src, (t->nsrc + 1) * sizeof(TBSRC));
    if (ns) {
        t->src = ns;
        t->src[t->nsrc].inst = ab->hInst;
        t->src[t->nsrc].id = ab->nID;
        t->src[t->nsrc].first = first;
        t->src[t->nsrc].count = n;
        t->nsrc++;
    }
    InvalidateRect(h, NULL, TRUE);
    return first;
}

static int add_string(TOOLBAR *t, const char *s)
{
    char **n = CC_REALLOC(t->strings, (t->nstrings + 1) * sizeof(char *));
    if (!n)
        return -1;
    t->strings = n;
    t->strings[t->nstrings] = cc_strdup(s);
    return t->nstrings++;
}

static LRESULT add_strings(HWND h, TOOLBAR *t, WPARAM wp, LPARAM lp, BOOL wide)
{
    int first = -1;
    if (wp) {
        char buf[1024];
        int len = LoadStringA((HINSTANCE)wp, (UINT)lp, buf, sizeof buf);
        if (len <= 0)
            return -1;
        /* the last character separates the strings */
        char sep = buf[len - 1];
        char *p = buf;
        for (int i = 0; i < len; i++)
            if (buf[i] == sep) {
                buf[i] = 0;
                int k = add_string(t, p);
                if (first < 0)
                    first = k;
                p = buf + i + 1;
            }
    } else if (lp) {
        if (wide) {
            for (const WCHAR *w = (const WCHAR *)lp; *w; w += lstrlenW(w) + 1) {
                char *a = cc_strdup_w(w);
                int k = add_string(t, a ? a : "");
                CC_FREE(a);
                if (first < 0)
                    first = k;
            }
        } else
            for (const char *s = (const char *)lp; *s; s += lstrlenA(s) + 1) {
                int k = add_string(t, s);
                if (first < 0)
                    first = k;
            }
    }
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
    return first;
}

/* ------------------------------------------------------------------ buttons */
static void read_button(TOOLBAR *t, TBTN *d, const BYTE *src, BOOL wide)
{
    const TBBUTTON *s = (const TBBUTTON *)src;
    memset(d, 0, sizeof *d);
    d->bitmap = s->iBitmap;
    d->cmd = s->idCommand;
    d->state = s->fsState;
    d->style = s->fsStyle;
    d->string = -1;
    if (t->structsize >= 16)
        d->data = *(const DWORD_PTR *)(src + 12);
    if (t->structsize >= 20) {
        INT_PTR is = *(const INT_PTR *)(src + 16);
        if (is >= 0 && is < 0x10000)
            d->string = is;
        else if (is != -1 && is)
            d->text = wide ? cc_strdup_w((const WCHAR *)is) : cc_strdup((const char *)is);
    }
}

static void tool_add(HWND h, TOOLBAR *t, TBTN *b)
{
    if (!t->tooltips || (b->style & TBSTYLE_SEP))
        return;
    TTTOOLINFOA ti;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = sizeof ti;
    ti.hwnd = h;
    ti.uId = b->cmd;
    ti.rect = b->rc;
    ti.lpszText = LPSTR_TEXTCALLBACKA;
    SendMessageA(t->tooltips, TTM_ADDTOOLA, 0, (LPARAM)&ti);
}

static void tool_del(HWND h, TOOLBAR *t, TBTN *b)
{
    if (!t->tooltips || (b->style & TBSTYLE_SEP))
        return;
    TTTOOLINFOA ti;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = sizeof ti;
    ti.hwnd = h;
    ti.uId = b->cmd;
    SendMessageA(t->tooltips, TTM_DELTOOLA, 0, (LPARAM)&ti);
}

static BOOL insert_buttons(HWND h, TOOLBAR *t, int at, int count, const BYTE *src, BOOL wide)
{
    if (count <= 0 || !src)
        return FALSE;
    if (at < 0 || at > t->n)
        at = t->n;
    TBTN *nb = CC_REALLOC(t->b, (t->n + count) * sizeof(TBTN));
    if (!nb)
        return FALSE;
    t->b = nb;
    memmove(&t->b[at + count], &t->b[at], (t->n - at) * sizeof(TBTN));
    for (int i = 0; i < count; i++) {
        read_button(t, &t->b[at + i], src + i * t->structsize, wide);
        tool_add(h, t, &t->b[at + i]);
    }
    t->n += count;
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
    return TRUE;
}

static BOOL delete_button(HWND h, TOOLBAR *t, int i)
{
    if (i < 0 || i >= t->n)
        return FALSE;
    tool_del(h, t, &t->b[i]);
    CC_FREE(t->b[i].text);
    memmove(&t->b[i], &t->b[i + 1], (t->n - i - 1) * sizeof(TBTN));
    t->n--;
    if (t->hot == i)
        t->hot = -1;
    if (t->pressed == i)
        t->pressed = -1;
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
    return TRUE;
}

static void write_button(TOOLBAR *t, TBTN *b, BYTE *dst)
{
    TBBUTTON *d = (TBBUTTON *)dst;
    d->iBitmap = b->bitmap;
    d->idCommand = b->cmd;
    d->fsState = b->state;
    d->fsStyle = b->style;
    d->bReserved[0] = d->bReserved[1] = 0;
    if (t->structsize >= 16)
        *(DWORD_PTR *)(dst + 12) = b->data;
    if (t->structsize >= 20)
        *(INT_PTR *)(dst + 16) = b->text ? (INT_PTR)b->text : b->string;
}

static void set_state(HWND h, TOOLBAR *t, int i, BYTE st)
{
    if (t->b[i].state == st)
        return;
    BOOL relayout = (t->b[i].state ^ st) & (TBSTATE_HIDDEN | TBSTATE_WRAP);
    t->b[i].state = st;
    if (relayout) {
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
    } else
        inval(h, t, i);
}

/* the checked button of a group of TBSTYLE_GROUP|TBSTYLE_CHECK neighbours */
static void check_in_group(HWND h, TOOLBAR *t, int i)
{
    int lo = i, hi = i;
    while (lo > 0 && (t->b[lo - 1].style & TBSTYLE_CHECKGROUP) == TBSTYLE_CHECKGROUP)
        lo--;
    while (hi < t->n - 1 && (t->b[hi + 1].style & TBSTYLE_CHECKGROUP) == TBSTYLE_CHECKGROUP)
        hi++;
    for (int k = lo; k <= hi; k++)
        if (k != i && (t->b[k].state & TBSTATE_CHECKED))
            set_state(h, t, k, t->b[k].state & ~TBSTATE_CHECKED);
    set_state(h, t, i, t->b[i].state | TBSTATE_CHECKED);
}

static LRESULT tb_notify(HWND h, TOOLBAR *t, UINT code, int i)
{
    NMTOOLBARA nm;
    memset(&nm, 0, sizeof nm);
    if (i >= 0 && i < t->n) {
        nm.iItem = t->b[i].cmd;
        TBTN *b = &t->b[i];
        nm.tbButton.iBitmap = b->bitmap;
        nm.tbButton.idCommand = b->cmd;
        nm.tbButton.fsState = b->state;
        nm.tbButton.fsStyle = b->style;
        nm.tbButton.dwData = b->data;
        nm.tbButton.iString = b->string;
        nm.rcButton = b->rc;
    }
    return cc_notify(h, t->notify, code, &nm.hdr);
}

static void set_hot(HWND h, TOOLBAR *t, int i)
{
    if (i == t->hot)
        return;
    int o = t->hot;
    t->hot = i;
    inval(h, t, o);
    inval(h, t, i);
    if (i >= 0 && !t->tracking_leave) {
        TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, h, 0 };
        t->tracking_leave = TrackMouseEvent(&tme);
    }
}

static LRESULT get_button_text(TOOLBAR *t, int cmd, char *buf, BOOL wide)
{
    int i = index_of_cmd(t, cmd);
    if (i < 0)
        return -1;
    const char *s = btn_text(t, &t->b[i]);
    if (!s)
        return -1;
    if (buf) {
        if (wide)
            MultiByteToWideChar(CP_ACP, 0, s, -1, (WCHAR *)buf, lstrlenA(s) + 1);
        else
            lstrcpyA(buf, s);
    }
    return lstrlenA(s);
}

static LRESULT button_info(HWND h, TOOLBAR *t, WPARAM wp, TBBUTTONINFOA *bi, BOOL set, BOOL wide)
{
    if (!bi || bi->cbSize < sizeof(TBBUTTONINFOA))
        return set ? FALSE : -1;
    int i = (bi->dwMask & TBIF_BYINDEX) ? (int)wp : index_of_cmd(t, (int)wp);
    if (i < 0 || i >= t->n)
        return set ? FALSE : -1;
    TBTN *b = &t->b[i];
    if (!set) {
        if (bi->dwMask & TBIF_COMMAND)
            bi->idCommand = b->cmd;
        if (bi->dwMask & TBIF_IMAGE)
            bi->iImage = b->bitmap;
        if (bi->dwMask & TBIF_STATE)
            bi->fsState = b->state;
        if (bi->dwMask & TBIF_STYLE)
            bi->fsStyle = b->style;
        if (bi->dwMask & TBIF_LPARAM)
            bi->lParam = b->data;
        if (bi->dwMask & TBIF_SIZE)
            bi->cx = (WORD)(b->rc.right - b->rc.left);
        if ((bi->dwMask & TBIF_TEXT) && bi->pszText && bi->cchText > 0) {
            const char *s = btn_text(t, b);
            if (wide)
                cc_a2w(s ? s : "", (WCHAR *)bi->pszText, bi->cchText);
            else
                lstrcpynA(bi->pszText, s ? s : "", bi->cchText);
        }
        return i;
    }
    if (bi->dwMask & TBIF_COMMAND)
        b->cmd = bi->idCommand;
    if (bi->dwMask & TBIF_IMAGE)
        b->bitmap = bi->iImage;
    if (bi->dwMask & TBIF_STATE)
        b->state = bi->fsState;
    if (bi->dwMask & TBIF_STYLE)
        b->style = bi->fsStyle;
    if (bi->dwMask & TBIF_LPARAM)
        b->data = bi->lParam;
    if (bi->dwMask & TBIF_SIZE)
        b->cx = bi->cx;
    if (bi->dwMask & TBIF_TEXT) {
        CC_FREE(b->text);
        b->text = wide ? cc_strdup_w((const WCHAR *)bi->pszText) : cc_strdup(bi->pszText);
    }
    layout(h, t);
    InvalidateRect(h, NULL, TRUE);
    return TRUE;
}

static LRESULT CALLBACK toolbar_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    TOOLBAR *t = CC_GETSTATE(h);
    if (!t && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        t = CC_ALLOC(sizeof *t);
        if (!t)
            return FALSE;
        t->bmp_cx = 16;
        t->bmp_cy = 15;
        t->structsize = sizeof(TBBUTTON);
        t->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        t->pressed = t->hot = -1;
        t->maxtextrows = 1;
        t->rows = 1;
        CC_SETSTATE(h, t);
        break;
    case WM_CREATE:
        t->unicode_parent = cc_parent_unicode(h, t->notify);
        if (GetWindowLongA(h, GWL_STYLE) & TBSTYLE_TOOLTIPS) {
            t->tooltips = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0, 0,
                                          h, NULL, cc_inst, NULL);
            NMTOOLTIPSCREATED nm;
            nm.hwndToolTips = t->tooltips;
            cc_notify(h, t->notify, NM_TOOLTIPSCREATED, &nm.hdr);
        }
        compute_size(h, t);
        return 0;
    case WM_NCDESTROY:
        for (int i = 0; i < t->n; i++)
            CC_FREE(t->b[i].text);
        CC_FREE(t->b);
        for (int i = 0; i < t->nstrings; i++)
            CC_FREE(t->strings[i]);
        CC_FREE(t->strings);
        CC_FREE(t->src);
        if (t->own_il && t->il)
            ImageList_Destroy(t->il);
        if (t->tooltips)
            DestroyWindow(t->tooltips);
        CC_FREE(t);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        toolbar_paint(h, dc, t, NULL);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (!t->in_size) {
            if (GetWindowLongA(h, GWL_STYLE) & TBSTYLE_WRAPABLE)
                layout(h, t);
            /* applications forward their WM_SIZE here: realign to the parent */
            DWORD style = GetWindowLongA(h, GWL_STYLE);
            if ((style & CCS_NORESIZE) != CCS_NORESIZE && !(style & CCS_NOPARENTALIGN))
                autosize(h, t);
            InvalidateRect(h, NULL, TRUE);
        }
        return 0;
    case WM_SETFONT:
        t->font = (HFONT)wp;
        layout(h, t);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)t->font;
    case WM_NOTIFYFORMAT:
        if ((HWND)wp == t->tooltips)
            return t->unicode_parent ? NFR_UNICODE : NFR_ANSI;
        if (lp == NF_REQUERY)
            t->unicode_parent = cc_parent_unicode(h, t->notify);
        return t->unicode_parent ? NFR_UNICODE : NFR_ANSI;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        /* tooltip text requests go to the owner, which knows the button commands */
        if (nm && nm->hwndFrom == t->tooltips && t->notify)
            return SendMessageA(t->notify, WM_NOTIFY, wp, lp);
        return 0;
    }
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        if (t->tooltips) {
            MSG m = { h, msg, wp, lp };
            SendMessageA(t->tooltips, TTM_RELAYEVENT, 0, (LPARAM)&m);
        }
        break;
    }
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        int i = hit(t, pt);
        if (i < 0 || (t->b[i].style & TBSTYLE_SEP) || !(t->b[i].state & TBSTATE_ENABLED))
            return 0;
        TBTN *b = &t->b[i];
        if (b->style & TBSTYLE_DROPDOWN) {
            int ddw = dd_arrow_w(t, b);
            if (!ddw || pt.x >= b->rc.right - ddw) {
                int cmd = b->cmd;
                set_state(h, t, i, b->state | TBSTATE_PRESSED);
                UpdateWindow(h);
                LRESULT r = tb_notify(h, t, TBN_DROPDOWN, i);
                /* the handler may have changed the buttons: find it again */
                i = index_of_cmd(t, cmd);
                if (i < 0)
                    return 0;
                set_state(h, t, i, t->b[i].state & ~TBSTATE_PRESSED);
                if (r != TBDDRET_TREATPRESSED)
                    return 0;
            }
        }
        t->pressed = i;
        t->pressed_in = TRUE;
        set_state(h, t, i, t->b[i].state | TBSTATE_PRESSED);
        SetCapture(h);
        tb_notify(h, t, TBN_BEGINDRAG, i);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (t->pressed >= 0) {
            BOOL in = PtInRect(&t->b[t->pressed].rc, pt);
            if (in != t->pressed_in) {
                t->pressed_in = in;
                set_state(h, t, t->pressed,
                          in ? t->b[t->pressed].state | TBSTATE_PRESSED : t->b[t->pressed].state & ~TBSTATE_PRESSED);
            }
        } else if (flat(h)) {
            int i = hit(t, pt);
            if (i >= 0 && ((t->b[i].style & TBSTYLE_SEP) || !(t->b[i].state & TBSTATE_ENABLED)))
                i = -1;
            set_hot(h, t, i);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        t->tracking_leave = FALSE;
        set_hot(h, t, -1);
        return 0;
    case WM_LBUTTONUP: {
        if (t->pressed < 0)
            return 0;
        int i = t->pressed;
        BOOL in = t->pressed_in;
        t->pressed = -1;
        ReleaseCapture();
        TBTN *b = &t->b[i];
        set_state(h, t, i, b->state & ~TBSTATE_PRESSED);
        tb_notify(h, t, TBN_ENDDRAG, i);
        if (!in)
            return 0;
        if ((b->style & TBSTYLE_CHECKGROUP) == TBSTYLE_CHECKGROUP)
            check_in_group(h, t, i);
        else if (b->style & TBSTYLE_CHECK)
            set_state(h, t, i, b->state ^ TBSTATE_CHECKED);
        NMHDR nm;
        cc_notify(h, t->notify, NM_CLICK, &nm);
        if (t->notify)
            SendMessageA(t->notify, WM_COMMAND, MAKEWPARAM(b->cmd, BN_CLICKED), (LPARAM)h);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (t->pressed >= 0 && (HWND)lp != h) {
            int i = t->pressed;
            t->pressed = -1;
            set_state(h, t, i, t->b[i].state & ~TBSTATE_PRESSED);
        }
        return 0;
    case WM_RBUTTONUP: {
        NMHDR nm;
        cc_notify(h, t->notify, NM_RCLICK, &nm);
        return 0;
    }
    }
    switch (msg) {
    case TB_BUTTONSTRUCTSIZE:
        t->structsize = (int)wp < 12 ? 12 : (int)wp;
        return 0;
    case TB_ADDBITMAP:
        return add_bitmap(h, t, (int)wp, (const TBADDBITMAP *)lp);
    case TB_REPLACEBITMAP: {
        TBREPLACEBITMAP *rb = (TBREPLACEBITMAP *)lp;
        if (!rb)
            return FALSE;
        for (int i = 0; i < t->nsrc; i++)
            if (t->src[i].inst == rb->hInstOld && t->src[i].id == rb->nIDOld) {
                HBITMAP bm = rb->hInstNew ? (HBITMAP)LoadImageA(rb->hInstNew, (LPCSTR)rb->nIDNew, IMAGE_BITMAP, 0, 0,
                                                                 LR_CREATEDIBSECTION)
                                          : (HBITMAP)rb->nIDNew;
                if (!bm)
                    return FALSE;
                HIMAGELIST tmp = ImageList_Create(t->bmp_cx, t->bmp_cy, ILC_MASK | ILC_COLOR32, rb->nButtons, 1);
                ImageList_AddMasked(tmp, bm, RGB(192, 192, 192));
                for (int k = 0; k < t->src[i].count && k < ImageList_GetImageCount(tmp); k++)
                    ImageList_Copy(t->il, t->src[i].first + k, tmp, k, ILCF_MOVE);
                ImageList_Destroy(tmp);
                if (rb->hInstNew)
                    DeleteObject(bm);
                t->src[i].inst = rb->hInstNew;
                t->src[i].id = rb->nIDNew;
                InvalidateRect(h, NULL, TRUE);
                return TRUE;
            }
        return FALSE;
    }
    case TB_LOADIMAGES: {
        TBADDBITMAP ab = { (HINSTANCE)lp, wp };
        return add_bitmap(h, t, 0, &ab);
    }
    case TB_ADDBUTTONSA:
        return insert_buttons(h, t, t->n, (int)wp, (const BYTE *)lp, FALSE);
    case TB_ADDBUTTONSW:
        return insert_buttons(h, t, t->n, (int)wp, (const BYTE *)lp, TRUE);
    case TB_INSERTBUTTONA:
        return insert_buttons(h, t, (int)wp, 1, (const BYTE *)lp, FALSE);
    case TB_INSERTBUTTONW:
        return insert_buttons(h, t, (int)wp, 1, (const BYTE *)lp, TRUE);
    case TB_DELETEBUTTON:
        return delete_button(h, t, (int)wp);
    case TB_GETBUTTON:
        if ((int)wp < 0 || (int)wp >= t->n || !lp)
            return FALSE;
        write_button(t, &t->b[wp], (BYTE *)lp);
        return TRUE;
    case TB_BUTTONCOUNT:
        return t->n;
    case TB_COMMANDTOINDEX:
        return index_of_cmd(t, (int)wp);
    case TB_SETCMDID:
        if ((int)wp < 0 || (int)wp >= t->n)
            return FALSE;
        t->b[wp].cmd = (int)lp;
        return TRUE;
    case TB_MOVEBUTTON: {
        int from = (int)wp, to = (int)lp;
        if (from < 0 || from >= t->n || to < 0 || to >= t->n)
            return FALSE;
        TBTN b = t->b[from];
        memmove(&t->b[from], &t->b[from + 1], (t->n - from - 1) * sizeof(TBTN));
        memmove(&t->b[to + 1], &t->b[to], (t->n - 1 - to) * sizeof(TBTN));
        t->b[to] = b;
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    case TB_SETSTATE: {
        int i = index_of_cmd(t, (int)wp);
        if (i < 0)
            return FALSE;
        set_state(h, t, i, (BYTE)LOWORD(lp));
        return TRUE;
    }
    case TB_GETSTATE: {
        int i = index_of_cmd(t, (int)wp);
        return i < 0 ? -1 : t->b[i].state;
    }
    case TB_CHECKBUTTON:
    case TB_ENABLEBUTTON:
    case TB_PRESSBUTTON:
    case TB_HIDEBUTTON:
    case TB_INDETERMINATE:
    case TB_MARKBUTTON: {
        int i = index_of_cmd(t, (int)wp);
        if (i < 0)
            return FALSE;
        BYTE bit = msg == TB_CHECKBUTTON ? TBSTATE_CHECKED : msg == TB_ENABLEBUTTON ? TBSTATE_ENABLED :
                   msg == TB_PRESSBUTTON ? TBSTATE_PRESSED : msg == TB_HIDEBUTTON ? TBSTATE_HIDDEN :
                   msg == TB_INDETERMINATE ? TBSTATE_INDETERMINATE : TBSTATE_MARKED;
        BOOL on = LOWORD(lp) != 0;
        if (msg == TB_CHECKBUTTON && on && (t->b[i].style & TBSTYLE_CHECKGROUP) == TBSTYLE_CHECKGROUP) {
            check_in_group(h, t, i);
            return TRUE;
        }
        set_state(h, t, i, on ? t->b[i].state | bit : t->b[i].state & ~bit);
        if (msg == TB_ENABLEBUTTON && !on && t->hot == i)
            set_hot(h, t, -1);
        return TRUE;
    }
    case TB_ISBUTTONCHECKED:
    case TB_ISBUTTONENABLED:
    case TB_ISBUTTONPRESSED:
    case TB_ISBUTTONHIDDEN:
    case TB_ISBUTTONINDETERMINATE:
    case TB_ISBUTTONHIGHLIGHTED: {
        int i = index_of_cmd(t, (int)wp);
        if (i < 0)
            return -1;
        BYTE bit = msg == TB_ISBUTTONCHECKED ? TBSTATE_CHECKED : msg == TB_ISBUTTONENABLED ? TBSTATE_ENABLED :
                   msg == TB_ISBUTTONPRESSED ? TBSTATE_PRESSED : msg == TB_ISBUTTONHIDDEN ? TBSTATE_HIDDEN :
                   msg == TB_ISBUTTONINDETERMINATE ? TBSTATE_INDETERMINATE : TBSTATE_MARKED;
        return (t->b[i].state & bit) != 0;
    }
    case TB_ADDSTRINGA:
        return add_strings(h, t, wp, lp, FALSE);
    case TB_ADDSTRINGW:
        return add_strings(h, t, wp, lp, TRUE);
    case TB_GETBUTTONTEXTA:
        return get_button_text(t, (int)wp, (char *)lp, FALSE);
    case TB_GETBUTTONTEXTW:
        return get_button_text(t, (int)wp, (char *)lp, TRUE);
    case TB_AUTOSIZE:
        autosize(h, t);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case TB_SETBUTTONSIZE:
        t->btn_cx = (short)LOWORD(lp);
        t->btn_cy = (short)HIWORD(lp);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case TB_GETBUTTONSIZE:
        compute_size(h, t);
        return MAKELONG(t->cur_cx, t->cur_cy);
    case TB_SETBITMAPSIZE: {
        int cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
        if (cx <= 0 || cy <= 0)
            return FALSE;
        if (cx != t->bmp_cx || cy != t->bmp_cy) {
            t->bmp_cx = cx;
            t->bmp_cy = cy;
            if (t->own_il && t->il && !ImageList_GetImageCount(t->il)) {
                ImageList_Destroy(t->il);
                t->il = NULL;
            }
        }
        layout(h, t);
        return TRUE;
    }
    case TB_GETITEMRECT:
        if ((int)wp < 0 || (int)wp >= t->n || !lp)
            return FALSE;
        *(RECT *)lp = t->b[wp].rc;
        return TRUE;
    case TB_GETRECT: {
        int i = index_of_cmd(t, (int)wp);
        if (i < 0 || !lp)
            return FALSE;
        *(RECT *)lp = t->b[i].rc;
        return TRUE;
    }
    case TB_SETROWS: {
        /* ask for a number of rows: wrap to at most that many at the narrowest width */
        int want = LOWORD(wp) > 0 ? LOWORD(wp) : 1;
        int total = 0;
        for (int i = 0; i < t->n; i++)
            if (!(t->b[i].state & TBSTATE_HIDDEN))
                total += btn_width(h, t, &t->b[i]);
        int per = total / want + 1, x = 0, rows = 1;
        for (int i = 0; i < t->n; i++) {
            t->b[i].state &= ~TBSTATE_WRAP;
            if (t->b[i].state & TBSTATE_HIDDEN)
                continue;
            x += btn_width(h, t, &t->b[i]);
            if (x >= per && rows < want && i < t->n - 1) {
                t->b[i].state |= TBSTATE_WRAP;
                x = 0;
                rows++;
            }
        }
        layout(h, t);
        if (lp) {
            RECT *r = (RECT *)lp;
            SetRect(r, 0, 0, 0, total_height(h, t));
            for (int i = 0; i < t->n; i++)
                r->right = CC_MAX(r->right, t->b[i].rc.right);
        }
        InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case TB_GETROWS:
        return t->rows;
    case TB_CHANGEBITMAP: {
        int i = index_of_cmd(t, (int)wp);
        if (i < 0)
            return FALSE;
        t->b[i].bitmap = (int)lp;
        inval(h, t, i);
        return TRUE;
    }
    case TB_GETBITMAP: {
        int i = index_of_cmd(t, (int)wp);
        return i < 0 ? -1 : t->b[i].bitmap;
    }
    case TB_GETBITMAPFLAGS:
        return TBBF_LARGE * 0;
    case TB_SETPARENT: {
        HWND o = t->notify;
        t->notify = (HWND)wp;
        return (LRESULT)o;
    }
    case TB_GETTOOLTIPS:
        return (LRESULT)t->tooltips;
    case TB_SETTOOLTIPS:
        t->tooltips = (HWND)wp;
        return 0;
    case TB_SETIMAGELIST: {
        HIMAGELIST o = t->il;
        if (t->own_il && t->il && (HIMAGELIST)lp != t->il)
            o = NULL;   /* our own list is not the application's to keep */
        t->il = (HIMAGELIST)lp;
        t->own_il = FALSE;
        if (t->il)
            ImageList_GetIconSize(t->il, &t->bmp_cx, &t->bmp_cy);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return (LRESULT)o;
    }
    case TB_GETIMAGELIST:
        return (LRESULT)t->il;
    case TB_SETHOTIMAGELIST: {
        HIMAGELIST o = t->hot_il;
        t->hot_il = (HIMAGELIST)lp;
        return (LRESULT)o;
    }
    case TB_GETHOTIMAGELIST:
        return (LRESULT)t->hot_il;
    case TB_SETDISABLEDIMAGELIST: {
        HIMAGELIST o = t->dis_il;
        t->dis_il = (HIMAGELIST)lp;
        return (LRESULT)o;
    }
    case TB_GETDISABLEDIMAGELIST:
        return (LRESULT)t->dis_il;
    case TB_SETINDENT:
        t->indent = (int)wp;
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case TB_SETMAXTEXTROWS:
        t->maxtextrows = (int)wp;
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case TB_GETTEXTROWS:
        return t->maxtextrows;
    case TB_SETSTYLE:
        SetWindowLongA(h, GWL_STYLE, (LONG)lp);
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case TB_GETSTYLE:
        return GetWindowLongA(h, GWL_STYLE);
    case TB_SETEXTENDEDSTYLE: {
        DWORD o = t->exstyle;
        t->exstyle = (DWORD)lp;
        layout(h, t);
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case TB_GETEXTENDEDSTYLE:
        return t->exstyle;
    case TB_HITTEST: {
        POINT *pt = (POINT *)lp;
        if (!pt)
            return -1;
        int i = hit(t, *pt);
        if (i < 0)
            return -1 - t->n;
        return (t->b[i].style & TBSTYLE_SEP) ? -1 - i : i;
    }
    case TB_GETHOTITEM:
        return t->hot;
    case TB_SETHOTITEM: {
        int o = t->hot;
        set_hot(h, t, (int)wp);
        return o;
    }
    case TB_GETBUTTONINFOA:
        return button_info(h, t, wp, (TBBUTTONINFOA *)lp, FALSE, FALSE);
    case TB_GETBUTTONINFOW:
        return button_info(h, t, wp, (TBBUTTONINFOA *)lp, FALSE, TRUE);
    case TB_SETBUTTONINFOA:
        return button_info(h, t, wp, (TBBUTTONINFOA *)lp, TRUE, FALSE);
    case TB_SETBUTTONINFOW:
        return button_info(h, t, wp, (TBBUTTONINFOA *)lp, TRUE, TRUE);
    case TB_GETMAXSIZE:
        if (lp) {
            SIZE *s = (SIZE *)lp;
            s->cx = s->cy = 0;
            for (int i = 0; i < t->n; i++) {
                s->cx = CC_MAX(s->cx, t->b[i].rc.right);
                s->cy = CC_MAX(s->cy, t->b[i].rc.bottom);
            }
        }
        return TRUE;
    case TB_SETDRAWTEXTFLAGS: {
        DWORD o = t->drawtextflags;
        t->drawtextflags = (t->drawtextflags & ~wp) | (lp & wp);
        return o;
    }
    case TB_MAPACCELERATORA: {
        char c = (char)(WORD)wp;
        for (int i = 0; i < t->n; i++) {
            const char *s = btn_text(t, &t->b[i]);
            for (const char *p = s; p && *p; p++)
                if (p[0] == '&' && p[1] && CharUpperA((LPSTR)(ULONG_PTR)(BYTE)p[1]) == CharUpperA((LPSTR)(ULONG_PTR)(BYTE)c)) {
                    if (lp)
                        *(UINT *)lp = t->b[i].cmd;
                    return TRUE;
                }
        }
        return FALSE;
    }
    case TB_CUSTOMIZE:
    case TB_SAVERESTOREA:
    case TB_SAVERESTOREW:
        return FALSE;
    case CCM_SETUNICODEFORMAT: {
        BOOL o = t->unicode_parent;
        t->unicode_parent = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return t->unicode_parent;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void toolbar_register(void) { cc_register(TOOLBARCLASSNAMEA, toolbar_proc, CS_DBLCLKS, NULL, NULL, 0); }
