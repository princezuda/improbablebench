/* Infinity Web (WEB.EXE): the window. Toolbar (Back, Forward, Stop, Reload,
 * Home), address bar, the page view, and a status bar with the link under
 * the mouse, the security state and the download progress. Pages load on
 * worker threads (net.c) and come back as posted messages tagged with a
 * generation number, so a slow or dead server never freezes the window and
 * a stale answer is simply dropped. Errors (a name that does not resolve, a
 * refused connection, a timeout, a bad file name) become an error page,
 * never a hang.
 *
 *   WEB.EXE [url | file]      no argument: the start page */
#include "web.h"
#include <commdlg.h>
#include <wininet.h>

#define APP_NAME "Infinity Web"
#define HOME_URL "file:///C:/INFINITY/WEB/START.HTM"
#define DOWNLOADS "C:\\INFINITY\\WEB\\DOWNLOADS"

enum {
    ID_BACK = 100, ID_FWD, ID_STOP, ID_RELOAD, ID_HOME, ID_GO, ID_ADDR,
    ID_OPENLOC = 200, ID_OPENFILE, ID_SAVEAS, ID_EXIT, ID_FIND, ID_FINDNEXT, ID_SOURCE, ID_INFO, ID_ABOUT,
    ID_COPYURL,
};
#define T_REFRESH 1
#define T_RELAYOUT 2
#define TOOLBAR_H 30
#define STATUS_H 20

static HINSTANCE g_inst;
static HWND g_main, g_view, g_addr, g_btn[6], g_findwnd, g_findedit;
static HFONT g_ui_font;
static HCURSOR g_hand, g_arrow;
static page *g_page;
static struct result *g_raw;    /* what the current page was made from (view source, save) */
static int g_gen, g_loading, g_scroll, g_hover = -1, g_source_mode;
static char g_status[URL_MAX + 64], g_sec[256];
static int g_secure, g_unverified;
static DWORD g_got, g_total;
static char g_find[128];
static WNDPROC g_addr_proc, g_find_proc;

/* history */
#define HIST_MAX 100
static struct {
    char url[URL_MAX];
    int scroll;
} hist[HIST_MAX];
static int hist_n, hist_pos = -1;

/* the navigation in flight */
static int pend_mode;           /* 0 new, 1 history move, 2 reload */
static int pend_scroll;
static char pend_frag[256];

/* ------------------------------------------------------------------ small helpers */
static void set_status(const char *s)
{
    scpy(g_status, s ? s : "", sizeof g_status);
    RECT r;
    GetClientRect(g_main, &r);
    r.top = r.bottom - STATUS_H;
    InvalidateRect(g_main, &r, FALSE);
}

static int view_h(void)
{
    RECT r;
    GetClientRect(g_view, &r);
    return r.bottom;
}

static void update_buttons(void)
{
    EnableWindow(g_btn[0], hist_pos > 0);
    EnableWindow(g_btn[1], hist_pos >= 0 && hist_pos < hist_n - 1);
    EnableWindow(g_btn[2], g_loading);
}

static void update_scrollbar(void)
{
    int h = view_h(), total = g_page ? g_page->height : 0;
    int maxs = total > h ? total - h : 0;
    if (g_scroll > maxs)
        g_scroll = maxs;
    if (g_scroll < 0)
        g_scroll = 0;
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = total > 0 ? total - 1 : 0;
    si.nPage = h > 0 ? h : 1;
    si.nPos = g_scroll;
    SetScrollInfo(g_view, SB_VERT, &si, TRUE);
}

static void scroll_to(int y)
{
    g_scroll = y;
    update_scrollbar();
    InvalidateRect(g_view, NULL, FALSE);
}

static void layout_current(void)
{
    if (!g_page)
        return;
    RECT rc;
    GetClientRect(g_view, &rc);
    HDC dc = GetDC(g_view);
    page_layout(g_page, rc.right > 60 ? rc.right : 60, dc);
    ReleaseDC(g_view, dc);
    update_scrollbar();
    InvalidateRect(g_view, NULL, FALSE);
}

static void set_title(void)
{
    char t[400];
    const char *name = g_page && g_page->d && g_page->d->title[0] ? g_page->d->title : g_page ? g_page->url : "";
    if (*name)
        rtl_snprintf(t, sizeof t, "%s - %s", name, APP_NAME);
    else
        scpy(t, APP_NAME, sizeof t);
    SetWindowTextA(g_main, t);
}

/* HTML-escape into out */
static int esc(char *out, int o, int max, const char *s)
{
    for (; *s && o < max - 8; s++) {
        const char *r = NULL;
        switch (*s) {
        case '<': r = "&lt;"; break;
        case '>': r = "&gt;"; break;
        case '&': r = "&amp;"; break;
        case '"': r = "&quot;"; break;
        }
        if (r)
            while (*r)
                out[o++] = *r++;
        else
            out[o++] = *s;
    }
    out[o] = 0;
    return o;
}

/* ------------------------------------------------------------------ showing a document */
static void show_doc(doc *d, const char *url, int source)
{
    page_free(g_page);
    find_hilite = -1;
    g_hover = -1;
    g_page = page_new(d, url);
    g_page->source = source;
    layout_current();
    int y = 0;
    if (pend_mode == 1 || pend_mode == 2)
        y = pend_scroll;
    if (pend_frag[0]) {
        int a = page_anchor_y(g_page, pend_frag);
        if (a >= 0)
            y = a;
    }
    scroll_to(y);
    set_title();
    net_images(g_main, g_gen, g_page);
    KillTimer(g_main, T_REFRESH);
    if (d && d->refresh_secs >= 0 && d->refresh_url[0] && !source)
        SetTimer(g_main, T_REFRESH, (d->refresh_secs > 0 ? d->refresh_secs : 1) * 1000, NULL);
}

