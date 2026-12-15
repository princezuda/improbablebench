/* The desktop: a full-screen window at the bottom of the z-order that
 * paints the wallpaper (composed once into g_bg, so PNG/JPG wallpapers from
 * INFIMG and every display mode work) and the icons for My Computer,
 * Deleted Items and the contents of C:\INFINITY\DESKTOP. Icons can be
 * selected, dragged (onto a folder or Deleted Items to move them there),
 * opened, renamed, deleted and inspected. Folder windows (winapps, Deleted
 * Items, and any folder when Infinity Files is not installed) live here
 * too. */
#include "shell.h"

#define CELL_W 75
#define CELL_H 72
#define GRID_X 8
#define GRID_Y 6
#define MAXITEMS 128
#define DESK_CLASS "InfShellDesktop"
#define FOLDER_CLASS "InfShellFolder"

CANVAS g_bg;
static CANVAS dcv;

enum { V_FILE = 0, V_COMPUTER = 1, V_BIN = 2 };
typedef struct {
    char name[128];
    char path[MAX_PATH];
    char key[80];
    int virt;
    int x, y;
    BOOL shortcut, isdir;
} DITEM;

static DITEM items[MAXITEMS];
static int nitems;
static int sel = -1;
static BOOL dragging, mouse_down;
static POINT down_pt, drag_off;
static int drag_i = -1;
static DWORD dir_sig;

/* ------------------------------------------------------------------ background */
void background_compose(void)
{
    if (!cv_ensure(&g_bg, g_sw, g_sh))
        return;
    RECT r = { 0, 0, g_sw, g_sh };
    fill(g_bg.dc, &r, sysc(COLOR_BACKGROUND));
    GdiFlush();
    if (!g_skin.wallpaper[0])
        return;
    int w = 0, h = 0;
    u32 *img = img_load(g_skin.wallpaper, &w, &h);
    if (!img) {
        slog("wallpaper %s could not be loaded", g_skin.wallpaper);
        return;
    }
    if (g_skin.wallmode == 2) {
        u32 *s = img_scale(img, w, h, g_sw, g_sh);
        if (s) {
            blend_argb(&g_bg, 0, 0, s, g_sw, g_sh);
            xfree(s);
        }
    } else if (g_skin.wallmode == 1) {
        for (int y = 0; y < g_sh; y += h)
            for (int x = 0; x < g_sw; x += w)
                blend_argb(&g_bg, x, y, img, w, h);
    } else
        blend_argb(&g_bg, (g_sw - w) / 2, (g_sh - TASKBAR_H - h) / 2, img, w, h);
    xfree(img);
}

/* ------------------------------------------------------------------ the item list */
static int priority(const DITEM *d)
{
    static const char *order[] = { "Infinity Files", "\xE2\x88\x9E Prompt", "Jotter", "Doodle", "Infinity BASIC",
                                   "winapps" };
    if (d->virt == V_COMPUTER)
        return 0;
    if (d->virt == V_BIN)
        return 1;
    for (int i = 0; i < 6; i++)
        if (str_ieq(d->name, order[i]))
            return 2 + i;
    return 100;
}

