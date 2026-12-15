/* GDI32 internals. GDI (and USER) state lives in the shared arena and is
 * shared by every process, as on Windows 95; the global USER/GDI lock plays
 * the role of the Win16Mutex. user32 includes this header too. */
#ifndef INF_GDI_H
#define INF_GDI_H

#include <windows.h>
#include "sys.h"

/* ------------------------------------------------------------------ lock */
typedef struct {
    volatile LONG owner;        /* thread id, 0 = free (kernel releases it if the owner dies) */
    volatile LONG recursion;
    volatile LONG waiters;
    /* anti-starvation (the kernel only knows the two words above) */
    volatile DWORD starve_tick; /* refreshed by a waiter that has waited GLOCK_STARVE_MS */
    volatile DWORD handoff_tick;/* when the lock was last reserved for such a waiter */
} GLOCK;
#define GLOCK_HANDOFF ((LONG)0x7FFFFFFF)   /* owner value: reserved for a starving waiter */

void WINAPI InfUserLock(void);
void WINAPI InfUserUnlock(void);
BOOL WINAPI InfUserLockHeld(void);
#define LOCK() InfUserLock()
#define UNLOCK() InfUserUnlock()

/* ------------------------------------------------------------------ shared heap */
void *WINAPI InfSharedAlloc(DWORD n);
void *WINAPI InfSharedZalloc(DWORD n);
void *WINAPI InfSharedRealloc(void *p, DWORD n);
void WINAPI InfSharedFree(void *p);
char *WINAPI InfSharedStrdup(const char *s);

/* ------------------------------------------------------------------ regions */
typedef struct RGN {
    int n, cap;
    RECT *r;            /* y-x banded, non overlapping */
    RECT box;
} RGN;

RGN *WINAPI InfRgnNew(void);
RGN *WINAPI InfRgnNewRect(int l, int t, int r, int b);
void WINAPI InfRgnFree(RGN *g);
void WINAPI InfRgnSetRect(RGN *g, int l, int t, int r, int b);
void WINAPI InfRgnSetEmpty(RGN *g);
void WINAPI InfRgnCopy(RGN *d, const RGN *s);
int WINAPI InfRgnCombine(RGN *d, const RGN *a, const RGN *b, int mode);   /* RGN_AND/OR/XOR/DIFF/COPY */
void WINAPI InfRgnOffset(RGN *g, int dx, int dy);
BOOL WINAPI InfRgnPtIn(const RGN *g, int x, int y);
BOOL WINAPI InfRgnRectIn(const RGN *g, const RECT *r);
void WINAPI InfRgnIntersectRect(RGN *g, const RECT *r);
void WINAPI InfRgnSubtractRect(RGN *g, const RECT *r);
void WINAPI InfRgnUnionRect(RGN *g, const RECT *r);
int WINAPI InfRgnType(const RGN *g);
RGN *WINAPI InfRgnFromHandle(HRGN h);
HRGN WINAPI InfRgnToHandle(const RGN *g);   /* new HRGN copy */
static inline BOOL rgn_empty(const RGN *g) { return g->n == 0; }

/* ------------------------------------------------------------------ surfaces */
typedef struct SURF {
    int w, h;
    int bpp;                    /* 1, 4, 8, 16, 24, 32 */
    int stride;                 /* bytes from one row to the next (negative for bottom-up) */
    u8 *bits;                   /* row 0 (top) */
    RGBQUAD pal[256];
    int ncolors;
    u32 masks[3];               /* 16/32 bpp bitfields */
    BOOL is_screen;
    BOOL own_bits;
    /* 256-colour display (palette.c): the pixels are indices into the system
     * palette (the screen and bitmaps compatible with it), whose colours are
     * the current system palette's, not pal[] */
    BOOL devpal;
    const u8 *xmap;             /* DIB_PAL_COLORS view: colour table entry -> system palette index */
} SURF;

/* ------------------------------------------------------------------ objects */
enum {
    GT_FREE = 0, GT_DC = 1, GT_PEN = 2, GT_BRUSH = 3, GT_FONT = 4, GT_BITMAP = 5, GT_REGION = 6, GT_PALETTE = 7,
    GT_METADC = 8, GT_METAFILE = 9, GT_EXTPEN = 10, GT_ENHMETA = 11, GT_MAX = 16
};

