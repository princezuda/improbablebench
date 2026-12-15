/* Window procedures and callbacks across the 16/32 boundary, and the
 * translation of message parameters whose layout changed between Win16 and
 * Win32.
 *
 *  - a 16-bit procedure handed to USER32 (class/window/dialog procedures,
 *    timer and enumeration callbacks, hooks) becomes a small 32-bit thunk
 *    (mov eax, index; jmp w16_cbN) that lands in w16_callback32();
 *  - a 32-bit window procedure handed to 16-bit code (GetWindowLong of a
 *    built-in control, the previous procedure when subclassing) becomes a
 *    16-bit stub in the host segment that lands in thunk16_dispatch().
 *  Either kind maps back to the original when it comes home, so subclass
 *  chains never grow a translation per hop. */
#include "w16.h"

#define CTL_NONE 0
#define CTL_BUTTON 1
#define CTL_EDIT 2
#define CTL_STATIC 3
#define CTL_LISTBOX 4
#define CTL_COMBO 5
#define CTL_SCROLL 6

u16 host_thunk_alloc(u32 id, u16 *off_out);
u16 host_sel(void);

/* ------------------------------------------------------------------ 32-bit thunks for 16-bit procs */
struct cb32 { SEGPTR proc; int type; };
#define NCB32 6000
static struct cb32 cbs[NCB32];
static int ncbs;
static u8 *cbcode;

static int cb_argbytes(int type)
{
    switch (type) {
    case CB_ENUMWIN: case CB_ENUMOBJ: case CB_ABORT: return 8;
    case CB_HOOK: case CB_LINEDDA: case CB_GRAYSTR: case CB_ENUMPROPS: return 12;
    case CB_TIMEEVENT: case CB_WAVE: return 20;
    default: return 16;
    }
}

void *thunk32_for(SEGPTR proc16, int type)
{
    if (!proc16)
        return NULL;
    for (int i = 0; i < ncbs; i++)
        if (cbs[i].proc == proc16 && cbs[i].type == type)
            return cbcode + i * 10;
    if (!cbcode) {
        cbcode = VirtualAlloc(NULL, NCB32 * 10, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!cbcode)
            return NULL;
    }
    if (ncbs >= NCB32)
        return NULL;
    int i = ncbs++;
    cbs[i].proc = proc16;
    cbs[i].type = type;
    u8 *p = cbcode + i * 10;
    void (*tgt)(void);
    switch (cb_argbytes(type)) {
    case 8: tgt = w16_cb8; break;
    case 12: tgt = w16_cb12; break;
    case 20: tgt = w16_cb20; break;
    default: tgt = w16_cb16; break;
    }
    p[0] = 0xB8;
    *(u32 *)(p + 1) = i;
    p[5] = 0xE9;
    *(u32 *)(p + 6) = (u32)tgt - (u32)(p + 10);
    return p;
}

SEGPTR proc16_of_thunk32(void *p)
{
    u32 v = (u32)p;
    if (!cbcode || v < (u32)cbcode || v >= (u32)cbcode + ncbs * 10 || (v - (u32)cbcode) % 10)
        return 0;
    return cbs[(v - (u32)cbcode) / 10].proc;
}

/* ------------------------------------------------------------------ 16-bit thunks for 32-bit procs */
struct th16 { WNDPROC p; u16 off; };
static struct th16 th16s[2048];
static int nth16;

SEGPTR thunk16_for_wndproc(WNDPROC p32)
{
    if (!p32)
        return 0;
    for (int i = 0; i < nth16; i++)
        if (th16s[i].p == p32)
            return MAKESEG(host_sel(), th16s[i].off);
    if (nth16 >= 2048)
        return 0;
    u16 off;
    if (!host_thunk_alloc(0xFE0000 | nth16, &off))
        return 0;
    th16s[nth16].p = p32;
    th16s[nth16].off = off;
    nth16++;
    return MAKESEG(host_sel(), off);
}

WNDPROC wndproc32_of_thunk16(SEGPTR p)
{
    if (SELOF(p) != host_sel())
        return NULL;
    for (int i = 0; i < nth16; i++)
        if (th16s[i].off == OFFOF(p))
            return th16s[i].p;
    return NULL;
}

SEGPTR wndproc_to16(LONG_PTR p32)
{
    if (!p32)
        return 0;
    SEGPTR s = proc16_of_thunk32((void *)p32);
    if (s)
        return s;
    return thunk16_for_wndproc((WNDPROC)p32);
}

LONG_PTR wndproc_to32(SEGPTR p16, int type)
{
    if (!p16)
        return 0;
    WNDPROC w = wndproc32_of_thunk16(p16);
    if (w)
        return (LONG_PTR)w;
    return (LONG_PTR)thunk32_for(p16, type);
}

/* ------------------------------------------------------------------ control classes */
static WNDPROC ctl_procs[7];

static void init_ctl_procs(void)
{
    static bool done;
    if (done)
        return;
    done = true;
    static const char *names[7] = { NULL, "Button", "Edit", "Static", "ListBox", "ComboBox", "ScrollBar" };
    for (int i = 1; i < 7; i++) {
        WNDCLASSA wc;
        if (GetClassInfoA(NULL, names[i], &wc))
            ctl_procs[i] = wc.lpfnWndProc;
    }
}

static int kind_of_proc(WNDPROC p)
{
    init_ctl_procs();
    for (int i = 1; i < 7; i++)
        if (p && ctl_procs[i] == p)
            return i;
    return CTL_NONE;
}

u16 class_kind(HWND h)
{
    char cn[32];
    if (!GetClassNameA(h, cn, sizeof cn))
        return CTL_NONE;
    if (!w16_stricmp(cn, "Button")) return CTL_BUTTON;
    if (!w16_stricmp(cn, "Edit")) return CTL_EDIT;
    if (!w16_stricmp(cn, "Static")) return CTL_STATIC;
    if (!w16_stricmp(cn, "ListBox") || !w16_stricmp(cn, "ComboLBox")) return CTL_LISTBOX;
    if (!w16_stricmp(cn, "ComboBox")) return CTL_COMBO;
    if (!w16_stricmp(cn, "ScrollBar")) return CTL_SCROLL;
    /* a superclass of a control: look at the class procedure */
    WNDCLASSA wc;
    HINSTANCE hi = (HINSTANCE)GetWindowLongA(h, GWL_HINSTANCE);
    if (GetClassInfoA(hi, cn, &wc)) {
        SEGPTR p16 = proc16_of_thunk32((void *)wc.lpfnWndProc);
        if (!p16)
            return kind_of_proc(wc.lpfnWndProc);
    }
    return CTL_NONE;
}

