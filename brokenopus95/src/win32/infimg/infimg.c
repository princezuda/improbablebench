/* INFIMG.DLL: image loading and saving for Infinity 95.
 *
 *   HBITMAP WINAPI InfImageLoadA(LPCSTR path, int *width, int *height)
 *       PNG, JPEG (baseline and progressive), WebP (lossy with alpha,
 *       lossless), BMP and GIF (first frame). Returns a top-down 32-bpp DIB
 *       section, pixels B,G,R,A with straight alpha, or NULL (GetLastError).
 *   HBITMAP WINAPI InfImageLoadMemA(const void *data, DWORD size, int *w, int *h)
 *       the same from memory.
 *   BOOL WINAPI InfImageSaveBmpA(HBITMAP bm, LPCSTR path)
 *       24-bit BMP, or 32-bit (V4 header, alpha mask) when the image has
 *       transparency.
 *   BOOL WINAPI InfImageSavePngA(HBITMAP bm, LPCSTR path)
 *       8-bit RGB or RGBA PNG.
 *
 * The decoders live in ii_*.c and are unit tested on the build host
 * (test/run_tests.py). */
#include <windows.h>
#include "ii.h"
#include "infimg.h"

static HANDLE heap;

void *ii_alloc(size_t n) { return HeapAlloc(heap, HEAP_ZERO_MEMORY, n ? n : 1); }
void *ii_realloc(void *p, size_t n) { return p ? HeapReAlloc(heap, 0, p, n ? n : 1) : HeapAlloc(heap, 0, n ? n : 1); }
void ii_free(void *p) { if (p) HeapFree(heap, 0, p); }
void *ii_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *ii_memset(void *d, int c, size_t n) { return memset(d, c, n); }

void ii_trace(const char *m)
{
    char b[300];
    lstrcpynA(b, "INFIMG: ", sizeof b);
    lstrcpynA(b + 8, m, sizeof b - 8);
    OutputDebugStringA(b);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        heap = GetProcessHeap();
    return TRUE;
}

static DWORD err_to_win32(int e)
{
    switch (e) {
    case II_ENOMEM: return ERROR_NOT_ENOUGH_MEMORY;
    case II_ETOOBIG: return ERROR_NOT_ENOUGH_MEMORY;
    case II_EUNSUPPORTED: return ERROR_NOT_SUPPORTED;
    case II_EFORMAT: return ERROR_BAD_FORMAT;
    default: return ERROR_INVALID_DATA;
    }
}

static HBITMAP image_to_dib(const ii_image *im)
{
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = im->w;
    bi.bmiHeader.biHeight = -im->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP hb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hb || !bits) {
        if (hb)
            DeleteObject(hb);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    memcpy(bits, im->px, (size_t)im->w * im->h * 4);
    return hb;
}

