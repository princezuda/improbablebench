/* SysHeader32: a row of raised column buttons that can be clicked (with
 * HDS_BUTTONS), resized by dragging the dividers, and reordered by dragging
 * (HDS_DRAGDROP). Items carry text, a bitmap or an image-list image, an
 * alignment, and application data; list views use one for report columns. */
#include "cc.h"

typedef struct {
    int cxy;
    char *text;
    HBITMAP bm;
    int fmt;
    LPARAM lparam;
    int image;
} HITEM;

typedef struct {
    HITEM *items;
    int *order;             /* display position -> item index */
    int n;
    HFONT font;
    HIMAGELIST il;
    HWND notify;
    BOOL unicode_parent;
    /* mouse */
    int track;              /* item whose divider is being dragged, -1 */
    int track_start_x, track_start_w;
    int press;              /* item held down, -1 */
    BOOL press_in;
    POINT press_pt;
    BOOL dragging;          /* HDS_DRAGDROP reorder in progress */
    int drag_target;
    int hot_divider;
} HEADER;

#define DIVIDER_SLOP 4

static int item_left(HEADER *hd, int idx)
{
    int x = 0;
    for (int p = 0; p < hd->n; p++) {
        if (hd->order[p] == idx)
            return x;
        x += hd->items[hd->order[p]].cxy;
    }
    return x;
}

static void item_rect(HWND h, HEADER *hd, int idx, RECT *r)
{
    RECT rc;
    GetClientRect(h, &rc);
    r->left = item_left(hd, idx);
    r->right = r->left + hd->items[idx].cxy;
    r->top = 0;
    r->bottom = rc.bottom;
}

static int pos_of(HEADER *hd, int idx)
{
    for (int p = 0; p < hd->n; p++)
        if (hd->order[p] == idx)
            return p;
    return -1;
}

/* HHT_* flags and the item */
static int hittest(HWND h, HEADER *hd, POINT pt, UINT *flags)
{
    RECT rc;
    GetClientRect(h, &rc);
    *flags = 0;
    if (pt.y < rc.top)
        *flags |= HHT_ABOVE;
    if (pt.y >= rc.bottom)
        *flags |= HHT_BELOW;
    if (pt.x < rc.left)
        *flags |= HHT_TOLEFT;
    if (pt.x >= rc.right)
        *flags |= HHT_TORIGHT;
    if (*flags)
        return -1;
    int x = 0;
    for (int p = 0; p < hd->n; p++) {
        int idx = hd->order[p], w = hd->items[idx].cxy, right = x + w;
        /* a divider belongs to the item on its left; zero-width items open up to the right */
        if (pt.x >= right - DIVIDER_SLOP && pt.x <= right + DIVIDER_SLOP) {
            int q = p;
            while (q + 1 < hd->n && hd->items[hd->order[q + 1]].cxy == 0 && pt.x > right)
                q++;
            *flags = q != p ? HHT_ONDIVOPEN : HHT_ONDIVIDER;
            return hd->order[q];
        }
        if (pt.x >= x && pt.x < right) {
            *flags = HHT_ONHEADER;
            return idx;
        }
        x = right;
    }
    *flags = HHT_NOWHERE;
    return -1;
}

static LRESULT notify(HWND h, HEADER *hd, UINT codeA, UINT codeW, int item, int button, HDITEMA *hi)
{
    NMHEADERA nm;
    memset(&nm, 0, sizeof nm);
    nm.iItem = item;
    nm.iButton = button;
    HDITEMW wi;
    WCHAR wbuf[260];
    if (hi && hd->unicode_parent) {
        memcpy(&wi, hi, sizeof wi);
        if ((hi->mask & HDI_TEXT) && hi->pszText && hi->pszText != LPSTR_TEXTCALLBACKA) {
            cc_a2w(hi->pszText, wbuf, 260);
            wi.pszText = wbuf;
        }
        nm.pitem = (HDITEMA *)&wi;
    } else
        nm.pitem = hi;
    return cc_notify(h, hd->notify, hd->unicode_parent ? codeW : codeA, &nm.hdr);
}

