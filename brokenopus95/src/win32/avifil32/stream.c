/*
 * IAVIStream: sample reads (one chunk per video frame; audio in blocks that
 * may span chunks), key frame search, formats (with the palette changes of
 * '##pc' chunks applied up to the requested frame) and writing.
 */
#include "avi.h"

HRESULT av_write_chunk(AVIFILEX *f, int stream, DWORD two, const void *data, DWORD size, DWORD flags);

#define PC_FLAG 0x80000000u

static BOOL is_video(AVISTREAMX *s) { return s->info.fccType == streamtypeVIDEO; }

/* bytes per sample for a sample-sized stream (audio), 0 for one chunk per sample */
static DWORD sample_bytes(AVISTREAMX *s)
{
    if (!s->s)
        return s->info.dwSampleSize;
    if (s->s->samplesize)
        return s->s->samplesize;
    if (s->s->type == VC_FCC('a', 'u', 'd', 's') && s->s->fmt && s->s->fmtlen >= 14 && VC_RL16(s->s->fmt) == 1)
        return VC_RL16(s->s->fmt + 12) ? VC_RL16(s->s->fmt + 12) : 1;
    return 0;
}

static HRESULT STDMETHODCALLTYPE s_qi(IAVIStream *This, REFIID riid, LPVOID *pp)
{
    if (!pp)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAVIStream)) {
        *pp = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *pp = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE s_addref(IAVIStream *This) { return InterlockedIncrement(&((AVISTREAMX *)This)->ref); }

static ULONG STDMETHODCALLTYPE s_release(IAVIStream *This)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    LONG r = InterlockedDecrement(&s->ref);
    if (r > 0)
        return r;
    AVIFILEX *f = s->file;
    if (f && !f->writing) {
        f->streams[s->index] = NULL;
        av_free(s);
        f->lpVtbl->Release((IAVIFile *)f);
        return 0;
    }
    /* a written stream stays with its file until the file is finished */
    if (f) {
        s->ref = 0;
        f->lpVtbl->Release((IAVIFile *)f);
    } else {
        av_free(s->wfmt);
        av_free(s);
    }
    return 0;
}

static HRESULT STDMETHODCALLTYPE s_create(IAVIStream *This, LPARAM p1, LPARAM p2) { return AVIERR_UNSUPPORTED; }

static HRESULT STDMETHODCALLTYPE s_info(IAVIStream *This, AVISTREAMINFOW *psi, LONG lSize)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!psi)
        return AVIERR_BADPARAM;
    AVISTREAMINFOW i = s->info;
    if (s->file && s->file->writing)
        i.dwLength = s->wlen;
    memcpy(psi, &i, lSize < (LONG)sizeof i ? lSize : (LONG)sizeof i);
    return lSize < (LONG)sizeof i ? AVIERR_BUFFERTOOSMALL : S_OK;
}

static LONG STDMETHODCALLTYPE s_findsample(IAVIStream *This, LONG lPos, LONG lFlags)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!s->s) {
        if (lPos < 0 || lPos >= s->wlen)
            return -1;
        return lPos;
    }
    avi_stream *st = s->s;
    LONG n = (LONG)st->nsamples;
    if (lFlags & FIND_FROM_START)
        lPos = 0;
    if (lPos < 0) {
        if (lFlags & FIND_NEXT)
            lPos = 0;
        else
            return -1;
    }
    if (lPos >= n) {
        if (lFlags & FIND_PREV)
            lPos = n - 1;
        else
            return -1;
    }
    LONG found = lPos;
    DWORD ret = lFlags & FIND_RET;
    if ((lFlags & FIND_TYPE) == FIND_KEY) {
        if (lFlags & FIND_NEXT) {
            vu32 k = avi_next_key(st, (vu32)lPos);
            if (k >= st->nsamples)
                return -1;
            found = (LONG)k;
        } else {
            found = (LONG)avi_prev_key(st, (vu32)lPos);
        }
    } else if ((lFlags & FIND_TYPE) == FIND_FORMAT) {
        /* the last format change at or before (or the next after) lPos */
        LONG best = (lFlags & FIND_NEXT) ? -1 : 0;
        for (vu32 k = 0; k < st->nchunks; k++) {
            if (!(st->chunks[k].size & PC_FLAG))
                continue;
            LONG at = (LONG)st->chunks[k].start;
            if ((lFlags & FIND_NEXT) ? at >= lPos : at <= lPos) {
                best = at;
                if (lFlags & FIND_NEXT)
                    break;
            }
        }
        if (best < 0)
            return -1;
        found = best;
    }
    if (ret == FIND_POS)
        return found;
    int c = avi_find_chunk(st, (vu32)found);
    if (c < 0)
        return -1;
    if (ret == FIND_LENGTH || ret == FIND_SIZE)
        return (LONG)(st->chunks[c].size & ~PC_FLAG);
    if (ret == FIND_OFFSET)
        return (LONG)st->chunks[c].off;
    if (ret == FIND_INDEX)
        return c;
    return found;
}

