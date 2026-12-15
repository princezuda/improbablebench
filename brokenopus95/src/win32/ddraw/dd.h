/* DDRAW.DLL internals: DirectDraw (DirectX 3/5/6/7 interface level) on top
 * of GDI32 and USER32. Every surface keeps its pixels in a DIB section so
 * GetDC works on it; 8 and 16 bit display modes are emulated and presented
 * (converted to the 32 bpp screen) on Flip, Unlock, ReleaseDC, palette
 * changes and a 5 ms timer for plain blits to the primary.
 *
 * COM objects are plain C: an object carries one "face" per interface
 * version, each face being { vtable, object, version }. Interfaces of one
 * object family share the slot order of their newest version, so one vtable
 * serves several versions and the face says which version the caller holds. */
#ifndef INF_DD_H
#define INF_DD_H

#include <windows.h>
/* the SDK header's prototypes use interface pointer types; ours take void** */
#define DirectDrawCreate hdr_DirectDrawCreate
#define DirectDrawCreateEx hdr_DirectDrawCreateEx
#define DirectDrawCreateClipper hdr_DirectDrawCreateClipper
#define DirectDrawEnumerateA hdr_DirectDrawEnumerateA
#define DirectDrawEnumerateW hdr_DirectDrawEnumerateW
#define DirectDrawEnumerateExA hdr_DirectDrawEnumerateExA
#define DirectDrawEnumerateExW hdr_DirectDrawEnumerateExW
#include <ddraw.h>
#undef DirectDrawCreate
#undef DirectDrawCreateEx
#undef DirectDrawCreateClipper
#undef DirectDrawEnumerateA
#undef DirectDrawEnumerateW
#undef DirectDrawEnumerateExA
#undef DirectDrawEnumerateExW
#include "sys.h"
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

typedef struct DDOBJ DDOBJ;
typedef struct SURFOBJ SURFOBJ;
typedef struct PALOBJ PALOBJ;
typedef struct CLIPOBJ CLIPOBJ;

typedef struct FACE {
    void **vtbl;
    void *obj;
    int ver;
} FACE;

#define OBJ(T, this) ((T *)((FACE *)(this))->obj)
#define VER(this) (((FACE *)(this))->ver)

/* ------------------------------------------------------------------ GUIDs (defined here, not taken from any SDK) */
extern const GUID dd_IID_IUnknown, dd_IID_IDirectDraw, dd_IID_IDirectDraw2, dd_IID_IDirectDraw4,
    dd_IID_IDirectDraw7, dd_IID_IDirectDrawSurface, dd_IID_IDirectDrawSurface2, dd_IID_IDirectDrawSurface3,
    dd_IID_IDirectDrawSurface4, dd_IID_IDirectDrawSurface7, dd_IID_IDirectDrawPalette, dd_IID_IDirectDrawClipper,
    dd_CLSID_DirectDraw, dd_CLSID_DirectDraw7, dd_CLSID_DirectDrawClipper, dd_IID_IClassFactory;
BOOL dd_guid_eq(const GUID *a, const GUID *b);

/* ------------------------------------------------------------------ pixel buffers */
typedef struct BUF {
    BYTE *bits;                 /* row 0 */
    LONG pitch;
    HBITMAP dib;                /* DIB section owning the bits */
    HDC dc;                     /* memory DC with the DIB selected, created on the first GetDC */
    HGDIOBJ olddib;
} BUF;

/* ------------------------------------------------------------------ objects */
struct PALOBJ {
    FACE f;
    LONG ref;
    DDOBJ *dd;
    DWORD caps;
    int n;                      /* 2, 4, 16 or 256 */
    PALETTEENTRY e[256];
    DWORD serial;               /* bumped on every SetEntries */
};

struct CLIPOBJ {
    FACE f;
    LONG ref;
    DDOBJ *dd;
    HWND hwnd;
    RGNDATA *list;              /* SetClipList, screen or surface coordinates */
    RECT last_vis;              /* for IsClipListChanged */
    int last_vis_n;
};

enum { SV1 = 0, SV2, SV3, SV4, SV7, SVN };

typedef struct PRIVDATA {
    struct PRIVDATA *next;
    GUID tag;
    DWORD size, flags;
    BYTE data[1];
} PRIVDATA;

struct SURFOBJ {
    FACE f[SVN];
    LONG ref;
    DDOBJ *dd;
    SURFOBJ *next_all;          /* the DirectDraw object's list */
    DDSCAPS2 caps;
    int w, h, bpp;
    DDPIXELFORMAT pf;
    BUF b;
    PALOBJ *pal;
    CLIPOBJ *clip;
    DWORD ckflags;              /* DDCKEY_SRCBLT / DESTBLT set */
    DDCOLORKEY ck_src, ck_dst;
    /* flip chain: front -> back1 -> back2 ... ; chain_next of the last is NULL */
    SURFOBJ *chain_front;       /* the front buffer of the chain this surface belongs to (NULL: none) */
    SURFOBJ *chain_next;
    SURFOBJ *attached[8];       /* AddAttachedSurface (z buffers and friends) */
    int nattached;
    int is_primary;
    int is_complex_child;       /* destroyed with its front buffer */
    LONG lock_count;
    RECT lock_rect;
    BOOL lock_whole;
    BOOL dc_out;
    DWORD mode_seq;             /* display mode generation it was created in */
    BOOL lost;
    DWORD unique;
    PRIVDATA *priv;
    DWORD pal_serial;           /* palette serial copied into the DIB colour table */
    DWORD priority, lod;
};

