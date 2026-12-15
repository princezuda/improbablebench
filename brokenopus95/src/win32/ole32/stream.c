/* IStream and ILockBytes over a global memory handle
 * (CreateStreamOnHGlobal, CreateILockBytesOnHGlobal). */
#include "ole.h"

/* the memory both objects share; clones of a stream share one block */
typedef struct {
    LONG refs;
    HGLOBAL h;
    ULONG size; /* logical size (the block may be larger) */
    BOOL delete_on_release;
} HGBLOCK;

static HGBLOCK *block_new(HGLOBAL h, BOOL del)
{
    HGBLOCK *b = ole_alloc(sizeof *b);
    if (!b)
        return NULL;
    b->refs = 1;
    b->delete_on_release = del;
    if (!h) {
        h = GlobalAlloc(GMEM_MOVEABLE | GMEM_NODISCARD | GMEM_SHARE, 0);
        if (!h) {
            ole_free(b);
            return NULL;
        }
        b->size = 0;
    } else
        b->size = (ULONG)GlobalSize(h);
    b->h = h;
    return b;
}
static void block_release(HGBLOCK *b)
{
    if (InterlockedDecrement(&b->refs) == 0) {
        if (b->delete_on_release)
            GlobalFree(b->h);
        ole_free(b);
    }
}
static HRESULT block_resize(HGBLOCK *b, ULONG n)
{
    if (n > GlobalSize(b->h)) {
        HGLOBAL nh = GlobalReAlloc(b->h, n, GMEM_MOVEABLE);
        if (!nh)
            return E_OUTOFMEMORY;
        b->h = nh;
    }
    b->size = n;
    return S_OK;
}
static HRESULT block_read(HGBLOCK *b, ULONG pos, void *out, ULONG n, ULONG *got)
{
    ULONG k = pos >= b->size ? 0 : (b->size - pos < n ? b->size - pos : n);
    if (k) {
        BYTE *p = GlobalLock(b->h);
        if (!p)
            return E_OUTOFMEMORY;
        memcpy(out, p + pos, k);
        GlobalUnlock(b->h);
    }
    if (got)
        *got = k;
    return S_OK;
}
static HRESULT block_write(HGBLOCK *b, ULONG pos, const void *in, ULONG n, ULONG *put)
{
    if (put)
        *put = 0;
    if (!n)
        return S_OK;
    if (pos + n > b->size) {
        HRESULT hr = block_resize(b, pos + n);
        if (FAILED(hr))
            return STG_E_MEDIUMFULL;
    }
    BYTE *p = GlobalLock(b->h);
    if (!p)
        return E_OUTOFMEMORY;
    memcpy(p + pos, in, n);
    GlobalUnlock(b->h);
    if (put)
        *put = n;
    return S_OK;
}

/* ------------------------------------------------------------------ IStream */
typedef struct {
    IStream s;
    LONG refs;
    HGBLOCK *b;
    ULONG pos;
} HGSTREAM;

#define HS(x) ((HGSTREAM *)(x))
static IStreamVtbl hs_vtbl;

