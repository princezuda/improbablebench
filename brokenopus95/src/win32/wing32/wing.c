/* WING32.DLL: WinG on top of GDI32. WinG DCs are memory DCs, WinG bitmaps
 * are DIB sections (top-down 8 bpp recommended) whose bits the application
 * draws into directly; WinGBitBlt/WinGStretchBlt copy them to the screen.
 * 8 bit sources are converted to 32 bpp here through the DIB colour table
 * (one table lookup per pixel) and handed to GDI as a 32 bpp DIB, which the
 * screen takes with a plain row copy. */
#include <windows.h>
#include "sys.h"

typedef enum { WING_DISPERSED_4x4, WING_DISPERSED_8x8, WING_CLUSTERED_4x4 } WING_DITHER_TYPE;

static CRITICAL_SECTION stage_cs;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        InitializeCriticalSection(&stage_cs);
    return TRUE;
}

HDC WINAPI WinGCreateDC(void)
{
    HDC dc = CreateCompatibleDC(NULL);
    if (dc)
        SetStretchBltMode(dc, COLORONCOLOR);
    return dc;
}

/* the fastest format is 8 bpp, top-down (biHeight = -1 says "top-down") */
BOOL WINAPI WinGRecommendDIBFormat(BITMAPINFO *bi)
{
    if (!bi)
        return FALSE;
    memset(&bi->bmiHeader, 0, sizeof bi->bmiHeader);
    bi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi->bmiHeader.biWidth = 1;
    bi->bmiHeader.biHeight = -1;
    bi->bmiHeader.biPlanes = 1;
    bi->bmiHeader.biBitCount = 8;
    bi->bmiHeader.biCompression = BI_RGB;
    return TRUE;
}

HBITMAP WINAPI WinGCreateBitmap(HDC dc, const BITMAPINFO *bi, void **bits)
{
    void *p = NULL;
    if (!bi)
        return NULL;
    HBITMAP b = CreateDIBSection(dc, bi, DIB_RGB_COLORS, &p, NULL, 0);
    if (bits)
        *bits = b ? p : NULL;
    return b;
}

void *WINAPI WinGGetDIBPointer(HBITMAP b, BITMAPINFO *bi)
{
    DIBSECTION ds;
    if (!b || GetObjectA(b, sizeof ds, &ds) != sizeof ds)
        return NULL;
    if (bi)
        bi->bmiHeader = ds.dsBmih;     /* negative height: top-down, as created */
    return ds.dsBm.bmBits;
}

UINT WINAPI WinGSetDIBColorTable(HDC dc, UINT start, UINT n, const RGBQUAD *c)
{
    return SetDIBColorTable(dc, start, n, c);
}

UINT WINAPI WinGGetDIBColorTable(HDC dc, UINT start, UINT n, RGBQUAD *c)
{
    return GetDIBColorTable(dc, start, n, c);
}