static UINT ctl16to32(int kind, u16 m)
{
    if (m < 0x400 || m >= 0x500)
        return m;
    switch (kind) {
    case CTL_EDIT: return m <= 0x422 ? 0xB0 + (m - 0x400) : m;
    case CTL_BUTTON: return m <= 0x404 ? 0xF0 + (m - 0x400) : m;
    case CTL_STATIC: return m <= 0x403 ? 0x170 + (m - 0x400) : m;
    case CTL_LISTBOX: return (m >= 0x401 && m <= 0x425) ? 0x180 + (m - 0x401) : m;
    case CTL_COMBO: return m <= 0x41A ? 0x140 + (m - 0x400) : m;
    case CTL_SCROLL: return m;
    }
    return m;
}

static u16 ctl32to16(int kind, UINT m)
{
    switch (kind) {
    case CTL_EDIT: if (m >= 0xB0 && m <= 0xD2) return (u16)(0x400 + (m - 0xB0)); break;
    case CTL_BUTTON: if (m >= 0xF0 && m <= 0xF4) return (u16)(0x400 + (m - 0xF0)); break;
    case CTL_STATIC: if (m >= 0x170 && m <= 0x173) return (u16)(0x400 + (m - 0x170)); break;
    case CTL_LISTBOX: if (m >= 0x180 && m <= 0x1A4) return (u16)(0x401 + (m - 0x180)); break;
    case CTL_COMBO: if (m >= 0x140 && m <= 0x15A) return (u16)(0x400 + (m - 0x140)); break;
    }
    return (u16)m;
}

u16 ctlmsg16_to32(HWND h, u16 msg) { return (u16)ctl16to32(class_kind(h), msg); }
u16 ctlmsg32_to16(HWND h, UINT msg) { return ctl32to16(class_kind(h), msg); }

static bool lb_has_strings(HWND h, int kind)
{
    LONG st = GetWindowLongA(h, GWL_STYLE);
    if (kind == CTL_LISTBOX)
        return !(st & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) || (st & LBS_HASSTRINGS);
    return !(st & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) || (st & CBS_HASSTRINGS);
}

/* ------------------------------------------------------------------ 16 -> 32 */
enum { K_NONE, K_CREATE, K_MINMAX, K_WPOS, K_NCCALC, K_NCCALC_RECT, K_MEASURE, K_RECT16, K_CTLCOLOR, K_HFONT_RES,
       K_HICON_RES, K_TABS, K_SELITEMS, K_MDIGETACTIVE, K_MSG, K_HMENU_RES };

