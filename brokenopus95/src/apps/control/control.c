/* Control Panel (CONTROL.EXE).
 *
 * Display (screen resolution through EnumDisplaySettings /
 * ChangeDisplaySettings with a keep-or-revert countdown, colour schemes
 * and a per-element colour editor, wallpaper), Mouse (double-click speed
 * with a test box, swap buttons), Date/Time (SetLocalTime), Sounds (event
 * to WAV mapping in HKCU\AppEvents, test play through WINMM's PlaySound)
 * System (processor, memory, version, and a door to Device Manager) and
 * Game Controllers (the joysticks, a live test page, calibration and the
 * keypad joystick switches).
 * Settings are also written to the usual HKCU\Control Panel keys so they
 * survive a restart.
 *
 * Command line: CONTROL.EXE [display|mouse|date|sounds|system|joystick [n]|devices]
 */
#include "../../win32/infimg/appkit/kit.h"
#include "../../win32/infimg/infimg.h"
#include "sys.h"

#define APP "Control Panel"
enum { ID_LIST = 10, CM_OPEN = 100, CM_EXIT, CM_ICONS, CM_LISTV, CM_DETAILS, CM_ABOUT };
enum { AP_DISPLAY, AP_MOUSE, AP_DATETIME, AP_SOUNDS, AP_SYSTEM, AP_GAMECTL, AP_DEVICES, AP_COUNT };
static const char *ap_names[AP_COUNT] = { "Display", "Mouse", "Date/Time", "Sounds", "System", "Game Controllers",
                                          "Device Manager" };
static const char *ap_desc[AP_COUNT] = { "Change the resolution, colours and wallpaper", "Double-click speed and buttons",
                                         "Set the date and time", "Assign sounds to system events",
                                         "Information about this computer", "Joysticks: test, calibrate, keypad joystick",
                                         "View the hardware and its resources" };
static const int ap_icon[AP_COUNT] = { KI_COMPUTER, KI_CONTROL, KI_CONTROL, KI_CONTROL, KI_COMPUTER, KI_DEVICE, KI_DEVICE };

BOOL WINAPI InfSetColorScheme(const COLORREF *c, int n);
void WINAPI InfSetWallpaperMode(int mode);

static HWND mainw, list;

static const kit_reg_api *R;

static void reg_set_str(const char *key, const char *name, const char *v)
{
    if (!R)
        return;
    HKEY h;
    DWORD disp;
    if (R->CreateKeyExA(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &h, &disp))
        return;
    R->SetValueExA(h, name, 0, REG_SZ, (const BYTE *)v, lstrlenA(v) + 1);
    R->CloseKey(h);
}

static BOOL reg_get_str(const char *key, const char *name, char *v, int n)
{
    v[0] = 0;
    if (!R)
        return FALSE;
    HKEY h;
    if (R->OpenKeyExA(HKEY_CURRENT_USER, key, 0, KEY_READ, &h))
        return FALSE;
    DWORD t, sz = n;
    LONG e = R->QueryValueExA(h, name, NULL, &t, (BYTE *)v, &sz);
    R->CloseKey(h);
    return !e && (t == REG_SZ || t == REG_EXPAND_SZ);
}

/* ------------------------------------------------------------------ Display */
typedef struct {
    const char *name;
    COLORREF desk, title, title2, inact, face, window, highlight, wtext, menu;
} scheme;
static const scheme schemes[] = {
    { "Infinity Standard", RGB(0, 128, 128), RGB(0, 0, 128), RGB(16, 132, 208), RGB(128, 128, 128), RGB(192, 192, 192),
      RGB(255, 255, 255), RGB(0, 0, 128), RGB(0, 0, 0), RGB(192, 192, 192) },
    { "Brick", RGB(128, 64, 64), RGB(128, 0, 0), RGB(192, 64, 64), RGB(128, 96, 96), RGB(194, 191, 165),
      RGB(255, 255, 255), RGB(128, 0, 0), RGB(0, 0, 0), RGB(194, 191, 165) },
    { "Desert", RGB(162, 141, 104), RGB(0, 128, 128), RGB(64, 160, 160), RGB(162, 141, 104), RGB(213, 204, 187),
      RGB(255, 251, 240), RGB(0, 128, 128), RGB(0, 0, 0), RGB(213, 204, 187) },
    { "Eggplant", RGB(88, 60, 88), RGB(64, 128, 128), RGB(96, 160, 160), RGB(88, 60, 88), RGB(144, 176, 168),
      RGB(255, 255, 255), RGB(88, 60, 88), RGB(0, 0, 0), RGB(144, 176, 168) },
    { "High Contrast Black", RGB(0, 0, 0), RGB(128, 0, 128), RGB(160, 0, 160), RGB(0, 128, 0), RGB(0, 0, 0),
      RGB(0, 0, 0), RGB(128, 0, 128), RGB(255, 255, 255), RGB(0, 0, 0) },
    { "Lilac", RGB(128, 128, 192), RGB(88, 60, 136), RGB(128, 96, 176), RGB(174, 168, 217), RGB(174, 168, 217),
      RGB(255, 255, 255), RGB(88, 60, 136), RGB(0, 0, 0), RGB(174, 168, 217) },
    { "Marine", RGB(0, 64, 64), RGB(0, 128, 128), RGB(32, 160, 160), RGB(136, 192, 184), RGB(136, 192, 184),
      RGB(255, 255, 255), RGB(0, 128, 128), RGB(0, 0, 0), RGB(136, 192, 184) },
    { "Plum", RGB(64, 0, 64), RGB(128, 64, 96), RGB(160, 96, 128), RGB(168, 152, 144), RGB(168, 152, 144),
      RGB(255, 255, 255), RGB(128, 64, 96), RGB(0, 0, 0), RGB(168, 152, 144) },
    { "Pumpkin", RGB(0, 0, 0), RGB(0, 0, 128), RGB(64, 64, 192), RGB(128, 128, 128), RGB(255, 192, 64),
      RGB(255, 255, 255), RGB(0, 0, 128), RGB(0, 0, 0), RGB(255, 192, 64) },
    { "Rainy Day", RGB(64, 96, 128), RGB(80, 96, 128), RGB(112, 128, 160), RGB(128, 144, 168), RGB(184, 192, 200),
      RGB(255, 255, 255), RGB(80, 96, 128), RGB(0, 0, 0), RGB(184, 192, 200) },
    { "Rose", RGB(128, 64, 96), RGB(128, 64, 96), RGB(176, 96, 128), RGB(192, 160, 168), RGB(207, 175, 183),
      RGB(255, 255, 255), RGB(128, 64, 96), RGB(0, 0, 0), RGB(207, 175, 183) },
    { "Slate", RGB(64, 96, 96), RGB(64, 96, 112), RGB(96, 128, 144), RGB(128, 144, 144), RGB(160, 176, 176),
      RGB(255, 255, 255), RGB(64, 96, 112), RGB(0, 0, 0), RGB(160, 176, 176) },
    { "Spruce", RGB(64, 96, 64), RGB(64, 96, 64), RGB(96, 144, 96), RGB(144, 176, 144), RGB(162, 200, 169),
      RGB(255, 255, 255), RGB(64, 96, 64), RGB(0, 0, 0), RGB(162, 200, 169) },
    { "Storm", RGB(0, 0, 64), RGB(128, 0, 128), RGB(176, 64, 176), RGB(128, 128, 128), RGB(192, 192, 192),
      RGB(255, 255, 255), RGB(128, 0, 128), RGB(0, 0, 0), RGB(192, 192, 192) },
    { "Wheat", RGB(128, 128, 0), RGB(128, 128, 0), RGB(176, 176, 64), RGB(208, 208, 192), RGB(216, 208, 168),
      RGB(255, 255, 240), RGB(128, 128, 0), RGB(0, 0, 0), RGB(216, 208, 168) },
};

static const struct {
    const char *name;
    int idx;
} elements[] = { { "Desktop", COLOR_DESKTOP }, { "Active Title Bar", COLOR_ACTIVECAPTION },
                 { "Active Title Text", COLOR_CAPTIONTEXT }, { "Inactive Title Bar", COLOR_INACTIVECAPTION },
                 { "Inactive Title Text", COLOR_INACTIVECAPTIONTEXT }, { "Window", COLOR_WINDOW },
                 { "Window Text", COLOR_WINDOWTEXT }, { "Menu", COLOR_MENU }, { "Menu Text", COLOR_MENUTEXT },
                 { "Selected Items", COLOR_HIGHLIGHT }, { "Selected Text", COLOR_HIGHLIGHTTEXT },
                 { "3D Objects", COLOR_BTNFACE }, { "3D Text", COLOR_BTNTEXT }, { "Application Background", COLOR_APPWORKSPACE },
                 { "Tool Tip", COLOR_INFOBK } };

#define NSYS (COLOR_GRADIENTINACTIVECAPTION + 1)
typedef struct {
    COLORREF col[NSYS];
    int mode_sel;
    DEVMODEA modes[64];
    int nmodes;
    char wall[MAX_PATH];
    int wall_mode;
    BOOL colors_changed;
} dispctx;

