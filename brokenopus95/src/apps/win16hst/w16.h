/*
 * WIN16HST - the Win16 host ("WOW") of Infinity 95.
 *
 * A Win16 program runs as ring-3 16-bit protected-mode code inside this
 * Win32 process. Its segments are LDT descriptors created through the
 * kernel's SYS_LDT_* calls. Its imports of KERNEL/USER/GDI/... resolve to
 * 16-bit entry stubs (14 bytes each) that push an API id and jump far to
 * flat 32-bit code (w16_entry32 in thunk.S), which switches to this
 * thread's flat stack and calls w16_dispatch(). Calls the other way
 * (window procedures, callbacks, the task's entry point, DLL LibMain/WEP)
 * go through w16_call16(), which builds a frame on the task's 16-bit stack
 * and returns through a 16-bit stub that jumps back to w16_ret32.
 *
 * The flat stack to use while 16-bit code runs is kept in the TEB at
 * TEB_W16_FLATSTACK; the kernel also delivers exceptions there, which is how
 * INT 21h, INT 31h, CLI/STI and real GP faults reach fault.c.
 */
#ifndef W16_H
#define W16_H

#include <windows.h>
#include "sys.h"

typedef unsigned short u16;
typedef short s16;
typedef signed char s8;

#define SEGPTR u32
#define MAKESEG(sel, off) (((u32)(u16)(sel) << 16) | (u16)(off))
#define SELOF(p) ((u16)((p) >> 16))
#define OFFOF(p) ((u16)(p))
#define LO16(x) ((u16)(x))
#define HI16(x) ((u16)((u32)(x) >> 16))

/* ------------------------------------------------------------------ selectors (sel.c) */
#define NSEL 8192
extern u32 w16_selbase[NSEL];       /* read by thunk.S */
extern u32 w16_sellimit[NSEL];
extern u8 w16_selflags[NSEL];       /* SF_* */
#define SF_USED   1
#define SF_CODE   2
#define SF_32     4
#define SF_BLOCK  8                 /* first selector of a global block */

static inline bool sel_valid(u16 sel)
{
    return (sel & 7) == 7 && (w16_selflags[sel >> 3] & SF_USED);
}
/* seg:off -> linear; NULL for 0:0 and for unknown selectors */
static inline void *MapSL(SEGPTR p)
{
    u16 s = SELOF(p);
    if (!s || !sel_valid(s))
        return NULL;
    return (void *)(w16_selbase[s >> 3] + OFFOF(p));
}
static inline void *sel_lin(u16 sel) { return sel_valid(sel) ? (void *)w16_selbase[sel >> 3] : NULL; }

u16 sel_alloc(int count);                       /* contiguous; 0 on failure */
void sel_free(u16 sel, int count);
bool sel_set(u16 sel, u32 base, u32 limit, u32 ldtflags);
bool sel_set_base(u16 sel, u32 base);
bool sel_set_limit(u16 sel, u32 limit);
u32 sel_get_limit(u16 sel);
u16 sel_alias(u16 sel, bool code);              /* new selector with the same base/limit */
SEGPTR MapLS(void *p);                          /* temporary selector for a linear pointer (cached) */
void UnMapLS(SEGPTR p);

/* global heap (sel.c) */
#define GM_FIXED       0x0000
#define GM_MOVEABLE    0x0002
#define GM_ZEROINIT    0x0040
#define GM_DDESHARE    0x2000
#define GM_DISCARDABLE 0x0100
#define GM_MODIFY      0x0080
struct gblock {
    u8 *mem;
    u32 size;                       /* bytes requested */
    u32 cap;                        /* bytes backed */
    u16 sel, nsel;
    u16 flags;
    u16 owner;                      /* hInstance / hModule of the owner */
    u8 lock;
    bool virt;                      /* backed by VirtualAlloc */
    bool code;
    bool discarded;
};
struct gblock *gblock_of(u16 h);                /* handle or selector */
u16 GlobalAlloc16(u16 flags, u32 size, u16 owner);
u16 GlobalReAlloc16(u16 h, u32 size, u16 flags);
u16 GlobalFree16(u16 h);
u32 GlobalSize16(u16 h);
SEGPTR GlobalLock16(u16 h);
bool GlobalUnlock16(u16 h);
u32 GlobalHandle16(u16 sel);
u16 GlobalFlags16(u16 h);
u16 alloc_segment(u32 size, bool code, u16 owner);   /* fixed block, data/code */
void set_segment_code(u16 sel, bool code);
u32 global_free_space(void);

