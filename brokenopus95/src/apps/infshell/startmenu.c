/* The Start menu: the "Infinity 95" banner with the ∞ mark, Programs /
 * Documents / Settings / Find cascades built from C:\INFINITY\START MENU and
 * the built-in programs, and the search bar at the bottom. Typing anywhere
 * in the open menu goes to the search bar; results arrive from the search
 * worker as they are found and the top hit is always selected, so Enter
 * launches it. */
#include "shell.h"

#define SEARCH_H 32
#define BANNER_W 24
#define CMD_CLEARDOCS 1000

static MENU *sm;                /* the open Start menu, NULL when closed */
static char query[128];
static int qlen;
static int cur_gen;
static BOOL caret_on = TRUE;

BOOL start_is_open(void) { return sm != NULL; }

/* ------------------------------------------------------------------ building blocks */
static MITEM *add_program(MENU *m, const char *name, const char *path, int icon)
{
    MITEM *it = menu_add(m, name, icon, SHCMD_OPEN);
    if (it)
        scopy(it->path, path, MAX_PATH);
    return it;
}

void item_display_name(const char *path, char *out, int n)
{
    const char *ext = path_ext(path);
    if (is_shortcut_ext(ext)) {
        SHORTCUT s;
        if (shortcut_read(path, &s) && s.name[0]) {
            scopy(out, s.name, n);
            return;
        }
    }
    if (is_program_ext(ext) || is_shortcut_ext(ext))
        path_strip_ext(out, path, n);
    else
        scopy(out, path_file(path), n);
}

static BOOL merged_name(const char *n)
{
    return str_ieq(n, "Accessories") || str_ieq(n, "Games") || str_ieq(n, "System Tools");
}

static void add_folder_contents(MENU *m, const char *dir, BOOL skip_merged)
{
    DENTRY *e = xalloc(200 * sizeof(DENTRY));
    if (!e)
        return;
    int n = dir_list(dir, e, 200, TRUE);
    for (int i = 0; i < n; i++) {
        char full[MAX_PATH];
        path_join(full, dir, e[i].name);
        if (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (skip_merged && merged_name(e[i].name))
                continue;
            MITEM *it = menu_add_sub(m, e[i].name, IC_PROGRAMS, fill_folder);
            if (it)
                scopy(it->path, full, MAX_PATH);
        } else {
            if (str_ieq(e[i].name, "DESKTOP.INI"))
                continue;
            char name[128];
            item_display_name(full, name, sizeof name);
            MITEM *it = add_program(m, name, full, -1);
            if (it)
                it->hicon = icon_for_path(full, 16);
        }
    }
    xfree(e);
}

void fill_folder(MENU *m, MITEM *p) { add_folder_contents(m, p->path, FALSE); }

static void add_if(MENU *m, const char *name, const char *path, int icon, BOOL optional)
{
    if (optional && !file_exists(path))
        return;
    add_program(m, name, path, icon);
}

static void fill_accessories(MENU *m, MITEM *p)
{
    add_if(m, "Calculator", CALC_EXE, IC_CALC, TRUE);
    add_if(m, "Doodle", DOODLE_EXE, IC_DOODLE, FALSE);
    add_if(m, "Infinity BASIC", QBASIC_EXE, IC_BASIC, FALSE);
    add_if(m, "Jotter", JOTTER_EXE, IC_JOTTER, FALSE);
    add_if(m, "∞ Prompt", PROMPT_EXE, IC_PROMPT, FALSE);
    char d[MAX_PATH];
    path_join(d, PROGRAMS_DIR, "Accessories");
    if (dir_exists(d)) {
        menu_add_sep(m);
        add_folder_contents(m, d, FALSE);
    }
}