static COLORREF lighten(COLORREF c, int pct)
{
    return RGB(GetRValue(c) + (255 - GetRValue(c)) * pct / 100, GetGValue(c) + (255 - GetGValue(c)) * pct / 100,
               GetBValue(c) + (255 - GetBValue(c)) * pct / 100);
}
static COLORREF darken(COLORREF c, int pct)
{
    return RGB(GetRValue(c) * (100 - pct) / 100, GetGValue(c) * (100 - pct) / 100, GetBValue(c) * (100 - pct) / 100);
}

static void apply_scheme_to(dispctx *c, const scheme *s)
{
    COLORREF face = s->face;
    BOOL dark = GetRValue(face) + GetGValue(face) + GetBValue(face) < 200;
    c->col[COLOR_DESKTOP] = s->desk;
    c->col[COLOR_ACTIVECAPTION] = s->title;
    c->col[COLOR_GRADIENTACTIVECAPTION] = s->title2;
    c->col[COLOR_INACTIVECAPTION] = s->inact;
    c->col[COLOR_GRADIENTINACTIVECAPTION] = lighten(s->inact, 30);
    c->col[COLOR_CAPTIONTEXT] = RGB(255, 255, 255);
    c->col[COLOR_INACTIVECAPTIONTEXT] = dark ? RGB(0, 0, 0) : lighten(face, 40);
    c->col[COLOR_BTNFACE] = face;
    c->col[COLOR_MENU] = s->menu;
    c->col[COLOR_WINDOW] = s->window;
    c->col[COLOR_WINDOWTEXT] = s->wtext;
    c->col[COLOR_MENUTEXT] = dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
    c->col[COLOR_BTNTEXT] = dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
    c->col[COLOR_HIGHLIGHT] = s->highlight;
    c->col[COLOR_HIGHLIGHTTEXT] = RGB(255, 255, 255);
    c->col[COLOR_BTNSHADOW] = darken(face, 34);
    c->col[COLOR_BTNHIGHLIGHT] = lighten(face, 70);
    c->col[COLOR_3DDKSHADOW] = RGB(0, 0, 0);
    c->col[COLOR_3DLIGHT] = lighten(face, 20);
    c->col[COLOR_APPWORKSPACE] = darken(face, 34);
    c->col[COLOR_ACTIVEBORDER] = face;
    c->col[COLOR_INACTIVEBORDER] = face;
    c->col[COLOR_WINDOWFRAME] = RGB(0, 0, 0);
    c->col[COLOR_GRAYTEXT] = darken(face, 34);
    c->colors_changed = TRUE;
}

static void draw_preview(HWND w, dispctx *c)
{
    HDC dc = GetDC(w);
    RECT r;
    GetClientRect(w, &r);
    kit_fill(dc, &r, c->col[COLOR_DESKTOP]);
    RECT win = { 14, 10, r.right - 14, r.bottom - 10 };
    kit_fill(dc, &win, c->col[COLOR_BTNFACE]);
    DrawEdge(dc, &win, EDGE_RAISED, BF_RECT);
    RECT inact = { win.left + 3, win.top + 3, win.right - 3, win.top + 20 };
    kit_fill(dc, &inact, c->col[COLOR_INACTIVECAPTION]);
    HGDIOBJ of = SelectObject(dc, kit_font_bold);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c->col[COLOR_INACTIVECAPTIONTEXT]);
    RECT t = inact;
    t.left += 4;
    DrawTextA(dc, "Inactive Window", -1, &t, DT_VCENTER | DT_SINGLELINE);
    RECT act = { win.left + 3, win.top + 24, win.right - 3, win.top + 41 };
    kit_fill(dc, &act, c->col[COLOR_ACTIVECAPTION]);
    SetTextColor(dc, c->col[COLOR_CAPTIONTEXT]);
    t = act;
    t.left += 4;
    DrawTextA(dc, "Active Window", -1, &t, DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, kit_font);
    RECT menu = { win.left + 3, act.bottom, win.right - 3, act.bottom + 18 };
    kit_fill(dc, &menu, c->col[COLOR_MENU]);
    SetTextColor(dc, c->col[COLOR_MENUTEXT]);
    RECT mi = { menu.left + 6, menu.top, menu.left + 50, menu.bottom };
    DrawTextA(dc, "Normal", -1, &mi, DT_VCENTER | DT_SINGLELINE);
    RECT hl = { menu.left + 54, menu.top + 1, menu.left + 110, menu.bottom - 1 };
    kit_fill(dc, &hl, c->col[COLOR_HIGHLIGHT]);
    SetTextColor(dc, c->col[COLOR_HIGHLIGHTTEXT]);
    DrawTextA(dc, "Selected", -1, &hl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    RECT body = { win.left + 8, menu.bottom + 4, win.right - 8, win.bottom - 8 };
    kit_fill(dc, &body, c->col[COLOR_WINDOW]);
    DrawEdge(dc, &body, EDGE_SUNKEN, BF_RECT);
    SetTextColor(dc, c->col[COLOR_WINDOWTEXT]);
    RECT bt = { body.left + 6, body.top + 4, body.right, body.bottom };
    DrawTextA(dc, "Window Text", -1, &bt, DT_SINGLELINE);
    SelectObject(dc, of);
    ReleaseDC(w, dc);
}

enum { D_MODES = 101, D_SCHEME, D_PREVIEW, D_ELEMENT, D_COLOR, D_WALL, D_WALLMODE, D_BROWSE, D_APPLY };

static void fill_walls(HWND d, dispctx *c)
{
    HWND cb = GetDlgItem(d, D_WALL);
    SendMessageA(cb, CB_RESETCONTENT, 0, 0);
    SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM) "(None)");
    static const char *dirs[3] = { "C:\\INFINITY", "C:\\INFINITY\\WALLPAPR", "C:\\PICS" };
    static const char *pats[6] = { "*.bmp", "*.png", "*.jpg", "*.jpeg", "*.webp", "*.gif" };
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 6; k++) {
            char spec[MAX_PATH];
            kit_path_join(spec, sizeof spec, dirs[i], pats[k]);
            WIN32_FIND_DATAA fd;
            HANDLE f = FindFirstFileA(spec, &fd);
            if (f == INVALID_HANDLE_VALUE)
                continue;
            do {
                char p[MAX_PATH];
                kit_path_join(p, sizeof p, dirs[i], fd.cFileName);
                if (!kit_stricmp(fd.cFileName, "WALLPAPR.BMP"))
                    continue;
                SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)p);
            } while (FindNextFileA(f, &fd));
            FindClose(f);
        }
    if (c->wall[0]) {
        if (SendMessageA(cb, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)c->wall) < 0) {
            int i = (int)SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)c->wall);
            SendMessageA(cb, CB_SETCURSEL, i, 0);
        }
    } else
        SendMessageA(cb, CB_SETCURSEL, 0, 0);
}

/* keep-or-revert countdown after a mode change */
static INT_PTR keep_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    int *left = c;
    if (m == WM_INITDIALOG) {
        SetTimer(d, 1, 1000, NULL);
        return TRUE;
    }
    if (m == WM_TIMER) {
        if (--*left <= 0)
            kit_dlg_end(d, IDNO);
        char t[120];
        kit_fmt(t, sizeof t, "Do you want to keep this setting?\n\nReverting in %d seconds.", *left);
        kit_dlg_settext(d, 100, t);
        return TRUE;
    }
    return FALSE;
}