/* local heap inside a 16-bit data segment (local.c) */
bool LocalInit16(u16 sel, u16 start, u16 end);
u16 LocalAlloc16(u16 ds, u16 flags, u16 size);
u16 LocalReAlloc16(u16 ds, u16 h, u16 size, u16 flags);
u16 LocalFree16(u16 ds, u16 h);
u16 LocalLock16(u16 ds, u16 h);
bool LocalUnlock16(u16 ds, u16 h);
u16 LocalSize16(u16 ds, u16 h);
u16 LocalHandle16(u16 ds, u16 p);
u16 LocalFlags16(u16 ds, u16 h);
u16 LocalCompact16(u16 ds, u16 min);
u16 LocalCountFree16(u16 ds);
u16 LocalHeapSize16(u16 ds);

/* ------------------------------------------------------------------ modules (ne.c) */
struct entry16 { u8 seg; u8 flags; u16 off; };  /* seg 0xFE: constant 'off' */
struct seg16 { u16 sel; u16 flags; u32 minalloc; u32 flen; u32 foff; };

struct module16 {
    struct module16 *next;
    char name[16];                  /* upper case module name */
    char path[MAX_PATH];
    const struct builtin16 *bi;     /* built-in (KERNEL, USER, ...) */
    u8 *file;
    u32 fsize;
    u8 *ne;                         /* NE header inside file */
    u16 neflags;
    u16 hmodule;                    /* selector of the module database (a copy of the NE header) */
    u16 dgroup;                     /* auto data segment selector (hInstance), 0 if none */
    u16 hinstance;
    int nseg;
    struct seg16 *seg;
    int nmodref;
    struct module16 **modref;
    int nentries;
    struct entry16 *entries;        /* ordinal 1 = entries[0] */
    u16 heap, stack;
    int refs;
    bool dll;
    bool initialized;
    u16 stubsel;                    /* built-in: selector of the 16-bit entry stubs */
    int load_order;
};
extern struct module16 *modules;
extern struct module16 *task_module;            /* the program being run */
struct module16 *module_load(const char *name, int *err);   /* by name or path; loads NE DLLs from disk */
struct module16 *module_by_handle(u16 h);       /* hModule or hInstance */
struct module16 *module_by_name(const char *name);
struct module16 *module_by_sel(u16 sel);        /* which module owns a segment */
SEGPTR module_entry(struct module16 *m, u16 ordinal);
SEGPTR module_proc_by_name(struct module16 *m, const char *name);
void module_free(struct module16 *m);
bool module_init_dll(struct module16 *m);
void modules_exit(void);

/* resources */
struct res16 { u16 type, id; const char *tname, *iname; u32 off, len; u16 flags; };
bool res_find(struct module16 *m, const char *type, const char *name, struct res16 *out);
u16 res_load(struct module16 *m, const struct res16 *r);   /* global handle with the data */
void *res_data(struct module16 *m, const char *type, const char *name, u32 *len);
#define RES_INT(x) ((const char *)(u32)(u16)(x))
#define IS_INTRES(p) (((u32)(p) >> 16) == 0)
const char *res_name16(SEGPTR p, char *buf, int n);        /* far ptr or MAKEINTRESOURCE */

/* ------------------------------------------------------------------ task */
struct task16 {
    struct module16 *mod;
    u16 hinst, htask, psp, envsel;
    u16 ss, sp;                     /* initial stack */
    u16 stack_top, stack_bottom;
    char cmdline[128];
    char appname[16];
    u16 dta_sel, dta_off;
    int show;
    u32 errmode;
    bool dead;                      /* faulted: never call its code again */
    u16 exit_code;
    int curdrive;
};
extern struct task16 task;

/* ------------------------------------------------------------------ thunks (thunk.S, dispatch.c) */
struct frame16 {
    u32 gs, fs, es, ds;
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u32 eflags;
    u32 id;
    u16 ip, cs;
    /* arguments follow */
};
struct ctx16 {
    struct frame16 *f;
    u8 *args;                       /* linear address of the first byte after the return address */
    u16 ss, sp;
    const struct api16 *api;
    u32 new_sp;                     /* set by Throw: resume at this SP with the frame found there */
};
#define AX(c) (*(u16 *)&(c)->f->eax)
#define BX(c) (*(u16 *)&(c)->f->ebx)
#define CX(c) (*(u16 *)&(c)->f->ecx)
#define DX(c) (*(u16 *)&(c)->f->edx)
#define SI(c) (*(u16 *)&(c)->f->esi)
#define DI(c) (*(u16 *)&(c)->f->edi)
#define BP(c) (*(u16 *)&(c)->f->ebp)
#define DS(c) (*(u16 *)&(c)->f->ds)
#define ES(c) (*(u16 *)&(c)->f->es)