static void draw_item(HWND h, HEADER *hd, HDC dc, int idx, BOOL pressed)
{
    HITEM *it = &hd->items[idx];
    RECT r;
    item_rect(h, hd, idx, &r);
    if (r.right <= r.left)
        return;
    DWORD style = GetWindowLongA(h, GWL_STYLE);
    cc_fill_sys(dc, &r, COLOR_3DFACE);
    if (pressed)
        DrawEdge(dc, &r, BDR_SUNKENOUTER, BF_RECT | BF_FLAT | BF_ADJUST);
    else
        DrawEdge(dc, &r, (style & HDS_BUTTONS) ? EDGE_RAISED : EDGE_ETCHED, (style & HDS_BUTTONS) ? BF_RECT | BF_SOFT | BF_ADJUST : BF_RIGHT | BF_ADJUST);
    if (it->fmt & HDF_OWNERDRAW) {
        DRAWITEMSTRUCT di;
        memset(&di, 0, sizeof di);
        di.CtlType = ODT_HEADER;
        di.CtlID = GetWindowLongA(h, GWL_ID);
        di.itemID = idx;
        di.itemAction = ODA_DRAWENTIRE;
        di.itemState = pressed ? ODS_SELECTED : 0;
        di.hwndItem = h;
        di.hDC = dc;
        di.rcItem = r;
        di.itemData = it->lparam;
        SendMessageA(hd->notify, WM_DRAWITEM, di.CtlID, (LPARAM)&di);
        return;
    }
    RECT in = r;
    InflateRect(&in, -5, 0);
    if (pressed)
        OffsetRect(&in, 1, 1);
    /* image on the left (or the right with HDF_BITMAP_ON_RIGHT), then text */
    int imgw = 0, imgh = 0;
    if ((it->fmt & HDF_IMAGE) && hd->il && it->image >= 0)
        ImageList_GetIconSize(hd->il, &imgw, &imgh);
    BITMAP bm;
    BOOL has_bm = (it->fmt & HDF_BITMAP) && it->bm && GetObjectA(it->bm, sizeof bm, &bm);
    const char *text = CC_ISCALLBACK(it->text) ? NULL : it->text;
    char cbtext[260];
    if (CC_ISCALLBACK(it->text)) {
        NMHDDISPINFOA di;
        memset(&di, 0, sizeof di);
        di.iItem = idx;
        di.mask = HDI_TEXT;
        di.pszText = cbtext;
        di.cchTextMax = sizeof cbtext;
        di.lParam = it->lparam;
        cbtext[0] = 0;
        if (hd->unicode_parent) {
            WCHAR w[260] = { 0 };
            di.pszText = (LPSTR)w;
            cc_notify(h, hd->notify, HDN_GETDISPINFOW, &di.hdr);
            cc_w2a(di.pszText == (LPSTR)w ? w : (WCHAR *)di.pszText, cbtext, sizeof cbtext);
        } else {
            cc_notify(h, hd->notify, HDN_GETDISPINFOA, &di.hdr);
            if (di.pszText != cbtext && di.pszText)
                lstrcpynA(cbtext, di.pszText, sizeof cbtext);
        }
        text = cbtext;
    }
    if (imgw && !(it->fmt & HDF_BITMAP_ON_RIGHT)) {
        ImageList_Draw(hd->il, it->image, dc, in.left, in.top + (in.bottom - in.top - imgh) / 2, ILD_TRANSPARENT);
        in.left += imgw + 4;
    }
    if (has_bm) {
        HDC mdc = CreateCompatibleDC(dc);
        HGDIOBJ o = SelectObject(mdc, it->bm);
        int w = CC_MIN(bm.bmWidth, in.right - in.left);
        int x = (it->fmt & HDF_BITMAP_ON_RIGHT) || !(it->fmt & HDF_STRING) ? in.left : in.left;
        if (w > 0)
            BitBlt(dc, x, in.top + (in.bottom - in.top - bm.bmHeight) / 2, w, bm.bmHeight, mdc, 0, 0, SRCCOPY);
        SelectObject(mdc, o);
        DeleteDC(mdc);
        in.left += bm.bmWidth + 4;
    }
    if (text && ((it->fmt & HDF_STRING) || !(it->fmt & (HDF_BITMAP | HDF_IMAGE)))) {
        UINT f = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;
        switch (it->fmt & HDF_JUSTIFYMASK) {
        case HDF_RIGHT: f |= DT_RIGHT; break;
        case HDF_CENTER: f |= DT_CENTER; break;
        default: f |= DT_LEFT; break;
        }
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        cc_draw_text(dc, text, &in, f, FALSE);
    }
    if (imgw && (it->fmt & HDF_BITMAP_ON_RIGHT) && in.right - imgw > in.left)
        ImageList_Draw(hd->il, it->image, dc, in.right - imgw, in.top + (in.bottom - in.top - imgh) / 2,
                       ILD_TRANSPARENT);
}

