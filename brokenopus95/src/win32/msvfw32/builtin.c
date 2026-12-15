/*
 * The built-in video decompressors as one installable-codec DriverProc:
 * uncompressed RGB, RLE8/RLE4, Video 1 (CRAM/MSVC/WHAM), Cinepak and raw
 * YUV (YUY2/UYVY/YVYU/YV12/I420). Decompression goes to any 8/16/24/32-bit
 * DIB (ICM_DECOMPRESS, ICM_DECOMPRESSEX with rectangles), and ICM_DRAW
 * draws straight to a DC, so ICDrawBegin/ICDraw players work as well. The
 * "DIB " handler also "compresses" (passes frames through) for writers.
 */
#include "vfwint.h"

enum { CL_NONE, CL_RGB, CL_RLE, CL_MSVC, CL_CVID, CL_YUV };

static const struct {
    DWORD fcc;
    int cls;
    const char *name, *desc;
} handlers[] = {
    { mmioFOURCC('c', 'v', 'i', 'd'), CL_CVID, "cvid", "Cinepak codec" },
    { mmioFOURCC('m', 's', 'v', 'c'), CL_MSVC, "MSVC", "Video 1 (CRAM)" },
    { mmioFOURCC('c', 'r', 'a', 'm'), CL_MSVC, "CRAM", "Video 1 (CRAM)" },
    { mmioFOURCC('w', 'h', 'a', 'm'), CL_MSVC, "WHAM", "Video 1 (CRAM)" },
    { mmioFOURCC('m', 'r', 'l', 'e'), CL_RLE, "MRLE", "Run length encoding" },
    { mmioFOURCC('r', 'l', 'e', ' '), CL_RLE, "RLE", "Run length encoding" },
    { mmioFOURCC('r', 'l', 'e', '8'), CL_RLE, "RLE8", "Run length encoding" },
    { mmioFOURCC('d', 'i', 'b', ' '), CL_RGB, "DIB", "Full frames (uncompressed)" },
    { mmioFOURCC('r', 'a', 'w', ' '), CL_RGB, "RAW", "Full frames (uncompressed)" },
    { mmioFOURCC('r', 'g', 'b', ' '), CL_RGB, "RGB", "Full frames (uncompressed)" },
    { mmioFOURCC('y', 'u', 'y', '2'), CL_YUV, "YUY2", "YUV 4:2:2 packed" },
    { mmioFOURCC('y', 'u', 'y', 'v'), CL_YUV, "YUYV", "YUV 4:2:2 packed" },
    { mmioFOURCC('u', 'y', 'v', 'y'), CL_YUV, "UYVY", "YUV 4:2:2 packed" },
    { mmioFOURCC('y', 'v', 'y', 'u'), CL_YUV, "YVYU", "YUV 4:2:2 packed" },
    { mmioFOURCC('y', 'v', '1', '2'), CL_YUV, "YV12", "YUV 4:2:0 planar" },
    { mmioFOURCC('i', '4', '2', '0'), CL_YUV, "I420", "YUV 4:2:0 planar" },
    { mmioFOURCC('i', 'y', 'u', 'v'), CL_YUV, "IYUV", "YUV 4:2:0 planar" },
};
#define NHANDLERS (int)(sizeof handlers / sizeof handlers[0])

static int class_of_handler(DWORD h)
{
    h = vfw_lcase(h);
    for (int i = 0; i < NHANDLERS; i++)
        if (handlers[i].fcc == h)
            return handlers[i].cls;
    return CL_NONE;
}

int vfw_builtin_known(DWORD h) { return class_of_handler(h) != CL_NONE; }
/* the enumeration shows each decoder once */
static const int listed[] = { 0, 1, 4, 7, 10, 11, 14, 15 };
int vfw_builtin_count(void) { return (int)(sizeof listed / sizeof listed[0]); }
DWORD vfw_builtin_handler(int i) { return i >= 0 && i < vfw_builtin_count() ? handlers[listed[i]].fcc : 0; }

static int class_of_format(const BITMAPINFOHEADER *bi)
{
    DWORD c = bi->biCompression;
    if (c == BI_RGB || c == BI_BITFIELDS)
        return CL_RGB;
    if (c == BI_RLE8 || c == BI_RLE4)
        return CL_RLE;
    return class_of_handler(c);
}

