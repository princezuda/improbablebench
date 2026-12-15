/* ChooseFont: the font, style and size lists (simple combo boxes filled
 * from EnumFontFamilies), strikeout / underline / colour effects, the
 * script box, a live sample and the font description line, an Apply button
 * and WM_CHOOSEFONT_GETLOGFONT for hooks. */
#include "cdlg.h"

static const int std_sizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72 };
static const struct { COLORREF c; const char *name; } colors[16] = {
    { RGB(0, 0, 0), "Black" }, { RGB(128, 0, 0), "Maroon" }, { RGB(0, 128, 0), "Green" },
    { RGB(128, 128, 0), "Olive" }, { RGB(0, 0, 128), "Navy" }, { RGB(128, 0, 128), "Purple" },
    { RGB(0, 128, 128), "Teal" }, { RGB(128, 128, 128), "Gray" }, { RGB(192, 192, 192), "Silver" },
    { RGB(255, 0, 0), "Red" }, { RGB(0, 255, 0), "Lime" }, { RGB(255, 255, 0), "Yellow" },
    { RGB(0, 0, 255), "Blue" }, { RGB(255, 0, 255), "Fuchsia" }, { RGB(0, 255, 255), "Aqua" },
    { RGB(255, 255, 255), "White" },
};

typedef struct {
    CHOOSEFONTA *cf;
    void *hook_cf;
    HWND dlg;
    LPCFHOOKPROC hook;
    HFONT sample;
    BOOL updating;
    int nfaces;
} CF;

static const char cfprop[] = "CD32FontDlg";

/* item data of a face: font type in the low word, pitch and family in the high byte */
static int CALLBACK enum_face(const LOGFONTA *lf, const TEXTMETRICA *tm, DWORD type, LPARAM lp)
{
    CF *f = (CF *)lp;
    DWORD fl = f->cf->Flags;
    if ((fl & CF_TTONLY) && !(type & TRUETYPE_FONTTYPE))
        return 1;
    if ((fl & CF_FIXEDPITCHONLY) && (lf->lfPitchAndFamily & 3) != FIXED_PITCH)
        return 1;
    if ((fl & CF_SCALABLEONLY) && !(type & (TRUETYPE_FONTTYPE | DEVICE_FONTTYPE)))
        return 1;
    if ((fl & CF_ANSIONLY) && lf->lfCharSet != ANSI_CHARSET)
        return 1;
    HWND cb = GetDlgItem(f->dlg, cmb1);
    if (SendMessageA(cb, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)lf->lfFaceName) >= 0)
        return 1;
    int i = SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)lf->lfFaceName);
    if (i >= 0)
        SendMessageA(cb, CB_SETITEMDATA, i, MAKELONG(type, (lf->lfPitchAndFamily << 8) | lf->lfCharSet));
    f->nfaces++;
    return 1;
}

static void fill_styles(CF *f)
{
    HWND cb = GetDlgItem(f->dlg, cmb2);
    SendMessageA(cb, CB_RESETCONTENT, 0, 0);
    static const char *names[] = { "Regular", "Italic", "Bold", "Bold Italic" };
    for (int i = 0; i < 4; i++) {
        int k = SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)names[i]);
        SendMessageA(cb, CB_SETITEMDATA, k, i);
    }
}

static void fill_sizes(CF *f)
{
    HWND cb = GetDlgItem(f->dlg, cmb3);
    char cur[16];
    GetWindowTextA(cb, cur, sizeof cur);
    SendMessageA(cb, CB_RESETCONTENT, 0, 0);
    for (unsigned i = 0; i < sizeof std_sizes / sizeof *std_sizes; i++) {
        int s = std_sizes[i];
        if ((f->cf->Flags & CF_LIMITSIZE) && (s < f->cf->nSizeMin || s > f->cf->nSizeMax))
            continue;
        char b[8];
        wsprintfA(b, "%d", s);
        int k = SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)b);
        SendMessageA(cb, CB_SETITEMDATA, k, s);
    }
    if (cur[0] && SendMessageA(cb, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)cur) < 0)
        SetWindowTextA(cb, cur);
}

static void selected_text(HWND dlg, int id, char *buf, int n)
{
    HWND cb = GetDlgItem(dlg, id);
    buf[0] = 0;
    if (!cb)
        return;
    int i = SendMessageA(cb, CB_GETCURSEL, 0, 0);
    if (i >= 0 && SendMessageA(cb, CB_GETLBTEXTLEN, i, 0) < n)
        SendMessageA(cb, CB_GETLBTEXT, i, (LPARAM)buf);
    else
        GetWindowTextA(cb, buf, n);
}

