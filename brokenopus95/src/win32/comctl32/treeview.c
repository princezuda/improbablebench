/* SysTreeView32: a hierarchy of labelled items with optional images, dotted
 * connecting lines, +/- expand buttons, a single selection (the caret),
 * drop highlighting, callback items, sorting, in-place label editing,
 * keyboard navigation with incremental search, and the TVN_* notifications.
 * An HTREEITEM is a pointer to the item's node. */
#include "cc.h"

#define TVN_MAGIC 0x45455254u   /* 'TREE' */

typedef struct TVNODE {
    DWORD magic;
    struct TVNODE *parent, *child, *next, *prev;
    char *text;
    int image, selimage;
    UINT state;
    LPARAM lparam;
    int children;           /* cChildren: 0, 1 or I_CHILDRENCALLBACK */
    int level;
} TVNODE;

typedef struct {
    HWND self, notify, edit, tooltips;
    TVNODE root;            /* a hidden node whose children are the top level */
    TVNODE *sel, *drop, *editing;
    TVNODE **vis;           /* visible items in display order */
    int nvis, visalloc;
    BOOL visdirty;
    int count;
    int top;                /* index into vis of the first row shown */
    int scrollx;
    int indent;
    int itemh;              /* 0 = from the font and images */
    HIMAGELIST il_normal, il_state;
    HFONT font;
    int font_h;
    COLORREF bk, text;
    BOOL has_focus;
    BOOL unicode_parent;
    WNDPROC edit_orig;
    BOOL edit_pending;
    TVNODE *edit_item;
    char isearch[64];
    DWORD isearch_time;
    BOOL in_update;
    BOOL destroying;
} TV;

#define TVTIMER_EDIT 1

static TV *tv_of(HWND h) { return CC_GETSTATE(h); }
static DWORD tstyle(TV *tv) { return GetWindowLongA(tv->self, GWL_STYLE); }

static TVNODE *node(TV *tv, HTREEITEM h)
{
    TVNODE *n = (TVNODE *)h;
    if (!n || h == TVI_ROOT || IsBadReadPtr(n, sizeof *n) || n->magic != TVN_MAGIC)
        return NULL;
    return n;
}

static void update_scroll(TV *tv);

/* ------------------------------------------------------------------ notifications */
static LRESULT notify_hdr(TV *tv, UINT code, NMHDR *nm) { return cc_notify(tv->self, tv->notify, code, nm); }

static UINT wcode(TV *tv, UINT a, UINT w) { return tv->unicode_parent ? w : a; }

static void fill_item(TVITEMA *it, TVNODE *n)
{
    memset(it, 0, sizeof *it);
    if (!n)
        return;
    it->mask = TVIF_HANDLE | TVIF_STATE | TVIF_PARAM | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
    it->hItem = (HTREEITEM)n;
    it->state = n->state;
    it->stateMask = 0xFFFF;
    it->lParam = n->lparam;
    it->iImage = n->image;
    it->iSelectedImage = n->selimage;
}

static LRESULT notify_tv(TV *tv, UINT codeA, UINT codeW, UINT action, TVNODE *oldn, TVNODE *newn, POINT pt)
{
    NMTREEVIEWA nm;
    memset(&nm, 0, sizeof nm);
    nm.action = action;
    fill_item(&nm.itemOld, oldn);
    fill_item(&nm.itemNew, newn);
    nm.ptDrag = pt;
    return notify_hdr(tv, wcode(tv, codeA, codeW), &nm.hdr);
}

static void get_dispinfo(TV *tv, TVNODE *n, UINT mask, char *buf, int len, int *image, int *selimage, int *children)
{
    NMTVDISPINFOA di;
    memset(&di, 0, sizeof di);
    di.item.mask = mask;
    di.item.hItem = (HTREEITEM)n;
    di.item.state = n->state;
    di.item.lParam = n->lparam;
    char abuf[260] = "";
    WCHAR wbuf[260];
    wbuf[0] = 0;
    di.item.pszText = tv->unicode_parent ? (LPSTR)wbuf : abuf;
    di.item.cchTextMax = 260;
    notify_hdr(tv, wcode(tv, TVN_GETDISPINFOA, TVN_GETDISPINFOW), &di.hdr);
    if ((mask & TVIF_TEXT) && buf) {
        if (tv->unicode_parent)
            cc_w2a((const WCHAR *)di.item.pszText, buf, len);
        else
            lstrcpynA(buf, di.item.pszText ? di.item.pszText : "", len);
    }
    if ((mask & TVIF_IMAGE) && image)
        *image = di.item.iImage;
    if ((mask & TVIF_SELECTEDIMAGE) && selimage)
        *selimage = di.item.iSelectedImage;
    if ((mask & TVIF_CHILDREN) && children)
        *children = di.item.cChildren;
    if (di.item.mask & TVIF_DI_SETITEM) {
        if ((mask & TVIF_TEXT) && buf && CC_ISCALLBACK(n->text))
            n->text = cc_strdup(buf);
        if ((mask & TVIF_IMAGE) && image && n->image == I_IMAGECALLBACK)
            n->image = *image;
        if ((mask & TVIF_SELECTEDIMAGE) && selimage && n->selimage == I_IMAGECALLBACK)
            n->selimage = *selimage;
        if ((mask & TVIF_CHILDREN) && children && n->children == I_CHILDRENCALLBACK)
            n->children = *children;
    }
}

static const char *node_text(TV *tv, TVNODE *n, char *buf, int len)
{
    buf[0] = 0;
    if (CC_ISCALLBACK(n->text))
        get_dispinfo(tv, n, TVIF_TEXT, buf, len, NULL, NULL, NULL);
    else if (n->text)
        lstrcpynA(buf, n->text, len);
    return buf;
}

static int node_image(TV *tv, TVNODE *n, BOOL selected)
{
    int img = selected ? n->selimage : n->image;
    if (img == I_IMAGECALLBACK) {
        int a = 0, b = 0;
        get_dispinfo(tv, n, selected ? TVIF_SELECTEDIMAGE : TVIF_IMAGE, NULL, 0, &a, &b, NULL);
        img = selected ? b : a;
    }
    return img;
}

static BOOL has_children(TV *tv, TVNODE *n)
{
    if (n->child)
        return TRUE;
    if (n->children == I_CHILDRENCALLBACK) {
        int c = 0;
        get_dispinfo(tv, n, TVIF_CHILDREN, NULL, 0, NULL, NULL, &c);
        return c != 0;
    }
    return n->children > 0;
}

/* ------------------------------------------------------------------ the visible list */
static void add_visible(TV *tv, TVNODE *n)
{
    for (; n; n = n->next) {
        if (tv->nvis == tv->visalloc) {
            int na = tv->visalloc ? tv->visalloc * 2 : 64;
            TVNODE **v = CC_REALLOC(tv->vis, na * sizeof(TVNODE *));
            if (!v)
                return;
            tv->vis = v;
            tv->visalloc = na;
        }
        tv->vis[tv->nvis++] = n;
        if ((n->state & TVIS_EXPANDED) && n->child)
            add_visible(tv, n->child);
    }
}

static void refresh_visible(TV *tv)
{
    if (!tv->visdirty)
        return;
    tv->visdirty = FALSE;
    tv->nvis = 0;
    add_visible(tv, tv->root.child);
}

static int vis_index(TV *tv, TVNODE *n)
{
    refresh_visible(tv);
    for (int i = 0; i < tv->nvis; i++)
        if (tv->vis[i] == n)
            return i;
    return -1;
}