static void show_html_text(const char *html, const char *url)
{
    doc *d = html_parse((const u8 *)html, slen(html), "windows-1252", url, 0);
    show_doc(d, url, 0);
}

static void show_error(const char *url, const char *what, DWORD code)
{
    static char h[4096];
    int o = rtl_snprintf(h, sizeof h,
                         "<html><head><title>Cannot open the page</title></head><body bgcolor=\"#FFFFFF\">"
                         "<h2>Infinity Web cannot open this page</h2><p><b>");
    o = esc(h, o, sizeof h, url);
    o += rtl_snprintf(h + o, sizeof h - o, "</b></p><p>");
    o = esc(h, o, sizeof h, what);
    if (code)
        o += rtl_snprintf(h + o, sizeof h - o, " (error %u)", (unsigned)code);
    rtl_snprintf(h + o, sizeof h - o,
                 "</p><ul><li>Check the address for typing mistakes.</li>"
                 "<li>Make sure the computer is connected to the network (the tray icon shows it).</li>"
                 "<li>The server may be busy or down: press <b>Reload</b> to try again.</li></ul>"
                 "<p><a href=\"" HOME_URL "\">Go to the start page</a></p></body></html>");
    show_html_text(h, url);
}

static void push_history(const char *url)
{
    if (hist_pos >= 0 && hist_pos < HIST_MAX)
        hist[hist_pos].scroll = g_scroll;
    if (hist_pos >= 0 && !lstrcmpA(hist[hist_pos].url, url))
        return;
    hist_n = hist_pos + 1;
    if (hist_n >= HIST_MAX) {
        memmove(&hist[0], &hist[1], (HIST_MAX - 1) * sizeof hist[0]);
        hist_n = HIST_MAX - 1;
    }
    scpy(hist[hist_n].url, url, URL_MAX);
    hist[hist_n].scroll = 0;
    hist_pos = hist_n++;
}

static const char *file_name_of(const char *url, char *out, int max)
{
    const char *q = url;
    for (const char *p = url; *p && *p != '?' && *p != '#'; p++)
        if (*p == '/' || *p == '\\')
            q = p + 1;
    int n = 0;
    while (q[n] && q[n] != '?' && q[n] != '#' && n < max - 1) {
        char c = q[n];
        out[n] = (c == ':' || c == '*' || c == '"' || c == '<' || c == '>' || c == '|') ? '_' : c;
        n++;
    }
    out[n] = 0;
    if (!n)
        scpy(out, "download.bin", max);
    return out;
}

