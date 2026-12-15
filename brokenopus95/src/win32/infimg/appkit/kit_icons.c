/* Application kit: small (16) and large (32) type icons drawn with GDI. */
#include "kit.h"

static void box(HDC dc, int x0, int y0, int x1, int y1, COLORREF fill, COLORREF line)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, line);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    Rectangle(dc, x0, y0, x1, y1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

static void poly(HDC dc, const POINT *pt, int n, COLORREF fill, COLORREF line)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, line);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    Polygon(dc, pt, n);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

static void line(HDC dc, int x0, int y0, int x1, int y1, COLORREF c)
{
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ op = SelectObject(dc, p);
    MoveToEx(dc, x0, y0, NULL);
    LineTo(dc, x1, y1);
    SelectObject(dc, op);
    DeleteObject(p);
}

#define S(v) ((v) * sz / 16)

static void page(HDC dc, int x, int y, int sz)
{
    /* a sheet with a folded corner */
    POINT p[5] = { { x + S(3), y + S(1) }, { x + S(10), y + S(1) }, { x + S(13), y + S(4) },
                   { x + S(13), y + S(15) }, { x + S(3), y + S(15) } };
    poly(dc, p, 5, RGB(255, 255, 255), RGB(0, 0, 0));
    line(dc, x + S(10), y + S(1), x + S(10), y + S(4), RGB(0, 0, 0));
    line(dc, x + S(10), y + S(4), x + S(13), y + S(4), RGB(0, 0, 0));
}

static void folder(HDC dc, int x, int y, int sz, BOOL open)
{
    COLORREF yl = RGB(255, 223, 96), dk = RGB(128, 96, 0);
    POINT tab[4] = { { x + S(1), y + S(4) }, { x + S(2), y + S(2) }, { x + S(6), y + S(2) }, { x + S(7), y + S(4) } };
    poly(dc, tab, 4, yl, dk);
    box(dc, x + S(1), y + S(4), x + S(15), y + S(14), yl, dk);
    if (open) {
        POINT f[4] = { { x + S(3), y + S(7) }, { x + S(16) - 1, y + S(7) }, { x + S(14), y + S(14) - 1 },
                       { x + S(1), y + S(14) - 1 } };
        poly(dc, f, 4, RGB(255, 240, 160), dk);
    } else
        line(dc, x + S(2), y + S(5), x + S(14), y + S(5), RGB(255, 255, 200));
}