/* the choices in the dialog as a LOGFONT; FALSE (with the reason) if they do not make one */
static BOOL current_font(CF *f, LOGFONTA *lf, int *points, char *why, int nwhy)
{
    HWND dlg = f->dlg;
    memset(lf, 0, sizeof *lf);
    char face[LF_FACESIZE], size[16];
    selected_text(dlg, cmb1, face, sizeof face);
    if (!face[0] && f->cf->lpLogFont)
        lstrcpynA(face, f->cf->lpLogFont->lfFaceName, sizeof face);
    lstrcpynA(lf->lfFaceName, face, LF_FACESIZE);
    HWND cb = GetDlgItem(dlg, cmb2);
    int st = cb ? SendMessageA(cb, CB_GETCURSEL, 0, 0) : -1;
    int style = st >= 0 ? (int)SendMessageA(cb, CB_GETITEMDATA, st, 0) : 0;
    lf->lfItalic = (style & 1) != 0;
    lf->lfWeight = (style & 2) ? FW_BOLD : FW_NORMAL;
    GetWindowTextA(GetDlgItem(dlg, cmb3), size, sizeof size);
    int pt = 0;
    BOOL any = FALSE;
    for (const char *p = size; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            pt = pt * 10 + (*p - '0');
            any = TRUE;
        } else if (*p != ' ')
            break;
    }
    if (!any)
        pt = 10;
    if (points)
        *points = pt;
    if (why) {
        why[0] = 0;
        if (!any) {
            lstrcpynA(why, "Size must be a number.", nwhy);
            return FALSE;
        }
        if ((f->cf->Flags & CF_LIMITSIZE) && (pt < f->cf->nSizeMin || pt > f->cf->nSizeMax)) {
            wsprintfA(why, "Size must be between %d and %d points.", f->cf->nSizeMin, f->cf->nSizeMax);
            return FALSE;
        }
        if ((f->cf->Flags & CF_FORCEFONTEXIST) &&
            SendMessageA(GetDlgItem(dlg, cmb1), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)face) < 0) {
            lstrcpynA(why, "There is no font with that name.\nChoose a font from the list of fonts.", nwhy);
            return FALSE;
        }
    }
    HDC dc = GetDC(NULL);
    lf->lfHeight = -MulDiv(pt, GetDeviceCaps(dc, LOGPIXELSY), 72);
    ReleaseDC(NULL, dc);
    lf->lfUnderline = IsDlgButtonChecked(dlg, chx2) == BST_CHECKED;
    lf->lfStrikeOut = IsDlgButtonChecked(dlg, chx1) == BST_CHECKED;
    int fi = SendMessageA(GetDlgItem(dlg, cmb1), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)face);
    DWORD data = fi >= 0 ? SendMessageA(GetDlgItem(dlg, cmb1), CB_GETITEMDATA, fi, 0) : 0;
    lf->lfCharSet = fi >= 0 ? (BYTE)(HIWORD(data) & 0xFF) : ANSI_CHARSET;
    lf->lfPitchAndFamily = (BYTE)(HIWORD(data) >> 8);
    lf->lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf->lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf->lfQuality = DEFAULT_QUALITY;
    return TRUE;
}

static COLORREF current_color(CF *f)
{
    HWND cb = GetDlgItem(f->dlg, cmb4);
    int i = cb ? SendMessageA(cb, CB_GETCURSEL, 0, 0) : -1;
    return i >= 0 ? (COLORREF)SendMessageA(cb, CB_GETITEMDATA, i, 0) : f->cf->rgbColors;
}

static void update_sample(CF *f)
{
    LOGFONTA lf;
    current_font(f, &lf, NULL, NULL, 0);
    if (f->sample)
        DeleteObject(f->sample);
    f->sample = CreateFontIndirectA(&lf);
    InvalidateRect(GetDlgItem(f->dlg, stc5), NULL, TRUE);
    /* the description line */
    int fi = SendMessageA(GetDlgItem(f->dlg, cmb1), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)lf.lfFaceName);
    DWORD type = fi >= 0 ? LOWORD(SendMessageA(GetDlgItem(f->dlg, cmb1), CB_GETITEMDATA, fi, 0)) : 0;
    SetDlgItemTextA(f->dlg, stc6, type & TRUETYPE_FONTTYPE
                                      ? "This is a TrueType font. This same font will be used on both your printer and your screen."
                                      : "This is a screen font. The closest matching printer font will be used for printing.");
}

