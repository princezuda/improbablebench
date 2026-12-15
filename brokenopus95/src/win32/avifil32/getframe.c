/*
 * IGetFrame: decompressed video frames as packed DIBs, through the Video
 * Compression Manager (so installed codecs work too). Random access decodes
 * from the nearest key frame; sequential access decodes one frame.
 */
#include "avi.h"

typedef struct {
    IGetFrameVtbl *lpVtbl;
    LONG ref;
    AVISTREAMX *st;
    HIC hic;
    BYTE *in;                   /* current input format (palette changes applied) */
    LONG inlen;
    BYTE *out;                  /* packed DIB handed to the caller */
    BITMAPINFOHEADER *obi;
    BYTE *obits;
    BYTE *cbuf;                 /* compressed chunk */
    DWORD csize;
    LONG last;
    LONG fmt_at;                /* frame whose palette `in` carries */
} GETFRAMEX;

static HRESULT STDMETHODCALLTYPE g_qi(IGetFrame *This, REFIID riid, LPVOID *pp)
{
    if (!pp)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IGetFrame)) {
        *pp = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *pp = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE g_addref(IGetFrame *This) { return InterlockedIncrement(&((GETFRAMEX *)This)->ref); }

static ULONG STDMETHODCALLTYPE g_release(IGetFrame *This)
{
    GETFRAMEX *g = (GETFRAMEX *)This;
    LONG r = InterlockedDecrement(&g->ref);
    if (r > 0)
        return r;
    if (g->hic) {
        ICSendMessage(g->hic, ICM_DECOMPRESS_END, 0, 0);
        ICClose(g->hic);
    }
    av_free(g->in);
    av_free(g->out);
    av_free(g->cbuf);
    g->st->lpVtbl->Release((IAVIStream *)g->st);
    av_free(g);
    return 0;
}

static BOOL decode(GETFRAMEX *g, LONG f, BOOL show)
{
    avi_stream *st = g->st->s;
    int c = avi_find_chunk(st, (vu32)f);
    if (c < 0)
        return FALSE;
    avi_chunk *ch = &st->chunks[c];
    /* palette changes up to this frame */
    if (((BITMAPINFOHEADER *)g->in)->biBitCount <= 8) {
        LONG len;
        av_format_at(g->st, f, g->in, &len);
        if (g->obi->biBitCount <= 8)
            memcpy((BYTE *)g->obi + g->obi->biSize, g->in + ((BITMAPINFOHEADER *)g->in)->biSize, 1024);
    }
    DWORD n = ch->size;
    if (n > g->csize) {
        av_free(g->cbuf);
        g->cbuf = av_alloc(n + 16);
        g->csize = g->cbuf ? n : 0;
        if (!g->cbuf)
            return FALSE;
    }
    if (n && av_read_at(g->st->file, ch->off, g->cbuf, n) != (int)n)
        return FALSE;
    BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)g->in;
    bi->biSizeImage = n;
    DWORD flags = 0;
    if (!n)
        flags |= ICDECOMPRESS_NULLFRAME;
    if (!(ch->flags & AVIIF_KEYFRAME))
        flags |= ICDECOMPRESS_NOTKEYFRAME;
    if (!show)
        flags |= ICDECOMPRESS_HURRYUP;
    return ICDecompress(g->hic, flags, bi, g->cbuf, g->obi, g->obits) == ICERR_OK;
}

static LPVOID STDMETHODCALLTYPE g_getframe(IGetFrame *This, LONG lPos)
{
    GETFRAMEX *g = (GETFRAMEX *)This;
    avi_stream *st = g->st->s;
    if (lPos < 0 || (vu32)lPos >= st->nsamples)
        return NULL;
    if (lPos == g->last)
        return g->out;
    LONG key = (LONG)avi_prev_key(st, (vu32)lPos);
    LONG from = (g->last >= key && g->last < lPos) ? g->last + 1 : key;
    for (LONG f = from; f <= lPos; f++)
        if (!decode(g, f, f == lPos) && f == lPos)
            return NULL;
    g->last = lPos;
    return g->out;
}

static HRESULT STDMETHODCALLTYPE g_begin(IGetFrame *This, LONG a, LONG b, LONG c) { return S_OK; }
static HRESULT STDMETHODCALLTYPE g_end(IGetFrame *This) { return S_OK; }
static HRESULT STDMETHODCALLTYPE g_setformat(IGetFrame *This, LPBITMAPINFOHEADER lpbi, LPVOID lpBits, int x, int y,
                                             int dx, int dy)
{
    return AVIERR_UNSUPPORTED;
}