static void on_done(struct result *r)
{
    g_loading = 0;
    g_got = g_total = 0;
    update_buttons();
    if (r->cancelled) {
        set_status("Stopped.");
        free_result(r);
        return;
    }
    if (pend_mode == 0)
        push_history(r->url);
    else if (hist_pos >= 0)
        scpy(hist[hist_pos].url, r->url, URL_MAX);
    SetWindowTextA(g_addr, r->url);
    g_secure = r->secure;
    g_unverified = r->secure && (r->secflags & (SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                                                SECURITY_FLAG_IGNORE_CERT_DATE_INVALID));
    scpy(g_sec, r->tls, sizeof g_sec);
    if (r->error) {
        free_result(g_raw);
        g_raw = NULL;
        show_error(r->url, r->errtext[0] ? r->errtext : "The page could not be loaded.", r->error);
        set_status("Error.");
        free_result(r);
        update_buttons();
        return;
    }
    char ct[128];
    scpy(ct, r->ctype, sizeof ct);
    for (char *p = ct; *p; p++)
        if (*p >= 'A' && *p <= 'Z')
            *p += 32;
    int n = slen(r->url);
    char lower[16] = "";
    for (int i = n - 1, k = 0; i >= 0 && k < 15 && r->url[i] != '.' && r->url[i] != '/'; i--, k++)
        ;
    const char *dot = r->url + n;
    while (dot > r->url && dot[-1] != '.' && dot[-1] != '/')
        dot--;
    if (dot > r->url && dot[-1] == '.')
        scpy(lower, dot, sizeof lower);
    for (char *p = lower; *p; p++)
        if (*p >= 'A' && *p <= 'Z')
            *p += 32;
    int is_html = sistr(ct, "html") != NULL || (!ct[0] && (!lstrcmpA(lower, "htm") || !lstrcmpA(lower, "html")));
    int is_text = sistr(ct, "text/") != NULL || (!ct[0] && (!lstrcmpA(lower, "txt") || !lstrcmpA(lower, "log") ||
                                                           !lstrcmpA(lower, "ini") || !lstrcmpA(lower, "bat") ||
                                                           !lstrcmpA(lower, "bas")));
    int is_image = sineq(ct, "image/", 6) ||
                   (!ct[0] && (!lstrcmpA(lower, "png") || !lstrcmpA(lower, "gif") || !lstrcmpA(lower, "jpg") ||
                               !lstrcmpA(lower, "jpeg") || !lstrcmpA(lower, "bmp") || !lstrcmpA(lower, "webp")));
    free_result(g_raw);
    g_raw = r;
    if (g_source_mode && (is_html || is_text)) {
        show_doc(html_parse(r->data, r->len, r->charset, r->url, 1), r->url, 1);
    } else if (is_html) {
        show_doc(html_parse(r->data, r->len, r->charset, r->url, 0), r->url, 0);
    } else if (is_text) {
        show_doc(html_parse(r->data, r->len, r->charset, r->url, 1), r->url, 0);
    } else if (is_image) {
        static char h[URL_MAX * 2 + 200];
        char name[MAX_PATH];
        int o = rtl_snprintf(h, sizeof h, "<html><head><title>");
        o = esc(h, o, sizeof h, file_name_of(r->url, name, sizeof name));
        o += rtl_snprintf(h + o, sizeof h - o, "</title></head><body><img src=\"");
        o = esc(h, o, sizeof h, r->url);
        rtl_snprintf(h + o, sizeof h - o, "\"></body></html>");
        show_html_text(h, r->url);
    } else {
        /* a file the browser cannot show: keep it in the downloads folder */
        char name[MAX_PATH], path[MAX_PATH];
        CreateDirectoryA("C:\\INFINITY\\WEB", NULL);
        CreateDirectoryA(DOWNLOADS, NULL);
        rtl_snprintf(path, sizeof path, "%s\\%s", DOWNLOADS, file_name_of(r->url, name, sizeof name));
        HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD wr = 0;
        BOOL ok = f != INVALID_HANDLE_VALUE && WriteFile(f, r->data, r->len, &wr, NULL) && wr == (DWORD)r->len;
        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
        static char h[4096];
        int o = rtl_snprintf(h, sizeof h, "<html><head><title>Download</title></head><body><h2>%s</h2><p>",
                             ok ? "File downloaded" : "The file could not be saved");
        o = esc(h, o, sizeof h, r->url);
        o += rtl_snprintf(h + o, sizeof h - o, " (%d bytes, %s)</p>", r->len, ct[0] ? ct : "unknown type");
        if (ok) {
            o += rtl_snprintf(h + o, sizeof h - o, "<p>Saved as <b>");
            o = esc(h, o, sizeof h, path);
            o += rtl_snprintf(h + o, sizeof h - o, "</b>.</p>");
        }
        rtl_snprintf(h + o, sizeof h - o, "</body></html>");
        show_html_text(h, r->url);
    }
    char s[400];
    if (g_secure)
        rtl_snprintf(s, sizeof s, "Done (%d bytes). %s", r->len, g_unverified ? "Certificate NOT verified." : "");
    else
        rtl_snprintf(s, sizeof s, "Done (%d bytes).", r->len);
    set_status(s);
    update_buttons();
}

/* go somewhere: mode 0 new page, 1 history move (scroll restored), 2 reload */
static void navigate(const char *url, int mode)
{
    if (!url || !*url)
        return;
    if (sineq(url, "javascript:", 11)) {
        set_status("Scripts are not run by Infinity Web.");
        return;
    }
    if (sineq(url, "mailto:", 7)) {
        set_status("There is no mail program in Infinity 95 yet.");
        return;
    }
    char base[URL_MAX];
    const char *frag = NULL;
    url_strip_fragment(url, base, sizeof base, &frag);
    /* a jump inside the page that is already shown */
    if (mode == 0 && frag && g_page && !g_loading) {
        char cur[URL_MAX];
        url_strip_fragment(g_page->url, cur, sizeof cur, NULL);
        if (!lstrcmpA(cur, base)) {
            push_history(url);
            int y = page_anchor_y(g_page, frag);
            scroll_to(y >= 0 ? y : 0);
            SetWindowTextA(g_addr, url);
            update_buttons();
            return;
        }
    }
    if (mode != 2 && hist_pos >= 0)
        hist[hist_pos].scroll = g_scroll;
    pend_mode = mode;
    pend_scroll = mode == 1 && hist_pos >= 0 ? hist[hist_pos].scroll : mode == 2 ? g_scroll : 0;
    scpy(pend_frag, frag ? frag : "", sizeof pend_frag);
    g_gen++;
    g_loading = 1;
    g_got = g_total = 0;
    SetWindowTextA(g_addr, url);
    char s[URL_MAX + 32];
    rtl_snprintf(s, sizeof s, "Opening %s ...", base);
    set_status(s);
    update_buttons();
    net_start(g_main, g_gen, base, mode == 2);
}

static void go_history(int delta)
{
    int t = hist_pos + delta;
    if (t < 0 || t >= hist_n)
        return;
    hist[hist_pos].scroll = g_scroll;
    hist_pos = t;
    navigate(hist[t].url, 1);
}

static void go_address(void)
{
    char text[URL_MAX], url[URL_MAX];
    GetWindowTextA(g_addr, text, sizeof text);
    url_from_input(text, url, sizeof url);
    if (url[0]) {
        g_source_mode = 0;
        navigate(url, 0);
        SetFocus(g_view);
    }
}