static void select_face(CF *f, const char *face)
{
    HWND cb = GetDlgItem(f->dlg, cmb1);
    int i = SendMessageA(cb, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)face);
    if (i < 0)
        i = SendMessageA(cb, CB_FINDSTRING, (WPARAM)-1, (LPARAM)face);
    if (i >= 0)
        SendMessageA(cb, CB_SETCURSEL, i, 0);
    else
        SetWindowTextA(cb, face);
}

static void init_from(CF *f)
{
    CHOOSEFONTA *cf = f->cf;
    HWND dlg = f->dlg;
    int style = 0, pt = 10;
    if ((cf->Flags & CF_INITTOLOGFONTSTRUCT) && cf->lpLogFont) {
        LOGFONTA *lf = cf->lpLogFont;
        select_face(f, lf->lfFaceName);
        style = (lf->lfItalic ? 1 : 0) | (lf->lfWeight >= FW_SEMIBOLD ? 2 : 0);
        if (lf->lfHeight) {
            HDC dc = GetDC(NULL);
            pt = MulDiv(lf->lfHeight < 0 ? -lf->lfHeight : lf->lfHeight, 72, GetDeviceCaps(dc, LOGPIXELSY));
            ReleaseDC(NULL, dc);
        }
        CheckDlgButton(dlg, chx1, lf->lfStrikeOut ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, chx2, lf->lfUnderline ? BST_CHECKED : BST_UNCHECKED);
    } else
        SendMessageA(GetDlgItem(dlg, cmb1), CB_SETCURSEL, 0, 0);
    if ((cf->Flags & CF_USESTYLE) && cf->lpszStyle && cf->lpszStyle[0]) {
        int i = SendMessageA(GetDlgItem(dlg, cmb2), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)cf->lpszStyle);
        if (i >= 0)
            style = (int)SendMessageA(GetDlgItem(dlg, cmb2), CB_GETITEMDATA, i, 0);
    }
    SendMessageA(GetDlgItem(dlg, cmb2), CB_SETCURSEL, style, 0);
    if (cf->Flags & CF_LIMITSIZE)
        pt = CD_MAX(cf->nSizeMin, CD_MIN(pt, cf->nSizeMax));
    char b[16];
    wsprintfA(b, "%d", pt);
    if (SendMessageA(GetDlgItem(dlg, cmb3), CB_SELECTSTRING, (WPARAM)-1, (LPARAM)b) < 0 ||
        SendMessageA(GetDlgItem(dlg, cmb3), CB_GETCURSEL, 0, 0) < 0)
        SetDlgItemTextA(dlg, cmb3, b);
    HWND ccb = GetDlgItem(dlg, cmb4);
    for (int i = 0; i < 16; i++) {
        int k = SendMessageA(ccb, CB_ADDSTRING, 0, (LPARAM)colors[i].name);
        SendMessageA(ccb, CB_SETITEMDATA, k, colors[i].c);
        if (colors[i].c == (cf->rgbColors & 0xFFFFFF))
            SendMessageA(ccb, CB_SETCURSEL, k, 0);
    }
    if (SendMessageA(ccb, CB_GETCURSEL, 0, 0) < 0)
        SendMessageA(ccb, CB_SETCURSEL, 0, 0);
    SendMessageA(GetDlgItem(dlg, cmb5), CB_ADDSTRING, 0, (LPARAM)"Western");
    SendMessageA(GetDlgItem(dlg, cmb5), CB_SETCURSEL, 0, 0);
}