typedef struct {
    DWORD handler;
    int cls;
    vcodec *c;
    vc_fmt in;
    DWORD in_comp;
    BOOL begun;
    /* drawing */
    HDC hdc;
    HWND hwnd;
    int x, y, dx, dy, sx, sy, sdx, sdy;
    vu32 *scratch;
    int scratch_size;
    vu32 *pic;                  /* 32-bit copy of an 8-bit canonical picture for drawing */
    /* decompressex temp */
    BYTE *tmp;
    DWORD tmp_size;
} BI;

static BOOL same_input(BI *b, const BITMAPINFOHEADER *bi)
{
    return b->c && b->in.width == bi->biWidth && b->in.height == bi->biHeight && b->in.bpp == bi->biBitCount &&
           b->in_comp == bi->biCompression;
}

static BOOL begin(BI *b, const BITMAPINFOHEADER *bi)
{
    if (same_input(b, bi))
        return TRUE;
    if (b->c)
        vc_close(b->c);
    vfw_fmt(&b->in, bi);
    b->in_comp = bi->biCompression;
    b->c = vc_open(&b->in);
    return b->c != NULL;
}

static LRESULT query(BI *b, const BITMAPINFOHEADER *in, const BITMAPINFOHEADER *out)
{
    if (!in)
        return ICERR_BADFORMAT;
    int cls = class_of_format(in);
    if (cls != b->cls && !(b->cls == CL_RGB && cls == CL_RGB))
        return ICERR_BADFORMAT;
    vc_fmt f;
    vfw_fmt(&f, in);
    if (!vc_supported(&f))
        return ICERR_BADFORMAT;
    if (out) {
        vc_fmt o;
        vfw_fmt(&o, out);
        int h = in->biHeight < 0 ? -in->biHeight : in->biHeight;
        int oh = out->biHeight < 0 ? -out->biHeight : out->biHeight;
        if (out->biWidth != in->biWidth || oh != h)
            return ICERR_BADFORMAT;
        if (out->biCompression != BI_RGB && out->biCompression != BI_BITFIELDS)
            return ICERR_BADFORMAT;
        if (out->biBitCount != 8 && out->biBitCount != 16 && out->biBitCount != 24 && out->biBitCount != 32)
            return ICERR_BADFORMAT;
    }
    return ICERR_OK;
}

static int canon8_for(const BITMAPINFOHEADER *in)
{
    int cls = class_of_format(in);
    if (cls == CL_RLE)
        return 1;
    if ((cls == CL_RGB || cls == CL_MSVC || cls == CL_CVID) && in->biBitCount <= 8)
        return 1;
    return 0;
}

static LRESULT get_format(BI *b, const BITMAPINFOHEADER *in, BITMAPINFOHEADER *out)
{
    if (query(b, in, NULL) != ICERR_OK)
        return ICERR_BADFORMAT;
    int eight = canon8_for(in);
    if (!out)
        return sizeof(BITMAPINFOHEADER) + (eight ? 1024 : 0);
    int h = in->biHeight < 0 ? -in->biHeight : in->biHeight;
    memset(out, 0, sizeof *out);
    out->biSize = sizeof *out;
    out->biWidth = in->biWidth;
    out->biHeight = h;
    out->biPlanes = 1;
    out->biBitCount = eight ? 8 : 24;
    out->biCompression = BI_RGB;
    out->biSizeImage = vc_dib_stride(in->biWidth, out->biBitCount) * h;
    if (eight) {
        vc_fmt f;
        vfw_fmt(&f, in);
        RGBQUAD *q = (RGBQUAD *)(out + 1);
        int n = f.ncolors ? (int)f.ncolors : 256;
        for (int i = 0; i < 256; i++) {
            DWORD c = f.ncolors ? (i < n ? f.pal[i] : 0) : (DWORD)i * 0x010101u;
            q[i].rgbRed = (BYTE)(c >> 16);
            q[i].rgbGreen = (BYTE)(c >> 8);
            q[i].rgbBlue = (BYTE)c;
            q[i].rgbReserved = 0;
        }
        out->biClrUsed = 256;
    }
    return ICERR_OK;
}