static void header_paint(HWND h, HDC dc, HEADER *hd)
{
    RECT rc;
    GetClientRect(h, &rc);
    HGDIOBJ of = SelectObject(dc, hd->font ? hd->font : cc_gui_font());
    int x = 0;
    for (int p = 0; p < hd->n; p++) {
        int idx = hd->order[p];
        draw_item(h, hd, dc, idx, hd->press == idx && hd->press_in && !hd->dragging);
        x += hd->items[idx].cxy;
    }
    /* the empty space right of the last column is drawn as a blank button */
    if (x < rc.right) {
        RECT r = rc;
        r.left = x;
        cc_fill_sys(dc, &r, COLOR_3DFACE);
        if (GetWindowLongA(h, GWL_STYLE) & HDS_BUTTONS)
            DrawEdge(dc, &r, EDGE_RAISED, BF_RECT | BF_SOFT);
        else
            DrawEdge(dc, &r, EDGE_ETCHED, BF_BOTTOM);
    }
    if (hd->dragging && hd->drag_target >= 0) {
        /* insertion mark */
        int mx = hd->drag_target < hd->n ? item_left(hd, hd->order[hd->drag_target]) : x;
        RECT m = { mx - 1, 0, mx + 1, rc.bottom };
        cc_fill_sys(dc, &m, COLOR_HIGHLIGHT);
    }
    SelectObject(dc, of);
}

static void set_from(HITEM *it, const HDITEMA *hi, BOOL wide)
{
    if (hi->mask & HDI_WIDTH)
        it->cxy = hi->cxy < 0 ? 0 : hi->cxy;
    if (hi->mask & HDI_TEXT) {
        if (wide)
            cc_setstr_w(&it->text, (const WCHAR *)hi->pszText);
        else
            cc_setstr(&it->text, hi->pszText);
    }
    if (hi->mask & HDI_FORMAT)
        it->fmt = hi->fmt;
    if (hi->mask & HDI_LPARAM)
        it->lparam = hi->lParam;
    if (hi->mask & HDI_BITMAP)
        it->bm = hi->hbm;
    if (hi->mask & HDI_IMAGE)
        it->image = hi->iImage;
}

static int insert_item(HWND h, HEADER *hd, int at, const HDITEMA *hi, BOOL wide)
{
    if (!hi)
        return -1;
    if (at < 0)
        at = 0;
    if (at > hd->n)
        at = hd->n;
    HITEM *ni = CC_REALLOC(hd->items, (hd->n + 1) * sizeof(HITEM));
    if (!ni)
        return -1;
    hd->items = ni;
    int *no = CC_REALLOC(hd->order, (hd->n + 1) * sizeof(int));
    if (!no)
        return -1;
    hd->order = no;
    memmove(&hd->items[at + 1], &hd->items[at], (hd->n - at) * sizeof(HITEM));
    memset(&hd->items[at], 0, sizeof(HITEM));
    hd->items[at].image = -1;
    hd->items[at].fmt = HDF_STRING | HDF_LEFT;
    set_from(&hd->items[at], hi, wide);
    /* indices at or after the new one shift up; place it by iOrder or at the same position */
    for (int p = 0; p < hd->n; p++)
        if (hd->order[p] >= at)
            hd->order[p]++;
    int pos = at;
    if ((hi->mask & HDI_ORDER) && hi->iOrder >= 0 && hi->iOrder <= hd->n)
        pos = hi->iOrder;
    if (pos > hd->n)
        pos = hd->n;
    memmove(&hd->order[pos + 1], &hd->order[pos], (hd->n - pos) * sizeof(int));
    hd->order[pos] = at;
    hd->n++;
    InvalidateRect(h, NULL, TRUE);
    return at;
}

static BOOL delete_item(HWND h, HEADER *hd, int idx)
{
    if (idx < 0 || idx >= hd->n)
        return FALSE;
    if (!CC_ISCALLBACK(hd->items[idx].text))
        CC_FREE(hd->items[idx].text);
    memmove(&hd->items[idx], &hd->items[idx + 1], (hd->n - idx - 1) * sizeof(HITEM));
    int p = pos_of(hd, idx);
    memmove(&hd->order[p], &hd->order[p + 1], (hd->n - p - 1) * sizeof(int));
    hd->n--;
    for (int q = 0; q < hd->n; q++)
        if (hd->order[q] > idx)
            hd->order[q]--;
    InvalidateRect(h, NULL, TRUE);
    return TRUE;
}