void msg16_to32(HWND hwnd, u16 msg, u16 wp, u32 lp, struct msgconv *mc)
{
    mc->msg16 = msg;
    mc->wp16 = wp;
    mc->lp16 = lp;
    mc->kind = K_NONE;
    mc->seg16 = lp;
    mc->msg = msg;
    mc->wp = wp;
    mc->lp = lp;
    switch (msg) {
    case WM_CREATE:
    case WM_NCCREATE: {
        CREATESTRUCT16 *s = MapSL(lp);
        CREATESTRUCTA *d = (CREATESTRUCTA *)mc->buf;
        if (!s)
            break;
        d->lpCreateParams = (void *)s->lpCreateParams;
        d->hInstance = GetModuleHandleA(NULL);
        d->hMenu = HU32(s->hMenu);
        d->hwndParent = HWND32(s->hwndParent);
        d->cy = s->cy;
        d->cx = s->cx;
        d->y = s->y;
        d->x = s->x;
        d->style = s->style;
        d->lpszName = MapSL(s->lpszName);
        d->lpszClass = SELOF(s->lpszClass) ? MapSL(s->lpszClass) : (LPCSTR)(u32)OFFOF(s->lpszClass);
        d->dwExStyle = s->dwExStyle;
        mc->lp = (LPARAM)d;
        mc->kind = K_CREATE;
        break;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO16 *s = MapSL(lp);
        MINMAXINFO *d = (MINMAXINFO *)mc->buf;
        if (!s)
            break;
        POINT16 *sp = &s->ptReserved;
        POINT *dp = &d->ptReserved;
        for (int i = 0; i < 5; i++) {
            dp[i].x = sp[i].x;
            dp[i].y = sp[i].y;
        }
        mc->lp = (LPARAM)d;
        mc->kind = K_MINMAX;
        break;
    }
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED: {
        WINDOWPOS16 *s = MapSL(lp);
        WINDOWPOS *d = (WINDOWPOS *)mc->buf;
        if (!s)
            break;
        d->hwnd = HWND32(s->hwnd);
        d->hwndInsertAfter = (HWND)(u32)(s16)s->hwndInsertAfter;
        if ((u16)s->hwndInsertAfter > 0xFFF0)
            d->hwndInsertAfter = (HWND)(s32)(s16)s->hwndInsertAfter;
        else
            d->hwndInsertAfter = HWND32(s->hwndInsertAfter);
        d->x = s->x;
        d->y = s->y;
        d->cx = s->cx;
        d->cy = s->cy;
        d->flags = s->flags;
        mc->lp = (LPARAM)d;
        mc->kind = K_WPOS;
        break;
    }
    case WM_NCCALCSIZE: {
        if (wp) {
            NCCALCSIZE_PARAMS16 *s = MapSL(lp);
            NCCALCSIZE_PARAMS *d = (NCCALCSIZE_PARAMS *)mc->buf;
            WINDOWPOS *wpos = (WINDOWPOS *)(mc->buf + sizeof *d);
            if (!s)
                break;
            for (int i = 0; i < 3; i++)
                rect16to32(&s->rgrc[i], &d->rgrc[i]);
            WINDOWPOS16 *w16 = MapSL(s->lppos);
            memset(wpos, 0, sizeof *wpos);
            if (w16) {
                wpos->hwnd = HWND32(w16->hwnd);
                wpos->x = w16->x;
                wpos->y = w16->y;
                wpos->cx = w16->cx;
                wpos->cy = w16->cy;
                wpos->flags = w16->flags;
            }
            d->lppos = wpos;
            mc->lp = (LPARAM)d;
            mc->kind = K_NCCALC;
        } else {
            RECT16 *s = MapSL(lp);
            if (!s)
                break;
            rect16to32(s, (RECT *)mc->buf);
            mc->lp = (LPARAM)mc->buf;
            mc->kind = K_NCCALC_RECT;
        }
        break;
    }
    case WM_GETTEXT:
    case WM_SETTEXT:
    case WM_WININICHANGE:
    case WM_DEVMODECHANGE:
    case WM_ASKCBFORMATNAME:
        mc->lp = (LPARAM)MapSL(lp);
        break;
    case WM_COMMAND:
        mc->wp = MAKELONG(wp, HI16(lp));
        mc->lp = (LPARAM)HWND32(LO16(lp));
        break;
    case 0x0019: /* WM_CTLCOLOR */
        mc->msg = WM_CTLCOLORMSGBOX + (HI16(lp) <= 6 ? HI16(lp) : 0);
        mc->wp = (WPARAM)H32(wp);
        mc->lp = (LPARAM)HWND32(LO16(lp));
        mc->kind = K_CTLCOLOR;
        break;
    case WM_ACTIVATE:
    case WM_CHARTOITEM:
    case WM_VKEYTOITEM:
        mc->wp = MAKELONG(wp, HI16(lp));
        mc->lp = (LPARAM)HWND32(LO16(lp));
        break;
    case WM_HSCROLL:
    case WM_VSCROLL:
        mc->wp = MAKELONG(wp, LO16(lp));
        mc->lp = (LPARAM)HWND32(HI16(lp));
        break;
    case WM_MENUSELECT:
    case WM_MENUCHAR:
        mc->wp = MAKELONG(wp, LO16(lp));
        mc->lp = (LPARAM)HU32(HI16(lp));
        break;
    case WM_PARENTNOTIFY:
        if (wp == WM_CREATE || wp == WM_DESTROY) {
            mc->wp = MAKELONG(wp, HI16(lp));
            mc->lp = (LPARAM)HWND32(LO16(lp));
        }
        break;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT16 *s = MapSL(lp);
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)mc->buf;
        if (!s)
            break;
        d->CtlType = s->CtlType;
        d->CtlID = s->CtlID;
        d->itemID = (s16)s->itemID == -1 ? (UINT)-1 : s->itemID;
        d->itemAction = s->itemAction;
        d->itemState = s->itemState;
        d->hwndItem = HWND32(s->hwndItem);
        d->hDC = H32(s->hDC);
        rect16to32(&s->rcItem, &d->rcItem);
        d->itemData = s->itemData;
        mc->lp = (LPARAM)d;
        break;
    }
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT16 *s = MapSL(lp);
        MEASUREITEMSTRUCT *d = (MEASUREITEMSTRUCT *)mc->buf;
        if (!s)
            break;
        d->CtlType = s->CtlType;
        d->CtlID = s->CtlID;
        d->itemID = s->itemID;
        d->itemWidth = s->itemWidth;
        d->itemHeight = s->itemHeight;
        d->itemData = s->itemData;
        mc->lp = (LPARAM)d;
        mc->kind = K_MEASURE;
        break;
    }
    case WM_DELETEITEM: {
        DELETEITEMSTRUCT16 *s = MapSL(lp);
        DELETEITEMSTRUCT *d = (DELETEITEMSTRUCT *)mc->buf;
        if (!s)
            break;
        d->CtlType = s->CtlType;
        d->CtlID = s->CtlID;
        d->itemID = s->itemID;
        d->hwndItem = HWND32(s->hwndItem);
        d->itemData = s->itemData;
        mc->lp = (LPARAM)d;
        break;
    }
    case WM_COMPAREITEM: {
        COMPAREITEMSTRUCT16 *s = MapSL(lp);
        COMPAREITEMSTRUCT *d = (COMPAREITEMSTRUCT *)mc->buf;
        if (!s)
            break;
        d->CtlType = s->CtlType;
        d->CtlID = s->CtlID;
        d->hwndItem = HWND32(s->hwndItem);
        d->itemID1 = s->itemID1;
        d->itemData1 = s->itemData1;
        d->itemID2 = s->itemID2;
        d->itemData2 = s->itemData2;
        mc->lp = (LPARAM)d;
        break;
    }
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND:
    case WM_PAINT:
    case WM_PRINTCLIENT:
        if (wp)
            mc->wp = (WPARAM)H32(wp);
        break;
    case WM_NCPAINT:
        mc->wp = wp > 1 ? (WPARAM)H32(wp) : wp;
        break;
    case WM_SETFONT:
        mc->wp = (WPARAM)H32(wp);
        break;
    case WM_GETFONT:
        mc->kind = K_HFONT_RES;
        break;
    case WM_QUERYDRAGICON:
        mc->kind = K_HICON_RES;
        break;
    case WM_INITMENU:
    case WM_INITMENUPOPUP:
        mc->wp = (WPARAM)HU32(wp);
        break;
    case WM_TIMER:
        mc->lp = lp ? wndproc_to32(lp, CB_TIMERPROC) : 0;
        break;
    case WM_GETDLGCODE:
        if (lp) {
            MSG16 *s = MapSL(lp);
            MSG *d = (MSG *)mc->buf;
            if (s) {
                msg16to32_simple((u8 *)s, d);
                mc->lp = (LPARAM)d;
            }
        }
        break;
    case WM_MDIGETACTIVE:
        mc->lp = (LPARAM)(mc->buf);
        *(BOOL *)mc->buf = FALSE;
        mc->kind = K_MDIGETACTIVE;
        break;
    case WM_MDISETMENU:
        mc->wp = (WPARAM)HU32(LO16(lp));
        mc->lp = (LPARAM)HU32(HI16(lp));
        mc->kind = K_HMENU_RES;
        break;
    case WM_MDIACTIVATE:
        if (class_kind(hwnd) == CTL_NONE && lp) {
            /* sent to a child: wParam = activating, lParam = MAKELONG(activated, deactivated) */
            mc->wp = (WPARAM)HWND32(HI16(lp));
            mc->lp = (LPARAM)HWND32(LO16(lp));
        } else
            mc->wp = (WPARAM)HWND32(wp);
        break;
    case WM_MDIDESTROY:
    case WM_MDIRESTORE:
    case WM_MDIMAXIMIZE:
    case WM_MDINEXT:
        mc->wp = (WPARAM)HWND32(wp);
        break;
    default:
        break;
    }
    if (msg >= 0x400 && msg < 0x500) {
        int kind = class_kind(hwnd);
        if (kind == CTL_NONE)
            return;
        UINT m32 = ctl16to32(kind, msg);
        mc->msg = m32;
        switch (kind) {
        case CTL_EDIT:
            switch (m32) {
            case EM_SETSEL:
                mc->wp = (WPARAM)(s32)(s16)LO16(lp);
                mc->lp = (LPARAM)(s32)(s16)HI16(lp);
                break;
            case EM_GETRECT:
            case EM_SETRECT:
            case EM_SETRECTNP: {
                RECT16 *r = MapSL(lp);
                if (r) {
                    rect16to32(r, (RECT *)mc->buf);
                    mc->lp = (LPARAM)mc->buf;
                    mc->kind = K_RECT16;
                }
                break;
            }
            case EM_LINESCROLL:
                mc->wp = (WPARAM)(s32)(s16)HI16(lp);
                mc->lp = (LPARAM)(s32)(s16)LO16(lp);
                break;
            case EM_GETLINE:
            case EM_REPLACESEL:
                mc->lp = (LPARAM)MapSL(lp);
                break;
            case EM_SETTABSTOPS: {
                s16 *t = MapSL(lp);
                int n = wp > 32 ? 32 : wp;
                for (int i = 0; t && i < n; i++)
                    ((int *)mc->buf)[i] = t[i];
                mc->lp = (LPARAM)mc->buf;
                break;
            }
            case EM_GETSEL:
                mc->wp = mc->lp = 0;
                break;
            case EM_SETHANDLE:
            case EM_GETHANDLE:
                mc->msg = WM_NULL;
                break;
            }
            break;
        case CTL_STATIC:
            if (m32 == STM_SETICON)
                mc->wp = (WPARAM)HU32(wp);
            if (m32 == STM_SETICON || m32 == STM_GETICON)
                mc->kind = K_HICON_RES;
            break;
        case CTL_LISTBOX:
        case CTL_COMBO: {
            bool str = lb_has_strings(hwnd, kind);
            switch (m32) {
            case LB_ADDSTRING:
            case LB_INSERTSTRING:
            case LB_FINDSTRING:
            case LB_SELECTSTRING:
            case LB_FINDSTRINGEXACT:
                if (kind == CTL_LISTBOX && str)
                    mc->lp = (LPARAM)MapSL(lp);
                if (m32 == LB_INSERTSTRING || m32 == LB_FINDSTRING || m32 == LB_SELECTSTRING || m32 == LB_FINDSTRINGEXACT)
                    mc->wp = (WPARAM)(s32)(s16)wp;
                break;
            case LB_DIR:
            case LB_ADDFILE:
            case LB_GETTEXT:
                if (kind == CTL_LISTBOX)
                    mc->lp = (LPARAM)MapSL(lp);
                break;
            case LB_GETITEMRECT:
                if (kind == CTL_LISTBOX) {
                    mc->lp = (LPARAM)mc->buf;
                    mc->kind = K_RECT16;
                }
                break;
            case LB_SETTABSTOPS:
                if (kind == CTL_LISTBOX) {
                    s16 *t = MapSL(lp);
                    int n = wp > 32 ? 32 : wp;
                    for (int i = 0; t && i < n; i++)
                        ((int *)mc->buf)[i] = t[i];
                    mc->lp = (LPARAM)mc->buf;
                }
                break;
            case LB_GETSELITEMS:
                if (kind == CTL_LISTBOX) {
                    mc->wp = wp > 60 ? 60 : wp;
                    mc->lp = (LPARAM)mc->buf;
                    mc->kind = K_SELITEMS;
                }
                break;
            case LB_SETCURSEL:
            case LB_SETSEL:
            case LB_SETTOPINDEX:
            case LB_SETCARETINDEX:
            case LB_DELETESTRING:
                if (kind == CTL_LISTBOX)
                    mc->wp = (WPARAM)(s32)(s16)wp;
                if (m32 == LB_SETSEL)
                    mc->lp = (LPARAM)(s32)(s16)lp;
                break;
            }
            if (kind == CTL_COMBO) {
                switch (m32) {
                case CB_ADDSTRING:
                case CB_INSERTSTRING:
                case CB_FINDSTRING:
                case CB_SELECTSTRING:
                case CB_FINDSTRINGEXACT:
                    if (str)
                        mc->lp = (LPARAM)MapSL(lp);
                    if (m32 != CB_ADDSTRING)
                        mc->wp = (WPARAM)(s32)(s16)wp;
                    break;
                case CB_DIR:
                case CB_GETLBTEXT:
                    mc->lp = (LPARAM)MapSL(lp);
                    break;
                case CB_GETDROPPEDCONTROLRECT:
                    mc->lp = (LPARAM)mc->buf;
                    mc->kind = K_RECT16;
                    break;
                case CB_SETCURSEL:
                case CB_DELETESTRING:
                    mc->wp = (WPARAM)(s32)(s16)wp;
                    break;
                case CB_GETEDITSEL:
                    mc->wp = mc->lp = 0;
                    break;
                }
            }
            break;
        }
        }
    }
}