/* the stream format at a position, with palette changes applied */
void av_format_at(AVISTREAMX *s, LONG pos, BYTE *out, LONG *len)
{
    avi_stream *st = s->s;
    memcpy(out, st->fmt, st->fmtlen);
    *len = (LONG)st->fmtlen;
    if (st->type != VC_FCC('v', 'i', 'd', 's') || st->fmtlen < 40)
        return;
    BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)out;
    if (bi->biBitCount > 8)
        return;
    RGBQUAD *pal = (RGBQUAD *)(out + bi->biSize);
    DWORD ncol = bi->biClrUsed ? bi->biClrUsed : (1u << bi->biBitCount);
    for (vu32 k = 0; k < st->nchunks; k++) {
        avi_chunk *c = &st->chunks[k];
        if (!(c->size & PC_FLAG))
            continue;
        if ((LONG)c->start > pos)
            break;
        BYTE buf[4 + 256 * 4];
        DWORD n = c->size & ~PC_FLAG;
        if (n > sizeof buf)
            n = sizeof buf;
        if (av_read_at(s->file, c->off, buf, n) < 4)
            continue;
        int first = buf[0], cnt = buf[1] ? buf[1] : 256;
        for (int i = 0; i < cnt && 4 + i * 4 + 3 < (int)n; i++) {
            int e = first + i;
            if (e >= 256)
                break;
            pal[e].rgbRed = buf[4 + i * 4];
            pal[e].rgbGreen = buf[5 + i * 4];
            pal[e].rgbBlue = buf[6 + i * 4];
            pal[e].rgbReserved = 0;
            if ((DWORD)e >= ncol) {
                ncol = e + 1;
                bi->biClrUsed = ncol;
            }
        }
    }
}

static HRESULT STDMETHODCALLTYPE s_readformat(IAVIStream *This, LONG lPos, LPVOID lpFormat, LONG *lpcbFormat)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!lpcbFormat)
        return AVIERR_BADPARAM;
    if (!s->s) {
        if (!s->wfmt)
            return AVIERR_NODATA;
        if (lpFormat)
            memcpy(lpFormat, s->wfmt, *lpcbFormat < s->wfmtlen ? *lpcbFormat : s->wfmtlen);
        *lpcbFormat = s->wfmtlen;
        return S_OK;
    }
    avi_stream *st = s->s;
    if (!st->fmt)
        return AVIERR_NODATA;
    LONG need = (LONG)st->fmtlen;
    /* 8-bit video formats may have grown a palette through palette changes */
    if (st->type == VC_FCC('v', 'i', 'd', 's') && st->fmtlen >= 40 && VC_RL16(st->fmt + 14) <= 8 &&
        need < 40 + 1024)
        need = 40 + 1024;
    if (!lpFormat) {
        *lpcbFormat = need;
        return S_OK;
    }
    BYTE *tmp = av_alloc(st->fmtlen + 1024 + 64);
    LONG len;
    av_format_at(s, lPos, tmp, &len);
    if (st->type == VC_FCC('v', 'i', 'd', 's') && len >= 40 && VC_RL16(tmp + 14) <= 8) {
        BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)tmp;
        DWORD n = bi->biClrUsed ? bi->biClrUsed : (1u << bi->biBitCount);
        len = (LONG)(bi->biSize + n * 4);
    }
    memcpy(lpFormat, tmp, *lpcbFormat < len ? *lpcbFormat : len);
    HRESULT r = *lpcbFormat < len ? AVIERR_BUFFERTOOSMALL : S_OK;
    *lpcbFormat = len;
    av_free(tmp);
    return r;
}

