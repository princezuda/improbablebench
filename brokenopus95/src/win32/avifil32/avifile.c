/*
 * AVIFIL32: the AVI file and stream objects. Reading parses with the shared
 * win32/vidcore AVI parser (idx1, OpenDML indexes, or a movi scan); a WAV
 * file opens as a one-stream file. Writing produces an AVI 1.0 file with
 * uncompressed or pre-compressed samples: chunks go to disk as they are
 * written, and the header list and idx1 are completed on the last Release.
 */
#include "avi.h"

static HANDLE heap;

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        heap = GetProcessHeap();
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

void *av_alloc(size_t n) { return HeapAlloc(heap ? heap : GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
void *av_realloc(void *p, size_t n)
{
    if (!p)
        return av_alloc(n);
    return HeapReAlloc(heap ? heap : GetProcessHeap(), HEAP_ZERO_MEMORY, p, n ? n : 1);
}
void av_free(void *p)
{
    if (p)
        HeapFree(heap ? heap : GetProcessHeap(), 0, p);
}
void *vc_malloc(size_t n) { return av_alloc(n); }
void vc_free(void *p) { av_free(p); }

void av_w2a(const WCHAR *w, char *a, int n)
{
    if (!w) {
        a[0] = 0;
        return;
    }
    WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
}
void av_a2w(const char *a, WCHAR *w, int n)
{
    if (!a) {
        w[0] = 0;
        return;
    }
    MultiByteToWideChar(CP_ACP, 0, a, -1, w, n);
}

#include "../vidcore/avi.c"
#include "../vidcore/adpcm.c"

vu32 vc_dib_stride(int w, int bpp) { return ((vu32)(w * bpp + 31) / 32) * 4; }

/* the interface identifiers (00020020.. of the original) */
const GUID IID_IUnknown = { 0x00000000, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID IID_IAVIFile = { 0x00020020, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID IID_IAVIStream = { 0x00020021, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID IID_IAVIStreaming = { 0x00020022, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID IID_IGetFrame = { 0x00020023, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID IID_IAVIEditStream = { 0x00020024, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
const GUID CLSID_AVIFile = { 0x00020000, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

/* ------------------------------------------------------------------ file I/O */
int av_read_at(AVIFILEX *f, vu64 off, void *buf, DWORD n)
{
    EnterCriticalSection(&f->cs);
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    DWORD got = 0;
    if (SetFilePointerEx(f->h, li, NULL, FILE_BEGIN))
        ReadFile(f->h, buf, n, &got, NULL);
    LeaveCriticalSection(&f->cs);
    return (int)got;
}

static int io_read(void *ctx, vu64 off, void *buf, vu32 n) { return av_read_at(ctx, off, buf, n); }

static BOOL write_at(AVIFILEX *f, vu64 off, const void *buf, DWORD n)
{
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    DWORD put = 0;
    if (!SetFilePointerEx(f->h, li, NULL, FILE_BEGIN))
        return FALSE;
    return WriteFile(f->h, buf, n, &put, NULL) && put == n;
}

/* ------------------------------------------------------------------ WAV as a one-stream file */
static BOOL parse_wave(AVIFILEX *f)
{
    BYTE h[12];
    if (av_read_at(f, 0, h, 12) < 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        return FALSE;
    avi_file *a = &f->avi;
    memset(a, 0, sizeof *a);
    avi_stream *s = &a->s[0];
    vu64 off = 12;
    BOOL have_fmt = FALSE, have_data = FALSE;
    while (off + 8 <= f->io.size) {
        BYTE c[8];
        if (av_read_at(f, off, c, 8) < 8)
            break;
        DWORD sz = VC_RL32(c + 4);
        if (!memcmp(c, "fmt ", 4) && sz >= 14) {
            s->fmt = av_alloc(sz + 16);
            s->fmtlen = sz;
            av_read_at(f, off + 8, s->fmt, sz);
            have_fmt = TRUE;
        } else if (!memcmp(c, "data", 4)) {
            if (sz > f->io.size - off - 8)
                sz = (DWORD)(f->io.size - off - 8);
            s->chunks = av_alloc(sizeof(avi_chunk));
            s->chunks[0].off = off + 8;
            s->chunks[0].size = sz;
            s->chunks[0].flags = 0x10;
            s->nchunks = s->cap = 1;
            have_data = TRUE;
        }
        off += 8 + sz + (sz & 1);
    }
    if (!have_fmt || !have_data)
        return FALSE;
    vc_afmt af;
    vc_afmt_parse(&af, s->fmt, s->fmtlen);
    s->type = VC_FCC('a', 'u', 'd', 's');
    s->samplesize = af.block_align ? af.block_align : 1;
    s->scale = s->samplesize;
    s->rate = VC_RL32(s->fmt + 8) ? VC_RL32(s->fmt + 8) : 1;
    /* samples are blocks; rate/scale so that one block = its duration */
    s->scale = 1;
    s->rate = VC_RL32(s->fmt + 8) * (af.tag == 1 ? 1 : 1);
    if (af.tag != 1 && af.samples_per_block) {
        s->scale = af.samples_per_block;
        s->rate = af.rate;
    }
    s->nsamples = s->chunks[0].size / s->samplesize;
    s->length = s->nsamples;
    a->ns = 1;
    a->nstreams = 1;
    f->is_wave = TRUE;
    return TRUE;
}

/* ------------------------------------------------------------------ IAVIFile */
static HRESULT STDMETHODCALLTYPE f_qi(IAVIFile *This, REFIID riid, LPVOID *pp)
{
    if (!pp)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAVIFile)) {
        *pp = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *pp = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE f_addref(IAVIFile *This) { return InterlockedIncrement(&((AVIFILEX *)This)->ref); }

static void finish_write(AVIFILEX *f);

static ULONG STDMETHODCALLTYPE f_release(IAVIFile *This)
{
    AVIFILEX *f = (AVIFILEX *)This;
    LONG r = InterlockedDecrement(&f->ref);
    if (r > 0)
        return r;
    if (f->writing)
        finish_write(f);
    for (int i = 0; i < MAX_WSTREAMS; i++)
        if (f->streams[i]) {
            AVISTREAMX *s = f->streams[i];
            av_free(s->wfmt);
            s->wfmt = NULL;
            s->file = NULL;
            if (s->ref <= 0)
                av_free(s);
        }
    avi_free(&f->avi);
    av_free(f->idx);
    if (f->h != INVALID_HANDLE_VALUE)
        CloseHandle(f->h);
    DeleteCriticalSection(&f->cs);
    av_free(f);
    return 0;
}

static void stream_info(AVIFILEX *f, int i, AVISTREAMINFOW *si)
{
    avi_stream *s = &f->avi.s[i];
    memset(si, 0, sizeof *si);
    si->fccType = s->type;
    si->fccHandler = s->handler;
    si->dwFlags = s->flags;
    si->wPriority = (WORD)s->priority_lang;
    si->wLanguage = (WORD)(s->priority_lang >> 16);
    si->dwScale = s->scale;
    si->dwRate = s->rate;
    si->dwStart = s->start;
    si->dwLength = s->nsamples ? s->nsamples : s->length;
    si->dwInitialFrames = s->initial_frames;
    si->dwSuggestedBufferSize = s->bufsize;
    si->dwQuality = s->quality;
    si->dwSampleSize = s->samplesize;
    si->rcFrame.left = s->frame[0];
    si->rcFrame.top = s->frame[1];
    si->rcFrame.right = s->frame[2];
    si->rcFrame.bottom = s->frame[3];
    if (s->type == VC_FCC('v', 'i', 'd', 's') && s->fmt && s->fmtlen >= 12 && !si->rcFrame.right) {
        si->rcFrame.right = (LONG)VC_RL32(s->fmt + 4);
        LONG h = (LONG)VC_RL32(s->fmt + 8);
        si->rcFrame.bottom = h < 0 ? -h : h;
    }
    DWORD maxc = 0;
    for (vu32 k = 0; k < s->nchunks; k++)
        if (!(s->chunks[k].size & 0x80000000u) && s->chunks[k].size > maxc)
            maxc = s->chunks[k].size;
    if (si->dwSuggestedBufferSize < maxc)
        si->dwSuggestedBufferSize = maxc;
    for (vu32 k = 0; k < s->nchunks; k++)
        if (s->chunks[k].size & 0x80000000u)
            si->dwFormatChangeCount++;
    if (s->name[0])
        av_a2w(s->name, si->szName, 64);
    else {
        const char *n = s->type == VC_FCC('v', 'i', 'd', 's') ? "Video" : s->type == VC_FCC('a', 'u', 'd', 's') ? "Audio"
                                                                                                          : "Stream";
        char t[32];
        rtl_snprintf(t, sizeof t, "%s #%d", n, i + 1);
        av_a2w(t, si->szName, 64);
    }
}

static HRESULT STDMETHODCALLTYPE f_info(IAVIFile *This, AVIFILEINFOW *pfi, LONG lSize)
{
    AVIFILEX *f = (AVIFILEX *)This;
    if (!pfi)
        return AVIERR_BADPARAM;
    AVIFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    fi.dwStreams = f->writing ? f->nstreams : f->avi.ns;
    fi.dwCaps = AVIFILECAPS_CANREAD | (f->writing ? AVIFILECAPS_CANWRITE : 0) | AVIFILECAPS_ALLKEYFRAMES * 0;
    fi.dwMaxBytesPerSec = f->avi.max_bytes_per_sec;
    fi.dwFlags = f->avi.flags;
    fi.dwSuggestedBufferSize = f->avi.bufsize;
    fi.dwWidth = f->avi.width;
    fi.dwHeight = f->avi.height;
    fi.dwScale = f->avi.usec_per_frame ? f->avi.usec_per_frame : 1;
    fi.dwRate = 1000000;
    fi.dwLength = f->avi.total_frames;
    if (!f->writing) {
        /* the longest stream, in the file's time scale */
        for (int i = 0; i < f->avi.ns; i++) {
            AVISTREAMINFOW si;
            stream_info(f, i, &si);
            if (si.dwRate && fi.dwScale) {
                vu64 us = (vu64)si.dwLength * si.dwScale * 1000000 / si.dwRate;
                DWORD len = (DWORD)(us / fi.dwScale);
                if (len > fi.dwLength)
                    fi.dwLength = len;
            }
            if (si.dwSuggestedBufferSize > fi.dwSuggestedBufferSize)
                fi.dwSuggestedBufferSize = si.dwSuggestedBufferSize;
            if (si.fccType == streamtypeVIDEO && !fi.dwWidth) {
                fi.dwWidth = si.rcFrame.right - si.rcFrame.left;
                fi.dwHeight = si.rcFrame.bottom - si.rcFrame.top;
            }
        }
    }
    av_a2w(f->is_wave ? "Wave file" : "AVI file", fi.szFileType, 64);
    memcpy(pfi, &fi, lSize < (LONG)sizeof fi ? lSize : (LONG)sizeof fi);
    return lSize < (LONG)sizeof fi ? AVIERR_BUFFERTOOSMALL : S_OK;
}

static AVISTREAMX *make_stream(AVIFILEX *f, int i)
{
    if (f->streams[i]) {
        f->streams[i]->lpVtbl->AddRef((IAVIStream *)f->streams[i]);
        return f->streams[i];
    }
    AVISTREAMX *s = av_alloc(sizeof *s);
    if (!s)
        return NULL;
    s->lpVtbl = &av_stream_vtbl;
    s->ref = 1;
    s->file = f;
    s->index = i;
    if (!f->writing) {
        s->s = &f->avi.s[i];
        stream_info(f, i, &s->info);
    }
    f->streams[i] = s;
    /* a stream keeps its file alive */
    f->lpVtbl->AddRef((IAVIFile *)f);
    return s;
}

static HRESULT STDMETHODCALLTYPE f_getstream(IAVIFile *This, PAVISTREAM *pp, DWORD fccType, LONG lParam)
{
    AVIFILEX *f = (AVIFILEX *)This;
    if (!pp)
        return AVIERR_BADPARAM;
    *pp = NULL;
    int n = f->writing ? f->nstreams : f->avi.ns;
    int want = (int)lParam;
    for (int i = 0; i < n; i++) {
        DWORD t = f->writing ? f->streams[i]->info.fccType : f->avi.s[i].type;
        if (fccType && t != fccType)
            continue;
        if (want-- > 0)
            continue;
        AVISTREAMX *s = make_stream(f, i);
        if (!s)
            return AVIERR_MEMORY;
        *pp = (PAVISTREAM)s;
        return S_OK;
    }
    return AVIERR_NODATA;
}

static HRESULT STDMETHODCALLTYPE f_createstream(IAVIFile *This, PAVISTREAM *pp, AVISTREAMINFOW *psi)
{
    AVIFILEX *f = (AVIFILEX *)This;
    if (!pp || !psi)
        return AVIERR_BADPARAM;
    if (!f->writing)
        return AVIERR_READONLY;
    if (f->nstreams >= MAX_WSTREAMS)
        return AVIERR_UNSUPPORTED;
    int i = f->nstreams++;
    AVISTREAMX *s = av_alloc(sizeof *s);
    if (!s)
        return AVIERR_MEMORY;
    s->lpVtbl = &av_stream_vtbl;
    s->ref = 1;
    s->file = f;
    s->index = i;
    s->info = *psi;
    s->info.dwLength = 0;
    if (!s->info.dwScale)
        s->info.dwScale = 1;
    if (!s->info.dwRate)
        s->info.dwRate = 15;
    f->streams[i] = s;
    f->lpVtbl->AddRef((IAVIFile *)f);
    *pp = (PAVISTREAM)s;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE f_writedata(IAVIFile *This, DWORD ckid, LPVOID lpData, LONG cbData)
{
    return AVIERR_UNSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE f_readdata(IAVIFile *This, DWORD ckid, LPVOID lpData, LONG *lpcbData)
{
    return AVIERR_NODATA;
}

static HRESULT STDMETHODCALLTYPE f_endrecord(IAVIFile *This) { return S_OK; }
static HRESULT STDMETHODCALLTYPE f_deletestream(IAVIFile *This, DWORD fccType, LONG lParam) { return AVIERR_UNSUPPORTED; }

static IAVIFileVtbl file_vtbl = { f_qi, f_addref, f_release, f_info, f_getstream, f_createstream,
                                  f_writedata, f_readdata, f_endrecord, f_deletestream };

/* ------------------------------------------------------------------ writing */
#define HEADER_SPACE 8192

static void put32(BYTE *p, vu32 v)
{
    p[0] = (BYTE)v;
    p[1] = (BYTE)(v >> 8);
    p[2] = (BYTE)(v >> 16);
    p[3] = (BYTE)(v >> 24);
}

typedef struct {
    BYTE *p;
    DWORD n, cap;
} wbuf;

static void wb_put(wbuf *b, const void *d, DWORD n)
{
    if (b->n + n > b->cap) {
        DWORD nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->n + n)
            nc *= 2;
        b->p = av_realloc(b->p, nc);
        b->cap = nc;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void wb_fcc(wbuf *b, const char *s) { wb_put(b, s, 4); }
static void wb_u32(wbuf *b, vu32 v)
{
    BYTE t[4];
    put32(t, v);
    wb_put(b, t, 4);
}
static DWORD wb_begin(wbuf *b, const char *id, const char *list)
{
    wb_fcc(b, id);
    DWORD at = b->n;
    wb_u32(b, 0);
    if (list)
        wb_fcc(b, list);
    return at;
}
static void wb_end(wbuf *b, DWORD at)
{
    put32(b->p + at, b->n - at - 4);
    if (b->n & 1) {
        BYTE z = 0;
        wb_put(b, &z, 1);
    }
}

HRESULT av_write_chunk(AVIFILEX *f, int stream, DWORD two, const void *data, DWORD size, DWORD flags)
{
    BYTE hdr[8];
    vu32 ckid = ('0' + stream / 10) | (('0' + stream % 10) << 8) | ((vu32)two << 16);
    put32(hdr, ckid);
    put32(hdr + 4, size);
    EnterCriticalSection(&f->cs);
    vu64 at = f->wpos;
    BOOL ok = write_at(f, at, hdr, 8) && (!size || write_at(f, at + 8, data, size));
    if (ok && (size & 1)) {
        BYTE z = 0;
        ok = write_at(f, at + 8 + size, &z, 1);
    }
    if (ok) {
        f->wpos = at + 8 + size + (size & 1);
        if (f->nidx == f->capidx) {
            f->capidx = f->capidx ? f->capidx * 2 : 256;
            f->idx = av_realloc(f->idx, sizeof(widx) * f->capidx);
        }
        widx *e = &f->idx[f->nidx++];
        e->ckid = ckid;
        e->flags = flags;
        e->off = (vu32)(at - f->movi_fourcc);
        e->size = size;
    }
    LeaveCriticalSection(&f->cs);
    return ok ? S_OK : AVIERR_FILEWRITE;
}

static void finish_write(AVIFILEX *f)
{
    /* idx1 after the movi data */
    wbuf ix = { 0 };
    DWORD a = wb_begin(&ix, "idx1", NULL);
    for (int i = 0; i < f->nidx; i++) {
        wb_u32(&ix, f->idx[i].ckid);
        wb_u32(&ix, f->idx[i].flags);
        wb_u32(&ix, f->idx[i].off);
        wb_u32(&ix, f->idx[i].size);
    }
    wb_end(&ix, a);
    vu64 movi_end = f->wpos;
    write_at(f, movi_end, ix.p, ix.n);
    vu64 file_end = movi_end + ix.n;
    av_free(ix.p);
    /* the header list, padded with JUNK up to the movi list */
    wbuf h = { 0 };
    wb_fcc(&h, "RIFF");
    wb_u32(&h, (vu32)(file_end - 8));
    wb_fcc(&h, "AVI ");
    DWORD hdrl = wb_begin(&h, "LIST", "hdrl");
    DWORD usec = 66667, width = 0, height = 0, frames = 0, maxbuf = 0;
    for (int i = 0; i < f->nstreams; i++) {
        AVISTREAMX *s = f->streams[i];
        if (s->info.fccType == streamtypeVIDEO && s->info.dwRate) {
            usec = (DWORD)((vu64)s->info.dwScale * 1000000 / s->info.dwRate);
            frames = s->wlen;
            if (s->wfmt && s->wfmtlen >= 12) {
                width = VC_RL32(s->wfmt + 4);
                LONG hh = (LONG)VC_RL32(s->wfmt + 8);
                height = hh < 0 ? -hh : hh;
            }
        }
        if (s->maxchunk > maxbuf)
            maxbuf = s->maxchunk;
    }
    DWORD avih = wb_begin(&h, "avih", NULL);
    wb_u32(&h, usec);
    wb_u32(&h, 0);
    wb_u32(&h, 0);
    wb_u32(&h, AVIF_HASINDEX);
    wb_u32(&h, frames);
    wb_u32(&h, 0);
    wb_u32(&h, f->nstreams);
    wb_u32(&h, maxbuf);
    wb_u32(&h, width);
    wb_u32(&h, height);
    for (int i = 0; i < 4; i++)
        wb_u32(&h, 0);
    wb_end(&h, avih);
    for (int i = 0; i < f->nstreams; i++) {
        AVISTREAMX *s = f->streams[i];
        DWORD strl = wb_begin(&h, "LIST", "strl");
        DWORD strh = wb_begin(&h, "strh", NULL);
        wb_u32(&h, s->info.fccType);
        wb_u32(&h, s->info.fccHandler);
        wb_u32(&h, s->info.dwFlags);
        wb_u32(&h, s->info.wPriority | ((vu32)s->info.wLanguage << 16));
        wb_u32(&h, s->info.dwInitialFrames);
        wb_u32(&h, s->info.dwScale);
        wb_u32(&h, s->info.dwRate);
        wb_u32(&h, s->info.dwStart);
        wb_u32(&h, s->wlen);
        wb_u32(&h, s->maxchunk);
        wb_u32(&h, s->info.dwQuality);
        wb_u32(&h, s->info.dwSampleSize);
        BYTE rc[8];
        rc[0] = (BYTE)s->info.rcFrame.left; rc[1] = (BYTE)(s->info.rcFrame.left >> 8);
        rc[2] = (BYTE)s->info.rcFrame.top; rc[3] = (BYTE)(s->info.rcFrame.top >> 8);
        rc[4] = (BYTE)s->info.rcFrame.right; rc[5] = (BYTE)(s->info.rcFrame.right >> 8);
        rc[6] = (BYTE)s->info.rcFrame.bottom; rc[7] = (BYTE)(s->info.rcFrame.bottom >> 8);
        wb_put(&h, rc, 8);
        wb_end(&h, strh);
        DWORD strf = wb_begin(&h, "strf", NULL);
        if (s->wfmt)
            wb_put(&h, s->wfmt, s->wfmtlen);
        wb_end(&h, strf);
        if (s->info.szName[0]) {
            char n[64];
            av_w2a(s->info.szName, n, sizeof n);
            DWORD strn = wb_begin(&h, "strn", NULL);
            wb_put(&h, n, lstrlenA(n) + 1);
            wb_end(&h, strn);
        }
        wb_end(&h, strl);
    }
    wb_end(&h, hdrl);
    /* JUNK to fill the reserved space, then the movi LIST header */
    DWORD movi_hdr = (DWORD)(f->movi_fourcc - 8);      /* 'LIST' of movi */
    if (h.n + 8 <= movi_hdr) {
        DWORD junk = movi_hdr - h.n - 8;
        wb_fcc(&h, "JUNK");
        wb_u32(&h, junk);
        BYTE *z = av_alloc(junk + 1);
        wb_put(&h, z, junk);
        av_free(z);
    }
    wb_fcc(&h, "LIST");
    wb_u32(&h, (vu32)(movi_end - f->movi_fourcc));
    wb_fcc(&h, "movi");
    if (h.n == f->movi_fourcc + 4)
        write_at(f, 0, h.p, h.n);
    av_free(h.p);
    SetFilePointer(f->h, (LONG)file_end, NULL, FILE_BEGIN);
    SetEndOfFile(f->h);
}

/* ------------------------------------------------------------------ open */
HRESULT av_open(AVIFILEX **out, const char *path, UINT mode)
{
    *out = NULL;
    BOOL create = (mode & OF_CREATE) != 0;
    BOOL write = create || (mode & (OF_WRITE | OF_READWRITE));
    AVIFILEX *f = av_alloc(sizeof *f);
    if (!f)
        return AVIERR_MEMORY;
    f->lpVtbl = &file_vtbl;
    f->ref = 1;
    InitializeCriticalSection(&f->cs);
    if (create) {
        f->h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f->h == INVALID_HANDLE_VALUE) {
            DeleteCriticalSection(&f->cs);
            av_free(f);
            return AVIERR_FILEOPEN;
        }
        f->writing = TRUE;
        f->movi_fourcc = HEADER_SPACE + 8;       /* 'LIST' size 'movi' at HEADER_SPACE */
        f->wpos = f->movi_fourcc + 4;
        *out = f;
        return S_OK;
    }
    f->h = CreateFileA(path, write ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (f->h == INVALID_HANDLE_VALUE) {
        DeleteCriticalSection(&f->cs);
        av_free(f);
        return AVIERR_FILEOPEN;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f->h, &sz))
        sz.QuadPart = GetFileSize(f->h, NULL);
    f->io.read = io_read;
    f->io.ctx = f;
    f->io.size = (vu64)sz.QuadPart;
    if (!avi_parse(&f->avi, &f->io) && !parse_wave(f)) {
        CloseHandle(f->h);
        DeleteCriticalSection(&f->cs);
        av_free(f);
        return AVIERR_BADFORMAT;
    }
    f->parsed = TRUE;
    *out = f;
    return S_OK;
}