LRESULT msg16_result_to16(struct msgconv *mc, LRESULT r)
{
    switch (mc->kind) {
    case K_MINMAX: {
        MINMAXINFO16 *s = MapSL(mc->lp16);
        MINMAXINFO *d = (MINMAXINFO *)mc->buf;
        POINT16 *sp = &s->ptReserved;
        POINT *dp = &d->ptReserved;
        for (int i = 0; i < 5; i++) {
            sp[i].x = (s16)dp[i].x;
            sp[i].y = (s16)dp[i].y;
        }
        break;
    }
    case K_WPOS: {
        WINDOWPOS16 *s = MapSL(mc->lp16);
        WINDOWPOS *d = (WINDOWPOS *)mc->buf;
        s->x = (s16)d->x;
        s->y = (s16)d->y;
        s->cx = (s16)d->cx;
        s->cy = (s16)d->cy;
        s->flags = (u16)d->flags;
        break;
    }
    case K_NCCALC: {
        NCCALCSIZE_PARAMS16 *s = MapSL(mc->lp16);
        NCCALCSIZE_PARAMS *d = (NCCALCSIZE_PARAMS *)mc->buf;
        for (int i = 0; i < 3; i++)
            rect32to16(&d->rgrc[i], &s->rgrc[i]);
        break;
    }
    case K_NCCALC_RECT:
    case K_RECT16: {
        RECT16 *s = MapSL(mc->lp16);
        if (s)
            rect32to16((RECT *)mc->buf, s);
        break;
    }
    case K_MEASURE: {
        MEASUREITEMSTRUCT16 *s = MapSL(mc->lp16);
        MEASUREITEMSTRUCT *d = (MEASUREITEMSTRUCT *)mc->buf;
        s->itemWidth = (u16)d->itemWidth;
        s->itemHeight = (u16)d->itemHeight;
        break;
    }
    case K_CTLCOLOR:
        return H16((HGDIOBJ)r);
    case K_HFONT_RES:
        return H16((HGDIOBJ)r);
    case K_HICON_RES:
    case K_HMENU_RES:
        return HU16((HANDLE)r);
    case K_SELITEMS: {
        s16 *t = MapSL(mc->lp16);
        int n = (int)r;
        for (int i = 0; t && i < n && i < 60; i++)
            t[i] = (s16)((int *)mc->buf)[i];
        break;
    }
    case K_MDIGETACTIVE:
        return MAKELONG((u16)r, *(BOOL *)mc->buf ? 1 : 0);
    }
    return r;
}

/* ------------------------------------------------------------------ 32 -> 16 */
static SEGPTR str16(const char *s)
{
    if (!s)
        return 0;
    u32 n = (u32)strlen(s) + 1;
    if (n > 1024)
        n = 1024;
    SEGPTR p = stack16_alloc(n);
    if (!p)
        return 0;
    char *d = MapSL(p);
    memcpy(d, s, n);
    d[n - 1] = 0;
    return p;
}

