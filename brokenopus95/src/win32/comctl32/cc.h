/* COMCTL32 internals shared by the controls. COMCTL32 is an ordinary
 * per-process DLL: its globals belong to the process that loaded it and each
 * control keeps its state in a heap block hung off its window extra bytes. */
#ifndef INF_CC_H
#define INF_CC_H

#include <windows.h>
#include <commctrl.h>
#include <stddef.h>

/* values the 4.00-era headers leave out or gate behind newer versions */
#ifndef CCM_FIRST
#define CCM_FIRST 0x2000
#endif
#ifndef CCM_SETUNICODEFORMAT
#define CCM_SETUNICODEFORMAT (CCM_FIRST + 5)
#define CCM_GETUNICODEFORMAT (CCM_FIRST + 6)
#endif
#ifndef CCM_SETVERSION
#define CCM_SETVERSION (CCM_FIRST + 7)
#define CCM_GETVERSION (CCM_FIRST + 8)
#endif
#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WM_MOUSELEAVE
#define WM_MOUSELEAVE 0x02A3
#endif

#define CC_ALLOC(n)      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n))
#define CC_REALLOC(p, n) ((p) ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (p), (n)) : CC_ALLOC(n))
#define CC_FREE(p)       ((p) ? HeapFree(GetProcessHeap(), 0, (p)) : 0)

/* per-window state: a pointer at offset 0 of the window extra bytes */
#define CC_GETSTATE(h)    ((void *)GetWindowLongA((h), 0))
#define CC_SETSTATE(h, p) SetWindowLongA((h), 0, (LONG)(p))

#define CC_ABS(x) ((x) < 0 ? -(x) : (x))
#define CC_MIN(a, b) ((a) < (b) ? (a) : (b))
#define CC_MAX(a, b) ((a) > (b) ? (a) : (b))

extern HINSTANCE cc_inst;

/* registration of each window class (done once per process) */
void toolbar_register(void);
void status_register(void);
void tooltips_register(void);
void progress_register(void);
void trackbar_register(void);
void updown_register(void);
void listview_register(void);
void treeview_register(void);
void header_register(void);
void tab_register(void);
void hotkey_register(void);
void animate_register(void);
void dragl_register(void);
ATOM cc_register(const char *name, WNDPROC proc, UINT style, HCURSOR cursor, HBRUSH bg, int extra);

/* strings: controls keep ANSI text; W messages convert on entry */
char *cc_strdup(const char *s);
char *cc_strdup_w(const WCHAR *s);          /* wide -> new ANSI copy */
WCHAR *cc_wstrdup_a(const char *s);         /* ANSI -> new wide copy */
void cc_setstr(char **dst, const char *src);    /* keeps LPSTR_TEXTCALLBACKA as a marker */
void cc_setstr_w(char **dst, const WCHAR *src);
#define CC_CALLBACK ((char *)LPSTR_TEXTCALLBACKA)
#define CC_ISCALLBACK(p) ((p) == CC_CALLBACK)
void cc_a2w(const char *a, WCHAR *w, int n);
void cc_w2a(const WCHAR *w, char *a, int n);

/* notifications */
LRESULT cc_notify(HWND self, HWND to, UINT code, NMHDR *nm);
LRESULT cc_notify_simple(HWND self, HWND to, UINT code);
BOOL cc_parent_unicode(HWND self, HWND parent);     /* WM_NOTIFYFORMAT */
void cc_command(HWND self, HWND to, WORD code);

/* drawing */
HFONT cc_gui_font(void);
void cc_fill(HDC dc, const RECT *r, COLORREF c);
void cc_fill_sys(HDC dc, const RECT *r, int idx);
void cc_draw_text(HDC dc, const char *s, RECT *r, UINT fmt, BOOL disabled);
int cc_text_width(HDC dc, const char *s);
void cc_draw_dither(HDC dc, const RECT *r, COLORREF a, COLORREF b);
HBRUSH cc_dither_brush(void);
int cc_font_height(HWND h, HFONT f);

/* image list internals used by the drag code and the controls */
typedef struct _IMAGELIST IMAGELIST;
void imagelist_draw_state(HIMAGELIST il, int i, HDC dc, int x, int y, UINT style, BOOL disabled);

/* the toolbar's built-in images */
int cc_std_images(int id, HIMAGELIST il);
int cc_std_count(int id);

/* dialog template helpers used by the property sheet */
void cc_template_size(const void *tmpl, BOOL *ex, int *cx, int *cy, DWORD *style);

#endif
