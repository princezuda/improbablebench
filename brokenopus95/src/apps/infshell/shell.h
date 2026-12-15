/* Infinity Shell (INFSHELL.EXE): desktop, taskbar, Start menu with search,
 * Run, Shut Down, Close Program and skins. Every surface is drawn by the
 * shell itself with GDI into off-screen canvases, so it works without the
 * dialog manager or the menu code of USER32. */
#ifndef INFSHELL_APP_SHELL_H
#define INFSHELL_APP_SHELL_H

#include <windows.h>

typedef unsigned int u32;
typedef unsigned char u8;

/* ------------------------------------------------------------------ USER32 shell extensions */
BOOL WINAPI InfUserStartSystem(HWND shell);
BOOL WINAPI InfSetTaskbarWindow(HWND h);
BOOL WINAPI InfGetWindowInfo(HWND h, DWORD *style, DWORD *exstyle, HWND *owner, HICON *icon);
BOOL WINAPI InfSetColorScheme(const COLORREF *c, int n);
void WINAPI InfSetWallpaperMode(int mode);

#define WM_INF_SHELLHOOK 0x0368
#define SHELLHOOK_PRINTSCREEN 0x7F00
#ifndef HSHELL_FLASH
#define HSHELL_FLASH 0x8006
#endif
#ifndef WS_EX_NOACTIVATE
#define WS_EX_NOACTIVATE 0x08000000L
#endif
#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WHEEL_DELTA
#define WHEEL_DELTA 120
#endif
#ifndef VK_LWIN
#define VK_LWIN 0x5B
#define VK_RWIN 0x5C
#endif
#ifndef OCR_NORMAL
#define OCR_NORMAL 32512
#define OCR_IBEAM 32513
#define OCR_WAIT 32514
#define OCR_CROSS 32515
#define OCR_UP 32516
#define OCR_SIZENWSE 32642
#define OCR_SIZENESW 32643
#define OCR_SIZEWE 32644
#define OCR_SIZENS 32645
#define OCR_SIZEALL 32646
#define OCR_NO 32648
#define OCR_HAND 32649
#define OCR_APPSTARTING 32650
#endif

/* ------------------------------------------------------------------ private messages */
#define WM_SH_FIRST       (WM_APP + 0x100)
#define WM_SH_LAUNCHED    (WM_SH_FIRST + 0)   /* lParam = LAUNCHRESULT* (heap) */
#define WM_SH_SAS         (WM_SH_FIRST + 1)   /* Ctrl+Alt+Del */
#define WM_SH_COMMAND     (WM_SH_FIRST + 2)   /* wParam = SHCMD_*, lParam = heap string or 0 */
#define WM_SH_SEARCHDONE  (WM_SH_FIRST + 3)   /* wParam = generation */
#define WM_SH_MENUCLOSE   (WM_SH_FIRST + 4)
#define WM_SH_TASKREFRESH (WM_SH_FIRST + 5)
#define WM_SH_RUNDONE     (WM_SH_FIRST + 6)   /* lParam = RUNJOB* */

enum {
    SHCMD_RUN = 1, SHCMD_SHUTDOWN, SHCMD_CLOSEPROG, SHCMD_STARTMENU, SHCMD_OPEN, SHCMD_SKINS, SHCMD_FIND,
    SHCMD_HELP, SHCMD_CONTROL, SHCMD_FOLDER, SHCMD_DISPLAY, SHCMD_MYCOMPUTER, SHCMD_DELETED,
};