static IGetFrameVtbl getframe_vtbl = { g_qi, g_addref, g_release, g_getframe, g_begin, g_end, g_setformat };

PGETFRAME av_getframe_open(AVISTREAMX *s, LPBITMAPINFOHEADER wanted)
{
    if (!s->s || s->s->type != VC_FCC('v', 'i', 'd', 's') || !s->s->fmt || s->s->fmtlen < 40)
        return NULL;
    GETFRAMEX *g = av_alloc(sizeof *g);
    if (!g)
        return NULL;
    g->lpVtbl = &getframe_vtbl;
    g->ref = 1;
    g->st = s;
    g->last = -1;
    g->in = av_alloc(s->s->fmtlen + 1024 + 64);
    av_format_at(s, 0, g->in, &g->inlen);
    BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)g->in;
    if (in->biBitCount <= 8 && !in->biClrUsed)
        in->biClrUsed = 1u << in->biBitCount;
    BYTE ofmt[sizeof(BITMAPINFOHEADER) + 1024];
    BITMAPINFOHEADER *o = (BITMAPINFOHEADER *)ofmt;
    memset(ofmt, 0, sizeof ofmt);
    int h = in->biHeight < 0 ? -in->biHeight : in->biHeight;
    if (wanted == (LPBITMAPINFOHEADER)AVIGETFRAMEF_BESTDISPLAYFMT) {
        g->hic = ICGetDisplayFormat(NULL, in, o, 0, in->biWidth, h);
    } else {
        if (wanted) {
            DWORD n = wanted->biSize ? wanted->biSize : sizeof *wanted;
            if (wanted->biBitCount <= 8)
                n += 4 * (wanted->biClrUsed ? wanted->biClrUsed : 256);
            memcpy(ofmt, wanted, n < sizeof ofmt ? n : sizeof ofmt);
            if (!o->biWidth)
                o->biWidth = in->biWidth;
            if (!o->biHeight)
                o->biHeight = h;
            if (!o->biPlanes)
                o->biPlanes = 1;
            if (o->biBitCount <= 8 && !o->biClrUsed) {
                /* no palette given: the source's */
                memcpy(ofmt + sizeof(BITMAPINFOHEADER), g->in + in->biSize, 1024);
                o->biClrUsed = 256;
            }
        }
        g->hic = ICLocate(ICTYPE_VIDEO, s->s->handler, in, wanted ? o : NULL, ICMODE_DECOMPRESS);
        if (g->hic && !wanted) {
            BOOL uncompressed = in->biCompression == BI_RGB && in->biBitCount >= 8;
            if (uncompressed) {
                memcpy(ofmt, g->in, in->biSize + (in->biBitCount <= 8 ? 1024 : 0));
                o->biHeight = h;
            } else if (ICSendMessage(g->hic, ICM_DECOMPRESS_GET_FORMAT, (DWORD_PTR)in, (DWORD_PTR)o) != ICERR_OK) {
                ICClose(g->hic);
                g->hic = NULL;
            }
        }
    }
    if (!g->hic) {
        av_free(g->in);
        av_free(g);
        return NULL;
    }
    o->biSize = sizeof(BITMAPINFOHEADER);
    o->biCompression = o->biBitCount == 16 && o->biCompression == BI_BITFIELDS ? BI_BITFIELDS : BI_RGB;
    int oh = o->biHeight < 0 ? -o->biHeight : o->biHeight;
    DWORD hs = sizeof(BITMAPINFOHEADER) + (o->biBitCount <= 8 ? 1024 : o->biCompression == BI_BITFIELDS ? 12 : 0);
    DWORD img = vc_dib_stride(o->biWidth, o->biBitCount) * oh;
    o->biSizeImage = img;
    if (o->biBitCount <= 8)
        o->biClrUsed = 256;
    g->out = av_alloc(hs + img);
    if (!g->out) {
        ICClose(g->hic);
        av_free(g->in);
        av_free(g);
        return NULL;
    }
    memcpy(g->out, ofmt, hs);
    g->obi = (BITMAPINFOHEADER *)g->out;
    g->obits = g->out + hs;
    ICSendMessage(g->hic, ICM_DECOMPRESS_BEGIN, (DWORD_PTR)in, (DWORD_PTR)g->obi);
    s->lpVtbl->AddRef((IAVIStream *)s);
    return (PGETFRAME)g;
}
