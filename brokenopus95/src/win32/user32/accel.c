/* Keyboard accelerators: accelerator tables (RT_ACCELERATOR resources and
 * CreateAcceleratorTable) and TranslateAccelerator.
 *
 * Design
 *  - A table is one shared-heap block holding its ACCEL entries; HACCEL
 *    values are small handles into a shared table (HACCEL_BASE + index*4)
 *    validated on every use. Each table remembers its process, and
 *    menus_process_cleanup() (menu.c) calls accel_process_cleanup() when the
 *    process goes away.
 *  - Tables loaded from resources are cached per process by resource data,
 *    so LoadAccelerators hands back the same handle every time and
 *    DestroyAcceleratorTable on them is harmless, as on Windows.
 *  - TranslateAccelerator matches under the lock on a private copy of the
 *    matching entry, then works through the public menu API with the lock
 *    released: the command is looked up in the system menu (WM_SYSCOMMAND)
 *    and in the window menu (WM_COMMAND, HIWORD(wParam) = 1); unless the
 *    entry has FNOINVERT the owner first gets WM_INITMENU and
 *    WM_INITMENUPOPUP so it can update the item, and a greyed or disabled
 *    item then sends nothing (the key is still consumed). */
#include "user.h"

#define ACCEL_MAGIC 0x4C434341u /* 'ACCL' */
#define MAX_ACCTABS 1024
#define HACCEL_BASE 0xC000u

typedef struct ACCTAB {
    DWORD magic;
    DWORD pid;
    BOOL loaded;                /* from a resource (cached, never freed before the process ends) */
    HINSTANCE inst;
    const void *res;            /* resource data it came from */
    int n;
    ACCEL e[1];
} ACCTAB;

static ACCTAB *acc_tab[MAX_ACCTABS];
static int acc_next;

/* lock held */
static ACCTAB *acc_get(HACCEL h)
{
    u32 v = (u32)(UINT_PTR)h;
    if (v < HACCEL_BASE || (v & 3))
        return NULL;
    u32 i = (v - HACCEL_BASE) >> 2;
    if (i >= MAX_ACCTABS)
        return NULL;
    ACCTAB *t = acc_tab[i];
    return t && t->magic == ACCEL_MAGIC ? t : NULL;
}

/* a new table with room for n entries; lock held */
static HACCEL acc_new(int n, ACCTAB **out)
{
    if (n < 1)
        n = 1;
    ACCTAB *t = InfSharedZalloc(sizeof(ACCTAB) + (n - 1) * sizeof(ACCEL));
    if (!t) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    for (int k = 0; k < MAX_ACCTABS; k++) {
        int i = (acc_next + k) % MAX_ACCTABS;
        if (!acc_tab[i]) {
            acc_tab[i] = t;
            acc_next = i + 1;
            t->magic = ACCEL_MAGIC;
            t->pid = GetCurrentProcessId();
            *out = t;
            return (HACCEL)(UINT_PTR)(HACCEL_BASE + i * 4);
        }
    }
    InfSharedFree(t);
    user_log("USER: accelerator table full");
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

static void acc_free(int i)
{
    ACCTAB *t = acc_tab[i];
    acc_tab[i] = NULL;
    if (t) {
        t->magic = 0;
        InfSharedFree(t);
    }
}

void accel_process_cleanup(DWORD pid)
{
    LOCK();
    for (int i = 0; i < MAX_ACCTABS; i++)
        if (acc_tab[i] && acc_tab[i]->pid == pid)
            acc_free(i);
    UNLOCK();
}

/* a character key of a Unicode table, stored as its ANSI code */
static WORD key_from_wide(WORD k)
{
    if (k < 0x80)
        return k;
    WCHAR w = k;
    char a[4];
    if (WideCharToMultiByte(CP_ACP, 0, &w, 1, a, sizeof a, NULL, NULL) == 1)
        return (BYTE)a[0];
    return k;
}

static WORD key_to_wide(WORD k)
{
    if (k < 0x80)
        return k;
    char a = (char)k;
    WCHAR w = 0;
    if (MultiByteToWideChar(CP_ACP, 0, &a, 1, &w, 1) == 1)
        return w;
    return k;
}

/* ------------------------------------------------------------------ tables */
/* RT_ACCELERATOR resource: { WORD fFlags; WORD wAnsi; WORD wId; WORD pad; }, the last has 0x80 */
HACCEL WINAPI LoadAcceleratorsA(HINSTANCE inst, LPCSTR name)
{
    HRSRC r = FindResourceA(inst, name, (LPCSTR)RT_ACCELERATOR);
    if (!r)
        return NULL;
    HGLOBAL g = LoadResource(inst, r);
    const BYTE *p = g ? LockResource(g) : NULL;
    DWORD size = SizeofResource(inst, r);
    if (!p || size < 8) {
        SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND);
        return NULL;
    }
    int n = 0;
    while ((DWORD)(n + 1) * 8 <= size) {
        n++;
        if (p[(n - 1) * 8] & 0x80)
            break;
    }
    DWORD pid = GetCurrentProcessId();
    LOCK();
    for (int i = 0; i < MAX_ACCTABS; i++) {
        ACCTAB *t = acc_tab[i];
        if (t && t->loaded && t->pid == pid && t->res == p) {
            UNLOCK();
            return (HACCEL)(UINT_PTR)(HACCEL_BASE + i * 4);
        }
    }
    ACCTAB *t;
    HACCEL h = acc_new(n, &t);
    if (h) {
        t->loaded = TRUE;
        t->inst = inst;
        t->res = p;
        t->n = n;
        for (int i = 0; i < n; i++) {
            const BYTE *e = p + i * 8;
            t->e[i].fVirt = e[0] & 0x7F;
            t->e[i].key = *(const WORD *)(e + 2);
            t->e[i].cmd = *(const WORD *)(e + 4);
        }
    }
    UNLOCK();
    return h;
}

