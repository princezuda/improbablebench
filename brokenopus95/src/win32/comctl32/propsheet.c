/* Property sheets and wizards: CreatePropertySheetPage/DestroyPropertySheetPage
 * and PropertySheet. The frame is a dialog holding a tab control (or, for a
 * wizard, a separator line) and the OK / Cancel / Apply / Help or Back /
 * Next / Finish buttons; each page is a child dialog made from the
 * application's template when first shown, and talks to the frame through
 * PSN_* notifications and PSM_* messages. */
#include "cc.h"
#include <prsht.h>

#define PSP_MAGIC 0x50535031u   /* 'PSP1' */

struct _PSP {
    DWORD magic;
    BOOL wide;
    PROPSHEETPAGEA *psp;    /* the application's structure, copied at dwSize bytes */
};

#define IDC_TAB    0x3020
#define IDC_APPLY  0x3021
#define IDC_BACK   0x3023
#define IDC_NEXT   0x3024
#define IDC_FINISH 0x3025
#define IDC_LINE   0x3026

typedef struct {
    HWND dlg, tab;
    HPROPSHEETPAGE *pages;
    HWND *hwnd;             /* created page dialogs, NULL until first shown */
    BOOL *dirty;
    int n, cur;
    DWORD flags;
    BOOL wide;
    BOOL wizard, modeless;
    BOOL done;
    INT_PTR result;
    BOOL applied;
    int restart;            /* ID_PSRESTARTWINDOWS / ID_PSREBOOTSYSTEM */
    RECT page_rc;           /* where pages go, frame client coordinates */
    PFNPROPSHEETCALLBACK callback;
    HIMAGELIST icons;
    char caption[256];
    BOOL cancel_to_close;
    DWORD wizbuttons;
} SHEET;

static const char sheetprop[] = "CC32PropSheet";

/* ------------------------------------------------------------------ dialog templates */
static const WORD *skip_sz(const WORD *p)
{
    if (*p == 0xFFFF)
        return p + 2;
    while (*p)
        p++;
    return p + 1;
}

/* size in bytes of a DLGTEMPLATE or DLGTEMPLATEEX with all its items */
static DWORD template_size(const void *tmpl, const WCHAR **title)
{
    const WORD *p = tmpl;
    BOOL ex = p[1] == 0xFFFF;
    DWORD style;
    int n;
    if (ex) {
        style = *(const DWORD *)(p + 6);
        n = p[8];
        p += 13;
    } else {
        style = *(const DWORD *)p;
        n = p[4];
        p += 9;
    }
    p = skip_sz(p);    /* menu */
    p = skip_sz(p);    /* class */
    if (title)
        *title = (const WCHAR *)p;
    p = skip_sz(p);    /* title */
    if (style & DS_SETFONT) {
        p += ex ? 3 : 1;
        p = skip_sz(p);
    }
    for (int i = 0; i < n; i++) {
        p = (const WORD *)(((ULONG_PTR)p + 3) & ~3);
        p += ex ? 12 : 9;
        p = skip_sz(p);    /* class */
        p = skip_sz(p);    /* text */
        WORD extra = *p++;
        p = (const WORD *)((const BYTE *)p + extra);
    }
    return (DWORD)((const BYTE *)p - (const BYTE *)tmpl);
}

static const void *page_template(struct _PSP *pg, DWORD *size)
{
    PROPSHEETPAGEA *psp = pg->psp;
    if (psp->dwFlags & PSP_DLGINDIRECT) {
        *size = template_size(psp->pResource, NULL);
        return psp->pResource;
    }
    HRSRC r = pg->wide ? FindResourceW(psp->hInstance, (LPCWSTR)psp->pszTemplate, (LPCWSTR)RT_DIALOG)
                       : FindResourceA(psp->hInstance, psp->pszTemplate, (LPCSTR)RT_DIALOG);
    if (!r)
        return NULL;
    const void *t = LockResource(LoadResource(psp->hInstance, r));
    if (t)
        *size = CC_MAX(SizeofResource(psp->hInstance, r), template_size(t, NULL));
    return t;
}

static void page_title(struct _PSP *pg, char *buf, int n)
{
    PROPSHEETPAGEA *psp = pg->psp;
    buf[0] = 0;
    if (psp->dwFlags & PSP_USETITLE) {
        if (IS_INTRESOURCE(psp->pszTitle))
            LoadStringA(psp->hInstance, (UINT)(UINT_PTR)psp->pszTitle, buf, n);
        else if (pg->wide)
            cc_w2a((const WCHAR *)psp->pszTitle, buf, n);
        else
            lstrcpynA(buf, psp->pszTitle, n);
        return;
    }
    DWORD size;
    const void *t = page_template(pg, &size);
    if (t) {
        const WCHAR *title;
        template_size(t, &title);
        cc_w2a(title, buf, n);
    }
}

static void page_extent(struct _PSP *pg, int *cx, int *cy)
{
    DWORD size;
    const void *t = page_template(pg, &size);
    *cx = *cy = 0;
    if (t) {
        BOOL ex;
        DWORD style;
        cc_template_size(t, &ex, cx, cy, &style);
    }
}