typedef struct PEN { int style, width; COLORREF color; } PEN;
typedef struct BRUSH {
    int style;                  /* BS_SOLID, BS_NULL, BS_HATCHED, BS_PATTERN, BS_DIBPATTERN */
    COLORREF color;
    int hatch;
    HBITMAP pattern;            /* copy owned by the brush */
    int syscolor;               /* >= 0 for GetSysColorBrush brushes */
} BRUSH;

typedef struct FONTFACE {
    int height;                 /* cell height */
    int ascent, descent;
    int avgw, maxw;
    int weight;
    BOOL italic, underline, strike, fixed;
    u8 widths[256];
    u32 offs[256];              /* offset of each glyph in bitmap store, in u32s */
    u8 *glyphs;                 /* glyph lines of `words` u32s each, leftmost pixel in the top bit */
    int words;                  /* u32s per glyph line */
    BOOL direct;                /* glyphs indexed by the ANSI code itself rather than through code page 437 */
    int refs;                   /* font objects holding it; an unreferenced face can be evicted */
    BOOL cached;                /* in the face cache (uncached faces go when their last font does) */
    char face[LF_FACESIZE];
    int charset;
} FONTFACE;

typedef struct FONT {
    LOGFONTA lf;
    FONTFACE *face;             /* realised (cached) */
} FONT;

typedef struct BITMAP_OBJ {
    SURF s;
    BOOL dib_section;
    HANDLE section;
    HDC selected_in;            /* a bitmap can be selected into only one DC */
    void *user_bits;            /* DIB section bits pointer handed to the app */
    void *alloc;                /* allocation to free */
    void *view;                 /* or: file-mapping view the bits live in (CreateDIBSection with a section) */
    SIZE dimension;             /* SetBitmapDimensionEx */
    DWORD charged;              /* bytes of pixel memory counted against the owner's quota */
} BITMAP_OBJ;

typedef struct PALETTE_OBJ {
    int n;
    PALETTEENTRY e[256];
    BOOL mapped;                /* map[] is valid: the palette has been realised */
    u8 map[256];                /* logical entry -> system palette index */
} PALETTE_OBJ;

/* the system (hardware) palette of the 256-colour display mode */
typedef struct SYSPAL {
    BOOL on;                    /* the screen is a palette device */
    UINT use;                   /* SYSPAL_STATIC or SYSPAL_NOSTATIC */
    PALETTEENTRY e[256];
    u16 owner[256];             /* 0 free, 1 static colour, else the realising palette's object index + 2 */
    u8 resv[256];               /* held by a PC_RESERVED entry: never matched by other colours */
    u32 lut[256];               /* index -> 0x00RRGGBB for the framebuffer */
    DWORD gen;                  /* bumped on any change */
    DWORD match_gen;            /* bumped when a colour other drawing can match changes */
    u16 inv[32768];             /* 5:5:5 colour -> index | (match_gen & 0xFF) << 8, filled on demand */
    u16 hash[1024];             /* exact colours: index + 1, open addressing on the colour */
    u32 hash_key[1024];
    DWORD hash_gen;
    u8 *plane;                  /* the screen: one byte per pixel */
    int plane_w, plane_h;
} SYSPAL;
extern SYSPAL *syspal;

typedef struct DC DC;

typedef struct GOBJ {
    WORD type;
    WORD stock;                 /* stock objects cannot be deleted */
    DWORD owner_pid;
    DWORD seq;
    union {
        DC *dc;
        PEN pen;
        BRUSH brush;
        FONT font;
        BITMAP_OBJ *bmp;
        RGN *rgn;
        PALETTE_OBJ *pal;
        void *ptr;
    } u;
} GOBJ;

#define GDI_MAX_OBJECTS 16384
extern GOBJ *gdi_objects;       /* shared table */

