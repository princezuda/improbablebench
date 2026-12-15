/* Skins: folders in C:\INFINITY\SKINS\<name>\ holding SKIN.INI (all 29
 * system colours, wallpaper and mode, taskbar and Start menu banner colours,
 * an optional Start button picture, an optional helper character and a
 * cursor set). Applying one replaces the colour scheme in one call, swaps
 * the cursors, recomposes the desktop and reloads the character, live. The
 * choice is remembered in C:\INFINITY\SHELL.INI (and the registry when
 * ADVAPI32 is there). */
#include "shell.h"

#define NCOLORS (COLOR_GRADIENTINACTIVECAPTION + 1)

SKIN g_skin;
u32 *g_start_img;
int g_start_img_w, g_start_img_h;

static const char *color_names[NCOLORS] = {
    "Scrollbar", "Background", "ActiveTitle", "InactiveTitle", "Menu", "Window", "WindowFrame", "MenuText",
    "WindowText", "TitleText", "ActiveBorder", "InactiveBorder", "AppWorkspace", "Hilight", "HilightText",
    "ButtonFace", "ButtonShadow", "GrayText", "ButtonText", "InactiveTitleText", "ButtonHilight", "ButtonDkShadow",
    "ButtonLight", "InfoText", "InfoWindow", "ButtonAlternateFace", "HotTrackingColor", "GradientActiveTitle",
    "GradientInactiveTitle",
};

/* the standard 1995 scheme, used for anything a skin leaves out */
static const COLORREF classic[NCOLORS] = {
    RGB(192, 192, 192), RGB(0, 128, 128), RGB(0, 0, 128), RGB(128, 128, 128), RGB(192, 192, 192),
    RGB(255, 255, 255), RGB(0, 0, 0), RGB(0, 0, 0), RGB(0, 0, 0), RGB(255, 255, 255), RGB(192, 192, 192),
    RGB(192, 192, 192), RGB(128, 128, 128), RGB(0, 0, 128), RGB(255, 255, 255), RGB(192, 192, 192),
    RGB(128, 128, 128), RGB(128, 128, 128), RGB(0, 0, 0), RGB(192, 192, 192), RGB(255, 255, 255), RGB(0, 0, 0),
    RGB(223, 223, 223), RGB(0, 0, 0), RGB(255, 255, 225), RGB(180, 180, 180), RGB(0, 0, 255), RGB(16, 132, 208),
    RGB(181, 181, 181),
};

static const struct { const char *key; DWORD ocr; LPCSTR idc; } cursor_keys[8] = {
    { "Arrow", OCR_NORMAL, IDC_ARROW }, { "Wait", OCR_WAIT, IDC_WAIT }, { "IBeam", OCR_IBEAM, IDC_IBEAM },
    { "Hand", OCR_HAND, MAKEINTRESOURCEA(32649) }, { "AppStarting", OCR_APPSTARTING, IDC_APPSTARTING },
    { "Cross", OCR_CROSS, IDC_CROSS }, { "No", OCR_NO, IDC_NO }, { "SizeAll", OCR_SIZEALL, IDC_SIZEALL },
};
static HCURSOR default_cursors[8];

static BOOL parse_rgb(const char *s, COLORREF *out)
{
    const char *p = s;
    while (*p == ' ')
        p++;
    if (!*p)
        return FALSE;
    if (*p == '#') {
        DWORD v = 0;
        int n = 0;
        for (p++; *p && n < 6; p++, n++) {
            char c = *p;
            int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (d < 0)
                return FALSE;
            v = v * 16 + d;
        }
        *out = RGB((v >> 16) & 255, (v >> 8) & 255, v & 255);
        return n == 6;
    }
    int r = str_to_int(p, &p);
    while (*p == ' ' || *p == ',')
        p++;
    int g = str_to_int(p, &p);
    while (*p == ' ' || *p == ',')
        p++;
    int b = str_to_int(p, &p);
    *out = RGB(r & 255, g & 255, b & 255);
    return TRUE;
}

static void skin_path(const SKIN *s, const char *v, char *out)
{
    if (!v[0])
        out[0] = 0;
    else if (v[1] == ':' || v[0] == '\\')
        scopy(out, v, MAX_PATH);
    else
        path_join(out, s->dir, v);
}

