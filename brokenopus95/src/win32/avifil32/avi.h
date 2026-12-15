/* AVIFIL32 internals. */
#ifndef INF_AVIFIL_H
#define INF_AVIFIL_H

#include <windows.h>
#include <mmsystem.h>
#include <vfw.h>
#include "sys.h"
#include "../vidcore/vidcore.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
void *av_alloc(size_t n);
void *av_realloc(void *p, size_t n);
void av_free(void *p);

#define MAX_WSTREAMS 16

typedef struct AVIFILEX AVIFILEX;

typedef struct {
    vu32 ckid;                  /* e.g. '00dc' */
    vu32 flags;
    vu32 off;                   /* offset of the chunk header from the 'movi' fourcc */
    vu32 size;
} widx;

typedef struct AVISTREAMX {
    IAVIStreamVtbl *lpVtbl;
    LONG ref;
    AVIFILEX *file;
    int index;
    AVISTREAMINFOW info;
    avi_stream *s;              /* reading */
    /* writing */
    BYTE *wfmt;
    LONG wfmtlen;
    LONG wlen;                  /* samples written */
    DWORD maxchunk;
} AVISTREAMX;

struct AVIFILEX {
    IAVIFileVtbl *lpVtbl;
    LONG ref;
    HANDLE h;
    vc_io io;
    avi_file avi;
    BOOL parsed, writing;
    AVISTREAMX *streams[MAX_WSTREAMS];
    int nstreams;
    CRITICAL_SECTION cs;
    /* writing */
    vu64 wpos;                  /* next chunk position */
    vu64 movi_fourcc;
    widx *idx;
    int nidx, capidx;
    /* synthetic single-stream files (WAV) */
    BOOL is_wave;
};

extern IAVIStreamVtbl av_stream_vtbl;
HRESULT av_open(AVIFILEX **out, const char *path, UINT mode);
int av_read_at(AVIFILEX *f, vu64 off, void *buf, DWORD n);
HRESULT av_stream_read(AVISTREAMX *s, LONG start, LONG samples, LPVOID buf, LONG cb, LONG *pbytes, LONG *psamples);
void av_format_at(AVISTREAMX *s, LONG pos, BYTE *out, LONG *len);
PGETFRAME av_getframe_open(AVISTREAMX *s, LPBITMAPINFOHEADER wanted);
void av_w2a(const WCHAR *w, char *a, int n);
void av_a2w(const char *a, WCHAR *w, int n);

#endif