/* the WinG halftone palette: the 20 static colours and a 6x6x6 cube */
static void halftone_entries(PALETTEENTRY *e)
{
    static const u32 lo[10] = { 0x000000, 0x800000, 0x008000, 0x808000, 0x000080,
                                0x800080, 0x008080, 0xC0C0C0, 0xC0DCC0, 0xA6CAF0 };
    static const u32 hi[10] = { 0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000, 0x00FF00,
                                0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
    for (int i = 0; i < 256; i++) {
        u32 c;
        if (i < 10)
            c = lo[i];
        else if (i >= 246)
            c = hi[i - 246];
        else if (i < 226) {
            int k = i - 10;             /* red varies slowest */
            c = ((k / 36) * 51) << 16 | (((k / 6) % 6) * 51) << 8 | (k % 6) * 51;
        } else {
            int g = 8 + (i - 226) * 12;
            c = g << 16 | g << 8 | g;
        }
        e[i].peRed = c >> 16;
        e[i].peGreen = (c >> 8) & 0xFF;
        e[i].peBlue = c & 0xFF;
        e[i].peFlags = 0;
    }
}

HPALETTE WINAPI WinGCreateHalftonePalette(void)
{
    struct {
        WORD ver, n;
        PALETTEENTRY e[256];
    } lp;
    lp.ver = 0x300;
    lp.n = 256;
    halftone_entries(lp.e);
    /* an identity palette when realised: the cube keeps its own entries even
     * where a colour repeats a static one (pure red, white...) */
    for (int i = 10; i < 246; i++)
        lp.e[i].peFlags = PC_NOCOLLAPSE;
    return CreatePalette((LOGPALETTE *)&lp);
}

/* an ordered-dither brush over the halftone cube */
HBRUSH WINAPI WinGCreateHalftoneBrush(HDC dc, COLORREF c, WING_DITHER_TYPE type)
{
    static const BYTE bayer8[8][8] = {
        { 0, 32, 8, 40, 2, 34, 10, 42 },  { 48, 16, 56, 24, 50, 18, 58, 26 }, { 12, 44, 4, 36, 14, 46, 6, 38 },
        { 60, 28, 52, 20, 62, 30, 54, 22 }, { 3, 35, 11, 43, 1, 33, 9, 41 },  { 51, 19, 59, 27, 49, 17, 57, 25 },
        { 15, 47, 7, 39, 13, 45, 5, 37 },  { 63, 31, 55, 23, 61, 29, 53, 21 },
    };
    static const BYTE cluster4[4][4] = { { 12, 5, 6, 13 }, { 4, 0, 1, 7 }, { 11, 3, 2, 8 }, { 15, 10, 9, 14 } };
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD pal[256];
        BYTE bits[8 * 8];
    } pk;
    memset(&pk, 0, sizeof pk);
    pk.h.biSize = sizeof pk.h;
    pk.h.biWidth = 8;
    pk.h.biHeight = 8;
    pk.h.biPlanes = 1;
    pk.h.biBitCount = 8;
    pk.h.biCompression = BI_RGB;
    pk.h.biClrUsed = 256;
    PALETTEENTRY e[256];
    halftone_entries(e);
    for (int i = 0; i < 256; i++) {
        pk.pal[i].rgbRed = e[i].peRed;
        pk.pal[i].rgbGreen = e[i].peGreen;
        pk.pal[i].rgbBlue = e[i].peBlue;
    }
    int comp[3] = { GetRValue(c), GetGValue(c), GetBValue(c) };
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            int t;                      /* threshold 0..63 */
            if (type == WING_DISPERSED_8x8)
                t = bayer8[y][x];
            else if (type == WING_CLUSTERED_4x4)
                t = cluster4[y & 3][x & 3] * 4 + 2;
            else
                t = bayer8[(y & 3) * 2][(x & 3) * 2];
            int lvl[3];
            for (int k = 0; k < 3; k++) {
                int v = comp[k] * 5;    /* 0..1275 in steps of 51 per cube level */
                int base = v / 255, frac = (v % 255) * 64 / 255;
                lvl[k] = base + (frac > t ? 1 : 0);
                if (lvl[k] > 5)
                    lvl[k] = 5;
            }
            pk.bits[(7 - y) * 8 + x] = 10 + lvl[0] * 36 + lvl[1] * 6 + lvl[2];
        }
    return CreateDIBPatternBrushPt(&pk, DIB_RGB_COLORS);
}

/* ------------------------------------------------------------------ blits */
static u32 *stage;
static int stage_px;