HGDIOBJ gdi_alloc(int type);
void gdi_quota_release(GOBJ *o);                 /* call before o->type = GT_FREE */
BOOL gdi_bitmap_charge(DWORD bytes);             /* the current process's pixel memory quota */
void gdi_bitmap_uncharge(DWORD pid, DWORD bytes);
BOOL gdi_bitmap_size_ok(int w, int h, int bpp, DWORD *bytes);
GOBJ *gdi_get(HGDIOBJ h, int type);
void gdi_free(HGDIOBJ h);
#define H2I(h) (((u32)(h) >> 4) & 0x3FFF)

/* ------------------------------------------------------------------ DC */
enum { DCT_WINDOW = 1, DCT_MEMORY = 2, DCT_INFO = 3 };

typedef void (*VISFN)(HWND hwnd, DWORD flags, RGN *out, POINT *origin);

struct DC {
    HDC self;
    int type;
    HWND hwnd;
    DWORD dcx_flags;            /* DCX_* from GetDCEx */
    SURF *surf;
    HBITMAP bitmap;             /* memory DC: selected bitmap */
    POINT origin;               /* device (0,0) in surface coordinates */
    RGN *vis;                   /* surface coordinates */
    RGN *clip;                  /* device coordinates, NULL = none */
    RGN *eff;                   /* surface coordinates, cached */
    BOOL eff_valid;
    DWORD vis_gen;
    RGN *paint;                 /* BeginPaint update region (surface coords) */
    HPEN pen;
    HBRUSH brush;
    HFONT font;
    HPALETTE palette;
    BOOL pal_bg;                /* SelectPalette(..., bForceBackground) */
    COLORREF text, bk;
    int bkmode, rop2, polyfill, stretch, align, mapmode, arcdir, relabs;
    POINT cur, brushorg;
    POINT wndorg, vporg;
    SIZE wndext, vpext;
    int charextra, breakextra, breakcount;
    DWORD layout;
    struct DC *saved;
    int save_level;
    DWORD owner_tid;
    BOOL in_use;                /* window DC cache */
    int path_state;
};

extern VISFN gdi_vis_callback;
extern volatile DWORD *gdi_vis_generation;
DC *dc_get(HDC h);
void dc_update_clip(DC *dc);
void dc_mark_dirty(DC *dc, int l, int t, int r, int b);   /* surface rect touched */
void surf_mark_dirty(SURF *s, int l, int t, int r, int b);

/* coordinate helpers */
void lp_to_dp(DC *dc, POINT *p);
void dp_to_lp(DC *dc, POINT *p);
int lx_to_dx(DC *dc, int len);
int ly_to_dy(DC *dc, int len);

/* ------------------------------------------------------------------ the 256-colour display (palette.c) */
void palette_init(void);
BOOL palette_screen_setup(SURF *s, int w, int h);        /* FALSE: not in 256-colour mode */
void palette_flush(int l, int t, int r, int b);          /* screen indices -> the 32 bpp framebuffer */
u8 pal_rgb_to_index(u32 rgb);                            /* 0x00RRGGBB */
u8 pal_color_to_index(DC *dc, COLORREF c);
void pal_xlat(DC *ddc, SURF *src, u8 *lut);              /* a <= 8 bpp source's indices -> system indices */
const RGBQUAD *surf_palette(const SURF *s);              /* the colours a <= 8 bpp surface's indices stand for */

/* ------------------------------------------------------------------ pixels */
u32 color_to_pixel(DC *dc, SURF *s, COLORREF c);
COLORREF pixel_to_color(SURF *s, u32 pix);
u32 surf_get(SURF *s, int x, int y);
void surf_put(SURF *s, int x, int y, u32 pix);
void surf_hline(SURF *s, int x0, int x1, int y, u32 pix, int rop2);
u32 rop2_apply(int rop2, u32 pen, u32 dst);
u32 rop3_apply(u32 rop, u32 d, u32 s, u32 p);
u32 brush_pixel(DC *dc, SURF *s, int x, int y);     /* pattern at surface coordinates */
extern SURF *screen_surface;
extern struct dispinfo *disp_info;

/* drawing into a DC with clipping (surface coordinates) */
void dc_fill_rect(DC *dc, const RECT *r, int use_brush, u32 pix, int rop2);
void dc_fill_spans_brush(DC *dc, int y, int x0, int x1, int rop2);