static void apply_display(HWND d, dispctx *c)
{
    /* resolution */
    int sel = (int)SendMessageA(GetDlgItem(d, D_MODES), CB_GETCURSEL, 0, 0);
    if (sel >= 0 && sel < c->nmodes) {
        DEVMODEA *dm = &c->modes[(int)SendMessageA(GetDlgItem(d, D_MODES), CB_GETITEMDATA, sel, 0)];
        int ow = GetSystemMetrics(SM_CXSCREEN), oh = GetSystemMetrics(SM_CYSCREEN);
        if ((int)dm->dmPelsWidth != ow || (int)dm->dmPelsHeight != oh) {
            LONG r = ChangeDisplaySettingsA(dm, 0);
            if (r != DISP_CHANGE_SUCCESSFUL) {
                char m[120];
                kit_fmt(m, sizeof m, "The display could not be changed to %u by %u (error %d).", dm->dmPelsWidth,
                        dm->dmPelsHeight, (int)r);
                kit_msgbox(d, m, "Display Properties", MB_OK | MB_ICONEXCLAMATION);
            } else {
                int left = 15;
                HWND k = kit_dlg_begin(NULL, "Monitor Settings", 280, 110);
                kit_dlg_item(k, "Static", "Do you want to keep this setting?\n\nReverting in 15 seconds.", WS_VISIBLE, 12,
                             12, 256, 50, 100);
                kit_dlg_item(k, "Button", "&Yes", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 110, 76, 75, 23, IDYES);
                kit_dlg_item(k, "Button", "&No", WS_VISIBLE | WS_TABSTOP, 193, 76, 75, 23, IDNO);
                if (kit_dlg_run(k, keep_proc, &left) != IDYES) {
                    DEVMODEA back;
                    memset(&back, 0, sizeof back);
                    back.dmSize = sizeof back;
                    back.dmPelsWidth = ow;
                    back.dmPelsHeight = oh;
                    back.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
                    ChangeDisplaySettingsA(&back, 0);
                } else {
                    char v[16];
                    kit_fmt(v, sizeof v, "%u", dm->dmPelsWidth);
                    reg_set_str("Control Panel\\Display", "Width", v);
                    kit_fmt(v, sizeof v, "%u", dm->dmPelsHeight);
                    reg_set_str("Control Panel\\Display", "Height", v);
                }
            }
        }
    }
    /* colours */
    if (c->colors_changed) {
        int idx[NSYS];
        for (int i = 0; i < NSYS; i++)
            idx[i] = i;
        SetSysColors(NSYS, idx, c->col);
        static const char *names[NSYS] = { "Scrollbar", "Background", "ActiveTitle", "InactiveTitle", "Menu", "Window",
                                           "WindowFrame", "MenuText", "WindowText", "TitleText", "ActiveBorder",
                                           "InactiveBorder", "AppWorkspace", "Hilight", "HilightText", "ButtonFace",
                                           "ButtonShadow", "GrayText", "ButtonText", "InactiveTitleText", "ButtonHilight",
                                           "ButtonDkShadow", "ButtonLight", "InfoText", "InfoWindow", "ButtonAlternateFace",
                                           "HotTrackingColor", "GradientActiveTitle", "GradientInactiveTitle" };
        for (int i = 0; i < NSYS; i++) {
            char v[24];
            kit_fmt(v, sizeof v, "%d %d %d", GetRValue(c->col[i]), GetGValue(c->col[i]), GetBValue(c->col[i]));
            reg_set_str("Control Panel\\Colors", names[i], v);
        }
        /* repaint everything */
        HWND o = NULL;
        while ((o = FindWindowExA(NULL, o, NULL, NULL)) != NULL)
            RedrawWindow(o, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        c->colors_changed = FALSE;
    }
    /* wallpaper */
    char w[MAX_PATH];
    int ws = (int)SendMessageA(GetDlgItem(d, D_WALL), CB_GETCURSEL, 0, 0);
    w[0] = 0;
    if (ws > 0)
        SendMessageA(GetDlgItem(d, D_WALL), CB_GETLBTEXT, ws, (LPARAM)w);
    int mode = (int)SendMessageA(GetDlgItem(d, D_WALLMODE), CB_GETCURSEL, 0, 0);
    if (mode < 0)
        mode = 0;
    char use[MAX_PATH];
    lstrcpynA(use, w, sizeof use);
    if (w[0] && kit_stricmp(kit_path_ext(w), ".bmp")) {
        /* the desktop draws bitmaps: convert other pictures once */
        int iw, ih;
        HBITMAP b = InfImageLoadA(w, &iw, &ih);
        lstrcpyA(use, "C:\\INFINITY\\WALLPAPR.BMP");
        if (!b || !InfImageSaveBmpA(b, use)) {
            kit_error(d, "Display Properties", "Cannot use %s as wallpaper.", w);
            use[0] = 0;
        }
        if (b)
            DeleteObject(b);
    }
    if (lstrcmpiA(w, c->wall) || mode != c->wall_mode) {
        SystemParametersInfoA(SPI_SETDESKWALLPAPER, 0, use, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
        InfSetWallpaperMode(mode);
        reg_set_str("Control Panel\\Desktop", "Wallpaper", use);
        reg_set_str("Control Panel\\Desktop", "WallpaperSource", w);
        reg_set_str("Control Panel\\Desktop", "TileWallpaper", mode == 1 ? "1" : "0");
        reg_set_str("Control Panel\\Desktop", "WallpaperStyle", mode == 2 ? "2" : "0");
        lstrcpynA(c->wall, w, sizeof c->wall);
        c->wall_mode = mode;
    }
    kit_log("display settings applied");
}

static INT_PTR display_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    dispctx *c = vc;
    switch (m) {
    case WM_INITDIALOG: {
        HWND cb = GetDlgItem(d, D_MODES);
        int cw = GetSystemMetrics(SM_CXSCREEN), ch = GetSystemMetrics(SM_CYSCREEN);
        for (DWORD i = 0; c->nmodes < 64; i++) {
            DEVMODEA dm;
            memset(&dm, 0, sizeof dm);
            dm.dmSize = sizeof dm;
            if (!EnumDisplaySettingsA(NULL, i, &dm))
                break;
            BOOL dup = FALSE;
            for (int k = 0; k < c->nmodes; k++)
                if (c->modes[k].dmPelsWidth == dm.dmPelsWidth && c->modes[k].dmPelsHeight == dm.dmPelsHeight)
                    dup = TRUE;
            if (dup)
                continue;
            c->modes[c->nmodes] = dm;
            char t[64];
            kit_fmt(t, sizeof t, "%u by %u pixels%s", dm.dmPelsWidth, dm.dmPelsHeight,
                    (int)dm.dmPelsWidth == cw && (int)dm.dmPelsHeight == ch ? "  (current)" : "");
            int ix = (int)SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)t);
            SendMessageA(cb, CB_SETITEMDATA, ix, c->nmodes);
            if ((int)dm.dmPelsWidth == cw && (int)dm.dmPelsHeight == ch)
                SendMessageA(cb, CB_SETCURSEL, ix, 0);
            c->nmodes++;
        }
        HWND sc = GetDlgItem(d, D_SCHEME);
        SendMessageA(sc, CB_ADDSTRING, 0, (LPARAM) "(current)");
        for (int i = 0; i < KIT_ARRAY(schemes); i++)
            SendMessageA(sc, CB_ADDSTRING, 0, (LPARAM)schemes[i].name);
        SendMessageA(sc, CB_SETCURSEL, 0, 0);
        HWND el = GetDlgItem(d, D_ELEMENT);
        for (int i = 0; i < KIT_ARRAY(elements); i++)
            SendMessageA(el, CB_ADDSTRING, 0, (LPARAM)elements[i].name);
        SendMessageA(el, CB_SETCURSEL, 0, 0);
        HWND wm = GetDlgItem(d, D_WALLMODE);
        SendMessageA(wm, CB_ADDSTRING, 0, (LPARAM) "Center");
        SendMessageA(wm, CB_ADDSTRING, 0, (LPARAM) "Tile");
        SendMessageA(wm, CB_ADDSTRING, 0, (LPARAM) "Stretch");
        SendMessageA(wm, CB_SETCURSEL, c->wall_mode, 0);
        fill_walls(d, c);
        SetTimer(d, 2, 50, NULL);
        return TRUE;
    }
    case WM_TIMER:
        if (w == 2) {
            KillTimer(d, 2);
            draw_preview(GetDlgItem(d, D_PREVIEW), c);
        }
        return TRUE;
    case WM_PAINT:
        SetTimer(d, 2, 30, NULL);
        return FALSE;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case D_SCHEME:
            if (HIWORD(w) == CBN_SELCHANGE) {
                int s = (int)SendMessageA(GetDlgItem(d, D_SCHEME), CB_GETCURSEL, 0, 0);
                if (s > 0) {
                    apply_scheme_to(c, &schemes[s - 1]);
                    draw_preview(GetDlgItem(d, D_PREVIEW), c);
                }
            }
            return TRUE;
        case D_COLOR: {
            int e = (int)SendMessageA(GetDlgItem(d, D_ELEMENT), CB_GETCURSEL, 0, 0);
            if (e < 0)
                return TRUE;
            int idx = elements[e].idx;
            char b[32];
            kit_fmt(b, sizeof b, "%d, %d, %d", GetRValue(c->col[idx]), GetGValue(c->col[idx]), GetBValue(c->col[idx]));
            if (kit_input(d, "Color", "Red, green, blue (0-255 each):", b, sizeof b)) {
                int v[3] = { 0 }, k = 0;
                for (char *p = b; *p && k < 3;) {
                    if (*p >= '0' && *p <= '9') {
                        int n = 0;
                        while (*p >= '0' && *p <= '9')
                            n = n * 10 + (*p++ - '0');
                        v[k++] = n > 255 ? 255 : n;
                    } else
                        p++;
                }
                if (k == 3) {
                    c->col[idx] = RGB(v[0], v[1], v[2]);
                    if (idx == COLOR_ACTIVECAPTION)
                        c->col[COLOR_GRADIENTACTIVECAPTION] = lighten(c->col[idx], 30);
                    if (idx == COLOR_INACTIVECAPTION)
                        c->col[COLOR_GRADIENTINACTIVECAPTION] = lighten(c->col[idx], 30);
                    if (idx == COLOR_BTNFACE) {
                        c->col[COLOR_BTNSHADOW] = darken(c->col[idx], 34);
                        c->col[COLOR_BTNHIGHLIGHT] = lighten(c->col[idx], 70);
                        c->col[COLOR_3DLIGHT] = lighten(c->col[idx], 20);
                    }
                    c->colors_changed = TRUE;
                    draw_preview(GetDlgItem(d, D_PREVIEW), c);
                } else
                    kit_msgbox(d, "Type three numbers separated by commas.", "Color", MB_OK | MB_ICONEXCLAMATION);
            }
            return TRUE;
        }
        case D_BROWSE: {
            char p[MAX_PATH] = "C:\\";
            if (kit_file_dialog(d, FALSE, "Browse", "Pictures|*.bmp;*.png;*.jpg;*.jpeg;*.webp;*.gif|All Files|*.*", NULL, p,
                                sizeof p)) {
                HWND cb = GetDlgItem(d, D_WALL);
                int i = (int)SendMessageA(cb, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)p);
                if (i < 0)
                    i = (int)SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)p);
                SendMessageA(cb, CB_SETCURSEL, i, 0);
            }
            return TRUE;
        }
        case D_APPLY:
            apply_display(d, c);
            return TRUE;
        case IDOK:
            apply_display(d, c);
            kit_dlg_end(d, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void display_applet(void)
{
    dispctx *c = kit_alloc(sizeof *c);
    for (int i = 0; i < NSYS; i++)
        c->col[i] = GetSysColor(i);
    SystemParametersInfoA(SPI_GETDESKWALLPAPER, sizeof c->wall, c->wall, 0);
    char src[MAX_PATH];
    if (reg_get_str("Control Panel\\Desktop", "WallpaperSource", src, sizeof src) && src[0])
        lstrcpynA(c->wall, src, sizeof c->wall);
    char t[8];
    if (reg_get_str("Control Panel\\Desktop", "TileWallpaper", t, sizeof t) && t[0] == '1')
        c->wall_mode = 1;
    if (reg_get_str("Control Panel\\Desktop", "WallpaperStyle", t, sizeof t) && t[0] == '2')
        c->wall_mode = 2;
    HWND d = kit_dlg_begin(mainw, "Display Properties", 400, 420);
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_BLACKFRAME, 100, 10, 200, 130, D_PREVIEW);
    kit_dlg_item(d, "Button", "Screen area", WS_VISIBLE | BS_GROUPBOX, 10, 150, 380, 50, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 20, 168, 220, 200, D_MODES);
    kit_dlg_item(d, "Button", "Colors", WS_VISIBLE | BS_GROUPBOX, 10, 206, 380, 90, 0);
    kit_dlg_item(d, "Static", "&Scheme:", WS_VISIBLE, 20, 228, 60, 16, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 90, 224, 200, 240, D_SCHEME);
    kit_dlg_item(d, "Static", "&Item:", WS_VISIBLE, 20, 262, 60, 16, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 90, 258, 200, 240, D_ELEMENT);
    kit_dlg_item(d, "Button", "C&olor...", WS_VISIBLE | WS_TABSTOP, 300, 257, 80, 23, D_COLOR);
    kit_dlg_item(d, "Button", "Wallpaper", WS_VISIBLE | BS_GROUPBOX, 10, 302, 380, 76, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 20, 320, 270, 200, D_WALL);
    kit_dlg_item(d, "Button", "&Browse...", WS_VISIBLE | WS_TABSTOP, 300, 319, 80, 23, D_BROWSE);
    kit_dlg_item(d, "Static", "&Display:", WS_VISIBLE, 20, 352, 60, 16, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 90, 348, 120, 100, D_WALLMODE);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 150, 388, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 232, 388, 75, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Apply", WS_VISIBLE | WS_TABSTOP, 314, 388, 75, 23, D_APPLY);
    kit_dlg_run(d, display_proc, c);
    kit_free(c);
}