/* ------------------------------------------------------------------ find */
static void find_next(void)
{
    if (!g_page || !g_find[0])
        return;
    int y = 0;
    int i = page_find(g_page, g_find, find_hilite, &y);
    if (i < 0) {
        char m[200];
        rtl_snprintf(m, sizeof m, "Cannot find \"%s\".", g_find);
        MessageBoxA(g_findwnd ? g_findwnd : g_main, m, APP_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    }
    find_hilite = i;
    int h = view_h();
    if (y < g_scroll || y > g_scroll + h - 30)
        scroll_to(y - h / 3);
    InvalidateRect(g_view, NULL, FALSE);
}

static LRESULT CALLBACK find_edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        GetWindowTextA(h, g_find, sizeof g_find);
        find_next();
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        DestroyWindow(g_findwnd);
        return 0;
    }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27))
        return 0;
    return CallWindowProcA(g_find_proc, h, msg, wp, lp);
}

static LRESULT CALLBACK find_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) == 1) {
            GetWindowTextA(g_findedit, g_find, sizeof g_find);
            find_next();
        } else if (LOWORD(wp) == 2)
            DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_findwnd = NULL;
        g_findedit = NULL;
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void find_open(void)
{
    if (g_findwnd) {
        SetFocus(g_findedit);
        return;
    }
    RECT r;
    GetWindowRect(g_main, &r);
    g_findwnd = CreateWindowExA(WS_EX_TOOLWINDOW, "InfWebFind", "Find", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                r.left + 80, r.top + 100, 330, 80, g_main, NULL, g_inst, NULL);
    CreateWindowExA(0, "STATIC", "Find what:", WS_CHILD | WS_VISIBLE, 8, 12, 64, 16, g_findwnd, NULL, g_inst, NULL);
    g_findedit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", g_find, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                 76, 9, 150, 22, g_findwnd, (HMENU)3, g_inst, NULL);
    HWND b1 = CreateWindowExA(0, "BUTTON", "&Find Next", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 234, 8,
                              80, 24, g_findwnd, (HMENU)1, g_inst, NULL);
    HWND b2 = CreateWindowExA(0, "BUTTON", "Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 234, 34, 80, 22, g_findwnd,
                              (HMENU)2, g_inst, NULL);
    SendMessageA(g_findedit, WM_SETFONT, (WPARAM)g_ui_font, 0);
    SendMessageA(b1, WM_SETFONT, (WPARAM)g_ui_font, 0);
    SendMessageA(b2, WM_SETFONT, (WPARAM)g_ui_font, 0);
    g_find_proc = (WNDPROC)SetWindowLongA(g_findedit, GWL_WNDPROC, (LONG)find_edit_proc);
    SendMessageA(g_findedit, EM_SETSEL, 0, -1);
    SetFocus(g_findedit);
}

/* ------------------------------------------------------------------ file dialogs (COMDLG32, loaded on demand) */
typedef BOOL(WINAPI *OFNFN)(LPOPENFILENAMEA);

static BOOL file_dialog(BOOL save, char *path, int max, const char *filter)
{
    HMODULE m = LoadLibraryA("COMDLG32.DLL");
    OFNFN fn = m ? (OFNFN)GetProcAddress(m, save ? "GetSaveFileNameA" : "GetOpenFileNameA") : NULL;
    if (!fn) {
        MessageBoxA(g_main, "The file dialogs (COMDLG32.DLL) are not installed.", APP_NAME, MB_OK | MB_ICONSTOP);
        return FALSE;
    }
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o;
    o.hwndOwner = g_main;
    o.lpstrFilter = filter;
    o.lpstrFile = path;
    o.nMaxFile = max;
    o.Flags = save ? OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY : OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    return fn(&o);
}

static void open_file(void)
{
    char path[MAX_PATH] = "";
    if (!file_dialog(FALSE, path, sizeof path, "Web pages (*.htm;*.html)\0*.htm;*.html\0Text files (*.txt)\0*.txt\0"
                                               "Pictures\0*.png;*.jpg;*.gif;*.bmp;*.webp\0All files (*.*)\0*.*\0"))
        return;
    char url[URL_MAX];
    url_from_input(path, url, sizeof url);
    g_source_mode = 0;
    navigate(url, 0);
}