HACCEL WINAPI LoadAcceleratorsW(HINSTANCE inst, LPCWSTR name)
{
    if (is_intresource((LPCSTR)name))
        return LoadAcceleratorsA(inst, (LPCSTR)name);
    char a[256];
    user_w2a_buf(name, -1, a, sizeof a);
    return LoadAcceleratorsA(inst, a);
}

static HACCEL create_table(const ACCEL *e, int n, BOOL unicode)
{
    if (!e || n <= 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    LOCK();
    ACCTAB *t;
    HACCEL h = acc_new(n, &t);
    if (h) {
        t->n = n;
        for (int i = 0; i < n; i++) {
            t->e[i] = e[i];
            t->e[i].fVirt &= 0x7F;
            if (unicode && !(t->e[i].fVirt & FVIRTKEY))
                t->e[i].key = key_from_wide(t->e[i].key);
        }
    }
    UNLOCK();
    return h;
}

HACCEL WINAPI CreateAcceleratorTableA(LPACCEL e, int n) { return create_table(e, n, FALSE); }
HACCEL WINAPI CreateAcceleratorTableW(LPACCEL e, int n) { return create_table(e, n, TRUE); }

BOOL WINAPI DestroyAcceleratorTable(HACCEL h)
{
    LOCK();
    ACCTAB *t = acc_get(h);
    if (!t) {
        UNLOCK();
        SetLastError(ERROR_INVALID_ACCEL_HANDLE);
        return FALSE;
    }
    if (!t->loaded)
        acc_free((int)(((u32)(UINT_PTR)h - HACCEL_BASE) >> 2));
    UNLOCK();
    return TRUE;
}

static int copy_table(HACCEL h, LPACCEL dst, int n, BOOL unicode)
{
    LOCK();
    ACCTAB *t = acc_get(h);
    if (!t) {
        UNLOCK();
        SetLastError(ERROR_INVALID_ACCEL_HANDLE);
        return 0;
    }
    int r = t->n;
    if (dst) {
        r = imin(n, t->n);
        for (int i = 0; i < r; i++) {
            dst[i] = t->e[i];
            if (unicode && !(dst[i].fVirt & FVIRTKEY))
                dst[i].key = key_to_wide(dst[i].key);
        }
    }
    UNLOCK();
    return r;
}

int WINAPI CopyAcceleratorTableA(HACCEL h, LPACCEL dst, int n) { return copy_table(h, dst, n, FALSE); }
int WINAPI CopyAcceleratorTableW(HACCEL h, LPACCEL dst, int n) { return copy_table(h, dst, n, TRUE); }

/* ------------------------------------------------------------------ translation */
/* the menu directly holding command cmd (searching popups), and that menu's
 * position in its parent (-1 when it is the top menu itself) */
static HMENU container_of(HMENU m, UINT cmd, int *pos_in_parent, int depth)
{
    int n = GetMenuItemCount(m);
    for (int i = 0; i < n; i++) {
        HMENU s = GetSubMenu(m, i);
        if (s) {
            if (depth < 8) {
                int p = -1;
                HMENU r = container_of(s, cmd, &p, depth + 1);
                if (r) {
                    *pos_in_parent = r == s ? i : p;
                    return r;
                }
            }
        } else if (GetMenuItemID(m, i) == cmd)
            return m;
    }
    return NULL;
}

static BOOL accel_matches(const ACCEL *e, const MSG *msg, BOOL unicode)
{
    UINT m = msg->message;
    BOOL alt = (msg->lParam & 0x20000000) != 0;
    if (e->fVirt & FVIRTKEY) {
        if (m != WM_KEYDOWN && m != WM_SYSKEYDOWN)
            return FALSE;
        if (e->key != (WORD)(msg->wParam & 0xFF))
            return FALSE;
        BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
        if (!!(e->fVirt & FSHIFT) != shift || !!(e->fVirt & FCONTROL) != ctrl || !!(e->fVirt & FALT) != alt)
            return FALSE;
        return TRUE;
    }
    if (m != WM_CHAR && m != WM_SYSCHAR)
        return FALSE;
    WORD ch = (WORD)msg->wParam;
    if (unicode)
        ch = key_from_wide(ch);
    if (e->key != ch)
        return FALSE;
    return !!(e->fVirt & FALT) == alt;
}

static int translate(HWND hwnd, HACCEL h, LPMSG msg, BOOL unicode)
{
    if (!msg)
        return 0;
    UINT m = msg->message;
    if (m != WM_KEYDOWN && m != WM_SYSKEYDOWN && m != WM_CHAR && m != WM_SYSCHAR)
        return 0;
    ACCEL hit;
    BOOL found = FALSE;
    LOCK();
    ACCTAB *t = acc_get(h);
    if (!t) {
        UNLOCK();
        SetLastError(ERROR_INVALID_ACCEL_HANDLE);
        return 0;
    }
    for (int i = 0; i < t->n && !found; i++)
        if (accel_matches(&t->e[i], msg, unicode)) {
            hit = t->e[i];
            found = TRUE;
        }
    WND *w = found ? wnd_get(hwnd) : NULL;
    BOOL disabled = w && (w->style & WS_DISABLED);
    BOOL iconic = w && (w->style & WS_MINIMIZE);
    HMENU bar = w && !(w->style & WS_CHILD) && w->id && menu_is_valid((HMENU)w->id) ? (HMENU)w->id : NULL;
    UNLOCK();
    if (!found)
        return 0;
    if (!w) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return 0;
    }
    UINT cmd = hit.cmd;
    /* a disabled window or a mouse capture swallows the key without a command */
    if (disabled || GetCapture())
        return 1;
    HMENU sys = menu_system_for(hwnd);
    HMENU in = NULL;
    UINT state = (UINT)-1;
    UINT out = WM_COMMAND;
    if (sys && (state = GetMenuState(sys, cmd, MF_BYCOMMAND)) != (UINT)-1) {
        in = sys;
        out = WM_SYSCOMMAND;
    } else if (bar && (state = GetMenuState(bar, cmd, MF_BYCOMMAND)) != (UINT)-1)
        in = bar;
    if (in && !iconic && !(hit.fVirt & FNOINVERT)) {
        /* let the owner bring the item up to date first */
        SendMessageA(hwnd, WM_INITMENU, (WPARAM)(bar ? bar : in), 0);
        int pos = -1;
        HMENU holder = container_of(in, cmd, &pos, 0);
        if (in == sys)
            SendMessageA(hwnd, WM_INITMENUPOPUP, (WPARAM)sys, MAKELPARAM(0, TRUE));
        else if (holder && holder != in)
            SendMessageA(hwnd, WM_INITMENUPOPUP, (WPARAM)holder, MAKELPARAM(pos < 0 ? 0 : pos, FALSE));
        if (!IsWindow(hwnd))
            return 1;
        state = GetMenuState(in, cmd, MF_BYCOMMAND);
    }
    if (in && state != (UINT)-1 && (state & (MF_GRAYED | MF_DISABLED)))
        return 1;
    if (out == WM_SYSCOMMAND) {
        /* HIWORD(lParam) = -1 marks an accelerator; Move and Size get 0 so
         * they start as keyboard moves rather than drags from a bogus point */
        UINT sc = cmd & 0xFFF0;
        SendMessageA(hwnd, WM_SYSCOMMAND, cmd, (sc == SC_MOVE || sc == SC_SIZE) ? 0 : (LPARAM)0xFFFF0000u);
    }
    else
        SendMessageA(hwnd, WM_COMMAND, MAKEWPARAM(cmd, 1), 0);
    return 1;
}

int WINAPI TranslateAcceleratorA(HWND hwnd, HACCEL h, LPMSG msg) { return translate(hwnd, h, msg, FALSE); }
int WINAPI TranslateAcceleratorW(HWND hwnd, HACCEL h, LPMSG msg) { return translate(hwnd, h, msg, TRUE); }