void msg32to16_simple(const MSG *m, u8 *out)
{
    MSG16 *d = (MSG16 *)out;
    struct msgconv mc;
    d->hwnd = HWND16(m->hwnd);
    d->time = m->time;
    d->pt.x = (s16)m->pt.x;
    d->pt.y = (s16)m->pt.y;
    d->message = (u16)m->message;
    d->wParam = (u16)m->wParam;
    d->lParam = (u32)m->lParam;
    switch (m->message) {
    case WM_COMMAND:
        d->lParam = MAKELONG(LO16(m->lParam), HI16(m->wParam));
        break;
    case WM_HSCROLL:
    case WM_VSCROLL:
        d->lParam = MAKELONG(HI16(m->wParam), LO16(m->lParam));
        break;
    case WM_TIMER:
        d->lParam = m->lParam ? wndproc_to16(m->lParam) : 0;
        break;
    case WM_ACTIVATE:
    case WM_CHARTOITEM:
    case WM_VKEYTOITEM:
        d->lParam = MAKELONG(LO16(m->lParam), HI16(m->wParam));
        break;
    case WM_MENUSELECT:
    case WM_MENUCHAR:
        d->lParam = MAKELONG(HI16(m->wParam), HU16((HANDLE)m->lParam));
        break;
    }
    (void)mc;
}

void msg16to32_simple(const u8 *in, MSG *m)
{
    const MSG16 *s = (const MSG16 *)in;
    struct msgconv mc;
    HWND h = HWND32(s->hwnd);
    memset(m, 0, sizeof *m);
    m->hwnd = h;
    m->time = s->time;
    m->pt.x = s->pt.x;
    m->pt.y = s->pt.y;
    m->message = s->message;
    m->wParam = s->wParam;
    m->lParam = s->lParam;
    switch (s->message) {
    case WM_COMMAND:
    case WM_HSCROLL:
    case WM_VSCROLL:
    case WM_TIMER:
    case WM_ACTIVATE:
    case WM_CHARTOITEM:
    case WM_VKEYTOITEM:
    case WM_MENUSELECT:
    case WM_MENUCHAR:
        msg16_to32(h, s->message, s->wParam, s->lParam, &mc);
        m->message = mc.msg;
        m->wParam = mc.wp;
        m->lParam = mc.lp;
        break;
    }
}