typedef u32 (*api_fn)(struct ctx16 *c, u32 *a);
struct api16 {
    u16 ord;
    const char *name;
    const char *args;               /* Pascal order: w word, s short, l dword, p far ptr->linear, P raw segptr */
    api_fn fn;
    u8 flags;
};
#define AF_CDECL 1                  /* caller pops (varargs) */
#define AF_REGS  2                  /* register based: fn reads/writes the frame */
#define AF_VAR   4                  /* not a function: exported constant (value in 'args' is NULL, fn gives it) */
#define AF_NOLOG 8                  /* known stub: no "unimplemented" line */

struct builtin16 {
    const char *name;
    const struct api16 *apis;
    int napis;
    int maxord;
};
extern struct builtin16 builtin_modules_rw[];
#define builtin_modules builtin_modules_rw
extern int nbuiltin_modules;
void builtins_init(void);
/* WinG / DIB section shadows (misc16.c) */
extern int nshadows;
SEGPTR shadow_create(HBITMAP b, void *gdibits, u32 size);
void shadow_selected(HDC dc, HGDIOBJ obj, HGDIOBJ old);
void shadow_deleted(HGDIOBJ obj);
void shadow_to_gdi(HDC dc);
void shadow_from_gdi(HDC dc);

struct regs16 { u16 ax, bx, cx, dx, si, di, bp, ds, es; };
extern u16 cur_ss, cur_sp;          /* where a call into 16-bit code builds its frame */
u32 call16(SEGPTR target, const struct regs16 *r, const u16 *args, int nwords);
u32 call16_proc(SEGPTR proc, const u16 *args, int nwords);  /* DS/AX = owner's DGROUP */
SEGPTR stack16_alloc(u32 size);                            /* scratch below cur_sp */
u16 ret_stub_off(void);
extern u16 w16_ret_sp;              /* 16-bit SP after the last call16 returned */
void thunks_init(void);
u16 dgroup_for_proc(SEGPTR proc);

/* thunk.S */
void w16_entry32(void);
void w16_ret32(void);
u32 w16_call16_asm(void *frame);    /* frame: { u32 sp; u16 ss; } */
void w16_cb8(void), w16_cb12(void), w16_cb16(void), w16_cb20(void);
u32 w16_fpu_sw(void);

/* callbacks: 32-bit thunks for 16-bit procedures, and 16-bit thunks for 32-bit ones (msg.c) */
enum { CB_WNDPROC = 1, CB_DLGPROC, CB_TIMERPROC, CB_ENUMWIN, CB_HOOK, CB_ENUMFONT, CB_LINEDDA, CB_GRAYSTR,
       CB_ENUMOBJ, CB_TIMEEVENT, CB_WAVE, CB_ENUMPROPS, CB_WORDBREAK, CB_MMIO, CB_ABORT };
void *thunk32_for(SEGPTR proc16, int type);     /* 32-bit callable address */
SEGPTR proc16_of_thunk32(void *p);              /* 0 if p is not one of ours */
SEGPTR thunk16_for_wndproc(WNDPROC p32);        /* 16-bit callable address for a 32-bit window procedure */
WNDPROC wndproc32_of_thunk16(SEGPTR p);         /* 0 if not one of ours */
SEGPTR wndproc_to16(LONG_PTR p32);              /* any 32-bit proc value -> 16 */
LONG_PTR wndproc_to32(SEGPTR p16, int type);    /* any 16-bit proc value -> 32 */
u32 thunk16_dispatch(struct ctx16 *c, u16 idx);

/* ------------------------------------------------------------------ handles */
u16 H16(HGDIOBJ h);                 /* GDI objects, DCs */
HGDIOBJ H32(u16 h);
u16 HU16(HANDLE h);                 /* USER objects other than windows: icons, cursors, menus, accelerators */
HANDLE HU32(u16 h);
#define HWND16(h) ((u16)(u32)(h))
#define HWND32(h) ((HWND)(u32)(u16)(h))
u16 hinst16_of_window(HWND h);
void set_hinst16_of_window(HWND h, u16 inst);