void kit_draw_icon(HDC dc, int x, int y, int sz, int kind)
{
    if (sz != 16 && sz != 32)
        sz = 16;
    switch (kind) {
    case KI_FOLDER:
    case KI_KEY:
        folder(dc, x, y, sz, FALSE);
        break;
    case KI_FOLDER_OPEN:
        folder(dc, x, y, sz, TRUE);
        break;
    case KI_TEXT:
    case KI_LOG:
    case KI_REG:
    case KI_SYSFILE:
    case KI_FILE: {
        page(dc, x, y, sz);
        if (kind != KI_FILE) {
            COLORREF c = kind == KI_REG ? RGB(0, 0, 160) : kind == KI_LOG ? RGB(0, 128, 0)
                       : kind == KI_SYSFILE ? RGB(128, 128, 128) : RGB(0, 0, 0);
            for (int k = 6; k <= 13; k += 2)
                line(dc, x + S(5), y + S(k), x + S(11), y + S(k), c);
        }
        if (kind == KI_SYSFILE) {
            box(dc, x + S(6), y + S(8), x + S(11), y + S(13), RGB(192, 192, 192), RGB(64, 64, 64));
        }
        break;
    }
    case KI_IMAGE: {
        page(dc, x, y, sz);
        box(dc, x + S(4), y + S(6), x + S(12), y + S(13), RGB(128, 200, 255), RGB(0, 0, 128));
        POINT m[3] = { { x + S(4), y + S(13) - 1 }, { x + S(7), y + S(8) }, { x + S(10), y + S(13) - 1 } };
        poly(dc, m, 3, RGB(0, 128, 0), RGB(0, 96, 0));
        box(dc, x + S(9), y + S(7), x + S(11), y + S(9), RGB(255, 255, 0), RGB(200, 160, 0));
        break;
    }
    case KI_PROGRAM: {
        box(dc, x + S(1), y + S(2), x + S(15), y + S(14), RGB(255, 255, 255), RGB(0, 0, 0));
        RECT t = { x + S(1) + 1, y + S(2) + 1, x + S(15) - 1, y + S(5) };
        kit_fill(dc, &t, RGB(0, 0, 128));
        break;
    }
    case KI_DRIVE:
    case KI_CDROM: {
        box(dc, x + S(1), y + S(6), x + S(15), y + S(12), RGB(192, 192, 192), RGB(0, 0, 0));
        line(dc, x + S(2), y + S(7), x + S(14), y + S(7), RGB(255, 255, 255));
        RECT led = { x + S(12), y + S(9), x + S(13) + 1, y + S(10) + 1 };
        kit_fill(dc, &led, kind == KI_CDROM ? RGB(255, 200, 0) : RGB(0, 200, 0));
        if (kind == KI_CDROM) {
            HBRUSH b = CreateSolidBrush(RGB(220, 220, 255));
            HGDIOBJ ob = SelectObject(dc, b);
            Ellipse(dc, x + S(2), y, x + S(9), y + S(7));
            SelectObject(dc, ob);
            DeleteObject(b);
        }
        break;
    }
    case KI_FLOPPY: {
        /* a 3.5" drive with a diskette half way in */
        box(dc, x + S(1), y + S(8), x + S(15), y + S(14), RGB(192, 192, 192), RGB(0, 0, 0));
        line(dc, x + S(2), y + S(9), x + S(14), y + S(9), RGB(255, 255, 255));
        line(dc, x + S(4), y + S(11), x + S(12), y + S(11), RGB(0, 0, 0));
        box(dc, x + S(4), y + S(2), x + S(12), y + S(11), RGB(32, 32, 160), RGB(0, 0, 64));
        box(dc, x + S(6), y + S(2), x + S(10), y + S(5), RGB(200, 200, 200), RGB(64, 64, 64));
        RECT led = { x + S(13), y + S(12), x + S(14) + 1, y + S(13) };
        kit_fill(dc, &led, RGB(0, 200, 0));
        break;
    }
    case KI_COMPUTER: {
        box(dc, x + S(2), y + S(1), x + S(14), y + S(10), RGB(192, 192, 192), RGB(0, 0, 0));
        RECT scr = { x + S(3), y + S(2), x + S(13), y + S(9) };
        kit_fill(dc, &scr, RGB(0, 128, 128));
        box(dc, x + S(1), y + S(11), x + S(15), y + S(15), RGB(192, 192, 192), RGB(0, 0, 0));
        break;
    }
    case KI_DEVICE: {
        box(dc, x + S(2), y + S(4), x + S(14), y + S(12), RGB(0, 128, 0), RGB(0, 64, 0));
        for (int k = 3; k <= 12; k += 3) {
            line(dc, x + S(k), y + S(2), x + S(k), y + S(4), RGB(160, 160, 160));
            line(dc, x + S(k), y + S(12), x + S(k), y + S(14), RGB(160, 160, 160));
        }
        box(dc, x + S(5), y + S(6), x + S(11), y + S(10), RGB(32, 32, 32), RGB(0, 0, 0));
        break;
    }
    case KI_CONTROL: {
        box(dc, x + S(1), y + S(1), x + S(15), y + S(15), RGB(192, 192, 192), RGB(0, 0, 0));
        for (int k = 0; k < 3; k++) {
            line(dc, x + S(4 + k * 4), y + S(3), x + S(4 + k * 4), y + S(13), RGB(64, 64, 64));
            box(dc, x + S(3 + k * 4), y + S(4 + k * 3), x + S(6 + k * 4), y + S(6 + k * 3), RGB(0, 0, 160),
                RGB(0, 0, 0));
        }
        break;
    }
    case KI_VALUE_STR: {
        box(dc, x + S(1), y + S(3), x + S(15), y + S(13), RGB(255, 255, 255), RGB(128, 0, 0));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(192, 0, 0));
        RECT r = { x + S(1), y + S(3), x + S(15), y + S(13) };
        DrawTextA(dc, "ab", 2, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    case KI_VALUE_BIN: {
        box(dc, x + S(1), y + S(3), x + S(15), y + S(13), RGB(255, 255, 255), RGB(0, 0, 128));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0, 0, 192));
        RECT r = { x + S(1), y + S(3), x + S(15), y + S(13) };
        DrawTextA(dc, "01", 2, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    default:
        page(dc, x, y, sz);
        break;
    }
}
