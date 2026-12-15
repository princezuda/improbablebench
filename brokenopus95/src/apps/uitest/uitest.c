/* Window-system self test: starts the system input thread like the shell
 * does, opens overlapping windows with controls, moves them around (so
 * exposure, bit copying and repainting are exercised) and logs what it saw.
 * Run by the kernel when C:\INFINITY\UITEST.CFG exists. */
#include <windows.h>

BOOL WINAPI InfUserStartSystem(HWND shell);

static int paints, sizes, timers;
static HWND main_wnd, second_wnd;

static void logf(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        if (h == main_wnd || !main_wnd) {
            CreateWindowExA(0, "Button", "&Push me", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 20, 60, 100, 26, h, (HMENU)1,
                            NULL, NULL);
            CreateWindowExA(0, "Button", "Check box", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 20, 96, 120, 20, h,
                            (HMENU)2, NULL, NULL);
            CreateWindowExA(0, "Button", "Radio", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 20, 120, 120, 20, h,
                            (HMENU)3, NULL, NULL);
            CreateWindowExA(0, "Static", "Static text: the quick brown fox jumps over the lazy dog.",
                            WS_CHILD | WS_VISIBLE, 150, 60, 200, 40, h, (HMENU)4, NULL, NULL);
            CreateWindowExA(0, "ScrollBar", "", WS_CHILD | WS_VISIBLE | SBS_HORZ, 20, 150, 200, 16, h, (HMENU)5, NULL,
                            NULL);
            CreateWindowExA(0, "Button", "Group", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 10, 40, 360, 140, h, (HMENU)6,
                            NULL, NULL);
            HWND lb = CreateWindowExA(WS_EX_CLIENTEDGE, "ListBox", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                      380, 40, 150, 120, h, (HMENU)7, NULL, NULL);
            for (int i = 0; i < 30; i++) {
                char t[32];
                wsprintfA(t, "List item %d", i + 1);
                SendMessageA(lb, LB_ADDSTRING, 0, (LPARAM)t);
            }
            SendMessageA(lb, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
            HWND cb = CreateWindowExA(0, "ComboBox", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST, 380, 170,
                                      150, 160, h, (HMENU)8, NULL, NULL);
            SendMessageA(cb, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
            const char *names[] = { "Apple", "Banana", "Cherry", "Grape", "Lemon", "Mango", "Orange", "Pear", "Plum" };
            for (int i = 0; i < 9; i++)
                SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)names[i]);
            SendMessageA(cb, CB_SETCURSEL, 2, 0);
            HWND ed = CreateWindowExA(WS_EX_CLIENTEDGE, "Edit", "Multi-line edit.\r\nType here; the text wraps and scrolls.",
                                      WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                      10, 190, 360, 80, h, (HMENU)9, NULL, NULL);
            SendMessageA(ed, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), 0);
            SendMessageA(ed, EM_LIMITTEXT, 0, 0);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paints++;
        RECT r;
        GetClientRect(h, &r);
        SetBkMode(dc, TRANSPARENT);
        TextOutA(dc, 10, 10, h == main_wnd ? "Infinity 95 window system test" : "Second window (overlapping)", h == main_wnd ? 30 : 27);
        if (h == second_wnd) {
            /* an 8-bit DIB stretched 2x through StretchDIBits (the games' path) */
            static struct { BITMAPINFOHEADER h; RGBQUAD pal[256]; } bi;
            static BYTE px[64 * 64];
            bi.h.biSize = sizeof bi.h;
            bi.h.biWidth = 64;
            bi.h.biHeight = -64;
            bi.h.biPlanes = 1;
            bi.h.biBitCount = 8;
            for (int i = 0; i < 256; i++) {
                bi.pal[i].rgbRed = (BYTE)i;
                bi.pal[i].rgbGreen = (BYTE)(255 - i);
                bi.pal[i].rgbBlue = (BYTE)((i * 4) & 255);
            }
            for (int y = 0; y < 64; y++)
                for (int x = 0; x < 64; x++)
                    px[y * 64 + x] = (BYTE)((x * 4) ^ (y * 2));
            StretchDIBits(dc, 10, 40, 128, 128, 0, 0, 64, 64, px, (BITMAPINFO *)&bi, DIB_RGB_COLORS, SRCCOPY);
        }
        HBRUSH b = CreateSolidBrush(h == main_wnd ? RGB(255, 200, 40) : RGB(40, 220, 255));
        HGDIOBJ o = SelectObject(dc, b);
        Ellipse(dc, r.right - 90, r.bottom - 70, r.right - 10, r.bottom - 10);
        SelectObject(dc, o);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        sizes++;
        return 0;
    case WM_TIMER:
        timers++;
        if (h == second_wnd) {
            /* drag the second window around over the first */
            RECT r;
            GetWindowRect(h, &r);
            int step = timers % 20;
            SetWindowPos(h, 0, 300 + step * 8, 400 + (step % 5) * 6, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_COMMAND:
        logf("uitest: WM_COMMAND id=%d code=%d", LOWORD(wp), HIWORD(wp));
        if (LOWORD(wp) == 1) {
            int r = MessageBoxA(h, "The push button was pressed.\nThis is a modal message box.", "UI test",
                                MB_YESNOCANCEL | MB_ICONQUESTION);
            logf("uitest: MessageBox returned %d", r);
        } else if (LOWORD(wp) == 101)
            WinExec("C:\\INFINITY\\PROMPT.EXE", SW_SHOWNORMAL);
        else if (LOWORD(wp) == 103)
            DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (h == main_wnd)
            PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "UITest";
    if (!RegisterClassA(&wc)) {
        logf("uitest: RegisterClass failed %u", GetLastError());
        return 1;
    }
    HMENU bar = CreateMenu(), file = CreatePopupMenu(), edit = CreatePopupMenu(), sub = CreatePopupMenu();
    AppendMenuA(file, MF_STRING, 101, "&New\tCtrl+N");
    AppendMenuA(file, MF_STRING, 102, "&Open...\tCtrl+O");
    AppendMenuA(file, MF_SEPARATOR, 0, NULL);
    AppendMenuA(sub, MF_STRING | MF_CHECKED, 111, "&Checked");
    AppendMenuA(sub, MF_STRING | MF_GRAYED, 112, "&Greyed");
    AppendMenuA(file, MF_POPUP, (UINT_PTR)sub, "&More");
    AppendMenuA(file, MF_SEPARATOR, 0, NULL);
    AppendMenuA(file, MF_STRING, 103, "E&xit");
    AppendMenuA(edit, MF_STRING, 201, "&Undo\tCtrl+Z");
    AppendMenuA(edit, MF_STRING, 202, "Cu&t\tCtrl+X");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)file, "&File");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)edit, "&Edit");
    AppendMenuA(bar, MF_STRING, 301, "&Help");
    main_wnd = CreateWindowExA(0, "UITest", "Infinity 95 - UI test", WS_OVERLAPPEDWINDOW, 40, 40, 560, 360, NULL,
                               bar, inst, NULL);
    logf("uitest: main window %p", main_wnd);
    InfUserStartSystem(main_wnd);
    ShowWindow(main_wnd, SW_SHOWNORMAL);
    UpdateWindow(main_wnd);
    second_wnd = CreateWindowExA(0, "UITest", "Second", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 400, 300, 200, NULL,
                                 NULL, inst, NULL);
    SetTimer(second_wnd, 1, 100, NULL);
    {
        /* a DIB section whose bits live in a file mapping */
        HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x20000, NULL);
        BYTE *view = MapViewOfFile(sec, FILE_MAP_WRITE, 0, 0, 0x20000);
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = 16;
        bi.bmiHeader.biHeight = -16;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void *bits = NULL;
        HBITMAP hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, sec, 0x10010);
        HDC mem = CreateCompatibleDC(NULL);
        HGDIOBJ o = SelectObject(mem, hb);
        SetPixel(mem, 1, 0, RGB(0x12, 0x34, 0x56));
        SelectObject(mem, o);
        DeleteDC(mem);
        DWORD seen = view ? *(DWORD *)(view + 0x10010 + 4) : 0;
        logf("uitest: DIB section in a file mapping: bits %s, pixel through the mapping %06x (%s)",
             bits ? "mapped" : "NULL", (unsigned)seen, seen == 0x123456 ? "ok" : "FAIL");
        DeleteObject(hb);
        UnmapViewOfFile(view);
        CloseHandle(sec);
    }
    {
        HMODULE d = LoadLibraryExA("C:\\INFINITY\\SYSTEM\\NETTEST.EXE", NULL, LOAD_LIBRARY_AS_DATAFILE);
        IMAGE_DOS_HEADER *dh = (IMAGE_DOS_HEADER *)d;
        BOOL ok = d && dh->e_magic == IMAGE_DOS_SIGNATURE && d != GetModuleHandleA("NETTEST.EXE");
        HMODULE again = LoadLibraryExA("C:\\INFINITY\\SYSTEM\\NETTEST.EXE", NULL, LOAD_LIBRARY_AS_DATAFILE);
        FreeLibrary(again);
        FreeLibrary(d);
        logf("uitest: LoadLibraryEx as a data file: %s (same handle twice: %s)", ok ? "ok" : "FAIL",
             again == d ? "yes" : "no");
    }
    DWORD start = GetTickCount();
    MSG m;
    BOOL reported = FALSE;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
        if (!reported && GetTickCount() - start > 4000) {
            reported = TRUE;
            RECT r;
            GetWindowRect(second_wnd, &r);
            logf("uitest: after 4s paints=%d sizes=%d timers=%d second at %d,%d fg=%p active=%p", paints, sizes, timers,
                 r.left, r.top, GetForegroundWindow(), GetActiveWindow());
            KillTimer(second_wnd, 1);
            logf("UITEST DONE");
        }
    }
    return 0;
}
