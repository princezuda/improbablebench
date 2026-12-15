/* Menus: menu objects and their API, menu bars in the non-client area,
 * system menus, popup menu windows (class "#32768") and the modal menu
 * loop (menu bars, system menus and TrackPopupMenu).
 *
 * Design
 *  - A menu is a MENU record plus an item array, both in the shared heap,
 *    so any thread of any process can lay out, draw or track any menu (the
 *    taskbar shows another application's system menu). HMENU values are
 *    small handles into a shared table: HMENU_BASE + index*4, which never
 *    collide with window handles (0x0100-0x7E00). Every entry point
 *    validates the handle under the USER lock. Each menu remembers the
 *    process that created it; menus_process_cleanup() frees the leftovers.
 *  - Destruction is mark-and-sweep: the doomed tree is marked, then one pass
 *    clears every reference to it (submenu slots of live menus, window menus
 *    and system menus) before anything is freed, so a destroyed menu can
 *    never be reached through a stale pointer.
 *  - Layout is cached in the items (bar: relative to the bar's top-left;
 *    popup: popup client coordinates) and redone when the menu is marked
 *    dirty or the bar width changes. Owner-drawn items are measured once
 *    (WM_MEASUREITEM, sent with the lock fully released) until modified.
 *  - Drawing runs with the lock held; it is released only around
 *    WM_DRAWITEM / WM_MEASUREITEM, after which the menu is looked up again
 *    by handle because it may have changed meanwhile.
 *  - The modal loop runs on the tracking thread with the lock released. It
 *    keeps a stack of levels: level 0 is the menu bar (menu_track_bar) or
 *    the root popup (TrackPopupMenu); every open submenu adds a level with
 *    its own "#32768" window, created by the tracking thread, topmost and
 *    never activated. Mouse capture is held for the whole loop (on the
 *    owner when it belongs to this thread, else on the root popup), the
 *    loop pumps messages itself, feeds WH_MSGFILTER (MSGF_MENU) and ends on
 *    a choice, Esc, a click outside, Alt/F10, EndMenu/WM_CANCELMODE, loss
 *    of capture or foreground, the owner dying, or a menu disappearing.
 *    Every exit path goes through track_end(), which closes the popups,
 *    releases capture and leaves menu mode before the command is posted.
 *  - The system icon on a menu bar is a pseudo item (SYSIDX) of level 0 so
 *    Left/Right walk from the bar into the system menu as on Windows. */
#include "user.h"

#ifndef MN_GETHMENU
#define MN_GETHMENU 0x01E1
#endif
#ifndef WM_UNINITMENUPOPUP
#define WM_UNINITMENUPOPUP 0x0125
#endif
#ifndef MIM_MAXHEIGHT
#define MIM_MAXHEIGHT 0x00000001
#define MIM_BACKGROUND 0x00000002
#define MIM_HELPID 0x00000004
#define MIM_MENUDATA 0x00000008
#define MIM_STYLE 0x00000010
#define MIM_APPLYTOSUBMENUS 0x80000000
#endif

#define MENU_MAGIC 0x554E454Du  /* 'MENU' */
#define MAX_MENUS 4096
#define HMENU_BASE 0x8000u

#define POP_BORDER 3            /* raised edge (2) + margin (1) around popup items */
#define BAR_PAD 6               /* each side of a menu bar item's text */
#define TAB_GAP 12              /* between an item's text and its accelerator text */
#define ARROW_W 16              /* the submenu arrow column on the right */
#define SEP_H 8                 /* a popup separator */
#define COL_GAP 4               /* between popup columns (MF_MENUBARBREAK draws a line in it) */

#define TYPE_BITS (MFT_BITMAP | MFT_MENUBARBREAK | MFT_MENUBREAK | MFT_OWNERDRAW | MFT_RADIOCHECK | \
                   MFT_SEPARATOR | MFT_RIGHTORDER | MFT_RIGHTJUSTIFY)
#define STATE_BITS (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_HILITE | MFS_DEFAULT)

typedef struct MITEM {
    UINT type;                  /* MFT_* (popup-ness is sub != NULL) */
    UINT state;                 /* MF_GRAYED, MF_DISABLED, MF_CHECKED, MF_HILITE, MFS_DEFAULT */
    UINT id;                    /* command; for popups the submenu handle, so MF_BYCOMMAND finds them */
    HMENU sub;
    HBITMAP bmp_checked, bmp_unchecked;
    HBITMAP bmp;                /* MFT_BITMAP content (may be an HBMMENU_* value) */
    HBITMAP bmp_item;           /* MIIM_BITMAP */
    ULONG_PTR data;
    char *text;                 /* shared heap; NULL when the item has no text */
    RECT rc;                    /* layout */
    int tab;                    /* popup: x of the accelerator column from rc.left */
    int od_w, od_h;             /* owner-draw size from WM_MEASUREITEM */
    BOOL measured;
} MITEM;

typedef struct MENU {
    DWORD magic;
    HMENU self;
    DWORD pid;                  /* creating process (cleanup) */
    UINT flags;                 /* MF_POPUP, MF_SYSMENU */
    int n, cap;
    MITEM *items;
    HWND wnd;                   /* the window having this as its menu bar or system menu */
    HWND notify;                /* receives WM_MEASUREITEM / WM_DRAWITEM */
    HWND popup_wnd;             /* the "#32768" window while shown */
    BOOL dirty;
    int lay_w;                  /* bar: width it was laid out for */
    int width, height;          /* popup: window size; bar: total height */
    int check_w;                /* popup: the check-mark column */
    RECT bar;                   /* bar: where it was last drawn (window coordinates of bar_wnd) */
    HWND bar_wnd;
    DWORD help_id;
    DWORD style;
    UINT cymax;
    HBRUSH back;
    ULONG_PTR menu_data;
    BOOL dying;
} MENU;

BOOL menu_active;
static MENU *menu_tab[MAX_MENUS];
static int menu_next;
static HFONT menu_bold;

void accel_process_cleanup(DWORD pid);

/* ------------------------------------------------------------------ handles */
static MENU *menu_raw(HMENU h)
{
    u32 v = (u32)(UINT_PTR)h;
    if (v < HMENU_BASE || (v & 3))
        return NULL;
    u32 i = (v - HMENU_BASE) >> 2;
    if (i >= MAX_MENUS)
        return NULL;
    MENU *m = menu_tab[i];
    if (!m || m->magic != MENU_MAGIC)
        return NULL;
    return m;
}

/* lock held */
static MENU *menu_get(HMENU h)
{
    MENU *m = menu_raw(h);
    return m && !m->dying ? m : NULL;
}

static MENU *menu_get_valid(HMENU h)
{
    MENU *m = menu_get(h);
    if (!m)
        SetLastError(ERROR_INVALID_MENU_HANDLE);
    return m;
}

BOOL menu_is_valid(HMENU h)
{
    LOCK();
    BOOL r = menu_get(h) != NULL;
    UNLOCK();
    return r;
}

/* lock held */
static HMENU menu_new(UINT flags)
{
    MENU *m = InfSharedZalloc(sizeof *m);
    if (!m)
        return NULL;
    for (int k = 0; k < MAX_MENUS; k++) {
        int i = (menu_next + k) % MAX_MENUS;
        if (!menu_tab[i]) {
            menu_tab[i] = m;
            menu_next = i + 1;
            m->magic = MENU_MAGIC;
            m->self = (HMENU)(UINT_PTR)(HMENU_BASE + i * 4);
            m->pid = GetCurrentProcessId();
            m->flags = flags;
            m->dirty = TRUE;
            return m->self;
        }
    }
    InfSharedFree(m);
    user_log("USER: menu table full");
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

/* a fresh zeroed item at pos (or the end); lock held */
static MITEM *item_insert(MENU *m, int pos)
{
    if (m->n == m->cap) {
        int nc = m->cap ? m->cap * 2 : 8;
        MITEM *ni = InfSharedRealloc(m->items, nc * sizeof(MITEM));
        if (!ni)
            return NULL;
        m->items = ni;
        m->cap = nc;
    }
    if (pos < 0 || pos > m->n)
        pos = m->n;
    memmove(&m->items[pos + 1], &m->items[pos], (m->n - pos) * sizeof(MITEM));
    m->n++;
    memset(&m->items[pos], 0, sizeof(MITEM));
    m->dirty = TRUE;
    return &m->items[pos];
}

static void item_set_text(MITEM *it, char *shared)
{
    if (it->text)
        InfSharedFree(it->text);
    it->text = shared;
}

/* lock held; returns the submenu the item had (not destroyed here) */
static HMENU item_remove(MENU *m, int pos)
{
    MITEM *it = &m->items[pos];
    HMENU sub = it->sub;
    item_set_text(it, NULL);
    memmove(&m->items[pos], &m->items[pos + 1], (m->n - pos - 1) * sizeof(MITEM));
    m->n--;
    m->dirty = TRUE;
    return sub;
}

/* ------------------------------------------------------------------ destruction */
static void mark_tree(HMENU h, int depth)
{
    MENU *m = menu_get(h);
    if (!m || depth > 32)
        return;
    m->dying = TRUE;
    for (int i = 0; i < m->n; i++)
        if (m->items[i].sub)
            mark_tree(m->items[i].sub, depth + 1);
}

static BOOL is_dying(HMENU h)
{
    MENU *m = menu_raw(h);
    return m && m->dying;
}

/* free every marked menu after removing all references to it; lock held */
static void sweep(void)
{
    for (int i = 0; i < MAX_MENUS; i++) {
        MENU *m = menu_tab[i];
        if (!m || m->dying)
            continue;
        for (int k = 0; k < m->n; k++)
            if (m->items[k].sub && is_dying(m->items[k].sub)) {
                m->items[k].sub = NULL;
                m->dirty = TRUE;
            }
    }
    if (wnd_table)
        for (int i = 0; i < MAX_WINDOWS; i++) {
            WND *w = wnd_table[i];
            if (!w || w->magic != WND_MAGIC)
                continue;
            if (!(w->style & WS_CHILD) && w->id && is_dying((HMENU)w->id))
                w->id = 0;
            if (w->sysmenu && is_dying(w->sysmenu))
                w->sysmenu = NULL;
        }
    for (int i = 0; i < MAX_MENUS; i++) {
        MENU *m = menu_tab[i];
        if (!m || !m->dying)
            continue;
        for (int k = 0; k < m->n; k++)
            if (m->items[k].text)
                InfSharedFree(m->items[k].text);
        if (m->items)
            InfSharedFree(m->items);
        m->magic = 0;
        menu_tab[i] = NULL;
        InfSharedFree(m);
    }
}

void menu_destroy_tree(HMENU h)
{
    LOCK();
    if (menu_get(h)) {
        mark_tree(h, 0);
        sweep();
    }
    UNLOCK();
}

void menus_process_cleanup(DWORD pid)
{
    LOCK();
    BOOL any = FALSE;
    for (int i = 0; i < MAX_MENUS; i++) {
        MENU *m = menu_tab[i];
        if (m && !m->dying && m->pid == pid) {
            m->dying = TRUE;
            any = TRUE;
        }
    }
    if (any)
        sweep();
    UNLOCK();
    accel_process_cleanup(pid);
}

/* ------------------------------------------------------------------ finding items */
/* by command, searching submenus too; *ph and *ppos receive where it was found */
static MENU *find_by_cmd(HMENU *ph, UINT id, UINT *ppos, int depth)
{
    MENU *m = menu_get(*ph);
    if (!m || depth > 16)
        return NULL;
    for (int i = 0; i < m->n; i++) {
        MITEM *it = &m->items[i];
        if (!it->sub) {
            if (it->id == id) {
                *ppos = i;
                return m;
            }
            continue;
        }
        HMENU s = it->sub;
        MENU *r = find_by_cmd(&s, id, ppos, depth + 1);
        if (r) {
            *ph = s;
            return r;
        }
        if (it->id == id) {
            *ppos = i;
            return m;
        }
    }
    return NULL;
}

/* MF_BYPOSITION or MF_BYCOMMAND; lock held */
static MENU *find_item(HMENU *ph, UINT *ppos, UINT flags)
{
    MENU *m = menu_get(*ph);
    if (!m)
        return NULL;
    if (flags & MF_BYPOSITION)
        return *ppos < (UINT)m->n ? m : NULL;
    UINT id = *ppos;
    return find_by_cmd(ph, id, ppos, 0);
}

static int find_pos_by_id(MENU *m, UINT id)
{
    for (int i = 0; i < m->n; i++)
        if (!m->items[i].sub && m->items[i].id == id)
            return i;
    return -1;
}

/* ------------------------------------------------------------------ labels */
typedef struct {
    char s[260];                /* shown text before the tab, prefixes removed */
    int n;
    int ul;                     /* index of the underlined (mnemonic) character, -1 none */
    char acc[80];               /* accelerator text after the tab */
    int an;
    BOOL acc_right;             /* '\b' separator: right aligned */
} LABEL;

static void label_parse(const char *t, LABEL *l)
{
    l->n = 0;
    l->ul = -1;
    l->an = 0;
    l->acc_right = FALSE;
    const char *p = t ? t : "";
    for (; *p && *p != '\t' && *p != '\b'; p++) {
        if (*p == '&') {
            if (p[1] == '&')
                p++;
            else {
                if (l->ul < 0 && p[1] && p[1] != '\t' && p[1] != '\b')
                    l->ul = l->n;
                continue;
            }
        }
        if (l->n < (int)sizeof l->s - 1)
            l->s[l->n++] = *p;
    }
    l->s[l->n] = 0;
    if (*p) {
        l->acc_right = *p == '\b';
        for (p++; *p; p++) {
            if (*p == '&') {
                if (p[1] == '&')
                    p++;
                else
                    continue;
            }
            if (*p == '\t' || *p == '\b')
                continue;
            if (l->an < (int)sizeof l->acc - 1)
                l->acc[l->an++] = *p;
        }
    }
    l->acc[l->an] = 0;
}

static int lc(int c)
{
    c &= 0xFF;
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7))
        return c + 32;
    return c;
}

static int item_mnemonic(const MITEM *it)
{
    if (!it->text || (it->type & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)))
        return 0;
    for (const char *p = it->text; *p && *p != '\t' && *p != '\b'; p++)
        if (*p == '&') {
            if (p[1] == '&') {
                p++;
                continue;
            }
            return p[1] ? lc((BYTE)p[1]) : 0;
        }
    return 0;
}

/* ------------------------------------------------------------------ fonts and sizes */
static HFONT menu_font(void) { return font_menu_h ? font_menu_h : (HFONT)GetStockObject(DEFAULT_GUI_FONT); }

/* lock held */
static HFONT menu_bold_font(void)
{
    if (!menu_bold) {
        LOGFONTA lf;
        if (GetObjectA(menu_font(), sizeof lf, &lf)) {
            lf.lfWeight = FW_BOLD;
            HFONT f = CreateFontIndirectA(&lf);
            if (f) {
                InfGdiSetOwner(f, 0);
                menu_bold = f;
            }
        }
    }
    return menu_bold ? menu_bold : menu_font();
}

static int font_height(HDC dc, int *ascent)
{
    TEXTMETRICA tm;
    if (!GetTextMetricsA(dc, &tm)) {
        tm.tmHeight = 13;
        tm.tmAscent = 11;
    }
    if (ascent)
        *ascent = tm.tmAscent;
    return tm.tmHeight;
}

static BOOL is_special_bmp(HBITMAP b)
{
    UINT_PTR v = (UINT_PTR)b;
    return b == HBMMENU_CALLBACK || v <= (UINT_PTR)HBMMENU_POPUP_MINIMIZE;
}

static SIZE bmp_size(HBITMAP b)
{
    SIZE s = { 0, 0 };
    UINT_PTR v = (UINT_PTR)b;
    if (!b || b == HBMMENU_CALLBACK)
        return s;
    if (b == HBMMENU_SYSTEM) {
        s.cx = sys_metrics[SM_CXSMICON] + 4;
        s.cy = sys_metrics[SM_CYSMICON];
    } else if (v >= (UINT_PTR)HBMMENU_MBAR_RESTORE && v <= (UINT_PTR)HBMMENU_MBAR_MINIMIZE_D) {
        s.cx = sys_metrics[SM_CXMENUSIZE];
        s.cy = sys_metrics[SM_CYMENUSIZE] - 4;
    } else if (v >= (UINT_PTR)HBMMENU_POPUP_CLOSE && v <= (UINT_PTR)HBMMENU_POPUP_MINIMIZE) {
        s.cx = sys_metrics[SM_CXMENUCHECK];
        s.cy = sys_metrics[SM_CYMENUCHECK];
    } else {
        BITMAP bm;
        if (GetObjectA(b, sizeof bm, &bm)) {
            s.cx = bm.bmWidth;
            s.cy = bm.bmHeight;
        }
    }
    return s;
}