static void structure_changed(TV *tv)
{
    tv->visdirty = TRUE;
    update_scroll(tv);
    InvalidateRect(tv->self, NULL, TRUE);
}

/* ------------------------------------------------------------------ metrics */
static int row_h(TV *tv)
{
    if (tv->itemh > 0)
        return tv->itemh;
    int h = tv->font_h;
    int cx, cy;
    if (tv->il_normal && ImageList_GetIconSize(tv->il_normal, &cx, &cy))
        h = CC_MAX(h, cy);
    if (tv->il_state && ImageList_GetIconSize(tv->il_state, &cx, &cy))
        h = CC_MAX(h, cy);
    return h + 2;
}

static int per_page(TV *tv)
{
    RECT rc;
    GetClientRect(tv->self, &rc);
    return CC_MAX(1, rc.bottom / row_h(tv));
}

static int text_w(TV *tv, const char *s)
{
    HDC dc = GetDC(tv->self);
    HGDIOBJ o = SelectObject(dc, tv->font ? tv->font : cc_gui_font());
    int w = cc_text_width(dc, s);
    SelectObject(dc, o);
    ReleaseDC(tv->self, dc);
    return w;
}

static int image_w(TV *tv)
{
    int cx, cy;
    return tv->il_normal && ImageList_GetIconSize(tv->il_normal, &cx, &cy) ? cx + 3 : 0;
}

static int state_w(TV *tv)
{
    int cx, cy;
    return tv->il_state && ImageList_GetIconSize(tv->il_state, &cx, &cy) ? cx : 0;
}

static int root_offset(TV *tv)
{
    return (tstyle(tv) & TVS_LINESATROOT) && (tstyle(tv) & (TVS_HASLINES | TVS_HASBUTTONS)) ? tv->indent : 0;
}

typedef struct {
    RECT row, button, state, icon, label;
    int x0;                 /* left of the item's indentation cell */
} TVRECTS;

static void item_rects(TV *tv, int vi, TVRECTS *r)
{
    TVNODE *n = tv->vis[vi];
    int rh = row_h(tv);
    RECT rc;
    GetClientRect(tv->self, &rc);
    int y = (vi - tv->top) * rh;
    SetRect(&r->row, 0, y, rc.right, y + rh);
    int x = n->level * tv->indent + root_offset(tv) - tv->scrollx;
    r->x0 = x - tv->indent;
    SetRect(&r->button, x - tv->indent, y, x, y + rh);
    SetRect(&r->state, x, y, x + state_w(tv), y + rh);
    x += state_w(tv);
    SetRect(&r->icon, x, y, x + image_w(tv), y + rh);
    x += image_w(tv);
    char buf[260];
    node_text(tv, n, buf, sizeof buf);
    SetRect(&r->label, x, y, x + text_w(tv, buf) + 4, y + rh);
}

static int content_width(TV *tv)
{
    refresh_visible(tv);
    int w = 0;
    for (int i = 0; i < tv->nvis; i++) {
        TVRECTS r;
        item_rects(tv, i, &r);
        w = CC_MAX(w, r.label.right + tv->scrollx);
    }
    return w;
}

/* ------------------------------------------------------------------ scrolling */
static void set_bar(HWND h, int bar, int max, int page, int pos)
{
    SCROLLINFO si;
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = max;
    si.nPage = page;
    si.nPos = pos;
    SetScrollInfo(h, bar, &si, TRUE);
}

static void update_scroll(TV *tv)
{
    if (tv->in_update || tv->destroying)
        return;
    tv->in_update = TRUE;
    refresh_visible(tv);
    for (int pass = 0; pass < 3; pass++) {
        RECT rc;
        GetClientRect(tv->self, &rc);
        if (tstyle(tv) & TVS_NOSCROLL) {
            ShowScrollBar(tv->self, SB_BOTH, FALSE);
            break;
        }
        int pp = per_page(tv);
        if (tv->top > tv->nvis - pp)
            tv->top = CC_MAX(0, tv->nvis - pp);
        set_bar(tv->self, SB_VERT, tv->nvis > pp ? tv->nvis - 1 : 0, tv->nvis > pp ? pp : 0, tv->top);
        int cw = content_width(tv);
        if (tv->scrollx > cw - rc.right)
            tv->scrollx = CC_MAX(0, cw - rc.right);
        set_bar(tv->self, SB_HORZ, cw > rc.right ? cw - 1 : 0, cw > rc.right ? rc.right : 0, tv->scrollx);
        RECT again;
        GetClientRect(tv->self, &again);
        if (again.right == rc.right && again.bottom == rc.bottom)
            break;
    }
    tv->in_update = FALSE;
}

static void scroll_to(TV *tv, int bar, int pos)
{
    if (bar == SB_VERT)
        tv->top = CC_MAX(0, pos);
    else
        tv->scrollx = CC_MAX(0, pos);
    update_scroll(tv);
    InvalidateRect(tv->self, NULL, TRUE);
}

static void on_scroll(TV *tv, int bar, int code)
{
    SCROLLINFO si;
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    GetScrollInfo(tv->self, bar, &si);
    int line = bar == SB_VERT ? 1 : 10, page = si.nPage > 0 ? (int)si.nPage : 1, pos = si.nPos;
    switch (code) {
    case SB_LINEUP: pos -= line; break;
    case SB_LINEDOWN: pos += line; break;
    case SB_PAGEUP: pos -= page; break;
    case SB_PAGEDOWN: pos += page; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: pos = si.nTrackPos; break;
    case SB_TOP: pos = 0; break;
    case SB_BOTTOM: pos = si.nMax; break;
    default: return;
    }
    int maxpos = si.nMax - CC_MAX((int)si.nPage - 1, 0);
    pos = CC_MAX(0, CC_MIN(pos, maxpos));
    if (pos != si.nPos)
        scroll_to(tv, bar, pos);
}

static BOOL expand(TV *tv, TVNODE *n, UINT action, BOOL notify);

static BOOL ensure_visible(TV *tv, TVNODE *n)
{
    if (!n)
        return FALSE;
    BOOL expanded = FALSE;
    for (TVNODE *p = n->parent; p && p != &tv->root; p = p->parent)
        if (!(p->state & TVIS_EXPANDED)) {
            expand(tv, p, TVE_EXPAND, TRUE);
            expanded = TRUE;
        }
    int vi = vis_index(tv, n);
    if (vi < 0)
        return FALSE;
    int pp = per_page(tv);
    if (vi < tv->top)
        scroll_to(tv, SB_VERT, vi);
    else if (vi >= tv->top + pp)
        scroll_to(tv, SB_VERT, vi - pp + 1);
    return expanded;
}

static void redraw_node(TV *tv, TVNODE *n)
{
    int vi = vis_index(tv, n);
    if (vi < 0)
        return;
    TVRECTS r;
    item_rects(tv, vi, &r);
    InvalidateRect(tv->self, &r.row, TRUE);
}

