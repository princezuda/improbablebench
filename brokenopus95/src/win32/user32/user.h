/* USER32 internals. Like Windows 95, the window tree, classes, message
 * queues, menus, icons and timers live in memory shared by every process and
 * are guarded by the one USER/GDI lock (the Win16Mutex role). A window's
 * procedure runs only on the thread that created the window; other threads
 * reach it through that thread's queue. */
#ifndef INF_USER_H
#define INF_USER_H

#define OEMRESOURCE
#include "../gdi32/gdi.h"

/* values the public headers leave out (undocumented or newer than 4.0) */
/* GDI internals reached through GDI32 exports */
DC *WINAPI InfDcGet(HDC h);
void WINAPI InfDcUpdateClip(DC *dc);
#define dc_get InfDcGet
#define dc_update_clip InfDcUpdateClip

#ifndef DCX_USESTYLE
#define DCX_USESTYLE 0x00010000
#endif
#ifndef GW_ENABLEDPOPUP
#define GW_ENABLEDPOPUP 6
#endif
#ifndef WM_SYSTIMER
#define WM_SYSTIMER 0x0118
#endif
#ifndef WM_CTLCOLOR
#define WM_CTLCOLOR 0x0019
#endif
#ifndef SWP_NOCLIENTSIZE
#define SWP_NOCLIENTSIZE 0x0800
#define SWP_NOCLIENTMOVE 0x1000
#endif
#include "dispinfo.h"

/* ------------------------------------------------------------------ private messages */
#define WM_INF_FIRST        0x0360
#define WM_INF_SETWINDOWPOS (WM_INF_FIRST + 0)  /* lParam = shared WINDOWPOS: run SetWindowPos on the owner thread */
#define WM_INF_SHOWWINDOW   (WM_INF_FIRST + 1)  /* wParam = SW_* */
#define WM_INF_DESTROY      (WM_INF_FIRST + 2)  /* destroy a window owned by this thread */
#define WM_INF_RAWMOUSE     (WM_INF_FIRST + 3)  /* input queue only: untranslated mouse event */
#define WM_INF_RAWKEY       (WM_INF_FIRST + 4)  /* input queue only: untranslated key */
#define WM_INF_ACTIVATE     (WM_INF_FIRST + 5)  /* wParam = activate this window (foreground change) */
#define WM_INF_CALL         (WM_INF_FIRST + 6)  /* run a function on the owner thread */
#define WM_INF_TRAYNOTIFY   (WM_INF_FIRST + 7)
#define WM_INF_SHELLHOOK    (WM_INF_FIRST + 8)  /* sent to the shell: wParam HSHELL_*, lParam hwnd */
#define WM_INF_DEACTIVATE   (WM_INF_FIRST + 11) /* another thread took the foreground: wParam = its window */
#define WM_INF_LAST         (WM_INF_FIRST + 15)

/* ------------------------------------------------------------------ atoms */
ATOM user_add_atom(const char *s);
ATOM user_find_atom(const char *s);
int user_atom_name(ATOM a, char *buf, int n);

/* ------------------------------------------------------------------ classes */
typedef struct CLS {
    struct CLS *next;
    ATOM atom;
    UINT style;
    WNDPROC proc;
    BOOL unicode;
    int cbcls, cbwnd;
    HINSTANCE inst;
    HICON icon, iconsm;
    HCURSOR cursor;
    HBRUSH bg;
    char *menuname;             /* string or MAKEINTRESOURCE */
    DWORD pid;                  /* 0: system class, visible to everyone */
    BOOL global;
    HDC classdc;
    int refs;
    BYTE extra[1];
} CLS;

CLS *class_find(const char *name, HINSTANCE inst, DWORD pid);
CLS *class_find_atom(ATOM a, DWORD pid);

/* ------------------------------------------------------------------ properties */
typedef struct PROP {
    struct PROP *next;
    ATOM atom;
    char *name;                 /* when not an atom */
    HANDLE data;
} PROP;

/* ------------------------------------------------------------------ scroll bars */
typedef struct SBINFO {
    int min, max, page, pos, trackpos;
    UINT flags;                 /* ESB_* disabled arrows */
    BOOL shown;
} SBINFO;

/* ------------------------------------------------------------------ windows */
struct QUEUE;

