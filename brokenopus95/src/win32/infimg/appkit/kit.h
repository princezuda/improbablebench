/* Infinity 95 application kit: the pieces FILES, JOTTER, DOODLE, DEVMGR,
 * REGEDIT, LOGVIEW and CONTROL share. Compiled into each program (each app
 * directory has a kit.c that includes kit_all.c), so nothing here is a
 * system interface.
 *
 *  - USER32 entry points that may be missing on older builds of the system
 *    (menus, MessageBox) are looked up at run time; when absent the kit
 *    supplies a working stand-in (a menu strip and popups drawn with GDI,
 *    a message box built from Button and Static controls).
 *  - Dialogs are built in code and run by the kit's own modal loop.
 *  - KitEdit: single-line edit used when the system Edit class is not
 *    functional. KitList / KitTree: list view (icons, list, details) and
 *    tree view drawn with GDI.
 */
#ifndef INF_APPKIT_H
#define INF_APPKIT_H
#include <windows.h>

#define KIT_ARRAY(a) ((int)(sizeof(a) / sizeof((a)[0])))

void kit_init(HINSTANCE inst);
extern HINSTANCE kit_inst;
extern HFONT kit_font, kit_font_bold, kit_font_fixed;
void kit_log(const char *fmt, ...);
void kit_fmt(char *buf, int n, const char *fmt, ...);

/* ---- memory and strings ---- */
void *kit_alloc(DWORD n);          /* zeroed */
void *kit_realloc(void *p, DWORD n);
void kit_free(void *p);
char *kit_strdup(const char *s);
int kit_stricmp(const char *a, const char *b);
int kit_strnicmp(const char *a, const char *b, int n);
const char *kit_stristr(const char *hay, const char *needle);
BOOL kit_wildmatch(const char *pat, const char *s);   /* * and ?, case-insensitive */
void kit_fmt_size(char *buf, int n, DWORD lo, DWORD hi);  /* "12 KB" */
void kit_fmt_filetime(char *buf, int n, const FILETIME *ft);
void kit_fmt_num(char *buf, int n, DWORD v);             /* 1,234,567 */

/* ---- paths ---- */
void kit_path_normalize(const char *in, char *out, int n);  /* resolves . and .., both slash kinds */
void kit_path_join(char *out, int n, const char *dir, const char *name);
const char *kit_path_name(const char *p);                    /* last component */
const char *kit_path_ext(const char *p);                     /* ".txt" or "" */
void kit_path_parent(const char *p, char *out, int n);       /* "C:\" stays "C:\" */
BOOL kit_is_dir(const char *p);
BOOL kit_exists(const char *p);

/* ---- USER32 run-time lookups ---- */
int kit_msgbox(HWND owner, const char *text, const char *caption, UINT flags);
void kit_error(HWND owner, const char *caption, const char *fmt, ...);   /* adds the system error text */
BOOL kit_have_real_menus(void);

/* menus: real USER32 menus when available, the kit's otherwise */
HMENU kit_menu_bar(void);
HMENU kit_menu_popup(void);
void kit_menu_add(HMENU m, UINT id, const char *text);        /* id 0 and text NULL = separator */
void kit_menu_sub(HMENU m, HMENU sub, const char *text);
void kit_menu_sep(HMENU m);
void kit_menu_set(HWND w, HMENU bar);
void kit_menu_check(HMENU m, UINT id, BOOL on);
void kit_menu_enable(HMENU m, UINT id, BOOL on);
UINT kit_menu_track(HMENU popup, HWND owner, int sx, int sy);  /* returns the chosen id or 0 */
void kit_client_rect(HWND w, RECT *r);         /* client area below a kit menu strip */
BOOL kit_menu_translate(MSG *m);              /* Alt / F10 keyboard access for kit menus */

/* accelerators handled by the application loop */
typedef struct {
    BYTE ctrl, shift, alt;
    WORD vk;
    WORD cmd;
} kit_accel;
BOOL kit_translate_accel(HWND w, MSG *m, const kit_accel *tab, int n);
/* a standard message loop: accelerators, kit menu keys, dialog navigation */
int kit_run(HWND main, const kit_accel *tab, int n);