/* ------------------------------------------------------------------ selection and expansion */
static BOOL select_node(TV *tv, TVNODE *n, UINT action)
{
    if (n == tv->sel)
        return TRUE;
    POINT pt = { 0, 0 };
    if (notify_tv(tv, TVN_SELCHANGINGA, TVN_SELCHANGINGW, action, tv->sel, n, pt))
        return FALSE;
    TVNODE *old = tv->sel;
    if (old) {
        old->state &= ~TVIS_SELECTED;
        redraw_node(tv, old);
    }
    tv->sel = n;
    if (n) {
        n->state |= TVIS_SELECTED;
        ensure_visible(tv, n);
        redraw_node(tv, n);
    }
    notify_tv(tv, TVN_SELCHANGEDA, TVN_SELCHANGEDW, action, old, n, pt);
    return TRUE;
}

static void delete_node(TV *tv, TVNODE *n);

static BOOL expand(TV *tv, TVNODE *n, UINT action, BOOL notify)
{
    if (!n)
        return FALSE;
    UINT code = action & 3;
    BOOL is_open = (n->state & TVIS_EXPANDED) != 0;
    if (code == TVE_TOGGLE)
        code = is_open ? TVE_COLLAPSE : TVE_EXPAND;
    if (code == TVE_EXPAND && is_open)
        return FALSE;
    if (code == TVE_COLLAPSE && !is_open && !(action & TVE_COLLAPSERESET))
        return FALSE;
    if (code == TVE_EXPAND && !has_children(tv, n))
        return FALSE;
    POINT pt = { 0, 0 };
    BOOL first_time = code == TVE_EXPAND && !(n->state & TVIS_EXPANDEDONCE);
    if (notify && (code == TVE_COLLAPSE || !(action & TVE_EXPANDPARTIAL))) {
        if (notify_tv(tv, TVN_ITEMEXPANDINGA, TVN_ITEMEXPANDINGW, code, NULL, n, pt))
            return FALSE;
    }
    if (!node(tv, (HTREEITEM)n))
        return FALSE;   /* the application deleted it */
    if (code == TVE_EXPAND) {
        n->state |= TVIS_EXPANDED | TVIS_EXPANDEDONCE;
    } else {
        n->state &= ~TVIS_EXPANDED;
        /* the caret cannot stay hidden inside a collapsed branch */
        for (TVNODE *p = tv->sel ? tv->sel->parent : NULL; p; p = p->parent)
            if (p == n) {
                select_node(tv, n, TVC_UNKNOWN);
                break;
            }
        if (action & TVE_COLLAPSERESET) {
            n->state &= ~TVIS_EXPANDEDONCE;
            while (n->child)
                delete_node(tv, n->child);
        }
    }
    (void)first_time;
    structure_changed(tv);
    if (notify)
        notify_tv(tv, TVN_ITEMEXPANDEDA, TVN_ITEMEXPANDEDW, code, NULL, n, pt);
    return TRUE;
}

/* ------------------------------------------------------------------ insertion and deletion */
static void set_level(TVNODE *n, int level)
{
    for (; n; n = n->next) {
        n->level = level;
        set_level(n->child, level + 1);
    }
}

static void unlink_node(TVNODE *n)
{
    if (n->prev)
        n->prev->next = n->next;
    else if (n->parent)
        n->parent->child = n->next;
    if (n->next)
        n->next->prev = n->prev;
    n->next = n->prev = NULL;
}

static void delete_node(TV *tv, TVNODE *n)
{
    while (n->child)
        delete_node(tv, n->child);
    POINT pt = { 0, 0 };
    notify_tv(tv, TVN_DELETEITEMA, TVN_DELETEITEMW, 0, n, NULL, pt);
    if (tv->edit_item == n)
        tv->edit_pending = FALSE;
    if (tv->drop == n)
        tv->drop = NULL;
    if (tv->sel == n) {
        tv->sel = NULL;
        if (!tv->destroying) {
            TVNODE *next = n->next ? n->next : n->prev ? n->prev : (n->parent != &tv->root ? n->parent : NULL);
            if (next) {
                notify_tv(tv, TVN_SELCHANGINGA, TVN_SELCHANGINGW, TVC_UNKNOWN, NULL, next, pt);
                tv->sel = next;
                next->state |= TVIS_SELECTED;
                notify_tv(tv, TVN_SELCHANGEDA, TVN_SELCHANGEDW, TVC_UNKNOWN, NULL, next, pt);
            }
        }
    }
    unlink_node(n);
    n->magic = 0;
    if (!CC_ISCALLBACK(n->text))
        CC_FREE(n->text);
    CC_FREE(n);
    tv->count--;
    tv->visdirty = TRUE;
}

static void set_node(TV *tv, TVNODE *n, const TVITEMA *it, BOOL wide)
{
    if (it->mask & TVIF_TEXT) {
        if (wide)
            cc_setstr_w(&n->text, (const WCHAR *)it->pszText);
        else
            cc_setstr(&n->text, it->pszText);
    }
    if (it->mask & TVIF_IMAGE)
        n->image = it->iImage;
    if (it->mask & TVIF_SELECTEDIMAGE)
        n->selimage = it->iSelectedImage;
    if (it->mask & TVIF_PARAM)
        n->lparam = it->lParam;
    if (it->mask & TVIF_CHILDREN)
        n->children = it->cChildren;
    if (it->mask & TVIF_STATE) {
        UINT mask = it->stateMask & ~TVIS_SELECTED;     /* the caret moves only through TVM_SELECTITEM */
        n->state = (n->state & ~mask) | (it->state & mask);
        if ((it->stateMask & TVIS_DROPHILITED)) {
            if (it->state & TVIS_DROPHILITED)
                tv->drop = n;
            else if (tv->drop == n)
                tv->drop = NULL;
        }
    }
}

static TVNODE *insert_item(TV *tv, const TVINSERTSTRUCTA *is, BOOL wide)
{
    if (!is)
        return NULL;
    TVNODE *parent = is->hParent == TVI_ROOT || !is->hParent ? &tv->root : node(tv, is->hParent);
    if (!parent)
        return NULL;
    TVNODE *n = CC_ALLOC(sizeof *n);
    if (!n)
        return NULL;
    n->magic = TVN_MAGIC;
    n->parent = parent;
    n->level = parent == &tv->root ? 0 : parent->level + 1;
    set_node(tv, n, &is->item, wide);
    if (n->state & TVIS_SELECTED)
        n->state &= ~TVIS_SELECTED;
    /* place it among its siblings */
    HTREEITEM after = is->hInsertAfter;
    TVNODE *prev = NULL;
    if (after == TVI_FIRST)
        prev = NULL;
    else if (after == TVI_SORT) {
        char a[260], b[260];
        node_text(tv, n, a, sizeof a);
        for (TVNODE *s = parent->child; s; s = s->next) {
            if (lstrcmpiA(node_text(tv, s, b, sizeof b), a) > 0)
                break;
            prev = s;
        }
    } else if (after == TVI_LAST || !after) {
        for (TVNODE *s = parent->child; s; s = s->next)
            prev = s;
    } else {
        prev = node(tv, after);
        if (!prev || prev->parent != parent)
            for (prev = parent->child; prev && prev->next; prev = prev->next)
                ;
    }
    if (prev) {
        n->next = prev->next;
        n->prev = prev;
        if (prev->next)
            prev->next->prev = n;
        prev->next = n;
    } else {
        n->next = parent->child;
        if (parent->child)
            parent->child->prev = n;
        parent->child = n;
    }
    tv->count++;
    if (parent == &tv->root || (parent->state & TVIS_EXPANDED))
        structure_changed(tv);
    else if (parent != &tv->root)
        redraw_node(tv, parent);    /* it may have gained its + button */
    return n;
}