static HRESULT STDMETHODCALLTYPE s_setformat(IAVIStream *This, LONG lPos, LPVOID lpFormat, LONG cbFormat)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!s->file || !s->file->writing)
        return AVIERR_READONLY;
    if (!lpFormat || cbFormat <= 0)
        return AVIERR_BADPARAM;
    if (s->wfmt && s->wlen > 0) {
        /* a palette change in an 8-bit stream: write it as a '##pc' chunk */
        const BITMAPINFOHEADER *bi = lpFormat;
        if (is_video(s) && bi->biBitCount == 8 && cbFormat >= (LONG)(bi->biSize + 1024)) {
            BYTE pc[4 + 1024];
            pc[0] = 0;
            pc[1] = 0;
            pc[2] = pc[3] = 0;
            const RGBQUAD *q = (const RGBQUAD *)((const BYTE *)lpFormat + bi->biSize);
            for (int i = 0; i < 256; i++) {
                pc[4 + i * 4] = q[i].rgbRed;
                pc[5 + i * 4] = q[i].rgbGreen;
                pc[6 + i * 4] = q[i].rgbBlue;
                pc[7 + i * 4] = 0;
            }
            return av_write_chunk(s->file, s->index, 'p' | ('c' << 8), pc, sizeof pc, AVIIF_NOTIME);
        }
        return AVIERR_UNSUPPORTED;
    }
    av_free(s->wfmt);
    s->wfmt = av_alloc(cbFormat);
    if (!s->wfmt)
        return AVIERR_MEMORY;
    memcpy(s->wfmt, lpFormat, cbFormat);
    s->wfmtlen = cbFormat;
    if (is_video(s) && cbFormat >= 12 && !s->info.rcFrame.right) {
        const BITMAPINFOHEADER *bi = lpFormat;
        s->info.rcFrame.right = bi->biWidth;
        s->info.rcFrame.bottom = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    }
    return S_OK;
}

HRESULT av_stream_read(AVISTREAMX *s, LONG lStart, LONG lSamples, LPVOID lpBuffer, LONG cbBuffer, LONG *plBytes,
                       LONG *plSamples)
{
    if (plBytes)
        *plBytes = 0;
    if (plSamples)
        *plSamples = 0;
    if (!s->s || !s->file)
        return AVIERR_NODATA;
    avi_stream *st = s->s;
    if (lStart < 0 || (vu32)lStart >= st->nsamples)
        return AVIERR_BADPARAM;
    DWORD sb = sample_bytes(s);
    if (!sb) {
        /* one chunk per sample */
        int c = avi_find_chunk(st, (vu32)lStart);
        if (c < 0)
            return AVIERR_NODATA;
        DWORD n = st->chunks[c].size;
        if (plSamples)
            *plSamples = 1;
        if (plBytes)
            *plBytes = (LONG)n;
        if (!lpBuffer)
            return S_OK;
        if ((DWORD)cbBuffer < n)
            return AVIERR_BUFFERTOOSMALL;
        if (n && av_read_at(s->file, st->chunks[c].off, lpBuffer, n) != (int)n)
            return AVIERR_FILEREAD;
        return S_OK;
    }
    /* sample-sized data (audio): may cross chunks */
    LONG want = lSamples;
    if (want == AVISTREAMREAD_CONVENIENT || want <= 0) {
        int c = avi_find_chunk(st, (vu32)lStart);
        if (c < 0)
            return AVIERR_NODATA;
        want = (LONG)(st->chunks[c].start + st->chunks[c].size / sb) - lStart;
        if (want <= 0)
            want = 1;
    }
    if ((vu32)(lStart + want) > st->nsamples)
        want = (LONG)st->nsamples - lStart;
    if (!lpBuffer) {
        if (plBytes)
            *plBytes = want * (LONG)sb;
        if (plSamples)
            *plSamples = want;
        return S_OK;
    }
    if (cbBuffer / (LONG)sb < want)
        want = cbBuffer / (LONG)sb;
    if (want <= 0)
        return AVIERR_BUFFERTOOSMALL;
    LONG done = 0;
    BYTE *out = lpBuffer;
    int c = avi_find_chunk(st, (vu32)lStart);
    while (done < want && c >= 0 && c < (int)st->nchunks) {
        avi_chunk *ch = &st->chunks[c];
        if (ch->size & PC_FLAG) {
            c++;
            continue;
        }
        LONG in_chunk = (LONG)(ch->size / sb);
        LONG skip = lStart + done - (LONG)ch->start;
        if (skip < 0)
            skip = 0;
        LONG take = in_chunk - skip;
        if (take > want - done)
            take = want - done;
        if (take > 0) {
            if (av_read_at(s->file, ch->off + (vu64)skip * sb, out + done * sb, take * sb) != (int)(take * sb))
                break;
            done += take;
        }
        c++;
    }
    if (plBytes)
        *plBytes = done * (LONG)sb;
    if (plSamples)
        *plSamples = done;
    return done ? S_OK : AVIERR_FILEREAD;
}