/* keep the canonical palette in step with the caller's input header (AVI palette changes) */
static void sync_palette(BI *b, const BITMAPINFOHEADER *bi)
{
    if (!b->c->canon8 || bi->biBitCount > 8)
        return;
    vc_fmt f;
    vfw_fmt(&f, bi);
    if (f.ncolors)
        vc_set_palette(b->c, f.pal, f.ncolors);
}

static LRESULT decompress(BI *b, DWORD flags, BITMAPINFOHEADER *bin, void *data, BITMAPINFOHEADER *bout, void *out)
{
    if (!bin || !begin(b, bin))
        return ICERR_BADFORMAT;
    sync_palette(b, bin);
    DWORD len = bin->biSizeImage;
    if (!len)
        len = (DWORD)b->c->w * b->c->h * 4 + 1024;
    if (flags & ICDECOMPRESS_NULLFRAME)
        len = 0;
    vc_decode(b->c, data, len, !(flags & ICDECOMPRESS_NOTKEYFRAME));
    if ((flags & ICDECOMPRESS_HURRYUP) || !bout || !out)
        return ICERR_OK;
    vc_fmt of;
    vfw_fmt(&of, bout);
    if (!vc_output_ok(b->c, &of))
        return ICERR_BADFORMAT;
    vc_convert(b->c, out, &of);
    return ICERR_OK;
}

static LRESULT decompress_ex(BI *b, ICDECOMPRESSEX *ic)
{
    BITMAPINFOHEADER *bs = ic->lpbiSrc, *bd = ic->lpbiDst;
    if (!bs || !bd || !begin(b, bs))
        return ICERR_BADFORMAT;
    int w = b->c->w, h = b->c->h;
    int full = ic->xSrc == 0 && ic->ySrc == 0 && ic->dxSrc == w && ic->dySrc == h && ic->xDst == 0 && ic->yDst == 0 &&
               ic->dxDst == w && ic->dyDst == h && bd->biWidth == w &&
               (bd->biHeight < 0 ? -bd->biHeight : bd->biHeight) == h;
    if (full)
        return decompress(b, ic->dwFlags, bs, ic->lpSrc, bd, ic->lpDst);
    /* decode, convert the whole picture in the destination depth, then copy the rectangle */
    LRESULT r = decompress(b, ic->dwFlags | ICDECOMPRESS_HURRYUP, bs, ic->lpSrc, NULL, NULL);
    if (r != ICERR_OK || (ic->dwFlags & ICDECOMPRESS_HURRYUP))
        return r;
    int bpp = bd->biBitCount;
    if (bpp < 8)
        return ICERR_BADFORMAT;
    vc_fmt of;
    vfw_fmt(&of, bd);
    of.width = w;
    of.height = h;
    DWORD ts = vc_dib_stride(w, bpp), need = ts * h;
    if (b->tmp_size < need) {
        vfw_free(b->tmp);
        b->tmp = vfw_alloc(need);
        b->tmp_size = b->tmp ? need : 0;
        if (!b->tmp)
            return ICERR_MEMORY;
    }
    vc_convert(b->c, b->tmp, &of);
    int bytes = bpp / 8;
    int dh = bd->biHeight < 0 ? -bd->biHeight : bd->biHeight;
    DWORD ds = vc_dib_stride(bd->biWidth, bpp);
    for (int y = 0; y < ic->dyDst; y++) {
        int sy = ic->ySrc + (int)((long long)y * ic->dySrc / (ic->dyDst ? ic->dyDst : 1));
        int dy = ic->yDst + y;
        if (sy < 0 || sy >= h || dy < 0 || dy >= dh)
            continue;
        /* both buffers are bottom-up DIBs: rectangles are in DIB coordinates */
        BYTE *d = (BYTE *)ic->lpDst + (size_t)dy * ds;
        const BYTE *s = b->tmp + (size_t)sy * ts;
        for (int x = 0; x < ic->dxDst; x++) {
            int sx = ic->xSrc + (int)((long long)x * ic->dxSrc / (ic->dxDst ? ic->dxDst : 1));
            int dx = ic->xDst + x;
            if (sx < 0 || sx >= w || dx < 0 || dx >= bd->biWidth)
                continue;
            memcpy(d + dx * bytes, s + sx * bytes, bytes);
        }
    }
    return ICERR_OK;
}