enum {
    WF_NCPAINT = 0x0001,        /* frame needs WM_NCPAINT */
    WF_ERASE = 0x0002,          /* background needs WM_ERASEBKGND */
    WF_INTERNALPAINT = 0x0004,
    WF_DESTROYING = 0x0008,
    WF_CREATED = 0x0010,
    WF_ACTIVEFRAME = 0x0020,    /* caption drawn active */
    WF_DIALOG = 0x0040,
    WF_INPAINT = 0x0080,
    WF_DESTROYED = 0x0100,
    WF_MAPPED = 0x0200,         /* has been shown once (WM_SHOWWINDOW sent) */
    WF_SENTSIZE = 0x0400,
    WF_HIDDEN_BY_OWNER = 0x0800,
    WF_MDICHILD = 0x1000,
    WF_NOPAINTFRAME = 0x2000,
    WF_FULLSCREEN = 0x4000,
    WF_MENUBARDIRTY = 0x8000,
    WF_HUNGFRAME = 0x10000,     /* frame painted by the system on behalf of a hung thread */
    WF_TRAY = 0x20000,
    WF_ERASEPENDING_CHILDREN = 0x40000,
};

typedef struct WND {
    HWND self;
    DWORD magic;
    CLS *cls;
    DWORD style, exstyle;
    RECT rw, rc;                /* window and client rectangles in parent-client coordinates */
    struct WND *parent, *owner;
    struct WND *child;          /* topmost child */
    struct WND *next, *prev;    /* siblings, next = below */
    char *text;
    WNDPROC proc;
    BOOL unicode;
    UINT_PTR id;                /* child id, or HMENU of a top-level window */
    HINSTANCE inst;
    DWORD tid, pid;
    struct QUEUE *q;
    LONG_PTR userdata;
    RGN *update;                /* screen coordinates, NULL = nothing to paint */
    DWORD flags;
    RGN *wrgn;                  /* SetWindowRgn, window coordinates */
    HMENU sysmenu;
    HICON icon, icon_sm;
    PROP *props;
    SBINFO *hsb, *vsb;
    HDC owndc;
    RECT normal;                /* restored position (parent-client coords) */
    POINT minpos, maxpos;
    HWND last_active;           /* for owners: last active popup */
    int hotkey;
    DWORD ctx_help;
    int nextra;
    BYTE extra[1];
} WND;

#define WND_MAGIC 0x444E5749u   /* 'IWND' */
#define HWND_BASE 0x0100
#define MAX_WINDOWS 8000

extern WND **wnd_table;
WND *wnd_get(HWND h);           /* NULL if not a live window */
WND *wnd_get_valid(HWND h);     /* also sets ERROR_INVALID_WINDOW_HANDLE */
static inline HWND hwnd_of(WND *w) { return w ? w->self : NULL; }
WND *wnd_desktop(void);
extern HWND desktop_hwnd;
extern WND *desktop_wnd;
WND *wnd_top_level(WND *w);     /* the top-level ancestor (child of the desktop) */
BOOL wnd_is_visible(WND *w);    /* w and every ancestor visible */
BOOL wnd_is_child(WND *parent, WND *w);
void wnd_link(WND *w, WND *parent, WND *after);   /* after: NULL = top, (WND*)1 = bottom */
void wnd_unlink(WND *w);
void wnd_screen_rect(WND *w, RECT *r);            /* window rect in screen coords */
void wnd_client_screen(WND *w, RECT *r);          /* client rect in screen coords */
POINT wnd_client_origin(WND *w);                  /* client (0,0) in screen coords */
BOOL wnd_owned_by_thread(WND *w);
LRESULT wnd_send(WND *w, UINT msg, WPARAM wp, LPARAM lp);   /* SendMessage, lock released around the call */
void wnd_destroy_thread_windows(DWORD tid);
void wnd_destroy_process_windows(DWORD pid);

/* ------------------------------------------------------------------ queues */
typedef struct QMSG {
    struct QMSG *next;
    MSG m;
    LPARAM extra;
} QMSG;

enum { SMF_NOTIFY = 1, SMF_CALLBACK = 2, SMF_ABORTED = 4, SMF_REPLIED = 8, SMF_TIMEOUT = 16, SMF_UNICODE = 32 };

typedef struct SMSG {
    struct SMSG *next;
    struct QUEUE *from, *to;
    HWND hwnd;
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    LRESULT result;
    volatile LONG done;
    int flags;
    SENDASYNCPROC cb;
    ULONG_PTR cbdata;
    void *marshal;
    int marshal_kind;
    LPARAM orig_lp;
    struct SMSG *outer;         /* receiver's stack */
} SMSG;

typedef struct CARET {
    HWND hwnd;
    HBITMAP bmp;
    int w, h, x, y;
    int hidden;                 /* HideCaret nesting */
    BOOL on;                    /* currently drawn (inverted) */
    UINT blink;
    DWORD next_toggle;
} CARET;

