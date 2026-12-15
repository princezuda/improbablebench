/* USER: windows, messages, painting, input, menus, dialogs, clipboard,
 * carets, timers, hooks and the string helpers, mapped onto USER32. */
#include "w16.h"

#define A(name) static u32 name(struct ctx16 *c, u32 *a)
#define V(name, val) static u32 name(struct ctx16 *c, u32 *a) { (void)c; (void)a; return (val); }
#define STR(i) ((const char *)a[i])
#define PTR(i) ((void *)a[i])
#define W(i) HWND32(a[i])
#define HD(i) ((HDC)H32((u16)a[i]))

LRESULT callwndproc16(SEGPTR proc, HWND hwnd, u16 msg, u16 wp, u32 lp);
HBITMAP dib_to_bitmap(const u8 *p, u32 len);
void host_window_init(void);
HWND host_msg_window(void);
static HINSTANCE hself(void) { return GetModuleHandleA(NULL); }

static struct module16 *mod_of_inst(u16 h)
{
    struct module16 *m = h ? module_by_handle(h) : NULL;
    return m;
}

/* ------------------------------------------------------------------ recent messages
 * DispatchMessage of a MSG16 dispatches the original 32-bit MSG when it is
 * one we handed out, so nothing is lost converting back and forth. */
#define NRECENT 8
static MSG recent32[NRECENT];
static MSG16 recent16[NRECENT];
static int nrecent;

static void remember(const MSG *m, const MSG16 *m16)
{
    int i = nrecent++ % NRECENT;
    recent32[i] = *m;
    recent16[i] = *m16;
}

static bool recall(const MSG16 *m16, MSG *out)
{
    for (int k = 0; k < NRECENT; k++) {
        int i = (nrecent - 1 - k + NRECENT * 4) % NRECENT;
        if (k >= nrecent)
            break;
        if (!memcmp(&recent16[i], m16, sizeof *m16)) {
            *out = recent32[i];
            return true;
        }
    }
    msg16to32_simple((const u8 *)m16, out);
    return false;
}

static void msg_out(const MSG *m, MSG16 *d)
{
    msg32to16_simple(m, (u8 *)d);
    remember(m, d);
}

/* ------------------------------------------------------------------ messages */
A(U_GetMessage)
{
    MSG m;
    MSG16 *d = PTR(0);
    BOOL r = GetMessageA(&m, W(1), (u16)a[2], (u16)a[3]);
    if (d)
        msg_out(&m, d);
    return r > 0 ? 1 : 0;
}
A(U_PeekMessage)
{
    MSG m;
    MSG16 *d = PTR(0);
    BOOL r = PeekMessageA(&m, W(1), (u16)a[2], (u16)a[3], (u16)a[4]);
    if (r && d)
        msg_out(&m, d);
    if (!r)
        Sleep(0);
    return r;
}
A(U_TranslateMessage)
{
    MSG m;
    if (!a[0])
        return 0;
    recall(PTR(0), &m);
    return TranslateMessage(&m);
}
A(U_DispatchMessage)
{
    MSG m;
    if (!a[0])
        return 0;
    recall(PTR(0), &m);
    return (u32)DispatchMessageA(&m);
}
A(U_PostMessage) { return (u32)send16(W(0), (u16)a[1], (u16)a[2], a[3], 4); }
A(U_PostAppMessage)
{
    struct msgconv mc;
    msg16_to32(NULL, (u16)a[1], (u16)a[2], a[3], &mc);
    return PostThreadMessageA(GetCurrentThreadId(), mc.msg, mc.wp, mc.lp);
}
A(U_SendMessage) { return (u32)send16(W(0), (u16)a[1], (u16)a[2], a[3], 0); }
A(U_DefWindowProc) { return (u32)send16(W(0), (u16)a[1], (u16)a[2], a[3], 1); }
A(U_DefDlgProc) { return (u32)send16(W(0), (u16)a[1], (u16)a[2], a[3], 3); }
A(U_CallWindowProc) { return (u32)callwndproc16(a[0], W(1), (u16)a[2], (u16)a[3], a[4]); }
A(U_PostQuitMessage)
{
    PostQuitMessage((s16)a[0]);
    return 0;
}
A(U_WaitMessage) { return WaitMessage(); }
A(U_GetMessagePos)
{
    DWORD p = GetMessagePos();
    return p;
}
A(U_GetMessageTime) { return GetMessageTime(); }
A(U_InSendMessage) { return InSendMessage(); }
A(U_ReplyMessage) { return ReplyMessage((s32)a[0]); }
A(U_GetQueueStatus) { return GetQueueStatus((u16)a[0]); }
A(U_GetInputState) { return GetInputState(); }
A(U_RegisterWindowMessage) { return STR(0) ? RegisterWindowMessageA(STR(0)) : 0; }
V(U_SetMessageQueue, 1)
A(U_GetMessageExtraInfo) { return (u32)GetMessageExtraInfo(); }

/* ------------------------------------------------------------------ classes */
struct cls16 {
    char name[64];
    u16 atom;
    u16 hinst;
    SEGPTR proc;
    char menu[64];
    u16 menuid;
};
static struct cls16 classes[256];
static int nclasses;

static struct cls16 *class16(const char *name)
{
    for (int i = 0; i < nclasses; i++)
        if (!w16_stricmp(classes[i].name, name))
            return &classes[i];
    return NULL;
}

static HBRUSH brush32(u16 b)
{
    if (b && b <= COLOR_MENUTEXT + 2)
        return (HBRUSH)(u32)b;      /* COLOR_xxx + 1 */
    return (HBRUSH)H32(b);
}

static u32 register16(const WNDCLASS16 *w, u16 icsm)
{
    if (!w)
        return 0;
    char name[64];
    const char *cn = SELOF(w->lpszClassName) ? MapSL(w->lpszClassName) : NULL;
    if (cn)
        w16_strncpy(name, cn, sizeof name);
    else
        rtl_snprintf(name, sizeof name, "#%u", OFFOF(w->lpszClassName));
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = w->style;
    wc.lpfnWndProc = (WNDPROC)wndproc_to32(w->lpfnWndProc, CB_WNDPROC);
    wc.cbClsExtra = w->cbClsExtra;
    wc.cbWndExtra = w->cbWndExtra;
    wc.hInstance = hself();
    wc.hIcon = (HICON)HU32(w->hIcon);
    wc.hCursor = (HCURSOR)HU32(w->hCursor);
    wc.hbrBackground = brush32(w->hbrBackground);
    wc.lpszClassName = name;
    UnregisterClassA(name, hself());
    ATOM at = RegisterClassA(&wc);
    if (!at) {
        w16_log("WIN16: RegisterClass(%s) failed", name);
        return 0;
    }
    struct cls16 *k = class16(name);
    if (!k && nclasses < 256)
        k = &classes[nclasses++];
    if (k) {
        memset(k, 0, sizeof *k);
        w16_strncpy(k->name, name, sizeof k->name);
        k->atom = at;
        k->hinst = w->hInstance;
        k->proc = w->lpfnWndProc;
        if (w->lpszMenuName) {
            if (SELOF(w->lpszMenuName)) {
                const char *mn = MapSL(w->lpszMenuName);
                if (mn)
                    w16_strncpy(k->menu, mn, sizeof k->menu);
            } else
                k->menuid = OFFOF(w->lpszMenuName);
        }
    }
    (void)icsm;
    return at;
}
A(U_RegisterClass) { return register16(PTR(0), 0); }
A(U_RegisterClassEx)
{
    WNDCLASSEX16 *x = PTR(0);
    if (!x)
        return 0;
    return register16((const WNDCLASS16 *)((u8 *)x + 4), x->hIconSm);
}
A(U_UnregisterClass)
{
    char b[64];
    const char *n = res_name16(a[0], b, sizeof b);
    return UnregisterClassA(n, hself());
}
A(U_GetClassInfo)
{
    char b[64];
    const char *n = res_name16(a[1], b, sizeof b);
    WNDCLASS16 *out = PTR(2);
    WNDCLASSA wc;
    if (!GetClassInfoA(hself(), n, &wc) && !GetClassInfoA(NULL, n, &wc))
        return 0;
    if (out) {
        out->style = (u16)wc.style;
        out->lpfnWndProc = wndproc_to16((LONG_PTR)wc.lpfnWndProc);
        out->cbClsExtra = (s16)wc.cbClsExtra;
        out->cbWndExtra = (s16)wc.cbWndExtra;
        struct cls16 *k = IS_INTRES(n) ? NULL : class16(n);
        out->hInstance = k ? k->hinst : (u16)a[0];
        out->hIcon = HU16(wc.hIcon);
        out->hCursor = HU16(wc.hCursor);
        out->hbrBackground = (u32)wc.hbrBackground <= COLOR_MENUTEXT + 2 ? (u16)(u32)wc.hbrBackground
                                                                            : H16(wc.hbrBackground);
        out->lpszMenuName = 0;
        out->lpszClassName = a[1];
    }
    return 1;
}

/* ------------------------------------------------------------------ windows */
static u16 creating_hinst;