static void find_character(SKIN *s)
{
    /* the user replaces the helper by dropping an image into the skin folder */
    static const char *bases[] = { "CHARACTER", "CHAR", "HELPER" };
    static const char *exts[] = { ".PNG", ".WEBP", ".GIF", ".JPG", ".JPEG", ".BMP" };
    for (int b = 0; b < 3; b++)
        for (int e = 0; e < 6; e++) {
            char f[MAX_PATH], n[32];
            wsprintfA(n, "%s%s", bases[b], exts[e]);
            path_join(f, s->dir, n);
            if (file_exists(f)) {
                scopy(s->character, f, MAX_PATH);
                return;
            }
        }
}

BOOL skin_load(const char *name, SKIN *s)
{
    memset(s, 0, sizeof *s);
    memcpy(s->colors, classic, sizeof classic);
    s->have_colors = TRUE;
    scopy(s->name, name, sizeof s->name);
    scopy(s->title, name, sizeof s->title);
    path_join(s->dir, SKINS_DIR, name);
    char ini[MAX_PATH], v[MAX_PATH];
    path_join(ini, s->dir, "SKIN.INI");
    if (!file_exists(ini))
        return FALSE;
    GetPrivateProfileStringA("Skin", "Name", name, s->title, sizeof s->title, ini);
    for (int i = 0; i < NCOLORS; i++) {
        GetPrivateProfileStringA("Colors", color_names[i], "", v, sizeof v, ini);
        COLORREF c;
        if (v[0] && parse_rgb(v, &c))
            s->colors[i] = c;
    }
    GetPrivateProfileStringA("Desktop", "Wallpaper", "", v, sizeof v, ini);
    skin_path(s, v, s->wallpaper);
    GetPrivateProfileStringA("Desktop", "WallpaperMode", "center", v, sizeof v, ini);
    s->wallmode = str_ieq(v, "tile") || str_ieq(v, "1") ? 1 : str_ieq(v, "stretch") || str_ieq(v, "2") ? 2 : 0;
    s->tb_face = s->colors[COLOR_3DFACE];
    s->tb_text = s->colors[COLOR_BTNTEXT];
    s->start_text = RGB(0, 128, 128);
    s->banner_top = RGB(0, 0, 0);
    s->banner_bottom = RGB(128, 128, 128);
    s->banner_text = RGB(255, 255, 255);
    struct { const char *k; COLORREF *p; } tb[] = {
        { "Face", &s->tb_face }, { "Text", &s->tb_text }, { "StartMark", &s->start_text },
        { "BannerTop", &s->banner_top }, { "BannerBottom", &s->banner_bottom }, { "BannerText", &s->banner_text },
    };
    for (unsigned i = 0; i < sizeof tb / sizeof tb[0]; i++) {
        GetPrivateProfileStringA("Taskbar", tb[i].k, "", v, sizeof v, ini);
        if (v[0])
            parse_rgb(v, tb[i].p);
    }
    s->have_tb = TRUE;
    GetPrivateProfileStringA("Taskbar", "StartImage", "", v, sizeof v, ini);
    skin_path(s, v, s->start_image);
    GetPrivateProfileStringA("Character", "Image", "", v, sizeof v, ini);
    skin_path(s, v, s->character);
    if (!s->character[0] || !file_exists(s->character))
        find_character(s);
    GetPrivateProfileStringA("Character", "Name", "", s->char_name, sizeof s->char_name, ini);
    GetPrivateProfileStringA("Character", "Tips", "", s->tips, sizeof s->tips, ini);
    for (int i = 0; i < 8; i++) {
        GetPrivateProfileStringA("Cursors", cursor_keys[i].key, "", v, sizeof v, ini);
        skin_path(s, v, s->cursors[i]);
    }
    return TRUE;
}