bool msg32_to16(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, struct msgconv *mc)
{
    mc->msg = msg;
    mc->wp = wp;
    mc->lp = lp;
    mc->kind = K_NONE;
    mc->msg16 = (u16)msg;
    mc->wp16 = (u16)wp;
    mc->lp16 = (u32)lp;
    mc->seg16 = 0;
    switch (msg) {
    case WM_CREATE:
    case WM_NCCREATE: {
        CREATESTRUCTA *s = (CREATESTRUCTA *)lp;
        SEGPTR p = stack16_alloc(sizeof(CREATESTRUCT16));
        if (!s || !p)
            break;
        SEGPTR name = str16(s->lpszName);
        SEGPTR cls = IS_INTRES(s->lpszClass) ? (u32)(u16)(u32)s->lpszClass : str16(s->lpszClass);
        CREATESTRUCT16 *d = MapSL(p);
        u32 cp = (u32)s->lpCreateParams;
        d->lpCreateParams = cp;
        d->hInstance = hinst16_of_window(hwnd) ? hinst16_of_window(hwnd) : task.hinst;
        d->hMenu = HU16(s->hMenu);
        d->hwndParent = HWND16(s->hwndParent);
        d->cy = (s16)s->cy;
        d->cx = (s16)s->cx;
        d->y = (s16)s->y;
        d->x = (s16)s->x;
        d->style = s->style;
        d->lpszName = name;
        d->lpszClass = cls;
        d->dwExStyle = s->dwExStyle;
        mc->lp16 = p;
        break;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *s = (MINMAXINFO *)lp;
        SEGPTR p = stack16_alloc(sizeof(MINMAXINFO16));
        if (!s || !p)
            break;
        MINMAXINFO16 *d = MapSL(p);
        POINT *sp = &s->ptReserved;
        POINT16 *dp = &d->ptReserved;
        for (int i = 0; i < 5; i++) {
            dp[i].x = (s16)sp[i].x;
            dp[i].y = (s16)sp[i].y;
        }
        mc->lp16 = p;
        mc->kind = K_MINMAX;
        break;
    }
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED: {
        WINDOWPOS *s = (WINDOWPOS *)lp;
        SEGPTR p = stack16_alloc(sizeof(WINDOWPOS16));
        if (!s || !p)
            break;
        WINDOWPOS16 *d = MapSL(p);
        d->hwnd = HWND16(s->hwnd);
        d->hwndInsertAfter = (u16)(u32)s->hwndInsertAfter;
        d->x = (s16)s->x;
        d->y = (s16)s->y;
        d->cx = (s16)s->cx;
        d->cy = (s16)s->cy;
        d->flags = (u16)s->flags;
        mc->lp16 = p;
        mc->kind = K_WPOS;
        break;
    }
    case WM_NCCALCSIZE:
        if (wp) {
            NCCALCSIZE_PARAMS *s = (NCCALCSIZE_PARAMS *)lp;
            SEGPTR p = stack16_alloc(sizeof(NCCALCSIZE_PARAMS16));
            SEGPTR pw = stack16_alloc(sizeof(WINDOWPOS16));
            if (!s || !p || !pw)
                break;
            NCCALCSIZE_PARAMS16 *d = MapSL(p);
            for (int i = 0; i < 3; i++)
                rect32to16(&s->rgrc[i], &d->rgrc[i]);
            WINDOWPOS16 *w = MapSL(pw);
            memset(w, 0, sizeof *w);
            if (s->lppos) {
                w->hwnd = HWND16(s->lppos->hwnd);
                w->x = (s16)s->lppos->x;
                w->y = (s16)s->lppos->y;
                w->cx = (s16)s->lppos->cx;
                w->cy = (s16)s->lppos->cy;
                w->flags = (u16)s->lppos->flags;
            }
            d->lppos = pw;
            mc->lp16 = p;
            mc->kind = K_NCCALC;
        } else {
            RECT *s = (RECT *)lp;
            SEGPTR p = stack16_alloc(sizeof(RECT16));
            if (!s || !p)
                break;
            rect32to16(s, MapSL(p));
            mc->lp16 = p;
            mc->kind = K_NCCALC_RECT;
        }
        break;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME: {
        u32 n = (u32)wp > 2048 ? 2048 : (u32)wp;
        SEGPTR p = stack16_alloc(n ? n : 2);
        if (!p)
            break;
        *(char *)MapSL(p) = 0;
        mc->wp16 = (u16)n;
        mc->lp16 = p;
        mc->kind = K_MSG;           /* copy the text back */
        break;
    }
    case WM_SETTEXT:
    case WM_WININICHANGE:
    case WM_DEVMODECHANGE:
        mc->lp16 = lp ? str16((const char *)lp) : 0;
        break;
    case WM_COMMAND:
        mc->wp16 = LO16(wp);
        mc->lp16 = MAKELONG(LO16(lp), HI16(wp));
        break;
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR:
    case WM_CTLCOLORSTATIC:
        mc->msg16 = 0x0019;
        mc->wp16 = H16((HGDIOBJ)wp);
        mc->lp16 = MAKELONG(LO16(lp), msg - WM_CTLCOLORMSGBOX);
        mc->kind = K_CTLCOLOR;
        break;
    case WM_ACTIVATE:
    case WM_CHARTOITEM:
    case WM_VKEYTOITEM:
        mc->wp16 = LO16(wp);
        mc->lp16 = MAKELONG(LO16(lp), HI16(wp));
        break;
    case WM_HSCROLL:
    case WM_VSCROLL:
        mc->wp16 = LO16(wp);
        mc->lp16 = MAKELONG(HI16(wp), LO16(lp));
        break;
    case WM_MENUSELECT:
    case WM_MENUCHAR:
        mc->wp16 = LO16(wp);
        mc->lp16 = MAKELONG(HI16(wp), HU16((HANDLE)lp));
        if (msg == WM_MENUSELECT && HI16(wp) == 0xFFFF && !lp)
            mc->lp16 = MAKELONG(0xFFFF, 0);
        break;
    case WM_PARENTNOTIFY:
        if (LO16(wp) == WM_CREATE || LO16(wp) == WM_DESTROY) {
            mc->wp16 = LO16(wp);
            mc->lp16 = MAKELONG(LO16(lp), HI16(wp));
        }
        break;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *s = (DRAWITEMSTRUCT *)lp;
        SEGPTR p = stack16_alloc(sizeof(DRAWITEMSTRUCT16));
        if (!s || !p)
            break;
        DRAWITEMSTRUCT16 *d = MapSL(p);
        d->CtlType = (u16)s->CtlType;
        d->CtlID = (u16)s->CtlID;
        d->itemID = (u16)s->itemID;
        d->itemAction = (u16)s->itemAction;
        d->itemState = (u16)s->itemState;
        d->hwndItem = HWND16(s->hwndItem);
        d->hDC = H16(s->hDC);
        rect32to16(&s->rcItem, &d->rcItem);
        d->itemData = (u32)s->itemData;
        mc->lp16 = p;
        break;
    }
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *s = (MEASUREITEMSTRUCT *)lp;
        SEGPTR p = stack16_alloc(sizeof(MEASUREITEMSTRUCT16));
        if (!s || !p)
            break;
        MEASUREITEMSTRUCT16 *d = MapSL(p);
        d->CtlType = (u16)s->CtlType;
        d->CtlID = (u16)s->CtlID;
        d->itemID = (u16)s->itemID;
        d->itemWidth = (u16)s->itemWidth;
        d->itemHeight = (u16)s->itemHeight;
        d->itemData = (u32)s->itemData;
        mc->lp16 = p;
        mc->kind = K_MEASURE;
        break;
    }
    case WM_DELETEITEM: {
        DELETEITEMSTRUCT *s = (DELETEITEMSTRUCT *)lp;
        SEGPTR p = stack16_alloc(sizeof(DELETEITEMSTRUCT16));
        if (!s || !p)
            break;
        DELETEITEMSTRUCT16 *d = MapSL(p);
        d->CtlType = (u16)s->CtlType;
        d->CtlID = (u16)s->CtlID;
        d->itemID = (u16)s->itemID;
        d->hwndItem = HWND16(s->hwndItem);
        d->itemData = (u32)s->itemData;
        mc->lp16 = p;
        break;
    }
    case WM_COMPAREITEM: {
        COMPAREITEMSTRUCT *s = (COMPAREITEMSTRUCT *)lp;
        SEGPTR p = stack16_alloc(sizeof(COMPAREITEMSTRUCT16));
        if (!s || !p)
            break;
        COMPAREITEMSTRUCT16 *d = MapSL(p);
        d->CtlType = (u16)s->CtlType;
        d->CtlID = (u16)s->CtlID;
        d->hwndItem = HWND16(s->hwndItem);
        d->itemID1 = (u16)s->itemID1;
        d->itemData1 = (u32)s->itemData1;
        d->itemID2 = (u16)s->itemID2;
        d->itemData2 = (u32)s->itemData2;
        mc->lp16 = p;
        break;
    }
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND:
    case WM_PRINTCLIENT:
        mc->wp16 = H16((HGDIOBJ)wp);
        break;
    case WM_PAINT:
        mc->wp16 = wp ? H16((HGDIOBJ)wp) : 0;
        break;
    case WM_NCPAINT:
        mc->wp16 = wp > 1 ? H16((HGDIOBJ)wp) : (u16)wp;
        break;
    case WM_SETFONT:
        mc->wp16 = H16((HGDIOBJ)wp);
        break;
    case WM_GETFONT:
        mc->kind = K_HFONT_RES;
        break;
    case WM_QUERYDRAGICON:
        mc->kind = K_HICON_RES;
        break;
    case WM_INITMENU:
    case WM_INITMENUPOPUP:
        mc->wp16 = HU16((HANDLE)wp);
        break;
    case WM_TIMER:
        mc->lp16 = lp ? proc16_of_thunk32((void *)lp) : 0;
        break;
    case WM_GETDLGCODE:
        if (lp) {
            SEGPTR p = stack16_alloc(sizeof(MSG16));
            if (p) {
                msg32to16_simple((MSG *)lp, MapSL(p));
                mc->lp16 = p;
            }
        }
        break;
    case WM_MDIGETACTIVE:
        mc->lp16 = 0;
        mc->kind = K_MDIGETACTIVE;
        break;
    case WM_NOTIFY:
    case WM_NOTIFYFORMAT:
    case WM_CONTEXTMENU:
    case WM_HELP:
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
    case WM_SETICON:
    case WM_GETICON:
    case WM_UNINITMENUPOPUP:
        /* Win32 only: the default procedure handles them */
        return false;
    }
    int kind = (msg >= 0xB0 && msg < 0x1B0) ? class_kind(hwnd) : CTL_NONE;
    if (kind != CTL_NONE) {
        u16 m16 = ctl32to16(kind, msg);
        if (m16 != msg) {
            mc->msg16 = m16;
            if (msg == EM_SETSEL)
                mc->lp16 = MAKELONG((u16)wp, (u16)lp);
            else if ((kind == CTL_LISTBOX && (msg == LB_ADDSTRING || msg == LB_INSERTSTRING ||
                                              msg == LB_FINDSTRING || msg == LB_SELECTSTRING)) ||
                     (kind == CTL_COMBO && (msg == CB_ADDSTRING || msg == CB_INSERTSTRING)) ||
                     (kind == CTL_EDIT && msg == EM_REPLACESEL)) {
                if (lb_has_strings(hwnd, kind) || kind == CTL_EDIT)
                    mc->lp16 = str16((const char *)lp);
            }
        }
    }
    return true;
}