/* ------------------------------------------------------------------ Mouse */
typedef struct {
    int speed;          /* ms */
    BOOL swap;
    BOOL test_on;
    DWORD last_click;
} mousectx;

enum { M_SPEED = 101, M_SWAP, M_TEST, M_SPEEDTXT, M_APPLY };

static void mouse_speed_text(HWND d, mousectx *c)
{
    char t[40];
    kit_fmt(t, sizeof t, "%d ms", c->speed);
    kit_dlg_settext(d, M_SPEEDTXT, t);
}

static void apply_mouse(mousectx *c)
{
    SetDoubleClickTime(c->speed);
    SwapMouseButton(c->swap);
    char v[16];
    kit_fmt(v, sizeof v, "%d", c->speed);
    reg_set_str("Control Panel\\Mouse", "DoubleClickSpeed", v);
    reg_set_str("Control Panel\\Mouse", "SwapMouseButtons", c->swap ? "1" : "0");
    kit_log("mouse: double-click %d ms, swap %d", c->speed, c->swap);
}

static INT_PTR mouse_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    mousectx *c = vc;
    switch (m) {
    case WM_INITDIALOG: {
        HWND sb = GetDlgItem(d, M_SPEED);
        SCROLLINFO si;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_RANGE | SIF_POS | SIF_PAGE;
        si.nMin = 100;
        si.nMax = 900 + 9;
        si.nPage = 10;
        si.nPos = 1000 - c->speed;
        SetScrollInfo(sb, SB_CTL, &si, TRUE);
        kit_dlg_check(d, M_SWAP, c->swap);
        mouse_speed_text(d, c);
        return TRUE;
    }
    case WM_HSCROLL: {
        HWND sb = GetDlgItem(d, M_SPEED);
        int pos = GetScrollPos(sb, SB_CTL);
        switch (LOWORD(w)) {
        case SB_LINELEFT: pos -= 20; break;
        case SB_LINERIGHT: pos += 20; break;
        case SB_PAGELEFT: pos -= 100; break;
        case SB_PAGERIGHT: pos += 100; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = (short)HIWORD(w); break;
        }
        if (pos < 100) pos = 100;
        if (pos > 900) pos = 900;
        SetScrollPos(sb, SB_CTL, pos, TRUE);
        c->speed = 1000 - pos;
        mouse_speed_text(d, c);
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case M_TEST: {
            /* our own timing so the test uses the setting being tried */
            DWORD now = GetTickCount();
            if (now - c->last_click <= (DWORD)c->speed) {
                c->test_on = !c->test_on;
                kit_dlg_settext(d, M_TEST, c->test_on ? "It worked!\n(double-click again)" : "Double-click\nhere to test");
                c->last_click = 0;
            } else
                c->last_click = now;
            return TRUE;
        }
        case M_SWAP:
            c->swap = kit_dlg_checked(d, M_SWAP);
            return TRUE;
        case M_APPLY:
            apply_mouse(c);
            return TRUE;
        case IDOK:
            apply_mouse(c);
            kit_dlg_end(d, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void mouse_applet(void)
{
    mousectx c;
    memset(&c, 0, sizeof c);
    c.speed = (int)GetDoubleClickTime();
    char t[8];
    c.swap = reg_get_str("Control Panel\\Mouse", "SwapMouseButtons", t, sizeof t) && t[0] == '1';
    HWND d = kit_dlg_begin(mainw, "Mouse Properties", 360, 250);
    kit_dlg_item(d, "Button", "Button configuration", WS_VISIBLE | BS_GROUPBOX, 10, 10, 340, 50, 0);
    kit_dlg_item(d, "Button", "&Left-handed (swap the left and right buttons)", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20,
                 30, 320, 18, M_SWAP);
    kit_dlg_item(d, "Button", "Double-click speed", WS_VISIBLE | BS_GROUPBOX, 10, 68, 340, 136, 0);
    kit_dlg_item(d, "Static", "Slow", WS_VISIBLE, 20, 92, 30, 16, 0);
    kit_dlg_item(d, "ScrollBar", "", WS_VISIBLE | WS_TABSTOP | SBS_HORZ, 56, 90, 200, 18, M_SPEED);
    kit_dlg_item(d, "Static", "Fast", WS_VISIBLE, 262, 92, 30, 16, 0);
    kit_dlg_item(d, "Static", "", WS_VISIBLE, 296, 92, 50, 16, M_SPEEDTXT);
    kit_dlg_item(d, "Button", "Double-click\nhere to test", WS_VISIBLE | BS_PUSHBUTTON | BS_MULTILINE, 110, 120, 140, 70, M_TEST);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 112, 216, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 194, 216, 75, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Apply", WS_VISIBLE | WS_TABSTOP, 276, 216, 75, 23, M_APPLY);
    kit_dlg_run(d, mouse_proc, &c);
}

/* ------------------------------------------------------------------ Date/Time */
enum { T_DAY = 101, T_MONTH, T_YEAR, T_HOUR, T_MIN, T_SEC, T_NOW, T_ZONE, T_APPLY };
static const char *month_names[12] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                       "September", "October", "November", "December" };

static BOOL read_time(HWND d, SYSTEMTIME *st)
{
    BOOL ok[5];
    memset(st, 0, sizeof *st);
    st->wDay = (WORD)kit_dlg_getint(d, T_DAY, &ok[0]);
    st->wMonth = (WORD)(SendMessageA(GetDlgItem(d, T_MONTH), CB_GETCURSEL, 0, 0) + 1);
    st->wYear = (WORD)kit_dlg_getint(d, T_YEAR, &ok[1]);
    st->wHour = (WORD)kit_dlg_getint(d, T_HOUR, &ok[2]);
    st->wMinute = (WORD)kit_dlg_getint(d, T_MIN, &ok[3]);
    st->wSecond = (WORD)kit_dlg_getint(d, T_SEC, &ok[4]);
    static const int mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    for (int i = 0; i < 5; i++)
        if (!ok[i])
            return FALSE;
    if (st->wMonth < 1 || st->wMonth > 12 || st->wYear < 1980 || st->wYear > 2099 || st->wDay < 1 ||
        st->wDay > mdays[st->wMonth - 1] || st->wHour > 23 || st->wMinute > 59 || st->wSecond > 59)
        return FALSE;
    if (st->wMonth == 2 && st->wDay == 29 && !((st->wYear % 4 == 0 && st->wYear % 100) || st->wYear % 400 == 0))
        return FALSE;
    return TRUE;
}

static BOOL apply_time(HWND d)
{
    SYSTEMTIME st;
    if (!read_time(d, &st)) {
        kit_msgbox(d, "The date or time is not valid.", "Date/Time Properties", MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    if (!SetLocalTime(&st)) {
        kit_error(d, "Date/Time Properties", "Cannot set the clock.");
        return FALSE;
    }
    kit_log("clock set to %04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return TRUE;
}

static void show_time(HWND d, const SYSTEMTIME *st)
{
    char b[16];
    kit_fmt(b, sizeof b, "%d", st->wDay);
    kit_dlg_settext(d, T_DAY, b);
    SendMessageA(GetDlgItem(d, T_MONTH), CB_SETCURSEL, st->wMonth - 1, 0);
    kit_fmt(b, sizeof b, "%d", st->wYear);
    kit_dlg_settext(d, T_YEAR, b);
    kit_fmt(b, sizeof b, "%02d", st->wHour);
    kit_dlg_settext(d, T_HOUR, b);
    kit_fmt(b, sizeof b, "%02d", st->wMinute);
    kit_dlg_settext(d, T_MIN, b);
    kit_fmt(b, sizeof b, "%02d", st->wSecond);
    kit_dlg_settext(d, T_SEC, b);
}

static INT_PTR time_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    BOOL *edited = c;
    switch (m) {
    case WM_INITDIALOG: {
        HWND mc = GetDlgItem(d, T_MONTH);
        for (int i = 0; i < 12; i++)
            SendMessageA(mc, CB_ADDSTRING, 0, (LPARAM)month_names[i]);
        SYSTEMTIME st;
        GetLocalTime(&st);
        show_time(d, &st);
        TIME_ZONE_INFORMATION tz;
        memset(&tz, 0, sizeof tz);
        DWORD r = GetTimeZoneInformation(&tz);
        char name[40];
        int k = 0;
        for (; k < 31 && tz.StandardName[k]; k++)
            name[k] = tz.StandardName[k] < 128 ? (char)tz.StandardName[k] : '?';
        name[k] = 0;
        char t[120];
        int bias = -(int)tz.Bias;
        kit_fmt(t, sizeof t, "Time zone: (GMT%c%02d:%02d) %s%s", bias < 0 ? '-' : '+', (bias < 0 ? -bias : bias) / 60,
                (bias < 0 ? -bias : bias) % 60, name[0] ? name : "Local time", r == TIME_ZONE_ID_INVALID ? "" : "");
        kit_dlg_settext(d, T_ZONE, t);
        SetTimer(d, 1, 1000, NULL);
        return TRUE;
    }
    case WM_TIMER:
        if (!*edited) {
            SYSTEMTIME st;
            GetLocalTime(&st);
            HWND f = GetFocus();
            if (f != GetDlgItem(d, T_DAY) && f != GetDlgItem(d, T_YEAR) && f != GetDlgItem(d, T_HOUR) &&
                f != GetDlgItem(d, T_MIN) && f != GetDlgItem(d, T_SEC))
                show_time(d, &st);
        }
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case T_DAY: case T_YEAR: case T_HOUR: case T_MIN: case T_SEC:
            if (HIWORD(w) == EN_CHANGE && GetFocus() == (HWND)l)
                *edited = TRUE;
            return TRUE;
        case T_MONTH:
            if (HIWORD(w) == CBN_SELCHANGE)
                *edited = TRUE;
            return TRUE;
        case T_NOW: {
            SYSTEMTIME st;
            GetLocalTime(&st);
            show_time(d, &st);
            *edited = FALSE;
            return TRUE;
        }
        case T_APPLY:
            if (apply_time(d))
                *edited = FALSE;
            return TRUE;
        case IDOK:
            if (!*edited || apply_time(d))
                kit_dlg_end(d, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void datetime_applet(void)
{
    BOOL edited = FALSE;
    HWND d = kit_dlg_begin(mainw, "Date/Time Properties", 340, 190);
    kit_dlg_item(d, "Button", "Date", WS_VISIBLE | BS_GROUPBOX, 10, 10, 320, 50, 0);
    kit_dlg_item(d, "ComboBox", "", WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 20, 28, 120, 200, T_MONTH);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_NUMBER, 148, 28, 40, 22, T_DAY);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_NUMBER, 196, 28, 60, 22, T_YEAR);
    kit_dlg_item(d, "Button", "Time", WS_VISIBLE | BS_GROUPBOX, 10, 66, 320, 50, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_NUMBER, 20, 84, 36, 22, T_HOUR);
    kit_dlg_item(d, "Static", ":", WS_VISIBLE | SS_CENTER, 56, 88, 10, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_NUMBER, 66, 84, 36, 22, T_MIN);
    kit_dlg_item(d, "Static", ":", WS_VISIBLE | SS_CENTER, 102, 88, 10, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_NUMBER, 112, 84, 36, 22, T_SEC);
    kit_dlg_item(d, "Static", "(24-hour clock)", WS_VISIBLE, 160, 88, 110, 16, 0);
    kit_dlg_item(d, "Button", "&Now", WS_VISIBLE | WS_TABSTOP, 262, 84, 60, 22, T_NOW);
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_NOPREFIX, 10, 126, 320, 16, T_ZONE);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 92, 156, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 174, 156, 75, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Apply", WS_VISIBLE | WS_TABSTOP, 256, 156, 75, 23, T_APPLY);
    kit_dlg_run(d, time_proc, &edited);
}

/* ------------------------------------------------------------------ Sounds */
static const struct {
    const char *key, *label;
} events[] = { { ".Default", "Default sound" }, { "SystemAsterisk", "Asterisk" }, { "SystemExclamation", "Exclamation" },
               { "SystemHand", "Critical Stop" }, { "SystemQuestion", "Question" }, { "SystemStart", "Start Infinity 95" },
               { "SystemExit", "Exit Infinity 95" }, { "Open", "Open program" }, { "Close", "Close program" },
               { "Minimize", "Minimize" }, { "Maximize", "Maximize" }, { "RestoreUp", "Restore Up" },
               { "RestoreDown", "Restore Down" }, { "MenuPopup", "Menu popup" }, { "MenuCommand", "Menu command" },
               { "EmptyRecycleBin", "Empty Recycle Bin" } };
#define NEV KIT_ARRAY(events)

typedef struct {
    char file[NEV][MAX_PATH];
    BOOL changed;
} soundctx;

enum { S_LIST = 101, S_FILE, S_BROWSE, S_TEST, S_APPLY };
static BOOL(WINAPI *pPlaySound)(LPCSTR, HMODULE, DWORD);

static void ev_key(int i, char *k, int n) { kit_fmt(k, n, "AppEvents\\Schemes\\Apps\\.Default\\%s\\.Current", events[i].key); }

static void sounds_select(HWND d, soundctx *c)
{
    int i = (int)SendMessageA(GetDlgItem(d, S_LIST), LB_GETCURSEL, 0, 0);
    kit_dlg_settext(d, S_FILE, i >= 0 ? c->file[i] : "");
    EnableWindow(GetDlgItem(d, S_TEST), i >= 0 && c->file[i][0] && pPlaySound);
}

static void refill_sound_list(HWND d, soundctx *c)
{
    HWND lb = GetDlgItem(d, S_LIST);
    int sel = (int)SendMessageA(lb, LB_GETCURSEL, 0, 0);
    SendMessageA(lb, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < NEV; i++) {
        char t[MAX_PATH + 64];
        kit_fmt(t, sizeof t, "%s%s\t%s", c->file[i][0] ? "\x95 " : "   ", events[i].label, kit_path_name(c->file[i]));
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
    }
    SendMessageA(lb, LB_SETCURSEL, sel >= 0 ? sel : 0, 0);
}

static void apply_sounds(soundctx *c)
{
    for (int i = 0; i < NEV; i++) {
        char k[160];
        ev_key(i, k, sizeof k);
        reg_set_str(k, "", c->file[i]);
    }
    c->changed = FALSE;
}

static INT_PTR sounds_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    soundctx *c = vc;
    switch (m) {
    case WM_INITDIALOG: {
        int tabs[1] = { 110 };
        SendMessageA(GetDlgItem(d, S_LIST), LB_SETTABSTOPS, 1, (LPARAM)tabs);
        refill_sound_list(d, c);
        sounds_select(d, c);
        if (!R)
            kit_dlg_settext(d, 99, "The registry is not available: changes will not be kept.");
        else if (!pPlaySound)
            kit_dlg_settext(d, 99, "WINMM.DLL is not installed: sounds cannot be tested.");
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case S_LIST:
            if (HIWORD(w) == LBN_SELCHANGE)
                sounds_select(d, c);
            return TRUE;
        case S_FILE:
            if (HIWORD(w) == EN_CHANGE && GetFocus() == (HWND)l) {
                int i = (int)SendMessageA(GetDlgItem(d, S_LIST), LB_GETCURSEL, 0, 0);
                if (i >= 0) {
                    kit_dlg_gettext(d, S_FILE, c->file[i], MAX_PATH);
                    c->changed = TRUE;
                }
            }
            if (HIWORD(w) == EN_KILLFOCUS)
                refill_sound_list(d, c);
            return TRUE;
        case S_BROWSE: {
            int i = (int)SendMessageA(GetDlgItem(d, S_LIST), LB_GETCURSEL, 0, 0);
            if (i < 0)
                return TRUE;
            char p[MAX_PATH];
            lstrcpynA(p, c->file[i][0] ? c->file[i] : "C:\\INFINITY\\MEDIA", sizeof p);
            if (!kit_is_dir(p) && !c->file[i][0])
                lstrcpyA(p, "C:\\");
            if (kit_file_dialog(d, FALSE, "Browse for Sound", "Sounds (*.wav)|*.wav|All Files (*.*)|*.*", "wav", p, sizeof p)) {
                lstrcpynA(c->file[i], p, MAX_PATH);
                c->changed = TRUE;
                refill_sound_list(d, c);
                sounds_select(d, c);
            }
            return TRUE;
        }
        case S_TEST: {
            int i = (int)SendMessageA(GetDlgItem(d, S_LIST), LB_GETCURSEL, 0, 0);
            if (i >= 0 && c->file[i][0] && pPlaySound) {
                if (!pPlaySound(c->file[i], NULL, 0x00020000 /* SND_FILENAME */ | 0x0001 /* SND_ASYNC */))
                    kit_msgbox(d, "The sound could not be played.", "Sounds Properties", MB_OK | MB_ICONEXCLAMATION);
            }
            return TRUE;
        }
        case S_APPLY:
            apply_sounds(c);
            return TRUE;
        case IDOK:
            apply_sounds(c);
            kit_dlg_end(d, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void sounds_applet(void)
{
    static int tried;
    if (!tried) {
        tried = 1;
        HMODULE w = LoadLibraryA("WINMM.DLL");
        if (w)
            pPlaySound = (void *)GetProcAddress(w, "PlaySoundA");
    }
    soundctx *c = kit_alloc(sizeof *c);
    for (int i = 0; i < NEV; i++) {
        char k[160];
        ev_key(i, k, sizeof k);
        reg_get_str(k, "", c->file[i], MAX_PATH);
    }
    HWND d = kit_dlg_begin(mainw, "Sounds Properties", 400, 330);
    kit_dlg_item(d, "Static", "&Events:", WS_VISIBLE, 10, 10, 200, 16, 0);
    kit_dlg_item(d, "ListBox", "", WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_USETABSTOPS | LBS_NOINTEGRALHEIGHT,
                 10, 28, 380, 190, S_LIST);
    kit_dlg_item(d, "Static", "&Name:", WS_VISIBLE, 10, 232, 50, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL, 60, 228, 190, 22, S_FILE);
    kit_dlg_item(d, "Button", "&Browse...", WS_VISIBLE | WS_TABSTOP, 256, 227, 70, 23, S_BROWSE);
    kit_dlg_item(d, "Button", "&Test", WS_VISIBLE | WS_TABSTOP, 332, 227, 58, 23, S_TEST);
    kit_dlg_item(d, "Static", "", WS_VISIBLE, 10, 262, 380, 16, 99);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 150, 296, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 232, 296, 75, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Apply", WS_VISIBLE | WS_TABSTOP, 314, 296, 75, 23, S_APPLY);
    kit_dlg_run(d, sounds_proc, c);
    kit_free(c);
}

/* ------------------------------------------------------------------ Game Controllers */
/* The kernel's controllers (SYS_JOY_*): a list with each one's status, the
 * keypad joystick switches, and per controller a test page with the live
 * axes, buttons and hat, plus a calibration that records the stick's real
 * limits and centre (saved by the kernel under JOY_REG_SUBKEY\Calibration). */
enum { G_LIST = 101, G_PROPS, G_REFRESH, G_KEYPAD, G_PASS, G_APPLY,
       J_VIEW = 201, J_READOUT, J_STATUS, J_CAL, J_RESET, J_CALTEXT };

static BOOL joy_info(int slot, struct inf_joyinfo *ji)
{
    memset(ji, 0, sizeof *ji);
    ji->size = sizeof *ji;
    return !SYSERR(SYSCALL(SYS_JOY_INFO, (u32)slot, (u32)ji));
}

static BOOL joy_state(int slot, struct inf_joystate *st)
{
    memset(st, 0, sizeof *st);
    st->size = sizeof *st;
    return !SYSERR(SYSCALL(SYS_JOY_STATE, (u32)slot, (u32)st));
}

/* the live picture: X/Y in a square, the other axes as bars, buttons, hat */
static LRESULT CALLBACK joyview_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND)
        return 1;
    if (m != WM_PAINT)
        return DefWindowProcA(h, m, w, l);
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bm = CreateCompatibleBitmap(wdc, rc.right, rc.bottom), obm = SelectObject(dc, bm);
    FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));
    SelectObject(dc, kit_font);
    SetBkMode(dc, TRANSPARENT);
    int slot = (int)GetWindowLongA(h, GWL_USERDATA);
    struct inf_joyinfo ji;
    struct inf_joystate st;
    joy_info(slot, &ji);
    BOOL on = joy_state(slot, &st);
    HBRUSH white = GetStockObject(WHITE_BRUSH), dark = CreateSolidBrush(RGB(0, 0, 128));
    HPEN grey = CreatePen(PS_SOLID, 1, RGB(128, 128, 128)), opn = SelectObject(dc, grey);
    /* X / Y */
    int side = rc.bottom - 40 < 150 ? rc.bottom - 40 : 150;
    RECT sq = { 10, 10, 10 + side, 10 + side };
    FillRect(dc, &sq, white);
    FrameRect(dc, &sq, GetStockObject(BLACK_BRUSH));
    MoveToEx(dc, (sq.left + sq.right) / 2, sq.top + 1, NULL);
    LineTo(dc, (sq.left + sq.right) / 2, sq.bottom - 1);
    MoveToEx(dc, sq.left + 1, (sq.top + sq.bottom) / 2, NULL);
    LineTo(dc, sq.right - 1, (sq.top + sq.bottom) / 2);
    if (on) {
        int px = sq.left + 3 + (int)((st.axes[0] * (DWORD)(side - 7)) / 65535);
        int py = sq.top + 3 + (int)((st.axes[1] * (DWORD)(side - 7)) / 65535);
        RECT dot = { px - 3, py - 3, px + 4, py + 4 };
        FillRect(dc, &dot, dark);
    }
    TextOutA(dc, sq.left, sq.bottom + 4, "X / Y", 5);
    /* the other axes */
    static const char *an[6] = { "X", "Y", "Z", "R", "U", "V" };
    int bx = sq.right + 20;
    for (int a = 2; a < JOY_MAX_AXES; a++) {
        if (!(ji.axes & (1u << a)))
            continue;
        RECT bar = { bx, 10, bx + 16, 10 + side };
        FillRect(dc, &bar, white);
        FrameRect(dc, &bar, GetStockObject(BLACK_BRUSH));
        if (on) {
            int top = bar.bottom - 2 - (int)((st.axes[a] * (DWORD)(side - 4)) / 65535);
            RECT fill = { bar.left + 2, top, bar.right - 2, bar.bottom - 2 };
            FillRect(dc, &fill, dark);
        }
        TextOutA(dc, bx + 4, bar.bottom + 4, an[a], 1);
        bx += 30;
    }
    /* hat */
    if (ji.flags & JOYI_POV) {
        int cx = bx + 30, cy = 10 + side / 2;
        Ellipse(dc, cx - 24, cy - 24, cx + 25, cy + 25);
        if (on && st.pov != 0xFFFF) {
            /* 8 directions are enough for a picture */
            static const int dx[8] = { 0, 1, 1, 1, 0, -1, -1, -1 }, dy[8] = { -1, -1, 0, 1, 1, 1, 0, -1 };
            int k = (int)((st.pov + 2250) / 4500) % 8;
            RECT d = { cx + dx[k] * 16 - 4, cy + dy[k] * 16 - 4, cx + dx[k] * 16 + 5, cy + dy[k] * 16 + 5 };
            FillRect(dc, &d, dark);
        }
        TextOutA(dc, cx - 10, cy + 28, "Hat", 3);
        bx += 70;
    }
    /* buttons */
    int n = ji.nbuttons > 16 ? 16 : (int)ji.nbuttons;
    int x0 = bx + 20, y0 = 14;
    for (int b = 0; b < n; b++) {
        int x = x0 + (b % 4) * 34, y = y0 + (b / 4) * 34;
        BOOL down = on && ((st.buttons >> b) & 1);
        HBRUSH ob = SelectObject(dc, down ? dark : white);
        Ellipse(dc, x, y, x + 26, y + 26);
        SelectObject(dc, ob);
        char t[4];
        kit_fmt(t, sizeof t, "%d", b + 1);
        SetTextColor(dc, down ? RGB(255, 255, 255) : RGB(0, 0, 0));
        TextOutA(dc, x + (b >= 9 ? 6 : 10), y + 6, t, lstrlenA(t));
        SetTextColor(dc, RGB(0, 0, 0));
    }
    if (n)
        TextOutA(dc, x0, y0 + ((n + 3) / 4) * 34, "Buttons", 7);
    if (!on) {
        SetTextColor(dc, RGB(128, 0, 0));
        TextOutA(dc, sq.left + 8, sq.top + side / 2 - 20, "Not connected", 13);
    }
    SelectObject(dc, opn);
    DeleteObject(grey);
    DeleteObject(dark);
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
    EndPaint(h, &ps);
    return 0;
}

typedef struct {
    int slot;
    int cal_step;                   /* 0 idle, 1 collecting the limits, 2 waiting for the centre */
    int lo[JOY_MAX_AXES], hi[JOY_MAX_AXES];
    struct inf_joyinfo ji;
} joyprops;

static void joyprops_readout(HWND d, joyprops *c)
{
    struct inf_joystate st;
    char t[200];
    if (!joy_state(c->slot, &st)) {
        kit_dlg_settext(d, J_READOUT, "The controller is not connected.");
        return;
    }
    static const char *an[6] = { "X", "Y", "Z", "R", "U", "V" };
    int n = 0;
    t[0] = 0;
    for (int a = 0; a < JOY_MAX_AXES; a++)
        if (c->ji.axes & (1u << a)) {
            kit_fmt(t + n, sizeof t - n, "%s %u   ", an[a], st.axes[a]);
            n = lstrlenA(t);
            if (c->cal_step == 1) {
                if ((int)st.raw[a] < c->lo[a])
                    c->lo[a] = (int)st.raw[a];
                if ((int)st.raw[a] > c->hi[a])
                    c->hi[a] = (int)st.raw[a];
            }
        }
    kit_fmt(t + n, sizeof t - n, "Buttons %x", st.buttons);
    if (c->ji.flags & JOYI_POV) {
        n = lstrlenA(t);
        if (st.pov == 0xFFFF)
            kit_fmt(t + n, sizeof t - n, "   Hat centred");
        else
            kit_fmt(t + n, sizeof t - n, "   Hat %u.%02u", st.pov / 100, st.pov % 100);
    }
    kit_dlg_settext(d, J_READOUT, t);
}

static void joyprops_calibrate(HWND d, joyprops *c)
{
    if (c->cal_step == 0) {
        for (int a = 0; a < JOY_MAX_AXES; a++) {
            c->lo[a] = 0x7FFFFFFF;
            c->hi[a] = -0x7FFFFFFF;
        }
        c->cal_step = 1;
        kit_dlg_settext(d, J_CALTEXT, "Move the stick (and the throttle and rudder) to all their limits, then click Next.");
        kit_dlg_settext(d, J_CAL, "&Next");
        return;
    }
    if (c->cal_step == 1) {
        c->cal_step = 2;
        kit_dlg_settext(d, J_CALTEXT, "Let go of the stick so it is centred, then click Finish.");
        kit_dlg_settext(d, J_CAL, "&Finish");
        return;
    }
    struct inf_joystate st;
    struct inf_joycal cal, range;
    memset(&range, 0, sizeof range);
    SYSCALL(SYS_JOY_CONTROL, JOYC_RANGE, (u32)c->slot, (u32)&range);
    cal = range;
    BOOL have = joy_state(c->slot, &st);
    for (int a = 0; a < JOY_MAX_AXES; a++) {
        if (!(c->ji.axes & (1u << a)) || c->hi[a] <= c->lo[a])
            continue;           /* never moved: keep the device's own range */
        cal.min[a] = c->lo[a];
        cal.max[a] = c->hi[a];
        cal.center[a] = have ? (int)st.raw[a] : (c->lo[a] + c->hi[a]) / 2;
    }
    SYSCALL(SYS_JOY_CONTROL, JOYC_CALIBRATE, (u32)c->slot, (u32)&cal);
    kit_log("game controllers: joystick %d calibrated", c->slot + 1);
    c->cal_step = 0;
    kit_dlg_settext(d, J_CALTEXT, "Calibration saved. Positions now run from the limits you showed, centred where you let go.");
    kit_dlg_settext(d, J_CAL, "&Calibrate...");
}

static INT_PTR joyprops_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *vc)
{
    joyprops *c = vc;
    switch (m) {
    case WM_INITDIALOG:
        SetTimer(d, 1, 50, NULL);
        joyprops_readout(d, c);
        return TRUE;
    case WM_TIMER:
        joyprops_readout(d, c);
        InvalidateRect(GetDlgItem(d, J_VIEW), NULL, FALSE);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case J_CAL:
            joyprops_calibrate(d, c);
            return TRUE;
        case J_RESET:
            SYSCALL(SYS_JOY_CONTROL, JOYC_CALIBRATE, (u32)c->slot, 0);
            c->cal_step = 0;
            kit_dlg_settext(d, J_CAL, "&Calibrate...");
            kit_dlg_settext(d, J_CALTEXT, "Using the controller's own range.");
            return TRUE;
        case IDOK:
        case IDCANCEL:
            KillTimer(d, 1);
            kit_dlg_end(d, LOWORD(w));
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void joy_properties(HWND owner, int slot)
{
    static BOOL registered;
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = joyview_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "InfJoyView";
        RegisterClassA(&wc);
        registered = TRUE;
    }
    joyprops c;
    memset(&c, 0, sizeof c);
    c.slot = slot;
    joy_info(slot, &c.ji);
    char title[120], t[160];
    kit_fmt(title, sizeof title, "%s Properties", c.ji.name[0] ? c.ji.name : "Game Controller");
    HWND d = kit_dlg_begin(owner, title, 420, 356);
    kit_dlg_item(d, "Button", "Test", WS_VISIBLE | BS_GROUPBOX, 10, 8, 400, 236, 0);
    HWND v = kit_dlg_item(d, "InfJoyView", "", WS_VISIBLE, 20, 26, 380, 184, J_VIEW);
    SetWindowLongA(v, GWL_USERDATA, slot);
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_NOPREFIX, 20, 216, 380, 18, J_READOUT);
    kit_dlg_item(d, "Button", "Calibration", WS_VISIBLE | BS_GROUPBOX, 10, 250, 400, 64, 0);
    kit_fmt(t, sizeof t, "%s", (c.ji.flags & JOYI_CALIBRATED) ? "Using your calibration." : "Using the controller's own range.");
    kit_dlg_item(d, "Static", t, WS_VISIBLE | SS_NOPREFIX, 20, 268, 250, 40, J_CALTEXT);
    kit_dlg_item(d, "Button", "&Calibrate...", WS_VISIBLE | WS_TABSTOP, 280, 264, 120, 23, J_CAL);
    kit_dlg_item(d, "Button", "&Reset", WS_VISIBLE | WS_TABSTOP, 280, 288, 120, 23, J_RESET);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 335, 324, 75, 23, IDOK);
    kit_dlg_run(d, joyprops_proc, &c);
}

static void gamectl_fill(HWND d)
{
    HWND lb = GetDlgItem(d, G_LIST);
    int sel = (int)SendMessageA(lb, LB_GETCURSEL, 0, 0);
    SendMessageA(lb, LB_RESETCONTENT, 0, 0);
    for (int s = 0; s < JOY_MAX_SLOTS; s++) {
        struct inf_joyinfo ji;
        if (!joy_info(s, &ji) || !(ji.flags & (JOYI_PRESENT | JOYI_KEYPAD)))
            continue;
        char t[160];
        const char *status = !(ji.flags & JOYI_PRESENT) ? "Off" : (ji.flags & JOYI_CONNECTED) ? "OK" : "Not connected";
        kit_fmt(t, sizeof t, "Joystick %d\t%s\t%s", s + 1, ji.name, status);
        int i = (int)SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
        SendMessageA(lb, LB_SETITEMDATA, i, s);
    }
    if (!SendMessageA(lb, LB_GETCOUNT, 0, 0))
        SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM) "No game controllers are installed.");
    SendMessageA(lb, LB_SETCURSEL, sel >= 0 ? sel : 0, 0);
}