/* ------------------------------------------------------------------ paths */
#define SHELL_ROOT     "C:\\INFINITY"
#define DESKTOP_DIR    "C:\\INFINITY\\DESKTOP"
#define WINAPPS_DIR    "C:\\INFINITY\\DESKTOP\\WINAPPS"
#define STARTMENU_DIR  "C:\\INFINITY\\START MENU"
#define PROGRAMS_DIR   "C:\\INFINITY\\START MENU\\PROGRAMS"
#define DELETED_DIR    "C:\\INFINITY\\DELETED"
#define SKINS_DIR      "C:\\INFINITY\\SKINS"
#define SHELL_INI      "C:\\INFINITY\\SHELL.INI"
#define RUNMRU_FILE    "C:\\INFINITY\\RUNMRU.TXT"
#define RECENT_FILE    "C:\\INFINITY\\RECENT.TXT"
#define FILES_EXE      "C:\\INFINITY\\FILES.EXE"
#define JOTTER_EXE     "C:\\INFINITY\\JOTTER.EXE"
#define DOODLE_EXE     "C:\\INFINITY\\DOODLE.EXE"
#define PROMPT_EXE     "C:\\INFINITY\\PROMPT.EXE"
#define QBASIC_EXE     "C:\\INFINITY\\QBASIC\\QBASIC.EXE"
#define WEB_EXE        "C:\\INFINITY\\WEB.EXE"
#define CALC_EXE       "C:\\INFINITY\\CALC.EXE"
#define DEVMGR_EXE     "C:\\INFINITY\\DEVMGR.EXE"
#define REGEDIT_EXE    "C:\\INFINITY\\REGEDIT.EXE"
#define LOGVIEW_EXE    "C:\\INFINITY\\LOGVIEW.EXE"
#define CONTROL_EXE    "C:\\INFINITY\\CONTROL.EXE"

#define TASKBAR_H 28

/* ------------------------------------------------------------------ globals (main.c) */
extern HINSTANCE g_inst;
extern HWND g_main;             /* hidden: deferred commands, launch results */
extern HWND g_taskbar;
extern HWND g_desktop;
extern int g_sw, g_sh;
extern HFONT g_font, g_font_bold, g_font_big;
void shell_post(int cmd, const char *arg);      /* run a shell command from the main loop */
int shell_cmd_by_name(const char *name);        /* "shell:run" -> SHCMD_RUN */

/* ------------------------------------------------------------------ util.c */
void slog(const char *fmt, ...);
void *xalloc(int n);
void *xrealloc(void *p, int n);
void xfree(void *p);
char *xstrdup(const char *s);
void scopy(char *d, const char *s, int n);
void scat(char *d, const char *s, int n);
int str_ieq(const char *a, const char *b);
int str_ifind(const char *hay, const char *needle);     /* index or -1, case-insensitive */
int str_istarts(const char *s, const char *prefix);
void str_trim(char *s);
int str_to_int(const char *s, const char **end);
const char *path_file(const char *p);
const char *path_ext(const char *p);                    /* ".EXT" or "" */
void path_join(char *out, const char *dir, const char *name);
void path_dir(char *out, const char *p);
void path_strip_ext(char *out, const char *name, int n);
BOOL file_exists(const char *p);
BOOL dir_exists(const char *p);
char *read_file(const char *path, int maxbytes, int *len);
BOOL write_file(const char *path, const char *data, int len);
void ini_get(const char *sec, const char *key, const char *def, char *out, int n);
int ini_get_int(const char *sec, const char *key, int def);
void ini_set(const char *sec, const char *key, const char *val);
BOOL reg_get(HKEY root, const char *sub, const char *value, char *out, int n);
BOOL reg_set(HKEY root, const char *sub, const char *value, const char *data);
void unique_path(char *out, const char *dir, const char *base, const char *ext);
int sort_names_cmp(const char *a, const char *b);

/* a directory listing, bounded */
typedef struct {
    char name[MAX_PATH];
    DWORD attr;
    DWORD size;
    FILETIME mtime;
} DENTRY;
int dir_list(const char *dir, DENTRY *out, int max, BOOL sort);