static void sort_items(BOOL by_type)
{
    for (int i = 1; i < nitems; i++) {
        DITEM t = items[i];
        int j = i - 1;
        while (j >= 0) {
            int a = priority(&t), b = priority(&items[j]);
            int c = a != b ? a - b : 0;
            if (!c && by_type) {
                int ta = t.isdir ? 0 : t.shortcut ? 1 : 2, tb = items[j].isdir ? 0 : items[j].shortcut ? 1 : 2;
                c = ta - tb;
                if (!c)
                    c = lstrcmpiA(path_ext(t.path), path_ext(items[j].path));
            }
            if (!c)
                c = lstrcmpiA(t.name, items[j].name);
            if (c >= 0)
                break;
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = t;
    }
}

static int rows_per_col(void) { return (g_sh - TASKBAR_H - GRID_Y) / CELL_H; }

static BOOL cell_used(int x, int y, int except)
{
    for (int i = 0; i < nitems; i++)
        if (i != except && items[i].x == x && items[i].y == y)
            return TRUE;
    return FALSE;
}

static void next_free(int *x, int *y, int except)
{
    int rows = rows_per_col();
    for (int s = 0; s < 400; s++) {
        int cx = GRID_X + (s / rows) * CELL_W, cy = GRID_Y + (s % rows) * CELL_H;
        if (!cell_used(cx, cy, except)) {
            *x = cx;
            *y = cy;
            return;
        }
    }
    *x = GRID_X;
    *y = GRID_Y;
}

static void snap(int *x, int *y)
{
    int cx = (*x - GRID_X + CELL_W / 2) / CELL_W, cy = (*y - GRID_Y + CELL_H / 2) / CELL_H;
    if (cx < 0)
        cx = 0;
    if (cy < 0)
        cy = 0;
    if (cy >= rows_per_col())
        cy = rows_per_col() - 1;
    if (GRID_X + cx * CELL_W + CELL_W > g_sw)
        cx = (g_sw - GRID_X - CELL_W) / CELL_W;
    *x = GRID_X + cx * CELL_W;
    *y = GRID_Y + cy * CELL_H;
}

static void save_pos(DITEM *d)
{
    char v[32];
    wsprintfA(v, "%d,%d", d->x, d->y);
    ini_set("DesktopIcons", d->key, v);
}

static DWORD compute_sig(void)
{
    DENTRY *e = xalloc(MAXITEMS * sizeof(DENTRY));
    if (!e)
        return 0;
    int n = dir_list(DESKTOP_DIR, e, MAXITEMS, FALSE);
    DWORD s = n * 2654435761u;
    for (int i = 0; i < n; i++) {
        for (const char *p = e[i].name; *p; p++)
            s = s * 31 + (u8)(*p | 32);
        s ^= e[i].mtime.dwLowDateTime + e[i].size;
    }
    xfree(e);
    return s;
}

static void scan(void)
{
    char selkey[80];
    selkey[0] = 0;
    if (sel >= 0 && sel < nitems)
        scopy(selkey, items[sel].key, sizeof selkey);
    nitems = 0;
    DITEM *d = &items[nitems++];
    memset(d, 0, sizeof *d);
    scopy(d->name, "My Computer", sizeof d->name);
    scopy(d->key, "::computer", sizeof d->key);
    d->virt = V_COMPUTER;
    d = &items[nitems++];
    memset(d, 0, sizeof *d);
    scopy(d->name, "Deleted Items", sizeof d->name);
    scopy(d->key, "::deleted", sizeof d->key);
    scopy(d->path, DELETED_DIR, MAX_PATH);
    d->virt = V_BIN;
    DENTRY *e = xalloc(MAXITEMS * sizeof(DENTRY));
    int n = e ? dir_list(DESKTOP_DIR, e, MAXITEMS - 2, TRUE) : 0;
    for (int i = 0; i < n && nitems < MAXITEMS; i++) {
        if (str_ieq(e[i].name, "DESKTOP.INI"))
            continue;
        d = &items[nitems++];
        memset(d, 0, sizeof *d);
        path_join(d->path, DESKTOP_DIR, e[i].name);
        scopy(d->key, e[i].name, sizeof d->key);
        d->isdir = (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
        d->shortcut = !d->isdir && is_shortcut_ext(path_ext(e[i].name));
        if (d->isdir)
            scopy(d->name, e[i].name, sizeof d->name);
        else
            item_display_name(d->path, d->name, sizeof d->name);
    }
    xfree(e);
    sort_items(FALSE);
    /* remembered positions first, then everything else into free cells */
    for (int i = 0; i < nitems; i++) {
        char v[32];
        ini_get("DesktopIcons", items[i].key, "", v, sizeof v);
        const char *p;
        int x = str_to_int(v, &p), y = *p == ',' ? str_to_int(p + 1, NULL) : -1;
        if (v[0] && y >= 0 && x >= 0 && x < g_sw - 32 && y < g_sh - TASKBAR_H - 32) {
            items[i].x = x;
            items[i].y = y;
        } else
            items[i].x = items[i].y = -1000;
    }
    for (int i = 0; i < nitems; i++)
        if (items[i].x == -1000)
            next_free(&items[i].x, &items[i].y, i);
    sel = -1;
    for (int i = 0; i < nitems; i++)
        if (selkey[0] && str_ieq(items[i].key, selkey))
            sel = i;
    dir_sig = compute_sig();
}

void desktop_refresh(void)
{
    scan();
    desktop_repaint();
}

void desktop_repaint(void)
{
    if (g_desktop)
        InvalidateRect(g_desktop, NULL, FALSE);
}

void desktop_background_changed(void)
{
    background_compose();
    desktop_repaint();
}

/* ------------------------------------------------------------------ painting */
static HICON item_icon(DITEM *d, int size)
{
    if (d->virt == V_COMPUTER)
        return icon_stock(IC_COMPUTER, size);
    if (d->virt == V_BIN) {
        DENTRY e[1];
        return icon_stock(dir_list(DELETED_DIR, e, 1, FALSE) ? IC_BINFULL : IC_BIN, size);
    }
    return icon_for_path(d->path, size);
}

static void label_rect(DITEM *d, HDC dc, BOOL full, RECT *out, int *starts, int *lens, int *nl)
{
    int n = tx_wrap(dc, d->name, CELL_W - 4, starts, lens, 4);
    if (!full && n > 2)
        n = 2;
    int w = 0;
    for (int i = 0; i < n; i++) {
        int lw = tx_width(dc, d->name + starts[i], lens[i]);
        if (lw > w)
            w = lw;
    }
    int th = tx_height(dc);
    int cx = d->x + CELL_W / 2;
    SetRect(out, cx - w / 2 - 2, d->y + 36, cx + w / 2 + 2, d->y + 36 + n * th + 1);
    *nl = n;
}

static void paint_item(CANVAS *c, int i, BOOL focus)
{
    DITEM *d = &items[i];
    BOOL s = i == sel;
    int ix = d->x + (CELL_W - 32) / 2, iy = d->y + 2;
    draw_icon(c, item_icon(d, 32), ix, iy, 32);
    if (d->shortcut)
        draw_icon(c, icon_stock(IC_SHORTCUT, 32), ix, iy, 32);
    if (s) {
        RECT ir = { ix, iy, ix + 32, iy + 32 };
        dither_highlight(c, &ir, g_bg.px, g_bg.w, sysc(COLOR_HIGHLIGHT));
    }
    int st[4], ln[4], nl;
    RECT lr;
    label_rect(d, c->dc, s, &lr, st, ln, &nl);
    int th = tx_height(c->dc);
    if (s)
        fill(c->dc, &lr, sysc(COLOR_HIGHLIGHT));
    for (int k = 0; k < nl; k++) {
        const char *t = d->name + st[k];
        int len = ln[k];
        char buf[160];
        if (!s && k == 1 && tx_wrap(c->dc, d->name, CELL_W - 4, st, ln, 4) > 2) {
            /* third line would be needed: ellipsis on the second */
            int keep = len;
            while (keep > 0 && tx_width(c->dc, t, keep) + tx_width(c->dc, "...", 3) > CELL_W - 4)
                keep--;
            memcpy(buf, t, keep);
            lstrcpyA(buf + keep, "...");
            t = buf;
            len = keep + 3;
        }
        int w = tx_width(c->dc, t, len);
        int x = d->x + (CELL_W - w) / 2, y = lr.top + k * th;
        if (s)
            tx_out(c, x, y, t, len, sysc(COLOR_HIGHLIGHTTEXT));
        else {
            tx_out(c, x + 1, y + 1, t, len, RGB(0, 0, 0));
            tx_out(c, x, y, t, len, RGB(255, 255, 255));
        }
    }
    if (s && focus)
        focus_rect(c->dc, &lr);
}

static void paint(HDC dc, const RECT *rc)
{
    if (!cv_ensure(&dcv, g_sw, g_sh))
        return;
    if (!g_bg.px)
        background_compose();
    BitBlt(dcv.dc, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, g_bg.dc, rc->left, rc->top, SRCCOPY);
    SelectObject(dcv.dc, g_font);
    BOOL focus = GetForegroundWindow() == g_desktop;
    for (int i = 0; i < nitems; i++) {
        RECT ir = { items[i].x - 2, items[i].y - 2, items[i].x + CELL_W + 2, items[i].y + CELL_H + 30 };
        RECT x;
        if (IntersectRect(&x, &ir, rc) && !(dragging && i == drag_i))
            paint_item(&dcv, i, focus);
    }
    if (dragging && drag_i >= 0)
        paint_item(&dcv, drag_i, focus);
    BitBlt(dc, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, dcv.dc, rc->left, rc->top, SRCCOPY);
}

static int hit(int x, int y)
{
    HDC dc = dcv.dc ? dcv.dc : NULL;
    for (int i = nitems - 1; i >= 0; i--) {
        DITEM *d = &items[i];
        RECT ir = { d->x + (CELL_W - 32) / 2 - 2, d->y, d->x + (CELL_W + 32) / 2 + 2, d->y + 36 };
        POINT p = { x, y };
        if (PtInRect(&ir, p))
            return i;
        if (dc) {
            int st[4], ln[4], nl;
            RECT lr;
            label_rect(d, dc, i == sel, &lr, st, ln, &nl);
            if (PtInRect(&lr, p))
                return i;
        }
    }
    return -1;
}

static void invalidate_item(int i)
{
    if (i < 0 || i >= nitems)
        return;
    RECT r = { items[i].x - 4, items[i].y - 4, items[i].x + CELL_W + 4, items[i].y + CELL_H + 40 };
    InvalidateRect(g_desktop, &r, FALSE);
}

static void set_sel(int i)
{
    if (i == sel)
        return;
    invalidate_item(sel);
    sel = i;
    invalidate_item(sel);
}

/* ------------------------------------------------------------------ actions */
static void open_item(int i)
{
    if (i < 0 || i >= nitems)
        return;
    DITEM *d = &items[i];
    slog("desktop: open %s", d->name);
    if (d->virt == V_COMPUTER) {
        shell_post(SHCMD_MYCOMPUTER, NULL);
        return;
    }
    if (d->virt == V_BIN) {
        CreateDirectoryA(DELETED_DIR, NULL);
        folder_open(DELETED_DIR, "Deleted Items", 0);
        return;
    }
    if (d->isdir && str_ieq(d->path, WINAPPS_DIR)) {
        folder_open(d->path, "winapps", 1);
        return;
    }
    if (d->isdir) {
        if (file_exists(FILES_EXE))
            open_folder_path(d->path);
        else
            folder_open(d->path, NULL, 0);
        return;
    }
    shell_open_path(d->path, NULL, NULL);
}

static BOOL move_to_deleted(const char *path, HWND owner)
{
    CreateDirectoryA(DELETED_DIR, NULL);
    char dest[MAX_PATH], base[MAX_PATH];
    path_strip_ext(base, path, MAX_PATH);
    unique_path(dest, DELETED_DIR, base, dir_exists(path) ? "" : path_ext(path));
    if (!MoveFileA(path, dest)) {
        char m[400];
        wsprintfA(m, "Cannot delete '%s': the file may be in use (error %u).", path_file(path), GetLastError());
        msgbox(owner, m, "Error Deleting File", MB_OK | MB_ICONERROR);
        return FALSE;
    }
    slog("deleted %s -> %s", path, dest);
    return TRUE;
}

static int delete_tree(const char *dir, int depth, int *budget)
{
    DENTRY *e = xalloc(256 * sizeof(DENTRY));
    if (!e)
        return 0;
    int n = dir_list(dir, e, 256, FALSE), removed = 0;
    for (int i = 0; i < n && *budget > 0; i++, (*budget)--) {
        char p[MAX_PATH];
        path_join(p, dir, e[i].name);
        SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL);
        if (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 8)
                removed += delete_tree(p, depth + 1, budget);
            RemoveDirectoryA(p);
        } else if (DeleteFileA(p))
            removed++;
    }
    xfree(e);
    return removed;
}