/* ------------------------------------------------------------------ messages (msg.c) */
struct msgconv {
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    u8 buf[256];                    /* converted structure storage (32-bit side) */
    SEGPTR seg16;                   /* 16-bit structure (on the 16-bit stack) */
    u16 msg16, wp16;
    u32 lp16;
    int kind;
};
void msg16_to32(HWND hwnd, u16 msg, u16 wp, u32 lp, struct msgconv *mc);
LRESULT msg16_result_to16(struct msgconv *mc, LRESULT r);      /* after a 32-bit call: copy back, convert result */
bool msg32_to16(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, struct msgconv *mc);   /* false: do not deliver */
LRESULT msg32_result_to32(struct msgconv *mc, u32 r16, WPARAM wp, LPARAM lp);    /* after a 16-bit call */
LRESULT call_wndproc16(SEGPTR proc, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT send16(HWND hwnd, u16 msg, u16 wp, u32 lp, int how);   /* how: 0 SendMessage 1 DefWindowProc 2 CallWindowProc(proc in lp of mc) */
void msg32to16_simple(const MSG *m, u8 *msg16);             /* MSG -> MSG16 (18 bytes) */
void msg16to32_simple(const u8 *msg16, MSG *m);
u16 class_kind(HWND h);             /* for control message renumbering */
u16 ctlmsg16_to32(HWND h, u16 msg);
u16 ctlmsg32_to16(HWND h, UINT msg);

/* dialogs and message boxes (dlg.c) */
int dlg_box(u16 hinst, const u8 *tmpl, HWND owner, SEGPTR proc, u32 param, bool modal, HWND *out);
bool dlg_end(HWND h, int result);
bool dlg_is_message(HWND h, MSG *m);
int w16_messagebox(HWND owner, const char *text, const char *title, UINT type);
HWND dlg_create_indirect16(u16 hinst, const u8 *tmpl, HWND owner, SEGPTR proc, u32 param);
bool is_dlg16(HWND h);
LONG dlg_base_units(void);

/* menus and accelerators (res.c) */
HMENU menu_from_template16(const u8 *p);
HICON icon_from_module(struct module16 *m, const char *name, bool cursor);
HBITMAP bitmap_from_module(struct module16 *m, const char *name);
int string_from_module(struct module16 *m, u16 id, char *buf, int n);
u16 accel_load(struct module16 *m, const char *name);
int accel_translate(HWND hwnd, u16 haccel, MSG *m);

/* dynamically resolved USER32 entry points that other engineers may still be writing */
FARPROC user32_proc(const char *name);
#define U32CALL(ret, name, proto, ...)                                                                  \
    ({                                                                                                  \
        typedef ret(WINAPI * _t) proto;                                                                 \
        static _t _p;                                                                                   \
        static int _tried;                                                                              \
        if (!_tried) {                                                                                  \
            _tried = 1;                                                                                 \
            _p = (_t)user32_proc(name);                                                                 \
        }                                                                                               \
        _p ? _p(__VA_ARGS__) : (ret)0;                                                                  \
    })

/* ------------------------------------------------------------------ DOS (dos.c) */
struct dosregs {
    u32 eax, ebx, ecx, edx, esi, edi, ebp;
    u16 ds, es;
    u32 flags;
};
#define DR_CF 1
void int21(struct dosregs *r);
void int31(struct dosregs *r);
void int2f(struct dosregs *r);
void int1a(struct dosregs *r);
int dos_open(const char *path, int mode, bool create, int attr);
HANDLE dos_handle(int fd);
int dos_new_handle(HANDLE h);
void dos_close(int fd);
int dos_errno(void);
void dos_init(void);
void dos_path(const char *in, char *out);       /* normalise a DOS path (drive letters, current dir) */

/* ------------------------------------------------------------------ misc */
int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
void w16_log(const char *fmt, ...);
void w16_fault_log(const char *fmt, ...);
void w16_unimplemented(const char *mod, u16 ord, const char *name);
void task_exit(int code) __attribute__((noreturn));
void task_fault(const char *what, const CONTEXT *ctx, u16 cs, u16 ip) __attribute__((noreturn));
EXCEPTION_DISPOSITION __cdecl w16_seh(EXCEPTION_RECORD *rec, void *frame, CONTEXT *ctx, void *dc);
extern int w16_in_exception;
char *w16_strncpy(char *d, const char *s, int n);
int w16_stricmp(const char *a, const char *b);
int w16_strnicmp(const char *a, const char *b, int n);
char *w16_strcpy(char *d, const char *s);
char *w16_strcat(char *d, const char *s);
char *w16_strchr(const char *s, int c);
char *w16_strrchr(const char *s, int c);
int w16_strcmp(const char *a, const char *b);
u16 far_strlen(SEGPTR p);
int w16_sprintf16(char *out, int max, const char *fmt, const u8 *args, bool va_ptr);   /* wsprintf with 16-bit args */
void sys_dirs(char *windir, char *sysdir);

/* 16-bit structure layouts */
#pragma pack(push, 1)
typedef struct { s16 left, top, right, bottom; } RECT16;
typedef struct { s16 x, y; } POINT16;
typedef struct { s16 cx, cy; } SIZE16;
typedef struct { u16 hwnd, message, wParam; u32 lParam, time; POINT16 pt; } MSG16;
typedef struct { u16 hdc; s16 fErase; RECT16 rcPaint; s16 fRestore, fIncUpdate; u8 rgbReserved[16]; } PAINTSTRUCT16;
typedef struct {
    u16 style;
    SEGPTR lpfnWndProc;
    s16 cbClsExtra, cbWndExtra;
    u16 hInstance, hIcon, hCursor, hbrBackground;
    SEGPTR lpszMenuName, lpszClassName;
} WNDCLASS16;
typedef struct {
    u32 cbSize;
    u16 style;
    SEGPTR lpfnWndProc;
    s16 cbClsExtra, cbWndExtra;
    u16 hInstance, hIcon, hCursor, hbrBackground;
    SEGPTR lpszMenuName, lpszClassName;
    u16 hIconSm;
} WNDCLASSEX16;
typedef struct {
    SEGPTR lpCreateParams;
    u16 hInstance, hMenu, hwndParent;
    s16 cy, cx, y, x;
    u32 style;
    SEGPTR lpszName, lpszClass;
    u32 dwExStyle;
} CREATESTRUCT16;
typedef struct { POINT16 ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize; } MINMAXINFO16;
typedef struct { u16 hwnd, hwndInsertAfter; s16 x, y, cx, cy; u16 flags; } WINDOWPOS16;
typedef struct { RECT16 rgrc[3]; SEGPTR lppos; } NCCALCSIZE_PARAMS16;
typedef struct { u16 CtlType, CtlID, itemID, itemAction, itemState, hwndItem, hDC; RECT16 rcItem; u32 itemData; } DRAWITEMSTRUCT16;
typedef struct { u16 CtlType, CtlID, itemID, itemWidth, itemHeight; u32 itemData; } MEASUREITEMSTRUCT16;
typedef struct { u16 CtlType, CtlID, itemID, hwndItem; u32 itemData; } DELETEITEMSTRUCT16;
typedef struct { u16 CtlType, CtlID, hwndItem, itemID1; u32 itemData1; u16 itemID2; u32 itemData2; } COMPAREITEMSTRUCT16;
typedef struct {
    s16 lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight;
    u8 lfItalic, lfUnderline, lfStrikeOut, lfCharSet, lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily;
    char lfFaceName[32];
} LOGFONT16;
typedef struct {
    s16 tmHeight, tmAscent, tmDescent, tmInternalLeading, tmExternalLeading, tmAveCharWidth, tmMaxCharWidth, tmWeight;
    u8 tmItalic, tmUnderlined, tmStruckOut, tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar, tmPitchAndFamily,
        tmCharSet;
    s16 tmOverhang, tmDigitizedAspectX, tmDigitizedAspectY;
} TEXTMETRIC16;
typedef struct { u16 lopnStyle; POINT16 lopnWidth; u32 lopnColor; } LOGPEN16;
typedef struct { u16 lbStyle; u32 lbColor; s16 lbHatch; } LOGBRUSH16;
typedef struct { s16 bmType, bmWidth, bmHeight, bmWidthBytes; u8 bmPlanes, bmBitsPixel; SEGPTR bmBits; } BITMAP16;
typedef struct { u16 hwnd, hwndInsertAfter; s16 x, y, cx, cy; u16 flags; } WPOS16;
typedef struct { u8 cBytes, fFixedDisk; u16 nErrCode; u8 reserved[4]; char szPathName[128]; } OFSTRUCT16;
typedef struct { u16 length, flags; s16 showCmd; POINT16 ptMinPosition, ptMaxPosition; RECT16 rcNormalPosition; } WINDOWPLACEMENT16;
#pragma pack(pop)

static inline void rect16to32(const RECT16 *a, RECT *b) { b->left = a->left; b->top = a->top; b->right = a->right; b->bottom = a->bottom; }
static inline void rect32to16(const RECT *a, RECT16 *b) { b->left = (s16)a->left; b->top = (s16)a->top; b->right = (s16)a->right; b->bottom = (s16)a->bottom; }

#endif