static void draw_now(BI *b)
{
    if (!b->c || !b->c->have_frame)
        return;
    HDC dc = b->hdc;
    BOOL mine = FALSE;
    if (!dc && b->hwnd) {
        dc = GetDC(b->hwnd);
        mine = TRUE;
    }
    if (!dc)
        return;
    vfw_picture p;
    p.w = b->c->w;
    p.h = b->c->h;
    if (b->c->canon8) {
        if (!b->pic)
            b->pic = vfw_alloc((size_t)p.w * p.h * 4);
        if (!b->pic)
            goto out;
        vc_to_rgb32(b->c, b->pic, p.w * 4);
        p.bits = (const vu8 *)b->pic;
        p.stride = p.w * 4;
    } else {
        p.bits = b->c->canon;
        p.stride = b->c->cstride;
    }
    vfw_blit(dc, b->x, b->y, b->dx, b->dy, &p, b->sx, b->sy, b->sdx, b->sdy, &b->scratch, &b->scratch_size);
out:
    if (mine)
        ReleaseDC(b->hwnd, dc);
}

static LRESULT draw_begin(BI *b, ICDRAWBEGIN *d)
{
    if (!d || !d->lpbi || query(b, d->lpbi, NULL) != ICERR_OK)
        return ICERR_BADFORMAT;
    if (d->dwFlags & ICDRAW_QUERY)
        return ICERR_OK;
    if (!begin(b, d->lpbi))
        return ICERR_BADFORMAT;
    b->hdc = d->hdc;
    b->hwnd = d->hwnd;
    int h = d->lpbi->biHeight < 0 ? -d->lpbi->biHeight : d->lpbi->biHeight;
    b->x = d->xDst;
    b->y = d->yDst;
    b->dx = d->dxDst > 0 ? d->dxDst : d->lpbi->biWidth;
    b->dy = d->dyDst > 0 ? d->dyDst : h;
    b->sx = d->xSrc;
    b->sy = d->ySrc;
    b->sdx = d->dxSrc > 0 ? d->dxSrc : d->lpbi->biWidth;
    b->sdy = d->dySrc > 0 ? d->dySrc : h;
    vfw_free(b->pic);
    b->pic = NULL;
    return ICERR_OK;
}

static LRESULT draw(BI *b, ICDRAW *d)
{
    if (!d)
        return ICERR_BADPARAM;
    if (d->dwFlags & ICDRAW_UPDATE) {
        draw_now(b);
        return ICERR_OK;
    }
    BITMAPINFOHEADER *bi = d->lpFormat;
    if (!bi || !begin(b, bi))
        return ICERR_BADFORMAT;
    sync_palette(b, bi);
    vc_decode(b->c, d->lpData, (d->dwFlags & ICDRAW_NULLFRAME) ? 0 : d->cbData,
              !(d->dwFlags & ICDRAW_NOTKEYFRAME));
    if (!(d->dwFlags & (ICDRAW_HURRYUP | ICDRAW_PREROLL)))
        draw_now(b);
    return ICERR_OK;
}

static void wide(WCHAR *w, int n, const char *s)
{
    int i = 0;
    for (; i < n - 1 && s[i]; i++)
        w[i] = (BYTE)s[i];
    w[i] = 0;
}