LRESULT msg32_result_to32(struct msgconv *mc, u32 r16, WPARAM wp, LPARAM lp)
{
    switch (mc->kind) {
    case K_MINMAX: {
        MINMAXINFO16 *s = MapSL(mc->lp16);
        MINMAXINFO *d = (MINMAXINFO *)lp;
        POINT16 *sp = &s->ptReserved;
        POINT *dp = &d->ptReserved;
        for (int i = 0; i < 5; i++) {
            dp[i].x = sp[i].x;
            dp[i].y = sp[i].y;
        }
        return (s16)r16;
    }
    case K_WPOS: {
        WINDOWPOS16 *s = MapSL(mc->lp16);
        WINDOWPOS *d = (WINDOWPOS *)lp;
        d->x = s->x;
        d->y = s->y;
        d->cx = s->cx;
        d->cy = s->cy;
        d->flags = s->flags;
        return (s16)r16;
    }
    case K_NCCALC: {
        NCCALCSIZE_PARAMS16 *s = MapSL(mc->lp16);
        NCCALCSIZE_PARAMS *d = (NCCALCSIZE_PARAMS *)lp;
        for (int i = 0; i < 3; i++)
            rect16to32(&s->rgrc[i], &d->rgrc[i]);
        return (u16)r16;
    }
    case K_NCCALC_RECT:
        rect16to32(MapSL(mc->lp16), (RECT *)lp);
        return (u16)r16;
    case K_MEASURE: {
        MEASUREITEMSTRUCT16 *s = MapSL(mc->lp16);
        MEASUREITEMSTRUCT *d = (MEASUREITEMSTRUCT *)lp;
        d->itemWidth = s->itemWidth;
        d->itemHeight = s->itemHeight;
        return (s16)r16;
    }
    case K_MSG: {
        /* WM_GETTEXT */
        const char *s = MapSL(mc->lp16);
        if (s && lp && wp) {
            w16_strncpy((char *)lp, s, (int)wp);
            return (LRESULT)strlen((char *)lp);
        }
        return 0;
    }
    case K_CTLCOLOR:
    case K_HFONT_RES:
        return (LRESULT)H32((u16)r16);
    case K_HICON_RES:
        return (LRESULT)HU32((u16)r16);
    case K_MDIGETACTIVE:
        if (lp)
            *(BOOL *)lp = HI16(r16) != 0;
        return (LRESULT)HWND32(LO16(r16));
    }
    /* most results are a 16-bit value, a few (LRESULT-sized) are DX:AX */
    switch (mc->msg) {
    case WM_NCHITTEST:
    case WM_ERASEBKGND:
    case WM_QUERYOPEN:
    case WM_QUERYENDSESSION:
    case WM_NCACTIVATE:
    case WM_MOUSEACTIVATE:
    case WM_SETCURSOR:
    case WM_GETDLGCODE:
    case WM_GETTEXTLENGTH:
    case WM_CREATE:
    case WM_NCCREATE:
    case WM_MENUCHAR:
    case WM_VKEYTOITEM:
    case WM_CHARTOITEM:
    case WM_COMPAREITEM:
        return (s16)r16;
    }
    return (LRESULT)(s32)r16;
}

/* ------------------------------------------------------------------ calling 16-bit window procedures */
static int wndproc_depth;

