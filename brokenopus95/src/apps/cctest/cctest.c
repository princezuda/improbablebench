/* Common controls and common dialogs test: one window with a toolbar,
 * status bar, tree view, report list view (3 columns, 50 items), tab
 * control with a progress bar, trackbar, up-down, hot key and image list
 * view, plus buttons for the Open / Save / Color / Font / Find / Replace /
 * Print dialogs and a property sheet and wizard. At start it runs a batch
 * of non-interactive API checks and logs "CCTEST: n passed, m failed".
 * Run by the kernel when C:\INFINITY\CCTEST.CFG exists. */
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <prsht.h>

BOOL WINAPI InfUserStartSystem(HWND shell);
BOOL WINAPI Str_SetPtrA(LPSTR *p, LPCSTR s);   /* COMCTL32 ordinal 234, not in the headers */

enum {
    ID_TOOLBAR = 100, ID_STATUS, ID_TREE, ID_LIST, ID_TAB, ID_PROGRESS, ID_TRACK, ID_UPDOWN, ID_BUDDY, ID_HOTKEY,
    ID_TABLABEL, ID_BTN_OPEN = 200, ID_BTN_SAVE, ID_BTN_COLOR, ID_BTN_FONT, ID_BTN_FIND, ID_BTN_REPLACE, ID_BTN_PRINT,
    ID_BTN_SHEET, ID_BTN_WIZARD, ID_BTN_STEP, ID_ANIM,
    CMD_NEW = 300, CMD_OPEN, CMD_SAVE, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_PRINT, CMD_HELP, CMD_LARGE, CMD_SMALL,
    CMD_LIST, CMD_DETAILS,
};

static HINSTANCE inst;
static HWND main_wnd, toolbar, status, tree, list, tab, progress, track, updown, buddy, hotkey, tablabel;
static HWND btns[10], labels[4], imgbox;
static HIMAGELIST il_small, il_large;
static int passed, failed;
static UINT find_msg;
static HWND find_dlg;
static char find_what[80] = "needle", replace_with[80] = "thread";
static FINDREPLACEA fr;
static DWORD last_find_flags;
static int find_reports;

static void logf(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static void check(BOOL ok, const char *what)
{
    if (ok)
        passed++;
    else {
        failed++;
        logf("CCTEST: FAIL %s", what);
    }
}

static void status_text(const char *s) { SendMessageA(status, SB_SETTEXTA, 0, (LPARAM)s); }

/* ------------------------------------------------------------------ dynamic COMDLG32 */
static FARPROC dlgfn(const char *name)
{
    static HMODULE m;
    if (!m)
        m = LoadLibraryA("COMDLG32.DLL");
    return m ? GetProcAddress(m, name) : NULL;
}

/* ------------------------------------------------------------------ in-memory dialog templates */
typedef struct {
    WORD *p;
    DLGTEMPLATE *t;
} TB;

static void tb_str(TB *b, const char *s)
{
    while (*s)
        *b->p++ = (BYTE)*s++;
    *b->p++ = 0;
}

static void tb_begin(TB *b, WORD *buf, DWORD style, int cx, int cy, const char *title)
{
    b->t = (DLGTEMPLATE *)buf;
    b->t->style = style | DS_SETFONT;
    b->t->dwExtendedStyle = 0;
    b->t->cdit = 0;
    b->t->x = b->t->y = 0;
    b->t->cx = cx;
    b->t->cy = cy;
    b->p = buf + 9;
    *b->p++ = 0;
    *b->p++ = 0;
    tb_str(b, title);
    *b->p++ = 8;
    tb_str(b, "MS Sans Serif");
}

static void tb_item(TB *b, DWORD style, int x, int y, int cx, int cy, WORD id, WORD atom, const char *text)
{
    b->p = (WORD *)(((ULONG_PTR)b->p + 3) & ~3);
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)b->p;
    it->style = style | WS_CHILD | WS_VISIBLE;
    it->dwExtendedStyle = 0;
    it->x = x;
    it->y = y;
    it->cx = cx;
    it->cy = cy;
    it->id = id;
    b->p += 9;
    *b->p++ = 0xFFFF;
    *b->p++ = atom;
    tb_str(b, text);
    *b->p++ = 0;
    b->t->cdit++;
}

/* ------------------------------------------------------------------ property sheet pages */
static INT_PTR CALLBACK page_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        PROPSHEETPAGEA *p = (PROPSHEETPAGEA *)lp;
        SetWindowLongA(h, DWL_USER, p->lParam);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == EN_CHANGE)
            SendMessageA(GetParent(h), PSM_CHANGED, (WPARAM)h, 0);
        return TRUE;
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        LONG page = GetWindowLongA(h, DWL_USER);
        switch (nm->code) {
        case PSN_SETACTIVE:
            logf("CCTEST: page %d PSN_SETACTIVE", page);
            if (page >= 10)
                SendMessageA(GetParent(h), PSM_SETWIZBUTTONS, 0,
                             page == 10 ? PSWIZB_NEXT : page == 12 ? PSWIZB_BACK | PSWIZB_FINISH : PSWIZB_BACK | PSWIZB_NEXT);
            SetWindowLongA(h, DWL_MSGRESULT, 0);
            return TRUE;
        case PSN_KILLACTIVE:
            SetWindowLongA(h, DWL_MSGRESULT, FALSE);
            return TRUE;
        case PSN_APPLY:
            logf("CCTEST: page %d PSN_APPLY", page);
            SetWindowLongA(h, DWL_MSGRESULT, PSNRET_NOERROR);
            return TRUE;
        case PSN_RESET:
            logf("CCTEST: page %d PSN_RESET", page);
            return TRUE;
        case PSN_WIZFINISH:
            logf("CCTEST: wizard finished");
            SetWindowLongA(h, DWL_MSGRESULT, 0);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

static WORD page_tmpl[4][512];

static void make_pages(void)
{
    TB b;
    tb_begin(&b, page_tmpl[0], WS_CHILD | WS_CAPTION, 212, 120, "General");
    tb_item(&b, 0, 7, 7, 60, 8, 1000, 0x0082, "&Name:");
    tb_item(&b, WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 70, 5, 130, 12, 1001, 0x0081, "Infinity 95");
    tb_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 7, 25, 150, 10, 1002, 0x0080, "&Read-only");
    tb_item(&b, BS_AUTOCHECKBOX | WS_TABSTOP, 7, 38, 150, 10, 1003, 0x0080, "&Hidden");
    tb_item(&b, BS_GROUPBOX, 7, 55, 198, 55, 1004, 0x0080, "Attributes");
    tb_item(&b, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, 14, 68, 100, 10, 1005, 0x0080, "&Archive");
    tb_item(&b, BS_AUTORADIOBUTTON, 14, 81, 100, 10, 1006, 0x0080, "&System");
    tb_begin(&b, page_tmpl[1], WS_CHILD | WS_CAPTION, 212, 120, "Sharing");
    tb_item(&b, 0, 7, 7, 190, 20, 1100, 0x0082, "This page has a static label and a button.");
    tb_item(&b, BS_PUSHBUTTON | WS_TABSTOP, 7, 30, 60, 14, 1101, 0x0080, "&Change");
    tb_begin(&b, page_tmpl[2], WS_CHILD | WS_CAPTION, 212, 120, "Tools");
    tb_item(&b, 0, 7, 7, 190, 20, 1200, 0x0082, "Third page.");
    tb_begin(&b, page_tmpl[3], WS_CHILD | WS_CAPTION, 240, 110, "Setup Wizard");
    tb_item(&b, 0, 10, 10, 220, 60, 1300, 0x0082, "Welcome to the Infinity 95 test wizard. Press Next to continue.");
}