static HWND create16(u32 ex, SEGPTR cls, SEGPTR title, u32 style, s16 x, s16 y, s16 cx, s16 cy, u16 parent,
                     u16 menu, u16 hinst, SEGPTR param)
{
    char cb[64];
    const char *cn = res_name16(cls, cb, sizeof cb);
    const char *tt = MapSL(title);
    int X = x == (s16)0x8000 ? CW_USEDEFAULT : x, Y = y;
    int CX = cx == (s16)0x8000 ? CW_USEDEFAULT : cx, CY = cy;
    if (X == CW_USEDEFAULT && !(style & WS_CHILD))
        Y = 0;
    if (CX == CW_USEDEFAULT)
        CY = 0;
    HMENU hm;
    if (style & WS_CHILD)
        hm = (HMENU)(u32)menu;
    else {
        hm = (HMENU)HU32(menu);
        if (!menu && !IS_INTRES(cn)) {
            struct cls16 *k = class16(cn);
            if (k && (k->menu[0] || k->menuid)) {
                struct module16 *m = mod_of_inst(k->hinst);
                if (!m)
                    m = task_module;
                u32 len;
                const u8 *mp = res_data(m, RES_INT(4), k->menu[0] ? k->menu : RES_INT(k->menuid), &len);
                if (mp)
                    hm = menu_from_template16(mp);
            }
        }
    }
    u16 save = creating_hinst;
    creating_hinst = hinst ? hinst : task.hinst;
    HWND h = CreateWindowExA(ex, cn, tt, style, X, Y, CX, CY, HWND32(parent), hm, hself(), (void *)param);
    creating_hinst = save;
    if (h)
        set_hinst16_of_window(h, hinst ? hinst : task.hinst);
    else
        w16_log("WIN16: CreateWindow(%s) failed (%u)", IS_INTRES(cn) ? "#atom" : cn, GetLastError());
    return h;
}
A(U_CreateWindow)
{
    return HWND16(create16(0, a[0], a[1], a[2], (s16)a[3], (s16)a[4], (s16)a[5], (s16)a[6], (u16)a[7], (u16)a[8],
                           (u16)a[9], a[10]));
}
A(U_CreateWindowEx)
{
    return HWND16(create16(a[0], a[1], a[2], a[3], (s16)a[4], (s16)a[5], (s16)a[6], (s16)a[7], (u16)a[8], (u16)a[9],
                           (u16)a[10], a[11]));
}
A(U_DestroyWindow) { return DestroyWindow(W(0)); }
A(U_ShowWindow) { return ShowWindow(W(0), (s16)a[1]); }
A(U_UpdateWindow) { UpdateWindow(W(0)); return 0; }
A(U_MoveWindow) { return MoveWindow(W(0), (s16)a[1], (s16)a[2], (s16)a[3], (s16)a[4], (u16)a[5]); }
A(U_SetWindowPos)
{
    u16 after = (u16)a[1];
    HWND ha = after >= 0xFFFE ? (HWND)(s32)(s16)after : HWND32(after);
    return SetWindowPos(W(0), ha, (s16)a[2], (s16)a[3], (s16)a[4], (s16)a[5], (u16)a[6]);
}
A(U_GetWindowRect)
{
    RECT r;
    GetWindowRect(W(0), &r);
    if (a[1])
        rect32to16(&r, PTR(1));
    return 0;
}
A(U_GetClientRect)
{
    RECT r;
    GetClientRect(W(0), &r);
    if (a[1])
        rect32to16(&r, PTR(1));
    return 0;
}
static void pt_op(HWND h, POINT16 *p, int op)
{
    if (!p)
        return;
    POINT q = { p->x, p->y };
    if (op)
        ScreenToClient(h, &q);
    else
        ClientToScreen(h, &q);
    p->x = (s16)q.x;
    p->y = (s16)q.y;
}
A(U_ClientToScreen) { pt_op(W(0), PTR(1), 0); return 0; }
A(U_ScreenToClient) { pt_op(W(0), PTR(1), 1); return 0; }
A(U_MapWindowPoints)
{
    POINT16 *p = PTR(2);
    int n = (u16)a[3];
    for (int i = 0; p && i < n && i < 256; i++) {
        POINT q = { p[i].x, p[i].y };
        MapWindowPoints(W(0), W(1), &q, 1);
        p[i].x = (s16)q.x;
        p[i].y = (s16)q.y;
    }
    return 0;
}
static POINT pt_of(u32 v)
{
    POINT p = { (s16)LO16(v), (s16)HI16(v) };
    return p;
}
A(U_WindowFromPoint) { return HWND16(WindowFromPoint(pt_of(a[0]))); }
A(U_ChildWindowFromPoint) { return HWND16(ChildWindowFromPoint(W(0), pt_of(a[1]))); }
A(U_IsWindow) { return IsWindow(W(0)); }
A(U_IsWindowVisible) { return IsWindowVisible(W(0)); }
A(U_IsWindowEnabled) { return IsWindowEnabled(W(0)); }
A(U_EnableWindow) { return EnableWindow(W(0), (u16)a[1]); }
A(U_IsIconic) { return IsIconic(W(0)); }
A(U_IsZoomed) { return IsZoomed(W(0)); }
A(U_IsChild) { return IsChild(W(0), W(1)); }
A(U_GetParent) { return HWND16(GetParent(W(0))); }
A(U_SetParent) { return HWND16(SetParent(W(0), W(1))); }
A(U_GetWindow) { return HWND16(GetWindow(W(0), (u16)a[1])); }
A(U_GetTopWindow) { return HWND16(GetTopWindow(W(0))); }
A(U_GetNextWindow) { return HWND16(GetWindow(W(0), (u16)a[1])); }
A(U_GetDesktopWindow) { return HWND16(GetDesktopWindow()); }
A(U_GetActiveWindow) { return HWND16(GetActiveWindow()); }
A(U_SetActiveWindow) { return HWND16(SetActiveWindow(W(0))); }
A(U_GetFocus) { return HWND16(GetFocus()); }
A(U_SetFocus) { return HWND16(SetFocus(W(0))); }
A(U_GetCapture) { return HWND16(GetCapture()); }
A(U_SetCapture) { return HWND16(SetCapture(W(0))); }
A(U_ReleaseCapture) { ReleaseCapture(); return 0; }
A(U_FindWindow)
{
    char b1[64];
    const char *cn = a[0] ? res_name16(a[0], b1, sizeof b1) : NULL;
    return HWND16(FindWindowA(cn, MapSL(a[1])));
}
A(U_GetWindowText)
{
    char *b = PTR(1);
    int n = (s16)a[2];
    if (!b || n <= 0)
        return 0;
    return GetWindowTextA(W(0), b, n);
}
A(U_SetWindowText) { return SetWindowTextA(W(0), STR(1)); }
A(U_GetWindowTextLength) { return GetWindowTextLengthA(W(0)); }
A(U_GetClassName) { return PTR(1) ? GetClassNameA(W(0), PTR(1), (s16)a[2]) : 0; }
A(U_BringWindowToTop) { return BringWindowToTop(W(0)); }
A(U_CloseWindow) { return CloseWindow(W(0)); }
A(U_OpenIcon) { return OpenIcon(W(0)); }
A(U_FlashWindow) { return FlashWindow(W(0), (u16)a[1]); }
A(U_ShowOwnedPopups) { ShowOwnedPopups(W(0), (u16)a[1]); return 0; }
A(U_GetLastActivePopup) { return HWND16(GetLastActivePopup(W(0))); }
A(U_AnyPopup) { return AnyPopup(); }
A(U_ArrangeIconicWindows) { return ArrangeIconicWindows(W(0)); }
A(U_GetWindowTask) { return task.htask; }
A(U_GetDlgCtrlID) { return GetDlgCtrlID(W(0)); }
A(U_AdjustWindowRect)
{
    RECT16 *r = PTR(0);
    if (!r)
        return 0;
    RECT q;
    rect16to32(r, &q);
    BOOL ok = AdjustWindowRect(&q, a[1], (u16)a[2]);
    rect32to16(&q, r);
    return ok;
}
A(U_AdjustWindowRectEx)
{
    RECT16 *r = PTR(0);
    if (!r)
        return 0;
    RECT q;
    rect16to32(r, &q);
    BOOL ok = AdjustWindowRectEx(&q, a[1], (u16)a[2], a[3]);
    rect32to16(&q, r);
    return ok;
}
A(U_GetWindowPlacement)
{
    WINDOWPLACEMENT16 *d = PTR(1);
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!d || !GetWindowPlacement(W(0), &wp))
        return 0;
    d->length = sizeof *d;
    d->flags = (u16)wp.flags;
    d->showCmd = (s16)wp.showCmd;
    d->ptMinPosition.x = (s16)wp.ptMinPosition.x;
    d->ptMinPosition.y = (s16)wp.ptMinPosition.y;
    d->ptMaxPosition.x = (s16)wp.ptMaxPosition.x;
    d->ptMaxPosition.y = (s16)wp.ptMaxPosition.y;
    rect32to16(&wp.rcNormalPosition, &d->rcNormalPosition);
    return 1;
}
A(U_SetWindowPlacement)
{
    WINDOWPLACEMENT16 *s = PTR(1);
    if (!s)
        return 0;
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    wp.flags = s->flags;
    wp.showCmd = s->showCmd;
    wp.ptMinPosition.x = s->ptMinPosition.x;
    wp.ptMinPosition.y = s->ptMinPosition.y;
    wp.ptMaxPosition.x = s->ptMaxPosition.x;
    wp.ptMaxPosition.y = s->ptMaxPosition.y;
    rect16to32(&s->rcNormalPosition, &wp.rcNormalPosition);
    return SetWindowPlacement(W(0), &wp);
}

static u32 enum_common(SEGPTR proc, int type) { return (u32)thunk32_for(proc, type); }
A(U_EnumWindows) { return EnumWindows((WNDENUMPROC)enum_common(a[0], CB_ENUMWIN), a[1]); }
A(U_EnumChildWindows) { return EnumChildWindows(W(0), (WNDENUMPROC)enum_common(a[1], CB_ENUMWIN), a[2]); }
A(U_EnumTaskWindows)
{
    return EnumThreadWindows(GetCurrentThreadId(), (WNDENUMPROC)enum_common(a[1], CB_ENUMWIN), a[2]);
}

