/* msctls_hotkey32 (a box showing and capturing a key combination such as
 * "Ctrl + Alt + F5") and SysAnimate32 (which declines every clip: ACM_OPEN
 * fails, so applications fall back to their static art). */
#include "cc.h"

typedef struct {
    WORD vk;
    WORD mods;              /* HOTKEYF_* */
    WORD invalid;           /* HKCOMB_* combinations to reject */
    WORD defmods;
    BYTE held;              /* modifiers currently down */
    HFONT font;
    BOOL focus;
} HOTKEY;

static void key_name(UINT vk, BOOL ext, char *buf, int n)
{
    LONG lp = (MapVirtualKeyA(vk, 0) << 16) | (ext ? (1 << 24) : 0);
    if (!GetKeyNameTextA(lp, buf, n) || !buf[0]) {
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
            buf[0] = (char)vk;
            buf[1] = 0;
        } else if (vk >= VK_F1 && vk <= VK_F24)
            wsprintfA(buf, "F%d", vk - VK_F1 + 1);
        else
            wsprintfA(buf, "0x%02X", vk);
    }
}

static void hotkey_text(HOTKEY *k, char *buf, int n)
{
    buf[0] = 0;
    WORD mods = k->vk ? k->mods : k->held;
    if (!k->vk && !mods) {
        lstrcpynA(buf, "None", n);
        return;
    }
    if (mods & HOTKEYF_CONTROL)
        lstrcatA(buf, "Ctrl + ");
    if (mods & HOTKEYF_SHIFT)
        lstrcatA(buf, "Shift + ");
    if (mods & HOTKEYF_ALT)
        lstrcatA(buf, "Alt + ");
    if (k->vk) {
        char name[64];
        key_name(k->vk, (mods & HOTKEYF_EXT) != 0, name, sizeof name);
        lstrcatA(buf, name);
    }
}

static WORD combo_of(WORD mods)
{
    BOOL c = (mods & HOTKEYF_CONTROL) != 0, s = (mods & HOTKEYF_SHIFT) != 0, a = (mods & HOTKEYF_ALT) != 0;
    if (!c && !s && !a)
        return HKCOMB_NONE;
    if (s && !c && !a)
        return HKCOMB_S;
    if (c && !s && !a)
        return HKCOMB_C;
    if (a && !c && !s)
        return HKCOMB_A;
    if (s && c && !a)
        return HKCOMB_SC;
    if (s && a && !c)
        return HKCOMB_SA;
    if (c && a && !s)
        return HKCOMB_CA;
    return HKCOMB_SCA;
}

static void hk_update(HWND h, HOTKEY *k)
{
    InvalidateRect(h, NULL, TRUE);
    if (k->focus) {
        HDC dc = GetDC(h);
        HGDIOBJ o = SelectObject(dc, k->font ? k->font : cc_gui_font());
        char text[128];
        hotkey_text(k, text, sizeof text);
        if (!k->vk && !k->held)
            text[0] = 0;
        SetCaretPos(2 + cc_text_width(dc, text), 2);
        SelectObject(dc, o);
        ReleaseDC(h, dc);
    }
    HWND p = GetParent(h);
    if (p)
        SendMessageA(p, WM_COMMAND, MAKEWPARAM(GetWindowLongA(h, GWL_ID), EN_CHANGE), (LPARAM)h);
}