/* ---- dialogs ---- */
typedef INT_PTR (*kit_dlgproc)(HWND dlg, UINT msg, WPARAM wp, LPARAM lp, void *ctx);
HWND kit_dlg_begin(HWND owner, const char *title, int cw, int ch);
HWND kit_dlg_item(HWND dlg, const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id);
int kit_dlg_run(HWND dlg, kit_dlgproc proc, void *ctx);
void kit_dlg_end(HWND dlg, int result);
void *kit_dlg_ctx(HWND dlg);
void kit_dlg_settext(HWND dlg, int id, const char *s);
void kit_dlg_gettext(HWND dlg, int id, char *s, int n);
int kit_dlg_getint(HWND dlg, int id, BOOL *ok);
void kit_dlg_check(HWND dlg, int id, BOOL on);
BOOL kit_dlg_checked(HWND dlg, int id);
/* prompts for one line of text; returns FALSE on Cancel */
BOOL kit_input(HWND owner, const char *title, const char *prompt, char *buf, int n);
/* file dialog: COMDLG32 when present, the kit's own otherwise */
BOOL kit_file_dialog(HWND owner, BOOL save, const char *title, const char *filter /* "Text|*.txt|All|*.*" */,
                     const char *defext, char *path, int n);
const char *kit_edit_class(void);             /* "Edit", or "KitEdit" when Edit does not work */
HWND kit_focus_next(HWND dlg, HWND from, BOOL back);

/* ---- drawing ---- */
void kit_draw_3d(HDC dc, const RECT *r, BOOL sunken);
void kit_fill(HDC dc, const RECT *r, COLORREF c);
void kit_fill_sys(HDC dc, const RECT *r, int idx);
enum { KI_FOLDER, KI_FOLDER_OPEN, KI_FILE, KI_TEXT, KI_IMAGE, KI_PROGRAM, KI_DRIVE, KI_CDROM, KI_COMPUTER,
       KI_SYSFILE, KI_LOG, KI_REG, KI_DEVICE, KI_CONTROL, KI_KEY, KI_VALUE_STR, KI_VALUE_BIN, KI_FLOPPY, KI_COUNT };
void kit_draw_icon(HDC dc, int x, int y, int size, int kind);  /* size 16 or 32 */

/* ---- KitList ---- */
enum { KL_ICON = 0, KL_SMALLICON, KL_LIST, KL_DETAILS };
#define KL_MAXCOL 6
typedef struct {
    char *text[KL_MAXCOL];
    int icon;                   /* KI_* or >= 1000: application icon id */
    LPARAM data;
    BYTE sel, cut;
} kl_item;
typedef void (*kl_drawicon)(HWND list, HDC dc, int x, int y, int size, kl_item *it);
/* WM_NOTIFY codes sent to the parent (hdr.idFrom = control id) */
enum { KLN_SELCHANGE = 1, KLN_ACTIVATE, KLN_RCLICK, KLN_BEGINDRAG, KLN_KEYDOWN, KLN_COLUMNCLICK, KLN_ENDEDIT,
       KLN_BGRCLICK };
typedef struct {
    NMHDR hdr;
    int item, col;
    POINT pt;                   /* screen coordinates */
    UINT key;
    const char *text;           /* KLN_ENDEDIT: new label (NULL = cancelled) */
} kl_notify;
void kitlist_register(void);
HWND kitlist_create(HWND parent, int id, DWORD style);
void kitlist_set_view(HWND l, int view);
int kitlist_get_view(HWND l);
void kitlist_add_column(HWND l, const char *title, int width, BOOL right);
int kitlist_add(HWND l, const char *text, int icon, LPARAM data);
void kitlist_set_text(HWND l, int item, int col, const char *text);
void kitlist_clear(HWND l);
int kitlist_count(HWND l);
kl_item *kitlist_item(HWND l, int i);
int kitlist_next_sel(HWND l, int after);     /* -1 = none */
int kitlist_sel_count(HWND l);
void kitlist_select(HWND l, int i, BOOL on);
void kitlist_select_all(HWND l, BOOL on);
int kitlist_focus(HWND l);
void kitlist_set_focus(HWND l, int i);       /* moves focus, selects only it, scrolls into view */
void kitlist_ensure_visible(HWND l, int i);
void kitlist_sort(HWND l, int (*cmp)(const kl_item *, const kl_item *, void *), void *ctx);
void kitlist_set_drawicon(HWND l, kl_drawicon fn);
void kitlist_set_drophilite(HWND l, int i);
int kitlist_hit(HWND l, int x, int y);       /* client coordinates, -1 = none */
void kitlist_edit_label(HWND l, int i);
void kitlist_redraw(HWND l);
void kitlist_set_empty_text(HWND l, const char *s);