void fill_games(MENU *m, MITEM *p)
{
    char(*list)[MAX_PATH] = xalloc(120 * MAX_PATH);
    if (!list)
        return;
    int n = winapps_list(list, 120);
    for (int i = 0; i < n; i++) {
        char name[128];
        item_display_name(list[i], name, sizeof name);
        MITEM *it = add_program(m, name, list[i], -1);
        if (it)
            it->hicon = icon_for_path(list[i], 16);
    }
    xfree(list);
    char d[MAX_PATH];
    path_join(d, PROGRAMS_DIR, "Games");
    if (dir_exists(d)) {
        if (m->n)
            menu_add_sep(m);
        add_folder_contents(m, d, FALSE);
    }
    if (m->n)
        menu_add_sep(m);
    MITEM *it = add_program(m, "Open the winapps folder", WINAPPS_DIR, IC_WINAPPS);
    (void)it;
}

static void fill_systools(MENU *m, MITEM *p)
{
    add_if(m, "Device Manager", DEVMGR_EXE, IC_DEVMGR, FALSE);
    add_if(m, "Log Viewer", LOGVIEW_EXE, IC_LOGVIEW, FALSE);
    add_if(m, "Registry Editor", REGEDIT_EXE, IC_REGEDIT, FALSE);
    char d[MAX_PATH];
    path_join(d, PROGRAMS_DIR, "System Tools");
    if (dir_exists(d)) {
        menu_add_sep(m);
        add_folder_contents(m, d, FALSE);
    }
}

void fill_programs(MENU *m, MITEM *p)
{
    menu_add_sub(m, "Accessories", IC_PROGRAMS, fill_accessories);
    menu_add_sub(m, "Games", IC_GAMES, fill_games);
    menu_add_sub(m, "System Tools", IC_TOOLS, fill_systools);
    add_folder_contents(m, PROGRAMS_DIR, TRUE);
    add_program(m, "Infinity Files", FILES_EXE, IC_FILES);
}

static void fill_documents(MENU *m, MITEM *p)
{
    static char list[15][MAX_PATH];
    int n = recent_list(list, 15);
    for (int i = 0; i < n; i++) {
        MITEM *it = add_program(m, path_file(list[i]), list[i], -1);
        if (it)
            it->hicon = icon_for_path(list[i], 16);
    }
    if (n) {
        menu_add_sep(m);
        menu_add(m, "Clear the list", -1, CMD_CLEARDOCS);
    }
}

static void fill_settings(MENU *m, MITEM *p)
{
    menu_add(m, "Control Panel", IC_CONTROL, SHCMD_CONTROL);
    menu_add(m, "Skins...", IC_SKINS, SHCMD_SKINS);
}

static void fill_find(MENU *m, MITEM *p) { menu_add(m, "Files or Folders...", IC_FIND, SHCMD_FIND); }

static void build_normal(MENU *m)
{
    menu_clear(m);
    m->rowh = 34;
    m->max_rows = 0;
    menu_add_sub(m, "Programs", IC_PROGRAMS, fill_programs);
    menu_add_sub(m, "Documents", IC_DOCUMENTS, fill_documents);
    menu_add_sub(m, "Settings", IC_SETTINGS, fill_settings);
    menu_add_sub(m, "Find", IC_FIND, fill_find);
    menu_add(m, "Help", IC_HELP, SHCMD_HELP);
    menu_add(m, "Run...", IC_RUN, SHCMD_RUN);
    menu_add_sep(m);
    menu_add(m, "Shut Down...", IC_SHUTDOWN, SHCMD_SHUTDOWN);
}

static void on_cmd(MITEM *it, void *ctx)
{
    if (it->cmd == SHCMD_OPEN) {
        if (str_istarts(it->path, "shell:"))
            shell_post(shell_cmd_by_name(it->path + 6), NULL);
        else if (it->path[0])
            shell_open_path(it->path, it->args, NULL);
    } else if (it->cmd == CMD_CLEARDOCS)
        recent_clear();
    else if (it->cmd)
        shell_post(it->cmd, it->path[0] ? it->path : NULL);
}