static HRESULT STDMETHODCALLTYPE s_read(IAVIStream *This, LONG lStart, LONG lSamples, LPVOID lpBuffer, LONG cbBuffer,
                                        LONG *plBytes, LONG *plSamples)
{
    return av_stream_read((AVISTREAMX *)This, lStart, lSamples, lpBuffer, cbBuffer, plBytes, plSamples);
}

static HRESULT STDMETHODCALLTYPE s_write(IAVIStream *This, LONG lStart, LONG lSamples, LPVOID lpBuffer, LONG cbBuffer,
                                         DWORD dwFlags, LONG *plSampWritten, LONG *plBytesWritten)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!s->file || !s->file->writing)
        return AVIERR_READONLY;
    if (!s->wfmt)
        return AVIERR_UNSUPPORTED;      /* SetFormat first */
    /* gaps (lStart past the end) are filled with empty chunks */
    while (lStart > s->wlen && is_video(s)) {
        av_write_chunk(s->file, s->index, 'd' | ('b' << 8), NULL, 0, 0);
        s->wlen++;
    }
    DWORD two;
    if (is_video(s)) {
        const BITMAPINFOHEADER *bi = (const BITMAPINFOHEADER *)s->wfmt;
        two = (bi->biCompression == BI_RGB || bi->biCompression == BI_BITFIELDS) ? ('d' | ('b' << 8))
                                                                                  : ('d' | ('c' << 8));
    } else if (s->info.fccType == streamtypeAUDIO) {
        two = 'w' | ('b' << 8);
    } else {
        two = 't' | ('x' << 8);
    }
    HRESULT r = av_write_chunk(s->file, s->index, two, lpBuffer, cbBuffer, dwFlags & AVIIF_KEYFRAME);
    if (FAILED(r))
        return r;
    LONG n = lSamples > 0 ? lSamples : 1;
    s->wlen += n;
    if ((DWORD)cbBuffer > s->maxchunk)
        s->maxchunk = cbBuffer;
    if (plSampWritten)
        *plSampWritten = n;
    if (plBytesWritten)
        *plBytesWritten = cbBuffer;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE s_delete(IAVIStream *This, LONG lStart, LONG lSamples) { return AVIERR_UNSUPPORTED; }

static HRESULT STDMETHODCALLTYPE s_readdata(IAVIStream *This, DWORD fcc, LPVOID lp, LONG *lpcb)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!lpcb)
        return AVIERR_BADPARAM;
    /* 'strd' codec data is not kept; the stream name is */
    if (fcc == mmioFOURCC('s', 't', 'r', 'n') && s->s && s->s->name[0]) {
        LONG n = lstrlenA(s->s->name) + 1;
        if (lp)
            memcpy(lp, s->s->name, *lpcb < n ? *lpcb : n);
        *lpcb = n;
        return S_OK;
    }
    *lpcb = 0;
    return AVIERR_NODATA;
}

static HRESULT STDMETHODCALLTYPE s_writedata(IAVIStream *This, DWORD fcc, LPVOID lp, LONG cb) { return AVIERR_UNSUPPORTED; }

static HRESULT STDMETHODCALLTYPE s_setinfo(IAVIStream *This, AVISTREAMINFOW *lpInfo, LONG cbInfo)
{
    AVISTREAMX *s = (AVISTREAMX *)This;
    if (!lpInfo)
        return AVIERR_BADPARAM;
    if (s->file && s->file->writing) {
        DWORD len = s->info.dwLength;
        memcpy(&s->info, lpInfo, cbInfo < (LONG)sizeof s->info ? cbInfo : (LONG)sizeof s->info);
        s->info.dwLength = len;
        return S_OK;
    }
    return AVIERR_READONLY;
}

IAVIStreamVtbl av_stream_vtbl = { s_qi,     s_addref, s_release, s_create, s_info,     s_findsample, s_readformat,
                                  s_setformat, s_read, s_write,  s_delete, s_readdata, s_writedata, s_setinfo };