static BOOL get_item(TV *tv, TVITEMA *it, BOOL wide)
{
    if (!it)
        return FALSE;
    TVNODE *n = node(tv, it->hItem);
    if (!n)
        return FALSE;
    if (it->mask & TVIF_TEXT) {
        if (it->pszText && it->cchTextMax > 0) {
            char buf[1024];
            node_text(tv, n, buf, sizeof buf);
            if (wide)
                cc_a2w(buf, (WCHAR *)it->pszText, it->cchTextMax);
            else
                lstrcpynA(it->pszText, buf, it->cchTextMax);
        }
    }
    if (it->mask & TVIF_IMAGE)
        it->iImage = n->image;
    if (it->mask & TVIF_SELECTEDIMAGE)
        it->iSelectedImage = n->selimage;
    if (it->mask & TVIF_PARAM)
        it->lParam = n->lparam;
    if (it->mask & TVIF_STATE)
        it->state = n->state & it->stateMask;
    if (it->mask & TVIF_CHILDREN)
        it->cChildren = n->children == I_CHILDRENCALLBACK ? I_CHILDRENCALLBACK : (n->child ? 1 : n->children);
    return TRUE;
}

/* ------------------------------------------------------------------ sorting */
typedef int(CALLBACK *TVCMP)(LPARAM, LPARAM, LPARAM);

static int cmp_nodes(TV *tv, TVNODE *a, TVNODE *b, TVCMP fn, LPARAM lp)
{
    if (fn)
        return fn(a->lparam, b->lparam, lp);
    char x[260], y[260];
    return lstrcmpiA(node_text(tv, a, x, sizeof x), node_text(tv, b, y, sizeof y));
}

static void sort_children(TV *tv, TVNODE *parent, BOOL recurse, TVCMP fn, LPARAM lp)
{
    int n = 0;
    for (TVNODE *c = parent->child; c; c = c->next)
        n++;
    if (n > 1) {
        TVNODE **a = CC_ALLOC(n * sizeof(TVNODE *)), **tmp = CC_ALLOC(n * sizeof(TVNODE *));
        if (a && tmp) {
            int k = 0;
            for (TVNODE *c = parent->child; c; c = c->next)
                a[k++] = c;
            for (int width = 1; width < n; width *= 2) {
                for (int lo = 0; lo < n; lo += 2 * width) {
                    int mid = CC_MIN(lo + width, n), hi = CC_MIN(lo + 2 * width, n), i = lo, j = mid, o = lo;
                    while (i < mid && j < hi)
                        tmp[o++] = cmp_nodes(tv, a[i], a[j], fn, lp) <= 0 ? a[i++] : a[j++];
                    while (i < mid)
                        tmp[o++] = a[i++];
                    while (j < hi)
                        tmp[o++] = a[j++];
                }
                memcpy(a, tmp, n * sizeof(TVNODE *));
            }
            parent->child = a[0];
            for (int i = 0; i < n; i++) {
                a[i]->prev = i ? a[i - 1] : NULL;
                a[i]->next = i < n - 1 ? a[i + 1] : NULL;
            }
        }
        CC_FREE(a);
        CC_FREE(tmp);
    }
    if (recurse)
        for (TVNODE *c = parent->child; c; c = c->next)
            sort_children(tv, c, TRUE, fn, lp);
    tv->visdirty = TRUE;
}

/* ------------------------------------------------------------------ painting */
static void dotted_h(HDC dc, int x0, int x1, int y, COLORREF line, COLORREF bk)
{
    if (x1 <= x0)
        return;
    SetTextColor(dc, line);
    SetBkColor(dc, bk);
    HGDIOBJ o = SelectObject(dc, cc_dither_brush());
    PatBlt(dc, x0, y, x1 - x0, 1, PATCOPY);
    SelectObject(dc, o);
}

static void dotted_v(HDC dc, int x, int y0, int y1, COLORREF line, COLORREF bk)
{
    if (y1 <= y0)
        return;
    SetTextColor(dc, line);
    SetBkColor(dc, bk);
    HGDIOBJ o = SelectObject(dc, cc_dither_brush());
    PatBlt(dc, x, y0, 1, y1 - y0, PATCOPY);
    SelectObject(dc, o);
}

static void draw_button(HDC dc, int cx, int cy, BOOL open)
{
    RECT b = { cx - 4, cy - 4, cx + 5, cy + 5 };
    cc_fill_sys(dc, &b, COLOR_WINDOW);
    HPEN p = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DSHADOW));
    HGDIOBJ o = SelectObject(dc, p);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, b.left, b.top, b.right, b.bottom);
    SelectObject(dc, ob);
    SelectObject(dc, o);
    DeleteObject(p);
    RECT m = { cx - 2, cy, cx + 3, cy + 1 };
    cc_fill_sys(dc, &m, COLOR_WINDOWTEXT);
    if (!open) {
        RECT v = { cx, cy - 2, cx + 1, cy + 3 };
        cc_fill_sys(dc, &v, COLOR_WINDOWTEXT);
    }
}

static void paint_row(TV *tv, HDC dc, int vi)
{
    TVNODE *n = tv->vis[vi];
    TVRECTS r;
    item_rects(tv, vi, &r);
    DWORD s = tstyle(tv);
    COLORREF bk = tv->bk == (COLORREF)-1 ? GetSysColor(COLOR_WINDOW) : tv->bk;
    COLORREF linec = GetSysColor(COLOR_GRAYTEXT);
    int rh = r.row.bottom - r.row.top;
    int mid = r.row.top + rh / 2;
    BOOL lines = (s & TVS_HASLINES) != 0;
    BOOL at_root_lines = (s & TVS_LINESATROOT) != 0;
    /* connecting lines for this row and its ancestors */
    if (lines) {
        int cx = r.button.left + tv->indent / 2;
        if (n->level > 0 || at_root_lines) {
            BOOL first_root = n->level == 0 && !n->prev;
            dotted_v(dc, cx, first_root ? mid : r.row.top, n->next ? r.row.bottom : mid + 1, linec, bk);
            dotted_h(dc, cx, r.button.right - 1, mid, linec, bk);
        }
        int x = cx;
        for (TVNODE *p = n->parent; p && p != &tv->root; p = p->parent) {
            x -= tv->indent;
            if (p->next && (p->level > 0 || at_root_lines))
                dotted_v(dc, x, r.row.top, r.row.bottom, linec, bk);
        }
    }
    if ((s & TVS_HASBUTTONS) && (n->level > 0 || at_root_lines) && has_children(tv, n))
        draw_button(dc, r.button.left + tv->indent / 2, mid, (n->state & TVIS_EXPANDED) != 0);
    /* state image and icon */
    int sti = (n->state & TVIS_STATEIMAGEMASK) >> 12;
    if (tv->il_state && sti > 0) {
        int cx, cy;
        ImageList_GetIconSize(tv->il_state, &cx, &cy);
        ImageList_Draw(tv->il_state, sti - 1, dc, r.state.left, r.row.top + (rh - cy) / 2, ILD_TRANSPARENT);
    }
    BOOL selected = n == tv->sel;
    if (tv->il_normal) {
        int img = node_image(tv, n, selected);
        if (img >= 0) {
            int cx, cy;
            ImageList_GetIconSize(tv->il_normal, &cx, &cy);
            UINT f = ILD_TRANSPARENT | (n->state & TVIS_OVERLAYMASK);
            if (n->state & TVIS_CUT)
                f |= ILD_BLEND25;
            if (n == tv->drop)
                f |= ILD_SELECTED;
            ImageList_Draw(tv->il_normal, img, dc, r.icon.left, r.row.top + (rh - cy) / 2, f);
        }
    }
    /* label */
    char buf[1024];
    node_text(tv, n, buf, sizeof buf);
    BOOL show_sel = selected && !tv->drop && (tv->has_focus || (s & TVS_SHOWSELALWAYS));
    BOOL hl = n == tv->drop || (show_sel && tv->has_focus);
    if (hl) {
        cc_fill_sys(dc, &r.label, COLOR_HIGHLIGHT);
        SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
    } else if (show_sel) {
        cc_fill_sys(dc, &r.label, COLOR_3DFACE);
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    } else
        SetTextColor(dc, tv->text == (COLORREF)-1 ? GetSysColor(COLOR_WINDOWTEXT) : tv->text);
    SetBkMode(dc, TRANSPARENT);
    RECT t = r.label;
    t.left += 2;
    DrawTextA(dc, buf, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_LEFT);
    if (selected && tv->has_focus && !tv->drop) {
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        DrawFocusRect(dc, &r.label);
    }
}