struct DDOBJ {
    FACE f1, f2, f4, f7;
    LONG ref;
    BOOL initialised;
    HWND hwnd;                  /* cooperative window */
    DWORD coop;
    BOOL exclusive;             /* DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN */
    /* the display mode the application sees */
    BOOL mode_set;
    int mode_w, mode_h, mode_bpp, mode_refresh;
    /* the real mode it was mapped onto and how the image is placed there */
    int real_w, real_h;
    int scale, off_x, off_y;
    int saved_w, saved_h;       /* the desktop mode before SetDisplayMode */
    BOOL mode_changed;
    DWORD mode_seq;
    LONG saved_style, saved_exstyle;
    RECT saved_rect;
    BOOL window_changed;
    BOOL dead;                  /* released by the application while surfaces live on */
    BOOL suspended;             /* exclusive application switched away from */
    SURFOBJ *surfaces;
    SURFOBJ *primary;
    /* presentation */
    RECT dirty[8];              /* primary coordinates: what was written since the last present */
    int ndirty;
    BOOL dirty_any;
    DWORD dirty_since;
    DDOBJ *next_present;
};

/* ------------------------------------------------------------------ globals */
extern CRITICAL_SECTION dd_cs;
#define DDLOCK() EnterCriticalSection(&dd_cs)
#define DDUNLOCK() LeaveCriticalSection(&dd_cs)
extern HINSTANCE dd_instance;
void dd_log(const char *fmt, ...);

/* ddraw.c */
HRESULT dd_create(REFIID iid, void **out, BOOL initialised);
void dd_screen_size(int *w, int *h);
int dd_desktop_bpp(void);
void WINAPI InfScreenRefresh(void);     /* GDI32: repaint the screen from the 256-colour plane */
void dd_maybe_free(DDOBJ *dd);

/* surface.c */
HRESULT surf_create(DDOBJ *dd, const DDSURFACEDESC2 *desc, SURFOBJ **out, int ver);
void surf_fill_desc(SURFOBJ *s, DDSURFACEDESC2 *d, DWORD size);
void surf_pixelformat(int bpp, DDPIXELFORMAT *pf);
void surf_free_chain(SURFOBJ *s);
void *surf_face(SURFOBJ *s, int ver);
int dd_surface_version(int ddver);
extern void *surf_vtbl[];

/* blit.c */
HRESULT blt_do(SURFOBJ *dst, const RECT *dr, SURFOBJ *src, const RECT *sr, DWORD flags, const DDBLTFX *fx);
HRESULT blt_fast(SURFOBJ *dst, DWORD x, DWORD y, SURFOBJ *src, const RECT *sr, DWORD trans);

/* palette.c / clipper.c */
HRESULT pal_create(DDOBJ *dd, DWORD flags, const PALETTEENTRY *e, PALOBJ **out);
void pal_addref(PALOBJ *p);
void pal_release(PALOBJ *p);
HRESULT clip_create(DDOBJ *dd, CLIPOBJ **out);
void clip_addref(CLIPOBJ *c);
void clip_release(CLIPOBJ *c);
int clip_rects(CLIPOBJ *c, SURFOBJ *s, RECT *out, int max);
int clip_window_rects(HWND hwnd, RECT *out, int max);

/* present.c */
void present_mark(SURFOBJ *s, const RECT *r, BOOL now);
void present_now(DDOBJ *dd);
void present_all(DDOBJ *dd);
void present_pull(SURFOBJ *s, const RECT *r);
void present_forget(DDOBJ *dd);
void present_register(DDOBJ *dd);
void dd_default_palette(PALETTEENTRY *e);
void present_palette_changed(PALOBJ *p);
BOOL present_window_rect(DDOBJ *dd, SURFOBJ *front, RECT *client_screen);
void dd_vblank_wait(void);
BOOL dd_in_vblank(DWORD *scanline);
void convert_row32(SURFOBJ *s, const BYTE *src, u32 *dst, int n, const u32 *lut);
const u32 *convert_lut(SURFOBJ *s, u32 *lut256);

static inline int imin_dd(int a, int b) { return a < b ? a : b; }
static inline int imax_dd(int a, int b) { return a > b ? a : b; }
static inline int rect_w(const RECT *r) { return r->right - r->left; }
static inline int rect_h(const RECT *r) { return r->bottom - r->top; }
static inline BOOL rect_clip(RECT *d, const RECT *a, const RECT *b)
{
    d->left = a->left > b->left ? a->left : b->left;
    d->top = a->top > b->top ? a->top : b->top;
    d->right = a->right < b->right ? a->right : b->right;
    d->bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    if (d->left >= d->right || d->top >= d->bottom) {
        d->left = d->top = d->right = d->bottom = 0;
        return FALSE;
    }
    return TRUE;
}
static inline void rect_union(RECT *d, const RECT *a)
{
    if (a->left < d->left) d->left = a->left;
    if (a->top < d->top) d->top = a->top;
    if (a->right > d->right) d->right = a->right;
    if (a->bottom > d->bottom) d->bottom = a->bottom;
}

#endif