/* ---- KitTree ---- */
typedef struct kt_node kt_node;
struct kt_node {
    char *text;
    int icon, icon_open;
    LPARAM data;
    kt_node *parent, *child, *next;
    BYTE expanded, has_children, loaded, dummy;
};
enum { KTN_SELCHANGE = 20, KTN_EXPANDING, KTN_RCLICK, KTN_ACTIVATE, KTN_KEYDOWN };
typedef struct {
    NMHDR hdr;
    kt_node *node;
    POINT pt;
    UINT key;
} kt_notify;
void kittree_register(void);
HWND kittree_create(HWND parent, int id, DWORD style);
kt_node *kittree_add(HWND t, kt_node *parent, const char *text, int icon, int icon_open, LPARAM data,
                     BOOL has_children);
void kittree_delete_children(HWND t, kt_node *n);
void kittree_delete(HWND t, kt_node *n);
void kittree_clear(HWND t);
void kittree_expand(HWND t, kt_node *n, BOOL on);
void kittree_select(HWND t, kt_node *n);
kt_node *kittree_selected(HWND t);
kt_node *kittree_root(HWND t);
void kittree_set_text(HWND t, kt_node *n, const char *text);
void kittree_set_drophilite(HWND t, kt_node *n);
kt_node *kittree_hit(HWND t, int x, int y);
void kittree_redraw(HWND t);
void kittree_ensure_visible(HWND t, kt_node *n);
void kittree_sort_children(HWND t, kt_node *n);

/* ---- KitEdit (single line) ---- */
void kitedit_register(void);
/* Enter / Escape in a single-line edit arrive at its parent as WM_COMMAND
 * with these notification codes (KitEdit natively, Edit after kit_edit_keys) */
#define KITEN_RETURN 0x0501
#define KITEN_ESCAPE 0x0502
void kit_edit_keys(HWND edit);

/* ---- settings: registry when ADVAPI32 is there, INI file otherwise ---- */
DWORD kit_get_setting(const char *app, const char *key, DWORD def);
void kit_set_setting(const char *app, const char *key, DWORD v);
BOOL kit_get_setting_str(const char *app, const char *key, char *buf, int n);
void kit_set_setting_str(const char *app, const char *key, const char *v);

/* ADVAPI32 registry functions, loaded on demand (NULL when absent) */
typedef struct {
    LONG(WINAPI *OpenKeyExA)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
    LONG(WINAPI *CreateKeyExA)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
    LONG(WINAPI *CloseKey)(HKEY);
    LONG(WINAPI *QueryValueExA)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    LONG(WINAPI *SetValueExA)(HKEY, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
    LONG(WINAPI *DeleteValueA)(HKEY, LPCSTR);
    LONG(WINAPI *DeleteKeyA)(HKEY, LPCSTR);
    LONG(WINAPI *EnumKeyExA)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPSTR, LPDWORD, PFILETIME);
    LONG(WINAPI *EnumValueA)(HKEY, DWORD, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    LONG(WINAPI *QueryInfoKeyA)(HKEY, LPSTR, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD,
                                LPDWORD, LPDWORD, PFILETIME);
    LONG(WINAPI *FlushKey)(HKEY);
} kit_reg_api;
const kit_reg_api *kit_reg(void);   /* NULL when there is no registry */

/* process launching */
BOOL kit_run_program(HWND owner, const char *exe, const char *args, const char *dir);
/* open a document with its associated program (registry, then built-in table) */
BOOL kit_open_document(HWND owner, const char *path);
BOOL kit_open_document_verb(HWND owner, const char *path, const char *verb);   /* NULL = open */
int kit_document_verbs(const char *ext, char verbs[][32], char labels[][64], int max);
BOOL kit_find_association(const char *ext, char *cmd, int n);

#endif