LRESULT call_wndproc16(SEGPTR proc, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (task.dead)
        return DefWindowProcA(hwnd, msg, wp, lp);
    u16 save = cur_sp;
    struct msgconv mc;
    if (!msg32_to16(hwnd, msg, wp, lp, &mc)) {
        cur_sp = save;
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
    u16 args[5] = { HWND16(hwnd), mc.msg16, mc.wp16, HI16(mc.lp16), LO16(mc.lp16) };
    wndproc_depth++;
    u32 r = call16_proc(proc, args, 5);
    wndproc_depth--;
    LRESULT res = msg32_result_to32(&mc, r, wp, lp);
    cur_sp = save;
    return res;
}

/* 16-bit code sends/defaults a 16-bit message: how 0 SendMessage, 1
 * DefWindowProc, 2 CallWindowProc with 'proc', 3 DefDlgProc, 4 PostMessage,
 * 5 DefFrameProc/DefMDIChildProc handled by the caller */
static LRESULT send16_ex(HWND hwnd, u16 msg, u16 wp, u32 lp, int how, WNDPROC proc)
{
    struct msgconv mc;
    msg16_to32(hwnd, msg, wp, lp, &mc);
    LRESULT r = 0;
    switch (how) {
    case 0: r = SendMessageA(hwnd, mc.msg, mc.wp, mc.lp); break;
    case 1: r = DefWindowProcA(hwnd, mc.msg, mc.wp, mc.lp); break;
    case 2: r = CallWindowProcA(proc, hwnd, mc.msg, mc.wp, mc.lp); break;
    case 3: r = DefDlgProcA(hwnd, mc.msg, mc.wp, mc.lp); break;
    case 4: return PostMessageA(hwnd, mc.msg, mc.wp, mc.lp);
    }
    return msg16_result_to16(&mc, r);
}

LRESULT send16(HWND hwnd, u16 msg, u16 wp, u32 lp, int how) { return send16_ex(hwnd, msg, wp, lp, how, NULL); }

LRESULT callwndproc16(SEGPTR proc, HWND hwnd, u16 msg, u16 wp, u32 lp)
{
    WNDPROC p32 = wndproc32_of_thunk16(proc);
    if (p32)
        return send16_ex(hwnd, msg, wp, lp, 2, p32);
    if (!proc)
        return 0;
    /* a genuine 16-bit procedure: call it directly */
    u16 args[5] = { HWND16(hwnd), msg, wp, HI16(lp), LO16(lp) };
    return call16_proc(proc, args, 5);
}

/* 16-bit code called one of our 16-bit thunks of a 32-bit window procedure */
u32 thunk16_dispatch(struct ctx16 *c, u16 idx)
{
    if (idx >= nth16)
        return 0;
    u8 *a = c->args;
    u32 lp = *(u32 *)a;
    u16 wp = *(u16 *)(a + 4), msg = *(u16 *)(a + 6), hwnd = *(u16 *)(a + 8);
    WNDPROC p = th16s[idx].p;
    int kind = kind_of_proc(p);
    struct msgconv mc;
    msg16_to32(HWND32(hwnd), msg, wp, lp, &mc);
    if (kind != CTL_NONE && msg >= 0x400 && msg < 0x500 && mc.msg == msg)
        mc.msg = ctl16to32(kind, msg);
    LRESULT r = CallWindowProcA(p, HWND32(hwnd), mc.msg, mc.wp, mc.lp);
    return (u32)msg16_result_to16(&mc, r);
}

/* ------------------------------------------------------------------ 32-bit side of callbacks */
struct enumfont16 { LOGFONT16 lf; TEXTMETRIC16 tm; };
void logfont32to16(const LOGFONTA *s, LOGFONT16 *d);
void textmetric32to16(const TEXTMETRICA *s, TEXTMETRIC16 *d);

u32 __cdecl w16_callback32(u32 idx, u32 *args)
{
    if (idx >= (u32)ncbs)
        return 0;
    struct cb32 *cb = &cbs[idx];
    if (task.dead) {
        if (cb->type == CB_WNDPROC)
            return DefWindowProcA((HWND)args[0], args[1], args[2], args[3]);
        return 0;
    }
    switch (cb->type) {
    case CB_WNDPROC:
        return call_wndproc16(cb->proc, (HWND)args[0], args[1], args[2], args[3]);
    case CB_DLGPROC: {
        extern void dlg_fixup_icons(HWND h);
        if (args[1] == WM_INITDIALOG)
            dlg_fixup_icons((HWND)args[0]);
        u16 save = cur_sp;
        struct msgconv mc;
        HWND h = (HWND)args[0];
        if (!msg32_to16(h, args[1], args[2], args[3], &mc)) {
            cur_sp = save;
            return 0;
        }
        u16 a16[5] = { HWND16(h), mc.msg16, mc.wp16, HI16(mc.lp16), LO16(mc.lp16) };
        u32 r = call16_proc(cb->proc, a16, 5);
        u32 res;
        if (mc.kind == K_CTLCOLOR)
            res = (u32)H32((u16)r);
        else {
            msg32_result_to32(&mc, r, args[2], args[3]);
            res = (u16)r;
        }
        cur_sp = save;
        return res;
    }
    case CB_TIMERPROC: {
        u16 a16[5] = { HWND16(args[0]), (u16)args[1], (u16)args[2], HI16(args[3]), LO16(args[3]) };
        call16_proc(cb->proc, a16, 5);
        return 0;
    }
    case CB_ENUMWIN: {
        u16 a16[3] = { HWND16(args[0]), HI16(args[1]), LO16(args[1]) };
        return (u16)call16_proc(cb->proc, a16, 3);
    }
    case CB_ENUMPROPS: {
        u16 save = cur_sp;
        const char *s = (const char *)args[1];
        SEGPTR sp = IS_INTRES(s) ? (u32)s : str16(s);
        u16 a16[5] = { HWND16(args[0]), HI16(sp), LO16(sp), (u16)HU16((HANDLE)args[2]) };
        u32 r = call16_proc(cb->proc, a16, 4);
        cur_sp = save;
        return (u16)r;
    }
    case CB_HOOK: {
        u16 a16[4] = { (u16)args[0], (u16)args[1], HI16(args[2]), LO16(args[2]) };
        return call16_proc(cb->proc, a16, 4);
    }
    case CB_LINEDDA: {
        u16 a16[4] = { (u16)args[0], (u16)args[1], HI16(args[2]), LO16(args[2]) };
        call16_proc(cb->proc, a16, 4);
        return 0;
    }
    case CB_GRAYSTR: {
        u16 a16[4] = { H16((HGDIOBJ)args[0]), HI16(args[1]), LO16(args[1]), (u16)args[2] };
        return (u16)call16_proc(cb->proc, a16, 4);
    }
    case CB_ENUMOBJ: {
        /* the object is a LOGPEN or LOGBRUSH: pass a 16-bit copy */
        u16 save = cur_sp;
        SEGPTR p = stack16_alloc(16);
        if (p)
            memcpy(MapSL(p), (void *)args[0], 16);
        u16 a16[4] = { HI16(p), LO16(p), HI16(args[1]), LO16(args[1]) };
        u32 r = call16_proc(cb->proc, a16, 4);
        cur_sp = save;
        return (u16)r;
    }
    case CB_ENUMFONT: {
        u16 save = cur_sp;
        SEGPTR p = stack16_alloc(sizeof(struct enumfont16));
        if (!p)
            return 0;
        struct enumfont16 *e = MapSL(p);
        logfont32to16((LOGFONTA *)args[0], &e->lf);
        textmetric32to16((TEXTMETRICA *)args[1], &e->tm);
        SEGPTR plf = p, ptm = p + sizeof(LOGFONT16);
        u16 a16[8] = { HI16(plf), LO16(plf), HI16(ptm), LO16(ptm), (u16)args[2], HI16(args[3]), LO16(args[3]) };
        u32 r = call16_proc(cb->proc, a16, 7);
        cur_sp = save;
        return (s16)r;
    }
    case CB_ABORT: {
        u16 a16[2] = { H16((HGDIOBJ)args[0]), (u16)args[1] };
        return (u16)call16_proc(cb->proc, a16, 2);
    }
    case CB_TIMEEVENT:
    case CB_WAVE: {
        /* these arrive on a system thread: run them on the task's thread */
        extern void post_to_task(SEGPTR proc, int type, const u32 *args);
        post_to_task(cb->proc, cb->type, args);
        return 0;
    }
    }
    return 0;
}

/* ------------------------------------------------------------------ callbacks from other threads */
static HWND task_msg_wnd;
#define WM_W16_CALLBACK (WM_USER + 0x7F00)
struct pending_cb { SEGPTR proc; int type; u32 a[5]; };

static LRESULT CALLBACK host_wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_W16_CALLBACK) {
        struct pending_cb *p = (struct pending_cb *)lp;
        if (!task.dead) {
            u16 a16[8] = { (u16)p->a[0], (u16)p->a[1], HI16(p->a[2]), LO16(p->a[2]), HI16(p->a[3]), LO16(p->a[3]),
                           HI16(p->a[4]), LO16(p->a[4]) };
            call16_proc(p->proc, a16, 8);
        }
        HeapFree(GetProcessHeap(), 0, p);
        return 0;
    }
    return DefWindowProcA(h, m, wp, lp);
}

void host_window_init(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = host_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "Win16HostMsg";
    RegisterClassA(&wc);
    task_msg_wnd = CreateWindowExA(0, "Win16HostMsg", "", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
}

void post_to_task(SEGPTR proc, int type, const u32 *args)
{
    struct pending_cb *p = HeapAlloc(GetProcessHeap(), 0, sizeof *p);
    if (!p)
        return;
    p->proc = proc;
    p->type = type;
    for (int i = 0; i < 5; i++)
        p->a[i] = args[i];
    if (!task_msg_wnd || !PostMessageA(task_msg_wnd, WM_W16_CALLBACK, 0, (LPARAM)p))
        HeapFree(GetProcessHeap(), 0, p);
}

HWND host_msg_window(void) { return task_msg_wnd; }