/* ------------------------------------------------------------------ search mode */
static void build_results(BOOL keep_sel)
{
    if (!sm)
        return;
    SRESULT *r = xalloc(60 * sizeof(SRESULT));
    if (!r)
        return;
    BOOL done = FALSE;
    int n = search_results(cur_gen, r, 60, &done);
    int old_sel = sm->sel;
    menu_clear(sm);
    sm->rowh = 22;
    sm->max_rows = 14;
    for (int i = 0; i < n; i++) {
        MITEM *it = menu_add(sm, r[i].name, r[i].icon, SHCMD_OPEN);
        if (!it)
            break;
        scopy(it->path, r[i].path, MAX_PATH);
        scopy(it->args, r[i].args, sizeof it->args);
        scopy(it->sub, r[i].where, sizeof it->sub);
        if (r[i].icon < 0)
            it->hicon = icon_for_path(r[i].path, 16);
    }
    if (!done) {
        MITEM *it = menu_add(sm, "Searching...", IC_FIND, 0);
        if (it)
            it->flags |= MI_DISABLED;
    } else if (!n) {
        MITEM *it = menu_add(sm, "No matching programs or files", -1, 0);
        if (it)
            it->flags |= MI_DISABLED;
    }
    xfree(r);
    menu_relayout(sm);
    sm->sel = (keep_sel && old_sel >= 0 && old_sel < n) ? old_sel : (n ? 0 : -1);
    InvalidateRect(sm->hwnd, NULL, FALSE);
}

static void query_changed(void)
{
    if (!sm)
        return;
    if (!qlen) {
        search_cancel();
        build_normal(sm);
        menu_relayout(sm);
        return;
    }
    cur_gen = search_start(query, FALSE, NULL, g_main);
    build_results(FALSE);
}

void start_search_results(int gen)
{
    if (sm && qlen && gen == cur_gen)
        build_results(TRUE);
}

/* ------------------------------------------------------------------ hooks from menu.c */
int start_paint_extra(MENU *m, CANVAS *c)
{
    /* banner */
    RECT b = { 2, 2, 2 + BANNER_W, m->h - 2 };
    COLORREF top = g_skin.have_tb ? g_skin.banner_top : RGB(0, 0, 0);
    COLORREF bot = g_skin.have_tb ? g_skin.banner_bottom : RGB(128, 128, 128);
    grad_v(c, &b, top, bot);
    COLORREF tcol = g_skin.have_tb ? g_skin.banner_text : RGB(255, 255, 255);
    HDC probe = c->dc;
    SelectObject(probe, g_font_big);
    int th = tx_height(probe);
    int x = 2 + (BANNER_W - th) / 2;
    int yb = m->h - 8;
    tx_vertical(c, x, yb, "∞ Infinity", g_font_big, tcol);
    int w1 = tx_width(probe, "∞ Infinity ", -1);
    tx_vertical(c, x, yb - w1, "95", g_font_big, mix(tcol, bot, 110));
    SelectObject(probe, g_font);
    /* search bar */
    int sy = m->h - 2 - m->bottom_reserved;
    hline(c->dc, m->item_x + 1, m->w - 3, sy, sysc(COLOR_3DSHADOW));
    hline(c->dc, m->item_x + 1, m->w - 3, sy + 1, sysc(COLOR_3DHILIGHT));
    RECT f = { m->item_x + 5, sy + 5, m->w - 7, sy + 5 + 22 };
    fill(c->dc, &f, sysc(COLOR_WINDOW));
    edge_sunken(c->dc, &f);
    draw_icon(c, icon_stock(IC_FIND, 16), f.left + 4, f.top + 3, 16);
    RECT t = { f.left + 24, f.top + 2, f.right - 4, f.bottom - 2 };
    if (qlen) {
        tx_rect(c, &t, query, sysc(COLOR_WINDOWTEXT), DT_LEFT);
        int cw = tx_width(c->dc, query, qlen);
        if (cw > t.right - t.left - 2)
            cw = t.right - t.left - 2;
        if (caret_on)
            vline(c->dc, t.left + cw + 1, t.top + 2, t.bottom - 2, sysc(COLOR_WINDOWTEXT));
    } else {
        tx_rect(c, &t, "Search programs and files", sysc(COLOR_GRAYTEXT), DT_LEFT);
        if (caret_on)
            vline(c->dc, t.left, t.top + 2, t.bottom - 2, sysc(COLOR_WINDOWTEXT));
    }
    return 0;
}

