/* Printing, metafiles and the rest of the GDI surface that has no device
 * behind it here: every call answers the way Windows does when no printer
 * is installed, so applications fall back cleanly instead of faulting. */
#include "gdi.h"

int WINAPI StartDocA(HDC h, const DOCINFOA *d) { SetLastError(ERROR_NOT_SUPPORTED); return SP_ERROR; }
int WINAPI StartDocW(HDC h, const DOCINFOW *d) { SetLastError(ERROR_NOT_SUPPORTED); return SP_ERROR; }
int WINAPI EndDoc(HDC h) { return SP_ERROR; }
int WINAPI StartPage(HDC h) { return SP_ERROR; }
int WINAPI EndPage(HDC h) { return SP_ERROR; }
int WINAPI AbortDoc(HDC h) { return SP_ERROR; }
int WINAPI SetAbortProc(HDC h, ABORTPROC p) { return SP_ERROR; }

/* metafiles: recording DCs are memory DCs whose output is discarded */
HDC WINAPI CreateMetaFileA(LPCSTR f) { return CreateCompatibleDC(NULL); }
HDC WINAPI CreateMetaFileW(LPCWSTR f) { return CreateCompatibleDC(NULL); }
HMETAFILE WINAPI CloseMetaFile(HDC h) { DeleteDC(h); return NULL; }
BOOL WINAPI DeleteMetaFile(HMETAFILE m) { return TRUE; }
BOOL WINAPI PlayMetaFile(HDC h, HMETAFILE m) { return FALSE; }
HMETAFILE WINAPI GetMetaFileA(LPCSTR f) { SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }
HMETAFILE WINAPI GetMetaFileW(LPCWSTR f) { SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }
HMETAFILE WINAPI CopyMetaFileA(HMETAFILE m, LPCSTR f) { return NULL; }
UINT WINAPI GetMetaFileBitsEx(HMETAFILE m, UINT n, LPVOID b) { return 0; }
HMETAFILE WINAPI SetMetaFileBitsEx(UINT n, const BYTE *b) { return NULL; }
BOOL WINAPI EnumMetaFile(HDC h, HMETAFILE m, MFENUMPROC p, LPARAM l) { return FALSE; }
HDC WINAPI CreateEnhMetaFileA(HDC r, LPCSTR f, const RECT *rc, LPCSTR d) { return CreateCompatibleDC(NULL); }
HDC WINAPI CreateEnhMetaFileW(HDC r, LPCWSTR f, const RECT *rc, LPCWSTR d) { return CreateCompatibleDC(NULL); }
HENHMETAFILE WINAPI CloseEnhMetaFile(HDC h) { DeleteDC(h); return NULL; }
BOOL WINAPI DeleteEnhMetaFile(HENHMETAFILE m) { return TRUE; }
BOOL WINAPI PlayEnhMetaFile(HDC h, HENHMETAFILE m, const RECT *r) { return FALSE; }
HENHMETAFILE WINAPI GetEnhMetaFileA(LPCSTR f) { SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }
HENHMETAFILE WINAPI GetEnhMetaFileW(LPCWSTR f) { SetLastError(ERROR_FILE_NOT_FOUND); return NULL; }
HENHMETAFILE WINAPI CopyEnhMetaFileA(HENHMETAFILE m, LPCSTR f) { return NULL; }
UINT WINAPI GetEnhMetaFileBits(HENHMETAFILE m, UINT n, LPBYTE b) { return 0; }
UINT WINAPI GetEnhMetaFileHeader(HENHMETAFILE m, UINT n, LPENHMETAHEADER h) { return 0; }
HENHMETAFILE WINAPI SetEnhMetaFileBits(UINT n, const BYTE *b) { return NULL; }
HENHMETAFILE WINAPI SetWinMetaFileBits(UINT n, const BYTE *b, HDC r, const METAFILEPICT *p) { return NULL; }
UINT WINAPI GetWinMetaFileBits(HENHMETAFILE m, UINT n, LPBYTE b, INT mm, HDC r) { return 0; }
BOOL WINAPI EnumEnhMetaFile(HDC h, HENHMETAFILE m, ENHMFENUMPROC p, LPVOID d, const RECT *r) { return FALSE; }
BOOL WINAPI GdiComment(HDC h, UINT n, const BYTE *d) { return TRUE; }

/* bounds accumulation */
UINT WINAPI SetBoundsRect(HDC h, const RECT *r, UINT f) { return DCB_RESET; }
UINT WINAPI GetBoundsRect(HDC h, LPRECT r, UINT f)
{
    if (r)
        SetRectEmpty(r);
    return DCB_RESET;
}

/* colour management and OpenGL pixel formats: not present */
int WINAPI SetICMMode(HDC h, int m) { return 0; }
BOOL WINAPI GetDeviceGammaRamp(HDC h, LPVOID r) { return FALSE; }
BOOL WINAPI SetDeviceGammaRamp(HDC h, LPVOID r) { return FALSE; }
int WINAPI ChoosePixelFormat(HDC h, const PIXELFORMATDESCRIPTOR *p) { return 0; }
int WINAPI DescribePixelFormat(HDC h, int i, UINT n, LPPIXELFORMATDESCRIPTOR p) { return 0; }
int WINAPI GetPixelFormat(HDC h) { return 0; }
BOOL WINAPI SetPixelFormat(HDC h, int i, const PIXELFORMATDESCRIPTOR *p) { return FALSE; }
BOOL WINAPI SwapBuffers(HDC h) { return FALSE; }
