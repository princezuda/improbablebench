/* INFIMG.DLL public interface (shared with the shell, Doodle and Files).
 * Link with imports = ... infimg, or LoadLibrary("INFIMG.DLL"). */
#ifndef INFIMG_H
#define INFIMG_H
#include <windows.h>

/* Load PNG / JPEG / WebP / BMP / GIF. Returns a top-down 32-bpp DIB section
 * (BGRA, straight alpha); width/height may be NULL. NULL on failure. */
HBITMAP WINAPI InfImageLoadA(LPCSTR path, int *width, int *height);
HBITMAP WINAPI InfImageLoadMemA(const void *data, DWORD size, int *width, int *height);
/* Save any bitmap. BMP is 24-bit, or 32-bit with an alpha mask when the
 * image has transparency; PNG is 8-bit RGB or RGBA. */
BOOL WINAPI InfImageSaveBmpA(HBITMAP bm, LPCSTR path);
BOOL WINAPI InfImageSavePngA(HBITMAP bm, LPCSTR path);

typedef HBITMAP(WINAPI *PFN_InfImageLoadA)(LPCSTR, int *, int *);
typedef BOOL(WINAPI *PFN_InfImageSaveA)(HBITMAP, LPCSTR);

#endif