/* ------------------------------------------------------------------ pages */
static HPROPSHEETPAGE create_page(const PROPSHEETPAGEA *src, BOOL wide)
{
    if (!src || src->dwSize < PROPSHEETPAGEA_V1_SIZE)
        return NULL;
    struct _PSP *pg = CC_ALLOC(sizeof *pg);
    if (!pg)
        return NULL;
    pg->magic = PSP_MAGIC;
    pg->wide = wide;
    DWORD sz = CC_MAX(src->dwSize, sizeof(PROPSHEETPAGEA));
    pg->psp = CC_ALLOC(sz);
    if (!pg->psp) {
        CC_FREE(pg);
        return NULL;
    }
    memcpy(pg->psp, src, src->dwSize);
    /* keep our own copies of the strings the page may need later */
    PROPSHEETPAGEA *p = pg->psp;
    if (!(p->dwFlags & PSP_DLGINDIRECT) && !IS_INTRESOURCE(src->pszTemplate)) {
        if (wide) {
            int n = lstrlenW((const WCHAR *)src->pszTemplate) + 1;
            WCHAR *w = CC_ALLOC(n * 2);
            if (w)
                memcpy(w, src->pszTemplate, n * 2);
            p->pszTemplate = (LPCSTR)w;
        } else
            p->pszTemplate = cc_strdup(src->pszTemplate);
    }
    if ((p->dwFlags & PSP_USETITLE) && !IS_INTRESOURCE(src->pszTitle)) {
        if (wide) {
            int n = lstrlenW((const WCHAR *)src->pszTitle) + 1;
            WCHAR *w = CC_ALLOC(n * 2);
            if (w)
                memcpy(w, src->pszTitle, n * 2);
            p->pszTitle = (LPCSTR)w;
        } else
            p->pszTitle = cc_strdup(src->pszTitle);
    }
    if ((p->dwFlags & PSP_USEREFPARENT) && p->pcRefParent)
        (*p->pcRefParent)++;
    if ((p->dwFlags & PSP_USECALLBACK) && p->pfnCallback) {
        if (!p->pfnCallback(NULL, PSPCB_CREATE, (LPPROPSHEETPAGEA)p)) {
            DestroyPropertySheetPage((HPROPSHEETPAGE)pg);
            return NULL;
        }
    }
    return (HPROPSHEETPAGE)pg;
}

HPROPSHEETPAGE WINAPI CreatePropertySheetPageA(LPCPROPSHEETPAGEA psp) { return create_page(psp, FALSE); }
HPROPSHEETPAGE WINAPI CreatePropertySheetPageW(LPCPROPSHEETPAGEW psp) { return create_page((const PROPSHEETPAGEA *)psp, TRUE); }

static struct _PSP *page_get(HPROPSHEETPAGE h)
{
    struct _PSP *pg = (struct _PSP *)h;
    if (!pg || IsBadReadPtr(pg, sizeof *pg) || pg->magic != PSP_MAGIC)
        return NULL;
    return pg;
}

BOOL WINAPI DestroyPropertySheetPage(HPROPSHEETPAGE h)
{
    struct _PSP *pg = page_get(h);
    if (!pg)
        return FALSE;
    PROPSHEETPAGEA *p = pg->psp;
    if ((p->dwFlags & PSP_USECALLBACK) && p->pfnCallback)
        p->pfnCallback(NULL, PSPCB_RELEASE, (LPPROPSHEETPAGEA)p);
    if ((p->dwFlags & PSP_USEREFPARENT) && p->pcRefParent && *p->pcRefParent)
        (*p->pcRefParent)--;
    if (!(p->dwFlags & PSP_DLGINDIRECT) && !IS_INTRESOURCE(p->pszTemplate))
        CC_FREE((void *)p->pszTemplate);
    if ((p->dwFlags & PSP_USETITLE) && !IS_INTRESOURCE(p->pszTitle))
        CC_FREE((void *)p->pszTitle);
    pg->magic = 0;
    CC_FREE(p);
    CC_FREE(pg);
    return TRUE;
}

/* ------------------------------------------------------------------ the sheet */
static SHEET *sheet_of(HWND dlg) { return GetPropA(dlg, sheetprop); }

static LRESULT page_notify(SHEET *s, int i, UINT code, LPARAM lp)
{
    if (i < 0 || i >= s->n || !s->hwnd[i])
        return 0;
    PSHNOTIFY nm;
    nm.hdr.hwndFrom = s->dlg;
    nm.hdr.idFrom = 0;
    nm.hdr.code = code;
    nm.lParam = lp;
    SetWindowLongA(s->hwnd[i], DWL_MSGRESULT, 0);
    return SendMessageA(s->hwnd[i], WM_NOTIFY, 0, (LPARAM)&nm);
}