static void save_as(void)
{
    if (!g_raw || !g_raw->data) {
        MessageBoxA(g_main, "There is nothing to save yet.", APP_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    }
    char path[MAX_PATH];
    file_name_of(g_raw->url, path, sizeof path);
    if (!file_dialog(TRUE, path, sizeof path, "All files (*.*)\0*.*\0"))
        return;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr = 0;
    BOOL ok = f != INVALID_HANDLE_VALUE && WriteFile(f, g_raw->data, g_raw->len, &wr, NULL) && wr == (DWORD)g_raw->len;
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    if (!ok)
        MessageBoxA(g_main, "The file could not be written.", APP_NAME, MB_OK | MB_ICONSTOP);
}

static void page_info(void)
{
    static char m[2000];
    if (!g_raw) {
        MessageBoxA(g_main, "No page is open.", "Page Information", MB_OK | MB_ICONINFORMATION);
        return;
    }
    int o = rtl_snprintf(m, sizeof m, "Address: %s\nType: %s\nSize: %d bytes\n", g_raw->url,
                         g_raw->ctype[0] ? g_raw->ctype : "(not given)", g_raw->len);
    if (g_raw->secure) {
        o += rtl_snprintf(m + o, sizeof m - o, "\nSecure connection: %s\n", g_raw->tls[0] ? g_raw->tls : "yes");
        if (g_unverified)
            o += rtl_snprintf(m + o, sizeof m - o,
                              "WARNING: the server's certificate could not be verified (no trusted root, wrong "
                              "name or expired). The connection is encrypted but the server may not be who it "
                              "says it is.\n");
        if (g_raw->cert[0])
            o += rtl_snprintf(m + o, sizeof m - o, "\nCertificate:\n%.700s\n", g_raw->cert);
    } else
        o += rtl_snprintf(m + o, sizeof m - o, "\nThis page was not sent over a secure connection.\n");
    MessageBoxA(g_main, m, "Page Information", MB_OK | (g_unverified ? MB_ICONWARNING : MB_ICONINFORMATION));
}

static void copy_text(const char *s)
{
    if (!OpenClipboard(g_main))
        return;
    EmptyClipboard();
    int n = slen(s) + 1;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    if (g) {
        char *p = GlobalLock(g);
        memcpy(p, s, n);
        GlobalUnlock(g);
        SetClipboardData(CF_TEXT, g);
    }
    CloseClipboard();
}

/* ------------------------------------------------------------------ the page view */
static HBITMAP back_bm;
static int back_w, back_h;

static LRESULT CALLBACK view_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        if (!back_bm || back_w < rc.right || back_h < rc.bottom) {
            if (back_bm)
                DeleteObject(back_bm);
            back_w = rc.right + 64;
            back_h = rc.bottom + 64;
            back_bm = CreateCompatibleBitmap(dc, back_w, back_h);
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, back_bm);
        if (g_page)
            page_paint(g_page, mem, g_scroll, &ps.rcPaint, g_hover);
        else
            FillRect(mem, &ps.rcPaint, (HBRUSH)GetStockObject(WHITE_BRUSH));
        BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
               ps.rcPaint.bottom - ps.rcPaint.top, mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE: {
        static int last_w = -1;
        int w = LOWORD(lp);
        if (w != last_w) {
            last_w = w;
            layout_current();
        } else
            update_scrollbar();
        return 0;
    }
    case WM_VSCROLL: {
        int hh = view_h(), y = g_scroll;
        switch (LOWORD(wp)) {
        case SB_LINEUP: y -= 20; break;
        case SB_LINEDOWN: y += 20; break;
        case SB_PAGEUP: y -= hh - 20; break;
        case SB_PAGEDOWN: y += hh - 20; break;
        case SB_TOP: y = 0; break;
        case SB_BOTTOM: y = 1 << 30; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            SCROLLINFO si;
            si.cbSize = sizeof si;
            si.fMask = SIF_TRACKPOS;
            GetScrollInfo(h, SB_VERT, &si);
            y = si.nTrackPos;
            break;
        }
        default: return 0;
        }
        scroll_to(y);
        return 0;
    }
    case WM_MOUSEWHEEL:
        scroll_to(g_scroll - (short)HIWORD(wp) / WHEEL_DELTA * 60);
        return 0;
    case WM_KEYDOWN: {
        int hh = view_h();
        switch (wp) {
        case VK_UP: scroll_to(g_scroll - 20); break;
        case VK_DOWN: scroll_to(g_scroll + 20); break;
        case VK_PRIOR: scroll_to(g_scroll - (hh - 20)); break;
        case VK_NEXT:
        case VK_SPACE: scroll_to(g_scroll + (hh - 20)); break;
        case VK_HOME: scroll_to(0); break;
        case VK_END: scroll_to(1 << 30); break;
        case VK_BACK: go_history(-1); break;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int l = g_page ? page_hit_link(g_page, x, y + g_scroll) : -1;
        if (l != g_hover) {
            g_hover = l;
            InvalidateRect(h, NULL, FALSE);
            if (l >= 0)
                set_status(g_page->links[l]);
            else if (!g_loading)
                set_status("");
        }
        SetCursor(l >= 0 ? g_hand : g_arrow);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(g_hover >= 0 ? g_hand : g_arrow);
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        return 0;
    case WM_LBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int l = g_page ? page_hit_link(g_page, x, y + g_scroll) : -1;
        if (l >= 0) {
            char url[URL_MAX];
            scpy(url, g_page->links[l], sizeof url);
            g_source_mode = 0;
            navigate(url, 0);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int l = g_page ? page_hit_link(g_page, x, y + g_scroll) : -1;
        HMENU m = CreatePopupMenu();
        if (l >= 0) {
            AppendMenuA(m, MF_STRING, 1, "&Open Link");
            AppendMenuA(m, MF_STRING, 2, "&Copy Link Address");
            AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        }
        AppendMenuA(m, MF_STRING | (hist_pos > 0 ? 0 : MF_GRAYED), ID_BACK, "&Back");
        AppendMenuA(m, MF_STRING | (hist_pos < hist_n - 1 ? 0 : MF_GRAYED), ID_FWD, "&Forward");
        AppendMenuA(m, MF_STRING, ID_RELOAD, "&Reload");
        AppendMenuA(m, MF_SEPARATOR, 0, NULL);
        AppendMenuA(m, MF_STRING, ID_SOURCE, "View &Source");
        AppendMenuA(m, MF_STRING, ID_INFO, "Page &Information");
        POINT p = { x, y };
        ClientToScreen(h, &p);
        int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_main, NULL);
        DestroyMenu(m);
        if (cmd == 1 && l >= 0) {
            char url[URL_MAX];
            scpy(url, g_page->links[l], sizeof url);
            navigate(url, 0);
        } else if (cmd == 2 && l >= 0)
            copy_text(g_page->links[l]);
        else if (cmd)
            PostMessageA(g_main, WM_COMMAND, cmd, 0);
        return 0;
    }
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ address bar */
static LRESULT CALLBACK addr_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        go_address();
        return 0;
    }
    if (msg == WM_CHAR && wp == '\r')
        return 0;
    if (msg == WM_SETFOCUS) {
        LRESULT r = CallWindowProcA(g_addr_proc, h, msg, wp, lp);
        PostMessageA(h, EM_SETSEL, 0, -1);
        return r;
    }
    return CallWindowProcA(g_addr_proc, h, msg, wp, lp);
}