/* window words and longs */
#define GWW_HINSTANCE_ (-6)
#define GWW_HWNDPARENT_ (-8)
#define GWW_ID_ (-12)
A(U_GetWindowWord)
{
    s16 i = (s16)a[1];
    switch (i) {
    case GWW_HINSTANCE_: {
        u16 h = hinst16_of_window(W(0));
        return h ? h : task.hinst;
    }
    case GWW_HWNDPARENT_: return HWND16(GetWindowLongA(W(0), GWL_HWNDPARENT));
    case GWW_ID_: return (u16)GetWindowLongA(W(0), GWL_ID);
    }
    return GetWindowWord(W(0), i);
}
A(U_SetWindowWord)
{
    s16 i = (s16)a[1];
    switch (i) {
    case GWW_HINSTANCE_: {
        u16 old = hinst16_of_window(W(0));
        set_hinst16_of_window(W(0), (u16)a[2]);
        return old;
    }
    case GWW_HWNDPARENT_: return HWND16(SetWindowLongA(W(0), GWL_HWNDPARENT, (LONG)HWND32(a[2])));
    case GWW_ID_: return (u16)SetWindowLongA(W(0), GWL_ID, (u16)a[2]);
    }
    return SetWindowWord(W(0), i, (u16)a[2]);
}
static bool is_dialog(HWND h)
{
    char cn[16];
    return GetClassNameA(h, cn, sizeof cn) && !w16_strcmp(cn, "#32770");
}
A(U_GetWindowLong)
{
    s16 i = (s16)a[1];
    HWND h = W(0);
    if (i == GWL_WNDPROC)
        return wndproc_to16(GetWindowLongA(h, GWL_WNDPROC));
    if (i == DWL_DLGPROC && is_dialog(h))
        return wndproc_to16(GetWindowLongA(h, DWL_DLGPROC));
    if (i == GWL_HINSTANCE) {
        u16 v = hinst16_of_window(h);
        return v ? v : task.hinst;
    }
    if (i == GWL_HWNDPARENT)
        return HWND16(GetWindowLongA(h, GWL_HWNDPARENT));
    return GetWindowLongA(h, i);
}
A(U_SetWindowLong)
{
    s16 i = (s16)a[1];
    HWND h = W(0);
    if (i == GWL_WNDPROC)
        return wndproc_to16(SetWindowLongA(h, GWL_WNDPROC, wndproc_to32(a[2], CB_WNDPROC)));
    if (i == DWL_DLGPROC && is_dialog(h))
        return wndproc_to16(SetWindowLongA(h, DWL_DLGPROC, wndproc_to32(a[2], CB_DLGPROC)));
    if (i == GWL_HINSTANCE) {
        u16 old = hinst16_of_window(h);
        set_hinst16_of_window(h, (u16)a[2]);
        return old;
    }
    return SetWindowLongA(h, i, a[2]);
}
#define GCW_HMENU_ (-8)
A(U_GetClassWord)
{
    s16 i = (s16)a[1];
    HWND h = W(0);
    switch (i) {
    case GCL_HICON: return HU16((HANDLE)GetClassLongA(h, GCL_HICON));
    case GCL_HCURSOR: return HU16((HANDLE)GetClassLongA(h, GCL_HCURSOR));
    case GCL_HBRBACKGROUND: {
        u32 b = GetClassLongA(h, GCL_HBRBACKGROUND);
        return b <= COLOR_MENUTEXT + 2 ? b : H16((HGDIOBJ)b);
    }
    case GCL_HMODULE: return task.hinst;
    case GCL_CBWNDEXTRA:
    case GCL_CBCLSEXTRA:
    case GCL_STYLE:
        return (u16)GetClassLongA(h, i);
    case -32: return (u16)GetClassLongA(h, GCW_ATOM);
    }
    return GetClassWord(h, i);
}
A(U_SetClassWord)
{
    s16 i = (s16)a[1];
    HWND h = W(0);
    switch (i) {
    case GCL_HICON: return HU16((HANDLE)SetClassLongA(h, GCL_HICON, (LONG)HU32(a[2])));
    case GCL_HCURSOR: return HU16((HANDLE)SetClassLongA(h, GCL_HCURSOR, (LONG)HU32(a[2])));
    case GCL_HBRBACKGROUND: return H16((HGDIOBJ)SetClassLongA(h, GCL_HBRBACKGROUND, (LONG)brush32(a[2])));
    case GCL_STYLE: return (u16)SetClassLongA(h, GCL_STYLE, (u16)a[2]);
    }
    return SetClassWord(h, i, (u16)a[2]);
}
A(U_GetClassLong)
{
    s16 i = (s16)a[1];
    if (i == GCL_WNDPROC)
        return wndproc_to16(GetClassLongA(W(0), GCL_WNDPROC));
    if (i == GCL_MENUNAME)
        return 0;
    return GetClassLongA(W(0), i);
}
A(U_SetClassLong)
{
    s16 i = (s16)a[1];
    if (i == GCL_WNDPROC)
        return wndproc_to16(SetClassLongA(W(0), GCL_WNDPROC, wndproc_to32(a[2], CB_WNDPROC)));
    return SetClassLongA(W(0), i, a[2]);
}

/* properties */
A(U_SetProp)
{
    char b[64];
    return SetPropA(W(0), res_name16(a[1], b, sizeof b), (HANDLE)(u32)(u16)a[2]);
}
A(U_GetProp)
{
    char b[64];
    return (u16)(u32)GetPropA(W(0), res_name16(a[1], b, sizeof b));
}
A(U_RemoveProp)
{
    char b[64];
    return (u16)(u32)RemovePropA(W(0), res_name16(a[1], b, sizeof b));
}
A(U_EnumProps) { return EnumPropsA(W(0), (PROPENUMPROCA)thunk32_for(a[1], CB_ENUMPROPS)); }

/* ------------------------------------------------------------------ painting */
struct pstab { HWND h; PAINTSTRUCT ps; };
static struct pstab pstab[16];

A(U_BeginPaint)
{
    PAINTSTRUCT16 *d = PTR(1);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(W(0), &ps);
    for (int i = 0; i < 16; i++)
        if (!pstab[i].h || pstab[i].h == W(0)) {
            pstab[i].h = W(0);
            pstab[i].ps = ps;
            break;
        }
    if (d) {
        memset(d, 0, sizeof *d);
        d->hdc = H16(dc);
        d->fErase = (s16)ps.fErase;
        rect32to16(&ps.rcPaint, &d->rcPaint);
    }
    return H16(dc);
}
A(U_EndPaint)
{
    for (int i = 0; i < 16; i++)
        if (pstab[i].h == W(0)) {
            EndPaint(W(0), &pstab[i].ps);
            pstab[i].h = NULL;
            return 1;
        }
    PAINTSTRUCT ps;
    memset(&ps, 0, sizeof ps);
    PAINTSTRUCT16 *s = PTR(1);
    if (s)
        ps.hdc = H32(s->hdc);
    EndPaint(W(0), &ps);
    return 1;
}
A(U_GetDC) { return H16(GetDC(W(0))); }
A(U_GetWindowDC) { return H16(GetWindowDC(W(0))); }
A(U_GetDCEx) { return H16(GetDCEx(W(0), (HRGN)H32((u16)a[1]), a[2])); }
A(U_ReleaseDC) { return ReleaseDC(W(0), HD(1)); }
static RECT *rp(u32 p, RECT *tmp)
{
    if (!p)
        return NULL;
    rect16to32((RECT16 *)p, tmp);
    return tmp;
}
A(U_InvalidateRect)
{
    RECT r;
    InvalidateRect(W(0), rp(a[1], &r), (u16)a[2]);
    return 0;
}
A(U_InvalidateRgn) { InvalidateRgn(W(0), (HRGN)H32((u16)a[1]), (u16)a[2]); return 0; }
A(U_ValidateRect)
{
    RECT r;
    ValidateRect(W(0), rp(a[1], &r));
    return 0;
}
A(U_ValidateRgn) { ValidateRgn(W(0), (HRGN)H32((u16)a[1])); return 0; }
A(U_GetUpdateRect)
{
    RECT r;
    BOOL b = GetUpdateRect(W(0), &r, (u16)a[2]);
    if (a[1])
        rect32to16(&r, PTR(1));
    return b;
}
A(U_GetUpdateRgn) { return GetUpdateRgn(W(0), (HRGN)H32((u16)a[1]), (u16)a[2]); }
A(U_ExcludeUpdateRgn) { return ExcludeUpdateRgn(HD(0), W(1)); }
A(U_RedrawWindow)
{
    RECT r;
    return RedrawWindow(W(0), rp(a[1], &r), (HRGN)H32((u16)a[2]), (u16)a[3]);
}
A(U_ScrollWindow)
{
    RECT r1, r2;
    ScrollWindow(W(0), (s16)a[1], (s16)a[2], rp(a[3], &r1), rp(a[4], &r2));
    return 0;
}
A(U_ScrollWindowEx)
{
    RECT r1, r2, r3;
    int res = ScrollWindowEx(W(0), (s16)a[1], (s16)a[2], rp(a[3], &r1), rp(a[4], &r2), (HRGN)H32((u16)a[5]),
                             a[6] ? &r3 : NULL, (u16)a[7]);
    if (a[6])
        rect32to16(&r3, PTR(6));
    return res;
}
A(U_ScrollDC)
{
    RECT r1, r2, r3;
    BOOL b = ScrollDC(HD(0), (s16)a[1], (s16)a[2], rp(a[3], &r1), rp(a[4], &r2), (HRGN)H32((u16)a[5]),
                      a[6] ? &r3 : NULL);
    if (a[6])
        rect32to16(&r3, PTR(6));
    return b;
}
A(U_LockWindowUpdate) { return LockWindowUpdate(W(0)); }
A(U_FillRect)
{
    RECT r;
    if (!a[1])
        return 0;
    return FillRect(HD(0), rp(a[1], &r), brush32((u16)a[2]));
}
A(U_FrameRect)
{
    RECT r;
    if (!a[1])
        return 0;
    return FrameRect(HD(0), rp(a[1], &r), brush32((u16)a[2]));
}
A(U_InvertRect)
{
    RECT r;
    if (!a[1])
        return 0;
    return InvertRect(HD(0), rp(a[1], &r));
}
A(U_DrawFocusRect)
{
    RECT r;
    if (!a[1])
        return 0;
    return DrawFocusRect(HD(0), rp(a[1], &r));
}
A(U_DrawText)
{
    RECT r;
    RECT16 *r16 = PTR(3);
    if (!r16 || !a[1])
        return 0;
    rect16to32(r16, &r);
    int n = DrawTextA(HD(0), STR(1), (s16)a[2], &r, (u16)a[4]);
    rect32to16(&r, r16);
    return n;
}
A(U_DrawIcon) { return DrawIcon(HD(0), (s16)a[1], (s16)a[2], (HICON)HU32(a[3])); }
A(U_GrayString)
{
    GRAYSTRINGPROC p = a[2] ? (GRAYSTRINGPROC)thunk32_for(a[2], CB_GRAYSTR) : NULL;
    LPARAM data = a[2] ? (LPARAM)a[3] : (LPARAM)MapSL(a[3]);
    return GrayStringA(HD(0), brush32((u16)a[1]), p, data, (s16)a[4], (s16)a[5], (s16)a[6], (s16)a[7], (s16)a[8]);
}
A(U_TabbedTextOut)
{
    int tabs[32];
    s16 *t = PTR(6);
    int n = (s16)a[5];
    if (n > 32)
        n = 32;
    for (int i = 0; t && i < n; i++)
        tabs[i] = t[i];
    LONG r = TabbedTextOutA(HD(0), (s16)a[1], (s16)a[2], STR(3), (s16)a[4], n, t ? tabs : NULL, (s16)a[7]);
    return MAKELONG(LOWORD(r), HIWORD(r));
}
A(U_GetTabbedTextExtent)
{
    int tabs[32];
    s16 *t = PTR(4);
    int n = (s16)a[3];
    if (n > 32)
        n = 32;
    for (int i = 0; t && i < n; i++)
        tabs[i] = t[i];
    DWORD r = GetTabbedTextExtentA(HD(0), STR(1), (s16)a[2], n, t ? tabs : NULL);
    return r;
}

