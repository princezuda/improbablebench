/* USER32 core: one-time system initialisation, process and thread
 * attach/detach, the USER atom table, system metrics, system colours and
 * SystemParametersInfo. */
#include "user.h"

HINSTANCE user_inst;
struct dispinfo *disp_info;     /* the kernel compositor's shared description of the screen */
static volatile LONG user_initialised;
BOOL user_system_ready;
HFONT font_gui_h, font_caption_h, font_small_h, font_fixed_h, font_menu_h;
HBRUSH sys_brushes[COLOR_GRADIENTINACTIVECAPTION + 1];
COLORREF sys_colors[COLOR_GRADIENTINACTIVECAPTION + 1];
int sys_metrics[SM_CMETRICS + 8];
DWORD dblclick_time = 500;
int dblclick_cx = 4, dblclick_cy = 4;
BOOL swap_buttons;
static RECT work_area;
static NONCLIENTMETRICSA ncm;
static int kb_delay = 1, kb_speed = 31, screen_saver_timeout = 900, beep_on = 1, drag_full = 1;
static char desk_wallpaper[MAX_PATH];
static int menu_show_delay = 400;

/* ------------------------------------------------------------------ helpers */
DWORD user_ticks(void) { return GetTickCount(); }

void user_log(const char *fmt, ...)
{
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    SYSCALL(SYS_DEBUG_PRINT, 5, (u32)buf);
}

BOOL is_intresource(LPCSTR p) { return ((ULONG_PTR)p >> 16) == 0; }

char *user_strdup(const char *s)
{
    if (!s)
        return NULL;
    return InfSharedStrdup(s);
}

int user_w2a_buf(LPCWSTR w, int n, char *out, int outn)
{
    if (!w) {
        if (outn)
            out[0] = 0;
        return 0;
    }
    if (n < 0) {
        n = 0;
        while (w[n])
            n++;
    }
    int k = WideCharToMultiByte(CP_ACP, 0, w, n, out, outn - 1, NULL, NULL);
    if (k < 0)
        k = 0;
    out[k] = 0;
    return k;
}

char *user_w2a(LPCWSTR w)
{
    if (!w)
        return NULL;
    int n = 0;
    while (w[n])
        n++;
    char *a = InfSharedAlloc(n * 2 + 1);
    if (a)
        user_w2a_buf(w, n, a, n * 2 + 1);
    return a;
}

void user_a2w(const char *a, LPWSTR w, int n)
{
    if (n <= 0)
        return;
    if (!a) {
        w[0] = 0;
        return;
    }
    int k = MultiByteToWideChar(CP_ACP, 0, a, -1, w, n);
    if (k <= 0)
        w[0] = 0;
    w[n - 1] = 0;
}

/* ------------------------------------------------------------------ atoms */
#define MAX_ATOMS 2048
static char *atom_names[MAX_ATOMS];
static WORD atom_refs[MAX_ATOMS];

static int atom_cmp(const char *a, const char *b) { return lstrcmpiA(a, b); }

ATOM user_find_atom(const char *s)
{
    if (is_intresource(s))
        return (ATOM)(ULONG_PTR)s;
    if (s[0] == '#') {
        int v = 0;
        for (const char *p = s + 1; *p >= '0' && *p <= '9'; p++)
            v = v * 10 + *p - '0';
        if (v > 0 && v < 0xC000)
            return (ATOM)v;
    }
    for (int i = 0; i < MAX_ATOMS; i++)
        if (atom_names[i] && !atom_cmp(atom_names[i], s))
            return (ATOM)(0xC000 + i);
    return 0;
}

ATOM user_add_atom(const char *s)
{
    ATOM a = user_find_atom(s);
    if (a) {
        if (a >= 0xC000)
            atom_refs[a - 0xC000]++;
        return a;
    }
    for (int i = 0; i < MAX_ATOMS; i++)
        if (!atom_names[i]) {
            atom_names[i] = user_strdup(s);
            atom_refs[i] = 1;
            return (ATOM)(0xC000 + i);
        }
    return 0;
}

int user_atom_name(ATOM a, char *buf, int n)
{
    if (n <= 0)
        return 0;
    if (a < 0xC000) {
        return rtl_snprintf(buf, n, "#%u", a);
    }
    int i = a - 0xC000;
    if (i >= MAX_ATOMS || !atom_names[i]) {
        buf[0] = 0;
        return 0;
    }
    lstrcpynA(buf, atom_names[i], n);
    return lstrlenA(buf);
}

