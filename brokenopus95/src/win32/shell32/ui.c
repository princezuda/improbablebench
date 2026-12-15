/* Shared pieces of SHELL32's own windows: the dialog font, a modal loop,
 * centring, and the Infinity 95 mark. */
#include "sh.h"

double ui_sin(double x)
{
    double r;
    __asm__("fsin" : "=t"(r) : "0"(x));
    return r;
}
double ui_cos(double x)
{
    double r;
    __asm__("fcos" : "=t"(r) : "0"(x));
    return r;
}

HFONT ui_font(void)
{
    static HFONT f;
    if (!f) {
        NONCLIENTMETRICSA ncm;
        memset(&ncm, 0, sizeof ncm);
        ncm.cbSize = sizeof ncm;
        if (SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
            f = CreateFontIndirectA(&ncm.lfMessageFont);
        if (!f)
            f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    }
    return f;
}

void ui_center(HWND w, HWND owner)
{
    RECT r, o;
    GetWindowRect(w, &r);
    if (!owner || !IsWindowVisible(owner) || IsIconic(owner) || !GetWindowRect(owner, &o))
        SetRect(&o, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    int x = o.left + ((o.right - o.left) - (r.right - r.left)) / 2;
    int y = o.top + ((o.bottom - o.top) - (r.bottom - r.top)) / 2;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    SetWindowPos(w, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* run a modal loop for dlg until *done; the owner is disabled meanwhile */
BOOL ui_modal_loop(HWND dlg, HWND owner, volatile BOOL *done)
{
    BOOL owner_enabled = owner && IsWindowEnabled(owner);
    if (owner_enabled)
        EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOWNORMAL);
    SetForegroundWindow(dlg);
    UpdateWindow(dlg);
    MSG m;
    while (!*done && IsWindow(dlg)) {
        BOOL r = GetMessageA(&m, NULL, 0, 0);
        if (r <= 0) {
            if (!r)
                PostQuitMessage((int)m.wParam);
            break;
        }
        if (m.message == WM_KEYDOWN && (m.hwnd == dlg || IsChild(dlg, m.hwnd))) {
            if (m.wParam == VK_ESCAPE) {
                SendMessageA(dlg, WM_COMMAND, IDCANCEL, 0);
                continue;
            }
            if (m.wParam == VK_RETURN) {
                char cls[32] = "";
                GetClassNameA(m.hwnd, cls, sizeof cls);
                if (StrCmpIA(cls, "Button") || !(GetWindowLongA(m.hwnd, GWL_STYLE) & BS_DEFPUSHBUTTON)) {
                    SendMessageA(dlg, WM_COMMAND, IDOK, 0);
                    continue;
                }
            }
        }
        if (IsDialogMessageA(dlg, &m))
            continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    if (owner_enabled) {
        EnableWindow(owner, TRUE);
        SetActiveWindow(owner);
    }
    return *done;
}

/* the lemniscate, a thick ribbon shaded from blue to gold */
void ui_draw_infinity(HDC dc, int x, int y, int w, int h)
{
    const int N = 96;
    int cx = x + w / 2, cy = y + h / 2;
    int thick = h / 5 < 2 ? 2 : h / 5;
    double a = (w - thick - 2) / 2.0;
    double ys = (h - thick - 2) / 2.0 / (a * 0.3536);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < N; i++) {
            double t0 = 6.283185307179586 * i / N, t1 = 6.283185307179586 * (i + 1) / N;
            double s0 = ui_sin(t0), c0 = ui_cos(t0), s1 = ui_sin(t1), c1 = ui_cos(t1);
            double d0 = 1 + s0 * s0, d1 = 1 + s1 * s1;
            int x0 = cx + (int)(a * c0 / d0), y0 = cy + (int)(a * s0 * c0 / d0 * ys);
            int x1 = cx + (int)(a * c1 / d1), y1 = cy + (int)(a * s1 * c1 / d1 * ys);
            COLORREF col;
            if (pass == 0)
                col = RGB(0, 0, 64);
            else {
                /* blue on the left loop into gold on the right */
                double k = (c0 + 1) / 2;
                col = RGB((int)(40 + 215 * k), (int)(90 + 110 * k), (int)(230 - 200 * k));
            }
            HPEN pen = CreatePen(PS_SOLID, pass == 0 ? thick + 2 : thick, col);
            HGDIOBJ old = SelectObject(dc, pen);
            MoveToEx(dc, x0, y0, NULL);
            LineTo(dc, x1, y1);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }
}