static HRESULT WINAPI hs_qi(IStream *s, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IStream) || IsEqualIID(riid, &IID_ISequentialStream)) {
        *out = s;
        s->lpVtbl->AddRef(s);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI hs_addref(IStream *s) { return InterlockedIncrement(&HS(s)->refs); }
static ULONG WINAPI hs_release(IStream *s)
{
    LONG r = InterlockedDecrement(&HS(s)->refs);
    if (!r) {
        block_release(HS(s)->b);
        ole_free(s);
    }
    return r;
}
static HRESULT WINAPI hs_read(IStream *s, void *out, ULONG n, ULONG *got)
{
    ULONG k = 0;
    if (!out)
        return STG_E_INVALIDPOINTER;
    HRESULT hr = block_read(HS(s)->b, HS(s)->pos, out, n, &k);
    HS(s)->pos += k;
    if (got)
        *got = k;
    return hr;
}
static HRESULT WINAPI hs_write(IStream *s, const void *in, ULONG n, ULONG *put)
{
    ULONG k = 0;
    if (!in)
        return STG_E_INVALIDPOINTER;
    HRESULT hr = block_write(HS(s)->b, HS(s)->pos, in, n, &k);
    HS(s)->pos += k;
    if (put)
        *put = k;
    return hr;
}
static HRESULT WINAPI hs_seek(IStream *s, LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *newpos)
{
    long long base;
    switch (origin) {
    case STREAM_SEEK_SET: base = 0; break;
    case STREAM_SEEK_CUR: base = HS(s)->pos; break;
    case STREAM_SEEK_END: base = HS(s)->b->size; break;
    default: return STG_E_SEEKERROR;
    }
    long long np = base + move.QuadPart;
    if (np < 0 || np > 0xFFFFFFFFll)
        return STG_E_SEEKERROR;
    HS(s)->pos = (ULONG)np;
    if (newpos)
        newpos->QuadPart = np;
    return S_OK;
}
static HRESULT WINAPI hs_setsize(IStream *s, ULARGE_INTEGER n)
{
    if (n.HighPart)
        return STG_E_MEDIUMFULL;
    return block_resize(HS(s)->b, n.LowPart);
}
static HRESULT WINAPI hs_copyto(IStream *s, IStream *dst, ULARGE_INTEGER n, ULARGE_INTEGER *read, ULARGE_INTEGER *written)
{
    BYTE buf[4096];
    unsigned long long left = n.QuadPart, rd = 0, wr = 0;
    HRESULT hr = S_OK;
    if (!dst)
        return STG_E_INVALIDPOINTER;
    while (left) {
        ULONG want = left > sizeof buf ? sizeof buf : (ULONG)left, got = 0, put = 0;
        hr = hs_read(s, buf, want, &got);
        if (FAILED(hr) || !got)
            break;
        rd += got;
        hr = dst->lpVtbl->Write(dst, buf, got, &put);
        wr += put;
        if (FAILED(hr) || put != got)
            break;
        left -= got;
    }
    if (read)
        read->QuadPart = rd;
    if (written)
        written->QuadPart = wr;
    return hr;
}
static HRESULT WINAPI hs_commit(IStream *s, DWORD f) { return S_OK; }
static HRESULT WINAPI hs_revert(IStream *s) { return S_OK; }
static HRESULT WINAPI hs_lock(IStream *s, ULARGE_INTEGER a, ULARGE_INTEGER b, DWORD t) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI hs_unlock(IStream *s, ULARGE_INTEGER a, ULARGE_INTEGER b, DWORD t) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI hs_stat(IStream *s, STATSTG *st, DWORD flags)
{
    if (!st)
        return STG_E_INVALIDPOINTER;
    memset(st, 0, sizeof *st);
    st->type = STGTY_STREAM;
    st->cbSize.QuadPart = HS(s)->b->size;
    st->grfMode = STGM_READWRITE;
    return S_OK;
}
static HRESULT WINAPI hs_clone(IStream *s, IStream **out)
{
    if (!out)
        return STG_E_INVALIDPOINTER;
    HGSTREAM *c = ole_alloc(sizeof *c);
    if (!c)
        return E_OUTOFMEMORY;
    c->s.lpVtbl = &hs_vtbl;
    c->refs = 1;
    c->b = HS(s)->b;
    InterlockedIncrement(&c->b->refs);
    c->pos = HS(s)->pos;
    *out = &c->s;
    return S_OK;
}
static IStreamVtbl hs_vtbl = { hs_qi,     hs_addref, hs_release, hs_read,  hs_write, hs_seek, hs_setsize,
                               hs_copyto, hs_commit, hs_revert,  hs_lock,  hs_unlock, hs_stat, hs_clone };

HRESULT WINAPI CreateStreamOnHGlobal(HGLOBAL h, BOOL del, LPSTREAM *out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    HGSTREAM *s = ole_alloc(sizeof *s);
    if (!s)
        return E_OUTOFMEMORY;
    s->b = block_new(h, del);
    if (!s->b) {
        ole_free(s);
        return E_OUTOFMEMORY;
    }
    s->s.lpVtbl = &hs_vtbl;
    s->refs = 1;
    *out = &s->s;
    return S_OK;
}

HRESULT WINAPI GetHGlobalFromStream(LPSTREAM s, HGLOBAL *out)
{
    if (!s || !out)
        return E_INVALIDARG;
    if (s->lpVtbl != &hs_vtbl) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = HS(s)->b->h;
    return S_OK;
}

/* ------------------------------------------------------------------ ILockBytes */
typedef struct {
    ILockBytes l;
    LONG refs;
    HGBLOCK *b;
} HGLOCK;
#define HL(x) ((HGLOCK *)(x))
static ILockBytesVtbl hl_vtbl;

static HRESULT WINAPI hl_qi(ILockBytes *l, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_ILockBytes)) {
        *out = l;
        l->lpVtbl->AddRef(l);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI hl_addref(ILockBytes *l) { return InterlockedIncrement(&HL(l)->refs); }
static ULONG WINAPI hl_release(ILockBytes *l)
{
    LONG r = InterlockedDecrement(&HL(l)->refs);
    if (!r) {
        block_release(HL(l)->b);
        ole_free(l);
    }
    return r;
}
static HRESULT WINAPI hl_readat(ILockBytes *l, ULARGE_INTEGER off, void *out, ULONG n, ULONG *got)
{
    if (off.HighPart) {
        if (got)
            *got = 0;
        return S_OK;
    }
    return block_read(HL(l)->b, off.LowPart, out, n, got);
}
static HRESULT WINAPI hl_writeat(ILockBytes *l, ULARGE_INTEGER off, const void *in, ULONG n, ULONG *put)
{
    if (off.HighPart)
        return STG_E_MEDIUMFULL;
    return block_write(HL(l)->b, off.LowPart, in, n, put);
}
static HRESULT WINAPI hl_flush(ILockBytes *l) { return S_OK; }
static HRESULT WINAPI hl_setsize(ILockBytes *l, ULARGE_INTEGER n)
{
    return n.HighPart ? STG_E_MEDIUMFULL : block_resize(HL(l)->b, n.LowPart);
}
static HRESULT WINAPI hl_lock(ILockBytes *l, ULARGE_INTEGER a, ULARGE_INTEGER b, DWORD t) { return STG_E_INVALIDFUNCTION; }
static HRESULT WINAPI hl_unlock(ILockBytes *l, ULARGE_INTEGER a, ULARGE_INTEGER b, DWORD t)
{
    return STG_E_INVALIDFUNCTION;
}
static HRESULT WINAPI hl_stat(ILockBytes *l, STATSTG *st, DWORD flags)
{
    if (!st)
        return STG_E_INVALIDPOINTER;
    memset(st, 0, sizeof *st);
    st->type = STGTY_LOCKBYTES;
    st->cbSize.QuadPart = HL(l)->b->size;
    return S_OK;
}
static ILockBytesVtbl hl_vtbl = { hl_qi, hl_addref, hl_release, hl_readat, hl_writeat, hl_flush, hl_setsize,
                                  hl_lock, hl_unlock, hl_stat };

HRESULT WINAPI CreateILockBytesOnHGlobal(HGLOBAL h, BOOL del, LPLOCKBYTES *out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    HGLOCK *l = ole_alloc(sizeof *l);
    if (!l)
        return E_OUTOFMEMORY;
    l->b = block_new(h, del);
    if (!l->b) {
        ole_free(l);
        return E_OUTOFMEMORY;
    }
    l->l.lpVtbl = &hl_vtbl;
    l->refs = 1;
    *out = &l->l;
    return S_OK;
}

HRESULT WINAPI GetHGlobalFromILockBytes(LPLOCKBYTES l, HGLOBAL *out)
{
    if (!l || !out)
        return E_INVALIDARG;
    if (l->lpVtbl != &hl_vtbl) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = HL(l)->b->h;
    return S_OK;
}

/* class id helpers stored at the start of streams */
HRESULT WINAPI WriteClassStm(LPSTREAM s, REFCLSID c)
{
    ULONG w;
    return s ? s->lpVtbl->Write(s, c, sizeof(CLSID), &w) : E_INVALIDARG;
}
HRESULT WINAPI ReadClassStm(LPSTREAM s, CLSID *c)
{
    ULONG r = 0;
    if (!s || !c)
        return E_INVALIDARG;
    HRESULT hr = s->lpVtbl->Read(s, c, sizeof(CLSID), &r);
    if (SUCCEEDED(hr) && r != sizeof(CLSID))
        return STG_E_READFAULT;
    return hr;
}