typedef struct QUEUE {
    struct QUEUE *next;
    DWORD tid, pid;
    HANDLE thread;              /* handle valid in the shell's process for the reaper; 0 otherwise */
    volatile LONG wake;
    volatile LONG waiting;
    QMSG *posted, *posted_tail;
    QMSG *input, *input_tail;
    SMSG *sent, *sent_tail;
    SMSG *receiving;
    SMSG *replies;
    BOOL quit;
    int quit_code;
    HWND focus, active, capture;
    int capture_kind;
    BYTE keys[256];
    DWORD msgtime;
    POINT msgpos;
    LPARAM msgextra;
    DWORD last_get;             /* tick of the last GetMessage/PeekMessage (hung detection) */
    BOOL in_get;
    CARET caret;
    HCURSOR cursor;
    int cursor_count;
    int menu_mode;
    HWND menu_owner;
    struct HOOK *hooks[16];
    BOOL dead;
    DWORD flags;
    DWORD wake_bits, changed_bits;  /* QS_* */
    HWND unvalidated;               /* WM_PAINT dispatched without validation (livelock valve) */
    int unvalidated_count;
    HWND last_click_hwnd;
    UINT last_click_msg;
    DWORD last_click_time;
    POINT last_click_pt;
    HWND mouse_hwnd;            /* for WM_MOUSELEAVE */
    DWORD track_flags;
    HWND track_hwnd;
    HWND drag_hwnd;
    int modal;                  /* modal loop nesting (dialogs, menus, move/size) */
} QUEUE;

#define QF_SYSTEM 1             /* the shell's input thread */
#define QF_SHELL 2