static HWND create_page_window(SHEET *s, int i)
{
    if (s->hwnd[i])
        return s->hwnd[i];
    struct _PSP *pg = page_get(s->pages[i]);
    if (!pg)
        return NULL;
    DWORD size = 0;
    const void *t = page_template(pg, &size);
    if (!t || !size)
        return NULL;
    /* a page is always a control-parent child of the frame, whatever its template says */
    BYTE *copy = CC_ALLOC(size + 16);
    if (!copy)
        return NULL;
    memcpy(copy, t, size);
    WORD *w = (WORD *)copy;
    DWORD *style, *exstyle;
    if (w[1] == 0xFFFF) {
        exstyle = (DWORD *)(w + 4);
        style = (DWORD *)(w + 6);
    } else {
        style = (DWORD *)w;
        exstyle = (DWORD *)(w + 2);
    }
    *style = (*style & ~(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | DS_MODALFRAME | WS_VISIBLE |
                         WS_DISABLED | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) |
             WS_CHILD | DS_3DLOOK | DS_CONTROL | WS_TABSTOP;
    *exstyle |= WS_EX_CONTROLPARENT;
    PROPSHEETPAGEA *p = pg->psp;
    HWND h = pg->wide ? CreateDialogIndirectParamW(p->hInstance, (LPCDLGTEMPLATEW)copy, s->dlg, p->pfnDlgProc, (LPARAM)p)
                      : CreateDialogIndirectParamA(p->hInstance, (LPCDLGTEMPLATEA)copy, s->dlg, p->pfnDlgProc, (LPARAM)p);
    CC_FREE(copy);
    if (!h)
        return NULL;
    s->hwnd[i] = h;
    SetWindowPos(h, HWND_TOP, s->page_rc.left, s->page_rc.top, s->page_rc.right - s->page_rc.left,
                 s->page_rc.bottom - s->page_rc.top, SWP_NOACTIVATE);
    return h;
}

static void set_button_text(SHEET *s, int id, const char *t)
{
    HWND b = GetDlgItem(s->dlg, id);
    if (b)
        SetWindowTextA(b, t);
}

static void wizard_buttons(SHEET *s)
{
    if (!s->wizard)
        return;
    DWORD f = s->wizbuttons;
    HWND back = GetDlgItem(s->dlg, IDC_BACK), next = GetDlgItem(s->dlg, IDC_NEXT), fin = GetDlgItem(s->dlg, IDC_FINISH);
    EnableWindow(back, (f & PSWIZB_BACK) != 0);
    BOOL finish = (f & (PSWIZB_FINISH | PSWIZB_DISABLEDFINISH)) != 0;
    if (s->flags & PSH_WIZARDHASFINISH) {
        ShowWindow(fin, SW_SHOW);
        EnableWindow(fin, !(f & PSWIZB_DISABLEDFINISH));
        EnableWindow(next, (f & PSWIZB_NEXT) != 0);
    } else {
        ShowWindow(next, finish ? SW_HIDE : SW_SHOW);
        ShowWindow(fin, finish ? SW_SHOW : SW_HIDE);
        EnableWindow(next, (f & PSWIZB_NEXT) != 0);
        EnableWindow(fin, !(f & PSWIZB_DISABLEDFINISH));
    }
    SendMessageA(s->dlg, DM_SETDEFID, finish && !(s->flags & PSH_WIZARDHASFINISH) ? IDC_FINISH : IDC_NEXT, 0);
}

static int index_of_id(SHEET *s, INT_PTR id)
{
    for (int i = 0; i < s->n; i++) {
        struct _PSP *pg = page_get(s->pages[i]);
        if (pg && !(pg->psp->dwFlags & PSP_DLGINDIRECT) && pg->psp->pszTemplate == (LPCSTR)id)
            return i;
    }
    return -1;
}

/* make page i current; dir is the direction for PSN_SETACTIVE refusals */
static BOOL show_page(SHEET *s, int i, int dir)
{
    for (int guard = 0; guard < s->n + 1; guard++) {
        if (i < 0 || i >= s->n)
            return FALSE;
        HWND h = create_page_window(s, i);
        if (!h)
            return FALSE;
        LRESULT r = page_notify(s, i, PSN_SETACTIVE, 0);
        if (r == 0)
            break;
        if (r == -1) {
            i += dir ? dir : 1;
            continue;
        }
        int j = index_of_id(s, r);
        if (j < 0)
            break;
        i = j;
    }
    HWND old = s->cur >= 0 && s->cur < s->n ? s->hwnd[s->cur] : NULL;
    s->cur = i;
    if (s->tab)
        SendMessageA(s->tab, TCM_SETCURSEL, i, 0);
    if (old && old != s->hwnd[i])
        ShowWindow(old, SW_HIDE);
    ShowWindow(s->hwnd[i], SW_SHOW);
    if (s->wizard) {
        char t[256];
        page_title(page_get(s->pages[i]), t, sizeof t);
        SetWindowTextA(s->dlg, t[0] ? t : s->caption);
    }
    return TRUE;
}

/* leaving the current page: PSN_KILLACTIVE, TRUE = it refuses */
static BOOL leave_page(SHEET *s)
{
    if (s->cur < 0 || !s->hwnd[s->cur])
        return FALSE;
    return page_notify(s, s->cur, PSN_KILLACTIVE, 0) != 0;
}

static BOOL apply(SHEET *s, BOOL closing)
{
    if (leave_page(s))
        return FALSE;
    for (int i = 0; i < s->n; i++) {
        if (!s->hwnd[i])
            continue;
        LRESULT r = page_notify(s, i, PSN_APPLY, closing);
        if (r == PSNRET_INVALID_NOCHANGEPAGE || r == PSNRET_INVALID) {
            if (i != s->cur)
                show_page(s, i, 0);
            return FALSE;
        }
    }
    for (int i = 0; i < s->n; i++)
        s->dirty[i] = FALSE;
    s->applied = TRUE;
    EnableWindow(GetDlgItem(s->dlg, IDC_APPLY), FALSE);
    /* the current page is active again after an Apply that keeps the sheet open */
    if (!closing && s->cur >= 0)
        page_notify(s, s->cur, PSN_SETACTIVE, 0);
    return TRUE;
}

static void finish(SHEET *s, INT_PTR result)
{
    s->done = TRUE;
    s->result = result;
    if (s->modeless) {
        /* the application destroys a modeless sheet once PSM_GETCURRENTPAGEHWND says NULL */
        ShowWindow(s->dlg, SW_HIDE);
    }
}

static void cancel(SHEET *s)
{
    if (s->cur >= 0 && page_notify(s, s->cur, PSN_QUERYCANCEL, 0))
        return;
    for (int i = 0; i < s->n; i++)
        if (s->hwnd[i])
            page_notify(s, i, PSN_RESET, 0);
    finish(s, s->applied ? (s->restart ? s->restart : 1) : 0);
}

static void add_tab(SHEET *s, int at)
{
    struct _PSP *pg = page_get(s->pages[at]);
    if (!pg)
        return;
    char t[256];
    page_title(pg, t, sizeof t);
    TCITEMA ti;
    memset(&ti, 0, sizeof ti);
    ti.mask = TCIF_TEXT;
    ti.pszText = t;
    PROPSHEETPAGEA *p = pg->psp;
    if ((p->dwFlags & (PSP_USEHICON | PSP_USEICONID)) && s->icons) {
        HICON ic = (p->dwFlags & PSP_USEHICON) ? p->hIcon
                                               : (HICON)LoadImageA(p->hInstance, p->pszIcon, IMAGE_ICON, 16, 16, 0);
        if (ic) {
            ti.mask |= TCIF_IMAGE;
            ti.iImage = ImageList_ReplaceIcon(s->icons, -1, ic);
        }
    }
    SendMessageA(s->tab, TCM_INSERTITEMA, at, (LPARAM)&ti);
}

static BOOL add_page(SHEET *s, int at, HPROPSHEETPAGE hp)
{
    struct _PSP *pg = page_get(hp);
    if (!pg)
        return FALSE;
    if (at < 0 || at > s->n)
        at = s->n;
    HPROPSHEETPAGE *np = CC_REALLOC(s->pages, (s->n + 1) * sizeof *np);
    HWND *nh = CC_REALLOC(s->hwnd, (s->n + 1) * sizeof *nh);
    BOOL *nd = CC_REALLOC(s->dirty, (s->n + 1) * sizeof *nd);
    if (np)
        s->pages = np;
    if (nh)
        s->hwnd = nh;
    if (nd)
        s->dirty = nd;
    if (!np || !nh || !nd)
        return FALSE;
    memmove(&s->pages[at + 1], &s->pages[at], (s->n - at) * sizeof *np);
    memmove(&s->hwnd[at + 1], &s->hwnd[at], (s->n - at) * sizeof *nh);
    memmove(&s->dirty[at + 1], &s->dirty[at], (s->n - at) * sizeof *nd);
    s->pages[at] = hp;
    s->hwnd[at] = NULL;
    s->dirty[at] = FALSE;
    s->n++;
    if (s->cur >= at && s->dlg)
        s->cur++;
    if (s->tab)
        add_tab(s, at);
    return TRUE;
}

static void remove_page(SHEET *s, int i)
{
    if (i < 0 || i >= s->n)
        return;
    if (s->hwnd[i])
        DestroyWindow(s->hwnd[i]);
    DestroyPropertySheetPage(s->pages[i]);
    memmove(&s->pages[i], &s->pages[i + 1], (s->n - i - 1) * sizeof *s->pages);
    memmove(&s->hwnd[i], &s->hwnd[i + 1], (s->n - i - 1) * sizeof *s->hwnd);
    memmove(&s->dirty[i], &s->dirty[i + 1], (s->n - i - 1) * sizeof *s->dirty);
    s->n--;
    if (s->tab)
        SendMessageA(s->tab, TCM_DELETEITEM, i, 0);
    if (s->cur == i) {
        s->cur = -1;
        if (s->n)
            show_page(s, i < s->n ? i : s->n - 1, 0);
    } else if (s->cur > i)
        s->cur--;
}

static int page_index(SHEET *s, WPARAM wp, LPARAM lp)
{
    if (lp) {
        for (int i = 0; i < s->n; i++)
            if (s->pages[i] == (HPROPSHEETPAGE)lp)
                return i;
        return -1;
    }
    return (int)wp;
}

static HWND make_button(SHEET *s, int id, const char *text, RECT r, DWORD extra)
{
    HWND b = CreateWindowExA(0, "Button", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | extra, r.left, r.top,
                             r.right - r.left, r.bottom - r.top, s->dlg, (HMENU)(INT_PTR)id, cc_inst, NULL);
    SendMessageA(b, WM_SETFONT, SendMessageA(s->dlg, WM_GETFONT, 0, 0), FALSE);
    return b;
}

static void build_frame(SHEET *s)
{
    HWND dlg = s->dlg;
    /* the largest page decides the size (dialog units), at least the standard minimum */
    int cx = s->wizard ? 0 : 212 - 14, cy = 0;
    for (int i = 0; i < s->n; i++) {
        int w, h;
        page_extent(page_get(s->pages[i]), &w, &h);
        cx = CC_MAX(cx, w);
        cy = CC_MAX(cy, h);
    }
    RECT du = { 0, 0, cx, cy };
    MapDialogRect(dlg, &du);
    RECT m = { 0, 0, 7, 7 }, bt = { 0, 0, 50, 14 }, gap = { 0, 0, 4, 4 };
    MapDialogRect(dlg, &m);
    MapDialogRect(dlg, &bt);
    MapDialogRect(dlg, &gap);
    int mx = m.right, my = m.bottom, bw = bt.right, bh = bt.bottom;
    HFONT font = (HFONT)SendMessageA(dlg, WM_GETFONT, 0, 0);
    int client_w, client_h;
    if (s->wizard) {
        SetRect(&s->page_rc, 0, 0, du.right, du.bottom);
        int line_y = s->page_rc.bottom + my / 2;
        client_w = du.right;
        client_h = line_y + 2 + my + bh + my;
        HWND line = CreateWindowExA(0, "Static", NULL, WS_CHILD | WS_VISIBLE | SS_ETCHEDHORZ, mx, line_y,
                                    client_w - 2 * mx, 2, dlg, (HMENU)IDC_LINE, cc_inst, NULL);
        (void)line;
        int by = line_y + 2 + my;
        int x = client_w - mx;
        if (s->flags & PSH_HASHELP) {
            make_button(s, IDHELP, "Help", (RECT){ x - bw, by, x, by + bh }, 0);
            x -= bw + gap.right;
        }
        make_button(s, IDCANCEL, "Cancel", (RECT){ x - bw, by, x, by + bh }, 0);
        x -= bw + gap.right;
        if (s->flags & PSH_WIZARDHASFINISH) {
            make_button(s, IDC_FINISH, "Finish", (RECT){ x - bw, by, x, by + bh }, 0);
            x -= bw + gap.right;
            make_button(s, IDC_NEXT, "&Next >", (RECT){ x - bw, by, x, by + bh }, BS_DEFPUSHBUTTON);
            x -= bw;
        } else {
            make_button(s, IDC_NEXT, "&Next >", (RECT){ x - bw, by, x, by + bh }, BS_DEFPUSHBUTTON);
            make_button(s, IDC_FINISH, "Finish", (RECT){ x - bw, by, x, by + bh }, 0);
            x -= bw;
        }
        make_button(s, IDC_BACK, "< &Back", (RECT){ x - bw, by, x, by + bh }, 0);
        s->wizbuttons = PSWIZB_BACK | PSWIZB_NEXT;
    } else {
        s->tab = CreateWindowExA(0, WC_TABCONTROLA, NULL, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, mx, my,
                                 10, 10, dlg, (HMENU)IDC_TAB, cc_inst, NULL);
        SendMessageA(s->tab, WM_SETFONT, (WPARAM)font, FALSE);
        s->icons = ImageList_Create(16, 16, ILC_MASK | ILC_COLOR32, 4, 4);
        SendMessageA(s->tab, TCM_SETIMAGELIST, 0, (LPARAM)s->icons);
        /* the tabs first, so the tab control can report its row height */
        for (int i = 0; i < s->n; i++)
            add_tab(s, i);
        RECT disp = { 0, 0, du.right, du.bottom };
        SendMessageA(s->tab, TCM_ADJUSTRECT, TRUE, (LPARAM)&disp);
        int tw = disp.right - disp.left, th = disp.bottom - disp.top;
        SetWindowPos(s->tab, NULL, mx, my, tw, th, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT pr = { 0, 0, tw, th };
        SendMessageA(s->tab, TCM_ADJUSTRECT, FALSE, (LPARAM)&pr);
        OffsetRect(&pr, mx, my);
        s->page_rc = pr;
        client_w = mx + tw + mx;
        int by = my + th + my;
        client_h = by + bh + my;
        int x = client_w - mx;
        if (s->flags & PSH_HASHELP) {
            make_button(s, IDHELP, "Help", (RECT){ x - bw, by, x, by + bh }, 0);
            x -= bw + gap.right;
        }
        if (!(s->flags & PSH_NOAPPLYNOW)) {
            make_button(s, IDC_APPLY, "&Apply", (RECT){ x - bw, by, x, by + bh }, 0);
            EnableWindow(GetDlgItem(dlg, IDC_APPLY), FALSE);
            x -= bw + gap.right;
        }
        make_button(s, IDCANCEL, "Cancel", (RECT){ x - bw, by, x, by + bh }, 0);
        x -= bw + gap.right;
        make_button(s, IDOK, "OK", (RECT){ x - bw, by, x, by + bh }, BS_DEFPUSHBUTTON);
    }
    RECT wr = { 0, 0, client_w, client_h };
    AdjustWindowRectEx(&wr, GetWindowLongA(dlg, GWL_STYLE), FALSE, GetWindowLongA(dlg, GWL_EXSTYLE));
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    /* centred over the owner */
    RECT orc;
    HWND owner = GetWindow(dlg, GW_OWNER);
    if (owner)
        GetWindowRect(owner, &orc);
    else
        SetRect(&orc, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int x = orc.left + (orc.right - orc.left - ww) / 2, y = orc.top + (orc.bottom - orc.top - wh) / 2;
    x = CC_MAX(0, CC_MIN(x, GetSystemMetrics(SM_CXSCREEN) - ww));
    y = CC_MAX(0, CC_MIN(y, GetSystemMetrics(SM_CYSCREEN) - wh));
    SetWindowPos(dlg, NULL, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void switch_rel(SHEET *s, int delta)
{
    if (s->wizard || s->n < 2)
        return;
    int to = (s->cur + delta + s->n) % s->n;
    if (leave_page(s))
        return;
    show_page(s, to, delta);
}

static void on_wizard(SHEET *s, UINT code)
{
    int dir = code == PSN_WIZBACK ? -1 : 1;
    LRESULT r = page_notify(s, s->cur, code, 0);
    if (code == PSN_WIZFINISH) {
        if (!r) {
            s->applied = TRUE;
            finish(s, s->restart ? s->restart : 1);
        }
        return;
    }
    if (r == -1)
        return;
    int to = r ? index_of_id(s, r) : s->cur + dir;
    if (to >= 0 && to < s->n)
        show_page(s, to, dir);
}

static INT_PTR CALLBACK frame_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    SHEET *s = sheet_of(dlg);
    switch (msg) {
    case WM_INITDIALOG:
        s = (SHEET *)lp;
        s->dlg = dlg;
        SetPropA(dlg, sheetprop, s);
        SetWindowTextA(dlg, s->caption);
        build_frame(s);
        return FALSE;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        if (!s || !nm || nm->hwndFrom != s->tab)
            break;
        if (nm->code == TCN_SELCHANGING) {
            SetWindowLongA(dlg, DWL_MSGRESULT, leave_page(s));
            return TRUE;
        }
        if (nm->code == TCN_SELCHANGE) {
            int to = SendMessageA(s->tab, TCM_GETCURSEL, 0, 0);
            if (!show_page(s, to, to > s->cur ? 1 : -1))
                SendMessageA(s->tab, TCM_SETCURSEL, s->cur, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND:
        if (!s)
            break;
        switch (LOWORD(wp)) {
        case IDOK:
            if (s->wizard)
                break;
            if (apply(s, TRUE))
                finish(s, s->restart ? s->restart : (s->applied ? 1 : 0));
            return TRUE;
        case IDCANCEL:
            cancel(s);
            return TRUE;
        case IDC_APPLY:
            apply(s, FALSE);
            return TRUE;
        case IDHELP:
            page_notify(s, s->cur, PSN_HELP, 0);
            return TRUE;
        case IDC_BACK:
            on_wizard(s, PSN_WIZBACK);
            return TRUE;
        case IDC_NEXT:
            on_wizard(s, PSN_WIZNEXT);
            return TRUE;
        case IDC_FINISH:
            on_wizard(s, PSN_WIZFINISH);
            return TRUE;
        }
        break;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE && s) {
            cancel(s);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        if (s)
            cancel(s);
        return TRUE;
    case WM_DESTROY:
        if (s) {
            for (int i = 0; i < s->n; i++)
                if (s->hwnd[i]) {
                    DestroyWindow(s->hwnd[i]);
                    s->hwnd[i] = NULL;
                }
        }
        return FALSE;
    case WM_NCDESTROY:
        if (s) {
            RemovePropA(dlg, sheetprop);
            for (int i = 0; i < s->n; i++)
                DestroyPropertySheetPage(s->pages[i]);
            CC_FREE(s->pages);
            CC_FREE(s->hwnd);
            CC_FREE(s->dirty);
            if (s->icons)
                ImageList_Destroy(s->icons);
            if (s->modeless)
                CC_FREE(s);
            else
                s->dlg = NULL;
        }
        return FALSE;
    }
    if (!s)
        return FALSE;
    switch (msg) {
    case PSM_SETCURSEL: {
        int i = page_index(s, wp, lp);
        if (i < 0 || i >= s->n)
            return FALSE;
        if (i != s->cur && leave_page(s))
            return FALSE;
        SetWindowLongA(dlg, DWL_MSGRESULT, show_page(s, i, i > s->cur ? 1 : -1));
        return TRUE;
    }
    case PSM_SETCURSELID: {
        int i = index_of_id(s, lp);
        SetWindowLongA(dlg, DWL_MSGRESULT, i >= 0 && show_page(s, i, 0));
        return TRUE;
    }
    case PSM_REMOVEPAGE:
        remove_page(s, page_index(s, wp, lp));
        return TRUE;
    case PSM_ADDPAGE:
        SetWindowLongA(dlg, DWL_MSGRESULT, add_page(s, s->n, (HPROPSHEETPAGE)lp));
        return TRUE;
    case PSM_CHANGED:
        for (int i = 0; i < s->n; i++)
            if (s->hwnd[i] == (HWND)wp)
                s->dirty[i] = TRUE;
        EnableWindow(GetDlgItem(dlg, IDC_APPLY), TRUE);
        return TRUE;
    case PSM_UNCHANGED: {
        BOOL any = FALSE;
        for (int i = 0; i < s->n; i++) {
            if (s->hwnd[i] == (HWND)wp)
                s->dirty[i] = FALSE;
            any |= s->dirty[i];
        }
        if (!any)
            EnableWindow(GetDlgItem(dlg, IDC_APPLY), FALSE);
        return TRUE;
    }
    case PSM_RESTARTWINDOWS:
        if (s->restart != ID_PSREBOOTSYSTEM)
            s->restart = ID_PSRESTARTWINDOWS;
        return TRUE;
    case PSM_REBOOTSYSTEM:
        s->restart = ID_PSREBOOTSYSTEM;
        return TRUE;
    case PSM_CANCELTOCLOSE:
        s->cancel_to_close = TRUE;
        set_button_text(s, IDOK, "Close");
        EnableWindow(GetDlgItem(dlg, IDCANCEL), FALSE);
        return TRUE;
    case PSM_QUERYSIBLINGS:
        for (int i = 0; i < s->n; i++)
            if (s->hwnd[i]) {
                LRESULT r = SendMessageA(s->hwnd[i], PSM_QUERYSIBLINGS, wp, lp);
                if (r) {
                    SetWindowLongA(dlg, DWL_MSGRESULT, r);
                    return TRUE;
                }
            }
        SetWindowLongA(dlg, DWL_MSGRESULT, 0);
        return TRUE;
    case PSM_APPLY:
        SetWindowLongA(dlg, DWL_MSGRESULT, apply(s, FALSE));
        return TRUE;
    case PSM_SETTITLEA:
    case PSM_SETTITLEW: {
        char t[256];
        if (IS_INTRESOURCE(lp))
            LoadStringA((HINSTANCE)GetWindowLongA(dlg, GWL_HINSTANCE), (UINT)lp, t, sizeof t);
        else if (msg == PSM_SETTITLEW)
            cc_w2a((const WCHAR *)lp, t, sizeof t);
        else
            lstrcpynA(t, (const char *)lp, sizeof t);
        if (wp & PSH_PROPTITLE)
            wsprintfA(s->caption, "%s Properties", t);
        else
            lstrcpynA(s->caption, t, sizeof s->caption);
        SetWindowTextA(dlg, s->caption);
        return TRUE;
    }
    case PSM_SETWIZBUTTONS:
        s->wizbuttons = (DWORD)lp;
        wizard_buttons(s);
        return TRUE;
    case PSM_PRESSBUTTON: {
        static const int ids[] = { IDC_BACK, IDC_NEXT, IDC_FINISH, IDOK, IDC_APPLY, IDCANCEL, IDHELP };
        if (wp < sizeof ids / sizeof *ids) {
            HWND b = GetDlgItem(dlg, ids[wp]);
            if (b && IsWindowEnabled(b))
                PostMessageA(dlg, WM_COMMAND, MAKEWPARAM(ids[wp], BN_CLICKED), (LPARAM)b);
        }
        return TRUE;
    }
    case PSM_SETFINISHTEXTA:
    case PSM_SETFINISHTEXTW: {
        char t[128];
        if (msg == PSM_SETFINISHTEXTW)
            cc_w2a((const WCHAR *)lp, t, sizeof t);
        else
            lstrcpynA(t, (const char *)lp, sizeof t);
        set_button_text(s, IDC_FINISH, t);
        ShowWindow(GetDlgItem(dlg, IDC_NEXT), SW_HIDE);
        ShowWindow(GetDlgItem(dlg, IDC_BACK), SW_HIDE);
        ShowWindow(GetDlgItem(dlg, IDC_FINISH), SW_SHOW);
        EnableWindow(GetDlgItem(dlg, IDC_FINISH), TRUE);
        return TRUE;
    }
    case PSM_GETTABCONTROL:
        SetWindowLongA(dlg, DWL_MSGRESULT, (LONG)s->tab);
        return TRUE;
    case PSM_ISDIALOGMESSAGE: {
        MSG *m = (MSG *)lp;
        BOOL r = FALSE;
        if (m && m->message == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 &&
            (m->wParam == VK_TAB || m->wParam == VK_PRIOR || m->wParam == VK_NEXT) &&
            (m->hwnd == dlg || IsChild(dlg, m->hwnd))) {
            BOOL back = m->wParam == VK_PRIOR || (m->wParam == VK_TAB && GetKeyState(VK_SHIFT) < 0);
            switch_rel(s, back ? -1 : 1);
            r = TRUE;
        } else if (m)
            r = IsDialogMessageA(dlg, m);
        SetWindowLongA(dlg, DWL_MSGRESULT, r);
        return TRUE;
    }
    case PSM_GETCURRENTPAGEHWND:
        SetWindowLongA(dlg, DWL_MSGRESULT, s->done || s->cur < 0 ? 0 : (LONG)s->hwnd[s->cur]);
        return TRUE;
    case PSM_INSERTPAGE: {
        int at = IS_INTRESOURCE(wp) ? (int)wp : page_index(s, 0, wp) + 1;
        SetWindowLongA(dlg, DWL_MSGRESULT, add_page(s, at, (HPROPSHEETPAGE)lp));
        return TRUE;
    }
    case PSM_HWNDTOINDEX:
        for (int i = 0; i < s->n; i++)
            if (s->hwnd[i] == (HWND)wp) {
                SetWindowLongA(dlg, DWL_MSGRESULT, i);
                return TRUE;
            }
        SetWindowLongA(dlg, DWL_MSGRESULT, -1);
        return TRUE;
    case PSM_INDEXTOHWND:
        SetWindowLongA(dlg, DWL_MSGRESULT, (int)wp >= 0 && (int)wp < s->n ? (LONG)s->hwnd[wp] : 0);
        return TRUE;
    case PSM_PAGETOINDEX:
        SetWindowLongA(dlg, DWL_MSGRESULT, page_index(s, 0, lp));
        return TRUE;
    case PSM_INDEXTOPAGE:
        SetWindowLongA(dlg, DWL_MSGRESULT, (int)wp >= 0 && (int)wp < s->n ? (LONG)s->pages[wp] : 0);
        return TRUE;
    case PSM_IDTOINDEX:
        SetWindowLongA(dlg, DWL_MSGRESULT, index_of_id(s, lp));
        return TRUE;
    case PSM_GETRESULT:
        SetWindowLongA(dlg, DWL_MSGRESULT, s->done ? s->result : -1);
        return TRUE;
    }
    return FALSE;
}

/* a captionless, controlless frame template: WS_POPUP dialog in MS Sans Serif 8 */
static void frame_template(WORD *buf, BOOL wizard)
{
    DLGTEMPLATE *t = (DLGTEMPLATE *)buf;
    memset(buf, 0, 128);
    t->style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_3DLOOK | WS_CLIPCHILDREN |
               (wizard ? 0 : DS_CONTEXTHELP * 0);
    t->dwExtendedStyle = WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME;
    t->cdit = 0;
    t->cx = 100;
    t->cy = 50;
    WORD *p = buf + 9;
    *p++ = 0;   /* no menu */
    *p++ = 0;   /* standard class */
    *p++ = 0;   /* empty title */
    *p++ = 8;   /* point size */
    static const char face[] = "MS Sans Serif";
    for (const char *c = face; *c; c++)
        *p++ = (WORD)(BYTE)*c;
    *p++ = 0;
}

static INT_PTR property_sheet(const PROPSHEETHEADERA *h, BOOL wide)
{
    if (!h || h->dwSize < PROPSHEETHEADERA_V1_SIZE)
        return -1;
    SHEET *s = CC_ALLOC(sizeof *s);
    if (!s)
        return -1;
    s->flags = h->dwFlags;
    s->wide = wide;
    s->wizard = (h->dwFlags & (PSH_WIZARD | PSH_WIZARD97)) != 0;
    s->modeless = (h->dwFlags & PSH_MODELESS) != 0;
    s->cur = -1;
    char cap[256] = "";
    if (IS_INTRESOURCE(h->pszCaption)) {
        if (h->pszCaption)
            LoadStringA(h->hInstance, (UINT)(UINT_PTR)h->pszCaption, cap, sizeof cap);
    } else if (wide)
        cc_w2a((const WCHAR *)h->pszCaption, cap, sizeof cap);
    else
        lstrcpynA(cap, h->pszCaption, sizeof cap);
    if ((h->dwFlags & PSH_PROPTITLE) && !s->wizard)
        wsprintfA(s->caption, "%s Properties", cap);
    else
        lstrcpynA(s->caption, cap, sizeof s->caption);
    /* the pages: either structures to turn into pages or ready handles */
    s->pages = CC_ALLOC((h->nPages + 1) * sizeof *s->pages);
    s->hwnd = CC_ALLOC((h->nPages + 1) * sizeof *s->hwnd);
    s->dirty = CC_ALLOC((h->nPages + 1) * sizeof *s->dirty);
    if (!s->pages || !s->hwnd || !s->dirty) {
        CC_FREE(s->pages);
        CC_FREE(s->hwnd);
        CC_FREE(s->dirty);
        CC_FREE(s);
        return -1;
    }
    const BYTE *pp = (const BYTE *)h->ppsp;
    for (UINT i = 0; i < h->nPages; i++) {
        HPROPSHEETPAGE hp;
        if (h->dwFlags & PSH_PROPSHEETPAGE) {
            const PROPSHEETPAGEA *psp = (const PROPSHEETPAGEA *)pp;
            hp = create_page(psp, wide);
            pp += psp->dwSize;
        } else
            hp = h->phpage[i];
        if (hp)
            s->pages[s->n++] = hp;
    }
    int start = 0;
    if (h->dwFlags & PSH_USEPSTARTPAGE) {
        for (int i = 0; i < s->n; i++) {
            char t[256], want[256];
            page_title(page_get(s->pages[i]), t, sizeof t);
            if (wide)
                cc_w2a((const WCHAR *)h->pStartPage, want, sizeof want);
            else
                lstrcpynA(want, h->pStartPage, sizeof want);
            if (!lstrcmpiA(t, want))
                start = i;
        }
    } else if ((int)h->nStartPage < s->n)
        start = h->nStartPage;
    WORD tmpl[64];
    frame_template(tmpl, s->wizard);
    s->callback = (h->dwFlags & PSH_USECALLBACK) ? h->pfnCallback : NULL;
    if (s->callback)
        s->callback(NULL, PSCB_PRECREATE, (LPARAM)tmpl);
    HWND owner = h->hwndParent;
    HWND dlg = CreateDialogIndirectParamA(h->hInstance ? h->hInstance : cc_inst, (LPCDLGTEMPLATEA)tmpl, owner, frame_proc,
                                          (LPARAM)s);
    if (!dlg) {
        for (int i = 0; i < s->n; i++)
            DestroyPropertySheetPage(s->pages[i]);
        CC_FREE(s->pages);
        CC_FREE(s->hwnd);
        CC_FREE(s->dirty);
        CC_FREE(s);
        return -1;
    }
    if (h->dwFlags & (PSH_USEHICON | PSH_USEICONID)) {
        HICON ic = (h->dwFlags & PSH_USEHICON) ? h->hIcon : LoadIconA(h->hInstance, h->pszIcon);
        if (ic)
            SendMessageA(dlg, WM_SETICON, ICON_SMALL, (LPARAM)ic);
    }
    if (s->callback)
        s->callback(dlg, PSCB_INITIALIZED, 0);
    if (!show_page(s, start, 1) && s->n)
        show_page(s, 0, 1);
    wizard_buttons(s);
    ShowWindow(dlg, SW_SHOW);
    if (s->cur >= 0 && s->hwnd[s->cur]) {
        HWND first = GetNextDlgTabItem(s->hwnd[s->cur], NULL, FALSE);
        SetFocus(first ? first : s->hwnd[s->cur]);
    }
    if (s->modeless)
        return (INT_PTR)dlg;
    /* our own modal loop, so Ctrl+Tab can switch pages */
    HWND top = owner;
    while (top && (GetWindowLongA(top, GWL_STYLE) & WS_CHILD))
        top = GetParent(top);
    BOOL owner_enabled = top && IsWindowEnabled(top);
    if (owner_enabled)
        EnableWindow(top, FALSE);
    MSG m;
    while (!s->done && IsWindow(dlg)) {
        if (!GetMessageA(&m, NULL, 0, 0)) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        if (!SendMessageA(dlg, PSM_ISDIALOGMESSAGE, 0, (LPARAM)&m)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
    INT_PTR result = s->done ? s->result : 0;
    if (owner_enabled)
        EnableWindow(top, TRUE);
    if (top)
        SetActiveWindow(top);
    if (IsWindow(dlg))
        DestroyWindow(dlg);
    CC_FREE(s);
    return result;
}

INT_PTR WINAPI PropertySheetA(LPCPROPSHEETHEADERA h) { return property_sheet(h, FALSE); }
INT_PTR WINAPI PropertySheetW(LPCPROPSHEETHEADERW h) { return property_sheet((const PROPSHEETHEADERA *)h, TRUE); }