/* ------------------------------------------------------------------ main window */
static void layout_children(void)
{
    RECT r;
    GetClientRect(g_main, &r);
    int x = 4;
    static const int bw[5] = { 52, 62, 46, 56, 50 };
    for (int i = 0; i < 5; i++) {
        MoveWindow(g_btn[i], x, 3, bw[i], 24, TRUE);
        x += bw[i] + 2;
    }
    x += 6;
    int gow = 36;
    MoveWindow(g_addr, x, 4, r.right - x - gow - 8, 22, TRUE);
    MoveWindow(g_btn[5], r.right - gow - 4, 3, gow, 24, TRUE);
    MoveWindow(g_view, 0, TOOLBAR_H, r.right, r.bottom - TOOLBAR_H - STATUS_H, TRUE);
}

static void paint_status(HDC dc)
{
    RECT r;
    GetClientRect(g_main, &r);
    RECT sb = { 0, r.bottom - STATUS_H, r.right, r.bottom };
    FillRect(dc, &sb, GetSysColorBrush(COLOR_BTNFACE));
    RECT tb = { 0, TOOLBAR_H - 2, r.right, TOOLBAR_H };
    DrawEdge(dc, &tb, EDGE_ETCHED, BF_TOP);
    int secw = 150, progw = 110;
    RECT t1 = { 2, sb.top + 2, r.right - secw - progw - 6, sb.bottom - 1 };
    RECT t2 = { t1.right + 2, t1.top, t1.right + 2 + secw, t1.bottom };
    RECT t3 = { t2.right + 2, t1.top, r.right - 2, t1.bottom };
    DrawEdge(dc, &t1, BDR_SUNKENOUTER, BF_RECT);
    DrawEdge(dc, &t2, BDR_SUNKENOUTER, BF_RECT);
    DrawEdge(dc, &t3, BDR_SUNKENOUTER, BF_RECT);
    HGDIOBJ of = SelectObject(dc, g_ui_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    RECT tx = t1;
    InflateRect(&tx, -4, 0);
    DrawTextA(dc, g_status, -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    tx = t2;
    InflateRect(&tx, -4, 0);
    const char *sec = !g_secure ? "Not secure" : g_unverified ? "Encrypted, NOT verified" : "Secure";
    if (g_secure) {
        /* a small padlock */
        int lx = tx.left, ly = tx.top + 3;
        HBRUSH b = CreateSolidBrush(g_unverified ? RGB(200, 60, 0) : RGB(160, 130, 0));
        RECT body = { lx, ly + 5, lx + 9, ly + 12 };
        FillRect(dc, &body, b);
        DeleteObject(b);
        HPEN p = CreatePen(PS_SOLID, 1, RGB(90, 90, 90));
        HGDIOBJ op = SelectObject(dc, p);
        HGDIOBJ obr = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Arc(dc, lx + 1, ly, lx + 8, ly + 10, lx + 8, ly + 5, lx + 1, ly + 5);
        SelectObject(dc, op);
        SelectObject(dc, obr);
        DeleteObject(p);
        tx.left += 13;
    }
    if (g_unverified)
        SetTextColor(dc, RGB(170, 0, 0));
    DrawTextA(dc, sec, -1, &tx, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    if (g_loading) {
        RECT bar = t3;
        InflateRect(&bar, -3, -4);
        int w = bar.right - bar.left;
        int fill = g_total ? (int)((long long)w * g_got / g_total) : (int)((GetTickCount() / 40) % w);
        RECT f = bar;
        if (g_total)
            f.right = f.left + fill;
        else {
            f.left = bar.left + fill;
            f.right = f.left + 20 > bar.right ? bar.right : f.left + 20;
        }
        FillRect(dc, &f, GetSysColorBrush(COLOR_HIGHLIGHT));
    }
    SelectObject(dc, of);
}

static void menu_build(void)
{
    HMENU bar = CreateMenu(), f = CreatePopupMenu(), e = CreatePopupMenu(), v = CreatePopupMenu(),
          g = CreatePopupMenu(), hlp = CreatePopupMenu();
    AppendMenuA(f, MF_STRING, ID_OPENLOC, "Open &Location...\tCtrl+L");
    AppendMenuA(f, MF_STRING, ID_OPENFILE, "&Open File...\tCtrl+O");
    AppendMenuA(f, MF_STRING, ID_SAVEAS, "Save &As...\tCtrl+S");
    AppendMenuA(f, MF_SEPARATOR, 0, NULL);
    AppendMenuA(f, MF_STRING, ID_EXIT, "E&xit");
    AppendMenuA(e, MF_STRING, ID_COPYURL, "&Copy Page Address");
    AppendMenuA(e, MF_SEPARATOR, 0, NULL);
    AppendMenuA(e, MF_STRING, ID_FIND, "&Find...\tCtrl+F");
    AppendMenuA(e, MF_STRING, ID_FINDNEXT, "Find &Next\tF3");
    AppendMenuA(v, MF_STRING, ID_RELOAD, "&Reload\tF5");
    AppendMenuA(v, MF_STRING, ID_STOP, "&Stop\tEsc");
    AppendMenuA(v, MF_SEPARATOR, 0, NULL);
    AppendMenuA(v, MF_STRING, ID_SOURCE, "Page &Source\tCtrl+U");
    AppendMenuA(v, MF_STRING, ID_INFO, "Page &Information");
    AppendMenuA(g, MF_STRING, ID_BACK, "&Back\tAlt+Left");
    AppendMenuA(g, MF_STRING, ID_FWD, "&Forward\tAlt+Right");
    AppendMenuA(g, MF_STRING, ID_HOME, "&Home Page\tAlt+Home");
    AppendMenuA(hlp, MF_STRING, ID_ABOUT, "&About Infinity Web");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)f, "&File");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)e, "&Edit");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)v, "&View");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)g, "&Go");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)hlp, "&Help");
    SetMenu(g_main, bar);
}