static void tv_paint(TV *tv, HDC dc, const RECT *upd)
{
    refresh_visible(tv);
    RECT rc;
    GetClientRect(tv->self, &rc);
    COLORREF bk = tv->bk == (COLORREF)-1 ? GetSysColor(COLOR_WINDOW) : tv->bk;
    cc_fill(dc, upd ? upd : &rc, bk);
    HGDIOBJ of = SelectObject(dc, tv->font ? tv->font : cc_gui_font());
    int rh = row_h(tv);
    int first = tv->top + (upd ? upd->top / rh : 0);
    int last = tv->top + (upd ? upd->bottom : rc.bottom) / rh;
    for (int vi = CC_MAX(first, 0); vi <= last && vi < tv->nvis; vi++)
        paint_row(tv, dc, vi);
    SelectObject(dc, of);
}

/* ------------------------------------------------------------------ hit testing */
static TVNODE *hittest(TV *tv, POINT pt, UINT *flags)
{
    RECT rc;
    GetClientRect(tv->self, &rc);
    *flags = 0;
    if (pt.y < 0)
        *flags |= TVHT_ABOVE;
    if (pt.y >= rc.bottom)
        *flags |= TVHT_BELOW;
    if (pt.x < 0)
        *flags |= TVHT_TOLEFT;
    if (pt.x >= rc.right)
        *flags |= TVHT_TORIGHT;
    if (*flags)
        return NULL;
    refresh_visible(tv);
    int vi = tv->top + pt.y / row_h(tv);
    if (vi >= tv->nvis) {
        *flags = TVHT_NOWHERE;
        return NULL;
    }
    TVRECTS r;
    item_rects(tv, vi, &r);
    TVNODE *n = tv->vis[vi];
    if (pt.x >= r.label.right)
        *flags = TVHT_ONITEMRIGHT;
    else if (pt.x >= r.label.left)
        *flags = TVHT_ONITEMLABEL;
    else if (pt.x >= r.icon.left && r.icon.right > r.icon.left)
        *flags = TVHT_ONITEMICON;
    else if (pt.x >= r.state.left && r.state.right > r.state.left)
        *flags = TVHT_ONITEMSTATEICON;
    else if (pt.x >= r.button.left && (tstyle(tv) & TVS_HASBUTTONS) && has_children(tv, n) &&
             (n->level > 0 || (tstyle(tv) & TVS_LINESATROOT)))
        *flags = TVHT_ONITEMBUTTON;
    else
        *flags = TVHT_ONITEMINDENT;
    return n;
}

/* ------------------------------------------------------------------ label editing */
static void end_edit(TV *tv, BOOL cancel);

static LRESULT CALLBACK edit_subclass(HWND e, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND owner = GetParent(e);
    TV *tv = owner ? tv_of(owner) : NULL;
    WNDPROC orig = tv ? tv->edit_orig : NULL;
    if (!tv || !orig)
        return DefWindowProcA(e, msg, wp, lp);
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | CallWindowProcA(orig, e, msg, wp, lp);
    case WM_KEYDOWN:
        if (wp == VK_RETURN || wp == VK_ESCAPE) {
            end_edit(tv, wp == VK_ESCAPE);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == '\r' || wp == 27)
            return 0;
        break;
    case WM_KILLFOCUS:
        CallWindowProcA(orig, e, msg, wp, lp);
        if (tv->edit == e)
            end_edit(tv, FALSE);
        return 0;
    }
    return CallWindowProcA(orig, e, msg, wp, lp);
}

static HWND edit_label(TV *tv, TVNODE *n)
{
    if (tv->edit)
        end_edit(tv, FALSE);
    if (!n)
        return NULL;
    select_node(tv, n, TVC_UNKNOWN);
    ensure_visible(tv, n);
    char buf[1024];
    node_text(tv, n, buf, sizeof buf);
    NMTVDISPINFOA di;
    WCHAR w[1024];
    memset(&di, 0, sizeof di);
    fill_item(&di.item, n);
    di.item.mask |= TVIF_TEXT;
    if (tv->unicode_parent) {
        cc_a2w(buf, w, 1024);
        di.item.pszText = (LPSTR)w;
    } else
        di.item.pszText = buf;
    if (notify_hdr(tv, wcode(tv, TVN_BEGINLABELEDITA, TVN_BEGINLABELEDITW), &di.hdr))
        return NULL;
    int vi = vis_index(tv, n);
    if (vi < 0)
        return NULL;
    TVRECTS r;
    item_rects(tv, vi, &r);
    RECT rc;
    GetClientRect(tv->self, &rc);
    RECT er = r.label;
    er.right = CC_MIN(CC_MAX(er.right + 30, er.left + 80), rc.right);
    er.top -= 1;
    er.bottom += 1;
    tv->editing = n;
    tv->edit = CreateWindowExA(0, "Edit", buf, WS_CHILD | WS_BORDER | ES_AUTOHSCROLL, er.left, er.top,
                               er.right - er.left, er.bottom - er.top, tv->self, (HMENU)1,
                               (HINSTANCE)GetWindowLongA(tv->self, GWL_HINSTANCE), NULL);
    if (!tv->edit)
        return NULL;
    SendMessageA(tv->edit, WM_SETFONT, (WPARAM)(tv->font ? tv->font : cc_gui_font()), 0);
    tv->edit_orig = (WNDPROC)SetWindowLongA(tv->edit, GWL_WNDPROC, (LONG)edit_subclass);
    SendMessageA(tv->edit, EM_SETSEL, 0, -1);
    ShowWindow(tv->edit, SW_SHOW);
    SetFocus(tv->edit);
    return tv->edit;
}