/* ------------------------------------------------------------------ rectangles */
A(U_SetRect)
{
    RECT16 *r = PTR(0);
    if (r) {
        r->left = (s16)a[1];
        r->top = (s16)a[2];
        r->right = (s16)a[3];
        r->bottom = (s16)a[4];
    }
    return 0;
}
A(U_SetRectEmpty)
{
    if (a[0])
        memset(PTR(0), 0, sizeof(RECT16));
    return 0;
}
A(U_CopyRect)
{
    if (a[0] && a[1])
        memcpy(PTR(0), PTR(1), sizeof(RECT16));
    return 1;
}
A(U_IsRectEmpty)
{
    RECT16 *r = PTR(0);
    return !r || r->right <= r->left || r->bottom <= r->top;
}
A(U_PtInRect)
{
    RECT16 *r = PTR(0);
    s16 x = (s16)LO16(a[1]), y = (s16)HI16(a[1]);
    return r && x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}
A(U_OffsetRect)
{
    RECT16 *r = PTR(0);
    if (r) {
        r->left += (s16)a[1];
        r->right += (s16)a[1];
        r->top += (s16)a[2];
        r->bottom += (s16)a[2];
    }
    return 1;
}
A(U_InflateRect)
{
    RECT16 *r = PTR(0);
    if (r) {
        r->left -= (s16)a[1];
        r->right += (s16)a[1];
        r->top -= (s16)a[2];
        r->bottom += (s16)a[2];
    }
    return 1;
}
static u32 rect3(u32 *a, int op)
{
    RECT d, x, y;
    if (!a[0] || !a[1] || !a[2])
        return 0;
    rect16to32(PTR(1), &x);
    rect16to32(PTR(2), &y);
    BOOL r = op == 0 ? IntersectRect(&d, &x, &y) : op == 1 ? UnionRect(&d, &x, &y) : SubtractRect(&d, &x, &y);
    rect32to16(&d, PTR(0));
    return r;
}
A(U_IntersectRect) { return rect3(a, 0); }
A(U_UnionRect) { return rect3(a, 1); }
A(U_SubtractRect) { return rect3(a, 2); }
A(U_EqualRect) { return a[0] && a[1] && !memcmp(PTR(0), PTR(1), sizeof(RECT16)); }

/* ------------------------------------------------------------------ scroll bars */
A(U_SetScrollPos) { return SetScrollPos(W(0), (s16)a[1], (s16)a[2], (u16)a[3]); }
A(U_GetScrollPos) { return GetScrollPos(W(0), (s16)a[1]); }
A(U_SetScrollRange) { SetScrollRange(W(0), (s16)a[1], (s16)a[2], (s16)a[3], (u16)a[4]); return 0; }
A(U_GetScrollRange)
{
    int lo = 0, hi = 0;
    GetScrollRange(W(0), (s16)a[1], &lo, &hi);
    if (a[2])
        *(s16 *)PTR(2) = (s16)lo;
    if (a[3])
        *(s16 *)PTR(3) = (s16)hi;
    return 0;
}
A(U_ShowScrollBar) { ShowScrollBar(W(0), (u16)a[1], (u16)a[2]); return 0; }
A(U_EnableScrollBar) { return EnableScrollBar(W(0), (u16)a[1], (u16)a[2]); }

/* ------------------------------------------------------------------ timers */
A(U_SetTimer)
{
    TIMERPROC p = a[3] ? (TIMERPROC)thunk32_for(a[3], CB_TIMERPROC) : NULL;
    return (u16)SetTimer(W(0), (u16)a[1], (u16)a[2], p);
}
A(U_KillTimer) { return KillTimer(W(0), (u16)a[1]); }
A(U_GetTickCount) { return GetTickCount(); }
A(U_GetTimerResolution) { return 1000; }

/* ------------------------------------------------------------------ input */
A(U_GetKeyState) { return (u16)GetKeyState((s16)a[0]); }
A(U_GetAsyncKeyState) { return (u16)GetAsyncKeyState((s16)a[0]); }
A(U_GetKeyboardState) { return a[0] ? GetKeyboardState(PTR(0)) : 0; }
A(U_SetKeyboardState) { return a[0] ? SetKeyboardState(PTR(0)) : 0; }
A(U_GetCursorPos)
{
    POINT p;
    GetCursorPos(&p);
    POINT16 *d = PTR(0);
    if (d) {
        d->x = (s16)p.x;
        d->y = (s16)p.y;
    }
    return 1;
}
A(U_SetCursorPos) { SetCursorPos((s16)a[0], (s16)a[1]); return 0; }
A(U_SetCursor) { return HU16(SetCursor((HCURSOR)HU32(a[0]))); }
A(U_GetCursor) { return HU16(GetCursor()); }
A(U_ShowCursor) { return ShowCursor((u16)a[0]); }
A(U_ClipCursor)
{
    RECT r;
    return ClipCursor(rp(a[0], &r));
}
A(U_GetClipCursor)
{
    RECT r;
    GetClipCursor(&r);
    if (a[0])
        rect32to16(&r, PTR(0));
    return 1;
}
A(U_GetDoubleClickTime) { return GetDoubleClickTime(); }
A(U_SetDoubleClickTime) { SetDoubleClickTime((u16)a[0]); return 0; }
A(U_SwapMouseButton) { return SwapMouseButton((u16)a[0]); }
A(U_GetSystemMetrics) { return (u16)GetSystemMetrics((s16)a[0]); }
A(U_GetSysColor) { return GetSysColor((s16)a[0]); }
A(U_SetSysColors)
{
    s16 n = (s16)a[0];
    s16 *e = PTR(1);
    u32 *v = PTR(2);
    int el[64];
    COLORREF cv[64];
    if (n > 64)
        n = 64;
    for (int i = 0; e && v && i < n; i++) {
        el[i] = e[i];
        cv[i] = v[i];
    }
    return SetSysColors(n, el, cv);
}
A(U_GetSysColorBrush) { return H16(GetSysColorBrush((s16)a[0])); }

/* resources */
static bool sys_res(u16 hinst, SEGPTR name) { return hinst == 0 || (!SELOF(name) && OFFOF(name) >= 32512); }
A(U_LoadCursor)
{
    if (sys_res((u16)a[0], a[1]) && !SELOF(a[1]))
        return HU16(LoadCursorA(NULL, (LPCSTR)(u32)OFFOF(a[1])));
    char b[64];
    struct module16 *m = mod_of_inst((u16)a[0]);
    HCURSOR h = m ? (HCURSOR)icon_from_module(m, res_name16(a[1], b, sizeof b), true) : NULL;
    return HU16(h ? h : LoadCursorA(NULL, IDC_ARROW));
}
A(U_LoadIcon)
{
    if (sys_res((u16)a[0], a[1]) && !SELOF(a[1]))
        return HU16(LoadIconA(NULL, (LPCSTR)(u32)OFFOF(a[1])));
    char b[64];
    struct module16 *m = mod_of_inst((u16)a[0]);
    HICON h = m ? icon_from_module(m, res_name16(a[1], b, sizeof b), false) : NULL;
    return HU16(h);
}
A(U_LoadBitmap)
{
    if (!a[0])
        return H16(LoadBitmapA(NULL, (LPCSTR)(u32)OFFOF(a[1])));
    char b[64];
    struct module16 *m = mod_of_inst((u16)a[0]);
    return m ? H16(bitmap_from_module(m, res_name16(a[1], b, sizeof b))) : 0;
}
A(U_LoadString)
{
    struct module16 *m = mod_of_inst((u16)a[0]);
    char *buf = PTR(2);
    int n = (s16)a[3];
    if (!m || !buf || n <= 0)
        return 0;
    return string_from_module(m, (u16)a[1], buf, n);
}
A(U_LoadMenu)
{
    char b[64];
    struct module16 *m = mod_of_inst((u16)a[0]);
    const u8 *p = m ? res_data(m, RES_INT(4), res_name16(a[1], b, sizeof b), NULL) : NULL;
    return p ? HU16(menu_from_template16(p)) : 0;
}
A(U_LoadMenuIndirect) { return a[0] ? HU16(menu_from_template16(PTR(0))) : 0; }
A(U_LoadAccelerators)
{
    char b[64];
    struct module16 *m = mod_of_inst((u16)a[0]);
    return m ? accel_load(m, res_name16(a[1], b, sizeof b)) : 0;
}
A(U_TranslateAccelerator)
{
    MSG m;
    if (!a[2] || !a[1])
        return 0;
    recall(PTR(2), &m);
    return TranslateAcceleratorA(W(0), (HACCEL)HU32(a[1]), &m);
}
A(U_DestroyIcon) { return DestroyIcon((HICON)HU32(a[0])); }
A(U_CopyIcon) { return HU16(CopyIcon((HICON)HU32(a[1]))); }