static void empty_deleted(void)
{
    if (msgbox(g_desktop, "Are you sure you want to permanently remove everything in Deleted Items?",
               "Confirm Delete", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    int budget = 20000;
    int n = delete_tree(DELETED_DIR, 0, &budget);
    slog("emptied Deleted Items: %d files", n);
    desktop_repaint();
}

static void delete_item(int i)
{
    if (i < 0 || i >= nitems || items[i].virt)
        return;
    char m[400];
    wsprintfA(m, "Are you sure you want to send '%s' to Deleted Items?", items[i].name);
    if (msgbox(g_desktop, m, items[i].isdir ? "Confirm Folder Delete" : "Confirm File Delete",
               MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    if (move_to_deleted(items[i].path, g_desktop))
        desktop_refresh();
}

static BOOL valid_name(const char *n)
{
    static const char bad[] = "\\/:*?\"<>|";
    for (; *n; n++)
        for (const char *b = bad; *b; b++)
            if (*n == *b)
                return FALSE;
    return TRUE;
}

static void rename_item(int i)
{
    if (i < 0 || i >= nitems || items[i].virt)
        return;
    DITEM *d = &items[i];
    char name[MAX_PATH];
    scopy(name, d->name, MAX_PATH);
    if (!rename_prompt(g_desktop, "Rename", name, MAX_PATH) || !lstrcmpA(name, d->name))
        return;
    if (lstrlenA(name) > 200) {
        msgbox(g_desktop, "That name is too long.", "Rename", MB_OK | MB_ICONERROR);
        return;
    }
    if (!valid_name(name)) {
        msgbox(g_desktop, "A file name cannot contain any of the following characters:\n\\ / : * ? \" < > |", "Rename",
               MB_OK | MB_ICONERROR);
        return;
    }
    char dest[MAX_PATH], file[MAX_PATH];
    if (d->shortcut) {
        SHORTCUT s;
        wsprintfA(file, "%s%s", name, path_ext(d->path));
        path_join(dest, DESKTOP_DIR, file);
        if (!MoveFileA(d->path, dest)) {
            msgbox(g_desktop, "Cannot rename the shortcut: a file with that name may already exist.", "Rename",
                   MB_OK | MB_ICONERROR);
            return;
        }
        if (shortcut_read(dest, &s) && !lstrcmpA(s.name, d->name) && s.target[0]) {
            /* the display name lives inside our text shortcuts */
            char *raw = read_file(dest, 16384, NULL);
            if (raw && !(raw[0] == 'L' && raw[1] == 0)) {
                scopy(s.name, name, sizeof s.name);
                shortcut_write(dest, &s);
            }
            xfree(raw);
        }
    } else {
        const char *ext = path_ext(d->path);
        BOOL hidden_ext = !d->isdir && (is_program_ext(ext)) && !*path_ext(name);
        wsprintfA(file, hidden_ext ? "%s%s" : "%s", name, ext);
        path_join(dest, DESKTOP_DIR, file);
        if (!MoveFileA(d->path, dest)) {
            char m[400];
            wsprintfA(m, "Cannot rename %s: a file with the name you specified may already exist (error %u).", d->name,
                      GetLastError());
            msgbox(g_desktop, m, "Error Renaming File", MB_OK | MB_ICONERROR);
            return;
        }
    }
    char v[32];
    wsprintfA(v, "%d,%d", d->x, d->y);
    ini_set("DesktopIcons", d->key, NULL);
    ini_set("DesktopIcons", path_file(dest), v);
    slog("renamed %s -> %s", d->path, dest);
    desktop_refresh();
}

static void new_folder(void)
{
    char p[MAX_PATH];
    unique_path(p, DESKTOP_DIR, "New Folder", "");
    if (!CreateDirectoryA(p, NULL)) {
        msgbox(g_desktop, "Cannot create the folder.", "New Folder", MB_OK | MB_ICONERROR);
        return;
    }
    desktop_refresh();
    for (int i = 0; i < nitems; i++)
        if (str_ieq(items[i].path, p)) {
            set_sel(i);
            rename_item(i);
            break;
        }
}

static void new_shortcut(void)
{
    char target[MAX_PATH];
    if (!browse_dialog(g_desktop, target, MAX_PATH, "Create Shortcut", TRUE))
        return;
    SHORTCUT s;
    memset(&s, 0, sizeof s);
    item_display_name(target, s.name, sizeof s.name);
    scopy(s.target, target, MAX_PATH);
    path_dir(s.dir, target);
    char p[MAX_PATH];
    unique_path(p, DESKTOP_DIR, s.name, ".LNK");
    if (!shortcut_write(p, &s))
        msgbox(g_desktop, "Cannot create the shortcut.", "Create Shortcut", MB_OK | MB_ICONERROR);
    desktop_refresh();
}

static void arrange(BOOL by_type)
{
    WritePrivateProfileStringA("DesktopIcons", NULL, NULL, SHELL_INI);
    sort_items(by_type);
    for (int i = 0; i < nitems; i++)
        items[i].x = items[i].y = -1000;
    for (int i = 0; i < nitems; i++) {
        next_free(&items[i].x, &items[i].y, i);
        save_pos(&items[i]);
    }
    sel = -1;
    desktop_repaint();
}

static void line_up(void)
{
    for (int i = 0; i < nitems; i++) {
        int x = items[i].x, y = items[i].y;
        snap(&x, &y);
        if (cell_used(x, y, i))
            next_free(&x, &y, i);
        items[i].x = x;
        items[i].y = y;
        save_pos(&items[i]);
    }
    desktop_repaint();
}

/* ------------------------------------------------------------------ context menus */
enum { DC_OPEN = 1, DC_DELETE, DC_RENAME, DC_PROPS, DC_EMPTY, DC_ARR_NAME, DC_ARR_TYPE, DC_LINEUP, DC_REFRESH,
       DC_NEWFOLDER, DC_NEWSHORTCUT, DC_DESKPROPS, DC_EXPLORE };

static void desk_cmd(MITEM *it, void *ctx)
{
    int i = (int)(INT_PTR)ctx;
    switch (it->cmd) {
    case DC_OPEN:
        open_item(i);
        break;
    case DC_EXPLORE:
        if (i >= 0 && i < nitems)
            open_folder_path(items[i].path);
        break;
    case DC_DELETE:
        delete_item(i);
        break;
    case DC_RENAME:
        rename_item(i);
        break;
    case DC_PROPS:
        if (i >= 0 && i < nitems)
            properties_dialog(items[i].path, items[i].name, items[i].virt);
        break;
    case DC_EMPTY:
        empty_deleted();
        break;
    case DC_ARR_NAME:
        arrange(FALSE);
        break;
    case DC_ARR_TYPE:
        arrange(TRUE);
        break;
    case DC_LINEUP:
        line_up();
        break;
    case DC_REFRESH:
        desktop_refresh();
        break;
    case DC_NEWFOLDER:
        new_folder();
        break;
    case DC_NEWSHORTCUT:
        new_shortcut();
        break;
    case DC_DESKPROPS:
        shell_post(SHCMD_DISPLAY, NULL);
        break;
    }
}

static void fill_arrange(MENU *m, MITEM *p)
{
    menu_add(m, "by Name", -1, DC_ARR_NAME);
    menu_add(m, "by Type", -1, DC_ARR_TYPE);
}

static void fill_new(MENU *m, MITEM *p)
{
    menu_add(m, "Folder", IC_FOLDER, DC_NEWFOLDER);
    menu_add(m, "Shortcut", IC_SHORTCUT, DC_NEWSHORTCUT);
}

static void context_menu(int i, int sx, int sy)
{
    MENU *m = menu_new(MK_POPUP);
    if (i >= 0) {
        DITEM *d = &items[i];
        MITEM *o = menu_add(m, "Open", -1, DC_OPEN);
        o->flags |= MI_BOLD;
        if (d->isdir && file_exists(FILES_EXE))
            menu_add(m, "Explore", -1, DC_EXPLORE);
        menu_add_sep(m);
        if (d->virt == V_BIN)
            menu_add(m, "Empty Deleted Items", -1, DC_EMPTY);
        else {
            MITEM *x = menu_add(m, "Delete", -1, DC_DELETE);
            MITEM *r = menu_add(m, "Rename", -1, DC_RENAME);
            if (d->virt) {
                x->flags |= MI_DISABLED;
                r->flags |= MI_DISABLED;
            }
        }
        menu_add_sep(m);
        menu_add(m, "Properties", -1, DC_PROPS);
    } else {
        menu_add_sub(m, "Arrange Icons", -1, fill_arrange);
        menu_add(m, "Line up Icons", -1, DC_LINEUP);
        menu_add(m, "Refresh", -1, DC_REFRESH);
        menu_add_sep(m);
        menu_add_sub(m, "New", -1, fill_new);
        menu_add_sep(m);
        menu_add(m, "Properties", -1, DC_DESKPROPS);
    }
    menu_popup(m, sx, sy, FALSE, desk_cmd, (void *)(INT_PTR)i);
}

/* ------------------------------------------------------------------ keyboard navigation */
static void move_sel(int dx, int dy)
{
    if (!nitems)
        return;
    if (sel < 0) {
        set_sel(0);
        return;
    }
    int best = -1, bestd = 0x7FFFFFFF;
    for (int i = 0; i < nitems; i++) {
        if (i == sel)
            continue;
        int ddx = items[i].x - items[sel].x, ddy = items[i].y - items[sel].y;
        if ((dx && ddx * dx <= 0) || (dy && ddy * dy <= 0))
            continue;
        int dist = (dx ? ddx * dx : 0) + (dy ? ddy * dy : 0) + 3 * (dx ? (ddy < 0 ? -ddy : ddy) : (ddx < 0 ? -ddx : ddx));
        if (dist < bestd) {
            bestd = dist;
            best = i;
        }
    }
    if (best >= 0)
        set_sel(best);
}

/* ------------------------------------------------------------------ the window */
static void drop_on(int target)
{
    DITEM *src = &items[drag_i], *dst = &items[target];
    if (src->virt)
        return;
    if (dst->virt == V_BIN) {
        if (move_to_deleted(src->path, g_desktop))
            desktop_refresh();
        return;
    }
    if (!dst->isdir)
        return;
    char dest[MAX_PATH];
    path_join(dest, dst->path, path_file(src->path));
    if (!MoveFileA(src->path, dest)) {
        char m[400];
        wsprintfA(m, "Cannot move '%s' into '%s' (error %u).", src->name, dst->name, GetLastError());
        msgbox(g_desktop, m, "Error Moving File", MB_OK | MB_ICONERROR);
        return;
    }
    slog("moved %s -> %s", src->path, dest);
    desktop_refresh();
}

static LRESULT CALLBACK desk_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc, &ps.rcPaint);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *p = (WINDOWPOS *)lp;
        if (!(p->flags & SWP_NOZORDER))
            p->hwndInsertAfter = HWND_BOTTOM;
        return 0;
    }
    case WM_ACTIVATE:
        invalidate_item(sel);
        if (LOWORD(wp) != WA_INACTIVE)
            SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return 0;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int i = hit(x, y);
        SetFocus(h);
        set_sel(i);
        if (i >= 0) {
            mouse_down = TRUE;
            dragging = FALSE;
            drag_i = i;
            down_pt.x = x;
            down_pt.y = y;
            drag_off.x = x - items[i].x;
            drag_off.y = y - items[i].y;
            SetCapture(h);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (mouse_down && drag_i >= 0) {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            if (!dragging && (x - down_pt.x > 4 || down_pt.x - x > 4 || y - down_pt.y > 4 || down_pt.y - y > 4))
                dragging = TRUE;
            if (dragging) {
                invalidate_item(drag_i);
                items[drag_i].x = x - drag_off.x;
                items[drag_i].y = y - drag_off.y;
                invalidate_item(drag_i);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (mouse_down) {
            mouse_down = FALSE;
            ReleaseCapture();
            if (dragging && drag_i >= 0) {
                int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
                dragging = FALSE;
                int ox = down_pt.x - drag_off.x, oy = down_pt.y - drag_off.y;
                /* dropped onto another icon? */
                int t = -1;
                for (int i = nitems - 1; i >= 0; i--) {
                    if (i == drag_i)
                        continue;
                    RECT r = { items[i].x + 10, items[i].y, items[i].x + CELL_W - 10, items[i].y + 40 };
                    POINT p = { x, y };
                    if (PtInRect(&r, p)) {
                        t = i;
                        break;
                    }
                }
                if (t >= 0 && (items[t].isdir || items[t].virt == V_BIN) && !items[drag_i].virt) {
                    items[drag_i].x = ox;
                    items[drag_i].y = oy;
                    desktop_repaint();
                    drop_on(t);
                } else {
                    int nx = items[drag_i].x, ny = items[drag_i].y;
                    snap(&nx, &ny);
                    if (cell_used(nx, ny, drag_i))
                        next_free(&nx, &ny, drag_i);
                    items[drag_i].x = nx;
                    items[drag_i].y = ny;
                    /* pin every icon where it is now, so the others do not flow into the gap */
                    for (int i = 0; i < nitems; i++)
                        save_pos(&items[i]);
                    desktop_repaint();
                    slog("desktop: moved %s to %d,%d", items[drag_i].name, nx, ny);
                }
            }
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        int i = hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (i >= 0)
            open_item(i);
        return 0;
    }
    case WM_RBUTTONDOWN: {
        int i = hit((short)LOWORD(lp), (short)HIWORD(lp));
        SetFocus(h);
        set_sel(i);
        return 0;
    }
    case WM_RBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int i = hit(x, y);
        POINT p = { x, y };
        ClientToScreen(h, &p);
        context_menu(i, p.x, p.y);
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_LEFT:
            move_sel(-1, 0);
            break;
        case VK_RIGHT:
            move_sel(1, 0);
            break;
        case VK_UP:
            move_sel(0, -1);
            break;
        case VK_DOWN:
            move_sel(0, 1);
            break;
        case VK_RETURN:
            open_item(sel);
            break;
        case VK_DELETE:
            delete_item(sel);
            break;
        case VK_F2:
            rename_item(sel);
            break;
        case VK_F5:
            desktop_refresh();
            break;
        case VK_APPS:
            if (sel >= 0)
                context_menu(sel, items[sel].x + 40, items[sel].y + 40);
            break;
        }
        return 0;
    case WM_CHAR:
        if (wp > ' ') {
            /* jump to the next icon whose name starts with the letter */
            for (int k = 1; k <= nitems; k++) {
                int i = (sel + k + nitems) % nitems;
                if ((items[i].name[0] | 32) == ((char)wp | 32)) {
                    set_sel(i);
                    break;
                }
            }
        }
        return 0;
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
        desktop_repaint();
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            DWORD s = compute_sig();
            if (s != dir_sig)
                desktop_refresh();
        }
        return 0;
    case WM_CLOSE:
        shell_post(SHCMD_SHUTDOWN, NULL);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------ folder windows */
typedef struct {
    char name[128];
    char path[MAX_PATH];
    BOOL dir;
    int icon;
} FITEM;

typedef struct {
    HWND hwnd;
    char path[MAX_PATH];
    char title[128];
    int mode;                   /* 0 files, 1 launcher, 2 drives */
    FITEM *it;
    int n;
    int sel, hot;
    int scroll;
    int cols;
    CANVAS cv;
} FOLDERWIN;

#define F_CW 84
#define F_CH 76
#define STATUS_H 20

static void folder_load(FOLDERWIN *f)
{
    xfree(f->it);
    f->it = NULL;
    f->n = 0;
    f->sel = f->hot = -1;
    f->scroll = 0;
    if (f->mode == 2) {
        f->it = xalloc(26 * sizeof(FITEM));
        char drives[128];
        int n = GetLogicalDriveStringsA(sizeof drives, drives);
        for (char *p = drives; p < drives + n && *p && f->n < 26; p += lstrlenA(p) + 1) {
            FITEM *x = &f->it[f->n++];
            char label[32] = "";
            if (GetDriveTypeA(p) == DRIVE_REMOVABLE)
                lstrcpyA(label, "3\xBD Floppy");    /* named without spinning the drive up */
            else
                GetVolumeInformationA(p, label, sizeof label, NULL, NULL, NULL, NULL, 0);
            wsprintfA(x->name, "%s (%c:)", label[0] ? label : "Disk", p[0]);
            scopy(x->path, p, MAX_PATH);
            x->dir = TRUE;
            x->icon = GetDriveTypeA(p) == DRIVE_CDROM ? IC_CDROM : IC_DRIVE;
        }
    } else if (f->mode == 1) {
        char(*list)[MAX_PATH] = xalloc(200 * MAX_PATH);
        int n = list ? winapps_list(list, 200) : 0;
        f->it = xalloc((n + 1) * sizeof(FITEM));
        for (int i = 0; i < n && f->it; i++) {
            FITEM *x = &f->it[f->n++];
            item_display_name(list[i], x->name, sizeof x->name);
            scopy(x->path, list[i], MAX_PATH);
            x->icon = -1;
        }
        xfree(list);
    } else {
        DENTRY *e = xalloc(1000 * sizeof(DENTRY));
        int n = e ? dir_list(f->path, e, 1000, TRUE) : 0;
        f->it = xalloc((n + 1) * sizeof(FITEM));
        for (int i = 0; i < n && f->it; i++) {
            FITEM *x = &f->it[f->n++];
            path_join(x->path, f->path, e[i].name);
            x->dir = (e[i].attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (x->dir)
                scopy(x->name, e[i].name, sizeof x->name);
            else
                item_display_name(x->path, x->name, sizeof x->name);
            x->icon = -1;
        }
        xfree(e);
    }
    const char *t = f->mode == 2 ? "My Computer" : f->title[0] ? f->title : f->path;
    SetWindowTextA(f->hwnd, t);
}

static int folder_cols(FOLDERWIN *f)
{
    RECT r;
    GetClientRect(f->hwnd, &r);
    int c = (r.right - 8) / F_CW;
    return c < 1 ? 1 : c;
}

static void folder_update_scroll(FOLDERWIN *f)
{
    RECT r;
    GetClientRect(f->hwnd, &r);
    int cols = folder_cols(f);
    int rows = (f->n + cols - 1) / cols;
    int total = rows * F_CH + 8, view = r.bottom - STATUS_H;
    if (f->scroll > total - view)
        f->scroll = total - view;
    if (f->scroll < 0)
        f->scroll = 0;
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = total > 0 ? total - 1 : 0;
    si.nPage = view > 0 ? view : 1;
    si.nPos = f->scroll;
    SetScrollInfo(f->hwnd, SB_VERT, &si, TRUE);
}

static void folder_cell(FOLDERWIN *f, int i, RECT *r)
{
    int cols = folder_cols(f);
    int x = 6 + (i % cols) * F_CW, y = 6 + (i / cols) * F_CH - f->scroll;
    SetRect(r, x, y, x + F_CW, y + F_CH);
}

static int folder_hit(FOLDERWIN *f, int x, int y)
{
    POINT p = { x, y };
    for (int i = 0; i < f->n; i++) {
        RECT r;
        folder_cell(f, i, &r);
        InflateRect(&r, -6, -2);
        if (PtInRect(&r, p))
            return i;
    }
    return -1;
}

static HICON fitem_icon(FITEM *x, int size)
{
    if (x->icon >= 0)
        return icon_stock(x->icon, size);
    return icon_for_path(x->path, size);
}

static void folder_paint(FOLDERWIN *f, HDC dc)
{
    RECT cr;
    GetClientRect(f->hwnd, &cr);
    if (!cv_ensure(&f->cv, cr.right, cr.bottom))
        return;
    CANVAS *c = &f->cv;
    fill(c->dc, &cr, sysc(COLOR_WINDOW));
    SelectObject(c->dc, g_font);
    BOOL active = GetForegroundWindow() == f->hwnd;
    int th = tx_height(c->dc);
    for (int i = 0; i < f->n; i++) {
        RECT r;
        folder_cell(f, i, &r);
        if (r.bottom < 0 || r.top > cr.bottom - STATUS_H)
            continue;
        FITEM *x = &f->it[i];
        int ix = r.left + (F_CW - 32) / 2, iy = r.top + 4;
        BOOL s = i == f->sel, hot = f->mode == 1 && i == f->hot;
        if (hot) {
            RECT hr = r;
            InflateRect(&hr, -3, -1);
            edge_thin_raised(c->dc, &hr);
        }
        draw_icon(c, fitem_icon(x, 32), ix, iy, 32);
        if (s) {
            RECT ir = { ix, iy, ix + 32, iy + 32 };
            dither_highlight(c, &ir, NULL, 0, sysc(COLOR_HIGHLIGHT));
        }
        int st[3], ln[3];
        int nl = tx_wrap(c->dc, x->name, F_CW - 8, st, ln, 3);
        if (nl > 2)
            nl = 2;
        int w = 0;
        for (int k = 0; k < nl; k++) {
            int lw = tx_width(c->dc, x->name + st[k], ln[k]);
            if (lw > w)
                w = lw;
        }
        RECT lr = { r.left + (F_CW - w) / 2 - 2, iy + 36, r.left + (F_CW + w) / 2 + 2, iy + 36 + nl * th };
        if (s)
            fill(c->dc, &lr, active ? sysc(COLOR_HIGHLIGHT) : sysc(COLOR_3DFACE));
        for (int k = 0; k < nl; k++) {
            int lw = tx_width(c->dc, x->name + st[k], ln[k]);
            tx_out(c, r.left + (F_CW - lw) / 2, lr.top + k * th, x->name + st[k], ln[k],
                   s && active ? sysc(COLOR_HIGHLIGHTTEXT) : hot ? RGB(0, 0, 160) : sysc(COLOR_WINDOWTEXT));
        }
    }
    if (!f->n) {
        RECT er = { 10, 10, cr.right - 10, 60 };
        tx_paragraph(c, &er,
                     f->mode == 1 ? "This folder is empty. Copy Windows 95 programs and games into "
                                    "C:\\INFINITY\\DESKTOP\\WINAPPS and they appear here."
                                  : "This folder is empty.",
                     sysc(COLOR_GRAYTEXT));
    }
    /* status bar */
    RECT sb = { 0, cr.bottom - STATUS_H, cr.right, cr.bottom };
    fill(c->dc, &sb, sysc(COLOR_3DFACE));
    RECT s1 = { 2, sb.top + 2, cr.right - 2, cr.bottom - 1 };
    edge_thin_sunken(c->dc, &s1);
    char st[MAX_PATH + 32];
    int shown = f->hot >= 0 ? f->hot : f->sel;
    if (shown >= 0 && shown < f->n)
        scopy(st, f->it[shown].path, sizeof st);
    else
        wsprintfA(st, "%d object(s)", f->n);
    RECT tr = { s1.left + 4, s1.top, s1.right - 4, s1.bottom };
    tx_rect(c, &tr, st, sysc(COLOR_BTNTEXT), DT_LEFT);
    BitBlt(dc, 0, 0, cr.right, cr.bottom, c->dc, 0, 0, SRCCOPY);
}

static void folder_open_item(FOLDERWIN *f, int i)
{
    if (i < 0 || i >= f->n)
        return;
    FITEM *x = &f->it[i];
    if (x->dir && f->mode != 1) {
        scopy(f->path, x->path, MAX_PATH);
        f->title[0] = 0;
        f->mode = 0;
        folder_load(f);
        folder_update_scroll(f);
        InvalidateRect(f->hwnd, NULL, FALSE);
        return;
    }
    shell_open_path(x->path, NULL, f->hwnd);
}

static void folder_up(FOLDERWIN *f)
{
    if (f->mode != 0)
        return;
    if (lstrlenA(f->path) <= 3) {
        f->mode = 2;
        f->path[0] = 0;
    } else {
        char t[MAX_PATH];
        path_dir(t, f->path);
        scopy(f->path, t, MAX_PATH);
    }
    f->title[0] = 0;
    folder_load(f);
    folder_update_scroll(f);
    InvalidateRect(f->hwnd, NULL, FALSE);
}

enum { FC_OPEN = 1, FC_DELETE, FC_PROPS, FC_REFRESH, FC_UP, FC_EMPTY };

static void folder_cmd(MITEM *it, void *ctx)
{
    FOLDERWIN *f = ctx;
    /* the window may have closed while the menu was up */
    BOOL alive = FALSE;
    HWND h = f ? f->hwnd : NULL;
    if (h && IsWindow(h) && (FOLDERWIN *)GetWindowLongA(h, GWL_USERDATA) == f)
        alive = TRUE;
    if (!alive)
        return;
    int i = f->sel;
    switch (it->cmd) {
    case FC_OPEN:
        folder_open_item(f, i);
        break;
    case FC_DELETE:
        if (i >= 0 && i < f->n) {
            char m[400];
            BOOL perm = str_istarts(f->it[i].path, DELETED_DIR);
            wsprintfA(m, perm ? "Are you sure you want to permanently delete '%s'?"
                              : "Are you sure you want to send '%s' to Deleted Items?",
                      f->it[i].name);
            if (msgbox(h, m, "Confirm File Delete", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                if (perm) {
                    if (f->it[i].dir) {
                        int budget = 20000;
                        delete_tree(f->it[i].path, 0, &budget);
                        RemoveDirectoryA(f->it[i].path);
                    } else
                        DeleteFileA(f->it[i].path);
                } else
                    move_to_deleted(f->it[i].path, h);
                folder_load(f);
                folder_update_scroll(f);
                InvalidateRect(h, NULL, FALSE);
                desktop_refresh();
            }
        }
        break;
    case FC_PROPS:
        if (i >= 0 && i < f->n)
            properties_dialog(f->it[i].path, f->it[i].name, 0);
        break;
    case FC_REFRESH:
        folder_load(f);
        folder_update_scroll(f);
        InvalidateRect(h, NULL, FALSE);
        break;
    case FC_UP:
        folder_up(f);
        break;
    case FC_EMPTY:
        empty_deleted();
        folder_load(f);
        InvalidateRect(h, NULL, FALSE);
        break;
    }
}

static LRESULT CALLBACK folder_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    FOLDERWIN *f = (FOLDERWIN *)GetWindowLongA(h, GWL_USERDATA);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (f)
            folder_paint(f, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (f) {
            folder_update_scroll(f);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_ACTIVATE:
        InvalidateRect(h, NULL, FALSE);
        break;
    case WM_VSCROLL:
        if (f) {
            RECT r;
            GetClientRect(h, &r);
            int page = r.bottom - STATUS_H;
            switch (LOWORD(wp)) {
            case SB_LINEUP:
                f->scroll -= 24;
                break;
            case SB_LINEDOWN:
                f->scroll += 24;
                break;
            case SB_PAGEUP:
                f->scroll -= page;
                break;
            case SB_PAGEDOWN:
                f->scroll += page;
                break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION:
                f->scroll = HIWORD(wp);
                break;
            }
            folder_update_scroll(f);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (f) {
            f->scroll -= ((short)HIWORD(wp) / WHEEL_DELTA) * 48;
            folder_update_scroll(f);
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (f && f->mode == 1) {
            int i = folder_hit(f, (short)LOWORD(lp), (short)HIWORD(lp));
            if (i != f->hot) {
                f->hot = i;
                InvalidateRect(h, NULL, FALSE);
                TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
                TrackMouseEvent(&t);
            }
        }
        return 0;
    case WM_MOUSELEAVE:
        if (f && f->hot >= 0) {
            f->hot = -1;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (f) {
            f->sel = folder_hit(f, (short)LOWORD(lp), (short)HIWORD(lp));
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (f && f->mode == 1) {
            int i = folder_hit(f, (short)LOWORD(lp), (short)HIWORD(lp));
            if (i >= 0 && i == f->sel)
                folder_open_item(f, i);
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        if (f && f->mode != 1)
            folder_open_item(f, folder_hit(f, (short)LOWORD(lp), (short)HIWORD(lp)));
        return 0;
    case WM_RBUTTONUP:
        if (f) {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            f->sel = folder_hit(f, x, y);
            InvalidateRect(h, NULL, FALSE);
            POINT p = { x, y };
            ClientToScreen(h, &p);
            MENU *m = menu_new(MK_POPUP);
            if (f->sel >= 0) {
                menu_add(m, "Open", -1, FC_OPEN)->flags |= MI_BOLD;
                if (f->mode == 0) {
                    menu_add_sep(m);
                    menu_add(m, "Delete", -1, FC_DELETE);
                }
                menu_add_sep(m);
                menu_add(m, "Properties", -1, FC_PROPS);
            } else {
                if (f->mode == 0 && f->path[0]) {
                    menu_add(m, "Up One Level", -1, FC_UP);
                    menu_add_sep(m);
                }
                if (str_ieq(f->path, DELETED_DIR))
                    menu_add(m, "Empty Deleted Items", -1, FC_EMPTY);
                menu_add(m, "Refresh", -1, FC_REFRESH);
            }
            menu_popup(m, p.x, p.y, FALSE, folder_cmd, f);
        }
        return 0;
    case WM_KEYDOWN:
        if (!f)
            return 0;
        switch (wp) {
        case VK_BACK:
            folder_up(f);
            return 0;
        case VK_RETURN:
            folder_open_item(f, f->sel);
            return 0;
        case VK_F5:
            folder_load(f);
            folder_update_scroll(f);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        case VK_DELETE: {
            MITEM it;
            memset(&it, 0, sizeof it);
            it.cmd = FC_DELETE;
            if (f->mode == 0)
                folder_cmd(&it, f);
            return 0;
        }
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN: {
            int cols = folder_cols(f);
            int d = wp == VK_LEFT ? -1 : wp == VK_RIGHT ? 1 : wp == VK_UP ? -cols : cols;
            int n = f->sel < 0 ? 0 : f->sel + d;
            if (n >= 0 && n < f->n)
                f->sel = n;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        }
        return 0;
    case WM_DESTROY:
        if (f) {
            SetWindowLongA(h, GWL_USERDATA, 0);
            xfree(f->it);
            cv_free(&f->cv);
            xfree(f);
        }
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static BOOL CALLBACK find_folder(HWND h, LPARAM lp)
{
    char cls[32];
    if (!GetClassNameA(h, cls, sizeof cls) || lstrcmpA(cls, FOLDER_CLASS))
        return TRUE;
    FOLDERWIN *f = (FOLDERWIN *)GetWindowLongA(h, GWL_USERDATA);
    const char *path = (const char *)((void **)lp)[0];
    if (f && str_ieq(f->path, path)) {
        ((void **)lp)[1] = h;
        return FALSE;
    }
    return TRUE;
}

HWND folder_open(const char *path, const char *title, int mode)
{
    void *q[2] = { (void *)(path ? path : ""), NULL };
    EnumWindows(find_folder, (LPARAM)q);
    if (q[1]) {
        HWND h = q[1];
        if (IsIconic(h))
            ShowWindow(h, SW_RESTORE);
        SetForegroundWindow(h);
        return h;
    }
    FOLDERWIN *f = xalloc(sizeof *f);
    if (!f)
        return NULL;
    scopy(f->path, path ? path : "", MAX_PATH);
    scopy(f->title, title ? title : "", sizeof f->title);
    f->mode = mode;
    if (mode == 0 && !f->path[0])
        f->mode = 2;
    static int cascade;
    int x = 60 + (cascade % 6) * 26, y = 40 + (cascade % 6) * 26;
    cascade++;
    f->hwnd = CreateWindowExA(0, FOLDER_CLASS, title ? title : path, WS_OVERLAPPEDWINDOW | WS_VSCROLL, x, y, 520, 360,
                              NULL, NULL, g_inst, NULL);
    if (!f->hwnd) {
        xfree(f);
        return NULL;
    }
    SetWindowLongA(f->hwnd, GWL_USERDATA, (LONG)f);
    int ic = mode == 2 ? IC_COMPUTER : mode == 1 ? IC_WINAPPS : str_ieq(path, DELETED_DIR) ? IC_BIN : IC_FOLDER;
    SendMessageA(f->hwnd, WM_SETICON, ICON_BIG, (LPARAM)icon_stock(ic, 32));
    SendMessageA(f->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)icon_stock(ic, 16));
    folder_load(f);
    ShowWindow(f->hwnd, SW_SHOWNORMAL);
    folder_update_scroll(f);
    SetForegroundWindow(f->hwnd);
    UpdateWindow(f->hwnd);
    slog("folder window: %s (mode %d, %d items)", f->mode == 2 ? "My Computer" : f->path, f->mode, f->n);
    return f->hwnd;
}

/* ------------------------------------------------------------------ creation */
void desktop_create(void)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = desk_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = DESK_CLASS;
    RegisterClassA(&wc);
    memset(&wc, 0, sizeof wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = folder_proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hIcon = icon_stock(IC_FOLDER, 32);
    wc.lpszClassName = FOLDER_CLASS;
    RegisterClassA(&wc);
    CreateDirectoryA(DESKTOP_DIR, NULL);
    background_compose();
    scan();
    g_desktop = CreateWindowExA(WS_EX_TOOLWINDOW, DESK_CLASS, "Desktop", WS_POPUP | WS_CLIPCHILDREN, 0, 0, g_sw, g_sh,
                                NULL, NULL, g_inst, NULL);
    SetWindowPos(g_desktop, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(g_desktop, 1, 2000, NULL);
    slog("desktop: %d icons", nitems);
}