static const DLGTEMPLATE *build(DLGT *t, CF *f)
{
    DWORD fl = f->cf->Flags;
    dt_begin(t, WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_3DLOOK, 283, 196, "Font");
    dt_item(t, WS_VISIBLE, 0, 7, 7, 98, 9, stc1, DT_STATIC, "&Font:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_SIMPLE | CBS_AUTOHSCROLL | CBS_SORT | CBS_HASSTRINGS |
                   CBS_DISABLENOSCROLL,
            0, 7, 16, 98, 76, cmb1, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE, 0, 110, 7, 74, 9, stc2, DT_STATIC, "Font st&yle:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_SIMPLE | CBS_AUTOHSCROLL | CBS_DISABLENOSCROLL, 0, 110, 16, 74, 76,
            cmb2, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE, 0, 189, 7, 36, 9, stc3, DT_STATIC, "&Size:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_SIMPLE | CBS_AUTOHSCROLL | CBS_DISABLENOSCROLL, 0, 189, 16, 36, 76,
            cmb3, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 231, 16, 45, 14, IDOK, DT_BUTTON, "OK");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 231, 32, 45, 14, IDCANCEL, DT_BUTTON, "Cancel");
    dt_item(t, ((fl & CF_APPLY) ? WS_VISIBLE : 0) | WS_TABSTOP | BS_PUSHBUTTON, 0, 231, 48, 45, 14, psh3, DT_BUTTON,
            "&Apply");
    dt_item(t, ((fl & CF_SHOWHELP) ? WS_VISIBLE : 0) | WS_TABSTOP | BS_PUSHBUTTON, 0, 231, (fl & CF_APPLY) ? 64 : 48, 45,
            14, pshHelp, DT_BUTTON, "&Help");
    DWORD eff = (fl & CF_EFFECTS) ? WS_VISIBLE : 0;
    dt_item(t, eff | BS_GROUPBOX, 0, 7, 97, 98, 72, grp1, DT_BUTTON, "Effects");
    dt_item(t, eff | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 13, 110, 60, 10, chx1, DT_BUTTON, "Stri&keout");
    dt_item(t, eff | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 13, 123, 60, 10, chx2, DT_BUTTON, "&Underline");
    dt_item(t, eff, 0, 13, 136, 30, 9, stc4, DT_STATIC, "&Color:");
    dt_item(t, eff | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS, 0, 13, 146, 82, 100,
            cmb4, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE | BS_GROUPBOX, 0, 110, 97, 116, 43, grp2, DT_BUTTON, "Sample");
    dt_item(t, WS_VISIBLE | SS_OWNERDRAW, 0, 116, 106, 104, 29, stc5, DT_STATIC, "");
    dt_item(t, WS_VISIBLE, 0, 110, 147, 30, 9, stc7, DT_STATIC, "Sc&ript:");
    dt_item(t, WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 110, 157, 116, 30, cmb5, DT_COMBOBOX, "");
    dt_item(t, WS_VISIBLE | SS_NOPREFIX, 0, 7, 174, 219, 20, stc6, DT_STATIC, "");
    return dt_get(t);
}