/* an 8 bpp DIB section selected into src: convert and draw it ourselves */
static BOOL fast_blit(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh)
{
    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0)
        return FALSE;
    /* a 256-colour screen takes the indices through GDI's palette mapping
     * (an identity palette is a straight copy there, and palette animation
     * needs the indices kept): this 32 bpp conversion is for true colour */
    if (GetDeviceCaps(dst, RASTERCAPS) & RC_PALETTE)
        return FALSE;
    HBITMAP hb = GetCurrentObject(src, OBJ_BITMAP);
    DIBSECTION ds;
    if (!hb || GetObjectA(hb, sizeof ds, &ds) != sizeof ds || ds.dsBm.bmBitsPixel != 8 || !ds.dsBm.bmBits)
        return FALSE;
    /* the source must be in plain device units */
    POINT o;
    GetViewportOrgEx(src, &o);
    if (o.x || o.y || GetMapMode(src) != MM_TEXT)
        return FALSE;
    GetWindowOrgEx(src, &o);
    if (o.x || o.y)
        return FALSE;
    int bw = ds.dsBm.bmWidth, bh = ds.dsBm.bmHeight;
    /* clip the source rectangle to the bitmap (unscaled blits only) */
    if (sw == w && sh == h) {
        if (sx < 0) { x -= sx; w += sx; sx = 0; }
        if (sy < 0) { y -= sy; h += sy; sy = 0; }
        if (sx + w > bw) w = bw - sx;
        if (sy + h > bh) h = bh - sy;
        sw = w;
        sh = h;
        if (w <= 0 || h <= 0)
            return TRUE;
    } else if (sx < 0 || sy < 0 || sx + sw > bw || sy + sh > bh)
        return FALSE;
    RGBQUAD q[256];
    int nq = GetDIBColorTable(src, 0, 256, q);
    u32 lut[256];
    for (int i = 0; i < 256; i++)
        lut[i] = i < nq ? (q[i].rgbRed << 16) | (q[i].rgbGreen << 8) | q[i].rgbBlue : 0;
    LONG pitch = ds.dsBm.bmWidthBytes;
    BOOL topdown = ds.dsBmih.biHeight < 0;
    const BYTE *bits = ds.dsBm.bmBits;
    EnterCriticalSection(&stage_cs);
    if (w * h > stage_px) {
        u32 *n = stage ? HeapReAlloc(GetProcessHeap(), 0, stage, w * h * 4) : HeapAlloc(GetProcessHeap(), 0, w * h * 4);
        if (!n) {
            LeaveCriticalSection(&stage_cs);
            return FALSE;
        }
        stage = n;
        stage_px = w * h;
    }
    int xs_stack[1024];
    int *xs = w <= 1024 ? xs_stack : HeapAlloc(GetProcessHeap(), 0, w * sizeof(int));
    if (!xs) {
        LeaveCriticalSection(&stage_cs);
        return FALSE;
    }
    for (int i = 0; i < w; i++)
        xs[i] = sx + (int)((long long)i * sw / w);
    for (int j = 0; j < h; j++) {
        int yy = sy + (int)((long long)j * sh / h);
        const BYTE *row = bits + (topdown ? yy : bh - 1 - yy) * pitch;
        u32 *out = stage + j * w;
        if (sw == w) {
            const BYTE *r = row + sx;
            for (int i = 0; i < w; i++)
                out[i] = lut[r[i]];
        } else {
            for (int i = 0; i < w; i++)
                out[i] = lut[row[xs[i]]];
        }
    }
    if (xs != xs_stack)
        HeapFree(GetProcessHeap(), 0, xs);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dst, x, y, w, h, 0, 0, 0, h, stage, &bi, DIB_RGB_COLORS);
    LeaveCriticalSection(&stage_cs);
    return TRUE;
}

BOOL WINAPI WinGBitBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy)
{
    if (fast_blit(dst, x, y, w, h, src, sx, sy, w, h))
        return TRUE;
    return BitBlt(dst, x, y, w, h, src, sx, sy, SRCCOPY);
}

BOOL WINAPI WinGStretchBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh)
{
    if (fast_blit(dst, x, y, w, h, src, sx, sy, sw, sh))
        return TRUE;
    int old = SetStretchBltMode(dst, COLORONCOLOR);
    BOOL r = StretchBlt(dst, x, y, w, h, src, sx, sy, sw, sh, SRCCOPY);
    SetStretchBltMode(dst, old);
    return r;
}