/* caret */
A(U_CreateCaret) { return CreateCaret(W(0), (HBITMAP)(a[1] > 1 ? H32((u16)a[1]) : (HGDIOBJ)(u32)a[1]), (s16)a[2], (s16)a[3]); }
A(U_DestroyCaret) { return DestroyCaret(); }
A(U_SetCaretPos) { return SetCaretPos((s16)a[0], (s16)a[1]); }
A(U_GetCaretPos)
{
    POINT p;
    GetCaretPos(&p);
    POINT16 *d = PTR(0);
    if (d) {
        d->x = (s16)p.x;
        d->y = (s16)p.y;
    }
    return 0;
}
A(U_HideCaret) { return HideCaret(W(0)); }
A(U_ShowCaret) { return ShowCaret(W(0)); }
A(U_SetCaretBlinkTime) { return SetCaretBlinkTime((u16)a[0]); }
A(U_GetCaretBlinkTime) { return GetCaretBlinkTime(); }

/* ------------------------------------------------------------------ menus */
#define HM(i) ((HMENU)HU32(a[i]))
static LPCSTR menu_item_data(u16 flags, SEGPTR p)
{
    if (flags & MF_BITMAP)
        return (LPCSTR)H32(OFFOF(p));
    if (flags & MF_OWNERDRAW)
        return (LPCSTR)p;
    return MapSL(p);
}
static UINT_PTR menu_id(u16 flags, u16 id) { return (flags & MF_POPUP) ? (UINT_PTR)HU32(id) : id; }
A(U_CreateMenu) { return HU16(CreateMenu()); }
A(U_CreatePopupMenu) { return HU16(CreatePopupMenu()); }
A(U_DestroyMenu) { return DestroyMenu(HM(0)); }
A(U_SetMenu) { return SetMenu(W(0), HM(1)); }
A(U_GetMenu) { return HU16(GetMenu(W(0))); }
A(U_GetSubMenu) { return HU16(GetSubMenu(HM(0), (s16)a[1])); }
A(U_GetSystemMenu) { return HU16(GetSystemMenu(W(0), (u16)a[1])); }
A(U_DrawMenuBar) { DrawMenuBar(W(0)); return 0; }
A(U_AppendMenu) { return AppendMenuA(HM(0), (u16)a[1], menu_id((u16)a[1], (u16)a[2]), menu_item_data((u16)a[1], a[3])); }
A(U_InsertMenu)
{
    return InsertMenuA(HM(0), (u16)a[1], (u16)a[2], menu_id((u16)a[2], (u16)a[3]), menu_item_data((u16)a[2], a[4]));
}
A(U_ModifyMenu)
{
    return ModifyMenuA(HM(0), (u16)a[1], (u16)a[2], menu_id((u16)a[2], (u16)a[3]), menu_item_data((u16)a[2], a[4]));
}
A(U_ChangeMenu)
{
    /* (hmenu, cmd, lpNew, idNew, flags): the Windows 1.x all-in-one call */
    u16 flags = (u16)a[4];
    if (flags & MF_APPEND)
        return AppendMenuA(HM(0), flags & ~MF_APPEND, menu_id(flags, (u16)a[3]), menu_item_data(flags, a[2]));
    if (flags & MF_DELETE)
        return DeleteMenu(HM(0), (u16)a[1], flags & ~MF_DELETE);
    if (flags & MF_CHANGE)
        return ModifyMenuA(HM(0), (u16)a[1], flags & ~MF_CHANGE, menu_id(flags, (u16)a[3]), menu_item_data(flags, a[2]));
    if (flags & MF_REMOVE)
        return RemoveMenu(HM(0), (u16)a[1], flags & ~MF_REMOVE);
    return InsertMenuA(HM(0), (u16)a[1], flags, menu_id(flags, (u16)a[3]), menu_item_data(flags, a[2]));
}
A(U_DeleteMenu) { return DeleteMenu(HM(0), (u16)a[1], (u16)a[2]); }
A(U_RemoveMenu) { return RemoveMenu(HM(0), (u16)a[1], (u16)a[2]); }
A(U_CheckMenuItem) { return (u16)CheckMenuItem(HM(0), (u16)a[1], (u16)a[2]); }
A(U_EnableMenuItem) { return (u16)EnableMenuItem(HM(0), (u16)a[1], (u16)a[2]); }
A(U_GetMenuState) { return (u16)GetMenuState(HM(0), (u16)a[1], (u16)a[2]); }
A(U_GetMenuString) { return a[2] ? GetMenuStringA(HM(0), (u16)a[1], PTR(2), (s16)a[3], (u16)a[4]) : 0; }
A(U_GetMenuItemCount) { return (u16)GetMenuItemCount(HM(0)); }
A(U_GetMenuItemID) { return (u16)GetMenuItemID(HM(0), (s16)a[1]); }
A(U_TrackPopupMenu)
{
    RECT r;
    return TrackPopupMenu(HM(0), (u16)a[1], (s16)a[2], (s16)a[3], 0, W(5), rp(a[6], &r));
}
A(U_HiliteMenuItem) { return HiliteMenuItem(W(0), HM(1), (u16)a[2], (u16)a[3]); }
A(U_IsMenu) { return IsMenu(HM(0)); }
A(U_EndMenu) { EndMenu(); return 0; }
A(U_SetMenuItemBitmaps)
{
    return SetMenuItemBitmaps(HM(0), (u16)a[1], (u16)a[2], (HBITMAP)H32((u16)a[3]), (HBITMAP)H32((u16)a[4]));
}
A(U_GetMenuCheckMarkDimensions) { return GetMenuCheckMarkDimensions(); }

/* ------------------------------------------------------------------ dialogs */
static u32 dlg_named(u16 hinst, SEGPTR name, u16 owner, SEGPTR proc, u32 param, bool modal)
{
    char b[64];
    struct module16 *m = mod_of_inst(hinst);
    if (!m)
        m = task_module;
    const u8 *t = res_data(m, RES_INT(5), res_name16(name, b, sizeof b), NULL);
    if (!t) {
        w16_log("WIN16: dialog template not found");
        return modal ? 0xFFFF : 0;
    }
    HWND h = NULL;
    int r = dlg_box(m->hinstance, t, HWND32(owner), proc, param, modal, &h);
    return modal ? (u16)r : HWND16(h);
}
A(U_DialogBox) { return dlg_named((u16)a[0], a[1], (u16)a[2], a[3], 0, true); }
A(U_DialogBoxParam) { return dlg_named((u16)a[0], a[1], (u16)a[2], a[3], a[4], true); }
A(U_CreateDialog) { return dlg_named((u16)a[0], a[1], (u16)a[2], a[3], 0, false); }
A(U_CreateDialogParam) { return dlg_named((u16)a[0], a[1], (u16)a[2], a[3], a[4], false); }
A(U_DialogBoxIndirect)
{
    const u8 *t = sel_lin((u16)a[1] | 1);
    return t ? (u16)dlg_box((u16)a[0], t, W(2), a[3], 0, true, NULL) : 0xFFFF;
}
A(U_DialogBoxIndirectParam)
{
    const u8 *t = sel_lin((u16)a[1] | 1);
    return t ? (u16)dlg_box((u16)a[0], t, W(2), a[3], a[4], true, NULL) : 0xFFFF;
}
A(U_CreateDialogIndirect)
{
    HWND h = NULL;
    if (a[1])
        dlg_box((u16)a[0], PTR(1), W(2), a[3], 0, false, &h);
    return HWND16(h);
}
A(U_CreateDialogIndirectParam)
{
    HWND h = NULL;
    if (a[1])
        dlg_box((u16)a[0], PTR(1), W(2), a[3], a[4], false, &h);
    return HWND16(h);
}
A(U_EndDialog) { return EndDialog(W(0), (s16)a[1]); }
A(U_IsDialogMessage)
{
    MSG m;
    if (!a[1])
        return 0;
    recall(PTR(1), &m);
    return IsDialogMessageA(W(0), &m);
}
A(U_GetDlgItem) { return HWND16(GetDlgItem(W(0), (s16)a[1])); }
A(U_SetDlgItemText) { return SetDlgItemTextA(W(0), (s16)a[1], STR(2)); }
A(U_GetDlgItemText) { return a[2] ? GetDlgItemTextA(W(0), (s16)a[1], PTR(2), (s16)a[3]) : 0; }
A(U_SetDlgItemInt) { return SetDlgItemInt(W(0), (s16)a[1], (u16)a[3] ? (UINT)(s32)(s16)a[2] : (u16)a[2], (u16)a[3]); }
A(U_GetDlgItemInt)
{
    BOOL ok = FALSE;
    UINT v = GetDlgItemInt(W(0), (s16)a[1], &ok, (u16)a[3]);
    if (a[2])
        *(s16 *)PTR(2) = (s16)ok;
    return (u16)v;
}
A(U_CheckDlgButton) { return CheckDlgButton(W(0), (s16)a[1], (u16)a[2]); }
A(U_IsDlgButtonChecked) { return IsDlgButtonChecked(W(0), (s16)a[1]); }
A(U_CheckRadioButton) { return CheckRadioButton(W(0), (s16)a[1], (s16)a[2], (s16)a[3]); }
A(U_SendDlgItemMessage)
{
    HWND h = GetDlgItem(W(0), (s16)a[1]);
    return h ? (u32)send16(h, (u16)a[2], (u16)a[3], a[4], 0) : 0;
}
A(U_MapDialogRect)
{
    RECT r;
    RECT16 *r16 = PTR(1);
    if (!r16)
        return 0;
    rect16to32(r16, &r);
    MapDialogRect(W(0), &r);
    rect32to16(&r, r16);
    return 1;
}
A(U_GetDialogBaseUnits) { return GetDialogBaseUnits(); }
A(U_GetNextDlgTabItem) { return HWND16(GetNextDlgTabItem(W(0), W(1), (u16)a[2])); }
A(U_GetNextDlgGroupItem) { return HWND16(GetNextDlgGroupItem(W(0), W(1), (u16)a[2])); }
A(U_DlgDirList) { return DlgDirListA(W(0), PTR(1), (s16)a[2], (s16)a[3], (u16)a[4]); }
A(U_DlgDirSelect) { return DlgDirSelectExA(W(0), PTR(1), 128, (s16)a[2]); }
A(U_DlgDirListComboBox) { return DlgDirListComboBoxA(W(0), PTR(1), (s16)a[2], (s16)a[3], (u16)a[4]); }
A(U_DlgDirSelectComboBox) { return DlgDirSelectComboBoxExA(W(0), PTR(1), 128, (s16)a[2]); }