/* WM_MEASUREITEM for owner-drawn items not measured yet. Lock held; it is
 * released around each message, so the menu is returned again (or NULL). */
static MENU *measure_items(HMENU h, BOOL bar)
{
    MENU *m = menu_get(h);
    for (int i = 0; m && i < m->n; i++) {
        MITEM *it = &m->items[i];
        if (!(it->type & MF_OWNERDRAW) || it->measured)
            continue;
        HWND owner = m->notify ? m->notify : m->wnd;
        MEASUREITEMSTRUCT mis;
        memset(&mis, 0, sizeof mis);
        mis.CtlType = ODT_MENU;
        mis.itemID = it->id;
        mis.itemHeight = bar ? sys_metrics[SM_CYMENU] : sys_metrics[SM_CYMENU] - 2;
        mis.itemData = it->data;
        if (owner && wnd_get(owner))
            LOCKED_CALLV(SendMessageA(owner, WM_MEASUREITEM, 0, (LPARAM)&mis));
        m = menu_get(h);
        if (!m || i >= m->n)
            break;
        it = &m->items[i];
        it->od_w = (int)mis.itemWidth;
        it->od_h = (int)mis.itemHeight;
        it->measured = TRUE;
    }
    return menu_get(h);
}

/* popup layout: columns of items in client coordinates; lock held */
static void layout_popup(MENU *m)
{
    HDC dc = CreateCompatibleDC(NULL);
    HFONT nf = menu_font(), bf = menu_bold_font();
    HGDIOBJ of = SelectObject(dc, nf);
    int th = font_height(dc, NULL);
    int item_h = imax(th + 4, sys_metrics[SM_CYMENU] - 2);
    int cc = sys_metrics[SM_CXMENUCHECK];
    for (int i = 0; i < m->n; i++) {
        MITEM *it = &m->items[i];
        if (it->bmp_checked)
            cc = imax(cc, bmp_size(it->bmp_checked).cx);
        if (it->bmp_unchecked)
            cc = imax(cc, bmp_size(it->bmp_unchecked).cx);
        if (it->bmp_item && !is_special_bmp(it->bmp_item))
            cc = imax(cc, bmp_size(it->bmp_item).cx);
    }
    cc += 4;
    m->check_w = cc;
    int x = POP_BORDER, y = POP_BORDER, maxy = POP_BORDER, start = 0;
    int wmain = 0, wacc = 0, wother = 0;
    for (int i = 0; i <= m->n; i++) {
        MITEM *it = i < m->n ? &m->items[i] : NULL;
        if (!it || (i > start && (it->type & (MF_MENUBREAK | MF_MENUBARBREAK)))) {
            int cw = imax(wmain + (wacc ? TAB_GAP + wacc : 0) + ARROW_W, wother);
            if (cw < cc + ARROW_W)
                cw = cc + ARROW_W;
            for (int j = start; j < i; j++) {
                m->items[j].rc.left = x;
                m->items[j].rc.right = x + cw;
                m->items[j].tab = wacc ? wmain + TAB_GAP : 0;
            }
            x += cw;
            if (!it)
                break;
            if (it->type & MF_MENUBARBREAK)
                x += COL_GAP;
            y = POP_BORDER;
            start = i;
            wmain = wacc = wother = 0;
        }
        int h;
        if (it->type & MF_SEPARATOR)
            h = SEP_H;
        else if (it->type & MF_OWNERDRAW) {
            h = imax(it->od_h, 1);
            wother = imax(wother, cc + it->od_w);
        } else if (it->type & MF_BITMAP) {
            SIZE s = bmp_size(it->bmp);
            h = imax(s.cy, 1);
            wother = imax(wother, cc + s.cx + 4 + (it->sub ? ARROW_W : 0));
        } else {
            LABEL l;
            SIZE s;
            label_parse(it->text, &l);
            SelectObject(dc, (it->state & MFS_DEFAULT) ? bf : nf);
            GetTextExtentPoint32A(dc, l.s, l.n, &s);
            wmain = imax(wmain, cc + s.cx);
            if (l.an) {
                GetTextExtentPoint32A(dc, l.acc, l.an, &s);
                wacc = imax(wacc, s.cx);
            }
            h = item_h;
            if (it->bmp_item)
                h = imax(h, bmp_size(it->bmp_item).cy + 2);
        }
        it->rc.top = y;
        it->rc.bottom = y + h;
        y += h;
        if (y > maxy)
            maxy = y;
    }
    m->width = x + POP_BORDER;
    m->height = maxy + POP_BORDER;
    SelectObject(dc, of);
    DeleteDC(dc);
    m->dirty = FALSE;
    m->lay_w = -1;
}

/* menu bar layout: rows of items, relative to the bar's top-left; lock held */
static void layout_bar(MENU *m, int width)
{
    if (width < 1)
        width = 1;
    HDC dc = CreateCompatibleDC(NULL);
    HFONT nf = menu_font(), bf = menu_bold_font();
    HGDIOBJ of = SelectObject(dc, nf);
    int x = 0, row = 0;
    /* pass 1: widths and rows (row number kept in rc.top, height in rc.bottom) */
    for (int i = 0; i < m->n; i++) {
        MITEM *it = &m->items[i];
        int w, h = sys_metrics[SM_CYMENU];
        if (it->type & MF_OWNERDRAW) {
            w = it->od_w;
            h = it->od_h;
        } else if (it->type & MF_SEPARATOR)
            w = BAR_PAD;
        else if (it->type & MF_BITMAP) {
            SIZE s = bmp_size(it->bmp);
            w = is_special_bmp(it->bmp) ? s.cx : s.cx + 8;
            h = imax(h, s.cy + 2);
        } else {
            LABEL l;
            SIZE s;
            label_parse(it->text, &l);
            SelectObject(dc, (it->state & MFS_DEFAULT) ? bf : nf);
            GetTextExtentPoint32A(dc, l.s, l.n, &s);
            w = s.cx + 2 * BAR_PAD;
        }
        if (i > 0 && ((it->type & (MF_MENUBREAK | MF_MENUBARBREAK)) || (x > 0 && x + w > width))) {
            row++;
            x = 0;
        }
        it->rc.left = x;
        it->rc.right = x + w;
        it->rc.top = row;
        it->rc.bottom = h;
        x += w;
    }
    /* pass 2: row heights */
    int y = 0;
    for (int i = 0; i < m->n;) {
        int r = m->items[i].rc.top, j = i, rh = sys_metrics[SM_CYMENU];
        while (j < m->n && m->items[j].rc.top == r) {
            rh = imax(rh, m->items[j].rc.bottom);
            j++;
        }
        for (int k = i; k < j; k++) {
            m->items[k].rc.top = y;
            m->items[k].rc.bottom = y + rh;
        }
        y += rh;
        i = j;
    }
    /* MF_RIGHTJUSTIFY: that item and the rest of its row move to the right edge */
    for (int i = 0; i < m->n; i++)
        if (m->items[i].type & MF_RIGHTJUSTIFY) {
            int last = i;
            while (last + 1 < m->n && m->items[last + 1].rc.top == m->items[i].rc.top)
                last++;
            int shift = width - m->items[last].rc.right;
            if (shift > 0)
                for (int k = i; k <= last; k++)
                    OffsetRect(&m->items[k].rc, shift, 0);
            break;
        }
    m->height = m->n ? y : sys_metrics[SM_CYMENU];
    SelectObject(dc, of);
    DeleteDC(dc);
    m->lay_w = width;
    m->dirty = FALSE;
}

/* ------------------------------------------------------------------ bars of windows */
static HMENU bar_of(WND *w)
{
    if (!w || (w->style & WS_CHILD) || !w->id)
        return NULL;
    return menu_get((HMENU)w->id) ? (HMENU)w->id : NULL;
}

/* the outer frame width (nc_border_size includes the client/static edges) */
static int frame_width_of(WND *w)
{
    int bx = 0, by = 0;
    nc_border_size(w, &bx, &by);
    if (w->exstyle & WS_EX_CLIENTEDGE)
        bx -= sys_metrics[SM_CXEDGE];
    if (w->exstyle & WS_EX_STATICEDGE)
        bx -= 1;
    return bx < 0 ? 0 : bx;
}

/* the bar rectangle in window coordinates; lock held */
static void bar_rect(WND *w, MENU *m, RECT *r)
{
    /* where the frame code puts it: under the caption, inside the outer frame */
    int f = frame_width_of(w), ch = nc_caption_height(w);
    int W = rect_w(&w->rw);
    SetRect(r, f, f + ch, W - f, f + ch + m->height);
    /* the rectangle it was last drawn at wins while it still fits the window */
    if (m->bar_wnd == w->self && rect_w(&m->bar) == rect_w(r))
        *r = m->bar;
}

/* the window's bar, laid out, with its rectangle; lock held (may be released) */
static MENU *bar_ready(HWND hwnd, RECT *bar)
{
    WND *w = wnd_get(hwnd);
    HMENU h = bar_of(w);
    MENU *m = menu_get(h);
    if (!m)
        return NULL;
    if (!m->wnd)
        m->wnd = hwnd;
    if (!m->notify)
        m->notify = hwnd;
    bar_rect(w, m, bar);
    if (m->dirty || m->lay_w != rect_w(bar)) {
        int width = rect_w(bar);
        m = measure_items(h, TRUE);
        if (!m)
            return NULL;
        layout_bar(m, width);
        w = wnd_get(hwnd);
        if (!w || bar_of(w) != h)
            return NULL;
        bar_rect(w, m, bar);
        bar->bottom = bar->top + m->height;
    }
    return m;
}