/* ------------------------------------------------------------------ gfx.c */
typedef struct {
    HDC dc;
    HBITMAP bmp;
    HGDIOBJ old;
    u32 *px;                    /* top-down 0x00RRGGBB */
    int w, h;
} CANVAS;
BOOL cv_ensure(CANVAS *c, int w, int h);
void cv_free(CANVAS *c);
static inline u32 px_rgb(COLORREF c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
static inline COLORREF rgb_px(u32 p) { return RGB((p >> 16) & 255, (p >> 8) & 255, p & 255); }
COLORREF sysc(int idx);
COLORREF mix(COLORREF a, COLORREF b, int t256);   /* a*(256-t)+b*t */
void fill(HDC dc, const RECT *r, COLORREF c);
void fillr(HDC dc, int x, int y, int w, int h, COLORREF c);
void hline(HDC dc, int x0, int x1, int y, COLORREF c);
void vline(HDC dc, int x, int y0, int y1, COLORREF c);
void edge_raised(HDC dc, const RECT *r);          /* button */
void edge_pressed(HDC dc, const RECT *r);
void edge_sunken(HDC dc, const RECT *r);          /* field */
void edge_thin_sunken(HDC dc, const RECT *r);     /* status/tray */
void edge_thin_raised(HDC dc, const RECT *r);
void focus_rect(HDC dc, const RECT *r);
void grad_v(CANVAS *c, const RECT *r, COLORREF top, COLORREF bottom);
void grad_h(CANVAS *c, const RECT *r, COLORREF left, COLORREF right);
int tx_width(HDC dc, const char *s, int n);
int tx_height(HDC dc);
void tx_out(CANVAS *c, int x, int y, const char *s, int n, COLORREF col);
void tx_rect(CANVAS *c, const RECT *r, const char *s, COLORREF col, UINT fmt);   /* DT_LEFT/CENTER/RIGHT, one line, ellipsis */
int tx_wrap(HDC dc, const char *s, int maxw, int *starts, int *lens, int maxlines);
void tx_paragraph(CANVAS *c, const RECT *r, const char *s, COLORREF col);
void tx_vertical(CANVAS *c, int x, int ybottom, const char *s, HFONT f, COLORREF col);
void draw_inf(CANVAS *c, int x, int y, int w, int h, COLORREF col, int thick16);
void blend_argb(CANVAS *c, int dx, int dy, const u32 *src, int sw, int sh);
void shade_rect(CANVAS *c, const RECT *r, COLORREF col, int alpha);
void dither_highlight(CANVAS *c, const RECT *r, const u32 *bg, int bgw, COLORREF col);
void draw_icon(CANVAS *c, HICON ic, int x, int y, int size);
void draw_arrow_right(HDC dc, int x, int y, COLORREF col);
void draw_arrow_down(HDC dc, int x, int y, COLORREF col);
void draw_arrow_up(HDC dc, int x, int y, COLORREF col);
u32 *img_load(const char *path, int *w, int *h);              /* ARGB, straight alpha; xfree */
u32 *img_scale(const u32 *src, int sw, int sh, int dw, int dh);
void gfx_init(void);

/* ------------------------------------------------------------------ icons.c */
enum {
    IC_COMPUTER, IC_PROMPT, IC_JOTTER, IC_DOODLE, IC_BASIC, IC_FILES, IC_FOLDER, IC_BIN, IC_BINFULL, IC_DOC,
    IC_TEXT, IC_IMAGE, IC_WEB, IC_DOS, IC_APP, IC_RUN, IC_SHUTDOWN, IC_SETTINGS, IC_FIND, IC_HELP,
    IC_DOCUMENTS, IC_PROGRAMS, IC_CONTROL, IC_SKINS, IC_DEVMGR, IC_REGEDIT, IC_LOGVIEW, IC_CALC, IC_VOLUME,
    IC_NETWORK, IC_BAS, IC_DRIVE, IC_GAMES, IC_TOOLS, IC_SHORTCUT, IC_BATCH, IC_INFINITY, IC_WINAPPS,
    IC_WARNING, IC_ERROR, IC_INFO, IC_QUESTION, IC_CDROM, IC_COUNT
};
HICON icon_stock(int id, int size);
HICON icon_for_path(const char *path, int size);    /* files, folders, programs, shortcuts (target icon) */
HICON icon_from_exe(const char *path, int size);    /* NULL when the program has none */
int icon_kind_for_ext(const char *ext);
void icons_init(void);

/* ------------------------------------------------------------------ launch.c */
typedef struct {
    char name[128];             /* display: "∞ Prompt" */
    char target[MAX_PATH];
    char args[512];
    char dir[MAX_PATH];
    char icon[MAX_PATH];        /* "builtin:NAME" or path */
} SHORTCUT;
BOOL shortcut_read(const char *path, SHORTCUT *s);
BOOL shortcut_write(const char *path, const SHORTCUT *s);
int builtin_icon_by_name(const char *name);
BOOL is_program_ext(const char *ext);
BOOL is_shortcut_ext(const char *ext);
/* open a path (program, document, folder, shortcut) asynchronously; errors
 * come back as message boxes. Returns FALSE when it could not even start. */
BOOL shell_open_path(const char *path, const char *args, HWND owner);
/* the Run dialog: a command line typed by the user */
BOOL shell_run_command(const char *cmd, HWND owner, char *err, int errn);
enum { RUN_NOTFOUND = 0, RUN_PATH = 1, RUN_URL = 2 };
int run_resolve(const char *cmd, char *path, char *args, int argsn, char *err, int errn);
BOOL shell_start_url(const char *url, HWND owner);
void launch_poll(void);                              /* 1 s tick: timed-out launches */
void launch_result(HWND owner, LPARAM lp);            /* WM_SH_LAUNCHED */
void recent_add(const char *path);
int recent_list(char paths[][MAX_PATH], int max);
void recent_clear(void);
BOOL assoc_command(const char *path, char *cmd, int n);   /* the command line that opens a document */
void open_folder_path(const char *path);             /* Infinity Files or the built-in folder window */

/* ------------------------------------------------------------------ menu.c: popup menus */
typedef struct MENU MENU;
typedef struct MITEM {
    char text[128];
    char sub[128];              /* dimmed second line (search results) */
    char path[MAX_PATH];
    char args[256];
    int icon;                   /* IC_* or -1 */
    HICON hicon;
    int flags;
    int cmd;
    void (*fill)(MENU *m, struct MITEM *parent);
} MITEM;
enum { MI_SEP = 1, MI_SUB = 2, MI_DISABLED = 4, MI_BOLD = 8, MI_CHECK = 16, MI_RADIO = 32 };
enum { MK_POPUP = 0, MK_START = 1 };
struct MENU {
    MITEM *it;
    int n, cap;
    HWND hwnd;
    MENU *parent, *child;
    int parent_index;
    int sel;
    int kind;
    int x, y, w, h;
    int rowh, top, scroll, rows_visible;
    int item_x;                 /* left of the item area (after the start banner) */
    void (*on_cmd)(MITEM *it, void *ctx);
    void *ctx;
    int hover_timer_index;
    BOOL keyboard;
    int bottom_reserved;        /* start menu: the search field */
    int banner_w;
    int fixed_w;
    int anchor_x, anchor_y, anchor_bottom;
    int max_rows;               /* 0: as many as fit on the screen */
};
MENU *menu_new(int kind);
MITEM *menu_add(MENU *m, const char *text, int icon, int cmd);
MITEM *menu_add_sub(MENU *m, const char *text, int icon, void (*fill)(MENU *, MITEM *));
void menu_add_sep(MENU *m);
void menu_clear(MENU *m);
void menu_free(MENU *m);
void menu_popup(MENU *m, int x, int y, int anchor_bottom, void (*on_cmd)(MITEM *, void *), void *ctx);
void menu_close_all(void);
BOOL menu_is_open(void);
MENU *menu_root(void);
void menu_relayout(MENU *m);
void menu_init(void);
LRESULT menu_route_key(UINT msg, WPARAM wp);
HWND menu_prev_foreground(void);
/* start menu hooks implemented in startmenu.c */
int start_paint_extra(MENU *m, CANVAS *c);
BOOL start_key(MENU *m, UINT msg, WPARAM wp);
BOOL start_click(MENU *m, int x, int y);

/* ------------------------------------------------------------------ startmenu.c */
void start_toggle(void);
void start_open(void);
BOOL start_is_open(void);
void start_menu_closed(void);
void start_search_results(int gen);
void fill_programs(MENU *m, MITEM *p);
void fill_games(MENU *m, MITEM *p);
void fill_folder(MENU *m, MITEM *p);
void startmenu_init(void);

/* ------------------------------------------------------------------ search.c */
typedef struct {
    char name[96];
    char path[MAX_PATH];
    char args[256];
    char where[96];
    char key[MAX_PATH];         /* what it opens, for removing duplicates */
    int icon;
    int score;
} SRESULT;
void search_init(void);
int search_start(const char *query, BOOL files_only, const char *root, HWND notify);    /* returns generation */
int search_results(int gen, SRESULT *out, int max, BOOL *done);
void search_cancel(void);
/* the program catalogue: Start menu tree, desktop and winapps */
typedef void (*catalog_fn)(const char *name, const char *path, const char *args, int icon, const char *where,
                           void *ctx);
void catalog_walk(catalog_fn fn, void *ctx);
int winapps_list(char (*paths)[MAX_PATH], int max);
void item_display_name(const char *path, char *out, int n);

/* ------------------------------------------------------------------ desktop.c */
void desktop_create(void);
void desktop_refresh(void);
void desktop_background_changed(void);
void desktop_repaint(void);
extern CANVAS g_bg;             /* composed wallpaper, screen size */
void background_compose(void);
HWND folder_open(const char *path, const char *title, int mode);   /* mode 0 normal, 1 launcher (winapps), 2 drives */
void desktop_open_item_by_path(const char *path);

/* ------------------------------------------------------------------ taskbar.c */
void taskbar_create(void);
void taskbar_shellhook(WPARAM code, HWND h);
void taskbar_refresh(void);
void taskbar_repaint(void);
RECT taskbar_start_rect(void);
void taskbar_set_start_pressed(BOOL p);
void character_event(const char *text);
void character_reload(void);
void tip_show(HWND owner, int x, int y, const char *text);
void tip_hide(void);

/* ------------------------------------------------------------------ dialogs.c */
enum { C_LABEL, C_BUTTON, C_EDIT, C_LIST, C_ICON, C_RADIO, C_CHECK, C_GROUP, C_HLINE, C_CUSTOM };
enum { LN_SELCHANGE = 1, LN_DBLCLK, BN_CLICK, EN_CHANGE_, EN_DROP };
typedef struct {
    char text[260];
    char text2[260];
    int icon;
    HICON hicon;
    LPARAM data;
} LITEM;
typedef struct DLG DLG;
typedef struct CTL {
    int type;
    RECT r;
    char text[1400];
    int id;
    int icon;
    HICON hicon;
    BOOL disabled, is_default, checked, hidden, drop;
    int group;
    /* edit */
    int caret, anchor, scroll_x;
    /* list */
    LITEM *items;
    int n, cap, sel, top, rowh;
    int columns;
    void (*paint)(DLG *d, struct CTL *c, CANVAS *cv);
} CTL;
struct DLG {
    HWND hwnd, owner;
    CTL ctl[48];
    int nctl;
    int focus;
    int pressed, pressed_in;
    CANVAS cv;
    void (*on_cmd)(DLG *d, int id, int code);
    void (*on_timer)(DLG *d);
    void (*on_destroy)(DLG *d);
    LRESULT (*on_msg)(DLG *d, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled);
    void *data;
    int result;
    BOOL done, modal, caret_on;
    int cw, ch;
};
DLG *dlg_create(const char *title, int cw, int ch, HWND owner, int icon);
CTL *dlg_add(DLG *d, int type, int x, int y, int w, int h, const char *text, int id);
CTL *dlg_ctl(DLG *d, int id);
void dlg_set_text(DLG *d, int id, const char *text);
void dlg_focus(DLG *d, int id);
void dlg_show(DLG *d);
int dlg_run_modal(DLG *d);
void dlg_end(DLG *d, int result);
void dlg_invalidate(DLG *d);
void list_clear(CTL *c);
LITEM *list_add(CTL *c, const char *text, const char *text2, int icon, LPARAM data);
void list_ensure_visible(CTL *c);
int msgbox(HWND owner, const char *text, const char *title, UINT type);
void run_dialog(const char *initial);
void shutdown_dialog(void);
void closeprog_dialog(void);
void closeprog_sas(void);
void properties_dialog(const char *path, const char *display_name, int virt);
BOOL browse_dialog(HWND owner, char *path, int n, const char *title, BOOL programs_only);
void find_dialog(void);
void help_dialog(void);
BOOL rename_prompt(HWND owner, const char *title, char *name, int n);
BOOL dlg_is_dialog(HWND h);
void dlgkit_init(void);
void control_panel(void);

/* ------------------------------------------------------------------ skins.c */
typedef struct {
    char name[64];
    char dir[MAX_PATH];
    char title[96];
    COLORREF colors[COLOR_GRADIENTINACTIVECAPTION + 1];
    BOOL have_colors;
    char wallpaper[MAX_PATH];
    int wallmode;
    COLORREF tb_face, tb_text, banner_top, banner_bottom, banner_text, start_text;
    BOOL have_tb;
    char start_image[MAX_PATH];
    char character[MAX_PATH];
    char char_name[64];
    char tips[1024];
    char cursors[8][MAX_PATH];
} SKIN;
extern SKIN g_skin;
extern u32 *g_start_img;
extern int g_start_img_w, g_start_img_h;
BOOL skin_load(const char *name, SKIN *s);
void skin_apply(const char *name, BOOL save);
void skins_dialog(void);
void skins_init(void);
int skin_list(char names[][64], int max);

#endif