static LRESULT CALLBACK hotkey_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    HOTKEY *k = CC_GETSTATE(h);
    if (!k && msg != WM_NCCREATE)
        return DefWindowProcA(h, msg, wp, lp);
    switch (msg) {
    case WM_NCCREATE:
        k = CC_ALLOC(sizeof *k);
        if (!k)
            return FALSE;
        CC_SETSTATE(h, k);
        break;
    case WM_NCDESTROY:
        CC_FREE(k);
        CC_SETSTATE(h, 0);
        break;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        cc_fill_sys((HDC)wp, &rc, (GetWindowLongA(h, GWL_STYLE) & WS_DISABLED) ? COLOR_3DFACE : COLOR_WINDOW);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HGDIOBJ o = SelectObject(dc, k->font ? k->font : cc_gui_font());
        char text[128];
        hotkey_text(k, text, sizeof text);
        RECT rc;
        GetClientRect(h, &rc);
        rc.left += 2;
        rc.top += 2;
        SetTextColor(dc, GetSysColor((GetWindowLongA(h, GWL_STYLE) & WS_DISABLED) ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
        SetBkMode(dc, TRANSPARENT);
        DrawTextA(dc, text, -1, &rc, DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, o);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETFOCUS:
        k->focus = TRUE;
        CreateCaret(h, NULL, 1, cc_font_height(h, k->font));
        ShowCaret(h);
        hk_update(h, k);
        return 0;
    case WM_KILLFOCUS:
        k->focus = FALSE;
        k->held = 0;
        DestroyCaret();
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_WANTALLKEYS;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        WORD mods = 0;
        if (GetKeyState(VK_CONTROL) < 0)
            mods |= HOTKEYF_CONTROL;
        if (GetKeyState(VK_SHIFT) < 0)
            mods |= HOTKEYF_SHIFT;
        if (GetKeyState(VK_MENU) < 0)
            mods |= HOTKEYF_ALT;
        if (wp == VK_CONTROL || wp == VK_SHIFT || wp == VK_MENU) {
            k->held = (BYTE)mods;
            k->vk = 0;
            hk_update(h, k);
            return 0;
        }
        if ((wp == VK_TAB || wp == VK_BACK || wp == VK_DELETE || wp == VK_SPACE) && !mods) {
            if (wp == VK_TAB)
                break;
            k->vk = 0;
            k->mods = 0;
            hk_update(h, k);
            return 0;
        }
        if (k->invalid & combo_of(mods))
            mods = k->defmods;
        if (lp & (1 << 24))
            mods |= HOTKEYF_EXT;
        k->vk = (WORD)wp;
        k->mods = mods;
        hk_update(h, k);
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (!k->vk) {
            k->held = 0;
            if (GetKeyState(VK_CONTROL) < 0)
                k->held |= HOTKEYF_CONTROL;
            if (GetKeyState(VK_SHIFT) < 0)
                k->held |= HOTKEYF_SHIFT;
            if (GetKeyState(VK_MENU) < 0)
                k->held |= HOTKEYF_ALT;
            hk_update(h, k);
        }
        return 0;
    case WM_CHAR:
    case WM_SYSCHAR:
        return 0;
    case WM_SETFONT:
        k->font = (HFONT)wp;
        if (LOWORD(lp))
            InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT:
        return (LRESULT)k->font;
    case HKM_SETHOTKEY:
        k->vk = LOBYTE(LOWORD(wp));
        k->mods = HIBYTE(LOWORD(wp));
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case HKM_GETHOTKEY:
        return MAKEWORD(k->vk, k->mods);
    case HKM_SETRULES:
        k->invalid = (WORD)wp;
        k->defmods = LOWORD(lp);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void hotkey_register(void) { cc_register(HOTKEY_CLASSA, hotkey_proc, CS_DBLCLKS, LoadCursorA(NULL, (LPCSTR)IDC_IBEAM), NULL, 0); }

/* ------------------------------------------------------------------ SysAnimate32 */
static LRESULT CALLBACK animate_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case ACM_OPENA:
    case ACM_OPENW:
        /* no clip is ever opened; closing (NULL) succeeds */
        InvalidateRect(h, NULL, TRUE);
        return lp == 0;
    case ACM_PLAY:
    case ACM_STOP:
        return FALSE;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        HWND p = GetParent(h);
        HBRUSH b = p ? (HBRUSH)SendMessageA(p, WM_CTLCOLORSTATIC, wp, (LPARAM)h) : NULL;
        FillRect((HDC)wp, &rc, b ? b : GetSysColorBrush(COLOR_3DFACE));
        return 1;
    }
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

void animate_register(void) { cc_register(ANIMATE_CLASSA, animate_proc, CS_DBLCLKS, NULL, NULL, 0); }