static BOOL get_item(HEADER *hd, int idx, HDITEMA *hi, BOOL wide)
{
    if (idx < 0 || idx >= hd->n || !hi)
        return FALSE;
    HITEM *it = &hd->items[idx];
    if (hi->mask & HDI_WIDTH)
        hi->cxy = it->cxy;
    if (hi->mask & HDI_FORMAT)
        hi->fmt = it->fmt;
    if (hi->mask & HDI_LPARAM)
        hi->lParam = it->lparam;
    if (hi->mask & HDI_BITMAP)
        hi->hbm = it->bm;
    if (hi->mask & HDI_IMAGE)
        hi->iImage = it->image;
    if (hi->mask & HDI_ORDER)
        hi->iOrder = pos_of(hd, idx);
    if (hi->mask & HDI_TEXT) {
        if (CC_ISCALLBACK(it->text))
            hi->pszText = wide ? (LPSTR)LPSTR_TEXTCALLBACKW : LPSTR_TEXTCALLBACKA;
        else if (hi->pszText && hi->cchTextMax > 0) {
            if (wide)
                cc_a2w(it->text ? it->text : "", (WCHAR *)hi->pszText, hi->cchTextMax);
            else
                lstrcpynA(hi->pszText, it->text ? it->text : "", hi->cchTextMax);
        }
    }
    return TRUE;
}

static void end_track(HWND h, HEADER *hd, BOOL cancel)
{
    int idx = hd->track;
    hd->track = -1;
    if (idx < 0)
        return;
    HDITEMA hi;
    hi.mask = HDI_WIDTH;
    if (cancel) {
        hd->items[idx].cxy = hd->track_start_w;
        InvalidateRect(h, NULL, TRUE);
    }
    hi.cxy = hd->items[idx].cxy;
    notify(h, hd, HDN_ENDTRACKA, HDN_ENDTRACKW, idx, 0, &hi);
    if (!cancel) {
        notify(h, hd, HDN_ITEMCHANGINGA, HDN_ITEMCHANGINGW, idx, 0, &hi);
        notify(h, hd, HDN_ITEMCHANGEDA, HDN_ITEMCHANGEDW, idx, 0, &hi);
    }
}