int menu_bar_height(WND *w, int width)
{
    if (!w || (w->style & WS_CHILD))
        return 0;
    LOCK();
    HMENU h = bar_of(w);
    MENU *m = menu_get(h);
    int r = 0;
    if (m) {
        if (!m->wnd)
            m->wnd = w->self;
        if (!m->notify)
            m->notify = w->self;
        if (width < 1)
            width = 1;
        if (m->dirty || m->lay_w != width) {
            m = measure_items(h, TRUE);
            if (m)
                layout_bar(m, width);
        }
        r = m ? m->height : 0;
    }
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ drawing */
static void fill_bg(HDC dc, const RECT *r, MENU *m)
{
    if (m && m->back)
        FillRect(dc, r, m->back);
    else
        fill_rect_sys(dc, r, COLOR_MENU);
}

static int text_color(BOOL sel, BOOL gray)
{
    if (gray)
        return sys_colors[COLOR_GRAYTEXT] != sys_colors[COLOR_HIGHLIGHT] ? COLOR_GRAYTEXT : COLOR_3DFACE;
    return sel ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT;
}

static void text_run(HDC dc, int x, int y, const char *s, int n, int ul, int asc, int col)
{
    SetTextColor(dc, sys_colors[col]);
    TextOutA(dc, x, y, s, n);
    if (ul >= 0 && ul < n) {
        SIZE a, b;
        GetTextExtentPoint32A(dc, s, ul, &a);
        GetTextExtentPoint32A(dc, s + ul, 1, &b);
        RECT u = { x + a.cx, y + asc + 1, x + a.cx + b.cx, y + asc + 2 };
        fill_rect_sys(dc, &u, col);
    }
}

/* normal, highlighted, or greyed (embossed unless highlighted) */
static void text_state(HDC dc, int x, int y, const char *s, int n, int ul, int asc, BOOL sel, BOOL gray)
{
    if (gray && !sel) {
        text_run(dc, x + 1, y + 1, s, n, ul, asc, COLOR_3DHILIGHT);
        text_run(dc, x, y, s, n, ul, asc, COLOR_3DSHADOW);
    } else
        text_run(dc, x, y, s, n, ul, asc, text_color(sel, gray));
}

static void glyph(HDC dc, const RECT *r, UINT kind, BOOL sel, BOOL gray)
{
    RECT g = *r;
    if (gray && !sel) {
        OffsetRect(&g, 1, 1);
        SetTextColor(dc, sys_colors[COLOR_3DHILIGHT]);
        DrawFrameControl(dc, &g, DFC_MENU, kind);
        g = *r;
        SetTextColor(dc, sys_colors[COLOR_3DSHADOW]);
        DrawFrameControl(dc, &g, DFC_MENU, kind);
    } else {
        SetTextColor(dc, sys_colors[text_color(sel, gray)]);
        DrawFrameControl(dc, &g, DFC_MENU, kind);
    }
}

static void blit_bitmap(HDC dc, HBITMAP b, int x, int y, int w, int h, DWORD rop, int fg, int bg)
{
    HDC mdc = CreateCompatibleDC(dc);
    if (!mdc)
        return;
    HGDIOBJ o = SelectObject(mdc, b);
    if (o) {
        /* monochrome bitmaps take the item colours */
        COLORREF ot = SetTextColor(dc, sys_colors[fg]), ob = SetBkColor(dc, sys_colors[bg]);
        BitBlt(dc, x, y, w, h, mdc, 0, 0, rop);
        SetTextColor(dc, ot);
        SetBkColor(dc, ob);
        SelectObject(mdc, o);
    }
    DeleteDC(mdc);
}

/* the small icon of a window (HBMMENU_SYSTEM); lock held */
static HICON window_small_icon(HWND h)
{
    WND *w = wnd_get(h);
    if (!w)
        return NULL;
    if (w->icon_sm)
        return w->icon_sm;
    if (w->icon)
        return w->icon;
    if (w->cls && w->cls->iconsm)
        return w->cls->iconsm;
    return w->cls ? w->cls->icon : NULL;
}

/* bitmap content of an item: HBMMENU_* values or a real bitmap; lock held */
static void draw_item_bitmap(HDC dc, HBITMAP b, const RECT *r, BOOL sel, BOOL gray, ULONG_PTR data, BOOL center)
{
    UINT_PTR v = (UINT_PTR)b;
    int W = rect_w(r), H = rect_h(r);
    if (!b || b == HBMMENU_CALLBACK)
        return;
    if (b == HBMMENU_SYSTEM) {
        HICON ic = window_small_icon((HWND)data);
        if (!ic)
            ic = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
        int cx = sys_metrics[SM_CXSMICON], cy = sys_metrics[SM_CYSMICON];
        if (ic)
            DrawIconEx(dc, r->left + (W - cx) / 2, r->top + (H - cy) / 2, ic, cx, cy, 0, NULL, DI_NORMAL);
        return;
    }
    if (v >= (UINT_PTR)HBMMENU_MBAR_RESTORE && v <= (UINT_PTR)HBMMENU_POPUP_MINIMIZE) {
        UINT g;
        switch (v) {
        case (UINT_PTR)HBMMENU_MBAR_RESTORE:
        case (UINT_PTR)HBMMENU_POPUP_RESTORE:
            g = DFCS_CAPTIONRESTORE;
            break;
        case (UINT_PTR)HBMMENU_MBAR_MINIMIZE:
        case (UINT_PTR)HBMMENU_MBAR_MINIMIZE_D:
        case (UINT_PTR)HBMMENU_POPUP_MINIMIZE:
            g = DFCS_CAPTIONMIN;
            break;
        case (UINT_PTR)HBMMENU_POPUP_MAXIMIZE:
            g = DFCS_CAPTIONMAX;
            break;
        default:
            g = DFCS_CAPTIONCLOSE;
            break;
        }
        BOOL popup_glyph = v >= (UINT_PTR)HBMMENU_POPUP_CLOSE;
        int bw = popup_glyph ? sys_metrics[SM_CXMENUCHECK] : sys_metrics[SM_CXMENUSIZE] - 2;
        int bh = popup_glyph ? sys_metrics[SM_CYMENUCHECK] - 2 : sys_metrics[SM_CYMENUSIZE] - 4;
        bw = imin(bw, W);
        bh = imin(bh, H);
        RECT br = { r->left + (W - bw) / 2, r->top + (H - bh) / 2, 0, 0 };
        br.right = br.left + bw;
        br.bottom = br.top + bh;
        if (v == (UINT_PTR)HBMMENU_MBAR_CLOSE_D || v == (UINT_PTR)HBMMENU_MBAR_MINIMIZE_D || gray)
            g |= DFCS_INACTIVE;
        if (sel && !popup_glyph)
            g |= DFCS_PUSHED;
        DrawFrameControl(dc, &br, DFC_CAPTION, g);
        return;
    }
    SIZE s = bmp_size(b);
    int x = center ? r->left + (W - s.cx) / 2 : r->left;
    int y = r->top + (H - s.cy) / 2;
    blit_bitmap(dc, b, x, y, imin(s.cx, W), imin(s.cy, H), sel ? NOTSRCCOPY : SRCCOPY, COLOR_MENUTEXT, COLOR_MENU);
}

/* WM_DRAWITEM to the owner; lock held and released around the message */
static void draw_owner(HDC dc, HMENU h, int i, const RECT *rc, UINT action)
{
    MENU *m = menu_get(h);
    if (!m || i >= m->n)
        return;
    MITEM *it = &m->items[i];
    HWND owner = m->notify ? m->notify : m->wnd;
    if (!owner || !wnd_get(owner))
        return;
    DRAWITEMSTRUCT dis;
    memset(&dis, 0, sizeof dis);
    dis.CtlType = ODT_MENU;
    dis.itemID = it->id;
    dis.itemAction = action;
    dis.itemState = ((it->state & MF_HILITE) ? ODS_SELECTED : 0) | ((it->state & MF_GRAYED) ? ODS_GRAYED : 0) |
                    ((it->state & MF_DISABLED) ? ODS_DISABLED : 0) | ((it->state & MF_CHECKED) ? ODS_CHECKED : 0) |
                    ((it->state & MFS_DEFAULT) ? ODS_DEFAULT : 0);
    dis.hwndItem = (HWND)h;
    dis.hDC = dc;
    dis.rcItem = *rc;
    dis.itemData = it->data;
    BOOL sel = (it->state & MF_HILITE) != 0;
    int save = SaveDC(dc);
    SelectObject(dc, menu_font());
    SetTextColor(dc, sys_colors[sel ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT]);
    SetBkColor(dc, sys_colors[sel ? COLOR_HIGHLIGHT : COLOR_MENU]);
    LOCKED_CALLV(SendMessageA(owner, WM_DRAWITEM, 0, (LPARAM)&dis));
    RestoreDC(dc, save);
}

/* one menu bar item at the bar origin (ox, oy); lock held */
static void draw_bar_item(HDC dc, HMENU h, int i, int ox, int oy, UINT action)
{
    MENU *m = menu_get(h);
    if (!m || i < 0 || i >= m->n)
        return;
    MITEM *it = &m->items[i];
    RECT rc = it->rc;
    OffsetRect(&rc, ox, oy);
    if (it->type & MF_OWNERDRAW) {
        draw_owner(dc, h, i, &rc, action);
        return;
    }
    BOOL sel = (it->state & MF_HILITE) != 0, gray = (it->state & MF_GRAYED) != 0;
    BOOL button = (it->type & MF_BITMAP) && is_special_bmp(it->bmp) && it->bmp != HBMMENU_SYSTEM;
    if (sel && !button && !(it->type & MF_SEPARATOR))
        fill_rect_sys(dc, &rc, COLOR_HIGHLIGHT);
    else
        fill_bg(dc, &rc, m);
    if (it->type & MF_SEPARATOR)
        return;
    SetBkMode(dc, TRANSPARENT);
    if (it->type & MF_BITMAP) {
        draw_item_bitmap(dc, it->bmp, &rc, sel, gray, it->data, TRUE);
        return;
    }
    LABEL l;
    SIZE s;
    int asc;
    label_parse(it->text, &l);
    HGDIOBJ of = SelectObject(dc, (it->state & MFS_DEFAULT) ? menu_bold_font() : menu_font());
    int th = font_height(dc, &asc);
    GetTextExtentPoint32A(dc, l.s, l.n, &s);
    text_state(dc, rc.left + (rect_w(&rc) - s.cx) / 2, rc.top + (rect_h(&rc) - th) / 2, l.s, l.n, l.ul, asc, sel,
               gray);
    SelectObject(dc, of);
}

/* one popup item in client coordinates; lock held */
static void draw_popup_item(HDC dc, HMENU h, int i, UINT action)
{
    MENU *m = menu_get(h);
    if (!m || i < 0 || i >= m->n)
        return;
    MITEM *it = &m->items[i];
    RECT rc = it->rc;
    if (it->type & MF_OWNERDRAW) {
        draw_owner(dc, h, i, &rc, action);
        return;
    }
    if (it->type & MF_SEPARATOR) {
        fill_bg(dc, &rc, m);
        int y = rc.top + rect_h(&rc) / 2 - 1;
        RECT a = { rc.left + 1, y, rc.right - 1, y + 1 }, b = { rc.left + 1, y + 1, rc.right - 1, y + 2 };
        fill_rect_sys(dc, &a, COLOR_3DSHADOW);
        fill_rect_sys(dc, &b, COLOR_3DHILIGHT);
        return;
    }
    BOOL sel = (it->state & MF_HILITE) != 0, gray = (it->state & MF_GRAYED) != 0;
    if (sel)
        fill_rect_sys(dc, &rc, COLOR_HIGHLIGHT);
    else
        fill_bg(dc, &rc, m);
    SetBkMode(dc, TRANSPARENT);
    int cw = m->check_w;
    RECT cr = { rc.left, rc.top, rc.left + cw, rc.bottom };
    HBITMAP cb = (it->state & MF_CHECKED) ? it->bmp_checked : it->bmp_unchecked;
    if (cb) {
        SIZE s = bmp_size(cb);
        blit_bitmap(dc, cb, cr.left + (cw - s.cx) / 2, cr.top + (rect_h(&cr) - s.cy) / 2, s.cx, s.cy, SRCCOPY,
                    text_color(sel, gray), sel ? COLOR_HIGHLIGHT : COLOR_MENU);
    } else if (it->state & MF_CHECKED)
        glyph(dc, &cr, (it->type & MFT_RADIOCHECK) ? DFCS_MENUBULLET : DFCS_MENUCHECK, sel, gray);
    else if (it->bmp_item)
        draw_item_bitmap(dc, it->bmp_item, &cr, sel, gray, it->data, TRUE);
    if (it->type & MF_BITMAP) {
        RECT br = { rc.left + cw, rc.top, rc.right - (it->sub ? ARROW_W : 0), rc.bottom };
        draw_item_bitmap(dc, it->bmp, &br, sel, gray, it->data, FALSE);
    } else {
        LABEL l;
        int asc;
        label_parse(it->text, &l);
        HGDIOBJ of = SelectObject(dc, (it->state & MFS_DEFAULT) ? menu_bold_font() : menu_font());
        int th = font_height(dc, &asc);
        int y = rc.top + (rect_h(&rc) - th) / 2;
        text_state(dc, rc.left + cw, y, l.s, l.n, l.ul, asc, sel, gray);
        if (l.an) {
            int ax = rc.left + (it->tab ? it->tab : cw);
            if (l.acc_right) {
                SIZE s;
                GetTextExtentPoint32A(dc, l.acc, l.an, &s);
                ax = rc.right - ARROW_W - s.cx;
            }
            text_state(dc, ax, y, l.acc, l.an, -1, asc, sel, gray);
        }
        SelectObject(dc, of);
    }
    if (it->sub) {
        RECT g = { rc.right - ARROW_W + (ARROW_W - 8) / 2, rc.top + (rect_h(&rc) - 9) / 2, 0, 0 };
        g.right = g.left + 8;
        g.bottom = g.top + 9;
        glyph(dc, &g, DFCS_MENUARROW, sel, gray);
    }
}

/* the whole popup window */
static void paint_popup(HDC dc, HMENU h)
{
    LOCK();
    MENU *m = menu_get(h);
    if (!m) {
        UNLOCK();
        return;
    }
    RECT r = { 0, 0, m->width, m->height };
    fill_bg(dc, &r, m);
    DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
    for (int i = 0;; i++) {
        m = menu_get(h);
        if (!m || i >= m->n)
            break;
        draw_popup_item(dc, h, i, ODA_DRAWENTIRE);
    }
    m = menu_get(h);
    if (m)
        for (int i = 1; i < m->n; i++)
            if (m->items[i].type & MF_MENUBARBREAK) {
                int x = m->items[i].rc.left - COL_GAP / 2 - 1;
                RECT a = { x, POP_BORDER, x + 1, m->height - POP_BORDER };
                RECT b = { x + 1, POP_BORDER, x + 2, m->height - POP_BORDER };
                fill_rect_sys(dc, &a, COLOR_3DSHADOW);
                fill_rect_sys(dc, &b, COLOR_3DHILIGHT);
            }
    UNLOCK();
}

void menu_draw_bar(HDC hdc, WND *w, const RECT *r)
{
    if (!w || !r)
        return;
    LOCK();
    HWND hwnd = w->self;
    HMENU h = bar_of(w);
    MENU *m = menu_get(h);
    if (!m) {
        UNLOCK();
        return;
    }
    m->bar = *r;
    m->bar_wnd = hwnd;
    if (!m->wnd)
        m->wnd = hwnd;
    if (!m->notify)
        m->notify = hwnd;
    if (m->dirty || m->lay_w != rect_w(r)) {
        m = measure_items(h, TRUE);
        if (!m) {
            UNLOCK();
            return;
        }
        layout_bar(m, rect_w(r));
    }
    int save = SaveDC(hdc);
    fill_bg(hdc, r, m);
    for (int i = 0;; i++) {
        m = menu_get(h);
        if (!m || i >= m->n)
            break;
        draw_bar_item(hdc, h, i, r->left, r->top, ODA_DRAWENTIRE);
    }
    RestoreDC(hdc, save);
    UNLOCK();
}

/* redraw one bar item now, through a window DC */
static void bar_redraw_item(HWND hwnd, HMENU h, int idx)
{
    if (idx < 0)
        return;
    HDC dc = GetWindowDC(hwnd);
    if (!dc)
        return;
    LOCK();
    RECT bar;
    MENU *m = bar_ready(hwnd, &bar);
    if (m && m->self == h)
        draw_bar_item(dc, h, idx, bar.left, bar.top, ODA_SELECT);
    UNLOCK();
    ReleaseDC(hwnd, dc);
}

/* ------------------------------------------------------------------ creating and destroying */
HMENU WINAPI CreateMenu(void)
{
    LOCK();
    HMENU h = menu_new(0);
    UNLOCK();
    return h;
}

HMENU WINAPI CreatePopupMenu(void)
{
    LOCK();
    HMENU h = menu_new(MF_POPUP);
    UNLOCK();
    return h;
}

BOOL WINAPI DestroyMenu(HMENU h)
{
    LOCK();
    if (!menu_get_valid(h)) {
        UNLOCK();
        return FALSE;
    }
    mark_tree(h, 0);
    sweep();
    UNLOCK();
    return TRUE;
}

BOOL WINAPI IsMenu(HMENU h) { return menu_is_valid(h); }

/* ------------------------------------------------------------------ items: the MF_* interface */
/* fill an item from AppendMenu-style arguments; lock held */
static BOOL item_from_flags(MENU *m, MITEM *it, UINT flags, UINT_PTR id, const char *content, BOOL content_shared)
{
    it->type = flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR | MF_MENUBARBREAK | MF_MENUBREAK | MF_RIGHTJUSTIFY |
                        MFT_RADIOCHECK | MFT_RIGHTORDER);
    it->state = flags & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_HILITE | MF_DEFAULT);
    it->measured = FALSE;
    if (flags & MF_POPUP) {
        MENU *s = menu_get((HMENU)id);
        if (!s || s == m) {
            SetLastError(ERROR_INVALID_MENU_HANDLE);
            return FALSE;
        }
        s->flags |= MF_POPUP;
        it->sub = (HMENU)id;
    } else
        it->sub = NULL;
    it->id = (UINT)id;
    if (it->type & MF_BITMAP) {
        it->bmp = (HBITMAP)content;
        item_set_text(it, NULL);
    } else if (it->type & MF_OWNERDRAW) {
        it->data = (ULONG_PTR)content;
        item_set_text(it, NULL);
    } else if (it->type & MF_SEPARATOR) {
        item_set_text(it, NULL);
    } else if (!content) {
        it->type |= MF_SEPARATOR;
        item_set_text(it, NULL);
    } else
        item_set_text(it, content_shared ? (char *)content : user_strdup(content));
    return TRUE;
}

static BOOL insert_common(HMENU h, UINT pos, UINT flags, UINT_PTR id, const char *content, BOOL shared)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    if (!m) {
        UNLOCK();
        if (shared && content)
            InfSharedFree((void *)content);
        return FALSE;
    }
    int at = -1;
    if (flags & MF_BYPOSITION)
        at = pos >= (UINT)m->n ? m->n : (int)pos;
    else if (pos != (UINT)-1) {
        HMENU where = h;
        UINT p = pos;
        MENU *f = find_by_cmd(&where, pos, &p, 0);
        if (!f) {
            UNLOCK();
            if (shared && content)
                InfSharedFree((void *)content);
            SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
            return FALSE;
        }
        m = f;
        at = (int)p;
    } else
        at = m->n;
    MITEM *it = item_insert(m, at);
    if (!it || !item_from_flags(m, it, flags, id, content, shared)) {
        /* item_from_flags fails before it takes the text */
        if (it)
            item_remove(m, (int)(it - m->items));
        if (shared && content)
            InfSharedFree((void *)content);
        UNLOCK();
        return FALSE;
    }
    UNLOCK();
    return TRUE;
}

static BOOL is_string_item(UINT flags) { return !(flags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)); }

BOOL WINAPI InsertMenuA(HMENU h, UINT pos, UINT flags, UINT_PTR id, LPCSTR content)
{
    return insert_common(h, pos, flags, id, content, FALSE);
}

BOOL WINAPI InsertMenuW(HMENU h, UINT pos, UINT flags, UINT_PTR id, LPCWSTR content)
{
    if (is_string_item(flags) && content)
        return insert_common(h, pos, flags, id, user_w2a(content), TRUE);
    return insert_common(h, pos, flags, id, (const char *)content, FALSE);
}

BOOL WINAPI AppendMenuA(HMENU h, UINT flags, UINT_PTR id, LPCSTR content)
{
    return InsertMenuA(h, (UINT)-1, (flags & ~MF_BYPOSITION) | MF_BYPOSITION, id, content);
}

BOOL WINAPI AppendMenuW(HMENU h, UINT flags, UINT_PTR id, LPCWSTR content)
{
    return InsertMenuW(h, (UINT)-1, (flags & ~MF_BYPOSITION) | MF_BYPOSITION, id, content);
}