QUEUE *queue_current(void);     /* creates the calling thread's queue on demand */
QUEUE *queue_for_thread(DWORD tid);
void queue_wake(QUEUE *q);
void queue_post(QUEUE *q, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void queue_post_input(QUEUE *q, const MSG *m, LPARAM extra, BOOL coalesce);
void queue_destroy(QUEUE *q);
void queue_reap_dead(void);
LRESULT msg_send(WND *w, UINT msg, WPARAM wp, LPARAM lp, UINT flags, UINT timeout, DWORD_PTR *res);
BOOL msg_peek(MSG *m, HWND hwnd, UINT lo, UINT hi, UINT remove, BOOL wait, BOOL unicode);
void msg_process_sent(QUEUE *q);
LRESULT call_wndproc(WND *w, HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL unicode_caller);
LRESULT user_call_ansi(WNDPROC p, HWND h, UINT msg, WPARAM wp, LPARAM lp);   /* ANSI proc, Unicode message */
BOOL user_pump_one(HWND filter_hwnd, BOOL wait, MSG *out);
extern QUEUE *queues;
extern QUEUE *fg_queue;         /* foreground (active) queue */
extern QUEUE *sys_queue;        /* the system input thread */
extern HWND shell_hwnd;         /* receives WM_INF_SHELLHOOK */
extern HWND taskbar_hwnd;

/* ------------------------------------------------------------------ hooks */
typedef struct HOOK {
    struct HOOK *next;
    int id;
    HOOKPROC proc;
    HINSTANCE mod;
    DWORD tid, pid;
    BOOL unicode;
    BOOL global;
} HOOK;
extern HOOK *global_hooks[16];
LRESULT hook_call(int id, int code, WPARAM wp, LPARAM lp);
BOOL hook_present(int id);

/* ------------------------------------------------------------------ timers */
typedef struct TIMER {
    struct TIMER *next;
    HWND hwnd;
    UINT_PTR id;
    DWORD tid;
    UINT period;
    DWORD due;
    TIMERPROC proc;
    BOOL system;
    BOOL fired;
} TIMER;
BOOL timer_check(QUEUE *q, MSG *m, HWND hwnd, UINT lo, UINT hi, BOOL remove);
DWORD timer_next_due(QUEUE *q);
void timer_kill_window(HWND h);
void timer_kill_thread(DWORD tid);

/* ------------------------------------------------------------------ positions, painting */
void win_vis_region(WND *w, DWORD dcx, RGN *out, POINT *origin);
void win_invalidate(WND *w, const RGN *screen_rgn, UINT flags);   /* RDW_* */
void win_invalidate_screen(const RGN *screen_rgn);                /* every window intersecting */
void win_validate(WND *w, const RGN *screen_rgn, BOOL children);
WND *win_find_paint(QUEUE *q, HWND filter);
void win_bump_vis(void);        /* windows moved: every DC recomputes its visible region */
extern volatile DWORD vis_generation;
BOOL win_set_pos(WND *w, HWND after, int x, int y, int cx, int cy, UINT flags);
BOOL win_show(WND *w, int cmd);
void win_activate(WND *w, BOOL mouse);
void win_activate_other(HWND h);
void win_set_foreground(WND *w);
void win_update_frames(void);
void win_nc_calc(WND *w, RECT *rw, RECT *rc);
WND *win_from_point(WND *parent, POINT pt, BOOL skip_disabled, BOOL use_hittest);
void win_minmax_info(WND *w, MINMAXINFO *mmi);
void win_move_size_loop(WND *w, WPARAM cmd, POINT pt);
void win_fix_zorder_topmost(WND *w);
BOOL win_ancestors_enabled(WND *w);

/* non-client */
LRESULT nc_hittest(WND *w, POINT pt);
void nc_paint(WND *w, HRGN rgn, BOOL force_active);
void nc_calcsize(WND *w, RECT *r);
int nc_caption_height(WND *w);
void nc_border_size(WND *w, int *bx, int *by);
LRESULT nc_lbuttondown(WND *w, WPARAM ht, POINT pt);
LRESULT nc_lbuttondblclk(WND *w, WPARAM ht, POINT pt);
void nc_draw_caption(HDC hdc, WND *w, const RECT *r, BOOL active);
void nc_track_button(WND *w, int ht);

/* menus (menu.c). Menus live in shared memory so any thread can draw or
 * track them; HMENU values are small handles into a shared table. */
BOOL menu_is_valid(HMENU h);
int menu_bar_height(WND *w, int width);             /* lays the bar out for this width; lock held */
void menu_draw_bar(HDC hdc, WND *w, const RECT *r); /* r: the bar area in window coordinates */
/* modal tracking of the window's menu bar or system menu, called from
 * DefWindowProc on the owner thread with the lock NOT held.
 * ht = HTMENU or HTSYSMENU, pt = screen point of the click (or -1,-1 when
 * started from the keyboard: key = the character (Alt+key) or 0 for F10/Alt) */
void menu_track_bar(HWND hwnd, int ht, POINT pt, UINT key);
HMENU menu_system_for(HWND hwnd);                   /* the window's system menu (created on demand, WS_SYSMENU) */
void menu_destroy_tree(HMENU h);                    /* lock held; destroys submenus too */
HMENU menu_load_for_class(HINSTANCE inst, const char *name);   /* LoadMenuA wrapper (name may be an int resource) */
void menu_set_owner(HMENU m, HWND h);
void menus_process_cleanup(DWORD pid);              /* lock held */
int menu_hit_bar(HWND hwnd, POINT screen_pt);       /* item index under the point on the menu bar, -1 if none */
extern BOOL menu_active;                            /* some thread is in menu mode */

/* dialogs (dialog.c) */
LRESULT WINAPI DefDlgProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI DefDlgProcW(HWND, UINT, WPARAM, LPARAM);

/* scroll bars (scroll.c): window scroll bars live in the non-client area */
void scroll_free(WND *w);                           /* lock held */
void scroll_nc_rects(WND *w, RECT *h, RECT *v);     /* window coordinates; empty when not shown; lock held */
void scroll_draw_nc(HDC hdc, HWND hwnd, int bar);   /* bar = SB_HORZ/SB_VERT, hdc = window DC */
void scroll_nc_track(HWND hwnd, int bar, POINT screen_pt);   /* modal tracking after WM_NCLBUTTONDOWN on HTHSCROLL/HTVSCROLL */

/* ------------------------------------------------------------------ input */
extern volatile BYTE async_keys[256];       /* bit 7 down, bit 0 pressed since last query */
extern volatile LONG cursor_x, cursor_y;
extern RECT cursor_clip;
extern BOOL cursor_clip_on;
void input_system_start(void);
void input_update_cursor(void);
void cursor_set_image(HCURSOR h);
void caret_hide_for_paint(HWND hwnd, BOOL hide);
void caret_blink(QUEUE *q);
BOOL translate_mouse(QUEUE *q, MSG *m, BOOL remove);
UINT vk_to_char(UINT vk, UINT scan, const BYTE *keys, BOOL *dead);
extern DWORD dblclick_time;
extern int dblclick_cx, dblclick_cy;
extern BOOL swap_buttons;

/* ------------------------------------------------------------------ icons, cursors */
typedef struct ICONOBJ {
    int w, h;
    int hotx, hoty;
    BOOL is_icon;
    u32 *argb;                  /* w*h, alpha 0 transparent, alpha 1 = invert (mono cursors) */
    HBITMAP color, mask;        /* made on demand for GetIconInfo */
    BOOL shared;
    HINSTANCE inst;
    const char *resname;
    DWORD pid;
} ICONOBJ;
ICONOBJ *icon_get(HICON h);
HICON icon_new(int w, int h, const u32 *argb, BOOL is_icon, int hx, int hy);
void icon_draw(HDC hdc, int x, int y, ICONOBJ *ic, int cx, int cy, UINT flags);
HCURSOR cursor_system(int id);
HICON icon_system(int id);
void icons_init(void);

/* ------------------------------------------------------------------ drawing helpers */
void draw_3d_rect(HDC hdc, const RECT *r, COLORREF tl, COLORREF br);
void draw_edge_raised(HDC hdc, RECT *r, BOOL outer);
void fill_rect_color(HDC hdc, const RECT *r, COLORREF c);
void fill_rect_sys(HDC hdc, const RECT *r, int idx);
void draw_frame_button(HDC hdc, RECT *r, BOOL pushed);
void draw_arrow(HDC hdc, const RECT *r, int dir, BOOL disabled);    /* 0 up 1 down 2 left 3 right */
void draw_glyph_close(HDC hdc, const RECT *r, BOOL disabled);
HFONT user_font(int which);     /* 0 GUI, 1 bold caption, 2 fixed, 3 small caption */
extern HFONT font_gui_h, font_caption_h, font_small_h, font_fixed_h, font_menu_h;
extern HBRUSH sys_brushes[COLOR_GRADIENTINACTIVECAPTION + 1];
extern COLORREF sys_colors[COLOR_GRADIENTINACTIVECAPTION + 1];
extern int sys_metrics[SM_CMETRICS + 8];

/* ------------------------------------------------------------------ controls
 * Every built-in control class is registered by controls_register (controls.c)
 * with cbWndExtra = CTL_EXTRA; slot 0 (GetWindowLongA(h, 0)) holds the
 * control's private state, allocated from the OWNER process heap
 * (HeapAlloc(GetProcessHeap())) because only the owner thread touches it.
 * The dialog class uses DLGWINDOWEXTRA; DefDlgProc keeps its private state in
 * a window property so application dialog classes with only
 * DLGWINDOWEXTRA bytes work. All control procedures are ANSI. */
#define CTL_EXTRA 8
extern HINSTANCE user_inst;
void controls_register(void);
LRESULT WINAPI DesktopWndProc(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI ButtonWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI StaticWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI EditWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI ListBoxWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI ComboBoxWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI ComboLBoxWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI ScrollBarWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI MDIClientWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI MenuWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI DialogWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI IconTitleWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI MessageWndProcA(HWND, UINT, WPARAM, LPARAM);
LRESULT WINAPI SwitchWndProcA(HWND, UINT, WPARAM, LPARAM);
char *user_strdup(const char *s);
char *user_w2a(LPCWSTR w);      /* shared heap */
void user_a2w(const char *a, LPWSTR w, int n);
int user_w2a_buf(LPCWSTR w, int n, char *out, int outn);
DWORD user_ticks(void);
void user_log(const char *fmt, ...);
BOOL is_intresource(LPCSTR p);
void user_process_detach(void);
void user_thread_detach(void);
extern BOOL user_system_ready;
void desktop_paint(HDC hdc, const RECT *r);
void desktop_set_wallpaper(const char *path);
void user_play_sound(const char *event);
LRESULT dialog_default(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL *handled);
BOOL user_is_hung(QUEUE *q);
BOOL WINAPI InfGetWindowInfo(HWND h, DWORD *style, DWORD *exstyle, HWND *owner, HICON *icon);
void paint_init(void);
HICON icon_system_small(int id);
void sysmenu_update(WND *w, HMENU m);

/* lock helpers: callbacks into application code must never hold the lock */
#define LOCKED_CALL(expr) ({ int _held = 0; while (InfUserLockHeld()) { InfUserUnlock(); _held++; } __typeof__(expr) _r = (expr); while (_held--) InfUserLock(); _r; })
#define LOCKED_CALLV(expr) do { int _held = 0; while (InfUserLockHeld()) { InfUserUnlock(); _held++; } expr; while (_held--) InfUserLock(); } while (0)

/* rect helpers usable inside USER without going through the export table */
static inline int rect_w(const RECT *r) { return r->right - r->left; }
static inline int rect_h(const RECT *r) { return r->bottom - r->top; }

#endif