static void end_edit(TV *tv, BOOL cancel)
{
    HWND e = tv->edit;
    if (!e)
        return;
    tv->edit = NULL;
    TVNODE *n = tv->editing;
    tv->editing = NULL;
    char buf[1024] = "";
    GetWindowTextA(e, buf, sizeof buf);
    if (node(tv, (HTREEITEM)n)) {
        NMTVDISPINFOA di;
        WCHAR w[1024];
        memset(&di, 0, sizeof di);
        fill_item(&di.item, n);
        di.item.mask |= TVIF_TEXT;
        di.item.cchTextMax = 1024;
        if (cancel)
            di.item.pszText = NULL;
        else if (tv->unicode_parent) {
            cc_a2w(buf, w, 1024);
            di.item.pszText = (LPSTR)w;
        } else
            di.item.pszText = buf;
        LRESULT r = notify_hdr(tv, wcode(tv, TVN_ENDLABELEDITA, TVN_ENDLABELEDITW), &di.hdr);
        if (!cancel && r && node(tv, (HTREEITEM)n) && !CC_ISCALLBACK(n->text)) {
            cc_setstr(&n->text, buf);
            update_scroll(tv);
        }
    }
    SetWindowLongA(e, GWL_WNDPROC, (LONG)tv->edit_orig);
    DestroyWindow(e);
    InvalidateRect(tv->self, NULL, TRUE);
    if (!GetFocus() || GetFocus() == e)
        SetFocus(tv->self);
}

/* ------------------------------------------------------------------ navigation */
static TVNODE *next_item(TV *tv, TVNODE *n, UINT code)
{
    refresh_visible(tv);
    switch (code) {
    case TVGN_ROOT:
        return tv->root.child;
    case TVGN_NEXT:
        return n ? n->next : NULL;
    case TVGN_PREVIOUS:
        return n ? n->prev : NULL;
    case TVGN_PARENT:
        return n && n->parent != &tv->root ? n->parent : NULL;
    case TVGN_CHILD:
        return n ? n->child : tv->root.child;
    case TVGN_FIRSTVISIBLE:
        return tv->top < tv->nvis ? tv->vis[tv->top] : NULL;
    case TVGN_NEXTVISIBLE: {
        int i = vis_index(tv, n);
        return i >= 0 && i + 1 < tv->nvis ? tv->vis[i + 1] : NULL;
    }
    case TVGN_PREVIOUSVISIBLE: {
        int i = vis_index(tv, n);
        return i > 0 ? tv->vis[i - 1] : NULL;
    }
    case TVGN_DROPHILITE:
        return tv->drop;
    case TVGN_CARET:
        return tv->sel;
    case TVGN_LASTVISIBLE:
        return tv->nvis ? tv->vis[tv->nvis - 1] : NULL;
    }
    return NULL;
}

static void on_key(TV *tv, UINT vk)
{
    NMTVKEYDOWN kd;
    kd.wVKey = (WORD)vk;
    kd.flags = 0;
    notify_hdr(tv, TVN_KEYDOWN, &kd.hdr);
    refresh_visible(tv);
    if (!tv->nvis)
        return;
    TVNODE *cur = tv->sel;
    int vi = cur ? vis_index(tv, cur) : -1;
    TVNODE *to = NULL;
    switch (vk) {
    case VK_UP:
        to = vi > 0 ? tv->vis[vi - 1] : (vi < 0 ? tv->vis[0] : NULL);
        break;
    case VK_DOWN:
        to = vi + 1 < tv->nvis ? tv->vis[vi + 1] : NULL;
        break;
    case VK_HOME:
        to = tv->vis[0];
        break;
    case VK_END:
        to = tv->vis[tv->nvis - 1];
        break;
    case VK_PRIOR:
        to = tv->vis[CC_MAX(0, vi - per_page(tv) + 1)];
        break;
    case VK_NEXT:
        to = tv->vis[CC_MIN(tv->nvis - 1, CC_MAX(vi, 0) + per_page(tv) - 1)];
        break;
    case VK_LEFT:
        if (cur && (cur->state & TVIS_EXPANDED) && cur->child)
            expand(tv, cur, TVE_COLLAPSE, TRUE);
        else if (cur && cur->parent != &tv->root)
            to = cur->parent;
        break;
    case VK_BACK:
        if (cur && cur->parent != &tv->root)
            to = cur->parent;
        break;
    case VK_RIGHT:
        if (cur && has_children(tv, cur)) {
            if (!(cur->state & TVIS_EXPANDED))
                expand(tv, cur, TVE_EXPAND, TRUE);
            else
                to = cur->child;
        }
        break;
    case VK_ADD:
        if (cur)
            expand(tv, cur, TVE_EXPAND, TRUE);
        break;
    case VK_SUBTRACT:
        if (cur)
            expand(tv, cur, TVE_COLLAPSE, TRUE);
        break;
    case VK_MULTIPLY:
        if (cur) {
            /* expand the whole branch */
            TVNODE *stack[64];
            int sp = 0;
            stack[sp++] = cur;
            while (sp) {
                TVNODE *x = stack[--sp];
                expand(tv, x, TVE_EXPAND, TRUE);
                for (TVNODE *c = x->child; c && sp < 64; c = c->next)
                    stack[sp++] = c;
            }
        }
        break;
    case VK_RETURN:
        notify_hdr(tv, NM_RETURN, &(NMHDR){ 0 });
        break;
    case VK_F2:
        if ((tstyle(tv) & TVS_EDITLABELS) && cur)
            edit_label(tv, cur);
        break;
    }
    if (to)
        select_node(tv, to, TVC_BYKEYBOARD);
}

static void on_char(TV *tv, char c)
{
    if ((BYTE)c < ' ')
        return;
    refresh_visible(tv);
    DWORD now = GetTickCount();
    int len = lstrlenA(tv->isearch);
    if (now - tv->isearch_time > 1000)
        len = 0;
    tv->isearch_time = now;
    if (len < (int)sizeof tv->isearch - 1) {
        tv->isearch[len] = c;
        tv->isearch[len + 1] = 0;
    }
    BOOL same = len == 1 && tv->isearch[0] == c;
    if (same)
        tv->isearch[1] = 0;
    int start = tv->sel ? vis_index(tv, tv->sel) : -1;
    if (!(len == 0 || same))
        start--;
    int wl = lstrlenA(tv->isearch);
    char buf[260];
    for (int k = 1; k <= tv->nvis; k++) {
        int i = (start + k + tv->nvis) % tv->nvis;
        node_text(tv, tv->vis[i], buf, sizeof buf);
        if (lstrlenA(buf) >= wl &&
            CompareStringA(LOCALE_USER_DEFAULT, NORM_IGNORECASE, buf, wl, tv->isearch, wl) == CSTR_EQUAL) {
            select_node(tv, tv->vis[i], TVC_BYKEYBOARD);
            return;
        }
    }
}