static void run_sheet(BOOL wizard)
{
    make_pages();
    PROPSHEETPAGEA pg[3];
    HPROPSHEETPAGE hp[3];
    for (int i = 0; i < 3; i++) {
        memset(&pg[i], 0, sizeof pg[i]);
        pg[i].dwSize = sizeof pg[i];
        pg[i].dwFlags = PSP_DLGINDIRECT;
        pg[i].hInstance = inst;
        pg[i].pResource = (LPCDLGTEMPLATE)(wizard ? page_tmpl[3] : page_tmpl[i]);
        pg[i].pfnDlgProc = page_proc;
        pg[i].lParam = wizard ? 10 + i : i;
        if (wizard) {
            static const char *titles[] = { "Test Wizard - Step 1", "Test Wizard - Step 2", "Test Wizard - Step 3" };
            pg[i].dwFlags |= PSP_USETITLE;
            pg[i].pszTitle = titles[i];
        }
        hp[i] = CreatePropertySheetPageA(&pg[i]);
    }
    PROPSHEETHEADERA h;
    memset(&h, 0, sizeof h);
    h.dwSize = sizeof h;
    h.dwFlags = wizard ? PSH_WIZARD : PSH_PROPTITLE;
    h.hwndParent = main_wnd;
    h.hInstance = inst;
    h.pszCaption = "Test Document";
    h.nPages = 3;
    h.phpage = hp;
    INT_PTR r = PropertySheetA(&h);
    logf("CCTEST: PropertySheet(%s) returned %d", wizard ? "wizard" : "tabs", (int)r);
    char s[80];
    wsprintfA(s, "PropertySheet returned %d", (int)r);
    status_text(s);
}

/* ------------------------------------------------------------------ common dialogs */
static void do_open(BOOL save)
{
    typedef BOOL(WINAPI * F)(LPOPENFILENAMEA);
    F f = (F)dlgfn(save ? "GetSaveFileNameA" : "GetOpenFileNameA");
    if (!f) {
        status_text("COMDLG32 is not available");
        return;
    }
    char file[MAX_PATH] = "", title[MAX_PATH] = "";
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o;
    o.hwndOwner = main_wnd;
    o.lpstrFilter = "All Files (*.*)\0*.*\0Executables (*.exe;*.dll)\0*.EXE;*.DLL\0Text Files (*.txt)\0*.TXT\0";
    o.nFilterIndex = 1;
    o.lpstrFile = file;
    o.nMaxFile = sizeof file;
    o.lpstrFileTitle = title;
    o.nMaxFileTitle = sizeof title;
    o.lpstrInitialDir = "C:\\INFINITY\\SYSTEM";
    o.lpstrDefExt = "txt";
    o.Flags = OFN_EXPLORER | OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST : OFN_FILEMUSTEXIST);
    BOOL ok = f(&o);
    char s[400];
    typedef DWORD(WINAPI * E)(void);
    E e = (E)dlgfn("CommDlgExtendedError");
    wsprintfA(s, "%s: %s (%s) err=%x", save ? "Save" : "Open", ok ? file : "cancelled", title, e ? (unsigned)e() : 0);
    status_text(s);
    logf("CCTEST: %s", s);
}

static void do_color(void)
{
    typedef BOOL(WINAPI * F)(LPCHOOSECOLORA);
    F f = (F)dlgfn("ChooseColorA");
    if (!f)
        return;
    static COLORREF custom[16];
    CHOOSECOLORA c;
    memset(&c, 0, sizeof c);
    c.lStructSize = sizeof c;
    c.hwndOwner = main_wnd;
    c.rgbResult = RGB(0, 128, 128);
    c.lpCustColors = custom;
    c.Flags = CC_RGBINIT;
    BOOL ok = f(&c);
    char s[80];
    wsprintfA(s, "Color: %s %06X", ok ? "chosen" : "cancelled", (unsigned)c.rgbResult);
    status_text(s);
    logf("CCTEST: %s", s);
}

static void do_font(void)
{
    typedef BOOL(WINAPI * F)(LPCHOOSEFONTA);
    F f = (F)dlgfn("ChooseFontA");
    if (!f)
        return;
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lstrcpyA(lf.lfFaceName, "Arial");
    lf.lfHeight = -13;
    lf.lfWeight = FW_NORMAL;
    CHOOSEFONTA c;
    memset(&c, 0, sizeof c);
    c.lStructSize = sizeof c;
    c.hwndOwner = main_wnd;
    c.lpLogFont = &lf;
    c.Flags = CF_SCREENFONTS | CF_EFFECTS | CF_INITTOLOGFONTSTRUCT;
    BOOL ok = f(&c);
    char s[160];
    wsprintfA(s, "Font: %s %s %d pt", ok ? "chosen" : "cancelled", lf.lfFaceName, c.iPointSize / 10);
    status_text(s);
    logf("CCTEST: %s", s);
}