UINT WINAPI RegisterWindowMessageA(LPCSTR s)
{
    if (!s || !*s) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    LOCK();
    ATOM a = user_add_atom(s);
    UNLOCK();
    return a;
}

UINT WINAPI RegisterWindowMessageW(LPCWSTR s)
{
    char b[256];
    user_w2a_buf(s, -1, b, sizeof b);
    return RegisterWindowMessageA(b);
}

UINT WINAPI RegisterClipboardFormatA(LPCSTR s) { return RegisterWindowMessageA(s); }
UINT WINAPI RegisterClipboardFormatW(LPCWSTR s) { return RegisterWindowMessageW(s); }

/* ------------------------------------------------------------------ colours */
static const COLORREF default_colors[COLOR_GRADIENTINACTIVECAPTION + 1] = {
    RGB(192, 192, 192),     /* SCROLLBAR */
    RGB(0, 128, 128),       /* BACKGROUND */
    RGB(0, 0, 128),         /* ACTIVECAPTION */
    RGB(128, 128, 128),     /* INACTIVECAPTION */
    RGB(192, 192, 192),     /* MENU */
    RGB(255, 255, 255),     /* WINDOW */
    RGB(0, 0, 0),           /* WINDOWFRAME */
    RGB(0, 0, 0),           /* MENUTEXT */
    RGB(0, 0, 0),           /* WINDOWTEXT */
    RGB(255, 255, 255),     /* CAPTIONTEXT */
    RGB(192, 192, 192),     /* ACTIVEBORDER */
    RGB(192, 192, 192),     /* INACTIVEBORDER */
    RGB(128, 128, 128),     /* APPWORKSPACE */
    RGB(0, 0, 128),         /* HIGHLIGHT */
    RGB(255, 255, 255),     /* HIGHLIGHTTEXT */
    RGB(192, 192, 192),     /* BTNFACE */
    RGB(128, 128, 128),     /* BTNSHADOW */
    RGB(128, 128, 128),     /* GRAYTEXT */
    RGB(0, 0, 0),           /* BTNTEXT */
    RGB(192, 192, 192),     /* INACTIVECAPTIONTEXT */
    RGB(255, 255, 255),     /* BTNHIGHLIGHT */
    RGB(0, 0, 0),           /* 3DDKSHADOW */
    RGB(223, 223, 223),     /* 3DLIGHT */
    RGB(0, 0, 0),           /* INFOTEXT */
    RGB(255, 255, 225),     /* INFOBK */
    RGB(192, 192, 192),     /* 25 */
    RGB(0, 0, 255),         /* HOTLIGHT */
    RGB(16, 132, 208),      /* GRADIENTACTIVECAPTION */
    RGB(181, 181, 181),     /* GRADIENTINACTIVECAPTION */
};

static DWORD WINAPI syscolor_for_gdi(int i)
{
    if (i < 0 || i > COLOR_GRADIENTINACTIVECAPTION)
        return 0;
    return sys_colors[i];
}

DWORD WINAPI GetSysColor(int i)
{
    if (i < 0 || i > COLOR_GRADIENTINACTIVECAPTION)
        return 0;
    return sys_colors[i];
}

HBRUSH WINAPI GetSysColorBrush(int i)
{
    if (i < 0 || i > COLOR_GRADIENTINACTIVECAPTION)
        return NULL;
    return sys_brushes[i];
}