DWORD WINAPI InfSysColor(int i);
bool brush_is_null(DC *dc);
bool brush_is_solid(DC *dc, u32 *pix);

/* fonts */
FONTFACE *font_realize(const LOGFONTA *lf);
extern FONTFACE *font_system, *font_gui, *font_fixed, *font_oem;
void fonts_init(void);
extern u8 ansi_to_oem[256];
int font_char_width(FONTFACE *f, u8 c);
FONTFACE *font_face_for(GOBJ *font);
void font_face_release(FONTFACE *f);
const u32 *font_glyph(FONTFACE *f, u8 c);

/* bitmaps */
HBITMAP bitmap_create(int w, int h, int bpp, const void *bits, const RGBQUAD *pal, int ncolors, BOOL dib);
int dib_bpp_ok(int bpp);

/* exported for USER */
HDC WINAPI InfCreateWindowDC(HWND hwnd, DWORD flags);
void WINAPI InfReleaseWindowDC(HDC hdc);
void WINAPI InfSetVisCallback(VISFN fn, volatile DWORD *generation);
void WINAPI InfSetPaintRegion(HDC hdc, RGN *paint);
SURF *WINAPI InfScreenSurface(void);
void WINAPI InfScreenDirty(int l, int t, int r, int b);
void WINAPI InfBlitSurface(SURF *dst, int dx, int dy, SURF *src, int sx, int sy, int w, int h, const RGN *clip);
void WINAPI InfDrawGlyphs(HDC hdc, int x, int y, const char *s, int n);
FONTFACE *WINAPI InfDcFont(HDC hdc);
void WINAPI InfDisplayChanged(void);
int WINAPI InfScreenDepth(void);                /* 8 in the 256-colour mode, else 32 */
void WINAPI InfSetScreenDepth(int bpp);         /* then InfDisplayChanged */
void WINAPI InfScreenRefresh(void);             /* repaint the framebuffer from the 256-colour plane */
void WINAPI InfSetPaletteCallbacks(BOOL(WINAPI *is_fg)(HWND), void(WINAPI *notify)(HWND));
void WINAPI InfSetSystemPaletteEntries(int start, int n, const PALETTEENTRY *e, BOOL all256);
void WINAPI InfGdiSetOwner(HGDIOBJ h, DWORD pid);
int WINAPI InfGdiObjectCount(void);
void WINAPI InfGdiProcessCleanup(DWORD pid);
void WINAPI InfSetSysColorFn(DWORD(WINAPI *fn)(int));
HBRUSH WINAPI InfCreateSysColorBrush(int idx);

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

#ifdef _GDI32_
/* GDI cannot import USER32 (USER32 imports GDI32): private rectangle helpers */
static inline BOOL g_SetRect(RECT *r, int l, int t, int rr, int b)
{
    r->left = l; r->top = t; r->right = rr; r->bottom = b;
    return TRUE;
}
static inline BOOL g_SetRectEmpty(RECT *r) { r->left = r->top = r->right = r->bottom = 0; return TRUE; }
static inline BOOL g_IsRectEmpty(const RECT *r) { return r->left >= r->right || r->top >= r->bottom; }
static inline BOOL g_OffsetRect(RECT *r, int dx, int dy)
{
    r->left += dx; r->right += dx; r->top += dy; r->bottom += dy;
    return TRUE;
}
static inline BOOL g_IntersectRect(RECT *d, const RECT *a, const RECT *b)
{
    RECT t;
    t.left = a->left > b->left ? a->left : b->left;
    t.top = a->top > b->top ? a->top : b->top;
    t.right = a->right < b->right ? a->right : b->right;
    t.bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    if (t.left >= t.right || t.top >= t.bottom) {
        g_SetRectEmpty(d);
        return FALSE;
    }
    *d = t;
    return TRUE;
}
#define SetRect g_SetRect
#define SetRectEmpty g_SetRectEmpty
#define IsRectEmpty g_IsRectEmpty
#define OffsetRect g_OffsetRect
#define IntersectRect g_IntersectRect
#endif

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iabs(int a) { return a < 0 ? -a : a; }

#endif