static void command(int id)
{
    switch (id) {
    case ID_BACK: go_history(-1); break;
    case ID_FWD: go_history(1); break;
    case ID_STOP:
        if (g_loading) {
            net_stop();
            g_gen++;        /* whatever still arrives is stale */
            g_loading = 0;
            set_status("Stopped.");
            update_buttons();
        }
        break;
    case ID_RELOAD:
        if (hist_pos >= 0)
            navigate(hist[hist_pos].url, 2);
        break;
    case ID_HOME:
        g_source_mode = 0;
        navigate(HOME_URL, 0);
        break;
    case ID_GO: go_address(); break;
    case ID_OPENLOC:
        SetFocus(g_addr);
        SendMessageA(g_addr, EM_SETSEL, 0, -1);
        break;
    case ID_OPENFILE: open_file(); break;
    case ID_SAVEAS: save_as(); break;
    case ID_EXIT: PostMessageA(g_main, WM_CLOSE, 0, 0); break;
    case ID_FIND: find_open(); break;
    case ID_FINDNEXT:
        if (g_find[0])
            find_next();
        else
            find_open();
        break;
    case ID_SOURCE:
        if (g_raw) {
            g_source_mode = !g_page || !g_page->source;
            pend_mode = 2;
            pend_scroll = 0;
            pend_frag[0] = 0;
            /* re-render what we already have: no need to fetch again */
            struct result *r = g_raw;
            if (g_source_mode)
                show_doc(html_parse(r->data, r->len, r->charset, r->url, 1), r->url, 1);
            else
                show_doc(html_parse(r->data, r->len, r->charset, r->url, 0), r->url, 0);
        }
        break;
    case ID_INFO: page_info(); break;
    case ID_COPYURL:
        if (g_page)
            copy_text(g_page->url);
        break;
    case ID_ABOUT:
        MessageBoxA(g_main,
                    "Infinity Web\n\nA web browser for Infinity 95: HTML with tables, fonts and colours, "
                    "PNG, JPEG, GIF, BMP and WebP pictures, http:// and https:// (TLS 1.2 and 1.3) and local files.\n\n"
                    "Scripts are not run.",
                    "About Infinity Web", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

static LRESULT CALLBACK main_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        g_main = h;
        static const char *labels[6] = { "Back", "Forward", "Stop", "Reload", "Home", "Go" };
        static const int ids[6] = { ID_BACK, ID_FWD, ID_STOP, ID_RELOAD, ID_HOME, ID_GO };
        for (int i = 0; i < 6; i++) {
            g_btn[i] = CreateWindowExA(0, "BUTTON", labels[i], WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, h,
                                       (HMENU)(UINT_PTR)ids[i], g_inst, NULL);
            SendMessageA(g_btn[i], WM_SETFONT, (WPARAM)g_ui_font, 0);
        }
        g_addr = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, h,
                                 (HMENU)ID_ADDR, g_inst, NULL);
        SendMessageA(g_addr, WM_SETFONT, (WPARAM)g_ui_font, 0);
        SendMessageA(g_addr, EM_LIMITTEXT, URL_MAX - 1, 0);
        g_addr_proc = (WNDPROC)SetWindowLongA(g_addr, GWL_WNDPROC, (LONG)addr_proc);
        g_view = CreateWindowExA(WS_EX_CLIENTEDGE, "InfWebView", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP, 0,
                                 0, 10, 10, h, NULL, g_inst, NULL);
        menu_build();
        update_buttons();
        return 0;
    }
    case WM_SIZE:
        layout_children();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 420;
        mm->ptMinTrackSize.y = 200;
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint_status(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        r.bottom = TOOLBAR_H;
        FillRect((HDC)wp, &r, GetSysColorBrush(COLOR_BTNFACE));
        return 1;
    }
    case WM_SETFOCUS:
        SetFocus(g_view);
        return 0;
    case WM_COMMAND:
        command(LOWORD(wp));
        return 0;
    case WM_APP_PROGRESS: {
        struct progress *p = (struct progress *)lp;
        if ((int)wp == g_gen && g_loading) {
            g_got = p->got;
            g_total = p->total;
            if (p->text[0])
                set_status(p->text);
            else
                set_status(g_status);
        }
        xfree(p);
        return 0;
    }
    case WM_APP_DONE: {
        struct result *r = (struct result *)lp;
        if ((int)wp != g_gen) {
            free_result(r);
            return 0;
        }
        on_done(r);
        return 0;
    }
    case WM_APP_IMAGE: {
        struct imgresult *ir = (struct imgresult *)lp;
        if ((int)wp != g_gen || !g_page || ir->index < 0 || ir->index >= g_page->nimages) {
            if (ir->bm)
                DeleteObject(ir->bm);
            xfree(ir);
            return 0;
        }
        image *im = &g_page->images[ir->index];
        if (im->bm)
            DeleteObject(im->bm);
        im->bm = ir->bm;
        im->w = ir->w;
        im->h = ir->h;
        im->state = ir->bm ? 1 : 2;
        xfree(ir);
        /* several pictures usually arrive together: lay out once for them */
        SetTimer(h, T_RELAYOUT, 120, NULL);
        return 0;
    }
    case WM_TIMER:
        if (wp == T_RELAYOUT) {
            KillTimer(h, T_RELAYOUT);
            int keep = g_scroll;
            layout_current();
            g_scroll = keep;
            update_scrollbar();
        } else if (wp == T_REFRESH) {
            KillTimer(h, T_REFRESH);
            if (g_page && g_page->d && g_page->d->refresh_url[0]) {
                char url[URL_MAX];
                url_resolve(g_page->url, g_page->d->refresh_url, url, sizeof url);
                navigate(url, 0);
            }
        } else if (wp == 3 && g_loading) {
            RECT r;
            GetClientRect(h, &r);
            r.top = r.bottom - STATUS_H;
            InvalidateRect(h, &r, FALSE);
        }
        return 0;
    case WM_CLOSE:
        net_stop();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* the first command-line argument, unquoted */
static void first_arg(const char *cl, char *out, int max)
{
    /* skip the program name */
    if (*cl == '"') {
        cl++;
        while (*cl && *cl != '"')
            cl++;
        if (*cl)
            cl++;
    } else
        while (*cl && *cl != ' ')
            cl++;
    while (*cl == ' ')
        cl++;
    int n = 0;
    if (*cl == '"') {
        cl++;
        while (*cl && *cl != '"' && n < max - 1)
            out[n++] = *cl++;
    } else
        while (*cl && n < max - 1)
            out[n++] = *cl++;
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    g_inst = inst;
    g_arrow = LoadCursorA(NULL, IDC_ARROW);
    g_hand = LoadCursorA(NULL, MAKEINTRESOURCEA(32649));
    if (!g_hand)
        g_hand = g_arrow;
    NONCLIENTMETRICSA ncm;
    ncm.cbSize = sizeof ncm;
    if (SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
        g_ui_font = CreateFontIndirectA(&ncm.lfMessageFont);
    if (!g_ui_font)
        g_ui_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    layout_init();
    net_init();

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hCursor = g_arrow;
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hbrBackground = NULL;
    wc.lpszClassName = "InfWebMain";
    RegisterClassA(&wc);
    wc.lpfnWndProc = view_proc;
    wc.style = CS_DBLCLKS;
    wc.hIcon = NULL;
    wc.lpszClassName = "InfWebView";
    RegisterClassA(&wc);
    wc.style = 0;
    wc.lpfnWndProc = find_proc;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "InfWebFind";
    RegisterClassA(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = sw * 3 / 4, h = sh * 3 / 4;
    if (w < 640)
        w = sw;
    if (h < 460)
        h = sh - 28;
    HWND main = CreateWindowExA(0, "InfWebMain", APP_NAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                                CW_USEDEFAULT, w, h, NULL, NULL, inst, NULL);
    if (!main)
        return 1;
    ShowWindow(main, show ? show : SW_SHOWNORMAL);
    UpdateWindow(main);
    SetTimer(main, 3, 100, NULL);  /* the progress bar's animation */

    char arg[URL_MAX], url[URL_MAX];
    first_arg(GetCommandLineA(), arg, sizeof arg);
    if (arg[0])
        url_from_input(arg, url, sizeof url);
    else
        scpy(url, HOME_URL, sizeof url);
    navigate(url, 0);

    ACCEL acc[] = {
        { FALT | FVIRTKEY, VK_LEFT, ID_BACK },     { FALT | FVIRTKEY, VK_RIGHT, ID_FWD },
        { FVIRTKEY, VK_F5, ID_RELOAD },             { FVIRTKEY, VK_ESCAPE, ID_STOP },
        { FCONTROL | FVIRTKEY, 'L', ID_OPENLOC },   { FALT | FVIRTKEY, 'D', ID_OPENLOC },
        { FCONTROL | FVIRTKEY, 'O', ID_OPENFILE },  { FCONTROL | FVIRTKEY, 'S', ID_SAVEAS },
        { FCONTROL | FVIRTKEY, 'F', ID_FIND },      { FVIRTKEY, VK_F3, ID_FINDNEXT },
        { FCONTROL | FVIRTKEY, 'U', ID_SOURCE },    { FALT | FVIRTKEY, VK_HOME, ID_HOME },
    };
    HACCEL ha = CreateAcceleratorTableA(acc, sizeof acc / sizeof acc[0]);
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (g_findwnd && IsDialogMessageA(g_findwnd, &m))
            continue;
        if (ha && TranslateAcceleratorA(main, ha, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    net_stop();
    return 0;
}