static LRESULT CALLBACK header_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    HEADER *hd = CC_GETSTATE(h);
    if (!hd && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        hd = CC_ALLOC(sizeof *hd);
        if (!hd)
            return FALSE;
        hd->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        hd->track = hd->press = hd->hot_divider = -1;
        CC_SETSTATE(h, hd);
        break;
    case WM_CREATE:
        hd->unicode_parent = cc_parent_unicode(h, hd->notify);
        return 0;
    case WM_NCDESTROY:
        for (int i = 0; i < hd->n; i++)
            if (!CC_ISCALLBACK(hd->items[i].text))
                CC_FREE(hd->items[i].text);
        CC_FREE(hd->items);
        CC_FREE(hd->order);
        CC_FREE(hd);
        CC_SETSTATE(h, 0);
        break;
    case WM_NOTIFYFORMAT:
        if (lp == NF_REQUERY)
            hd->unicode_parent = cc_parent_unicode(h, hd->notify);
        return hd->unicode_parent ? NFR_UNICODE : NFR_ANSI;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        header_paint(h, dc, hd);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFONT:
        hd->font = (HFONT)wp;
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)hd->font;
    case WM_SETCURSOR: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(h, &pt);
        UINT f;
        hittest(h, hd, pt, &f);
        if (f & (HHT_ONDIVIDER | HHT_ONDIVOPEN)) {
            SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_SIZEWE));
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONDOWN: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        UINT f;
        int idx = hittest(h, hd, pt, &f);
        if (idx < 0)
            return 0;
        if (f & (HHT_ONDIVIDER | HHT_ONDIVOPEN)) {
            HDITEMA hi;
            hi.mask = HDI_WIDTH;
            hi.cxy = hd->items[idx].cxy;
            if (notify(h, hd, HDN_BEGINTRACKA, HDN_BEGINTRACKW, idx, 0, &hi))
                return 0;
            hd->track = idx;
            hd->track_start_x = pt.x;
            hd->track_start_w = hd->items[idx].cxy;
            SetCapture(h);
            return 0;
        }
        DWORD style = GetWindowLongA(h, GWL_STYLE);
        if (style & (HDS_BUTTONS | HDS_DRAGDROP)) {
            hd->press = idx;
            hd->press_in = (style & HDS_BUTTONS) != 0;
            hd->press_pt = pt;
            hd->dragging = FALSE;
            SetCapture(h);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        UINT f;
        int idx = hittest(h, hd, pt, &f);
        if (idx >= 0 && (f & (HHT_ONDIVIDER | HHT_ONDIVOPEN)))
            notify(h, hd, HDN_DIVIDERDBLCLICKA, HDN_DIVIDERDBLCLICKW, idx, 0, NULL);
        else if (idx >= 0)
            notify(h, hd, HDN_ITEMDBLCLICKA, HDN_ITEMDBLCLICKW, idx, 0, NULL);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (hd->track >= 0) {
            int w = hd->track_start_w + pt.x - hd->track_start_x;
            if (w < 0)
                w = 0;
            HDITEMA hi;
            hi.mask = HDI_WIDTH;
            hi.cxy = w;
            if (notify(h, hd, HDN_TRACKA, HDN_TRACKW, hd->track, 0, &hi))
                return 0;
            if (GetWindowLongA(h, GWL_STYLE) & HDS_FULLDRAG) {
                if (notify(h, hd, HDN_ITEMCHANGINGA, HDN_ITEMCHANGINGW, hd->track, 0, &hi))
                    return 0;
                hd->items[hd->track].cxy = w;
                notify(h, hd, HDN_ITEMCHANGEDA, HDN_ITEMCHANGEDW, hd->track, 0, &hi);
            } else
                hd->items[hd->track].cxy = w;
            InvalidateRect(h, NULL, TRUE);
            UpdateWindow(h);
            return 0;
        }
        if (hd->press >= 0) {
            DWORD style = GetWindowLongA(h, GWL_STYLE);
            if ((style & HDS_DRAGDROP) && !hd->dragging && CC_ABS(pt.x - hd->press_pt.x) > GetSystemMetrics(SM_CXDRAG)) {
                if (!notify(h, hd, HDN_BEGINDRAG, HDN_BEGINDRAG, hd->press, 0, NULL))
                    hd->dragging = TRUE;
            }
            if (hd->dragging) {
                UINT f;
                int over = hittest(h, hd, pt, &f), target = hd->n;
                if (over >= 0) {
                    RECT r;
                    item_rect(h, hd, over, &r);
                    target = pos_of(hd, over) + (pt.x > (r.left + r.right) / 2 ? 1 : 0);
                } else if (pt.x < 0)
                    target = 0;
                if (target != hd->drag_target) {
                    hd->drag_target = target;
                    InvalidateRect(h, NULL, FALSE);
                }
                return 0;
            }
            RECT r;
            item_rect(h, hd, hd->press, &r);
            BOOL in = PtInRect(&r, pt) && (GetWindowLongA(h, GWL_STYLE) & HDS_BUTTONS);
            if (in != hd->press_in) {
                hd->press_in = in;
                InvalidateRect(h, &r, FALSE);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (hd->track >= 0) {
            ReleaseCapture();
            end_track(h, hd, FALSE);
            return 0;
        }
        if (hd->press >= 0) {
            int idx = hd->press;
            BOOL was_in = hd->press_in, was_drag = hd->dragging;
            int target = hd->drag_target;
            hd->press = -1;
            hd->dragging = FALSE;
            hd->drag_target = -1;
            ReleaseCapture();
            InvalidateRect(h, NULL, FALSE);
            if (was_drag) {
                int from = pos_of(hd, idx);
                if (target > from)
                    target--;
                HDITEMA hi;
                hi.mask = HDI_ORDER;
                hi.iOrder = target;
                if (!notify(h, hd, HDN_ENDDRAG, HDN_ENDDRAG, idx, 0, &hi) && target != from && target >= 0) {
                    memmove(&hd->order[from], &hd->order[from + 1], (hd->n - from - 1) * sizeof(int));
                    memmove(&hd->order[target + 1], &hd->order[target], (hd->n - 1 - target) * sizeof(int));
                    hd->order[target] = idx;
                    InvalidateRect(h, NULL, TRUE);
                }
            } else if (was_in)
                notify(h, hd, HDN_ITEMCLICKA, HDN_ITEMCLICKW, idx, 0, NULL);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (hd->track >= 0 && (HWND)lp != h)
            end_track(h, hd, TRUE);
        if (hd->press >= 0 && (HWND)lp != h) {
            hd->press = -1;
            hd->dragging = FALSE;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && hd->track >= 0) {
            ReleaseCapture();
            end_track(h, hd, TRUE);
        }
        return 0;
    case WM_RBUTTONUP: {
        NMHDR nm;
        cc_notify(h, hd->notify, NM_RCLICK, &nm);
        return 0;
    }
    case HDM_GETITEMCOUNT:
        return hd->n;
    case HDM_INSERTITEMA:
        return insert_item(h, hd, (int)wp, (const HDITEMA *)lp, FALSE);
    case HDM_INSERTITEMW:
        return insert_item(h, hd, (int)wp, (const HDITEMA *)lp, TRUE);
    case HDM_DELETEITEM:
        return delete_item(h, hd, (int)wp);
    case HDM_GETITEMA:
        return get_item(hd, (int)wp, (HDITEMA *)lp, FALSE);
    case HDM_GETITEMW:
        return get_item(hd, (int)wp, (HDITEMA *)lp, TRUE);
    case HDM_SETITEMA:
    case HDM_SETITEMW: {
        int idx = (int)wp;
        const HDITEMA *hi = (const HDITEMA *)lp;
        if (idx < 0 || idx >= hd->n || !hi)
            return FALSE;
        if (notify(h, hd, HDN_ITEMCHANGINGA, HDN_ITEMCHANGINGW, idx, 0, (HDITEMA *)hi))
            return FALSE;
        set_from(&hd->items[idx], hi, msg == HDM_SETITEMW);
        if ((hi->mask & HDI_ORDER) && hi->iOrder >= 0 && hi->iOrder < hd->n) {
            int from = pos_of(hd, idx), to = hi->iOrder;
            memmove(&hd->order[from], &hd->order[from + 1], (hd->n - from - 1) * sizeof(int));
            memmove(&hd->order[to + 1], &hd->order[to], (hd->n - 1 - to) * sizeof(int));
            hd->order[to] = idx;
        }
        notify(h, hd, HDN_ITEMCHANGEDA, HDN_ITEMCHANGEDW, idx, 0, (HDITEMA *)hi);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    case HDM_LAYOUT: {
        HDLAYOUT *l = (HDLAYOUT *)lp;
        if (!l || !l->prc || !l->pwpos)
            return FALSE;
        int ht = (GetWindowLongA(h, GWL_STYLE) & HDS_HIDDEN) ? 0 : cc_font_height(h, hd->font) + 6;
        l->pwpos->hwnd = h;
        l->pwpos->hwndInsertAfter = NULL;
        l->pwpos->x = l->prc->left;
        l->pwpos->y = l->prc->top;
        l->pwpos->cx = l->prc->right - l->prc->left;
        l->pwpos->cy = ht;
        l->pwpos->flags = ht ? SWP_NOZORDER | SWP_NOACTIVATE : SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW;
        l->prc->top += ht;
        return TRUE;
    }
    case HDM_HITTEST: {
        HDHITTESTINFO *hi = (HDHITTESTINFO *)lp;
        if (!hi)
            return -1;
        UINT f;
        hi->iItem = hittest(h, hd, hi->pt, &f);
        hi->flags = f;
        return hi->iItem;
    }
    case HDM_GETITEMRECT:
        if ((int)wp < 0 || (int)wp >= hd->n || !lp)
            return FALSE;
        item_rect(h, hd, (int)wp, (RECT *)lp);
        return TRUE;
    case HDM_SETIMAGELIST: {
        HIMAGELIST o = hd->il;
        hd->il = (HIMAGELIST)lp;
        InvalidateRect(h, NULL, TRUE);
        return (LRESULT)o;
    }
    case HDM_GETIMAGELIST:
        return (LRESULT)hd->il;
    case HDM_ORDERTOINDEX:
        return (int)wp >= 0 && (int)wp < hd->n ? hd->order[wp] : (int)wp;
    case HDM_GETORDERARRAY:
        if ((int)wp != hd->n || !lp)
            return FALSE;
        memcpy((void *)lp, hd->order, hd->n * sizeof(int));
        return TRUE;
    case HDM_SETORDERARRAY:
        if ((int)wp != hd->n || !lp)
            return FALSE;
        memcpy(hd->order, (void *)lp, hd->n * sizeof(int));
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    case HDM_SETHOTDIVIDER:
        hd->hot_divider = wp ? -1 : (int)lp;
        return hd->hot_divider;
    case CCM_SETUNICODEFORMAT: {
        BOOL o = hd->unicode_parent;
        hd->unicode_parent = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return hd->unicode_parent;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void header_register(void) { cc_register(WC_HEADERA, header_proc, CS_DBLCLKS, NULL, NULL, 0); }