static void do_find(BOOL replace)
{
    if (find_dlg && IsWindow(find_dlg)) {
        SetActiveWindow(find_dlg);
        return;
    }
    typedef HWND(WINAPI * F)(LPFINDREPLACEA);
    F f = (F)dlgfn(replace ? "ReplaceTextA" : "FindTextA");
    if (!f)
        return;
    memset(&fr, 0, sizeof fr);
    fr.lStructSize = sizeof fr;
    fr.hwndOwner = main_wnd;
    fr.lpstrFindWhat = find_what;
    fr.wFindWhatLen = sizeof find_what;
    fr.lpstrReplaceWith = replace_with;
    fr.wReplaceWithLen = sizeof replace_with;
    fr.Flags = FR_DOWN;
    find_dlg = f(&fr);
    logf("CCTEST: find dialog %p", find_dlg);
}

static void do_print(void)
{
    typedef BOOL(WINAPI * F)(LPPRINTDLGA);
    F f = (F)dlgfn("PrintDlgA");
    typedef DWORD(WINAPI * E)(void);
    E e = (E)dlgfn("CommDlgExtendedError");
    if (!f)
        return;
    PRINTDLGA p;
    memset(&p, 0, sizeof p);
    p.lStructSize = sizeof p;
    p.hwndOwner = main_wnd;
    p.Flags = PD_RETURNDC;
    BOOL ok = f(&p);
    char s[80];
    wsprintfA(s, "Print: %d err=%x", ok, e ? (unsigned)e() : 0);
    status_text(s);
    logf("CCTEST: %s", s);
}

/* ------------------------------------------------------------------ building the window */
static HICON make_icon(COLORREF c, int shape)
{
    /* a 16x16 icon drawn here: a coloured square, circle or triangle */
    HDC sdc = GetDC(NULL), dc = CreateCompatibleDC(sdc);
    HBITMAP color = CreateCompatibleBitmap(sdc, 16, 16), mask = CreateBitmap(16, 16, 1, 1, NULL);
    HGDIOBJ o = SelectObject(dc, mask);
    PatBlt(dc, 0, 0, 16, 16, WHITENESS);
    SelectObject(dc, GetStockObject(BLACK_BRUSH));
    SelectObject(dc, GetStockObject(BLACK_PEN));
    POINT tri[3] = { { 8, 1 }, { 15, 14 }, { 1, 14 } };
    if (shape == 0)
        Rectangle(dc, 1, 1, 15, 15);
    else if (shape == 1)
        Ellipse(dc, 1, 1, 15, 15);
    else
        Polygon(dc, tri, 3);
    SelectObject(dc, color);
    PatBlt(dc, 0, 0, 16, 16, BLACKNESS);
    HBRUSH br = CreateSolidBrush(c);
    SelectObject(dc, br);
    if (shape == 0)
        Rectangle(dc, 1, 1, 15, 15);
    else if (shape == 1)
        Ellipse(dc, 1, 1, 15, 15);
    else
        Polygon(dc, tri, 3);
    SelectObject(dc, o);
    DeleteObject(br);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(dc);
    ReleaseDC(NULL, sdc);
    return ic;
}

static void build_image_lists(void)
{
    il_small = ImageList_Create(16, 16, ILC_MASK | ILC_COLOR, 8, 8);
    il_large = ImageList_Create(32, 32, ILC_MASK | ILC_COLOR, 8, 8);
    static const COLORREF cols[] = { RGB(255, 200, 0), RGB(0, 128, 255), RGB(220, 0, 0), RGB(0, 160, 0) };
    for (int i = 0; i < 4; i++) {
        HICON ic = make_icon(cols[i], i % 3);
        ImageList_AddIcon(il_small, ic);
        ImageList_AddIcon(il_large, ic);
        DestroyIcon(ic);
    }
    /* a system icon too (32x32 scaled down in the small list) */
    ImageList_AddIcon(il_small, LoadIconA(NULL, (LPCSTR)IDI_APPLICATION));
    ImageList_AddIcon(il_large, LoadIconA(NULL, (LPCSTR)IDI_APPLICATION));
}

static void build_toolbar(void)
{
    TBBUTTON b[16];
    memset(b, 0, sizeof b);
    int n = 0;
    static const struct { int bmp, cmd; BYTE style; } def[] = {
        { STD_FILENEW, CMD_NEW, TBSTYLE_BUTTON }, { STD_FILEOPEN, CMD_OPEN, TBSTYLE_BUTTON },
        { STD_FILESAVE, CMD_SAVE, TBSTYLE_BUTTON }, { 0, 0, TBSTYLE_SEP },
        { STD_CUT, CMD_CUT, TBSTYLE_BUTTON }, { STD_COPY, CMD_COPY, TBSTYLE_BUTTON },
        { STD_PASTE, CMD_PASTE, TBSTYLE_BUTTON }, { 0, 0, TBSTYLE_SEP },
        { STD_PRINT, CMD_PRINT, TBSTYLE_BUTTON }, { STD_HELP, CMD_HELP, TBSTYLE_CHECK }, { 0, 0, TBSTYLE_SEP },
        { 15 + VIEW_LARGEICONS, CMD_LARGE, TBSTYLE_CHECKGROUP }, { 15 + VIEW_SMALLICONS, CMD_SMALL, TBSTYLE_CHECKGROUP },
        { 15 + VIEW_LIST, CMD_LIST, TBSTYLE_CHECKGROUP }, { 15 + VIEW_DETAILS, CMD_DETAILS, TBSTYLE_CHECKGROUP },
    };
    for (unsigned i = 0; i < sizeof def / sizeof *def; i++) {
        b[n].iBitmap = def[i].bmp;
        b[n].idCommand = def[i].cmd;
        b[n].fsState = TBSTATE_ENABLED | (def[i].cmd == CMD_DETAILS ? TBSTATE_CHECKED : 0);
        b[n].fsStyle = def[i].style;
        b[n].iString = -1;
        n++;
    }
    b[6].fsState = 0;   /* Paste starts disabled */
    toolbar = CreateToolbarEx(main_wnd, WS_CHILD | WS_VISIBLE | TBSTYLE_TOOLTIPS, ID_TOOLBAR, 15, HINST_COMMCTRL,
                              IDB_STD_SMALL_COLOR, b, n, 0, 0, 16, 16, sizeof(TBBUTTON));
    TBADDBITMAP ab = { HINST_COMMCTRL, IDB_VIEW_SMALL_COLOR };
    int first = SendMessageA(toolbar, TB_ADDBITMAP, 12, (LPARAM)&ab);
    check(first == 15, "TB_ADDBITMAP view images follow the standard ones");
    check(SendMessageA(toolbar, TB_BUTTONCOUNT, 0, 0) == n, "TB_BUTTONCOUNT");
    check(SendMessageA(toolbar, TB_ISBUTTONCHECKED, CMD_DETAILS, 0) == TRUE, "TB_ISBUTTONCHECKED");
    check(SendMessageA(toolbar, TB_ISBUTTONENABLED, CMD_PASTE, 0) == FALSE, "TB_ISBUTTONENABLED");
    SendMessageA(toolbar, TB_AUTOSIZE, 0, 0);
}