HBITMAP WINAPI InfImageLoadMemA(const void *data, DWORD size, int *width, int *height)
{
    ii_image im;
    if (width) *width = 0;
    if (height) *height = 0;
    if (!data || !size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    int e = ii_decode_any((const ii_u8 *)data, size, &im);
    if (e) {
        char m[96];
        wsprintfA(m, "INFIMG: decode failed (code %d)", e);
        OutputDebugStringA(m);
        SetLastError(err_to_win32(e));
        return NULL;
    }
    HBITMAP hb = image_to_dib(&im);
    if (hb) {
        if (width) *width = im.w;
        if (height) *height = im.h;
    }
    ii_image_free(&im);
    return hb;
}

HBITMAP WINAPI InfImageLoadA(LPCSTR path, int *width, int *height)
{
    if (width) *width = 0;
    if (height) *height = 0;
    if (!path) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD hi = 0, size = GetFileSize(f, &hi);
    if (hi || size > 256u * 1024 * 1024 || size == INVALID_FILE_SIZE) {
        CloseHandle(f);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    ii_u8 *buf = (ii_u8 *)HeapAlloc(heap, 0, size + 1);
    if (!buf) {
        CloseHandle(f);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    DWORD got = 0, total = 0;
    while (total < size && ReadFile(f, buf + total, size - total, &got, NULL) && got)
        total += got;
    CloseHandle(f);
    HBITMAP hb = InfImageLoadMemA(buf, total, width, height);
    HeapFree(heap, 0, buf);
    if (!hb) {
        char m[340];
        wsprintfA(m, "INFIMG: cannot load %s (error %u)", path, GetLastError());
        OutputDebugStringA(m);
    }
    return hb;
}

/* read any bitmap into a 32-bit image; 32-bit DIB sections keep their alpha */
static int bitmap_to_image(HBITMAP bm, ii_image *im)
{
    DIBSECTION ds;
    memset(&ds, 0, sizeof ds);
    im->px = 0;
    int r = GetObjectA(bm, sizeof ds, &ds);
    if (!r)
        return II_EFORMAT;
    int w = ds.dsBm.bmWidth, h = ds.dsBm.bmHeight;
    if (ii_image_new(im, w, h))
        return II_ENOMEM;
    if (r >= (int)sizeof(DIBSECTION) && ds.dsBm.bmBits && ds.dsBm.bmBitsPixel == 32 &&
        (ds.dsBmih.biCompression == BI_RGB ||
         (ds.dsBitfields[0] == 0xff0000 && ds.dsBitfields[1] == 0xff00 && ds.dsBitfields[2] == 0xff))) {
        int stride = ds.dsBm.bmWidthBytes;
        int topdown = ds.dsBmih.biHeight < 0;
        ii_u32 any = 0;
        for (int y = 0; y < h; y++) {
            const ii_u32 *s = (const ii_u32 *)((const ii_u8 *)ds.dsBm.bmBits + (size_t)(topdown ? y : h - 1 - y) * stride);
            memcpy(im->px + (size_t)y * w, s, (size_t)w * 4);
            for (int x = 0; x < w; x++)
                any |= s[x];
        }
        /* GDI drawing leaves the fourth byte zero: all-zero alpha means opaque */
        if (!(any & 0xff000000u))
            for (size_t i = 0; i < (size_t)w * h; i++)
                im->px[i] |= 0xff000000u;
        return II_OK;
    }
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(NULL);
    int lines = GetDIBits(dc, bm, 0, h, im->px, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    if (!lines) {
        ii_image_free(im);
        return II_EFORMAT;
    }
    for (size_t i = 0; i < (size_t)w * h; i++)
        im->px[i] |= 0xff000000u;
    return II_OK;
}

static BOOL write_file(LPCSTR path, const void *data, size_t n)
{
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD put = 0;
    BOOL ok = WriteFile(f, data, (DWORD)n, &put, NULL) && put == n;
    DWORD err = GetLastError();
    CloseHandle(f);
    if (!ok) {
        DeleteFileA(path);
        SetLastError(err ? err : ERROR_DISK_FULL);
    }
    return ok;
}

static BOOL save_as(HBITMAP bm, LPCSTR path, int png)
{
    if (!bm || !path) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    ii_image im;
    int e = bitmap_to_image(bm, &im);
    if (e) {
        SetLastError(err_to_win32(e));
        return FALSE;
    }
    ii_u8 *out = 0;
    size_t n = 0;
    e = png ? ii_encode_png(&im, &out, &n) : ii_encode_bmp(&im, &out, &n);
    ii_image_free(&im);
    if (e) {
        SetLastError(err_to_win32(e));
        return FALSE;
    }
    BOOL ok = write_file(path, out, n);
    ii_free(out);
    return ok;
}

BOOL WINAPI InfImageSaveBmpA(HBITMAP bm, LPCSTR path) { return save_as(bm, path, 0); }
BOOL WINAPI InfImageSavePngA(HBITMAP bm, LPCSTR path) { return save_as(bm, path, 1); }