static void on_button(TV *tv, POINT pt, BOOL right, BOOL dbl)
{
    if (tv->edit)
        end_edit(tv, FALSE);
    UINT flags;
    TVNODE *n = hittest(tv, pt, &flags);
    if (GetFocus() != tv->self)
        SetFocus(tv->self);
    if (dbl) {
        tv->edit_pending = FALSE;
        KillTimer(tv->self, TVTIMER_EDIT);
        if (!notify_hdr(tv, right ? NM_RDBLCLK : NM_DBLCLK, &(NMHDR){ 0 }) && n && !right &&
            (flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON | TVHT_ONITEMSTATEICON)))
            expand(tv, n, TVE_TOGGLE, TRUE);
        return;
    }
    if (n && (flags & TVHT_ONITEMBUTTON) && !right) {
        expand(tv, n, TVE_TOGGLE, TRUE);
        return;
    }
    BOOL on_item = n && (flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON | TVHT_ONITEMSTATEICON |
                                  ((tstyle(tv) & TVS_FULLROWSELECT) ? TVHT_ONITEMRIGHT | TVHT_ONITEMINDENT : 0)));
    BOOL was_sel = on_item && n == tv->sel;
    /* wait for a drag or the release */
    SetCapture(tv->self);
    MSG m;
    BOOL dragged = FALSE;
    int dx = GetSystemMetrics(SM_CXDRAG), dy = GetSystemMetrics(SM_CYDRAG);
    if (on_item && right) {
        tv->drop = n;
        redraw_node(tv, n);
    }
    for (;;) {
        if (!GetMessageA(&m, NULL, 0, 0)) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message == WM_MOUSEMOVE && m.hwnd == tv->self) {
            POINT p = { (short)LOWORD(m.lParam), (short)HIWORD(m.lParam) };
            if (CC_ABS(p.x - pt.x) > dx || CC_ABS(p.y - pt.y) > dy) {
                dragged = TRUE;
                break;
            }
            continue;
        }
        if (m.message == (right ? WM_RBUTTONUP : WM_LBUTTONUP) || m.message == WM_CAPTURECHANGED ||
            (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE))
            break;
        TranslateMessage(&m);
        DispatchMessageA(&m);
        if (GetCapture() != tv->self)
            break;
    }
    if (GetCapture() == tv->self)
        ReleaseCapture();
    if (!IsWindow(tv->self))
        return;
    if (on_item && right && tv->drop == n) {
        tv->drop = NULL;
        redraw_node(tv, n);
    }
    if (dragged && on_item && !(tstyle(tv) & TVS_DISABLEDRAGDROP)) {
        if (!right)
            select_node(tv, n, TVC_BYMOUSE);
        notify_tv(tv, right ? TVN_BEGINRDRAGA : TVN_BEGINDRAGA, right ? TVN_BEGINRDRAGW : TVN_BEGINDRAGW, 0, NULL, n,
                  pt);
        return;
    }
    if (right) {
        if (!notify_hdr(tv, NM_RCLICK, &(NMHDR){ 0 })) {
            POINT sp = pt;
            ClientToScreen(tv->self, &sp);
            SendMessageA(tv->self, WM_CONTEXTMENU, (WPARAM)tv->self, MAKELPARAM(sp.x, sp.y));
        }
        return;
    }
    if (notify_hdr(tv, NM_CLICK, &(NMHDR){ 0 }))
        return;
    if (on_item) {
        select_node(tv, n, TVC_BYMOUSE);
        if (was_sel && (tstyle(tv) & TVS_EDITLABELS) && (flags & TVHT_ONITEMLABEL)) {
            tv->edit_pending = TRUE;
            tv->edit_item = n;
            SetTimer(tv->self, TVTIMER_EDIT, GetDoubleClickTime(), NULL);
        }
    }
}

/* ------------------------------------------------------------------ the window procedure */
static void set_font(TV *tv, HFONT f)
{
    tv->font = f;
    tv->font_h = cc_font_height(tv->self, f);
}