static INT_PTR gamectl_proc(HWND d, UINT m, WPARAM w, LPARAM l, void *c)
{
    switch (m) {
    case WM_INITDIALOG: {
        int tabs[2] = { 60, 190 };
        SendMessageA(GetDlgItem(d, G_LIST), LB_SETTABSTOPS, 2, (LPARAM)tabs);
        gamectl_fill(d);
        for (int s = 0; s < JOY_MAX_SLOTS; s++) {
            struct inf_joyinfo ji;
            if (joy_info(s, &ji) && (ji.flags & JOYI_KEYPAD)) {
                kit_dlg_check(d, G_KEYPAD, (ji.flags & JOYI_PRESENT) != 0);
                kit_dlg_check(d, G_PASS, (ji.flags & JOYI_PASSKEYS) != 0);
            }
        }
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case G_LIST:
            if (HIWORD(w) != LBN_DBLCLK)
                return TRUE;
            /* fall through */
        case G_PROPS: {
            HWND lb = GetDlgItem(d, G_LIST);
            int i = (int)SendMessageA(lb, LB_GETCURSEL, 0, 0);
            struct inf_joyinfo ji;
            int slot = i >= 0 ? (int)SendMessageA(lb, LB_GETITEMDATA, i, 0) : -1;
            if (slot >= 0 && slot < JOY_MAX_SLOTS && joy_info(slot, &ji) && (ji.flags & JOYI_PRESENT))
                joy_properties(d, slot);
            else
                kit_msgbox(d, "Switch the controller on first.", "Game Controllers", MB_OK | MB_ICONINFORMATION);
            gamectl_fill(d);
            return TRUE;
        }
        case G_REFRESH:
            SYSCALL(SYS_JOY_CONTROL, JOYC_RELOAD);
            gamectl_fill(d);
            return TRUE;
        case G_APPLY:
        case IDOK:
            SYSCALL(SYS_JOY_CONTROL, JOYC_SET_KEYPAD, kit_dlg_checked(d, G_KEYPAD), kit_dlg_checked(d, G_PASS));
            kit_log("game controllers: keypad joystick %d, keys pass %d", kit_dlg_checked(d, G_KEYPAD),
                    kit_dlg_checked(d, G_PASS));
            gamectl_fill(d);
            if (LOWORD(w) == IDOK)
                kit_dlg_end(d, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void gamectl_applet(void)
{
    HWND d = kit_dlg_begin(mainw, "Game Controllers", 400, 330);
    kit_dlg_item(d, "Static", "These game controllers are installed:", WS_VISIBLE, 10, 10, 380, 16, 0);
    kit_dlg_item(d, "ListBox", "", WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | LBS_USETABSTOPS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                 10, 28, 380, 92, G_LIST);
    kit_dlg_item(d, "Button", "&Properties...", WS_VISIBLE | WS_TABSTOP, 210, 126, 88, 23, G_PROPS);
    kit_dlg_item(d, "Button", "Re&fresh", WS_VISIBLE | WS_TABSTOP, 302, 126, 88, 23, G_REFRESH);
    kit_dlg_item(d, "Button", "Keypad joystick", WS_VISIBLE | BS_GROUPBOX, 10, 156, 380, 134, 0);
    kit_dlg_item(d, "Button", "Use the numeric &keypad as a joystick", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20, 176,
                 360, 18, G_KEYPAD);
    kit_dlg_item(d, "Button", "Keypad keys also &reach programs", WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 20, 198, 360,
                 18, G_PASS);
    kit_dlg_item(d, "Static",
                 "8 2 4 6 (and 7 9 1 3) move the stick. 0, the decimal point, Enter and + are buttons 1 to 4; "
                 "- and * move the throttle. DOS programs see it on the game port.",
                 WS_VISIBLE | SS_NOPREFIX, 20, 222, 360, 60, 0);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 150, 298, 75, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 232, 298, 75, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Apply", WS_VISIBLE | WS_TABSTOP, 314, 298, 75, 23, G_APPLY);
    kit_dlg_run(d, gamectl_proc, NULL);
}

/* ------------------------------------------------------------------ System */
static void system_applet(void)
{
    struct inf_sysinfo si;
    memset(&si, 0, sizeof si);
    SYSCALL(SYS_SYSTEM_INFO, (u32)&si);
    MEMORYSTATUS ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    GlobalMemoryStatus(&ms);
    OSVERSIONINFOA vi;
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    GetVersionExA(&vi);
    char name[64] = "";
    DWORD nl = sizeof name;
    GetComputerNameA(name, &nl);
    char ram[32];
    kit_fmt_num(ram, sizeof ram, (ms.dwTotalPhys + 1023) / 1024);
    char text[800];
    kit_fmt(text, sizeof text,
            "System:\n        Infinity 95\n        %u.%u.%u %s\n\nComputer:\n        %s\n        %s\n        %u MHz\n"
            "        %s KB RAM (%u%% in use)\n\nComputer name:\n        %s",
            vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber & 0xffff, vi.szCSDVersion,
            si.cpu_brand[0] ? si.cpu_brand : "x86 processor", si.cpu_vendor, si.cpu_mhz, ram, ms.dwMemoryLoad, name);
    HWND d = kit_dlg_begin(mainw, "System Properties", 360, 300);
    kit_dlg_item(d, "Static", "", WS_VISIBLE | SS_ICON, 20, 20, 32, 32, 99);
    SendMessageA(GetDlgItem(d, 99), STM_SETICON, (WPARAM)LoadIconA(NULL, IDI_APPLICATION), 0);
    kit_dlg_item(d, "Static", text, WS_VISIBLE | SS_NOPREFIX, 120, 16, 230, 230, 100);
    kit_dlg_item(d, "Button", "&Device Manager...", WS_VISIBLE | WS_TABSTOP, 10, 266, 130, 23, 101);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 275, 266, 75, 23, IDOK);
    if (kit_dlg_run(d, NULL, NULL) == 101)
        kit_run_program(mainw, "C:\\INFINITY\\DEVMGR.EXE", NULL, "C:\\INFINITY");
}

static INT_PTR sys_proc_passthru(HWND d, UINT m, WPARAM w, LPARAM l, void *c) { return FALSE; }

/* ------------------------------------------------------------------ the folder */
static void open_applet(int a)
{
    kit_log("applet %s", a >= 0 && a < AP_COUNT ? ap_names[a] : "?");
    switch (a) {
    case AP_DISPLAY: display_applet(); break;
    case AP_MOUSE: mouse_applet(); break;
    case AP_DATETIME: datetime_applet(); break;
    case AP_SOUNDS: sounds_applet(); break;
    case AP_SYSTEM: system_applet(); break;
    case AP_GAMECTL: gamectl_applet(); break;
    case AP_DEVICES: kit_run_program(mainw, "C:\\INFINITY\\DEVMGR.EXE", NULL, "C:\\INFINITY"); break;
    }
    (void)sys_proc_passthru;
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (list) {
            RECT r;
            kit_client_rect(h, &r);
            MoveWindow(list, 0, r.top, r.right, r.bottom - r.top, TRUE);
        }
        return 0;
    case WM_SETFOCUS:
        if (list)
            SetFocus(list);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case CM_OPEN: {
            int i = kitlist_focus(list);
            if (i >= 0)
                open_applet((int)kitlist_item(list, i)->data);
            break;
        }
        case CM_EXIT: DestroyWindow(h); break;
        case CM_ICONS: kitlist_set_view(list, KL_ICON); break;
        case CM_LISTV: kitlist_set_view(list, KL_LIST); break;
        case CM_DETAILS: kitlist_set_view(list, KL_DETAILS); break;
        case CM_ABOUT:
            kit_msgbox(h, "Control Panel\nInfinity 95 settings.", "About Control Panel", MB_OK | MB_ICONINFORMATION);
            break;
        }
        return 0;
    case WM_NOTIFY: {
        kl_notify *n = (kl_notify *)l;
        if (n->hdr.idFrom == ID_LIST && n->hdr.code == KLN_ACTIVATE)
            open_applet((int)kitlist_item(list, n->item)->data);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    R = kit_reg();
    const char *c = cmd;
    while (*c == ' ')
        c++;
    static const char *direct[AP_COUNT] = { "display", "mouse", "date", "sounds", "system", "joystick", "devices" };
    for (int i = 0; i < AP_COUNT; i++)
        if (*c && !kit_strnicmp(c, direct[i], lstrlenA(direct[i]))) {
            mainw = NULL;
            /* "joystick 2": straight to that controller's test page */
            const char *n = c + lstrlenA(direct[i]);
            while (*n == ' ')
                n++;
            if (i == AP_GAMECTL && *n >= '1' && *n <= '0' + JOY_MAX_SLOTS)
                joy_properties(NULL, *n - '1');
            else
                open_applet(i);
            return 0;
        }
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "InfControlPanel";
    RegisterClassA(&wc);
    mainw = CreateWindowExA(0, "InfControlPanel", APP, WS_OVERLAPPEDWINDOW, 100, 80, 460, 300, NULL, NULL, inst, NULL);
    if (!mainw)
        return 1;
    list = kitlist_create(mainw, ID_LIST, 0);
    kitlist_add_column(list, "Name", 130, FALSE);
    kitlist_add_column(list, "Description", 300, FALSE);
    for (int i = 0; i < AP_COUNT; i++) {
        int k = kitlist_add(list, ap_names[i], ap_icon[i], i);
        kitlist_set_text(list, k, 1, ap_desc[i]);
    }
    kitlist_set_view(list, KL_ICON);
    HMENU bar = kit_menu_bar(), f = kit_menu_popup(), v = kit_menu_popup(), hp = kit_menu_popup();
    kit_menu_add(f, CM_OPEN, "&Open");
    kit_menu_sep(f);
    kit_menu_add(f, CM_EXIT, "&Close");
    kit_menu_add(v, CM_ICONS, "Lar&ge Icons");
    kit_menu_add(v, CM_LISTV, "&List");
    kit_menu_add(v, CM_DETAILS, "&Details");
    kit_menu_add(hp, CM_ABOUT, "&About Control Panel");
    kit_menu_sub(bar, f, "&File");
    kit_menu_sub(bar, v, "&View");
    kit_menu_sub(bar, hp, "&Help");
    kit_menu_set(mainw, bar);
    RECT r;
    kit_client_rect(mainw, &r);
    MoveWindow(list, 0, r.top, r.right, r.bottom - r.top, TRUE);
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    kitlist_set_focus(list, 0);
    SetFocus(list);
    return kit_run(mainw, NULL, 0);
}
