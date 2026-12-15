/*
 * MSVFW32: DLL entry, memory and string helpers, the shared decoders
 * (win32/vidcore), and the odds and ends: VideoForWindowsVersion, StretchDIB,
 * GetOpenFileNamePreview.
 */
#include "vfwint.h"
#include <commdlg.h>

HINSTANCE vfw_inst;
static HANDLE heap;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        vfw_inst = inst;
        heap = GetProcessHeap();
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

void *vfw_alloc(size_t n) { return HeapAlloc(heap ? heap : GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void vfw_free(void *p)
{
    if (p)
        HeapFree(heap ? heap : GetProcessHeap(), 0, p);
}
void *vc_malloc(size_t n) { return vfw_alloc(n); }
void vc_free(void *p) { vfw_free(p); }

int vfw_stricmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y || !x)
            return x - y;
    }
}

void vfw_strlcpy(char *d, const char *s, int n)
{
    int i = 0;
    if (n <= 0)
        return;
    for (; i < n - 1 && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

DWORD vfw_lcase(DWORD f)
{
    DWORD r = 0;
    for (int i = 0; i < 4; i++) {
        DWORD c = (f >> (i * 8)) & 0xFF;
        if (c >= 'A' && c <= 'Z')
            c += 32;
        r |= c << (i * 8);
    }
    return r;
}

DWORD vfw_bih_size(const BITMAPINFOHEADER *bi)
{
    DWORD n = bi->biSize ? bi->biSize : sizeof(BITMAPINFOHEADER);
    if (bi->biBitCount <= 8)
        n += 4 * (bi->biClrUsed ? bi->biClrUsed : (1u << bi->biBitCount));
    else if (bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER))
        n += 12;
    return n;
}

void vfw_fmt(vc_fmt *f, const BITMAPINFOHEADER *bi)
{
    memset(f, 0, sizeof *f);
    f->width = bi->biWidth;
    f->height = bi->biHeight;
    f->bpp = bi->biBitCount;
    f->compression = bi->biCompression;
    const BYTE *after = (const BYTE *)bi + (bi->biSize ? bi->biSize : sizeof(BITMAPINFOHEADER));
    if (bi->biBitCount <= 8) {
        DWORD n = bi->biClrUsed ? bi->biClrUsed : (1u << bi->biBitCount);
        if (n > 256)
            n = 256;
        f->ncolors = n;
        const RGBQUAD *q = (const RGBQUAD *)after;
        for (DWORD i = 0; i < n; i++)
            f->pal[i] = ((DWORD)q[i].rgbRed << 16) | ((DWORD)q[i].rgbGreen << 8) | q[i].rgbBlue;
    } else if (bi->biCompression == BI_BITFIELDS) {
        const DWORD *m = (const DWORD *)after;
        f->masks[0] = m[0];
        f->masks[1] = m[1];
        f->masks[2] = m[2];
    }
}

/* the shared decoders */
#include "../vidcore/vcodec.c"
#include "../vidcore/msvc.c"
#include "../vidcore/cvid.c"

/* ------------------------------------------------------------------ small exports */
DWORD WINAPI VideoForWindowsVersion(void) { return 0x010A0000; }   /* 1.10 */

/* stretch one DIB into another of the same depth (nearest neighbour) */
void WINAPI StretchDIB(LPBITMAPINFOHEADER biDst, LPVOID lpDst, int DstX, int DstY, int DstXE, int DstYE,
                       LPBITMAPINFOHEADER biSrc, LPVOID lpSrc, int SrcX, int SrcY, int SrcXE, int SrcYE)
{
    if (!biDst || !biSrc || biDst->biBitCount != biSrc->biBitCount || biSrc->biBitCount < 8 || DstXE <= 0 ||
        DstYE <= 0 || SrcXE <= 0 || SrcYE <= 0)
        return;
    int bpp = biSrc->biBitCount / 8;
    vu32 ss = vc_dib_stride(biSrc->biWidth, biSrc->biBitCount), ds = vc_dib_stride(biDst->biWidth, biDst->biBitCount);
    for (int y = 0; y < DstYE; y++) {
        int sy = SrcY + (int)((long long)y * SrcYE / DstYE);
        BYTE *d = (BYTE *)lpDst + (size_t)(DstY + y) * ds + DstX * bpp;
        const BYTE *s = (const BYTE *)lpSrc + (size_t)sy * ss;
        for (int x = 0; x < DstXE; x++) {
            int sx = SrcX + (int)((long long)x * SrcXE / DstXE);
            memcpy(d + x * bpp, s + sx * bpp, bpp);
        }
    }
}

typedef BOOL(WINAPI *GOFN)(LPOPENFILENAMEA);
typedef BOOL(WINAPI *GOFNW)(LPOPENFILENAMEW);

static FARPROC comdlg(const char *name)
{
    HMODULE m = GetModuleHandleA("COMDLG32.DLL");
    if (!m)
        m = LoadLibraryA("COMDLG32.DLL");
    return m ? GetProcAddress(m, name) : NULL;
}

/* The preview dialogs are our own (opendlg.c): the pane that shows the clip is
 * the point of them. A caller that hooks or templates the dialog gets the
 * common one from COMDLG32 when it exists, since only that one knows how. */
#define OFN_CUSTOM (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE | OFN_ALLOWMULTISELECT)
BOOL vfw_file_dialog(OPENFILENAMEA *o, BOOL save);
BOOL vfw_file_dialog_w(OPENFILENAMEW *w, BOOL save);

BOOL WINAPI GetOpenFileNamePreviewA(LPOPENFILENAMEA ofn)
{
    GOFN f = ofn && (ofn->Flags & OFN_CUSTOM) ? (GOFN)comdlg("GetOpenFileNameA") : NULL;
    return f ? f(ofn) : vfw_file_dialog(ofn, FALSE);
}
BOOL WINAPI GetSaveFileNamePreviewA(LPOPENFILENAMEA ofn)
{
    GOFN f = ofn && (ofn->Flags & OFN_CUSTOM) ? (GOFN)comdlg("GetSaveFileNameA") : NULL;
    return f ? f(ofn) : vfw_file_dialog(ofn, TRUE);
}
BOOL WINAPI GetOpenFileNamePreviewW(LPOPENFILENAMEW ofn)
{
    GOFNW f = ofn && (ofn->Flags & OFN_CUSTOM) ? (GOFNW)comdlg("GetOpenFileNameW") : NULL;
    return f ? f(ofn) : vfw_file_dialog_w(ofn, FALSE);
}
BOOL WINAPI GetSaveFileNamePreviewW(LPOPENFILENAMEW ofn)
{
    GOFNW f = ofn && (ofn->Flags & OFN_CUSTOM) ? (GOFNW)comdlg("GetSaveFileNameW") : NULL;
    return f ? f(ofn) : vfw_file_dialog_w(ofn, TRUE);
}