static BOOL win_held(void)
{
    return (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000);
}

BOOL start_key(MENU *m, UINT msg, WPARAM wp)
{
    if (msg == WM_KEYDOWN && win_held() && (wp == 'R' || wp == 'E' || wp == 'F')) {
        MSG drop;
        PeekMessageA(&drop, NULL, WM_CHAR, WM_CHAR, PM_REMOVE);
        menu_close_all();
        shell_post(wp == 'R' ? SHCMD_RUN : wp == 'E' ? SHCMD_MYCOMPUTER : SHCMD_FIND, NULL);
        return TRUE;
    }
    if (m->child)
        return FALSE;           /* a cascade is open: arrows and letters belong to it */
    if (msg == WM_CHAR) {
        if (wp == 8) {
            if (qlen) {
                query[--qlen] = 0;
                query_changed();
            }
            return TRUE;
        }
        if (wp == 27 || wp == 13 || wp == 9)
            return FALSE;
        if (wp >= 32 && wp != 127 && qlen < (int)sizeof query - 1) {
            query[qlen++] = (char)wp;
            query[qlen] = 0;
            caret_on = TRUE;
            query_changed();
            return TRUE;
        }
        return qlen > 0;
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_ESCAPE && qlen) {
            qlen = 0;
            query[0] = 0;
            query_changed();
            return TRUE;
        }
        if (wp == VK_RETURN && qlen && m->sel < 0) {
            for (int i = 0; i < m->n; i++)
                if (!(m->it[i].flags & (MI_DISABLED | MI_SEP))) {
                    m->sel = i;
                    break;
                }
            return FALSE;
        }
        if (qlen && (wp == VK_LEFT || wp == VK_RIGHT))
            return TRUE;
        if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (OpenClipboard(m->hwnd)) {
                HANDLE hd = GetClipboardData(CF_TEXT);
                const char *s = hd ? GlobalLock(hd) : NULL;
                for (; s && *s && qlen < (int)sizeof query - 1; s++)
                    if ((u8)*s >= 32)
                        query[qlen++] = *s;
                query[qlen] = 0;
                if (hd)
                    GlobalUnlock(hd);
                CloseClipboard();
                query_changed();
            }
            MSG drop;
            PeekMessageA(&drop, NULL, WM_CHAR, WM_CHAR, PM_REMOVE);
            return TRUE;
        }
    }
    return FALSE;
}

BOOL start_click(MENU *m, int x, int y)
{
    if (y >= m->h - 2 - m->bottom_reserved && x >= m->item_x) {
        caret_on = TRUE;
        InvalidateRect(m->hwnd, NULL, FALSE);
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ open / close */
void start_menu_closed(void)
{
    sm = NULL;
    qlen = 0;
    query[0] = 0;
    search_cancel();
    taskbar_set_start_pressed(FALSE);
}

void start_open(void)
{
    if (sm)
        return;
    tip_hide();
    MENU *m = menu_new(MK_START);
    m->banner_w = BANNER_W;
    m->bottom_reserved = SEARCH_H;
    m->fixed_w = 250;
    build_normal(m);
    qlen = 0;
    query[0] = 0;
    caret_on = TRUE;
    RECT sr = taskbar_start_rect();
    sm = m;
    taskbar_set_start_pressed(TRUE);
    menu_popup(m, 0, sr.top - 1, TRUE, on_cmd, NULL);
    if (!menu_is_open())
        sm = NULL;
    else
        slog("start menu open");
}

void start_toggle(void)
{
    if (sm)
        menu_close_all();
    else
        start_open();
}

void startmenu_init(void) {}