A(U_MessageBox)
{
    return (u16)w16_messagebox(W(0), STR(1), a[2] ? STR(2) : "Error", (u16)a[3]);
}
A(U_MessageBeep) { return MessageBeep((u16)a[0]); }

/* ------------------------------------------------------------------ clipboard */
A(U_OpenClipboard) { return OpenClipboard(W(0)); }
A(U_CloseClipboard) { return CloseClipboard(); }
A(U_EmptyClipboard) { return EmptyClipboard(); }
A(U_SetClipboardData)
{
    u16 fmt = (u16)a[0], h = (u16)a[1];
    HANDLE h32 = NULL;
    if (fmt == CF_BITMAP || fmt == CF_PALETTE)
        h32 = H32(h);
    else if (h) {
        struct gblock *b = gblock_of(h);
        if (b && b->mem) {
            HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, b->size);
            if (g) {
                memcpy(GlobalLock(g), b->mem, b->size);
                GlobalUnlock(g);
                h32 = g;
            }
        }
    }
    return SetClipboardData(fmt, h32) ? (h ? h : 1) : 0;
}
A(U_GetClipboardData)
{
    u16 fmt = (u16)a[0];
    HANDLE h = GetClipboardData(fmt);
    if (!h)
        return 0;
    if (fmt == CF_BITMAP || fmt == CF_PALETTE)
        return H16(h);
    SIZE_T n = GlobalSize(h);
    void *p = GlobalLock(h);
    if (!p)
        return 0;
    u16 g = GlobalAlloc16(GM_MOVEABLE | GM_DDESHARE, n, task.hinst);
    if (g)
        memcpy(sel_lin(g | 1), p, n);
    GlobalUnlock(h);
    return g;
}
A(U_IsClipboardFormatAvailable) { return IsClipboardFormatAvailable((u16)a[0]); }
A(U_CountClipboardFormats) { return CountClipboardFormats(); }
A(U_EnumClipboardFormats) { return EnumClipboardFormats((u16)a[0]); }
A(U_RegisterClipboardFormat) { return RegisterClipboardFormatA(STR(0)); }
A(U_GetClipboardFormatName) { return a[1] ? GetClipboardFormatNameA((u16)a[0], PTR(1), (s16)a[2]) : 0; }
A(U_GetClipboardOwner) { return HWND16(GetClipboardOwner()); }
A(U_SetClipboardViewer) { return HWND16(SetClipboardViewer(W(0))); }
A(U_GetClipboardViewer) { return HWND16(GetClipboardViewer()); }
A(U_ChangeClipboardChain) { return ChangeClipboardChain(W(0), W(1)); }

/* ------------------------------------------------------------------ hooks */
struct hook16 { int id; SEGPTR proc; HHOOK h; };
static struct hook16 hooks[32];

A(U_SetWindowsHookEx)
{
    s16 id = (s16)a[0];
    HOOKPROC p = (HOOKPROC)thunk32_for(a[1], CB_HOOK);
    HHOOK h = NULL;
    if (id == WH_KEYBOARD || id == WH_CBT || id == WH_SHELL)
        h = SetWindowsHookExA(id, p, NULL, GetCurrentThreadId());
    for (int i = 0; i < 32; i++)
        if (!hooks[i].proc) {
            hooks[i].id = id;
            hooks[i].proc = a[1];
            hooks[i].h = h;
            return h ? (u32)h : 0x48000000u | (i + 1);
        }
    return 0;
}
A(U_SetWindowsHook)
{
    u32 ha[2] = { a[0], a[1] };
    struct ctx16 dummy = *c;
    U_SetWindowsHookEx(&dummy, ha);
    return 0;
}
static struct hook16 *hook_of(u32 v)
{
    for (int i = 0; i < 32; i++)
        if (hooks[i].proc && ((u32)hooks[i].h == v || (0x48000000u | (i + 1)) == v))
            return &hooks[i];
    return NULL;
}
A(U_UnhookWindowsHookEx)
{
    struct hook16 *h = hook_of(a[0]);
    if (!h)
        return 0;
    if (h->h)
        UnhookWindowsHookEx(h->h);
    memset(h, 0, sizeof *h);
    return 1;
}
A(U_UnhookWindowsHook)
{
    for (int i = 0; i < 32; i++)
        if (hooks[i].proc == a[1] && hooks[i].id == (s16)a[0]) {
            if (hooks[i].h)
                UnhookWindowsHookEx(hooks[i].h);
            memset(&hooks[i], 0, sizeof hooks[i]);
            return 1;
        }
    return 0;
}
A(U_CallNextHookEx)
{
    struct hook16 *h = hook_of(a[0]);
    if (!h || !h->h)
        return 0;
    return CallNextHookEx(h->h, (s16)a[1], (u16)a[2], a[3]);
}
A(U_DefHookProc) { return 0; }

/* ------------------------------------------------------------------ strings */
A(U_wsprintf)
{
    /* cdecl: (lpOut, lpFmt, ...) */
    u8 *ap = c->args;
    char *out = MapSL(*(u32 *)ap);
    const char *fmt = MapSL(*(u32 *)(ap + 4));
    if (!out)
        return 0;
    return w16_sprintf16(out, 1024, fmt, ap + 8, false);
}
A(U_wvsprintf)
{
    char *out = PTR(0);
    if (!out)
        return 0;
    const u8 *args = MapSL(a[2]);
    static const u8 zero[64];
    return w16_sprintf16(out, 1024, STR(1), args ? args : zero, true);
}
A(U_lstrcmp) { return (u32)(s32)lstrcmpA(STR(0) ? STR(0) : "", STR(1) ? STR(1) : ""); }
A(U_lstrcmpi) { return (u32)(s32)lstrcmpiA(STR(0) ? STR(0) : "", STR(1) ? STR(1) : ""); }
A(U_AnsiUpper)
{
    if (!SELOF(a[0]))
        return (u32)(u8)(u32)CharUpperA((LPSTR)(u32)(u8)a[0]);
    char *s = MapSL(a[0]);
    if (s)
        CharUpperA(s);
    return a[0];
}
A(U_AnsiLower)
{
    if (!SELOF(a[0]))
        return (u32)(u8)(u32)CharLowerA((LPSTR)(u32)(u8)a[0]);
    char *s = MapSL(a[0]);
    if (s)
        CharLowerA(s);
    return a[0];
}
A(U_AnsiUpperBuff) { return a[0] ? CharUpperBuffA(PTR(0), (u16)a[1] ? (u16)a[1] : 65536) : 0; }
A(U_AnsiLowerBuff) { return a[0] ? CharLowerBuffA(PTR(0), (u16)a[1] ? (u16)a[1] : 65536) : 0; }
A(U_AnsiNext)
{
    const char *s = MapSL(a[0]);
    if (!s || !*s)
        return a[0];
    return a[0] + 1;
}
A(U_AnsiPrev)
{
    if (OFFOF(a[1]) <= OFFOF(a[0]))
        return a[0];
    return a[1] - 1;
}
A(U_IsCharAlpha) { return IsCharAlphaA((char)a[0]); }
A(U_IsCharAlphaNumeric) { return IsCharAlphaNumericA((char)a[0]); }
A(U_IsCharUpper) { return IsCharUpperA((char)a[0]); }
A(U_IsCharLower) { return IsCharLowerA((char)a[0]); }

/* ------------------------------------------------------------------ misc */
A(U_InitApp)
{
    static bool done;
    if (!done) {
        done = true;
        host_window_init();
    }
    return 1;
}
A(U_ExitWindows) { return 0; }
A(U_GetFreeSystemResources) { return 88; }
A(U_WinHelp) { w16_log("WIN16: WinHelp(%s) not available", STR(1) ? STR(1) : ""); return 0; }
A(U_SystemParametersInfo)
{
    u16 act = (u16)a[0];
    switch (act) {
    case SPI_GETWORKAREA: {
        RECT r;
        SystemParametersInfoA(act, 0, &r, 0);
        if (a[2])
            rect32to16(&r, PTR(2));
        return 1;
    }
    case SPI_GETBEEP:
    case SPI_GETSCREENSAVEACTIVE:
    case SPI_GETICONTITLEWRAP:
    case SPI_GETMENUDROPALIGNMENT:
    case SPI_GETFASTTASKSWITCH:
    case SPI_GETDRAGFULLWINDOWS: {
        BOOL v = FALSE;
        SystemParametersInfoA(act, 0, &v, 0);
        if (a[2])
            *(s16 *)PTR(2) = (s16)v;
        return 1;
    }
    case SPI_GETBORDER:
    case SPI_GETKEYBOARDSPEED:
    case SPI_GETSCREENSAVETIMEOUT:
    case SPI_GETKEYBOARDDELAY:
    case SPI_GETGRIDGRANULARITY: {
        int v = 0;
        SystemParametersInfoA(act, 0, &v, 0);
        if (a[2])
            *(s16 *)PTR(2) = (s16)v;
        return 1;
    }
    }
    return 0;
}
A(U_GetDesktopHwnd) { return HWND16(GetDesktopWindow()); }
A(U_keybd_event) { return 0; }

u32 gdi_select_palette(struct ctx16 *c, u32 *a);
u32 gdi_realize_palette(struct ctx16 *c, u32 *a);