static void build_tree(void)
{
    tree = CreateWindowExA(WS_EX_CLIENTEDGE, WC_TREEVIEWA, NULL,
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT |
                               TVS_SHOWSELALWAYS | TVS_EDITLABELS,
                           0, 0, 10, 10, main_wnd, (HMENU)ID_TREE, inst, NULL);
    TreeView_SetImageList(tree, il_small, TVSIL_NORMAL);
    TVINSERTSTRUCTA is;
    memset(&is, 0, sizeof is);
    is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
    is.hParent = TVI_ROOT;
    is.item.pszText = "My Computer";
    is.item.iImage = is.item.iSelectedImage = 4;
    HTREEITEM root = TreeView_InsertItem(tree, &is);
    static const char *drives[] = { "Floppy (A:)", "Disk (C:)", "Games (D:)" };
    HTREEITEM c = NULL;
    for (int i = 0; i < 3; i++) {
        is.hParent = root;
        is.item.pszText = (char *)drives[i];
        is.item.iImage = is.item.iSelectedImage = 1;
        HTREEITEM d = TreeView_InsertItem(tree, &is);
        if (i == 1)
            c = d;
    }
    static const char *dirs[] = { "INFINITY", "Program Files", "Windows", "Temp" };
    HTREEITEM inf = NULL;
    for (int i = 0; i < 4; i++) {
        is.hParent = c;
        is.item.pszText = (char *)dirs[i];
        is.item.iImage = 0;
        is.item.iSelectedImage = 3;
        HTREEITEM d = TreeView_InsertItem(tree, &is);
        if (i == 0)
            inf = d;
    }
    is.hParent = inf;
    is.item.pszText = "SYSTEM";
    TreeView_InsertItem(tree, &is);
    is.hParent = TVI_ROOT;
    is.item.pszText = "Network Neighborhood";
    is.item.iImage = is.item.iSelectedImage = 2;
    TreeView_InsertItem(tree, &is);
    TreeView_Expand(tree, root, TVE_EXPAND);
    TreeView_Expand(tree, c, TVE_EXPAND);
    TreeView_SelectItem(tree, inf);
    check(TreeView_GetCount(tree) == 10, "TVM_GETCOUNT");
    check(TreeView_GetParent(tree, inf) == c, "TVGN_PARENT");
    check(TreeView_GetSelection(tree) == inf, "TVGN_CARET");
    char buf[64];
    TVITEMA it;
    memset(&it, 0, sizeof it);
    it.mask = TVIF_TEXT;
    it.hItem = TreeView_GetNextItem(tree, c, TVGN_CHILD);
    it.pszText = buf;
    it.cchTextMax = sizeof buf;
    check(TreeView_GetItem(tree, &it) && !lstrcmpA(buf, "INFINITY"), "TVM_GETITEM text");
}

static int CALLBACK sort_asc(LPARAM a, LPARAM b, LPARAM lp) { return (int)a - (int)b; }
static int CALLBACK sort_desc(LPARAM a, LPARAM b, LPARAM lp) { return (int)b - (int)a; }