static BOOL modify_common(HMENU h, UINT pos, UINT flags, UINT_PTR id, const char *content, BOOL shared)
{
    LOCK();
    UINT p = pos;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        if (shared && content)
            InfSharedFree((void *)content);
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    MITEM *it = &m->items[p];
    HMENU old_sub = it->sub;
    MITEM save = *it;
    save.text = NULL;
    char *old_text = it->text;
    it->text = NULL;
    if (!item_from_flags(m, it, flags, id, content, shared)) {
        *it = save;
        it->text = old_text;
        UNLOCK();
        if (shared && content)
            InfSharedFree((void *)content);
        return FALSE;
    }
    if (old_text)
        InfSharedFree(old_text);
    it->bmp_checked = save.bmp_checked;
    it->bmp_unchecked = save.bmp_unchecked;
    it->bmp_item = save.bmp_item;
    if (!(it->type & MF_OWNERDRAW))
        it->data = save.data;
    m->dirty = TRUE;
    /* a replaced submenu goes with the item */
    if (old_sub && old_sub != it->sub && menu_get(old_sub)) {
        mark_tree(old_sub, 0);
        sweep();
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI ModifyMenuA(HMENU h, UINT pos, UINT flags, UINT_PTR id, LPCSTR content)
{
    return modify_common(h, pos, flags, id, content, FALSE);
}

BOOL WINAPI ModifyMenuW(HMENU h, UINT pos, UINT flags, UINT_PTR id, LPCWSTR content)
{
    if (is_string_item(flags) && content)
        return modify_common(h, pos, flags, id, user_w2a(content), TRUE);
    return modify_common(h, pos, flags, id, (const char *)content, FALSE);
}

static BOOL remove_common(HMENU h, UINT pos, UINT flags, BOOL destroy)
{
    LOCK();
    UINT p = pos;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    HMENU sub = item_remove(m, (int)p);
    if (destroy && sub && menu_get(sub)) {
        mark_tree(sub, 0);
        sweep();
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI DeleteMenu(HMENU h, UINT pos, UINT flags) { return remove_common(h, pos, flags, TRUE); }
BOOL WINAPI RemoveMenu(HMENU h, UINT pos, UINT flags) { return remove_common(h, pos, flags, FALSE); }

/* the Windows 3.0 all-in-one call */
BOOL WINAPI ChangeMenuA(HMENU h, UINT cmd, LPCSTR content, UINT cmd_insert, UINT flags)
{
    if (flags & MF_APPEND)
        return AppendMenuA(h, flags & ~MF_APPEND, cmd_insert, content);
    if (flags & MF_DELETE)
        return DeleteMenu(h, cmd, flags & ~MF_DELETE);
    if (flags & MF_CHANGE)
        return ModifyMenuA(h, cmd, flags & ~MF_CHANGE, cmd_insert, content);
    if (flags & MF_REMOVE)
        return RemoveMenu(h, (flags & MF_BYPOSITION) ? cmd : cmd_insert, flags & ~MF_REMOVE);
    return InsertMenuA(h, cmd, flags, cmd_insert, content);
}

BOOL WINAPI ChangeMenuW(HMENU h, UINT cmd, LPCWSTR content, UINT cmd_insert, UINT flags)
{
    if (flags & MF_APPEND)
        return AppendMenuW(h, flags & ~MF_APPEND, cmd_insert, content);
    if (flags & MF_DELETE)
        return DeleteMenu(h, cmd, flags & ~MF_DELETE);
    if (flags & MF_CHANGE)
        return ModifyMenuW(h, cmd, flags & ~MF_CHANGE, cmd_insert, content);
    if (flags & MF_REMOVE)
        return RemoveMenu(h, (flags & MF_BYPOSITION) ? cmd : cmd_insert, flags & ~MF_REMOVE);
    return InsertMenuW(h, cmd, flags, cmd_insert, content);
}

/* ------------------------------------------------------------------ items: MENUITEMINFO */
#define MII_OLD_SIZE 44         /* Windows 95 MENUITEMINFO, without hbmpItem */

static BOOL mii_size_ok(UINT cb) { return cb == MII_OLD_SIZE || cb == sizeof(MENUITEMINFOA); }

/* lock held; text is a shared-heap string owned by the call (or NULL) */
static BOOL item_from_info(MENU *m, MITEM *it, const MENUITEMINFOA *mii, char *text)
{
    UINT mask = mii->fMask;
    if ((mask & MIIM_SUBMENU) && mii->hSubMenu) {
        MENU *s = menu_get(mii->hSubMenu);
        if (!s || s == m) {
            if (text)
                InfSharedFree(text);
            SetLastError(ERROR_INVALID_MENU_HANDLE);
            return FALSE;
        }
    }
    if (mask & MIIM_TYPE) {
        it->type = mii->fType & TYPE_BITS;
        if (it->type & MFT_BITMAP) {
            it->bmp = (HBITMAP)mii->dwTypeData;
            item_set_text(it, NULL);
        } else if (it->type & (MFT_SEPARATOR | MFT_OWNERDRAW))
            item_set_text(it, NULL);
        else {
            item_set_text(it, text);
            text = NULL;
        }
    }
    if (mask & MIIM_FTYPE)
        it->type = (mii->fType & TYPE_BITS) | ((mask & MIIM_TYPE) ? 0 : (it->type & MFT_BITMAP));
    if (mask & MIIM_STRING) {
        item_set_text(it, text);
        text = NULL;
    }
    if (text)
        InfSharedFree(text);
    if ((mask & MIIM_BITMAP) && mii->cbSize >= sizeof(MENUITEMINFOA))
        it->bmp_item = mii->hbmpItem;
    if (mask & MIIM_STATE) {
        it->state = mii->fState & (MFS_GRAYED | MFS_CHECKED | MFS_HILITE | MFS_DEFAULT);
        if (it->state & MFS_DEFAULT)
            for (int i = 0; i < m->n; i++)
                if (&m->items[i] != it)
                    m->items[i].state &= ~MFS_DEFAULT;
    }
    if (mask & MIIM_ID)
        it->id = mii->wID;
    if (mask & MIIM_SUBMENU) {
        it->sub = mii->hSubMenu;
        if (it->sub)
            menu_get(it->sub)->flags |= MF_POPUP;
    }
    if (mask & MIIM_CHECKMARKS) {
        it->bmp_checked = mii->hbmpChecked;
        it->bmp_unchecked = mii->hbmpUnchecked;
    }
    if (mask & MIIM_DATA)
        it->data = mii->dwItemData;
    it->measured = FALSE;
    m->dirty = TRUE;
    return TRUE;
}

static char *mii_text(const MENUITEMINFOA *mii, BOOL unicode)
{
    BOOL want = (mii->fMask & MIIM_STRING) ||
                ((mii->fMask & MIIM_TYPE) && !(mii->fType & (MFT_BITMAP | MFT_SEPARATOR | MFT_OWNERDRAW)));
    if (!want || !mii->dwTypeData)
        return NULL;
    return unicode ? user_w2a((LPCWSTR)mii->dwTypeData) : user_strdup(mii->dwTypeData);
}

static BOOL insert_item_info(HMENU h, UINT item, BOOL bypos, const MENUITEMINFOA *mii, BOOL unicode)
{
    if (!mii || !mii_size_ok(mii->cbSize)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char *text = mii_text(mii, unicode);
    LOCK();
    MENU *m = menu_get_valid(h);
    int at;
    if (m && bypos)
        at = item >= (UINT)m->n ? m->n : (int)item;
    else if (m && item != (UINT)-1) {
        HMENU where = h;
        UINT p = item;
        m = find_by_cmd(&where, item, &p, 0);
        if (!m)
            SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        at = (int)p;
    } else
        at = m ? m->n : 0;
    if (!m) {
        UNLOCK();
        if (text)
            InfSharedFree(text);
        return FALSE;
    }
    MITEM *it = item_insert(m, at);
    if (!it) {
        UNLOCK();
        if (text)
            InfSharedFree(text);
        return FALSE;
    }
    if (!item_from_info(m, it, mii, text)) {
        item_remove(m, (int)(it - m->items));
        UNLOCK();
        return FALSE;
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI InsertMenuItemA(HMENU h, UINT item, BOOL bypos, LPCMENUITEMINFOA mii)
{
    return insert_item_info(h, item, bypos, mii, FALSE);
}

BOOL WINAPI InsertMenuItemW(HMENU h, UINT item, BOOL bypos, LPCMENUITEMINFOW mii)
{
    return insert_item_info(h, item, bypos, (const MENUITEMINFOA *)mii, TRUE);
}

static BOOL set_item_info(HMENU h, UINT item, BOOL bypos, const MENUITEMINFOA *mii, BOOL unicode)
{
    if (!mii || !mii_size_ok(mii->cbSize)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char *text = mii_text(mii, unicode);
    LOCK();
    UINT p = item;
    MENU *m = find_item(&h, &p, bypos ? MF_BYPOSITION : MF_BYCOMMAND);
    if (!m) {
        UNLOCK();
        if (text)
            InfSharedFree(text);
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    BOOL ok = item_from_info(m, &m->items[p], mii, text);
    UNLOCK();
    return ok;
}

BOOL WINAPI SetMenuItemInfoA(HMENU h, UINT item, BOOL bypos, LPCMENUITEMINFOA mii)
{
    return set_item_info(h, item, bypos, mii, FALSE);
}

BOOL WINAPI SetMenuItemInfoW(HMENU h, UINT item, BOOL bypos, LPCMENUITEMINFOW mii)
{
    return set_item_info(h, item, bypos, (const MENUITEMINFOA *)mii, TRUE);
}

/* copy a label out, ANSI or wide; returns the length (without the NUL) */
static UINT copy_text_out(const char *t, void *buf, UINT cch, BOOL unicode)
{
    if (!t)
        t = "";
    int len = lstrlenA(t);
    if (unicode) {
        int wl = MultiByteToWideChar(CP_ACP, 0, t, len, NULL, 0);
        if (!buf || !cch)
            return (UINT)wl;
        WCHAR tmp[512];
        WCHAR *w = wl < 512 ? tmp : HeapAlloc(GetProcessHeap(), 0, (wl + 1) * sizeof(WCHAR));
        if (!w)
            return 0;
        MultiByteToWideChar(CP_ACP, 0, t, len, w, wl);
        UINT n = imin(wl, (int)cch - 1);
        memcpy(buf, w, n * sizeof(WCHAR));
        ((WCHAR *)buf)[n] = 0;
        if (w != tmp)
            HeapFree(GetProcessHeap(), 0, w);
        return n;
    }
    if (!buf || !cch)
        return (UINT)len;
    UINT n = imin(len, (int)cch - 1);
    memcpy(buf, t, n);
    ((char *)buf)[n] = 0;
    return n;
}

static BOOL get_item_info(HMENU h, UINT item, BOOL bypos, MENUITEMINFOA *mii, BOOL unicode)
{
    if (!mii || !mii_size_ok(mii->cbSize)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    LOCK();
    UINT p = item;
    MENU *m = find_item(&h, &p, bypos ? MF_BYPOSITION : MF_BYCOMMAND);
    if (!m) {
        UNLOCK();
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    MITEM *it = &m->items[p];
    UINT mask = mii->fMask;
    if (mask & (MIIM_TYPE | MIIM_FTYPE))
        mii->fType = it->type;
    if (mask & MIIM_STATE)
        mii->fState = it->state & (MFS_GRAYED | MFS_CHECKED | MFS_HILITE | MFS_DEFAULT);
    if (mask & MIIM_ID)
        mii->wID = it->id;
    if (mask & MIIM_SUBMENU)
        mii->hSubMenu = it->sub;
    if (mask & MIIM_CHECKMARKS) {
        mii->hbmpChecked = it->bmp_checked;
        mii->hbmpUnchecked = it->bmp_unchecked;
    }
    if (mask & MIIM_DATA)
        mii->dwItemData = it->data;
    if ((mask & MIIM_BITMAP) && mii->cbSize >= sizeof(MENUITEMINFOA))
        mii->hbmpItem = it->bmp_item;
    if (mask & (MIIM_TYPE | MIIM_STRING)) {
        if ((mask & MIIM_TYPE) && (it->type & MFT_BITMAP)) {
            mii->dwTypeData = (LPSTR)it->bmp;
            mii->cch = 0;
        } else if ((mask & MIIM_TYPE) && (it->type & (MFT_OWNERDRAW | MFT_SEPARATOR))) {
            if (it->type & MFT_OWNERDRAW)
                mii->dwTypeData = (LPSTR)it->data;
            mii->cch = 0;
        } else if (!it->text || (it->type & (MFT_BITMAP | MFT_OWNERDRAW | MFT_SEPARATOR))) {
            if (mii->dwTypeData && mii->cch) {
                if (unicode)
                    ((WCHAR *)mii->dwTypeData)[0] = 0;
                else
                    mii->dwTypeData[0] = 0;
            }
            mii->cch = 0;
        } else
            mii->cch = copy_text_out(it->text, mii->dwTypeData, mii->dwTypeData ? mii->cch : 0, unicode);
    }
    UNLOCK();
    return TRUE;
}

BOOL WINAPI GetMenuItemInfoA(HMENU h, UINT item, BOOL bypos, LPMENUITEMINFOA mii)
{
    return get_item_info(h, item, bypos, mii, FALSE);
}

BOOL WINAPI GetMenuItemInfoW(HMENU h, UINT item, BOOL bypos, LPMENUITEMINFOW mii)
{
    return get_item_info(h, item, bypos, (MENUITEMINFOA *)mii, TRUE);
}

/* ------------------------------------------------------------------ queries */
int WINAPI GetMenuItemCount(HMENU h)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    int n = m ? m->n : -1;
    UNLOCK();
    return n;
}

UINT WINAPI GetMenuItemID(HMENU h, int pos)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    UINT r = (UINT)-1;
    if (m && pos >= 0 && pos < m->n && !m->items[pos].sub)
        r = m->items[pos].id;
    UNLOCK();
    return r;
}

HMENU WINAPI GetSubMenu(HMENU h, int pos)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    HMENU r = NULL;
    if (m && pos >= 0 && pos < m->n && m->items[pos].sub && menu_get(m->items[pos].sub))
        r = m->items[pos].sub;
    UNLOCK();
    return r;
}

UINT WINAPI GetMenuState(HMENU h, UINT id, UINT flags)
{
    LOCK();
    UINT p = id;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        return (UINT)-1;
    }
    MITEM *it = &m->items[p];
    UINT r = it->type | it->state;
    if (it->sub) {
        MENU *s = menu_get(it->sub);
        r = ((r | MF_POPUP) & 0xFF) | ((s ? s->n : 0) << 8);
    }
    UNLOCK();
    return r;
}

static int get_string(HMENU h, UINT id, void *buf, int max, UINT flags, BOOL unicode)
{
    LOCK();
    UINT p = id;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        if (buf && max > 0) {
            if (unicode)
                ((WCHAR *)buf)[0] = 0;
            else
                ((char *)buf)[0] = 0;
        }
        return 0;
    }
    MITEM *it = &m->items[p];
    const char *t = (it->type & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)) ? NULL : it->text;
    int r = (int)copy_text_out(t, buf, buf && max > 0 ? (UINT)max : 0, unicode);
    UNLOCK();
    return r;
}

int WINAPI GetMenuStringA(HMENU h, UINT id, LPSTR buf, int max, UINT flags)
{
    return get_string(h, id, buf, max, flags, FALSE);
}

int WINAPI GetMenuStringW(HMENU h, UINT id, LPWSTR buf, int max, UINT flags)
{
    return get_string(h, id, buf, max, flags, TRUE);
}

DWORD WINAPI CheckMenuItem(HMENU h, UINT id, UINT flags)
{
    LOCK();
    UINT p = id;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        return (DWORD)-1;
    }
    MITEM *it = &m->items[p];
    DWORD old = it->state & MF_CHECKED;
    if (flags & MF_CHECKED)
        it->state |= MF_CHECKED;
    else
        it->state &= ~MF_CHECKED;
    UNLOCK();
    return old;
}

BOOL WINAPI CheckMenuRadioItem(HMENU h, UINT first, UINT last, UINT check, UINT flags)
{
    LOCK();
    MENU *m;
    UINT a = first, b = last;
    if (flags & MF_BYPOSITION)
        m = menu_get(h);
    else {
        HMENU h1 = h, h2 = h;
        m = find_by_cmd(&h1, first, &a, 0);
        MENU *m2 = find_by_cmd(&h2, last, &b, 0);
        if (m2 != m)
            m = NULL;
    }
    if (!m) {
        UNLOCK();
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    if (a > b) {
        UINT t = a;
        a = b;
        b = t;
    }
    BOOL found = FALSE;
    for (UINT i = a; i <= b && i < (UINT)m->n; i++) {
        MITEM *it = &m->items[i];
        BOOL mine = (flags & MF_BYPOSITION) ? i == check : (!it->sub && it->id == check);
        if (mine) {
            it->type |= MFT_RADIOCHECK;
            it->state |= MF_CHECKED;
            found = TRUE;
        } else
            it->state &= ~MF_CHECKED;
    }
    UNLOCK();
    return found;
}

BOOL WINAPI EnableMenuItem(HMENU h, UINT id, UINT flags)
{
    LOCK();
    UINT p = id;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        return (BOOL)-1;
    }
    MITEM *it = &m->items[p];
    UINT old = it->state & (MF_GRAYED | MF_DISABLED);
    it->state = (it->state & ~(MF_GRAYED | MF_DISABLED)) | (flags & (MF_GRAYED | MF_DISABLED));
    /* the caption's close button follows the system menu's Close */
    HWND frame = NULL;
    if ((m->flags & MF_SYSMENU) && !it->sub && it->id == SC_CLOSE && old != (it->state & (MF_GRAYED | MF_DISABLED)))
        frame = m->wnd;
    UNLOCK();
    if (frame && IsWindow(frame))
        RedrawWindow(frame, NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
    return old;
}

BOOL WINAPI HiliteMenuItem(HWND hwnd, HMENU h, UINT id, UINT flags)
{
    LOCK();
    HMENU where = h;
    UINT p = id;
    MENU *m = find_item(&where, &p, flags);
    if (!m) {
        UNLOCK();
        return FALSE;
    }
    MITEM *it = &m->items[p];
    BOOL was = (it->state & MF_HILITE) != 0, on = (flags & MF_HILITE) != 0;
    if (on)
        it->state |= MF_HILITE;
    else
        it->state &= ~MF_HILITE;
    WND *w = wnd_get(hwnd);
    BOOL redraw = was != on && w && where == h && bar_of(w) == h;
    UNLOCK();
    if (redraw)
        bar_redraw_item(hwnd, h, (int)p);
    return TRUE;
}

BOOL WINAPI SetMenuDefaultItem(HMENU h, UINT item, UINT bypos)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    if (!m) {
        UNLOCK();
        return FALSE;
    }
    int at = -1;
    if (item != (UINT)-1) {
        if (bypos)
            at = item < (UINT)m->n ? (int)item : -1;
        else
            for (int i = 0; i < m->n; i++)
                if (m->items[i].id == item) {
                    at = i;
                    break;
                }
        if (at < 0) {
            UNLOCK();
            SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
            return FALSE;
        }
    }
    for (int i = 0; i < m->n; i++)
        m->items[i].state &= ~MFS_DEFAULT;
    if (at >= 0)
        m->items[at].state |= MFS_DEFAULT;
    m->dirty = TRUE;
    UNLOCK();
    return TRUE;
}

static UINT default_item(HMENU h, UINT bypos, UINT flags, int depth)
{
    MENU *m = menu_get(h);
    if (!m || depth > 16)
        return (UINT)-1;
    for (int i = 0; i < m->n; i++) {
        MITEM *it = &m->items[i];
        if (!(it->state & MFS_DEFAULT))
            continue;
        if ((it->state & (MF_GRAYED | MF_DISABLED)) && !(flags & GMDI_USEDISABLED))
            return (UINT)-1;
        if (it->sub && (flags & GMDI_GOINTOPOPUPS)) {
            UINT r = default_item(it->sub, bypos, flags, depth + 1);
            if (r != (UINT)-1)
                return r;
        }
        return bypos ? (UINT)i : it->id;
    }
    return (UINT)-1;
}

UINT WINAPI GetMenuDefaultItem(HMENU h, UINT bypos, UINT flags)
{
    LOCK();
    UINT r = (UINT)-1;
    if (menu_get_valid(h))
        r = default_item(h, bypos, flags, 0);
    UNLOCK();
    return r;
}

BOOL WINAPI SetMenuItemBitmaps(HMENU h, UINT id, UINT flags, HBITMAP unchecked, HBITMAP checked)
{
    LOCK();
    UINT p = id;
    MENU *m = find_item(&h, &p, flags);
    if (!m) {
        UNLOCK();
        SetLastError(ERROR_MENU_ITEM_NOT_FOUND);
        return FALSE;
    }
    m->items[p].bmp_checked = checked;
    m->items[p].bmp_unchecked = unchecked;
    m->dirty = TRUE;
    UNLOCK();
    return TRUE;
}

LONG WINAPI GetMenuCheckMarkDimensions(void)
{
    return MAKELONG(sys_metrics[SM_CXMENUCHECK], sys_metrics[SM_CYMENUCHECK]);
}

DWORD WINAPI GetMenuContextHelpId(HMENU h)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    DWORD r = m ? m->help_id : 0;
    UNLOCK();
    return r;
}

BOOL WINAPI SetMenuContextHelpId(HMENU h, DWORD id)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    if (m)
        m->help_id = id;
    UNLOCK();
    return m != NULL;
}

static void set_menu_info(HMENU h, LPCMENUINFO mi, int depth)
{
    MENU *m = menu_get(h);
    if (!m || depth > 16)
        return;
    if (mi->fMask & MIM_BACKGROUND)
        m->back = mi->hbrBack;
    if (mi->fMask & MIM_HELPID)
        m->help_id = mi->dwContextHelpID;
    if (mi->fMask & MIM_MAXHEIGHT)
        m->cymax = mi->cyMax;
    if (mi->fMask & MIM_MENUDATA)
        m->menu_data = mi->dwMenuData;
    if (mi->fMask & MIM_STYLE)
        m->style = mi->dwStyle;
    if (mi->fMask & MIM_APPLYTOSUBMENUS)
        for (int i = 0; i < m->n; i++)
            if (m->items[i].sub)
                set_menu_info(m->items[i].sub, mi, depth + 1);
}

BOOL WINAPI SetMenuInfo(HMENU h, LPCMENUINFO mi)
{
    if (!mi || mi->cbSize != sizeof(MENUINFO)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    LOCK();
    BOOL ok = menu_get_valid(h) != NULL;
    if (ok)
        set_menu_info(h, mi, 0);
    UNLOCK();
    return ok;
}

BOOL WINAPI GetMenuInfo(HMENU h, LPMENUINFO mi)
{
    if (!mi || mi->cbSize != sizeof(MENUINFO)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    LOCK();
    MENU *m = menu_get_valid(h);
    if (m) {
        if (mi->fMask & MIM_BACKGROUND)
            mi->hbrBack = m->back;
        if (mi->fMask & MIM_HELPID)
            mi->dwContextHelpID = m->help_id;
        if (mi->fMask & MIM_MAXHEIGHT)
            mi->cyMax = m->cymax;
        if (mi->fMask & MIM_MENUDATA)
            mi->dwMenuData = m->menu_data;
        if (mi->fMask & MIM_STYLE)
            mi->dwStyle = m->style;
    }
    UNLOCK();
    return m != NULL;
}

/* ------------------------------------------------------------------ window menus */
HMENU WINAPI GetMenu(HWND hwnd)
{
    LOCK();
    WND *w = wnd_get_valid(hwnd);
    HMENU r = bar_of(w);
    UNLOCK();
    return r;
}

static void frame_changed(HWND hwnd)
{
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

BOOL WINAPI SetMenu(HWND hwnd, HMENU h)
{
    LOCK();
    WND *w = wnd_get_valid(hwnd);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    if (w->style & WS_CHILD) {
        UNLOCK();
        SetLastError(ERROR_CHILD_WINDOW_MENU);
        return FALSE;
    }
    MENU *m = NULL;
    if (h && !(m = menu_get_valid(h))) {
        UNLOCK();
        return FALSE;
    }
    MENU *old = menu_get((HMENU)w->id);
    if (old && old != m && old->wnd == hwnd) {
        old->wnd = NULL;
        old->bar_wnd = NULL;
    }
    w->id = (UINT_PTR)h;
    if (m) {
        m->wnd = hwnd;
        m->notify = hwnd;
        m->dirty = TRUE;
        m->bar_wnd = NULL;
    }
    UNLOCK();
    frame_changed(hwnd);
    return TRUE;
}

BOOL WINAPI DrawMenuBar(HWND hwnd)
{
    LOCK();
    WND *w = wnd_get_valid(hwnd);
    if (!w) {
        UNLOCK();
        return FALSE;
    }
    MENU *m = menu_get(bar_of(w));
    if (m) {
        m->dirty = TRUE;
        m->wnd = hwnd;
        m->notify = hwnd;
    }
    UNLOCK();
    frame_changed(hwnd);
    return TRUE;
}

void menu_set_owner(HMENU h, HWND hwnd)
{
    LOCK();
    MENU *m = menu_get(h);
    if (m) {
        m->wnd = hwnd;
        m->notify = hwnd;
        m->dirty = TRUE;
    }
    UNLOCK();
}

HMENU menu_load_for_class(HINSTANCE inst, const char *name) { return name ? LoadMenuA(inst, name) : NULL; }

/* ------------------------------------------------------------------ system menus */
static void add_item(MENU *m, UINT flags, UINT id, const char *text)
{
    MITEM *it = item_insert(m, -1);
    if (it)
        item_from_flags(m, it, flags, id, text, FALSE);
}

static void set_item_enabled(MENU *m, UINT id, BOOL on)
{
    int i = find_pos_by_id(m, id);
    if (i < 0)
        return;
    if (on)
        m->items[i].state &= ~(MF_GRAYED | MF_DISABLED);
    else
        m->items[i].state |= MF_GRAYED;
}

void sysmenu_update(WND *w, HMENU h)
{
    LOCK();
    MENU *m = menu_get(h);
    if (!m || !w) {
        UNLOCK();
        return;
    }
    DWORD s = w->style;
    BOOL mn = (s & WS_MINIMIZE) != 0, mx = (s & WS_MAXIMIZE) != 0;
    set_item_enabled(m, SC_RESTORE, mn || mx);
    set_item_enabled(m, SC_MOVE, !mx);
    set_item_enabled(m, SC_SIZE, !mn && !mx && (s & WS_THICKFRAME));
    set_item_enabled(m, SC_MINIMIZE, !mn && (s & WS_MINIMIZEBOX));
    set_item_enabled(m, SC_MAXIMIZE, !mx && (s & WS_MAXIMIZEBOX));
    if (w->cls && (w->cls->style & CS_NOCLOSE))
        set_item_enabled(m, SC_CLOSE, FALSE);
    /* the default (bold) item: Restore when minimised, else Close */
    int r = find_pos_by_id(m, SC_RESTORE), c = find_pos_by_id(m, SC_CLOSE);
    if (r >= 0)
        m->items[r].state &= ~MFS_DEFAULT;
    if (c >= 0)
        m->items[c].state &= ~MFS_DEFAULT;
    if (mn && r >= 0)
        m->items[r].state |= MFS_DEFAULT;
    else if (c >= 0)
        m->items[c].state |= MFS_DEFAULT;
    m->dirty = TRUE;
    UNLOCK();
}

/* the standard system menu for a window; lock held */
static HMENU sysmenu_create(WND *w)
{
    HMENU h = menu_new(MF_POPUP | MF_SYSMENU);
    MENU *m = menu_get(h);
    if (!m)
        return NULL;
    m->pid = w->pid;
    m->wnd = w->self;
    m->notify = w->self;
    DWORD s = w->style;
    BOOL child = (s & WS_CHILD) != 0;
    BOOL full = (s & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME)) != 0 || child;
    if (w->exstyle & WS_EX_TOOLWINDOW) {
        add_item(m, MF_STRING, SC_MOVE, "&Move");
        if (s & WS_THICKFRAME)
            add_item(m, MF_STRING, SC_SIZE, "&Size");
    } else if (full) {
        add_item(m, MF_STRING, SC_RESTORE, "&Restore");
        add_item(m, MF_STRING, SC_MOVE, "&Move");
        add_item(m, MF_STRING, SC_SIZE, "&Size");
        add_item(m, MF_STRING, SC_MINIMIZE, "Mi&nimize");
        add_item(m, MF_STRING, SC_MAXIMIZE, "Ma&ximize");
    } else
        add_item(m, MF_STRING, SC_MOVE, "&Move");
    add_item(m, MF_SEPARATOR, 0, NULL);
    add_item(m, MF_STRING, SC_CLOSE, child ? "&Close\tCtrl+F4" : "&Close\tAlt+F4");
    if (child) {
        add_item(m, MF_SEPARATOR, 0, NULL);
        add_item(m, MF_STRING, SC_NEXTWINDOW, "Nex&t\tCtrl+F6");
    }
    sysmenu_update(w, h);
    return h;
}

HMENU menu_system_for(HWND hwnd)
{
    LOCK();
    WND *w = wnd_get(hwnd);
    HMENU r = NULL;
    if (w) {
        if (w->sysmenu && menu_get(w->sysmenu))
            r = w->sysmenu;
        else if (w->style & WS_SYSMENU) {
            r = sysmenu_create(w);
            w->sysmenu = r;
        }
    }
    UNLOCK();
    return r;
}

HMENU WINAPI GetSystemMenu(HWND hwnd, BOOL revert)
{
    LOCK();
    WND *w = wnd_get_valid(hwnd);
    if (!w) {
        UNLOCK();
        return NULL;
    }
    if (revert) {
        HMENU old = w->sysmenu;
        w->sysmenu = NULL;
        if (old && menu_get(old)) {
            mark_tree(old, 0);
            sweep();
        }
        UNLOCK();
        return NULL;
    }
    UNLOCK();
    return menu_system_for(hwnd);
}

/* ------------------------------------------------------------------ geometry queries */
static BOOL popup_screen_origin(MENU *m, POINT *o)
{
    WND *pw = m->popup_wnd ? wnd_get(m->popup_wnd) : NULL;
    if (!pw)
        return FALSE;
    RECT r;
    wnd_screen_rect(pw, &r);
    o->x = r.left;
    o->y = r.top;
    return TRUE;
}

/* the screen rectangle of an item, on hwnd's bar or in its shown popup; lock held */
static BOOL item_screen_rect(HWND hwnd, HMENU h, int idx, RECT *out)
{
    MENU *m = menu_get(h);
    if (!m || idx < 0 || idx >= m->n)
        return FALSE;
    WND *w = hwnd ? wnd_get(hwnd) : NULL;
    if (w && bar_of(w) == h) {
        RECT bar;
        m = bar_ready(hwnd, &bar);
        w = wnd_get(hwnd);
        if (!m || !w || idx >= m->n)
            return FALSE;
        RECT sr;
        wnd_screen_rect(w, &sr);
        *out = m->items[idx].rc;
        OffsetRect(out, sr.left + bar.left, sr.top + bar.top);
        return TRUE;
    }
    POINT o;
    if (!popup_screen_origin(m, &o))
        return FALSE;
    *out = m->items[idx].rc;
    OffsetRect(out, o.x, o.y);
    return TRUE;
}

BOOL WINAPI GetMenuItemRect(HWND hwnd, HMENU h, UINT item, LPRECT r)
{
    if (!r)
        return FALSE;
    LOCK();
    BOOL ok = item_screen_rect(hwnd, h, (int)item, r);
    UNLOCK();
    if (!ok)
        SetRectEmpty(r);
    return ok;
}

int menu_hit_bar(HWND hwnd, POINT pt)
{
    LOCK();
    RECT bar;
    int r = -1;
    MENU *m = bar_ready(hwnd, &bar);
    WND *w = wnd_get(hwnd);
    if (m && w) {
        RECT sr;
        wnd_screen_rect(w, &sr);
        POINT p = { pt.x - sr.left - bar.left, pt.y - sr.top - bar.top };
        for (int i = 0; i < m->n; i++)
            if (PtInRect(&m->items[i].rc, p)) {
                r = i;
                break;
            }
    }
    UNLOCK();
    return r;
}

/* the item of a shown popup under a point in its client coordinates; -1 on
 * the border or a separator; lock held */
static int popup_item_at(HMENU h, int x, int y)
{
    MENU *m = menu_get(h);
    if (!m)
        return -1;
    POINT p = { x, y };
    for (int i = 0; i < m->n; i++)
        if (PtInRect(&m->items[i].rc, p))
            return (m->items[i].type & MF_SEPARATOR) ? -1 : i;
    return -1;
}

int WINAPI MenuItemFromPoint(HWND hwnd, HMENU h, POINT pt)
{
    LOCK();
    int r = -1;
    MENU *m = menu_get(h);
    WND *w = hwnd ? wnd_get(hwnd) : NULL;
    if (m && w && bar_of(w) == h) {
        UNLOCK();
        return menu_hit_bar(hwnd, pt);
    }
    POINT o;
    if (m && popup_screen_origin(m, &o))
        r = popup_item_at(h, pt.x - o.x, pt.y - o.y);
    UNLOCK();
    return r;
}

/* ------------------------------------------------------------------ resources */
static const BYTE *parse_std(const BYTE *p, HMENU h, int depth)
{
    if (depth > 16)
        return NULL;
    for (;;) {
        WORD flags = *(const WORD *)p;
        p += 2;
        WORD id = 0;
        if (!(flags & MF_POPUP)) {
            id = *(const WORD *)p;
            p += 2;
        }
        const WCHAR *s = (const WCHAR *)p;
        int len = 0;
        while (s[len])
            len++;
        p += (len + 1) * sizeof(WCHAR);
        UINT f = flags & ~MF_END;
        if (flags & MF_POPUP) {
            HMENU sub = CreatePopupMenu();
            if (!sub)
                return NULL;
            p = parse_std(p, sub, depth + 1);
            if (!p || !AppendMenuW(h, f | MF_POPUP, (UINT_PTR)sub, s)) {
                DestroyMenu(sub);
                return NULL;
            }
        } else if ((f & MF_SEPARATOR) || (!id && !len))
            AppendMenuW(h, MF_SEPARATOR | (f & (MF_MENUBREAK | MF_MENUBARBREAK)), 0, NULL);
        else
            AppendMenuW(h, f, id, s);
        if (flags & MF_END)
            break;
    }
    return p;
}

static const BYTE *align4(const BYTE *base, const BYTE *p) { return base + ((p - base + 3) & ~3); }

static const BYTE *parse_ex(const BYTE *base, const BYTE *p, HMENU h, int depth)
{
    if (depth > 16)
        return NULL;
    for (;;) {
        p = align4(base, p);
        DWORD type = *(const DWORD *)p, state = *(const DWORD *)(p + 4), id = *(const DWORD *)(p + 8);
        WORD res = *(const WORD *)(p + 12);
        p += 14;
        const WCHAR *s = (const WCHAR *)p;
        int len = 0;
        while (s[len])
            len++;
        p += (len + 1) * sizeof(WCHAR);
        HMENU sub = NULL;
        if (res & 1) {
            p = align4(base, p);
            DWORD help = *(const DWORD *)p;
            p += 4;
            sub = CreatePopupMenu();
            if (!sub)
                return NULL;
            SetMenuContextHelpId(sub, help);
            p = parse_ex(base, p, sub, depth + 1);
            if (!p) {
                DestroyMenu(sub);
                return NULL;
            }
        }
        MENUITEMINFOW mii;
        memset(&mii, 0, sizeof mii);
        mii.cbSize = sizeof mii;
        mii.fMask = MIIM_ID | MIIM_STATE | MIIM_FTYPE;
        mii.fType = type;
        mii.fState = state;
        mii.wID = id;
        if (!(type & (MFT_SEPARATOR | MFT_BITMAP | MFT_OWNERDRAW))) {
            mii.fMask |= MIIM_STRING;
            mii.dwTypeData = (LPWSTR)s;
        }
        if (sub) {
            mii.fMask |= MIIM_SUBMENU;
            mii.hSubMenu = sub;
        }
        if (!InsertMenuItemW(h, (UINT)-1, TRUE, &mii) && sub)
            DestroyMenu(sub);
        if (res & 0x80)
            break;
    }
    return p;
}

HMENU WINAPI LoadMenuIndirectW(const MENUTEMPLATEW *tmpl)
{
    if (!tmpl) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    const BYTE *base = (const BYTE *)tmpl;
    WORD ver = ((const WORD *)base)[0], off = ((const WORD *)base)[1];
    HMENU h = CreateMenu();
    if (!h)
        return NULL;
    const BYTE *r;
    if (ver == 0)
        r = parse_std(base + 4 + off, h, 0);
    else if (ver == 1) {
        SetMenuContextHelpId(h, *(const DWORD *)(base + 4));
        r = parse_ex(base, base + 4 + off, h, 0);
    } else
        r = NULL;
    if (!r) {
        DestroyMenu(h);
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    return h;
}

/* Win32 menu templates always carry Unicode strings */
HMENU WINAPI LoadMenuIndirectA(const MENUTEMPLATEA *tmpl) { return LoadMenuIndirectW((const MENUTEMPLATEW *)tmpl); }

HMENU WINAPI LoadMenuA(HINSTANCE inst, LPCSTR name)
{
    HRSRC r = FindResourceA(inst, name, (LPCSTR)RT_MENU);
    if (!r)
        return NULL;
    HGLOBAL g = LoadResource(inst, r);
    const void *p = g ? LockResource(g) : NULL;
    if (!p)
        return NULL;
    return LoadMenuIndirectW(p);
}

HMENU WINAPI LoadMenuW(HINSTANCE inst, LPCWSTR name)
{
    if (is_intresource((LPCSTR)name))
        return LoadMenuA(inst, (LPCSTR)name);
    char a[256];
    user_w2a_buf(name, -1, a, sizeof a);
    return LoadMenuA(inst, a);
}

/* ------------------------------------------------------------------ the popup window */
LRESULT WINAPI MenuWndProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
        SetWindowLongA(h, 0, cs ? (LONG)(UINT_PTR)cs->lpCreateParams : 0);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dc)
            paint_popup(dc, (HMENU)(UINT_PTR)GetWindowLongA(h, 0));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (wp)
            paint_popup((HDC)wp, (HMENU)(UINT_PTR)GetWindowLongA(h, 0));
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
        return TRUE;
    case WM_ACTIVATE:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_CHAR:
    case WM_SYSCHAR:
        return 0;
    case MN_GETHMENU:
        return GetWindowLongA(h, 0);
    case WM_DESTROY: {
        HMENU m = (HMENU)(UINT_PTR)GetWindowLongA(h, 0);
        LOCK();
        MENU *mm = menu_get(m);
        if (mm && mm->popup_wnd == h)
            mm->popup_wnd = NULL;
        UNLOCK();
        return 0;
    }
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ menu mode */
#define MAXLEV 12
#define SYSIDX (-2)             /* bar level: the system menu icon */
#define MAX_TRACKERS 32

typedef struct {
    HMENU m;
    HWND wnd;                   /* popup window, NULL for the bar */
    int sel;                    /* selected item, -1 none, SYSIDX on the bar */
} LEVEL;

typedef struct {
    HWND owner;
    HWND capwnd;
    QUEUE *q;
    int slot;
    BOOL bar;                   /* level 0 is the owner's menu bar */
    HMENU sysmenu;              /* bar mode: the owner's system menu */
    BOOL sys_root;              /* popup mode: the root popup is a system menu */
    BOOL sys_at_pt;             /* system menu opened at sys_pt instead of the icon */
    POINT sys_pt;
    BOOL sys_click;             /* opened by a click on the icon (double click closes) */
    UINT flags;                 /* TPM_* */
    BOOL notify;
    int nlev;
    LEVEL lev[MAXLEV];
    BOOL has_exclude;
    RECT exclude;
    POINT start_pt, last_pt;
    DWORD start_time;
    BOOL moved;                 /* the mouse moved or was clicked since the start */
    BOOL button;                /* a mouse button is held */
    BOOL alt_down, f10_down;
    BOOL was_fg;
    BOOL idle_sent;
    int hover_lev, hover_idx;
    DWORD hover_t;
    int show_delay;
    BOOL done, chosen, cmd_sys, by_mouse;
    UINT cmd;
    POINT cmd_pt;
} TRACK;

typedef struct {
    DWORD tid;
    volatile LONG cancel;
} MSLOT;
static MSLOT mslots[MAX_TRACKERS];

/* lock held: -1 when this thread is already in menu mode or all slots are busy */
static int slot_take(void)
{
    DWORD tid = GetCurrentThreadId();
    int free_slot = -1;
    for (int i = 0; i < MAX_TRACKERS; i++) {
        if (mslots[i].tid == tid)
            return -1;
        if (!mslots[i].tid && free_slot < 0)
            free_slot = i;
    }
    if (free_slot >= 0) {
        mslots[free_slot].tid = tid;
        mslots[free_slot].cancel = 0;
        menu_active = TRUE;
    }
    return free_slot;
}

static void slot_release(int i)
{
    LOCK();
    mslots[i].tid = 0;
    mslots[i].cancel = 0;
    BOOL any = FALSE;
    for (int k = 0; k < MAX_TRACKERS; k++)
        if (mslots[k].tid)
            any = TRUE;
    menu_active = any;
    UNLOCK();
}

BOOL WINAPI EndMenu(void)
{
    DWORD tid = GetCurrentThreadId();
    LOCK();
    for (int i = 0; i < MAX_TRACKERS; i++)
        if (mslots[i].tid == tid)
            mslots[i].cancel = 1;
    UNLOCK();
    return TRUE;
}

/* lock held */
static MITEM *item_at(HMENU h, int i)
{
    MENU *m = menu_get(h);
    return m && i >= 0 && i < m->n ? &m->items[i] : NULL;
}

static BOOL level_is_popup(TRACK *t, int L) { return !t->bar || L >= 1; }

/* the submenu the selection of level L opens; lock held */
static HMENU sel_submenu(TRACK *t, int L)
{
    int s = t->lev[L].sel;
    if (L == 0 && t->bar && s == SYSIDX)
        return menu_get(t->sysmenu) ? t->sysmenu : NULL;
    MITEM *it = item_at(t->lev[L].m, s);
    return it && it->sub && menu_get(it->sub) ? it->sub : NULL;
}

/* the level's menu is (part of) a system menu */
static BOOL level_in_sysmenu(TRACK *t, int L)
{
    if (t->bar ? (L >= 1 && t->lev[0].sel == SYSIDX) : t->sys_root)
        return TRUE;
    BOOL r = FALSE;
    LOCK();
    for (int k = t->bar ? 1 : 0; k <= L && k < t->nlev; k++) {
        MENU *m = menu_get(t->lev[k].m);
        if (m && (m->flags & MF_SYSMENU))
            r = TRUE;
    }
    UNLOCK();
    return r;
}

static void redraw_item(TRACK *t, int L, int idx)
{
    if (idx < 0 || L >= t->nlev)
        return;
    if (L == 0 && t->bar) {
        if (t->lev[0].m)
            bar_redraw_item(t->owner, t->lev[0].m, idx);
        return;
    }
    HWND pw = t->lev[L].wnd;
    if (!pw)
        return;
    HDC dc = GetDC(pw);
    if (!dc)
        return;
    LOCK();
    draw_popup_item(dc, t->lev[L].m, idx, ODA_SELECT);
    UNLOCK();
    ReleaseDC(pw, dc);
}

static void set_hilite(TRACK *t, int L, int idx, BOOL on, BOOL draw)
{
    if (idx < 0)
        return;
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    BOOL changed = FALSE;
    if (it) {
        UINT old = it->state;
        if (on)
            it->state |= MF_HILITE;
        else
            it->state &= ~MF_HILITE;
        changed = old != it->state;
    }
    UNLOCK();
    if (changed && draw)
        redraw_item(t, L, idx);
}

static void send_menuselect(TRACK *t, int L, int idx, BOOL mouse)
{
    if (!t->notify || L < 0)
        return;
    UINT fl = MF_HILITE | (mouse ? MF_MOUSESELECT : 0) | (level_in_sysmenu(t, L) ? MF_SYSMENU : 0);
    if (L == 0 && t->bar && idx == SYSIDX) {
        SendMessageA(t->owner, WM_MENUSELECT, MAKEWPARAM(0, fl | MF_POPUP | MF_SYSMENU), (LPARAM)t->sysmenu);
        return;
    }
    if (idx < 0) {
        /* nothing selected here: announce the item that opened this level */
        if (L > 0)
            send_menuselect(t, L - 1, t->lev[L - 1].sel, mouse);
        return;
    }
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    if (!it) {
        UNLOCK();
        return;
    }
    UINT f = fl | (it->state & (MF_GRAYED | MF_DISABLED | MF_CHECKED)) | (it->type & (MF_BITMAP | MF_OWNERDRAW));
    UINT low = it->id;
    if (it->sub) {
        f |= MF_POPUP;
        low = (UINT)idx;
    }
    UNLOCK();
    SendMessageA(t->owner, WM_MENUSELECT, MAKEWPARAM(low, f), (LPARAM)t->lev[L].m);
}

/* close levels from..nlev-1 (their popup windows go away) */
static void close_levels(TRACK *t, int from)
{
    if (from < 0)
        from = 0;
    while (t->nlev > from) {
        int L = t->nlev - 1;
        LEVEL *lv = &t->lev[L];
        set_hilite(t, L, lv->sel, FALSE, FALSE);
        HWND pw = lv->wnd;
        HMENU m = lv->m;
        BOOL sys = level_in_sysmenu(t, L);
        t->nlev = L;
        if (pw) {
            LOCK();
            MENU *mm = menu_get(m);
            if (mm && mm->popup_wnd == pw)
                mm->popup_wnd = NULL;
            UNLOCK();
            DestroyWindow(pw);
        }
        if (t->notify && L >= (t->bar ? 1 : 0) && IsWindow(t->owner))
            SendMessageA(t->owner, WM_UNINITMENUPOPUP, (WPARAM)m, sys ? MAKELPARAM(0, MF_SYSMENU) : 0);
        lv->m = NULL;
        lv->wnd = NULL;
        lv->sel = -1;
    }
    if (t->hover_lev >= t->nlev)
        t->hover_lev = -1;
}

static void track_select(TRACK *t, int L, int idx, BOOL mouse)
{
    if (L < 0 || L >= t->nlev)
        return;
    int old = t->lev[L].sel;
    if (old == idx)
        return;
    if (t->nlev > L + 1)
        close_levels(t, L + 1);
    set_hilite(t, L, old, FALSE, TRUE);
    t->lev[L].sel = idx;
    set_hilite(t, L, idx, TRUE, TRUE);
    t->hover_lev = -1;
    send_menuselect(t, L, idx, mouse);
}

/* where the system menu opens: below the caption icon, below the frame's
 * icon item for a maximised MDI child, or at the given point; lock held */
static void sys_anchor(TRACK *t, RECT *out)
{
    SetRect(out, 0, 0, 0, 0);
    if (t->sys_at_pt) {
        SetRect(out, t->sys_pt.x, t->sys_pt.y, t->sys_pt.x, t->sys_pt.y);
        return;
    }
    WND *w = wnd_get(t->owner);
    if (!w)
        return;
    if ((w->style & WS_CHILD) && (w->style & WS_MAXIMIZE)) {
        WND *top = wnd_top_level(w);
        MENU *bm = menu_get(bar_of(top));
        for (int i = 0; bm && i < bm->n; i++)
            if ((bm->items[i].type & MF_BITMAP) && bm->items[i].bmp == HBMMENU_SYSTEM &&
                bm->items[i].sub == t->sysmenu) {
                if (item_screen_rect(top->self, bm->self, i, out))
                    return;
                break;
            }
        w = wnd_get(t->owner);
        if (!w)
            return;
    }
    RECT sr;
    wnd_screen_rect(w, &sr);
    int f = frame_width_of(w), ch = nc_caption_height(w);
    SetRect(out, sr.left + f, sr.top + f, sr.left + f + ch, sr.top + f + ch);
}

/* keep a w x h popup anchored below 'a' on the screen; lock held */
static POINT place_below(const RECT *a, int w, int h)
{
    int sw = sys_metrics[SM_CXSCREEN], sh = sys_metrics[SM_CYSCREEN];
    POINT p = { a->left, a->bottom };
    if (p.x + w > sw)
        p.x = sw - w;
    if (p.x < 0)
        p.x = 0;
    if (p.y + h > sh) {
        p.y = a->top - h;
        if (p.y < 0)
            p.y = imax(0, sh - h);
    }
    return p;
}

/* a submenu next to its parent popup's item; lock held */
static POINT place_cascade(TRACK *t, int L, int w, int h)
{
    int sw = sys_metrics[SM_CXSCREEN], sh = sys_metrics[SM_CYSCREEN];
    POINT p = { 0, 0 };
    WND *pw = wnd_get(t->lev[L].wnd);
    MITEM *it = item_at(t->lev[L].m, t->lev[L].sel);
    if (!pw || !it)
        return p;
    RECT pr;
    wnd_screen_rect(pw, &pr);
    p.x = pr.left + it->rc.right + POP_BORDER - 3;
    p.y = pr.top + it->rc.top - POP_BORDER;
    if (p.x + w > sw)
        p.x = pr.left + it->rc.left - POP_BORDER - w + 3;
    if (p.x < 0)
        p.x = 0;
    if (p.y + h > sh)
        p.y = sh - h;
    if (p.y < 0)
        p.y = 0;
    return p;
}

static HWND create_popup(HMENU h, int x, int y, int w, int hgt)
{
    HWND pw = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, "#32768", "", WS_POPUP | WS_CLIPSIBLINGS, x, y, w,
                              hgt, NULL, NULL, user_inst, (LPVOID)h);
    if (!pw)
        return NULL;
    LOCK();
    MENU *m = menu_get(h);
    if (m)
        m->popup_wnd = pw;
    UNLOCK();
    SetWindowPos(pw, HWND_TOPMOST, x, y, w, hgt, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(pw);
    return pw;
}

/* WM_INITMENUPOPUP, then lay a popup out for showing; returns its size */
static BOOL prepare_popup(TRACK *t, HMENU sub, int index, BOOL sys, SIZE *size)
{
    LOCK();
    MENU *sm = menu_get(sub);
    if (sm && (sm->flags & MF_SYSMENU)) {
        WND *w = wnd_get(sm->wnd);
        if (w)
            sysmenu_update(w, sub);
    }
    UNLOCK();
    if (t->notify)
        SendMessageA(t->owner, WM_INITMENUPOPUP, (WPARAM)sub, MAKELPARAM(index, sys));
    LOCK();
    MENU *m = menu_get(sub);
    if (m) {
        m->notify = t->owner;
        m = measure_items(sub, FALSE);
    }
    if (!m || !m->n) {
        UNLOCK();
        return FALSE;
    }
    layout_popup(m);
    for (int i = 0; i < m->n; i++)
        m->items[i].state &= ~MF_HILITE;
    size->cx = m->width;
    size->cy = m->height;
    UNLOCK();
    return TRUE;
}

static int first_item(HMENU h, int dir);

/* open the submenu of level L's selection as level L+1 */
static BOOL track_open(TRACK *t, int L, BOOL select_first)
{
    if (L + 1 >= MAXLEV || L >= t->nlev)
        return FALSE;
    if (t->nlev > L + 1)
        close_levels(t, L + 1);
    t->hover_lev = -1;
    LOCK();
    HMENU sub = sel_submenu(t, L);
    UNLOCK();
    int sel = t->lev[L].sel;
    if (!sub)
        return FALSE;
    BOOL sys = (L == 0 && t->bar && sel == SYSIDX);
    if (!sys) {
        LOCK();
        MENU *sm = menu_get(sub);
        sys = sm && (sm->flags & MF_SYSMENU) && sm->wnd == t->owner;
        UNLOCK();
    }
    SIZE sz;
    if (!prepare_popup(t, sub, sel == SYSIDX ? 0 : sel, sys, &sz))
        return FALSE;
    /* the application may have changed things while it was told */
    if (t->done || L >= t->nlev || t->lev[L].sel != sel)
        return FALSE;
    POINT p;
    LOCK();
    if (L == 0 && t->bar) {
        RECT a;
        if (sel == SYSIDX)
            sys_anchor(t, &a);
        else if (!item_screen_rect(t->owner, t->lev[0].m, sel, &a))
            SetRect(&a, 0, 0, 0, 0);
        p = place_below(&a, sz.cx, sz.cy);
    } else
        p = place_cascade(t, L, sz.cx, sz.cy);
    UNLOCK();
    HWND pw = create_popup(sub, p.x, p.y, sz.cx, sz.cy);
    if (!pw)
        return FALSE;
    t->lev[L + 1].m = sub;
    t->lev[L + 1].wnd = pw;
    t->lev[L + 1].sel = -1;
    t->nlev = L + 2;
    if (select_first)
        track_select(t, L + 1, first_item(sub, 1), FALSE);
    return TRUE;
}

/* the next item that can take the selection (not a separator), wrapping */
static int next_item(HMENU h, int cur, int dir)
{
    LOCK();
    MENU *m = menu_get(h);
    int n = m ? m->n : 0, r = -1, i = cur;
    for (int k = 0; k < n; k++) {
        if (i < 0 || i >= n)
            i = dir > 0 ? 0 : n - 1;
        else
            i = (i + dir + n) % n;
        if (!(m->items[i].type & MF_SEPARATOR)) {
            r = i;
            break;
        }
    }
    UNLOCK();
    return r;
}

static int first_item(HMENU h, int dir) { return next_item(h, -1, dir); }

static void track_execute(TRACK *t, int L, int idx)
{
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    if (!it || it->sub || (it->type & MF_SEPARATOR)) {
        UNLOCK();
        return;
    }
    if (it->state & (MF_GRAYED | MF_DISABLED)) {
        UNLOCK();
        return;
    }
    t->cmd = it->id;
    UNLOCK();
    t->chosen = TRUE;
    t->cmd_sys = t->bar ? (L >= 1 && t->lev[0].sel == SYSIDX) : t->sys_root;
    t->done = TRUE;
}

/* ------------------------------------------------------------------ mouse in menu mode */
/* the level and item under a screen point: -1 when outside every menu;
 * *idx = -1 on a level but not on an item */
static int track_hit(TRACK *t, POINT pt, int *idx)
{
    *idx = -1;
    for (int L = t->nlev - 1; L >= 0; L--) {
        if (t->lev[L].wnd) {
            int found = -2;
            LOCK();
            WND *pw = wnd_get(t->lev[L].wnd);
            if (pw) {
                RECT r;
                wnd_screen_rect(pw, &r);
                if (PtInRect(&r, pt))
                    found = popup_item_at(t->lev[L].m, pt.x - r.left, pt.y - r.top);
            }
            UNLOCK();
            if (found != -2) {
                *idx = found;
                return L;
            }
        } else if (L == 0 && t->bar) {
            LOCK();
            WND *w = wnd_get(t->owner);
            LRESULT ht = w ? nc_hittest(w, pt) : HTNOWHERE;
            UNLOCK();
            if (ht == HTMENU && t->lev[0].m) {
                *idx = menu_hit_bar(t->owner, pt);
                return 0;
            }
            if (ht == HTSYSMENU && t->sysmenu) {
                *idx = SYSIDX;
                return 0;
            }
        }
    }
    return -1;
}

static BOOL item_has_sub(TRACK *t, int L, int idx)
{
    if (L == 0 && t->bar && idx == SYSIDX)
        return t->sysmenu != NULL;
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    BOOL r = it && it->sub && menu_get(it->sub);
    UNLOCK();
    return r;
}

static void mouse_move(TRACK *t, POINT pt)
{
    if (pt.x != t->start_pt.x || pt.y != t->start_pt.y)
        t->moved = TRUE;
    if (pt.x == t->last_pt.x && pt.y == t->last_pt.y)
        return;
    t->last_pt = pt;
    int idx, L = track_hit(t, pt, &idx);
    if (L < 0) {
        /* outside: the deepest popup loses its selection unless a submenu hangs off it */
        int D = t->nlev - 1;
        if (D >= 0 && level_is_popup(t, D) && t->lev[D].sel >= 0)
            track_select(t, D, -1, TRUE);
        t->hover_lev = -1;
        return;
    }
    if (L == 0 && t->bar) {
        if (idx == -1 || idx == t->lev[0].sel)
            return;
        if (t->nlev > 1 || t->button) {
            track_select(t, 0, idx, TRUE);
            track_open(t, 0, FALSE);
        }
        return;
    }
    if (idx < 0) {
        if (t->nlev == L + 1 && t->lev[L].sel >= 0)
            track_select(t, L, -1, TRUE);
        return;
    }
    if (idx == t->lev[L].sel)
        return;
    track_select(t, L, idx, TRUE);
    if (item_has_sub(t, L, idx)) {
        if (t->show_delay <= 0)
            track_open(t, L, FALSE);
        else {
            t->hover_lev = L;
            t->hover_idx = idx;
            t->hover_t = GetTickCount();
        }
    }
}

static void mouse_down(TRACK *t, POINT pt, BOOL valid, DWORD time)
{
    t->moved = TRUE;
    int idx, L = track_hit(t, pt, &idx);
    if (L < 0) {
        /* a click outside every menu ends menu mode (and is eaten) */
        t->done = TRUE;
        return;
    }
    if (!valid)
        return;
    t->button = TRUE;
    if (L == 0 && t->bar) {
        if (idx == -1) {
            t->done = TRUE;
            return;
        }
        if (idx == t->lev[0].sel) {
            if (idx == SYSIDX && t->sys_click && time - t->start_time <= GetDoubleClickTime()) {
                /* double click on the system icon closes the window */
                LOCK();
                MENU *sm = menu_get(t->sysmenu);
                int c = sm ? find_pos_by_id(sm, SC_CLOSE) : -1;
                BOOL ok = c >= 0 && !(sm->items[c].state & (MF_GRAYED | MF_DISABLED));
                UNLOCK();
                t->done = TRUE;
                if (ok) {
                    t->chosen = TRUE;
                    t->cmd = SC_CLOSE;
                    t->cmd_sys = TRUE;
                }
                return;
            }
            if (t->nlev > 1) {
                /* clicking the open item again closes the menu */
                t->done = TRUE;
                return;
            }
        } else
            track_select(t, 0, idx, TRUE);
        if (t->nlev == 1)
            track_open(t, 0, FALSE);
        return;
    }
    if (idx < 0)
        return;
    track_select(t, L, idx, TRUE);
    if (t->nlev == L + 1 && item_has_sub(t, L, idx))
        track_open(t, L, FALSE);
}

static void mouse_up(TRACK *t, POINT pt)
{
    t->button = FALSE;
    int idx, L = track_hit(t, pt, &idx);
    if (L < 0)
        return;
    if (L == 0 && t->bar) {
        if (idx >= 0 && idx == t->lev[0].sel && t->nlev == 1 && !item_has_sub(t, 0, idx)) {
            t->by_mouse = TRUE;
            t->cmd_pt = pt;
            track_execute(t, 0, idx);
        }
        return;
    }
    if (idx < 0 || idx != t->lev[L].sel || !t->moved)
        return;
    if (item_has_sub(t, L, idx)) {
        if (t->nlev == L + 1)
            track_open(t, L, FALSE);
        return;
    }
    t->by_mouse = TRUE;
    t->cmd_pt = pt;
    track_execute(t, L, idx);
}

static void track_mouse(TRACK *t, const MSG *m)
{
    UINT msg = m->message;
    if (msg >= WM_NCMOUSEMOVE && msg <= WM_NCMBUTTONDBLCLK)
        msg = msg - WM_NCMOUSEMOVE + WM_MOUSEMOVE;
    BOOL right_ok = t->bar || (t->flags & TPM_RIGHTBUTTON);
    switch (msg) {
    case WM_MOUSEMOVE:
        mouse_move(t, m->pt);
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        mouse_down(t, m->pt, TRUE, m->time);
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
        mouse_down(t, m->pt, right_ok, m->time);
        break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
        mouse_down(t, m->pt, FALSE, m->time);
        break;
    case WM_LBUTTONUP:
        mouse_up(t, m->pt);
        break;
    case WM_RBUTTONUP:
        if (right_ok)
            mouse_up(t, m->pt);
        break;
    }
}

/* ------------------------------------------------------------------ keyboard in menu mode */
/* Left/Right on the bar: the next item, with the system icon in the cycle */
static void bar_step(TRACK *t, int dir)
{
    BOOL was_open = t->nlev > 1;
    LOCK();
    MENU *m = menu_get(t->lev[0].m);
    int n = m ? m->n : 0;
    int idx = t->lev[0].sel;
    for (int k = 0; k <= n + 1; k++) {
        if (idx == SYSIDX || idx < 0)
            idx = n ? (dir > 0 ? 0 : n - 1) : SYSIDX;
        else {
            idx += dir;
            if (idx < 0 || idx >= n)
                idx = t->sysmenu ? SYSIDX : (idx < 0 ? n - 1 : 0);
        }
        if (idx == SYSIDX || !(m->items[idx].type & MF_SEPARATOR))
            break;
    }
    UNLOCK();
    if (idx == SYSIDX && !t->sysmenu)
        return;
    track_select(t, 0, idx, FALSE);
    if (was_open)
        track_open(t, 0, TRUE);
}

/* Enter, or a mnemonic that names exactly one item */
static void activate(TRACK *t, int L, int idx, BOOL cancel_if_disabled)
{
    if (idx == SYSIDX || item_has_sub(t, L, idx)) {
        if (t->nlev == L + 1)
            track_open(t, L, TRUE);
        return;
    }
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    BOOL dis = it && (it->state & (MF_GRAYED | MF_DISABLED));
    UNLOCK();
    if (!it)
        return;
    if (dis) {
        if (cancel_if_disabled)
            t->done = TRUE;
        return;
    }
    track_execute(t, L, idx);
}

static BOOL item_at_valid(TRACK *t, int L, int idx)
{
    LOCK();
    MITEM *it = item_at(t->lev[L].m, idx);
    BOOL r = it && !(it->type & MF_SEPARATOR);
    UNLOCK();
    return r;
}

/* a typed character: mnemonics of the deepest open menu; alt = WM_SYSCHAR */
static void key_char(TRACK *t, UINT ch, BOOL alt)
{
    int D = t->nlev - 1;
    if (D < 0)
        return;
    /* space on the bar (or Alt+Space anywhere) goes to the system menu */
    if (t->bar && ch == ' ' && t->sysmenu && (D == 0 || (alt && t->lev[0].sel != SYSIDX))) {
        track_select(t, 0, SYSIDX, FALSE);
        track_open(t, 0, TRUE);
        return;
    }
    if (t->bar && D == 0 && ch == '-' && t->lev[0].m) {
        /* the maximised MDI child's system menu on the frame's bar */
        int found = -1;
        LOCK();
        MENU *m = menu_get(t->lev[0].m);
        for (int i = 0; m && i < m->n; i++)
            if ((m->items[i].type & MF_BITMAP) && m->items[i].bmp == HBMMENU_SYSTEM && m->items[i].sub)
                found = i;
        UNLOCK();
        if (found >= 0) {
            track_select(t, 0, found, FALSE);
            track_open(t, 0, TRUE);
            return;
        }
    }
    HMENU h = t->lev[D].m;
    if (D == 0 && t->bar && t->lev[0].sel == SYSIDX)
        h = NULL;
    int key = lc(ch), cur = t->lev[D].sel, count = 0, next = -1;
    LOCK();
    MENU *m = menu_get(h);
    int n = m ? m->n : 0;
    for (int k = 1; k <= n; k++) {
        int i = ((cur < 0 ? -1 : cur) + k + n) % n;
        if (item_mnemonic(&m->items[i]) == key && key) {
            count++;
            if (next < 0)
                next = i;
        }
    }
    UNLOCK();
    if (count == 1) {
        track_select(t, D, next, FALSE);
        activate(t, D, next, FALSE);
        return;
    }
    if (count > 1) {
        track_select(t, D, next, FALSE);
        return;
    }
    /* no item: the owner may know better */
    LRESULT r = 0;
    if (t->notify && h) {
        UINT fl = (level_is_popup(t, D) ? MF_POPUP : 0) | (level_in_sysmenu(t, D) ? MF_SYSMENU : 0);
        r = SendMessageA(t->owner, WM_MENUCHAR, MAKEWPARAM(ch, fl), (LPARAM)h);
    }
    int pick = LOWORD(r);
    switch (HIWORD(r)) {
    case MNC_CLOSE:
        t->done = TRUE;
        break;
    case MNC_EXECUTE:
        if (D < t->nlev && item_at_valid(t, D, pick)) {
            track_select(t, D, pick, FALSE);
            activate(t, D, pick, FALSE);
        }
        break;
    case MNC_SELECT:
        if (D < t->nlev && item_at_valid(t, D, pick))
            track_select(t, D, pick, FALSE);
        break;
    default:
        MessageBeep(0);
        break;
    }
}

static void key_down(TRACK *t, const MSG *m)
{
    UINT vk = (UINT)m->wParam;
    if (vk != VK_MENU)
        t->alt_down = FALSE;
    if (vk != VK_F10)
        t->f10_down = FALSE;
    int D = t->nlev - 1;
    if (D < 0)
        return;
    int dir = (vk == VK_DOWN || vk == VK_HOME) ? 1 : -1;
    switch (vk) {
    case VK_MENU:
        /* Alt pressed and released alone leaves menu mode (on the release) */
        if (!(m->lParam & 0x40000000))
            t->alt_down = TRUE;
        return;
    case VK_F10:
        t->f10_down = TRUE;
        return;
    case VK_ESCAPE:
        if (D == 0 || (t->bar && D == 1 && !t->lev[0].m))
            t->done = TRUE;
        else
            close_levels(t, D);
        return;
    case VK_UP:
    case VK_DOWN:
        if (t->bar && D == 0) {
            if (t->lev[0].sel != -1 && item_has_sub(t, 0, t->lev[0].sel) && track_open(t, 0, FALSE))
                track_select(t, 1, first_item(t->lev[1].m, dir), FALSE);
            return;
        }
        track_select(t, D, next_item(t->lev[D].m, t->lev[D].sel, dir), FALSE);
        return;
    case VK_HOME:
    case VK_END: {
        if (t->bar && D == 0 && !t->lev[0].m)
            return;
        int i = first_item(t->lev[D].m, dir);
        if (i >= 0)
            track_select(t, D, i, FALSE);
        return;
    }
    case VK_LEFT:
        if (level_is_popup(t, D) && D > (t->bar ? 1 : 0)) {
            close_levels(t, D);
            return;
        }
        if (t->bar)
            bar_step(t, -1);
        return;
    case VK_RIGHT:
        if (level_is_popup(t, D) && t->lev[D].sel >= 0 && item_has_sub(t, D, t->lev[D].sel)) {
            track_open(t, D, TRUE);
            return;
        }
        if (t->bar)
            bar_step(t, 1);
        return;
    case VK_RETURN:
        if (t->lev[D].sel != -1)
            activate(t, D, t->lev[D].sel, TRUE);
        return;
    }
    /* letters come back as WM_CHAR / WM_SYSCHAR */
    TranslateMessage(m);
}

static void track_key(TRACK *t, const MSG *m)
{
    switch (m->message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        key_down(t, m);
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if ((m->wParam == VK_MENU && t->alt_down) || (m->wParam == VK_F10 && t->f10_down))
            t->done = TRUE;
        break;
    case WM_CHAR:
    case WM_SYSCHAR:
        if ((m->wParam & 0xFF) >= ' ')
            key_char(t, (UINT)m->wParam & 0xFF, m->message == WM_SYSCHAR);
        break;
    }
}

/* ------------------------------------------------------------------ the loop */
static BOOL track_cancelled(TRACK *t)
{
    if (t->done || mslots[t->slot].cancel)
        return TRUE;
    if (!IsWindow(t->owner))
        return TRUE;
    if (t->capwnd && GetCapture() != t->capwnd)
        return TRUE;
    /* another application took the foreground */
    if (t->was_fg && fg_queue != t->q)
        return TRUE;
    BOOL bad = FALSE;
    LOCK();
    if (t->bar) {
        WND *w = wnd_get(t->owner);
        if (!w || (t->lev[0].m && bar_of(w) != t->lev[0].m))
            bad = TRUE;
        if (t->sysmenu && !menu_get(t->sysmenu)) {
            if (t->lev[0].sel == SYSIDX)
                bad = TRUE;
            t->sysmenu = NULL;
        }
    }
    for (int L = 0; L < t->nlev; L++) {
        if (t->lev[L].m && !menu_get(t->lev[L].m))
            bad = TRUE;
        if (t->lev[L].wnd && !wnd_get(t->lev[L].wnd))
            bad = TRUE;
    }
    UNLOCK();
    return bad;
}

static void track_loop(TRACK *t)
{
    while (!track_cancelled(t)) {
        /* a submenu under the resting mouse opens after the show delay */
        if (t->hover_lev >= 0 && GetTickCount() - t->hover_t >= (DWORD)t->show_delay) {
            int L = t->hover_lev;
            t->hover_lev = -1;
            if (L < t->nlev && t->nlev == L + 1 && t->lev[L].sel == t->hover_idx)
                track_open(t, L, FALSE);
            continue;
        }
        MSG m;
        if (!msg_peek(&m, NULL, 0, 0, PM_REMOVE, FALSE, FALSE)) {
            if (track_cancelled(t))
                break;
            if (!t->idle_sent && t->notify) {
                t->idle_sent = TRUE;
                SendMessageA(t->owner, WM_ENTERIDLE, MSGF_MENU, (LPARAM)t->lev[t->nlev - 1].wnd);
                continue;
            }
            DWORD wait = 250;
            if (t->hover_lev >= 0) {
                DWORD el = GetTickCount() - t->hover_t;
                wait = el >= (DWORD)t->show_delay ? 0 : (DWORD)imin(250, t->show_delay - (int)el);
            }
            if (wait)
                MsgWaitForMultipleObjectsEx(0, NULL, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        t->idle_sent = FALSE;
        if (m.message == WM_QUIT) {
            PostQuitMessage((int)m.wParam);
            t->done = TRUE;
            break;
        }
        if (CallMsgFilterA(&m, MSGF_MENU))
            continue;
        UINT msg = m.message;
        if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_NCMOUSEMOVE && msg <= WM_NCMBUTTONDBLCLK)) {
            track_mouse(t, &m);
            continue;
        }
        if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) {
            track_key(t, &m);
            continue;
        }
        if (msg == WM_CANCELMODE) {
            t->done = TRUE;
            break;
        }
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

static void track_begin(TRACK *t, HWND capwnd)
{
    QUEUE *q = queue_current();
    t->q = q;
    t->capwnd = capwnd;
    int d = 400;
    if (SystemParametersInfoA(SPI_GETMENUSHOWDELAY, 0, &d, 0))
        t->show_delay = d;
    else
        t->show_delay = 400;
    LOCK();
    t->was_fg = q && fg_queue == q;
    if (q) {
        q->menu_mode = 1;
        q->menu_owner = t->owner;
        q->modal++;
    }
    UNLOCK();
    if (capwnd)
        SetCapture(capwnd);
    SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
}

/* every way out of menu mode ends here: no popup, capture or highlight survives */
static void track_end(TRACK *t)
{
    if (t->capwnd && GetCapture() == t->capwnd)
        ReleaseCapture();
    close_levels(t, t->bar ? 1 : 0);
    if (t->bar && t->nlev >= 1) {
        set_hilite(t, 0, t->lev[0].sel, FALSE, IsWindow(t->owner));
        t->lev[0].sel = -1;
        t->nlev = 0;
    }
    LOCK();
    if (t->q) {
        t->q->menu_mode = 0;
        t->q->menu_owner = NULL;
        if (t->q->modal > 0)
            t->q->modal--;
    }
    UNLOCK();
    slot_release(t->slot);
    if (t->notify && IsWindow(t->owner)) {
        SendMessageA(t->owner, WM_MENUSELECT, MAKEWPARAM(0, 0xFFFF), 0);
        SendMessageA(t->owner, WM_EXITMENULOOP, !t->bar, 0);
    }
}

static void track_post(TRACK *t)
{
    if (!t->chosen || !IsWindow(t->owner))
        return;
    if (t->cmd_sys) {
        /* Move and Size chosen from the menu run as keyboard moves, as on Windows 95 */
        UINT sc = t->cmd & 0xFFF0;
        LPARAM lp = 0;
        if (t->by_mouse && sc != SC_MOVE && sc != SC_SIZE)
            lp = MAKELPARAM(t->cmd_pt.x, t->cmd_pt.y);
        PostMessageA(t->owner, WM_SYSCOMMAND, t->cmd, lp);
    } else
        PostMessageA(t->owner, WM_COMMAND, MAKEWPARAM(t->cmd, 0), 0);
}

/* ------------------------------------------------------------------ entry points */
void menu_track_bar(HWND hwnd, int ht, POINT pt, UINT key)
{
    TRACK t;
    memset(&t, 0, sizeof t);
    BOOL keyboard = pt.x == -1 && pt.y == -1;
    LOCK();
    WND *w = wnd_get(hwnd);
    if (!w || (w->flags & WF_DESTROYING) || w->tid != GetCurrentThreadId()) {
        UNLOCK();
        return;
    }
    DWORD style = w->style;
    /* a minimised window shows no menu bar: only its system menu */
    HMENU bar = (style & WS_MINIMIZE) ? NULL : bar_of(w);
    int slot = slot_take();
    UNLOCK();
    if (slot < 0)
        return;
    HMENU sys = (style & WS_SYSMENU) ? menu_system_for(hwnd) : NULL;
    if ((ht == HTSYSMENU && !sys) || (ht == HTMENU && !keyboard && !bar) || (!bar && !sys)) {
        slot_release(slot);
        if (keyboard && key)
            MessageBeep(0);
        return;
    }
    t.slot = slot;
    t.owner = hwnd;
    t.bar = TRUE;
    t.sysmenu = sys;
    t.notify = TRUE;
    t.hover_lev = -1;
    t.nlev = 1;
    t.lev[0].m = bar;
    t.lev[0].sel = -1;
    GetCursorPos(&t.start_pt);
    if (!keyboard)
        t.start_pt = pt;
    t.last_pt = t.start_pt;
    t.start_time = (DWORD)GetMessageTime();
    t.button = !keyboard && ((GetKeyState(VK_LBUTTON) | GetKeyState(VK_RBUTTON)) & 0x8000) != 0;

    track_begin(&t, hwnd);
    SendMessageA(hwnd, WM_ENTERMENULOOP, FALSE, 0);
    SendMessageA(hwnd, WM_INITMENU, (WPARAM)((ht == HTSYSMENU || !bar) ? sys : bar), 0);
    /* WM_INITMENU may have replaced the bar */
    LOCK();
    w = wnd_get(hwnd);
    t.lev[0].m = bar = (!w || (w->style & WS_MINIMIZE)) ? NULL : bar_of(w);
    UNLOCK();

    if (!keyboard && ht == HTSYSMENU) {
        LOCK();
        w = wnd_get(hwnd);
        LRESULT h2 = w ? nc_hittest(w, pt) : HTNOWHERE;
        UNLOCK();
        /* on the icon it drops from the icon; a right click on the caption opens it at the cursor */
        t.sys_click = h2 == HTSYSMENU;
        if (!t.sys_click) {
            t.sys_at_pt = TRUE;
            t.sys_pt = pt;
        }
        track_select(&t, 0, SYSIDX, TRUE);
        if (!track_open(&t, 0, FALSE))
            t.done = TRUE;
    } else if (!keyboard) {
        int idx = bar ? menu_hit_bar(hwnd, pt) : -1;
        if (idx < 0)
            t.done = TRUE;
        else {
            track_select(&t, 0, idx, TRUE);
            track_open(&t, 0, FALSE);
        }
    } else if (key == ' ' || (key == 0 && (!bar || first_item(bar, 1) < 0))) {
        /* Alt+Space, or Alt on a window without a menu bar: the system menu */
        if (sys) {
            track_select(&t, 0, SYSIDX, FALSE);
            if (!track_open(&t, 0, TRUE))
                t.done = TRUE;
        } else
            t.done = TRUE;
    } else if (key == 0) {
        /* F10 / Alt: highlight the first bar item without opening it */
        track_select(&t, 0, first_item(bar, 1), FALSE);
    } else if (!bar) {
        MessageBeep(0);
        t.done = TRUE;
    } else {
        /* Alt+letter: the bar item with that mnemonic */
        key_char(&t, key, TRUE);
        if (t.lev[0].sel == -1 && t.nlev == 1)
            t.done = TRUE;
    }
    if (!t.done)
        track_loop(&t);
    track_end(&t);
    track_post(&t);
}

/* the root popup's position for TrackPopupMenu */
static POINT place_root(TRACK *t, int x, int y, int w, int h)
{
    int sw = sys_metrics[SM_CXSCREEN], sh = sys_metrics[SM_CYSCREEN];
    UINT f = t->flags;
    if (f & TPM_CENTERALIGN)
        x -= w / 2;
    else if (f & TPM_RIGHTALIGN)
        x -= w;
    if (f & TPM_VCENTERALIGN)
        y -= h / 2;
    else if (f & TPM_BOTTOMALIGN)
        y -= h;
    /* off the right or bottom edge: open to the other side of the point */
    if (x + w > sw) {
        if (!(f & (TPM_CENTERALIGN | TPM_RIGHTALIGN)))
            x -= w;
        if (x + w > sw)
            x = sw - w;
    }
    if (x < 0)
        x = 0;
    if (y + h > sh) {
        if (!(f & (TPM_VCENTERALIGN | TPM_BOTTOMALIGN)))
            y -= h;
        if (y + h > sh)
            y = sh - h;
    }
    if (y < 0)
        y = 0;
    if (t->has_exclude) {
        RECT pr = { x, y, x + w, y + h }, tmp;
        RECT ex = t->exclude;
        if (IntersectRect(&tmp, &pr, &ex)) {
            if (f & TPM_VERTICAL) {
                if (ex.bottom + h <= sh)
                    y = ex.bottom;
                else if (ex.top - h >= 0)
                    y = ex.top - h;
            } else {
                if (ex.right + w <= sw)
                    x = ex.right;
                else if (ex.left - w >= 0)
                    x = ex.left - w;
            }
        }
    }
    POINT p = { x, y };
    return p;
}

BOOL WINAPI TrackPopupMenuEx(HMENU h, UINT flags, int x, int y, HWND hwnd, LPTPMPARAMS tpm)
{
    LOCK();
    MENU *m = menu_get_valid(h);
    WND *ow = m ? wnd_get(hwnd) : NULL;
    if (!m || !ow) {
        UNLOCK();
        if (m)
            SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    BOOL same_thread = ow->tid == GetCurrentThreadId();
    BOOL sys = (m->flags & MF_SYSMENU) != 0;
    int slot = slot_take();
    UNLOCK();
    if (slot < 0) {
        SetLastError(ERROR_POPUP_ALREADY_ACTIVE);
        return FALSE;
    }
    TRACK t;
    memset(&t, 0, sizeof t);
    t.slot = slot;
    t.owner = hwnd;
    t.flags = flags;
    t.notify = !(flags & TPM_NONOTIFY);
    t.sys_root = sys;
    t.hover_lev = -1;
    if (tpm && tpm->cbSize >= sizeof(TPMPARAMS)) {
        t.has_exclude = TRUE;
        t.exclude = tpm->rcExclude;
    }
    GetCursorPos(&t.start_pt);
    t.last_pt = t.start_pt;
    t.start_time = GetTickCount();
    t.button = ((GetKeyState(VK_LBUTTON) | GetKeyState(VK_RBUTTON)) & 0x8000) != 0;
    if (t.notify) {
        SendMessageA(hwnd, WM_ENTERMENULOOP, TRUE, 0);
        SendMessageA(hwnd, WM_INITMENU, (WPARAM)h, 0);
    }
    SIZE sz;
    HWND pw = NULL;
    if (prepare_popup(&t, h, 0, sys, &sz)) {
        LOCK();
        POINT p = place_root(&t, x, y, sz.cx, sz.cy);
        UNLOCK();
        pw = create_popup(h, p.x, p.y, sz.cx, sz.cy);
    }
    if (!pw || !IsWindow(hwnd)) {
        if (pw)
            DestroyWindow(pw);
        slot_release(slot);
        if (t.notify && IsWindow(hwnd))
            SendMessageA(hwnd, WM_EXITMENULOOP, TRUE, 0);
        return FALSE;
    }
    t.lev[0].m = h;
    t.lev[0].wnd = pw;
    t.lev[0].sel = -1;
    t.nlev = 1;
    track_begin(&t, same_thread ? hwnd : pw);
    track_loop(&t);
    track_end(&t);
    if (flags & TPM_RETURNCMD)
        return t.chosen ? (BOOL)t.cmd : 0;
    track_post(&t);
    return TRUE;
}

BOOL WINAPI TrackPopupMenu(HMENU h, UINT flags, int x, int y, int reserved, HWND hwnd, const RECT *r)
{
    return TrackPopupMenuEx(h, flags, x, y, hwnd, NULL);
}

BOOL WINAPI GetMenuBarInfo(HWND hwnd, LONG obj, LONG item, PMENUBARINFO mbi)
{
    if (!mbi || mbi->cbSize < sizeof(MENUBARINFO)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HMENU h = NULL;
    RECT r = { 0, 0, 0, 0 };
    switch (obj) {
    case OBJID_MENU:
        h = GetMenu(hwnd);
        break;
    case OBJID_SYSMENU:
        h = menu_system_for(hwnd);
        break;
    case OBJID_CLIENT:
        h = (HMENU)SendMessageA(hwnd, MN_GETHMENU, 0, 0);
        if (!menu_is_valid(h))
            h = NULL;
        break;
    }
    if (!h) {
        SetLastError(ERROR_INVALID_MENU_HANDLE);
        return FALSE;
    }
    LOCK();
    WND *w = wnd_get(hwnd);
    if (item > 0)
        item_screen_rect(obj == OBJID_MENU ? hwnd : NULL, h, item - 1, &r);
    else if (w && obj == OBJID_MENU) {
        RECT bar;
        if (bar_ready(hwnd, &bar) && (w = wnd_get(hwnd))) {
            RECT sr;
            wnd_screen_rect(w, &sr);
            r = bar;
            OffsetRect(&r, sr.left, sr.top);
        }
    } else if (w && obj == OBJID_SYSMENU) {
        RECT sr;
        wnd_screen_rect(w, &sr);
        int f = frame_width_of(w), ch = nc_caption_height(w);
        SetRect(&r, sr.left + f, sr.top + f, sr.left + f + ch, sr.top + f + ch);
    } else if (w)
        wnd_screen_rect(w, &r);
    w = wnd_get(hwnd);
    QUEUE *q = w ? w->q : NULL;
    BOOL bar_focus = q && q->menu_mode && q->menu_owner == hwnd;
    BOOL focus = FALSE;
    HWND sub_wnd = NULL;
    if (item > 0) {
        MITEM *it = item_at(h, item - 1);
        focus = it && (it->state & MF_HILITE);
        MENU *s = it && it->sub ? menu_get(it->sub) : NULL;
        if (s)
            sub_wnd = s->popup_wnd;
    }
    UNLOCK();
    mbi->rcBar = r;
    mbi->hMenu = h;
    mbi->hwndMenu = sub_wnd;
    mbi->fBarFocused = bar_focus != 0;
    mbi->fFocused = focus != 0;
    return TRUE;
}