static void draw_color_item(DRAWITEMSTRUCT *di)
{
    if ((int)di->itemID < 0)
        return;
    BOOL sel = (di->itemState & ODS_SELECTED) != 0;
    HBRUSH bk = CreateSolidBrush(GetSysColor(sel ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    FillRect(di->hDC, &di->rcItem, bk);
    DeleteObject(bk);
    RECT sw = { di->rcItem.left + 2, di->rcItem.top + 2, di->rcItem.left + 26, di->rcItem.bottom - 2 };
    HBRUSH c = CreateSolidBrush((COLORREF)di->itemData);
    FillRect(di->hDC, &sw, c);
    DeleteObject(c);
    FrameRect(di->hDC, &sw, GetStockObject(BLACK_BRUSH));
    char name[32] = "";
    SendMessageA(di->hwndItem, CB_GETLBTEXT, di->itemID, (LPARAM)name);
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    RECT tr = di->rcItem;
    tr.left = sw.right + 4;
    DrawTextA(di->hDC, name, -1, &tr, DT_SINGLELINE | DT_VCENTER);
    if (di->itemState & ODS_FOCUS)
        DrawFocusRect(di->hDC, &di->rcItem);
}

static void draw_sample(CF *f, DRAWITEMSTRUCT *di)
{
    FillRect(di->hDC, &di->rcItem, GetSysColorBrush(COLOR_3DFACE));
    HGDIOBJ o = SelectObject(di->hDC, f->sample ? f->sample : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, (f->cf->Flags & CF_EFFECTS) ? current_color(f) : GetSysColor(COLOR_WINDOWTEXT));
    RECT r = di->rcItem;
    DrawTextA(di->hDC, "AaBbYyZz", -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    SelectObject(di->hDC, o);
}

static BOOL font_accept(CF *f)
{
    LOGFONTA lf;
    int pt;
    char why[160];
    if (!current_font(f, &lf, &pt, why, sizeof why)) {
        MessageBoxA(f->dlg, why, "Font", MB_OK | MB_ICONEXCLAMATION);
        /* the face check is the only one whose message starts "There is no font" */
        SetFocus(GetDlgItem(f->dlg, why[0] == 'T' ? cmb1 : cmb3));
        return FALSE;
    }
    CHOOSEFONTA *cf = f->cf;
    if (cf->lpLogFont)
        *cf->lpLogFont = lf;
    cf->iPointSize = pt * 10;
    cf->rgbColors = current_color(f);
    int fi = SendMessageA(GetDlgItem(f->dlg, cmb1), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)lf.lfFaceName);
    DWORD type = fi >= 0 ? LOWORD(SendMessageA(GetDlgItem(f->dlg, cmb1), CB_GETITEMDATA, fi, 0)) : 0;
    WORD ft = SCREEN_FONTTYPE;
    (void)type;
    ft |=lf.lfWeight >= FW_BOLD ? BOLD_FONTTYPE : REGULAR_FONTTYPE;
    if (lf.lfItalic)
        ft |= ITALIC_FONTTYPE;
    cf->nFontType = ft;
    if ((cf->Flags & CF_USESTYLE) && cf->lpszStyle) {
        char st[64];
        selected_text(f->dlg, cmb2, st, sizeof st);
        lstrcpyA(cf->lpszStyle, st);
    }
    return TRUE;
}

static INT_PTR CALLBACK font_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    CF *f = GetPropA(dlg, cfprop);
    if (msg == WM_INITDIALOG) {
        f = (CF *)lp;
        f->dlg = dlg;
        SetPropA(dlg, cfprop, f);
        HDC dc = (f->cf->Flags & CF_PRINTERFONTS) && f->cf->hDC && !(f->cf->Flags & CF_SCREENFONTS) ? f->cf->hDC
                                                                                                    : GetDC(NULL);
        EnumFontFamiliesA(dc, NULL, enum_face, (LPARAM)f);
        if (dc != f->cf->hDC)
            ReleaseDC(NULL, dc);
        fill_styles(f);
        fill_sizes(f);
        init_from(f);
        if (f->cf->Flags & CF_NOFACESEL)
            SetDlgItemTextA(dlg, cmb1, "");
        if (f->cf->Flags & CF_NOSIZESEL)
            SetDlgItemTextA(dlg, cmb3, "");
        update_sample(f);
        cd_center(dlg, f->cf->hwndOwner);
        if (f->hook)
            return f->hook(dlg, msg, wp, (LPARAM)f->hook_cf);
        return TRUE;
    }
    if (!f)
        return FALSE;
    if (f->hook) {
        INT_PTR r = f->hook(dlg, msg, wp, lp);
        if (r)
            return r;
    }
    switch (msg) {
    case WM_CHOOSEFONT_GETLOGFONT:
        if (lp)
            current_font(f, (LOGFONTA *)lp, NULL, NULL, 0);
        return TRUE;
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *mi = (MEASUREITEMSTRUCT *)lp;
        if (mi->CtlID == cmb4) {
            mi->itemHeight = 16;
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
        if (di->CtlID == cmb4)
            draw_color_item(di);
        else if (di->CtlID == stc5)
            draw_sample(f, di);
        else
            break;
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK:
            if (font_accept(f))
                EndDialog(dlg, IDOK);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        case psh3:
            return TRUE;    /* Apply: the hook acts on it */
        case pshHelp:
            if (f->cf->hwndOwner)
                SendMessageA(f->cf->hwndOwner, RegisterWindowMessageA(HELPMSGSTRINGA), (WPARAM)dlg, (LPARAM)f->hook_cf);
            return TRUE;
        case cmb1:
        case cmb2:
        case cmb3:
        case cmb4:
            if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_EDITCHANGE) {
                if (HIWORD(wp) == CBN_EDITCHANGE && LOWORD(wp) == cmb1 && !f->updating) {
                    /* typing a face scrolls the list to it */
                    char t[LF_FACESIZE];
                    GetDlgItemTextA(dlg, cmb1, t, sizeof t);
                    int i = SendMessageA((HWND)lp, CB_FINDSTRING, (WPARAM)-1, (LPARAM)t);
                    if (i >= 0)
                        SendMessageA((HWND)lp, CB_SETTOPINDEX, i, 0);
                }
                update_sample(f);
            }
            return TRUE;
        case chx1:
        case chx2:
            update_sample(f);
            return TRUE;
        }
        break;
    case WM_DESTROY:
        if (f->sample) {
            DeleteObject(f->sample);
            f->sample = NULL;
        }
        RemovePropA(dlg, cfprop);
        return FALSE;
    }
    return FALSE;
}