int skin_list(char names[][64], int max)
{
    DENTRY *e = xalloc(64 * sizeof(DENTRY));
    if (!e)
        return 0;
    int n = dir_list(SKINS_DIR, e, 64, TRUE), k = 0;
    for (int i = 0; i < n && k < max; i++) {
        if (!(e[i].attr & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        char ini[MAX_PATH], d[MAX_PATH];
        path_join(d, SKINS_DIR, e[i].name);
        path_join(ini, d, "SKIN.INI");
        if (file_exists(ini))
            scopy(names[k++], e[i].name, 64);
    }
    xfree(e);
    return k;
}

static void apply_cursors(const SKIN *s)
{
    for (int i = 0; i < 8; i++) {
        HCURSOR c = NULL;
        if (s->cursors[i][0] && file_exists(s->cursors[i]))
            c = LoadCursorFromFileA(s->cursors[i]);
        if (!c && default_cursors[i])
            c = CopyIcon(default_cursors[i]);
        if (c)
            SetSystemCursor(c, cursor_keys[i].ocr);
    }
}

void skin_apply(const char *name, BOOL save)
{
    SKIN s;
    if (!skin_load(name, &s)) {
        slog("skin %s not found: using the built-in classic scheme", name);
        skin_load("", &s);
        scopy(s.title, "Classic (built-in)", sizeof s.title);
    }
    g_skin = s;
    InfSetColorScheme(s.colors, NCOLORS);
    apply_cursors(&s);
    const char *ext = path_ext(s.wallpaper);
    SystemParametersInfoA(SPI_SETDESKWALLPAPER, 0, (void *)(str_ieq(ext, ".BMP") ? s.wallpaper : ""), 0);
    InfSetWallpaperMode(s.wallmode);
    xfree(g_start_img);
    g_start_img = s.start_image[0] ? img_load(s.start_image, &g_start_img_w, &g_start_img_h) : NULL;
    character_reload();
    desktop_background_changed();
    taskbar_repaint();
    if (save) {
        ini_set("Shell", "Skin", name);
        reg_set(HKEY_CURRENT_USER, "Software\\Infinity95\\Shell", "Skin", name);
        char t[300];
        wsprintfA(t, "New look: %s. Change it again any time in Start, Settings, Skins.", s.title);
        character_event(t);
    }
    slog("skin applied: %s (%s), wallpaper %s mode %d, character %s", name, s.title, s.wallpaper[0] ? s.wallpaper : "none",
         s.wallmode, s.character[0] ? s.character : "none");
}

void skins_init(void)
{
    for (int i = 0; i < 8; i++) {
        HCURSOR c = LoadCursorA(NULL, cursor_keys[i].idc);
        default_cursors[i] = c ? CopyIcon(c) : NULL;
    }
    char name[64];
    if (!reg_get(HKEY_CURRENT_USER, "Software\\Infinity95\\Shell", "Skin", name, sizeof name))
        ini_get("Shell", "Skin", "Classic", name, sizeof name);
    skin_apply(name, FALSE);
}

/* ------------------------------------------------------------------ the picker */
#define ID_SKINLIST 400
#define ID_APPLY 401
#define ID_OPENDIR 402
#define ID_PREVIEW 403
#define ID_DESC 404

typedef struct {
    char names[32][64];
    int n;
    SKIN preview;
    u32 *thumb;
    int tw, th;
    u32 *chr;
    int cw, ch;
    char applied[64];
} PICKER;

static DLG *picker;

static void picker_select(DLG *d)
{
    PICKER *p = d->data;
    CTL *l = dlg_ctl(d, ID_SKINLIST);
    if (l->sel < 0 || l->sel >= p->n)
        return;
    skin_load(p->names[l->sel], &p->preview);
    xfree(p->thumb);
    xfree(p->chr);
    p->thumb = p->chr = NULL;
    int w, h;
    u32 *img = img_load(p->preview.wallpaper, &w, &h);
    if (img) {
        int sw = 152, sh = 112;
        if (p->preview.wallmode == 2) {
            p->tw = sw;
            p->th = sh;
        } else if (p->preview.wallmode == 1) {
            p->tw = w * sw / g_sw;
            p->th = h * sh / g_sh;
        } else {
            p->tw = w * sw / g_sw;
            p->th = h * sh / g_sh;
        }
        if (p->tw < 1)
            p->tw = 1;
        if (p->th < 1)
            p->th = 1;
        p->thumb = img_scale(img, w, h, p->tw, p->th);
        xfree(img);
    }
    img = img_load(p->preview.character, &w, &h);
    if (img) {
        p->ch = 40;
        p->cw = w * 40 / h;
        p->chr = img_scale(img, w, h, p->cw, p->ch);
        xfree(img);
    }
    char desc[400];
    wsprintfA(desc, "%s%s%s%s", p->preview.title, p->preview.wallpaper[0] ? ", wallpaper" : "",
              p->preview.character[0] ? ", helper character" : "", p->preview.cursors[0][0] ? ", cursors" : "");
    dlg_set_text(d, ID_DESC, desc);
    dlg_invalidate(d);
}

static void preview_paint(DLG *d, CTL *c, CANVAS *cv)
{
    PICKER *p = d->data;
    SKIN *s = &p->preview;
    RECT m = c->r;
    /* the monitor */
    fill(cv->dc, &m, sysc(COLOR_3DFACE));
    RECT bez = { m.left + (m.right - m.left - 184) / 2, m.top, 0, 0 };
    bez.right = bez.left + 184;
    bez.bottom = bez.top + 140;
    fill(cv->dc, &bez, RGB(192, 192, 192));
    edge_raised(cv->dc, &bez);
    RECT scr = { bez.left + 16, bez.top + 14, bez.left + 16 + 152, bez.top + 14 + 112 };
    fill(cv->dc, &scr, s->colors[COLOR_BACKGROUND]);
    HRGN clip = CreateRectRgn(scr.left, scr.top, scr.right, scr.bottom);
    SelectClipRgn(cv->dc, clip);
    if (p->thumb) {
        if (s->wallmode == 1) {
            for (int y = scr.top; y < scr.bottom; y += p->th)
                for (int x = scr.left; x < scr.right; x += p->tw) {
                    int w = x + p->tw > scr.right ? scr.right - x : p->tw;
                    int hh = y + p->th > scr.bottom ? scr.bottom - y : p->th;
                    for (int j = 0; j < hh; j++)
                        blend_argb(cv, x, y + j, p->thumb + j * p->tw, w, 1);
                }
        } else
            blend_argb(cv, scr.left + (152 - p->tw) / 2, scr.top + (112 - p->th) / 2, p->thumb, p->tw, p->th);
    }
    /* a little window */
    RECT w = { scr.left + 14, scr.top + 12, scr.left + 110, scr.top + 70 };
    fill(cv->dc, &w, s->colors[COLOR_3DFACE]);
    hline(cv->dc, w.left, w.right, w.top, s->colors[COLOR_3DHILIGHT]);
    vline(cv->dc, w.left, w.top, w.bottom, s->colors[COLOR_3DHILIGHT]);
    hline(cv->dc, w.left, w.right, w.bottom - 1, s->colors[COLOR_3DDKSHADOW]);
    vline(cv->dc, w.right - 1, w.top, w.bottom, s->colors[COLOR_3DDKSHADOW]);
    RECT cap = { w.left + 2, w.top + 2, w.right - 2, w.top + 12 };
    grad_h(cv, &cap, s->colors[COLOR_ACTIVECAPTION], s->colors[COLOR_GRADIENTACTIVECAPTION]);
    SelectObject(cv->dc, g_font_bold);
    RECT ct = { cap.left + 3, cap.top - 2, cap.right, cap.bottom + 2 };
    tx_rect(cv, &ct, "Window", s->colors[COLOR_CAPTIONTEXT], DT_LEFT);
    SelectObject(cv->dc, g_font);
    RECT cl = { w.left + 3, w.top + 14, w.right - 3, w.bottom - 3 };
    fill(cv->dc, &cl, s->colors[COLOR_WINDOW]);
    RECT tt = { cl.left + 3, cl.top, cl.right, cl.top + 14 };
    tx_rect(cv, &tt, "Text", s->colors[COLOR_WINDOWTEXT], DT_LEFT);
    RECT sel = { cl.left + 3, cl.top + 16, cl.left + 50, cl.top + 30 };
    fill(cv->dc, &sel, s->colors[COLOR_HIGHLIGHT]);
    tx_rect(cv, &sel, " Selected", s->colors[COLOR_HIGHLIGHTTEXT], DT_LEFT);
    /* the taskbar */
    RECT tb = { scr.left, scr.bottom - 9, scr.right, scr.bottom };
    fill(cv->dc, &tb, s->tb_face);
    hline(cv->dc, tb.left, tb.right, tb.top, s->colors[COLOR_3DHILIGHT]);
    RECT st = { tb.left + 2, tb.top + 2, tb.left + 22, tb.bottom - 1 };
    fill(cv->dc, &st, s->tb_face);
    edge_thin_raised(cv->dc, &st);
    draw_inf(cv, st.left + 3, st.top + 1, 14, 5, s->start_text, 24);
    if (p->chr)
        blend_argb(cv, scr.left + 76 - p->cw / 4, scr.bottom - 9 - p->ch / 2, p->chr, p->cw, p->ch);
    SelectClipRgn(cv->dc, NULL);
    DeleteObject(clip);
    RECT stand = { bez.left + 70, bez.bottom, bez.right - 70, bez.bottom + 6 };
    fill(cv->dc, &stand, RGB(128, 128, 128));
}

static void picker_cmd(DLG *d, int id, int code)
{
    PICKER *p = d->data;
    CTL *l = dlg_ctl(d, ID_SKINLIST);
    if (id == ID_SKINLIST && code == LN_SELCHANGE) {
        picker_select(d);
        return;
    }
    if (id == ID_SKINLIST && code == LN_DBLCLK)
        id = ID_APPLY, code = BN_CLICK;
    if (code != BN_CLICK)
        return;
    if ((id == ID_APPLY || id == IDOK) && l->sel >= 0 && l->sel < p->n) {
        if (lstrcmpiA(p->applied, p->names[l->sel])) {
            skin_apply(p->names[l->sel], TRUE);
            scopy(p->applied, p->names[l->sel], sizeof p->applied);
        }
        dlg_invalidate(d);
    }
    if (id == ID_OPENDIR && l->sel >= 0 && l->sel < p->n) {
        char dir[MAX_PATH];
        path_join(dir, SKINS_DIR, p->names[l->sel]);
        folder_open(dir, NULL, 0);
    }
    if (id == IDOK || id == IDCANCEL)
        dlg_end(d, id);
}

static void picker_destroy(DLG *d)
{
    PICKER *p = d->data;
    if (p) {
        xfree(p->thumb);
        xfree(p->chr);
        xfree(p);
    }
    picker = NULL;
}

void skins_dialog(void)
{
    if (picker) {
        SetForegroundWindow(picker->hwnd);
        return;
    }
    DLG *d = dlg_create("Display Properties - Skins", 380, 372, NULL, IC_SKINS);
    if (!d)
        return;
    picker = d;
    PICKER *p = xalloc(sizeof *p);
    d->data = p;
    d->on_cmd = picker_cmd;
    d->on_destroy = picker_destroy;
    p->n = skin_list(p->names, 32);
    scopy(p->applied, g_skin.name, sizeof p->applied);
    CTL *pv = dlg_add(d, C_CUSTOM, 10, 10, 360, 150, "", ID_PREVIEW);
    pv->paint = preview_paint;
    dlg_add(d, C_LABEL, 10, 168, 200, 16, "Skin:", 0);
    CTL *l = dlg_add(d, C_LIST, 10, 186, 250, 110, "", ID_SKINLIST);
    l->rowh = 18;
    for (int i = 0; i < p->n; i++) {
        SKIN s;
        skin_load(p->names[i], &s);
        list_add(l, s.title, "", IC_SKINS, i);
        if (str_ieq(p->names[i], g_skin.name))
            l->sel = i;
    }
    if (l->sel < 0 && p->n)
        l->sel = 0;
    d->focus = d->nctl - 1;
    dlg_add(d, C_BUTTON, 270, 186, 100, 23, "Open Folder", ID_OPENDIR);
    dlg_add(d, C_LABEL, 270, 216, 100, 80,
            "Drop a picture named CHARACTER.PNG into a skin's folder to change its helper.", 0);
    dlg_add(d, C_LABEL, 10, 302, 360, 30, "", ID_DESC);
    dlg_add(d, C_BUTTON, 133, 340, 75, 23, "OK", IDOK)->is_default = TRUE;
    dlg_add(d, C_BUTTON, 214, 340, 75, 23, "Cancel", IDCANCEL);
    dlg_add(d, C_BUTTON, 295, 340, 75, 23, "Apply", ID_APPLY);
    picker_select(d);
    slog("skins dialog: %d skins", p->n);
    dlg_show(d);
}