static void apply_colors_changed(void)
{
    win_bump_vis();
    /* everything repaints */
    HWND d = GetDesktopWindow();
    RedrawWindow(d, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    SendNotifyMessageA(HWND_BROADCAST, WM_SYSCOLORCHANGE, 0, 0);
}

BOOL WINAPI SetSysColors(int n, const INT *idx, const COLORREF *vals)
{
    LOCK();
    for (int k = 0; k < n; k++)
        if (idx[k] >= 0 && idx[k] <= COLOR_GRADIENTINACTIVECAPTION)
            sys_colors[idx[k]] = vals[k] & 0xFFFFFF;
    UNLOCK();
    apply_colors_changed();
    return TRUE;
}

/* the skin loader replaces the whole colour set at once */
BOOL WINAPI InfSetColorScheme(const COLORREF *c, int n)
{
    LOCK();
    for (int i = 0; i < n && i <= COLOR_GRADIENTINACTIVECAPTION; i++)
        sys_colors[i] = c[i] & 0xFFFFFF;
    UNLOCK();
    apply_colors_changed();
    return TRUE;
}

/* ------------------------------------------------------------------ metrics */
static void metrics_init(void)
{
    SURF *s = InfScreenSurface();
    int W = s ? s->w : 800, H = s ? s->h : 600;
    int *m = sys_metrics;
    memset(sys_metrics, 0, sizeof sys_metrics);
    m[SM_CXSCREEN] = W;
    m[SM_CYSCREEN] = H;
    m[SM_CXVSCROLL] = 16;
    m[SM_CYHSCROLL] = 16;
    m[SM_CYCAPTION] = 19;
    m[SM_CXBORDER] = 1;
    m[SM_CYBORDER] = 1;
    m[SM_CXDLGFRAME] = 3;
    m[SM_CYDLGFRAME] = 3;
    m[SM_CYVTHUMB] = 16;
    m[SM_CXHTHUMB] = 16;
    m[SM_CXICON] = 32;
    m[SM_CYICON] = 32;
    m[SM_CXCURSOR] = 32;
    m[SM_CYCURSOR] = 32;
    m[SM_CYMENU] = 19;
    m[SM_CYKANJIWINDOW] = 0;
    m[SM_MOUSEPRESENT] = 1;
    m[SM_CYVSCROLL] = 16;
    m[SM_CXHSCROLL] = 16;
    m[SM_DEBUG] = 0;
    m[SM_SWAPBUTTON] = swap_buttons;
    m[SM_CXMIN] = 112;
    m[SM_CYMIN] = 27;
    m[SM_CXSIZE] = 18;
    m[SM_CYSIZE] = 18;
    m[SM_CXFRAME] = 4;
    m[SM_CYFRAME] = 4;
    m[SM_CXMINTRACK] = 112;
    m[SM_CYMINTRACK] = 27;
    m[SM_CXDOUBLECLK] = dblclick_cx;
    m[SM_CYDOUBLECLK] = dblclick_cy;
    m[SM_CXICONSPACING] = 75;
    m[SM_CYICONSPACING] = 75;
    m[SM_MENUDROPALIGNMENT] = 0;
    m[SM_PENWINDOWS] = 0;
    m[SM_DBCSENABLED] = 0;
    m[SM_CMOUSEBUTTONS] = 3;
    m[SM_SECURE] = 0;
    m[SM_CXEDGE] = 2;
    m[SM_CYEDGE] = 2;
    m[SM_CXMINSPACING] = 160;
    m[SM_CYMINSPACING] = 24;
    m[SM_CXSMICON] = 16;
    m[SM_CYSMICON] = 16;
    m[SM_CYSMCAPTION] = 15;
    m[SM_CXSMSIZE] = 13;
    m[SM_CYSMSIZE] = 13;
    m[SM_CXMENUSIZE] = 18;
    m[SM_CYMENUSIZE] = 18;
    m[SM_ARRANGE] = ARW_BOTTOMLEFT | ARW_RIGHT;
    m[SM_CXMINIMIZED] = 160;
    m[SM_CYMINIMIZED] = 24;
    m[SM_CXMAXTRACK] = W + 12;
    m[SM_CYMAXTRACK] = H + 12;
    m[SM_CXMAXIMIZED] = W + 8;
    m[SM_CYMAXIMIZED] = H - 28 + 8;
    m[SM_NETWORK] = 3;
    m[SM_CLEANBOOT] = 0;
    m[SM_CXDRAG] = 4;
    m[SM_CYDRAG] = 4;
    m[SM_SHOWSOUNDS] = 0;
    m[SM_CXMENUCHECK] = 13;
    m[SM_CYMENUCHECK] = 13;
    m[SM_SLOWMACHINE] = 0;
    m[SM_MIDEASTENABLED] = 0;
    m[SM_MOUSEWHEELPRESENT] = 1;
    m[SM_XVIRTUALSCREEN] = 0;
    m[SM_YVIRTUALSCREEN] = 0;
    m[SM_CXVIRTUALSCREEN] = W;
    m[SM_CYVIRTUALSCREEN] = H;
    m[SM_CMONITORS] = 1;
    m[SM_SAMEDISPLAYFORMAT] = 1;
    SetRect(&work_area, 0, 0, W, H - 28);
    m[SM_CXFULLSCREEN] = W;
    m[SM_CYFULLSCREEN] = H - 28 - m[SM_CYCAPTION];
}

int WINAPI GetSystemMetrics(int i)
{
    if (i < 0 || i >= SM_CMETRICS + 8)
        return 0;
    if (i == SM_SWAPBUTTON)
        return swap_buttons;
    return sys_metrics[i];
}

/* the display changed size: metrics follow, windows are told */
void WINAPI InfDisplayResized(void)
{
    InfDisplayChanged();
    LOCK();
    metrics_init();
    RECT r = { 0, 0, sys_metrics[SM_CXSCREEN], sys_metrics[SM_CYSCREEN] };
    if (desktop_wnd) {
        desktop_wnd->rw = r;
        desktop_wnd->rc = r;
    }
    win_bump_vis();
    UNLOCK();
    SendNotifyMessageA(HWND_BROADCAST, WM_DISPLAYCHANGE, InfScreenDepth(), MAKELPARAM(r.right, r.bottom));
    RedrawWindow(GetDesktopWindow(), NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

void WINAPI InfSetWorkArea(const RECT *r)
{
    LOCK();
    work_area = *r;
    sys_metrics[SM_CYFULLSCREEN] = rect_h(r) - sys_metrics[SM_CYCAPTION];
    sys_metrics[SM_CXFULLSCREEN] = rect_w(r);
    sys_metrics[SM_CXMAXIMIZED] = rect_w(r) + 8;
    sys_metrics[SM_CYMAXIMIZED] = rect_h(r) + 8;
    UNLOCK();
}

/* ------------------------------------------------------------------ fonts */
static HFONT make_font(const char *face, int h, int weight)
{
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = h;
    lf.lfWeight = weight;
    lstrcpyA(lf.lfFaceName, face);
    HFONT f = CreateFontIndirectA(&lf);
    InfGdiSetOwner(f, 0);
    return f;
}

static void fonts_setup(void)
{
    font_gui_h = make_font("MS Sans Serif", 13, 400);
    font_caption_h = make_font("MS Sans Serif", 13, 700);
    font_small_h = make_font("Small Fonts", 11, 400);
    font_fixed_h = make_font("Courier", 13, 400);
    font_menu_h = font_gui_h;
    memset(&ncm, 0, sizeof ncm);
    ncm.cbSize = sizeof ncm;
    ncm.iBorderWidth = 1;
    ncm.iScrollWidth = 16;
    ncm.iScrollHeight = 16;
    ncm.iCaptionWidth = 18;
    ncm.iCaptionHeight = 18;
    GetObjectA(font_caption_h, sizeof ncm.lfCaptionFont, &ncm.lfCaptionFont);
    ncm.iSmCaptionWidth = 13;
    ncm.iSmCaptionHeight = 13;
    GetObjectA(font_gui_h, sizeof ncm.lfSmCaptionFont, &ncm.lfSmCaptionFont);
    ncm.iMenuWidth = 18;
    ncm.iMenuHeight = 18;
    GetObjectA(font_menu_h, sizeof ncm.lfMenuFont, &ncm.lfMenuFont);
    GetObjectA(font_gui_h, sizeof ncm.lfStatusFont, &ncm.lfStatusFont);
    GetObjectA(font_gui_h, sizeof ncm.lfMessageFont, &ncm.lfMessageFont);
}

HFONT user_font(int which)
{
    switch (which) {
    case 1: return font_caption_h;
    case 2: return font_fixed_h;
    case 3: return font_small_h;
    }
    return font_gui_h;
}

static void lfa_to_w(const LOGFONTA *a, LOGFONTW *w)
{
    memcpy(w, a, offsetof(LOGFONTA, lfFaceName));
    user_a2w(a->lfFaceName, w->lfFaceName, LF_FACESIZE);
}

/* ------------------------------------------------------------------ SystemParametersInfo */
BOOL WINAPI SystemParametersInfoA(UINT act, UINT uparam, PVOID pv, UINT win_ini)
{
    BOOL ok = TRUE;
    switch (act) {
    case SPI_GETBEEP: *(BOOL *)pv = beep_on; break;
    case SPI_SETBEEP: beep_on = uparam; break;
    case SPI_GETMOUSE: {
        int *p = pv;
        p[0] = 6; p[1] = 10; p[2] = 1;
        break;
    }
    case SPI_SETMOUSE: break;
    case SPI_GETBORDER: *(int *)pv = 1; break;
    case SPI_SETBORDER: break;
    case SPI_GETKEYBOARDSPEED: *(DWORD *)pv = kb_speed; break;
    case SPI_SETKEYBOARDSPEED: kb_speed = uparam; break;
    case SPI_GETKEYBOARDDELAY: *(int *)pv = kb_delay; break;
    case SPI_SETKEYBOARDDELAY: kb_delay = uparam; break;
    case SPI_ICONHORIZONTALSPACING:
        if (pv) *(int *)pv = sys_metrics[SM_CXICONSPACING];
        else sys_metrics[SM_CXICONSPACING] = uparam;
        break;
    case SPI_ICONVERTICALSPACING:
        if (pv) *(int *)pv = sys_metrics[SM_CYICONSPACING];
        else sys_metrics[SM_CYICONSPACING] = uparam;
        break;
    case SPI_GETSCREENSAVETIMEOUT: *(int *)pv = screen_saver_timeout; break;
    case SPI_SETSCREENSAVETIMEOUT: screen_saver_timeout = uparam; break;
    case SPI_GETSCREENSAVEACTIVE: *(BOOL *)pv = FALSE; break;
    case SPI_SETSCREENSAVEACTIVE: break;
    case SPI_GETGRIDGRANULARITY: *(int *)pv = 0; break;
    case SPI_SETDESKWALLPAPER:
        lstrcpynA(desk_wallpaper, pv ? (const char *)pv : "", MAX_PATH);
        desktop_set_wallpaper(desk_wallpaper);
        break;
    case SPI_GETDESKWALLPAPER:
        lstrcpynA(pv, desk_wallpaper, uparam ? uparam : MAX_PATH);
        break;
    case SPI_SETDESKPATTERN: break;
    case SPI_GETKEYBOARDPREF: *(BOOL *)pv = FALSE; break;
    case SPI_GETSCREENREADER: *(BOOL *)pv = FALSE; break;
    case SPI_GETICONTITLEWRAP: *(BOOL *)pv = TRUE; break;
    case SPI_SETICONTITLEWRAP: break;
    case SPI_GETMENUDROPALIGNMENT: *(BOOL *)pv = FALSE; break;
    case SPI_SETDOUBLECLKWIDTH: dblclick_cx = uparam; sys_metrics[SM_CXDOUBLECLK] = uparam; break;
    case SPI_SETDOUBLECLKHEIGHT: dblclick_cy = uparam; sys_metrics[SM_CYDOUBLECLK] = uparam; break;
    case SPI_GETICONTITLELOGFONT:
        GetObjectA(font_gui_h, sizeof(LOGFONTA), pv);
        break;
    case SPI_SETDOUBLECLICKTIME: dblclick_time = uparam ? uparam : 500; break;
    case SPI_SETMOUSEBUTTONSWAP: swap_buttons = uparam; break;
    case SPI_SETICONTITLELOGFONT: break;
    case SPI_GETFASTTASKSWITCH: *(BOOL *)pv = TRUE; break;
    case SPI_SETDRAGFULLWINDOWS: drag_full = uparam; break;
    case SPI_GETDRAGFULLWINDOWS: *(BOOL *)pv = drag_full; break;
    case SPI_GETNONCLIENTMETRICS:
        if (!pv) return FALSE;
        memcpy(pv, &ncm, sizeof ncm);
        ((NONCLIENTMETRICSA *)pv)->cbSize = sizeof ncm;
        break;
    case SPI_SETNONCLIENTMETRICS: break;
    case SPI_GETMINIMIZEDMETRICS: {
        MINIMIZEDMETRICS *mm = pv;
        mm->iWidth = 160;
        mm->iHorzGap = 0;
        mm->iVertGap = 0;
        mm->iArrange = ARW_HIDE;
        break;
    }
    case SPI_SETMINIMIZEDMETRICS: break;
    case SPI_GETICONMETRICS: {
        ICONMETRICSA *im = pv;
        im->iHorzSpacing = 75;
        im->iVertSpacing = 75;
        im->iTitleWrap = 1;
        GetObjectA(font_gui_h, sizeof(LOGFONTA), &im->lfFont);
        break;
    }
    case SPI_SETICONMETRICS: break;
    case SPI_SETWORKAREA:
        if (pv) InfSetWorkArea(pv);
        break;
    case SPI_GETWORKAREA: *(RECT *)pv = work_area; break;
    case SPI_GETFILTERKEYS:
    case SPI_GETTOGGLEKEYS:
    case SPI_GETMOUSEKEYS:
    case SPI_GETSTICKYKEYS:
    case SPI_GETACCESSTIMEOUT:
    case SPI_GETSERIALKEYS:
    case SPI_GETSOUNDSENTRY:
        if (pv) {
            DWORD sz = *(DWORD *)pv;
            memset((char *)pv + 4, 0, sz > 4 && sz < 256 ? sz - 4 : 0);
        }
        break;
    case SPI_GETHIGHCONTRAST: {
        HIGHCONTRASTA *hc = pv;
        hc->dwFlags = 0;
        hc->lpszDefaultScheme = NULL;
        break;
    }
    case SPI_GETSHOWSOUNDS: *(BOOL *)pv = FALSE; break;
    case SPI_GETANIMATION: {
        ANIMATIONINFO *ai = pv;
        ai->iMinAnimate = 0;
        break;
    }
    case SPI_SETANIMATION: break;
    case SPI_GETFONTSMOOTHING: *(BOOL *)pv = FALSE; break;
    case SPI_SETFONTSMOOTHING: break;
    case SPI_GETLOWPOWERACTIVE:
    case SPI_GETPOWEROFFACTIVE:
        *(BOOL *)pv = FALSE;
        break;
    case SPI_GETLOWPOWERTIMEOUT:
    case SPI_GETPOWEROFFTIMEOUT:
        *(int *)pv = 0;
        break;
    case SPI_GETDEFAULTINPUTLANG: *(HKL *)pv = (HKL)0x04090409; break;
    case SPI_GETWINDOWSEXTENSION: return TRUE;
    case SPI_GETMOUSETRAILS: *(int *)pv = 0; break;
    case SPI_GETSNAPTODEFBUTTON: *(BOOL *)pv = FALSE; break;
    case SPI_GETMOUSEHOVERWIDTH: *(UINT *)pv = 4; break;
    case SPI_GETMOUSEHOVERHEIGHT: *(UINT *)pv = 4; break;
    case SPI_GETMOUSEHOVERTIME: *(UINT *)pv = 400; break;
    case SPI_GETWHEELSCROLLLINES: *(UINT *)pv = 3; break;
    case SPI_GETMENUSHOWDELAY: *(int *)pv = menu_show_delay; break;
    case SPI_SETMENUSHOWDELAY: menu_show_delay = uparam; break;
    case SPI_GETSCREENSAVERRUNNING: *(BOOL *)pv = FALSE; break;
    case SPI_GETMENUANIMATION:
    case SPI_GETCOMBOBOXANIMATION:
    case SPI_GETLISTBOXSMOOTHSCROLLING:
    case SPI_GETGRADIENTCAPTIONS:
    case SPI_GETKEYBOARDCUES:
    case SPI_GETHOTTRACKING:
    case SPI_GETMENUFADE:
    case SPI_GETSELECTIONFADE:
    case SPI_GETTOOLTIPANIMATION:
    case SPI_GETTOOLTIPFADE:
    case SPI_GETCURSORSHADOW:
    case SPI_GETUIEFFECTS:
    case SPI_GETACTIVEWINDOWTRACKING:
        if (pv) *(BOOL *)pv = act == SPI_GETKEYBOARDCUES;
        break;
    case SPI_GETFOREGROUNDLOCKTIMEOUT: *(DWORD *)pv = 0; break;
    case SPI_SETFOREGROUNDLOCKTIMEOUT: break;
    default:
        if (pv && act < 0x1000 && (act & 1) == 0)
            ;
        ok = FALSE;
        SetLastError(ERROR_INVALID_PARAMETER);
        user_log("SystemParametersInfo(%#x) not handled", act);
        break;
    }
    if (ok && (win_ini & SPIF_SENDCHANGE))
        SendNotifyMessageA(HWND_BROADCAST, WM_SETTINGCHANGE, act, 0);
    return ok;
}

BOOL WINAPI SystemParametersInfoW(UINT act, UINT uparam, PVOID pv, UINT win_ini)
{
    switch (act) {
    case SPI_GETNONCLIENTMETRICS: {
        NONCLIENTMETRICSW *w = pv;
        NONCLIENTMETRICSA a;
        a.cbSize = sizeof a;
        if (!SystemParametersInfoA(act, sizeof a, &a, 0))
            return FALSE;
        w->cbSize = sizeof *w;
        w->iBorderWidth = a.iBorderWidth;
        w->iScrollWidth = a.iScrollWidth;
        w->iScrollHeight = a.iScrollHeight;
        w->iCaptionWidth = a.iCaptionWidth;
        w->iCaptionHeight = a.iCaptionHeight;
        lfa_to_w(&a.lfCaptionFont, &w->lfCaptionFont);
        w->iSmCaptionWidth = a.iSmCaptionWidth;
        w->iSmCaptionHeight = a.iSmCaptionHeight;
        lfa_to_w(&a.lfSmCaptionFont, &w->lfSmCaptionFont);
        w->iMenuWidth = a.iMenuWidth;
        w->iMenuHeight = a.iMenuHeight;
        lfa_to_w(&a.lfMenuFont, &w->lfMenuFont);
        lfa_to_w(&a.lfStatusFont, &w->lfStatusFont);
        lfa_to_w(&a.lfMessageFont, &w->lfMessageFont);
        return TRUE;
    }
    case SPI_GETICONTITLELOGFONT: {
        LOGFONTA a;
        SystemParametersInfoA(act, sizeof a, &a, 0);
        lfa_to_w(&a, pv);
        return TRUE;
    }
    case SPI_GETICONMETRICS: {
        ICONMETRICSA a;
        a.cbSize = sizeof a;
        SystemParametersInfoA(act, sizeof a, &a, 0);
        ICONMETRICSW *w = pv;
        w->iHorzSpacing = a.iHorzSpacing;
        w->iVertSpacing = a.iVertSpacing;
        w->iTitleWrap = a.iTitleWrap;
        lfa_to_w(&a.lfFont, &w->lfFont);
        return TRUE;
    }
    case SPI_SETDESKWALLPAPER: {
        char b[MAX_PATH];
        user_w2a_buf(pv, -1, b, sizeof b);
        return SystemParametersInfoA(act, uparam, b, win_ini);
    }
    case SPI_GETDESKWALLPAPER: {
        char b[MAX_PATH];
        SystemParametersInfoA(act, sizeof b, b, 0);
        user_a2w(b, pv, uparam ? uparam : MAX_PATH);
        return TRUE;
    }
    case SPI_GETHIGHCONTRAST: {
        HIGHCONTRASTW *hc = pv;
        hc->dwFlags = 0;
        hc->lpszDefaultScheme = NULL;
        return TRUE;
    }
    }
    return SystemParametersInfoA(act, uparam, pv, win_ini);
}

/* ------------------------------------------------------------------ init */
static void system_init(void)
{
    InfUserLock();
    disp_info = (struct dispinfo *)SYSCALL0(SYS_DISPLAY_INFO);
    for (int i = 0; i <= COLOR_GRADIENTINACTIVECAPTION; i++) {
        sys_colors[i] = default_colors[i];
        sys_brushes[i] = InfCreateSysColorBrush(i);
    }
    InfSetSysColorFn(syscolor_for_gdi);
    metrics_init();
    fonts_setup();
    icons_init();
    controls_register();
    paint_init();
    InfUserUnlock();
}

void win_init_desktop(void);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        user_inst = inst;
        if (__sync_bool_compare_and_swap(&user_initialised, 0, 1)) {
            system_init();
            win_init_desktop();
            user_initialised = 2;
        } else {
            /* another process is initialising the shared state right now */
            for (int k = 0; k < 500 && user_initialised != 2; k++)
                Sleep(10);
        }
        if (!disp_info) {
            disp_info = (struct dispinfo *)SYSCALL0(SYS_DISPLAY_INFO);
        }
        break;
    case DLL_THREAD_DETACH:
        user_thread_detach();
        break;
    case DLL_PROCESS_DETACH:
        user_process_detach();
        break;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ misc system */
BOOL WINAPI InfUserSystemReady(void) { return user_system_ready; }

UINT WINAPI GetDoubleClickTime(void) { return dblclick_time; }
BOOL WINAPI SetDoubleClickTime(UINT t)
{
    dblclick_time = t ? t : 500;
    return TRUE;
}

BOOL WINAPI SwapMouseButton(BOOL f)
{
    BOOL o = swap_buttons;
    swap_buttons = f;
    return o;
}

UINT WINAPI GetKBCodePage(void) { return 437; }