LRESULT CALLBACK vfw_builtin_proc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    BI *b = (BI *)id;
    switch (msg) {
    case DRV_LOAD:
    case DRV_FREE:
    case DRV_ENABLE:
    case DRV_DISABLE:
        return 1;
    case DRV_OPEN: {
        ICOPEN *op = (ICOPEN *)p2;
        if (!op)
            return 1;
        int cls = class_of_handler(op->fccHandler);
        if (cls == CL_NONE)
            return 0;
        BI *n = vfw_alloc(sizeof *n);
        if (!n)
            return 0;
        n->handler = vfw_lcase(op->fccHandler);
        n->cls = cls;
        op->dwError = ICERR_OK;
        return (LRESULT)n;
    }
    case DRV_CLOSE:
        if (b && id != 1) {
            if (b->c)
                vc_close(b->c);
            vfw_free(b->scratch);
            vfw_free(b->pic);
            vfw_free(b->tmp);
            vfw_free(b);
        }
        return 1;
    case DRV_QUERYCONFIGURE:
        return 0;
    }
    if (!b || id == 1)
        return ICERR_UNSUPPORTED;
    switch (msg) {
    case ICM_GETINFO: {
        ICINFO *ii = (ICINFO *)p1;
        if (!ii || (DWORD)p2 < sizeof(ICINFO))
            return 0;
        memset(ii, 0, sizeof *ii);
        ii->dwSize = sizeof *ii;
        ii->fccType = ICTYPE_VIDEO;
        ii->fccHandler = b->handler;
        ii->dwFlags = (b->cls == CL_CVID || b->cls == CL_MSVC || b->cls == CL_RLE) ? VIDCF_TEMPORAL : 0;
        if (b->cls == CL_RGB)
            ii->dwFlags |= VIDCF_FASTTEMPORALC;
        ii->dwVersion = 0x00010000;
        ii->dwVersionICM = ICVERSION;
        for (int i = 0; i < NHANDLERS; i++)
            if (handlers[i].fcc == b->handler) {
                wide(ii->szName, 16, handlers[i].name);
                wide(ii->szDescription, 128, handlers[i].desc);
            }
        wide(ii->szDriver, 128, "MSVFW32.DLL");
        return sizeof *ii;
    }
    case ICM_GETDEFAULTQUALITY:
    case ICM_GETQUALITY:
        if (p1)
            *(DWORD *)p1 = 10000;
        return ICERR_OK;
    case ICM_ABOUT:
    case ICM_CONFIGURE:
        return p1 == -1 ? ICERR_UNSUPPORTED : ICERR_OK;
    case ICM_GETSTATE:
    case ICM_SETSTATE:
        return 0;
    case ICM_DECOMPRESS_QUERY:
        return query(b, (BITMAPINFOHEADER *)p1, (BITMAPINFOHEADER *)p2);
    case ICM_DECOMPRESS_GET_FORMAT:
        return get_format(b, (BITMAPINFOHEADER *)p1, (BITMAPINFOHEADER *)p2);
    case ICM_DECOMPRESS_GET_PALETTE: {
        BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)p1, *out = (BITMAPINFOHEADER *)p2;
        if (!in || !canon8_for(in))
            return ICERR_UNSUPPORTED;
        if (!out)
            return sizeof(BITMAPINFOHEADER) + 1024;
        BITMAPINFOHEADER keep = *out;
        get_format(b, in, out);
        out->biWidth = keep.biWidth;
        out->biHeight = keep.biHeight;
        return ICERR_OK;
    }
    case ICM_DECOMPRESS_SET_PALETTE:
        return ICERR_OK;
    case ICM_DECOMPRESS_BEGIN:
        if (query(b, (BITMAPINFOHEADER *)p1, (BITMAPINFOHEADER *)p2) != ICERR_OK)
            return ICERR_BADFORMAT;
        return begin(b, (BITMAPINFOHEADER *)p1) ? ICERR_OK : ICERR_MEMORY;
    case ICM_DECOMPRESS: {
        ICDECOMPRESS *ic = (ICDECOMPRESS *)p1;
        if (!ic)
            return ICERR_BADPARAM;
        return decompress(b, ic->dwFlags, ic->lpbiInput, ic->lpInput, ic->lpbiOutput, ic->lpOutput);
    }
    case ICM_DECOMPRESS_END:
    case ICM_DECOMPRESSEX_END:
        return ICERR_OK;
    case ICM_DECOMPRESSEX_QUERY:
    case ICM_DECOMPRESSEX_BEGIN: {
        ICDECOMPRESSEX *ic = (ICDECOMPRESSEX *)p1;
        if (!ic || query(b, ic->lpbiSrc, NULL) != ICERR_OK)
            return ICERR_BADFORMAT;
        if (msg == ICM_DECOMPRESSEX_BEGIN && !begin(b, ic->lpbiSrc))
            return ICERR_MEMORY;
        return ICERR_OK;
    }
    case ICM_DECOMPRESSEX:
        return p1 ? decompress_ex(b, (ICDECOMPRESSEX *)p1) : ICERR_BADPARAM;
    case ICM_DRAW_QUERY:
        return query(b, (BITMAPINFOHEADER *)p1, NULL);
    case ICM_DRAW_SUGGESTFORMAT: {
        ICDRAWSUGGEST *s = (ICDRAWSUGGEST *)p1;
        if (!s || !s->lpbiIn)
            return ICERR_BADPARAM;
        return s->lpbiSuggest ? get_format(b, s->lpbiIn, s->lpbiSuggest) : get_format(b, s->lpbiIn, NULL);
    }
    case ICM_DRAW_BEGIN:
        return draw_begin(b, (ICDRAWBEGIN *)p1);
    case ICM_DRAW:
        return draw(b, (ICDRAW *)p1);
    case ICM_DRAW_WINDOW:
        if (p1) {
            RECT *r = (RECT *)p1;
            b->x = r->left;
            b->y = r->top;
            b->dx = r->right - r->left;
            b->dy = r->bottom - r->top;
        }
        return ICERR_OK;
    case ICM_DRAW_END:
    case ICM_DRAW_START:
    case ICM_DRAW_STOP:
    case ICM_DRAW_START_PLAY:
    case ICM_DRAW_STOP_PLAY:
    case ICM_DRAW_FLUSH:
    case ICM_DRAW_RENDERBUFFER:
    case ICM_DRAW_CHANGEPALETTE:
        return ICERR_OK;
    case ICM_DRAW_REALIZE:
        return 0;
    case ICM_DRAW_GETTIME:
        return ICERR_UNSUPPORTED;
    case ICM_GETBUFFERSWANTED:
        if (p1)
            *(DWORD *)p1 = 0;
        return ICERR_OK;
    /* the uncompressed handler passes frames through */
    case ICM_COMPRESS_QUERY:
        if (b->cls != CL_RGB || !p1 || class_of_format((BITMAPINFOHEADER *)p1) != CL_RGB)
            return ICERR_BADFORMAT;
        return ICERR_OK;
    case ICM_COMPRESS_GET_FORMAT: {
        BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)p1, *out = (BITMAPINFOHEADER *)p2;
        if (b->cls != CL_RGB || !in)
            return ICERR_BADFORMAT;
        if (!out)
            return vfw_bih_size(in);
        memcpy(out, in, vfw_bih_size(in));
        return ICERR_OK;
    }
    case ICM_COMPRESS_GET_SIZE: {
        BITMAPINFOHEADER *in = (BITMAPINFOHEADER *)p1;
        if (!in)
            return 0;
        int hh = in->biHeight < 0 ? -in->biHeight : in->biHeight;
        return vc_dib_stride(in->biWidth, in->biBitCount) * hh;
    }
    case ICM_COMPRESS_BEGIN:
    case ICM_COMPRESS_END:
        return b->cls == CL_RGB ? ICERR_OK : ICERR_UNSUPPORTED;
    case ICM_COMPRESS: {
        ICCOMPRESS *ic = (ICCOMPRESS *)p1;
        if (b->cls != CL_RGB || !ic || !ic->lpbiInput)
            return ICERR_UNSUPPORTED;
        int hh = ic->lpbiInput->biHeight < 0 ? -ic->lpbiInput->biHeight : ic->lpbiInput->biHeight;
        DWORD n = vc_dib_stride(ic->lpbiInput->biWidth, ic->lpbiInput->biBitCount) * hh;
        memcpy(ic->lpOutput, ic->lpInput, n);
        if (ic->lpbiOutput)
            ic->lpbiOutput->biSizeImage = n;
        if (ic->lpckid)
            *ic->lpckid = 'd' | ('b' << 8);         /* the "db" of an uncompressed frame chunk */
        if (ic->lpdwFlags)
            *ic->lpdwFlags = AVIIF_KEYFRAME;
        return ICERR_OK;
    }
    }
    if (msg >= DRV_USER)
        return ICERR_UNSUPPORTED;
    return 0;
}
