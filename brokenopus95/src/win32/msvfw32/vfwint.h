/* MSVFW32 internals: the Video Compression Manager, DrawDib and MCIWnd. */
#ifndef INF_VFWINT_H
#define INF_VFWINT_H

#include <windows.h>
#include <mmsystem.h>
#include <vfw.h>
#include "sys.h"
#include "../vidcore/vidcore.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

void *vfw_alloc(size_t n);          /* zero filled */
void vfw_free(void *p);
int vfw_stricmp(const char *a, const char *b);
void vfw_strlcpy(char *d, const char *s, int n);
DWORD vfw_lcase(DWORD fcc);

/* a BITMAPINFOHEADER (+ palette / masks) as the decoders see it */
void vfw_fmt(vc_fmt *f, const BITMAPINFOHEADER *bi);
DWORD vfw_bih_size(const BITMAPINFOHEADER *bi);     /* header + colour table / masks */

/* the built-in codecs */
LRESULT CALLBACK vfw_builtin_proc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2);
int vfw_builtin_known(DWORD handler);
int vfw_builtin_count(void);
DWORD vfw_builtin_handler(int i);

/* DrawDib drawing of an already-decoded picture (shared with the ICM draw path) */
typedef struct {
    int w, h;
    const vu8 *bits;        /* 32-bit 0x00RRGGBB rows */
    int stride;
} vfw_picture;
void vfw_blit(HDC hdc, int x, int y, int dx, int dy, const vfw_picture *p, int sx, int sy, int sdx, int sdy,
              vu32 **scratch, int *scratch_size);

extern HINSTANCE vfw_inst;
BOOL vfw_register_mciwnd(void);

#endif