static void build_list(void)
{
    list = CreateWindowExA(WS_EX_CLIENTEDGE, WC_LISTVIEWA, NULL,
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_EDITLABELS, 0, 0,
                           10, 10, main_wnd, (HMENU)ID_LIST, inst, NULL);
    ListView_SetImageList(list, il_small, LVSIL_SMALL);
    ListView_SetImageList(list, il_large, LVSIL_NORMAL);
    static const char *cols[] = { "Name", "Size", "Type" };
    static const int widths[] = { 130, 70, 110 };
    for (int i = 0; i < 3; i++) {
        LVCOLUMNA c;
        memset(&c, 0, sizeof c);
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        c.fmt = i == 1 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = widths[i];
        c.pszText = (char *)cols[i];
        c.iSubItem = i;
        ListView_InsertColumn(list, i, &c);
    }
    static const char *types[] = { "Text Document", "Application", "Bitmap Image", "Configuration" };
    for (int i = 0; i < 50; i++) {
        char name[32], size[16];
        wsprintfA(name, "File %02d.%s", i, i % 4 == 0 ? "txt" : i % 4 == 1 ? "exe" : i % 4 == 2 ? "bmp" : "ini");
        wsprintfA(size, "%d KB", (i * 37) % 900 + 1);
        LVITEMA it;
        memset(&it, 0, sizeof it);
        it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
        it.iItem = i;
        it.pszText = name;
        it.iImage = i % 4;
        it.lParam = i;
        int at = ListView_InsertItem(list, &it);
        ListView_SetItemText(list, at, 1, size);
        ListView_SetItemText(list, at, 2, (char *)types[i % 4]);
    }
    check(ListView_GetItemCount(list) == 50, "LVM_GETITEMCOUNT");
    LVFINDINFOA fi;
    memset(&fi, 0, sizeof fi);
    fi.flags = LVFI_STRING;
    fi.psz = "File 17.exe";
    check(ListView_FindItem(list, -1, &fi) == 17, "LVM_FINDITEM string");
    fi.flags = LVFI_PARAM;
    fi.lParam = 33;
    check(ListView_FindItem(list, -1, &fi) == 33, "LVM_FINDITEM param");
    char buf[32];
    ListView_GetItemText(list, 5, 2, buf, sizeof buf);
    check(!lstrcmpA(buf, "Application"), "LVM_GETITEMTEXT subitem");
    ListView_SetItemState(list, 3, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(list, 4, LVIS_SELECTED, LVIS_SELECTED);
    check(ListView_GetSelectedCount(list) == 2, "LVM_GETSELECTEDCOUNT");
    check(ListView_GetNextItem(list, -1, LVNI_FOCUSED) == 3, "LVNI_FOCUSED");
    check(ListView_GetNextItem(list, 3, LVNI_SELECTED) == 4, "LVNI_SELECTED");
    ListView_SortItems(list, sort_desc, 0);
    LVITEMA it;
    memset(&it, 0, sizeof it);
    it.mask = LVIF_PARAM;
    it.iItem = 0;
    ListView_GetItem(list, &it);
    check(it.lParam == 49, "LVM_SORTITEMS");
    ListView_SortItems(list, sort_desc, 0);
    /* sort back ascending */
    for (int pass = 0; pass < 1; pass++) {
        LVITEMA a;
        memset(&a, 0, sizeof a);
        a.mask = LVIF_PARAM;
        a.iItem = 49;
        ListView_GetItem(list, &a);
        check(a.lParam == 0, "LVM_SORTITEMS stable twice");
    }
    RECT r;
    check(ListView_GetItemRect(list, 0, &r, LVIR_BOUNDS) && r.bottom > r.top, "LVM_GETITEMRECT");
    ListView_SortItems(list, sort_asc, 0);
    ListView_EnsureVisible(list, 0, FALSE);
}

static void build_tab(void)
{
    tab = CreateWindowExA(0, WC_TABCONTROLA, NULL, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0, 10, 10,
                          main_wnd, (HMENU)ID_TAB, inst, NULL);
    SendMessageA(tab, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    static const char *names[] = { "Controls", "Images", "About" };
    for (int i = 0; i < 3; i++) {
        TCITEMA ti;
        memset(&ti, 0, sizeof ti);
        ti.mask = TCIF_TEXT;
        ti.pszText = (char *)names[i];
        TabCtrl_InsertItem(tab, i, &ti);
    }
    check(TabCtrl_GetItemCount(tab) == 3, "TCM_GETITEMCOUNT");
    progress = CreateWindowExA(0, PROGRESS_CLASSA, NULL, WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, main_wnd,
                               (HMENU)ID_PROGRESS, inst, NULL);
    SendMessageA(progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    SendMessageA(progress, PBM_SETPOS, 40, 0);
    SendMessageA(progress, PBM_SETSTEP, 10, 0);
    check(SendMessageA(progress, PBM_GETPOS, 0, 0) == 40, "PBM_GETPOS");
    track = CreateWindowExA(0, TRACKBAR_CLASSA, NULL, WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_AUTOTICKS, 0, 0, 10, 10,
                            main_wnd, (HMENU)ID_TRACK, inst, NULL);
    SendMessageA(track, TBM_SETRANGE, TRUE, MAKELPARAM(0, 20));
    SendMessageA(track, TBM_SETTICFREQ, 2, 0);
    SendMessageA(track, TBM_SETPOS, TRUE, 8);
    check(SendMessageA(track, TBM_GETPOS, 0, 0) == 8, "TBM_GETPOS");
    buddy = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "5", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER, 0, 0, 60, 20,
                            main_wnd, (HMENU)ID_BUDDY, inst, NULL);
    SendMessageA(buddy, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    updown = CreateUpDownControl(WS_CHILD | WS_VISIBLE | UDS_ALIGNRIGHT | UDS_SETBUDDYINT | UDS_ARROWKEYS, 0, 0, 16, 20,
                                 main_wnd, ID_UPDOWN, inst, buddy, 99, 0, 5);
    check(LOWORD(SendMessageA(updown, UDM_GETPOS, 0, 0)) == 5, "UDM_GETPOS");
    hotkey = CreateWindowExA(WS_EX_CLIENTEDGE, HOTKEY_CLASSA, NULL, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, 10,
                             main_wnd, (HMENU)ID_HOTKEY, inst, NULL);
    SendMessageA(hotkey, HKM_SETHOTKEY, MAKEWORD('K', HOTKEYF_CONTROL | HOTKEYF_ALT), 0);
    check(SendMessageA(hotkey, HKM_GETHOTKEY, 0, 0) == MAKEWORD('K', HOTKEYF_CONTROL | HOTKEYF_ALT), "HKM_GETHOTKEY");
    tablabel = CreateWindowExA(0, "Static", "Infinity 95 common controls test: COMCTL32 4.00 and COMDLG32.",
                               WS_CHILD, 0, 0, 10, 10, main_wnd, (HMENU)ID_TABLABEL, inst, NULL);
    SendMessageA(tablabel, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    static const char *names2[] = { "Progress:", "Trackbar:", "Up-down with buddy:", "Hot key:" };
    for (int i = 0; i < 4; i++) {
        labels[i] = CreateWindowExA(0, "Static", names2[i], WS_CHILD, 0, 0, 10, 10, main_wnd, (HMENU)(INT_PTR)(400 + i),
                                    inst, NULL);
        SendMessageA(labels[i], WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    }
    imgbox = CreateWindowExA(0, "Static", NULL, WS_CHILD | SS_OWNERDRAW, 0, 0, 10, 10, main_wnd, (HMENU)410, inst, NULL);
    HWND anim = CreateWindowExA(0, ANIMATE_CLASSA, NULL, WS_CHILD, 0, 0, 10, 10, main_wnd, (HMENU)ID_ANIM, inst, NULL);
    check(!SendMessageA(anim, ACM_OPENA, 0, (LPARAM)"CLOCK.AVI"), "ACM_OPEN refuses gracefully");
}

static void build_buttons(void)
{
    static const char *labels[] = { "&Open...", "&Save As...", "&Color...", "&Font...", "F&ind...", "&Replace...",
                                    "&Print...", "Propert&ies...", "&Wizard...", "S&tep" };
    for (int i = 0; i < 10; i++) {
        btns[i] = CreateWindowExA(0, "Button", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10,
                                  10, main_wnd, (HMENU)(INT_PTR)(ID_BTN_OPEN + i), inst, NULL);
        SendMessageA(btns[i], WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
    }
}

static void show_tab_page(void)
{
    int sel = TabCtrl_GetCurSel(tab);
    int show0 = sel == 0 ? SW_SHOW : SW_HIDE;
    ShowWindow(progress, show0);
    ShowWindow(track, show0);
    ShowWindow(buddy, show0);
    ShowWindow(updown, show0);
    ShowWindow(hotkey, show0);
    for (int i = 0; i < 4; i++)
        ShowWindow(labels[i], show0);
    ShowWindow(imgbox, sel == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(tablabel, sel == 2 ? SW_SHOW : SW_HIDE);
}

static RECT tab_area;

static void layout(void)
{
    RECT rc;
    GetClientRect(main_wnd, &rc);
    SendMessageA(toolbar, TB_AUTOSIZE, 0, 0);
    SendMessageA(status, WM_SIZE, 0, 0);
    RECT tr, sr;
    GetWindowRect(toolbar, &tr);
    GetWindowRect(status, &sr);
    int top = tr.bottom - tr.top, bottom = rc.bottom - (sr.bottom - sr.top);
    int parts[3] = { rc.right / 2, rc.right * 3 / 4, -1 };
    SendMessageA(status, SB_SETPARTS, 3, (LPARAM)parts);
    int right_w = 250, tree_w = 170;
    int bh = 24, brow = 2;
    int btn_top = bottom - brow * (bh + 4) - 2;
    MoveWindow(tree, 4, top + 4, tree_w, btn_top - top - 8, TRUE);
    MoveWindow(list, 4 + tree_w + 4, top + 4, rc.right - tree_w - right_w - 16, btn_top - top - 8, TRUE);
    int tx = rc.right - right_w - 4;
    MoveWindow(tab, tx, top + 4, right_w, btn_top - top - 8, TRUE);
    RECT d;
    GetWindowRect(tab, &d);
    MapWindowPoints(NULL, main_wnd, (POINT *)&d, 2);
    TabCtrl_AdjustRect(tab, FALSE, &d);
    tab_area = d;
    int x = d.left + 8, y = d.top + 8, w = d.right - d.left - 16;
    MoveWindow(progress, x, y + 16, w, 18, TRUE);
    MoveWindow(track, x, y + 60, w, 30, TRUE);
    MoveWindow(buddy, x, y + 116, 70, 21, TRUE);
    SendMessageA(updown, UDM_SETBUDDY, (WPARAM)buddy, 0);
    MoveWindow(hotkey, x, y + 162, w, 21, TRUE);
    MoveWindow(tablabel, x, y + 8, w, 60, TRUE);
    static const int offs[] = { 2, 46, 102, 148 };
    for (int i = 0; i < 4; i++)
        MoveWindow(labels[i], x, y + offs[i], w, 14, TRUE);
    MoveWindow(imgbox, x, y, w, d.bottom - d.top - 16, TRUE);
    int bw = (rc.right - 8 - 4 * 4) / 5;
    for (int i = 0; i < 10; i++)
        MoveWindow(btns[i], 4 + (i % 5) * (bw + 4), btn_top + (i / 5) * (bh + 4), bw, bh, TRUE);
}

/* the image lists: every image normal, selected, focused and as its mask, then the large ones */
static void paint_images(HDC dc, const RECT *r)
{
    FillRect(dc, r, GetSysColorBrush(COLOR_3DFACE));
    int x = r->left, y = r->top;
    for (int i = 0; i < ImageList_GetImageCount(il_small); i++) {
        ImageList_Draw(il_small, i, dc, x + i * 20, y, ILD_NORMAL);
        ImageList_Draw(il_small, i, dc, x + i * 20, y + 20, ILD_SELECTED);
        ImageList_Draw(il_small, i, dc, x + i * 20, y + 40, ILD_FOCUS);
        ImageList_Draw(il_small, i, dc, x + i * 20, y + 60, ILD_MASK);
    }
    for (int i = 0; i < ImageList_GetImageCount(il_large); i++)
        ImageList_Draw(il_large, i, dc, x + (i % 4) * 40, y + 84 + (i / 4) * 40, ILD_TRANSPARENT);
}

/* ------------------------------------------------------------------ API checks with no window */
static int CALLBACK cmp_int(void *a, void *b, LPARAM lp) { return (int)(INT_PTR)a - (int)(INT_PTR)b; }

static void api_checks(void)
{
    HDPA d = DPA_Create(4);
    static const int vals[] = { 5, 3, 9, 1, 7 };
    for (int i = 0; i < 5; i++)
        DPA_InsertPtr(d, DPA_APPEND, (void *)(INT_PTR)vals[i]);
    DPA_Sort(d, cmp_int, 0);
    check(DPA_GetPtrCount(d) == 5 && (INT_PTR)DPA_GetPtr(d, 0) == 1 && (INT_PTR)DPA_GetPtr(d, 4) == 9, "DPA_Sort");
    check(DPA_Search(d, (void *)7, 0, cmp_int, 0, DPAS_SORTED) == 3, "DPA_Search sorted");
    DPA_DeletePtr(d, 0);
    check((INT_PTR)DPA_GetPtr(d, 0) == 3, "DPA_DeletePtr");
    DPA_Destroy(d);
    HDSA s = DSA_Create(sizeof(POINT), 2);
    POINT p = { 1, 2 }, q = { 3, 4 }, r;
    DSA_InsertItem(s, 0, &p);
    DSA_InsertItem(s, DA_LAST, &q);
    check(DSA_GetItem(s, 1, &r) && r.x == 3 && r.y == 4, "DSA_GetItem");
    DSA_Destroy(s);
    HIMAGELIST il = ImageList_Create(16, 16, ILC_MASK, 2, 2);
    HBITMAP bm = CreateBitmap(48, 16, 1, 32, NULL);
    check(ImageList_Add(il, bm, NULL) == 0 && ImageList_GetImageCount(il) == 3, "ImageList_Add three images");
    ImageList_Remove(il, 1);
    check(ImageList_GetImageCount(il) == 2, "ImageList_Remove");
    int cx, cy;
    check(ImageList_GetIconSize(il, &cx, &cy) && cx == 16 && cy == 16, "ImageList_GetIconSize");
    HIMAGELIST dup = ImageList_Duplicate(il);
    check(ImageList_GetImageCount(dup) == 2, "ImageList_Duplicate");
    HIMAGELIST m = ImageList_Merge(il, 0, il, 1, 4, 4);
    int mx = 0, my = 0;
    ImageList_GetIconSize(m, &mx, &my);
    check(mx == 20 && my == 20, "ImageList_Merge size");
    HICON ic = ImageList_GetIcon(il, 0, ILD_NORMAL);
    check(ic != NULL, "ImageList_GetIcon");
    DestroyIcon(ic);
    ImageList_Destroy(m);
    ImageList_Destroy(dup);
    ImageList_Destroy(il);
    DeleteObject(bm);
    char *str = NULL;
    Str_SetPtrA(&str, "hello");
    check(str && !lstrcmpA(str, "hello"), "Str_SetPtrA");
    Str_SetPtrA(&str, NULL);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_WIN95_CLASSES };
    check(InitCommonControlsEx(&icc), "InitCommonControlsEx");
    WNDCLASSA wc;
    static const char *classes[] = { TOOLBARCLASSNAMEA, STATUSCLASSNAMEA, TOOLTIPS_CLASSA, PROGRESS_CLASSA,
                                     TRACKBAR_CLASSA, UPDOWN_CLASSA, WC_LISTVIEWA, WC_TREEVIEWA, WC_HEADERA,
                                     WC_TABCONTROLA, HOTKEY_CLASSA, ANIMATE_CLASSA };
    for (unsigned i = 0; i < sizeof classes / sizeof *classes; i++) {
        char what[64];
        wsprintfA(what, "class %s registered", classes[i]);
        check(GetClassInfoA(NULL, classes[i], &wc) || GetClassInfoA(GetModuleHandleA("COMCTL32.DLL"), classes[i], &wc),
              what);
    }
}

/* COMDLG32 behaviour that needs no clicking */
static void comdlg_checks(void)
{
    typedef DWORD(WINAPI * E)(void);
    E err = (E)dlgfn("CommDlgExtendedError");
    check(err != NULL, "COMDLG32 loads");
    if (!err)
        return;
    typedef short(WINAPI * GFT)(LPCSTR, LPSTR, WORD);
    GFT gft = (GFT)dlgfn("GetFileTitleA");
    char t[32];
    check(gft && gft("C:\\DIR\\FILE.TXT", t, sizeof t) == 0 && !lstrcmpA(t, "FILE.TXT"), "GetFileTitleA");
    check(gft && gft("C:\\DIR\\FILE.TXT", t, 3) == 9, "GetFileTitleA size needed");
    typedef BOOL(WINAPI * PD)(LPPRINTDLGA);
    PD pd = (PD)dlgfn("PrintDlgA");
    PRINTDLGA p;
    memset(&p, 0, sizeof p);
    p.lStructSize = sizeof p;
    p.Flags = PD_RETURNDEFAULT;
    check(pd && !pd(&p) && err() == PDERR_NODEFAULTPRN, "PrintDlgA no default printer");
    p.lStructSize = 12;
    check(pd && !pd(&p) && err() == CDERR_STRUCTSIZE, "PrintDlgA structure size");
    typedef BOOL(WINAPI * PS)(LPPAGESETUPDLGA);
    PS ps = (PS)dlgfn("PageSetupDlgA");
    PAGESETUPDLGA g;
    memset(&g, 0, sizeof g);
    g.lStructSize = sizeof g;
    g.Flags = PSD_RETURNDEFAULT;
    check(ps && !ps(&g) && err() == PDERR_NODEFAULTPRN, "PageSetupDlgA no default printer");
    typedef BOOL(WINAPI * CC)(LPCHOOSECOLORA);
    CC cc = (CC)dlgfn("ChooseColorA");
    CHOOSECOLORA c;
    memset(&c, 0, sizeof c);
    c.lStructSize = 4;
    check(cc && !cc(&c) && err() == CDERR_STRUCTSIZE, "ChooseColorA structure size");
    typedef BOOL(WINAPI * OF)(LPOPENFILENAMEA);
    OF of = (OF)dlgfn("GetOpenFileNameA");
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = 8;
    check(of && !of(&o) && err() == CDERR_STRUCTSIZE, "GetOpenFileNameA structure size");
    typedef HWND(WINAPI * FT)(LPFINDREPLACEA);
    FT ft = (FT)dlgfn("FindTextA");
    FINDREPLACEA f;
    memset(&f, 0, sizeof f);
    f.lStructSize = sizeof f;
    f.hwndOwner = main_wnd;
    f.lpstrFindWhat = find_what;
    f.wFindWhatLen = 0;
    check(ft && !ft(&f) && err() == FRERR_BUFFERLENGTHZERO, "FindTextA zero buffer");
    f.wFindWhatLen = sizeof find_what;
    f.Flags = FR_DOWN | FR_MATCHCASE;
    HWND d = ft ? ft(&f) : NULL;
    check(d != NULL, "FindTextA creates the dialog");
    if (d) {
        find_reports = 0;
        SendMessageA(d, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)GetDlgItem(d, IDOK));
        check(find_reports == 1 && (last_find_flags & FR_FINDNEXT) && (last_find_flags & FR_DOWN) &&
                  (last_find_flags & FR_MATCHCASE),
              "Find Next reports FR_FINDNEXT to the owner");
        SendMessageA(d, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)GetDlgItem(d, IDCANCEL));
        check(find_reports == 2 && (last_find_flags & FR_DIALOGTERM) && !IsWindow(d), "Cancel reports FR_DIALOGTERM");
    }
}

static void list_view_mode(int cmd)
{
    DWORD v = cmd == CMD_LARGE ? LVS_ICON : cmd == CMD_SMALL ? LVS_SMALLICON : cmd == CMD_LIST ? LVS_LIST : LVS_REPORT;
    DWORD st = GetWindowLongA(list, GWL_STYLE);
    SetWindowLongA(list, GWL_STYLE, (st & ~LVS_TYPEMASK) | v);
    InvalidateRect(list, NULL, TRUE);
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == find_msg && find_msg) {
        FINDREPLACEA *f = (FINDREPLACEA *)lp;
        char s[200];
        last_find_flags = f->Flags;
        find_reports++;
        if (f->Flags & FR_DIALOGTERM) {
            find_dlg = NULL;
            lstrcpyA(s, "Find dialog closed");
        } else
            wsprintfA(s, "%s \"%s\"%s%s%s -> \"%s\"",
                      f->Flags & FR_REPLACEALL ? "Replace all" : f->Flags & FR_REPLACE ? "Replace" : "Find next",
                      f->lpstrFindWhat, f->Flags & FR_MATCHCASE ? " case" : "", f->Flags & FR_WHOLEWORD ? " word" : "",
                      f->Flags & FR_DOWN ? " down" : " up", f->lpstrReplaceWith ? f->lpstrReplaceWith : "");
        status_text(s);
        logf("CCTEST: %s", s);
        return 0;
    }
    switch (msg) {
    case WM_CREATE:
        main_wnd = h;
        build_image_lists();
        build_toolbar();
        status = CreateStatusWindowA(WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, "Ready", h, ID_STATUS);
        build_tree();
        build_list();
        build_tab();
        build_buttons();
        /* new children go to the bottom of the z-order: put the tab control under its page controls */
        SetWindowPos(tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
        if (di->hwndItem == imgbox)
            paint_images(di->hDC, &di->rcItem);
        return TRUE;
    }
    case WM_NOTIFY: {
        NMHDR *nm = (NMHDR *)lp;
        char s[200] = "";
        switch (nm->code) {
        case TTN_NEEDTEXTA: {
            NMTTDISPINFOA *di = (NMTTDISPINFOA *)lp;
            static const char *tips[] = { "New", "Open", "Save", "Cut", "Copy", "Paste", "Print", "Help", "Large Icons",
                                          "Small Icons", "List", "Details" };
            int id = (int)nm->idFrom - CMD_NEW;
            if (id >= 0 && id < 12)
                lstrcpyA(di->szText, tips[id]);
            return 0;
        }
        case TVN_SELCHANGEDA: {
            NMTREEVIEWA *tv = (NMTREEVIEWA *)lp;
            char t[64];
            TVITEMA it;
            memset(&it, 0, sizeof it);
            it.mask = TVIF_TEXT;
            it.hItem = tv->itemNew.hItem;
            it.pszText = t;
            it.cchTextMax = sizeof t;
            TreeView_GetItem(tree, &it);
            wsprintfA(s, "Tree: selected %s (%s)", t,
                      tv->action == TVC_BYMOUSE ? "mouse" : tv->action == TVC_BYKEYBOARD ? "keyboard" : "program");
            break;
        }
        case TVN_ITEMEXPANDEDA:
            wsprintfA(s, "Tree: %s", ((NMTREEVIEWA *)lp)->action == TVE_EXPAND ? "expanded" : "collapsed");
            break;
        case TVN_ENDLABELEDITA: {
            NMTVDISPINFOA *di = (NMTVDISPINFOA *)lp;
            return di->item.pszText != NULL;
        }
        case LVN_ITEMCHANGED: {
            NMLISTVIEW *lv = (NMLISTVIEW *)lp;
            if ((lv->uChanged & LVIF_STATE) && (lv->uNewState & LVIS_SELECTED) && !(lv->uOldState & LVIS_SELECTED)) {
                char t[64];
                ListView_GetItemText(list, lv->iItem, 0, t, sizeof t);
                wsprintfA(s, "List: selected %s (%d selected)", t, ListView_GetSelectedCount(list));
            }
            break;
        }
        case LVN_COLUMNCLICK:
            wsprintfA(s, "List: column %d clicked", ((NMLISTVIEW *)lp)->iSubItem);
            break;
        case LVN_ENDLABELEDITA: {
            NMLVDISPINFOA *di = (NMLVDISPINFOA *)lp;
            return di->item.pszText != NULL;
        }
        case NM_DBLCLK:
            if (nm->hwndFrom == list)
                wsprintfA(s, "List: double-click on %d", ((NMITEMACTIVATE *)lp)->iItem);
            break;
        case TCN_SELCHANGE:
            show_tab_page();
            wsprintfA(s, "Tab: page %d", TabCtrl_GetCurSel(tab));
            break;
        case UDN_DELTAPOS:
            wsprintfA(s, "Up-down: %d delta %d", ((NMUPDOWN *)lp)->iPos, ((NMUPDOWN *)lp)->iDelta);
            break;
        }
        if (s[0]) {
            status_text(s);
            logf("CCTEST: %s", s);
        }
        return 0;
    }
    case WM_HSCROLL:
        if ((HWND)lp == track) {
            char s[64];
            int pos = SendMessageA(track, TBM_GETPOS, 0, 0);
            wsprintfA(s, "Trackbar: %d", pos);
            SendMessageA(status, SB_SETTEXTA, 1, (LPARAM)s);
            SendMessageA(progress, PBM_SETPOS, pos * 5, 0);
        }
        return 0;
    case WM_VSCROLL:
        if ((HWND)lp == updown) {
            char s[64];
            wsprintfA(s, "Up-down: %d", (short)HIWORD(wp));
            SendMessageA(status, SB_SETTEXTA, 2, (LPARAM)s);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_BTN_OPEN:
        case CMD_OPEN:
            do_open(FALSE);
            break;
        case ID_BTN_SAVE:
        case CMD_SAVE:
            do_open(TRUE);
            break;
        case ID_BTN_COLOR:
            do_color();
            break;
        case ID_BTN_FONT:
            do_font();
            break;
        case ID_BTN_FIND:
            do_find(FALSE);
            break;
        case ID_BTN_REPLACE:
            do_find(TRUE);
            break;
        case ID_BTN_PRINT:
        case CMD_PRINT:
            do_print();
            break;
        case ID_BTN_SHEET:
            run_sheet(FALSE);
            break;
        case ID_BTN_WIZARD:
            run_sheet(TRUE);
            break;
        case ID_BTN_STEP:
            SendMessageA(progress, PBM_STEPIT, 0, 0);
            break;
        case CMD_LARGE:
        case CMD_SMALL:
        case CMD_LIST:
        case CMD_DETAILS:
            list_view_mode(LOWORD(wp));
            break;
        default:
            if (LOWORD(wp) >= CMD_NEW && LOWORD(wp) <= CMD_DETAILS) {
                char s[64];
                wsprintfA(s, "Toolbar command %d", LOWORD(wp));
                status_text(s);
                logf("CCTEST: %s", s);
            }
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmd, int show)
{
    inst = hi;
    InfUserStartSystem(NULL);
    InitCommonControls();
    find_msg = RegisterWindowMessageA(FINDMSGSTRINGA);
    api_checks();
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = hi;
    wc.hIcon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_3DFACE + 1);
    wc.lpszClassName = "CCTest";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, "CCTest", "Infinity 95 - Common Controls Test", WS_OVERLAPPEDWINDOW, 20, 20, 900, 600,
                             NULL, NULL, hi, NULL);
    ShowWindow(h, SW_SHOWNORMAL);
    UpdateWindow(h);
    show_tab_page();
    comdlg_checks();
    logf("CCTEST: %d passed, %d failed", passed, failed);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (find_dlg && IsDialogMessageA(find_dlg, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}