static BOOL choose_font(CHOOSEFONTA *cf, void *hook_cf, BOOL wide)
{
    cd_set_error(0);
    if (!cf)
        return FALSE;
    if (cf->lStructSize != sizeof(CHOOSEFONTA)) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    if (!cd_owner_ok(cf->hwndOwner) || ((cf->Flags & CF_INITTOLOGFONTSTRUCT) && !cf->lpLogFont)) {
        cd_set_error(CDERR_INITIALIZATION);
        return FALSE;
    }
    if ((cf->Flags & CF_ENABLEHOOK) && !cf->lpfnHook) {
        cd_set_error(CDERR_NOHOOK);
        return FALSE;
    }
    /* screen fonts are the only ones there are: printer fonts need a printer */
    if (!(cf->Flags & CF_SCREENFONTS) && (!(cf->Flags & CF_PRINTERFONTS) || !cf->hDC)) {
        MessageBoxA(cf->hwndOwner, "There are no fonts installed.\nOpen the Fonts folder from the Control Panel to install fonts.",
                    "Font", MB_OK | MB_ICONEXCLAMATION);
        cd_set_error(CFERR_NOFONTS);
        return FALSE;
    }
    CF *f = CD_ALLOC(sizeof *f);
    if (!f) {
        cd_set_error(CDERR_MEMALLOCFAILURE);
        return FALSE;
    }
    f->cf = cf;
    f->hook_cf = hook_cf;
    f->hook = (cf->Flags & CF_ENABLEHOOK) ? cf->lpfnHook : NULL;
    DLGT t;
    memset(&t, 0, sizeof t);
    const DLGTEMPLATE *tmpl;
    HINSTANCE ti = cd_inst;
    if (cf->Flags & (CF_ENABLETEMPLATE | CF_ENABLETEMPLATEHANDLE)) {
        tmpl = cd_app_template(cf->hInstance, cf->lpTemplateName, (cf->Flags & CF_ENABLETEMPLATEHANDLE) != 0, wide);
        ti = cf->hInstance;
    } else
        tmpl = build(&t, f);
    INT_PTR r = tmpl ? DialogBoxIndirectParamA(ti, tmpl, cf->hwndOwner, font_proc, (LPARAM)f) : -1;
    dt_free(&t);
    CD_FREE(f);
    if (r == -1 && !CommDlgExtendedError())
        cd_set_error(CDERR_DIALOGFAILURE);
    return r == IDOK;
}

BOOL WINAPI ChooseFontA(LPCHOOSEFONTA cf) { return choose_font(cf, cf, FALSE); }

BOOL WINAPI ChooseFontW(LPCHOOSEFONTW w)
{
    if (!w || w->lStructSize != sizeof(CHOOSEFONTW)) {
        cd_set_error(CDERR_STRUCTSIZE);
        return FALSE;
    }
    CHOOSEFONTA a;
    memcpy(&a, w, sizeof a);   /* the layouts agree up to the string pointers */
    a.lStructSize = sizeof a;
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    if (w->lpLogFont) {
        memcpy(&lf, w->lpLogFont, offsetof(LOGFONTA, lfFaceName));
        cd_w2a(w->lpLogFont->lfFaceName, lf.lfFaceName, LF_FACESIZE);
        a.lpLogFont = &lf;
    }
    char style[64] = "";
    if (w->lpszStyle) {
        cd_w2a(w->lpszStyle, style, sizeof style);
        a.lpszStyle = style;
    }
    a.lpTemplateName = (LPCSTR)w->lpTemplateName;
    BOOL ok = choose_font(&a, w, TRUE);
    if (ok) {
        if (w->lpLogFont) {
            memcpy(w->lpLogFont, &lf, offsetof(LOGFONTA, lfFaceName));
            cd_a2w(lf.lfFaceName, w->lpLogFont->lfFaceName, LF_FACESIZE);
        }
        if (w->lpszStyle)
            cd_a2w(style, w->lpszStyle, 64);
        w->iPointSize = a.iPointSize;
        w->rgbColors = a.rgbColors;
        w->nFontType = a.nFontType;
    }
    return ok;
}