static const struct api16 user_apis[] = {
    { 1, "MessageBox", "wppw", U_MessageBox },
    { 2, "OldExitWindows", "", U_ExitWindows, AF_NOLOG },
    { 5, "InitApp", "w", U_InitApp },
    { 6, "PostQuitMessage", "s", U_PostQuitMessage },
    { 7, "ExitWindows", "lw", U_ExitWindows },
    { 10, "SetTimer", "wwwP", U_SetTimer },
    { 11, "SetSystemTimer", "wwwP", U_SetTimer },
    { 12, "KillTimer", "ww", U_KillTimer },
    { 13, "GetTickCount", "", U_GetTickCount },
    { 14, "GetTimerResolution", "", U_GetTimerResolution },
    { 15, "GetCurrentTime", "", U_GetTickCount },
    { 16, "ClipCursor", "p", U_ClipCursor },
    { 17, "GetCursorPos", "p", U_GetCursorPos },
    { 18, "SetCapture", "w", U_SetCapture },
    { 19, "ReleaseCapture", "", U_ReleaseCapture },
    { 20, "SetDoubleClickTime", "w", U_SetDoubleClickTime },
    { 21, "GetDoubleClickTime", "", U_GetDoubleClickTime },
    { 22, "SetFocus", "w", U_SetFocus },
    { 23, "GetFocus", "", U_GetFocus },
    { 24, "RemoveProp", "wP", U_RemoveProp },
    { 25, "GetProp", "wP", U_GetProp },
    { 26, "SetProp", "wPw", U_SetProp },
    { 27, "EnumProps", "wP", U_EnumProps },
    { 28, "ClientToScreen", "wp", U_ClientToScreen },
    { 29, "ScreenToClient", "wp", U_ScreenToClient },
    { 30, "WindowFromPoint", "l", U_WindowFromPoint },
    { 31, "IsIconic", "w", U_IsIconic },
    { 32, "GetWindowRect", "wp", U_GetWindowRect },
    { 33, "GetClientRect", "wp", U_GetClientRect },
    { 34, "EnableWindow", "ww", U_EnableWindow },
    { 35, "IsWindowEnabled", "w", U_IsWindowEnabled },
    { 36, "GetWindowText", "wps", U_GetWindowText },
    { 37, "SetWindowText", "wp", U_SetWindowText },
    { 38, "GetWindowTextLength", "w", U_GetWindowTextLength },
    { 39, "BeginPaint", "wp", U_BeginPaint },
    { 40, "EndPaint", "wp", U_EndPaint },
    { 41, "CreateWindow", "PPlsssswwwP", U_CreateWindow },
    { 42, "ShowWindow", "ws", U_ShowWindow },
    { 43, "CloseWindow", "w", U_CloseWindow },
    { 44, "OpenIcon", "w", U_OpenIcon },
    { 45, "BringWindowToTop", "w", U_BringWindowToTop },
    { 46, "GetParent", "w", U_GetParent },
    { 47, "IsWindow", "w", U_IsWindow },
    { 48, "IsChild", "ww", U_IsChild },
    { 49, "IsWindowVisible", "w", U_IsWindowVisible },
    { 50, "FindWindow", "PP", U_FindWindow },
    { 52, "AnyPopup", "", U_AnyPopup },
    { 53, "DestroyWindow", "w", U_DestroyWindow },
    { 54, "EnumWindows", "Pl", U_EnumWindows },
    { 55, "EnumChildWindows", "wPl", U_EnumChildWindows },
    { 56, "MoveWindow", "wssssw", U_MoveWindow },
    { 57, "RegisterClass", "p", U_RegisterClass },
    { 58, "GetClassName", "wps", U_GetClassName },
    { 59, "SetActiveWindow", "w", U_SetActiveWindow },
    { 60, "GetActiveWindow", "", U_GetActiveWindow },
    { 61, "ScrollWindow", "wsspp", U_ScrollWindow },
    { 62, "SetScrollPos", "wssw", U_SetScrollPos },
    { 63, "GetScrollPos", "ws", U_GetScrollPos },
    { 64, "SetScrollRange", "wsssw", U_SetScrollRange },
    { 65, "GetScrollRange", "wspp", U_GetScrollRange },
    { 66, "GetDC", "w", U_GetDC },
    { 67, "GetWindowDC", "w", U_GetWindowDC },
    { 68, "ReleaseDC", "ww", U_ReleaseDC },
    { 69, "SetCursor", "w", U_SetCursor },
    { 70, "SetCursorPos", "ss", U_SetCursorPos },
    { 71, "ShowCursor", "w", U_ShowCursor },
    { 72, "SetRect", "pssss", U_SetRect },
    { 73, "SetRectEmpty", "p", U_SetRectEmpty },
    { 74, "CopyRect", "pp", U_CopyRect },
    { 75, "IsRectEmpty", "p", U_IsRectEmpty },
    { 76, "PtInRect", "pl", U_PtInRect },
    { 77, "OffsetRect", "pss", U_OffsetRect },
    { 78, "InflateRect", "pss", U_InflateRect },
    { 79, "IntersectRect", "ppp", U_IntersectRect },
    { 80, "UnionRect", "ppp", U_UnionRect },
    { 81, "FillRect", "wpw", U_FillRect },
    { 82, "InvertRect", "wp", U_InvertRect },
    { 83, "FrameRect", "wpw", U_FrameRect },
    { 84, "DrawIcon", "wssw", U_DrawIcon },
    { 85, "DrawText", "wpspw", U_DrawText },
    { 87, "DialogBox", "wPwP", U_DialogBox },
    { 88, "EndDialog", "ws", U_EndDialog },
    { 89, "CreateDialog", "wPwP", U_CreateDialog },
    { 90, "IsDialogMessage", "wp", U_IsDialogMessage },
    { 91, "GetDlgItem", "ws", U_GetDlgItem },
    { 92, "SetDlgItemText", "wsp", U_SetDlgItemText },
    { 93, "GetDlgItemText", "wsps", U_GetDlgItemText },
    { 94, "SetDlgItemInt", "wsww", U_SetDlgItemInt },
    { 95, "GetDlgItemInt", "wspw", U_GetDlgItemInt },
    { 96, "CheckRadioButton", "wsss", U_CheckRadioButton },
    { 97, "CheckDlgButton", "wsw", U_CheckDlgButton },
    { 98, "IsDlgButtonChecked", "ws", U_IsDlgButtonChecked },
    { 99, "DlgDirSelect", "wps", U_DlgDirSelect },
    { 100, "DlgDirList", "wpssw", U_DlgDirList },
    { 101, "SendDlgItemMessage", "wswwl", U_SendDlgItemMessage },
    { 102, "AdjustWindowRect", "plw", U_AdjustWindowRect },
    { 103, "MapDialogRect", "wp", U_MapDialogRect },
    { 104, "MessageBeep", "w", U_MessageBeep },
    { 105, "FlashWindow", "ww", U_FlashWindow },
    { 106, "GetKeyState", "s", U_GetKeyState },
    { 107, "DefWindowProc", "wwwl", U_DefWindowProc },
    { 108, "GetMessage", "pwww", U_GetMessage },
    { 109, "PeekMessage", "pwwww", U_PeekMessage },
    { 110, "PostMessage", "wwwl", U_PostMessage },
    { 111, "SendMessage", "wwwl", U_SendMessage },
    { 112, "WaitMessage", "", U_WaitMessage },
    { 113, "TranslateMessage", "p", U_TranslateMessage },
    { 114, "DispatchMessage", "p", U_DispatchMessage },
    { 115, "ReplyMessage", "l", U_ReplyMessage },
    { 116, "PostAppMessage", "wwwl", U_PostAppMessage },
    { 118, "RegisterWindowMessage", "p", U_RegisterWindowMessage },
    { 119, "GetMessagePos", "", U_GetMessagePos },
    { 120, "GetMessageTime", "", U_GetMessageTime },
    { 121, "SetWindowsHook", "sP", U_SetWindowsHook },
    { 122, "CallWindowProc", "Pwwwl", U_CallWindowProc },
    { 123, "CallMsgFilter", "ps", NULL },
    { 124, "UpdateWindow", "w", U_UpdateWindow },
    { 125, "InvalidateRect", "wpw", U_InvalidateRect },
    { 126, "InvalidateRgn", "www", U_InvalidateRgn },
    { 127, "ValidateRect", "wp", U_ValidateRect },
    { 128, "ValidateRgn", "ww", U_ValidateRgn },
    { 129, "GetClassWord", "ws", U_GetClassWord },
    { 130, "SetClassWord", "wsw", U_SetClassWord },
    { 131, "GetClassLong", "ws", U_GetClassLong },
    { 132, "SetClassLong", "wsl", U_SetClassLong },
    { 133, "GetWindowWord", "ws", U_GetWindowWord },
    { 134, "SetWindowWord", "wsw", U_SetWindowWord },
    { 135, "GetWindowLong", "ws", U_GetWindowLong },
    { 136, "SetWindowLong", "wsl", U_SetWindowLong },
    { 137, "OpenClipboard", "w", U_OpenClipboard },
    { 138, "CloseClipboard", "", U_CloseClipboard },
    { 139, "EmptyClipboard", "", U_EmptyClipboard },
    { 140, "GetClipboardOwner", "", U_GetClipboardOwner },
    { 141, "SetClipboardData", "ww", U_SetClipboardData },
    { 142, "GetClipboardData", "w", U_GetClipboardData },
    { 143, "CountClipboardFormats", "", U_CountClipboardFormats },
    { 144, "EnumClipboardFormats", "w", U_EnumClipboardFormats },
    { 145, "RegisterClipboardFormat", "p", U_RegisterClipboardFormat },
    { 146, "GetClipboardFormatName", "wps", U_GetClipboardFormatName },
    { 147, "SetClipboardViewer", "w", U_SetClipboardViewer },
    { 148, "GetClipboardViewer", "", U_GetClipboardViewer },
    { 149, "ChangeClipboardChain", "ww", U_ChangeClipboardChain },
    { 150, "LoadMenu", "wP", U_LoadMenu },
    { 151, "CreateMenu", "", U_CreateMenu },
    { 152, "DestroyMenu", "w", U_DestroyMenu },
    { 153, "ChangeMenu", "wwPww", U_ChangeMenu },
    { 154, "CheckMenuItem", "www", U_CheckMenuItem },
    { 155, "EnableMenuItem", "www", U_EnableMenuItem },
    { 156, "GetSystemMenu", "ww", U_GetSystemMenu },
    { 157, "GetMenu", "w", U_GetMenu },
    { 158, "SetMenu", "ww", U_SetMenu },
    { 159, "GetSubMenu", "ws", U_GetSubMenu },
    { 160, "DrawMenuBar", "w", U_DrawMenuBar },
    { 161, "GetMenuString", "wwpsw", U_GetMenuString },
    { 162, "HiliteMenuItem", "wwww", U_HiliteMenuItem },
    { 163, "CreateCaret", "wwss", U_CreateCaret },
    { 164, "DestroyCaret", "", U_DestroyCaret },
    { 165, "SetCaretPos", "ss", U_SetCaretPos },
    { 166, "HideCaret", "w", U_HideCaret },
    { 167, "ShowCaret", "w", U_ShowCaret },
    { 168, "SetCaretBlinkTime", "w", U_SetCaretBlinkTime },
    { 169, "GetCaretBlinkTime", "", U_GetCaretBlinkTime },
    { 170, "ArrangeIconicWindows", "w", U_ArrangeIconicWindows },
    { 171, "WinHelp", "wpwl", U_WinHelp },
    { 173, "LoadCursor", "wP", U_LoadCursor },
    { 174, "LoadIcon", "wP", U_LoadIcon },
    { 175, "LoadBitmap", "wP", U_LoadBitmap },
    { 176, "LoadString", "wwps", U_LoadString },
    { 177, "LoadAccelerators", "wP", U_LoadAccelerators },
    { 178, "TranslateAccelerator", "wwp", U_TranslateAccelerator },
    { 179, "GetSystemMetrics", "s", U_GetSystemMetrics },
    { 180, "GetSysColor", "s", U_GetSysColor },
    { 181, "SetSysColors", "spp", U_SetSysColors },
    { 182, "KillSystemTimer", "ww", U_KillTimer },
    { 183, "GetCaretPos", "p", U_GetCaretPos },
    { 185, "GrayString", "wwPlsssss", U_GrayString },
    { 186, "SwapMouseButton", "w", U_SwapMouseButton },
    { 187, "EndMenu", "", U_EndMenu },
    { 188, "SetSysModalWindow", "w", U_GetActiveWindow },
    { 189, "GetSysModalWindow", "", U_GetActiveWindow, AF_NOLOG },
    { 190, "GetUpdateRect", "wpw", U_GetUpdateRect },
    { 191, "ChildWindowFromPoint", "wl", U_ChildWindowFromPoint },
    { 192, "InSendMessage", "", U_InSendMessage },
    { 193, "IsClipboardFormatAvailable", "w", U_IsClipboardFormatAvailable },
    { 194, "DlgDirSelectComboBox", "wps", U_DlgDirSelectComboBox },
    { 195, "DlgDirListComboBox", "wpssw", U_DlgDirListComboBox },
    { 196, "TabbedTextOut", "wsspssps", U_TabbedTextOut },
    { 197, "GetTabbedTextExtent", "wpssp", U_GetTabbedTextExtent },
    { 218, "DialogBoxIndirect", "wwwP", U_DialogBoxIndirect },
    { 219, "CreateDialogIndirect", "wpwP", U_CreateDialogIndirect },
    { 220, "LoadMenuIndirect", "p", U_LoadMenuIndirect },
    { 221, "ScrollDC", "wssppwp", U_ScrollDC },
    { 222, "GetKeyboardState", "p", U_GetKeyboardState },
    { 223, "SetKeyboardState", "p", U_SetKeyboardState },
    { 224, "GetWindowTask", "w", U_GetWindowTask },
    { 225, "EnumTaskWindows", "wPl", U_EnumTaskWindows },
    { 226, "LockInput", "wws", NULL, AF_NOLOG },
    { 227, "GetNextDlgGroupItem", "www", U_GetNextDlgGroupItem },
    { 228, "GetNextDlgTabItem", "www", U_GetNextDlgTabItem },
    { 229, "GetTopWindow", "w", U_GetTopWindow },
    { 230, "GetNextWindow", "ww", U_GetNextWindow },
    { 232, "SetWindowPos", "wwssssw", U_SetWindowPos },
    { 233, "SetParent", "ww", U_SetParent },
    { 234, "UnhookWindowsHook", "sP", U_UnhookWindowsHook },
    { 235, "DefHookProc", "swlP", U_DefHookProc },
    { 236, "GetCapture", "", U_GetCapture },
    { 237, "GetUpdateRgn", "www", U_GetUpdateRgn },
    { 238, "ExcludeUpdateRgn", "ww", U_ExcludeUpdateRgn },
    { 239, "DialogBoxParam", "wPwPl", U_DialogBoxParam },
    { 240, "DialogBoxIndirectParam", "wwwPl", U_DialogBoxIndirectParam },
    { 241, "CreateDialogParam", "wPwPl", U_CreateDialogParam },
    { 242, "CreateDialogIndirectParam", "wpwPl", U_CreateDialogIndirectParam },
    { 243, "GetDialogBaseUnits", "", U_GetDialogBaseUnits },
    { 244, "EqualRect", "pp", U_EqualRect },
    { 247, "GetCursor", "", U_GetCursor },
    { 248, "GetOpenClipboardWindow", "", U_GetClipboardOwner },
    { 249, "GetAsyncKeyState", "s", U_GetAsyncKeyState },
    { 250, "GetMenuState", "www", U_GetMenuState },
    { 258, "MapWindowPoints", "wwpw", U_MapWindowPoints },
    { 262, "GetWindow", "ww", U_GetWindow },
    { 263, "GetMenuItemCount", "w", U_GetMenuItemCount },
    { 264, "GetMenuItemID", "ws", U_GetMenuItemID },
    { 265, "ShowOwnedPopups", "ww", U_ShowOwnedPopups },
    { 266, "SetMessageQueue", "s", U_SetMessageQueue },
    { 267, "ShowScrollBar", "www", U_ShowScrollBar },
    { 272, "IsZoomed", "w", U_IsZoomed },
    { 277, "GetDlgCtrlID", "w", U_GetDlgCtrlID },
    { 278, "GetDesktopHwnd", "", U_GetDesktopHwnd },
    { 281, "GetSysColorBrush", "s", U_GetSysColorBrush },
    /* windows.h has SelectPalette and RealizePalette in USER, not GDI */
    { 282, "SelectPalette", "www", gdi_select_palette },
    { 283, "RealizePalette", "w", gdi_realize_palette },
    { 284, "GetFreeSystemResources", "w", U_GetFreeSystemResources },
    { 286, "GetDesktopWindow", "", U_GetDesktopWindow },
    { 287, "GetLastActivePopup", "w", U_GetLastActivePopup },
    { 288, "GetMessageExtraInfo", "", U_GetMessageExtraInfo },
    { 289, "keybd_event", "", U_keybd_event, AF_REGS },
    { 290, "RedrawWindow", "wpww", U_RedrawWindow },
    { 291, "SetWindowsHookEx", "sPww", U_SetWindowsHookEx },
    { 292, "UnhookWindowsHookEx", "l", U_UnhookWindowsHookEx },
    { 293, "CallNextHookEx", "lswl", U_CallNextHookEx },
    { 294, "LockWindowUpdate", "w", U_LockWindowUpdate },
    { 299, "mouse_event", "", U_keybd_event, AF_REGS },
    { 308, "DefDlgProc", "wwwl", U_DefDlgProc },
    { 309, "GetClipCursor", "p", U_GetClipCursor },
    { 319, "ScrollWindowEx", "wssppwpw", U_ScrollWindowEx },
    { 334, "GetQueueStatus", "w", U_GetQueueStatus },
    { 335, "GetInputState", "", U_GetInputState },
    { 358, "IsMenu", "w", U_IsMenu },
    { 359, "GetDCEx", "wwl", U_GetDCEx },
    { 368, "CopyIcon", "ww", U_CopyIcon },
    { 370, "GetWindowPlacement", "wp", U_GetWindowPlacement },
    { 371, "SetWindowPlacement", "wp", U_SetWindowPlacement },
    { 373, "SubtractRect", "ppp", U_SubtractRect },
    { 397, "RegisterClassEx", "p", U_RegisterClassEx },
    { 403, "UnregisterClass", "Pw", U_UnregisterClass },
    { 404, "GetClassInfo", "wPp", U_GetClassInfo },
    { 410, "InsertMenu", "wwwwP", U_InsertMenu },
    { 411, "AppendMenu", "wwwP", U_AppendMenu },
    { 412, "RemoveMenu", "www", U_RemoveMenu },
    { 413, "DeleteMenu", "www", U_DeleteMenu },
    { 414, "ModifyMenu", "wwwwP", U_ModifyMenu },
    { 415, "CreatePopupMenu", "", U_CreatePopupMenu },
    { 416, "TrackPopupMenu", "wwssswp", U_TrackPopupMenu },
    { 417, "GetMenuCheckMarkDimensions", "", U_GetMenuCheckMarkDimensions },
    { 418, "SetMenuItemBitmaps", "wwwww", U_SetMenuItemBitmaps },
    { 420, "_wsprintf", "", U_wsprintf, AF_CDECL },
    { 421, "wvsprintf", "ppP", U_wvsprintf },
    { 430, "lstrcmp", "pp", U_lstrcmp },
    { 431, "AnsiUpper", "P", U_AnsiUpper },
    { 432, "AnsiLower", "P", U_AnsiLower },
    { 433, "IsCharAlpha", "w", U_IsCharAlpha },
    { 434, "IsCharAlphaNumeric", "w", U_IsCharAlphaNumeric },
    { 435, "IsCharUpper", "w", U_IsCharUpper },
    { 436, "IsCharLower", "w", U_IsCharLower },
    { 437, "AnsiUpperBuff", "pw", U_AnsiUpperBuff },
    { 438, "AnsiLowerBuff", "pw", U_AnsiLowerBuff },
    { 452, "CreateWindowEx", "lPPlsssswwwP", U_CreateWindowEx },
    { 454, "AdjustWindowRectEx", "plwl", U_AdjustWindowRectEx },
    { 457, "DestroyIcon", "w", U_DestroyIcon },
    { 458, "DestroyCursor", "w", U_DestroyIcon },
    { 466, "DrawFocusRect", "wp", U_DrawFocusRect },
    { 471, "lstrcmpi", "pp", U_lstrcmpi },
    { 472, "AnsiNext", "P", U_AnsiNext },
    { 473, "AnsiPrev", "PP", U_AnsiPrev },
    { 482, "EnableScrollBar", "www", U_EnableScrollBar },
    { 483, "SystemParametersInfo", "wwpw", U_SystemParametersInfo },
};

const struct api16 *user_table(int *n)
{
    *n = sizeof user_apis / sizeof user_apis[0];
    return user_apis;
}