static LRESULT CALLBACK tv_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    TV *tv = tv_of(h);
    if (!tv && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        tv = CC_ALLOC(sizeof *tv);
        if (!tv)
            return FALSE;
        tv->self = h;
        tv->notify = ((CREATESTRUCTA *)lp)->hwndParent;
        tv->indent = 19;
        tv->bk = tv->text = (COLORREF)-1;
        tv->root.state = TVIS_EXPANDED;
        tv->root.level = -1;
        tv->visdirty = TRUE;
        CC_SETSTATE(h, tv);
        break;
    case WM_CREATE:
        tv->unicode_parent = cc_parent_unicode(h, tv->notify);
        set_font(tv, NULL);
        update_scroll(tv);
        return 0;
    case WM_DESTROY:
        tv->destroying = TRUE;
        if (tv->edit)
            end_edit(tv, TRUE);
        while (tv->root.child)
            delete_node(tv, tv->root.child);
        break;
    case WM_NCDESTROY:
        CC_FREE(tv->vis);
        CC_FREE(tv);
        CC_SETSTATE(h, 0);
        break;
    case WM_NOTIFYFORMAT:
        if (lp == NF_REQUERY)
            tv->unicode_parent = cc_parent_unicode(h, tv->notify);
        return tv->unicode_parent ? NFR_UNICODE : NFR_ANSI;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC dc = wp ? (HDC)wp : BeginPaint(h, &ps);
        tv_paint(tv, dc, wp ? NULL : &ps.rcPaint);
        if (!wp)
            EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        update_scroll(tv);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_SETFONT:
        set_font(tv, (HFONT)wp);
        update_scroll(tv);
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)tv->font;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        tv->has_focus = msg == WM_SETFOCUS;
        notify_hdr(tv, tv->has_focus ? NM_SETFOCUS : NM_KILLFOCUS, &(NMHDR){ 0 });
        if (tv->sel)
            redraw_node(tv, tv->sel);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_VSCROLL:
        if (tv->edit)
            end_edit(tv, FALSE);
        on_scroll(tv, SB_VERT, LOWORD(wp));
        return 0;
    case WM_HSCROLL:
        if (tv->edit)
            end_edit(tv, FALSE);
        on_scroll(tv, SB_HORZ, LOWORD(wp));
        return 0;
    case WM_MOUSEWHEEL: {
        int d = (short)HIWORD(wp) / WHEEL_DELTA;
        for (int k = 0; k < CC_ABS(d) * 3; k++)
            on_scroll(tv, SB_VERT, d > 0 ? SB_LINEUP : SB_LINEDOWN);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        on_button(tv, pt, msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK,
                  msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK);
        return 0;
    }
    case WM_TIMER:
        if (wp == TVTIMER_EDIT) {
            KillTimer(h, TVTIMER_EDIT);
            if (tv->edit_pending && node(tv, (HTREEITEM)tv->edit_item)) {
                tv->edit_pending = FALSE;
                edit_label(tv, tv->edit_item);
            }
        }
        return 0;
    case WM_KEYDOWN:
        on_key(tv, (UINT)wp);
        return 0;
    case WM_CHAR:
        on_char(tv, (char)wp);
        return 0;
    case WM_COMMAND:
        if ((HWND)lp == tv->edit && tv->edit)
            return 0;
        break;
    case WM_SYSCOLORCHANGE:
        InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    switch (msg) {
    case TVM_INSERTITEMA:
        return (LRESULT)insert_item(tv, (const TVINSERTSTRUCTA *)lp, FALSE);
    case TVM_INSERTITEMW:
        return (LRESULT)insert_item(tv, (const TVINSERTSTRUCTA *)lp, TRUE);
    case TVM_DELETEITEM: {
        if ((HTREEITEM)lp == TVI_ROOT || !lp) {
            while (tv->root.child)
                delete_node(tv, tv->root.child);
            tv->sel = tv->drop = NULL;
            tv->top = tv->scrollx = 0;
            structure_changed(tv);
            return TRUE;
        }
        TVNODE *n = node(tv, (HTREEITEM)lp);
        if (!n)
            return FALSE;
        if (tv->editing == n)
            end_edit(tv, TRUE);
        TVNODE *parent = n->parent;
        delete_node(tv, n);
        if (parent != &tv->root && !parent->child && parent->children != I_CHILDRENCALLBACK)
            parent->state &= ~TVIS_EXPANDED;
        structure_changed(tv);
        return TRUE;
    }
    case TVM_EXPAND:
        return expand(tv, node(tv, (HTREEITEM)lp), (UINT)wp, TRUE);
    case TVM_GETITEMRECT: {
        RECT *r = (RECT *)lp;
        if (!r)
            return FALSE;
        TVNODE *n = node(tv, *(HTREEITEM *)r);
        int vi = n ? vis_index(tv, n) : -1;
        if (vi < 0)
            return FALSE;
        TVRECTS ir;
        item_rects(tv, vi, &ir);
        *r = wp ? ir.label : ir.row;
        return TRUE;
    }
    case TVM_GETCOUNT:
        return tv->count;
    case TVM_GETINDENT:
        return tv->indent;
    case TVM_SETINDENT:
        tv->indent = CC_MAX((int)wp, 8);
        structure_changed(tv);
        return 0;
    case TVM_GETIMAGELIST:
        return (LRESULT)(wp == TVSIL_STATE ? tv->il_state : tv->il_normal);
    case TVM_SETIMAGELIST: {
        HIMAGELIST o;
        if (wp == TVSIL_STATE) {
            o = tv->il_state;
            tv->il_state = (HIMAGELIST)lp;
        } else {
            o = tv->il_normal;
            tv->il_normal = (HIMAGELIST)lp;
        }
        structure_changed(tv);
        return (LRESULT)o;
    }
    case TVM_GETNEXTITEM: {
        TVNODE *n = node(tv, (HTREEITEM)lp);
        UINT code = (UINT)wp & 0xFF;
        if (!n && code != TVGN_ROOT && code != TVGN_FIRSTVISIBLE && code != TVGN_DROPHILITE && code != TVGN_CARET &&
            code != TVGN_LASTVISIBLE && !(code == TVGN_CHILD && ((HTREEITEM)lp == TVI_ROOT || !lp)))
            return 0;
        return (LRESULT)next_item(tv, n, code);
    }
    case TVM_SELECTITEM: {
        TVNODE *n = node(tv, (HTREEITEM)lp);
        switch (wp & 0xFF) {
        case TVGN_CARET:
            return select_node(tv, n, TVC_UNKNOWN);
        case TVGN_DROPHILITE:
            if (tv->drop)
                redraw_node(tv, tv->drop);
            if (tv->drop)
                tv->drop->state &= ~TVIS_DROPHILITED;
            tv->drop = n;
            if (n) {
                n->state |= TVIS_DROPHILITED;
                redraw_node(tv, n);
            }
            if (tv->sel)
                redraw_node(tv, tv->sel);
            return TRUE;
        case TVGN_FIRSTVISIBLE: {
            int vi = n ? vis_index(tv, n) : -1;
            if (vi < 0)
                return FALSE;
            scroll_to(tv, SB_VERT, vi);
            return TRUE;
        }
        }
        return FALSE;
    }
    case TVM_GETITEMA:
        return get_item(tv, (TVITEMA *)lp, FALSE);
    case TVM_GETITEMW:
        return get_item(tv, (TVITEMA *)lp, TRUE);
    case TVM_SETITEMA:
    case TVM_SETITEMW: {
        const TVITEMA *it = (const TVITEMA *)lp;
        TVNODE *n = it ? node(tv, it->hItem) : NULL;
        if (!n)
            return FALSE;
        set_node(tv, n, it, msg == TVM_SETITEMW);
        if ((it->mask & TVIF_STATE) && (it->stateMask & TVIS_EXPANDED))
            tv->visdirty = TRUE;
        update_scroll(tv);
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    case TVM_EDITLABELA:
    case TVM_EDITLABELW:
        return (LRESULT)edit_label(tv, node(tv, (HTREEITEM)lp));
    case TVM_GETEDITCONTROL:
        return (LRESULT)tv->edit;
    case TVM_ENDEDITLABELNOW:
        end_edit(tv, wp != 0);
        return TRUE;
    case TVM_GETVISIBLECOUNT:
        return per_page(tv);
    case TVM_HITTEST: {
        TVHITTESTINFO *hi = (TVHITTESTINFO *)lp;
        if (!hi)
            return 0;
        UINT f;
        hi->hItem = (HTREEITEM)hittest(tv, hi->pt, &f);
        hi->flags = f;
        return (LRESULT)hi->hItem;
    }
    case TVM_CREATEDRAGIMAGE: {
        TVNODE *n = node(tv, (HTREEITEM)lp);
        if (!n || !tv->il_normal)
            return 0;
        int img = node_image(tv, n, FALSE);
        if (img < 0)
            return 0;
        int cx, cy;
        ImageList_GetIconSize(tv->il_normal, &cx, &cy);
        HIMAGELIST d = ImageList_Create(cx, cy, ILC_MASK | ILC_COLOR32, 1, 1);
        HICON ic = ImageList_GetIcon(tv->il_normal, img, ILD_NORMAL);
        if (d && ic)
            ImageList_ReplaceIcon(d, -1, ic);
        if (ic)
            DestroyIcon(ic);
        return (LRESULT)d;
    }
    case TVM_SORTCHILDREN: {
        TVNODE *p = (HTREEITEM)lp == TVI_ROOT || !lp ? &tv->root : node(tv, (HTREEITEM)lp);
        if (!p)
            return FALSE;
        sort_children(tv, p, wp != 0, NULL, 0);
        structure_changed(tv);
        return TRUE;
    }
    case TVM_SORTCHILDRENCB: {
        TVSORTCB *sc = (TVSORTCB *)lp;
        if (!sc)
            return FALSE;
        TVNODE *p = sc->hParent == TVI_ROOT || !sc->hParent ? &tv->root : node(tv, sc->hParent);
        if (!p)
            return FALSE;
        sort_children(tv, p, wp != 0, (TVCMP)sc->lpfnCompare, sc->lParam);
        structure_changed(tv);
        return TRUE;
    }
    case TVM_ENSUREVISIBLE:
        return ensure_visible(tv, node(tv, (HTREEITEM)lp));
    case TVM_GETISEARCHSTRINGA:
        if (lp)
            lstrcpyA((char *)lp, tv->isearch);
        return lstrlenA(tv->isearch);
    case TVM_GETISEARCHSTRINGW:
        if (lp)
            cc_a2w(tv->isearch, (WCHAR *)lp, 64);
        return lstrlenA(tv->isearch);
    case TVM_SETTOOLTIPS: {
        HWND o = tv->tooltips;
        tv->tooltips = (HWND)wp;
        return (LRESULT)o;
    }
    case TVM_GETTOOLTIPS:
        return (LRESULT)tv->tooltips;
    case TVM_SETITEMHEIGHT: {
        int o = row_h(tv);
        tv->itemh = (short)wp == -1 ? 0 : (int)wp;
        structure_changed(tv);
        return o;
    }
    case TVM_GETITEMHEIGHT:
        return row_h(tv);
    case TVM_SETBKCOLOR: {
        COLORREF o = tv->bk;
        tv->bk = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case TVM_GETBKCOLOR:
        return tv->bk;
    case TVM_SETTEXTCOLOR: {
        COLORREF o = tv->text;
        tv->text = (COLORREF)lp;
        InvalidateRect(h, NULL, TRUE);
        return o;
    }
    case TVM_GETTEXTCOLOR:
        return tv->text;
    case CCM_SETUNICODEFORMAT: {
        BOOL o = tv->unicode_parent;
        tv->unicode_parent = wp != 0;
        return o;
    }
    case CCM_GETUNICODEFORMAT:
        return tv->unicode_parent;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void treeview_register(void) { cc_register(WC_TREEVIEWA, tv_proc, CS_DBLCLKS, NULL, NULL, 0); }
