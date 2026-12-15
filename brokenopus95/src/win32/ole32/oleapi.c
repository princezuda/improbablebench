/* OLE proper: OleInitialize, the OLE clipboard over the USER clipboard,
 * drag-and-drop registration, storage entry points, error objects and the
 * compound-document calls this system does not provide (answered cleanly). */
#include "ole.h"
#include <stddef.h>

/* ------------------------------------------------------------------ OleInitialize */
HRESULT WINAPI OleInitialize(LPVOID reserved)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
        return hr;
    THREADSTATE *t = ole_thread();
    t->ole_inits++;
    return hr;
}

void WINAPI OleUninitialize(void)
{
    THREADSTATE *t = ole_thread();
    if (t && t->ole_inits > 0) {
        if (--t->ole_inits == 0)
            OleFlushClipboard();
    }
    CoUninitialize();
}

HRESULT WINAPI OleInitializeWOW(DWORD a, DWORD b) { return OleInitialize(NULL); }

/* ------------------------------------------------------------------ clipboard */
static IDataObject *clip_source; /* what OleSetClipboard put there */
static HWND clip_owner;
static DWORD clip_seq;

static HWND clipboard_window(void)
{
    if (!clip_owner || !IsWindow(clip_owner)) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = ole_inst;
        wc.lpszClassName = "InfOleClipboard";
        RegisterClassA(&wc);
        clip_owner = CreateWindowExA(0, "InfOleClipboard", "", WS_POPUP, 0, 0, 0, 0, HWND_MESSAGE, NULL, ole_inst, NULL);
        if (!clip_owner)
            clip_owner = CreateWindowExA(0, "InfOleClipboard", "", WS_POPUP, 0, 0, 0, 0, NULL, NULL, ole_inst, NULL);
    }
    return clip_owner;
}

static HGLOBAL dup_global(HGLOBAL h)
{
    SIZE_T n = GlobalSize(h);
    HGLOBAL d = GlobalAlloc(GMEM_MOVEABLE | GMEM_SHARE, n);
    if (!d)
        return NULL;
    void *s = GlobalLock(h), *t = GlobalLock(d);
    if (s && t)
        memcpy(t, s, n);
    GlobalUnlock(h);
    GlobalUnlock(d);
    return d;
}

/* render one format of the data object onto the USER clipboard (clipboard already open) */
static BOOL render_format(IDataObject *obj, CLIPFORMAT cf)
{
    FORMATETC fe = { cf, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM m;
    memset(&m, 0, sizeof m);
    if (FAILED(obj->lpVtbl->GetData(obj, &fe, &m)) || m.tymed != TYMED_HGLOBAL || !m.hGlobal)
        return FALSE;
    HGLOBAL copy = dup_global(m.hGlobal);
    ReleaseStgMedium(&m);
    if (!copy)
        return FALSE;
    if (!SetClipboardData(cf, copy)) {
        GlobalFree(copy);
        return FALSE;
    }
    return TRUE;
}

static void render_all(IDataObject *obj)
{
    IEnumFORMATETC *en = NULL;
    BOOL any = FALSE;
    if (SUCCEEDED(obj->lpVtbl->EnumFormatEtc(obj, DATADIR_GET, &en)) && en) {
        FORMATETC fe;
        ULONG got;
        while (en->lpVtbl->Next(en, 1, &fe, &got) == S_OK && got) {
            if (fe.tymed & TYMED_HGLOBAL)
                any |= render_format(obj, fe.cfFormat);
            if (fe.ptd)
                CoTaskMemFree(fe.ptd);
        }
        en->lpVtbl->Release(en);
    }
    if (!any) {
        render_format(obj, CF_TEXT);
        render_format(obj, CF_UNICODETEXT);
    }
}

HRESULT WINAPI OleSetClipboard(LPDATAOBJECT obj)
{
    HWND w = clipboard_window();
    if (!OpenClipboard(w))
        return CLIPBRD_E_CANT_OPEN;
    EmptyClipboard();
    if (clip_source) {
        clip_source->lpVtbl->Release(clip_source);
        clip_source = NULL;
    }
    if (obj) {
        obj->lpVtbl->AddRef(obj);
        clip_source = obj;
        /* render immediately: there is no delayed rendering across processes here */
        render_all(obj);
    }
    CloseClipboard();
    clip_seq = GetClipboardSequenceNumber();
    return S_OK;
}

HRESULT WINAPI OleFlushClipboard(void)
{
    if (!clip_source)
        return S_OK;
    IDataObject *o = clip_source;
    clip_source = NULL;
    o->lpVtbl->Release(o);
    return S_OK;
}

HRESULT WINAPI OleIsCurrentClipboard(LPDATAOBJECT obj)
{
    if (!obj)
        return S_FALSE;
    return (obj == clip_source && GetClipboardSequenceNumber() == clip_seq) ? S_OK : S_FALSE;
}

/* the data object OleGetClipboard hands out: a view of the USER clipboard */
typedef struct {
    IDataObject d;
    LONG refs;
} CLIPOBJ;

typedef struct {
    IEnumFORMATETC e;
    LONG refs;
    CLIPFORMAT fmts[64];
    int n, pos;
} FMTENUM;

static IEnumFORMATETCVtbl fe_vtbl;

static HRESULT WINAPI fe_qi(IEnumFORMATETC *e, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumFORMATETC)) {
        *out = e;
        e->lpVtbl->AddRef(e);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI fe_addref(IEnumFORMATETC *e) { return InterlockedIncrement(&((FMTENUM *)e)->refs); }
static ULONG WINAPI fe_release(IEnumFORMATETC *e)
{
    LONG r = InterlockedDecrement(&((FMTENUM *)e)->refs);
    if (!r)
        ole_free(e);
    return r;
}
static HRESULT WINAPI fe_next(IEnumFORMATETC *e, ULONG n, FORMATETC *out, ULONG *got)
{
    FMTENUM *f = (FMTENUM *)e;
    ULONG k = 0;
    while (k < n && f->pos < f->n) {
        FORMATETC fe = { f->fmts[f->pos++], NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        out[k++] = fe;
    }
    if (got)
        *got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI fe_skip(IEnumFORMATETC *e, ULONG n)
{
    FMTENUM *f = (FMTENUM *)e;
    f->pos += n;
    if (f->pos > f->n) {
        f->pos = f->n;
        return S_FALSE;
    }
    return S_OK;
}
static HRESULT WINAPI fe_reset(IEnumFORMATETC *e)
{
    ((FMTENUM *)e)->pos = 0;
    return S_OK;
}
static HRESULT WINAPI fe_clone(IEnumFORMATETC *e, IEnumFORMATETC **out)
{
    FMTENUM *c = ole_alloc(sizeof *c);
    if (!c)
        return E_OUTOFMEMORY;
    *c = *(FMTENUM *)e;
    c->refs = 1;
    *out = &c->e;
    return S_OK;
}
static IEnumFORMATETCVtbl fe_vtbl = { fe_qi, fe_addref, fe_release, fe_next, fe_skip, fe_reset, fe_clone };

static HRESULT WINAPI co_qi(IDataObject *d, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject)) {
        *out = d;
        d->lpVtbl->AddRef(d);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI co_addref(IDataObject *d) { return InterlockedIncrement(&((CLIPOBJ *)d)->refs); }
static ULONG WINAPI co_release(IDataObject *d)
{
    LONG r = InterlockedDecrement(&((CLIPOBJ *)d)->refs);
    if (!r)
        ole_free(d);
    return r;
}
static HRESULT WINAPI co_getdata(IDataObject *d, FORMATETC *fe, STGMEDIUM *m)
{
    if (!fe || !m)
        return E_INVALIDARG;
    memset(m, 0, sizeof *m);
    if (!(fe->tymed & TYMED_HGLOBAL))
        return DV_E_TYMED;
    if (!OpenClipboard(NULL))
        return CLIPBRD_E_CANT_OPEN;
    HANDLE h = GetClipboardData(fe->cfFormat);
    HGLOBAL copy = h ? dup_global(h) : NULL;
    CloseClipboard();
    if (!h)
        return DV_E_FORMATETC;
    if (!copy)
        return E_OUTOFMEMORY;
    m->tymed = TYMED_HGLOBAL;
    m->hGlobal = copy;
    m->pUnkForRelease = NULL;
    return S_OK;
}
static HRESULT WINAPI co_getdatahere(IDataObject *d, FORMATETC *fe, STGMEDIUM *m) { return E_NOTIMPL; }
static HRESULT WINAPI co_querygetdata(IDataObject *d, FORMATETC *fe)
{
    if (!fe)
        return E_INVALIDARG;
    if (!(fe->tymed & TYMED_HGLOBAL))
        return DV_E_TYMED;
    return IsClipboardFormatAvailable(fe->cfFormat) ? S_OK : DV_E_FORMATETC;
}
static HRESULT WINAPI co_canonical(IDataObject *d, FORMATETC *in, FORMATETC *out)
{
    if (out) {
        *out = *in;
        out->ptd = NULL;
    }
    return DATA_S_SAMEFORMATETC;
}
static HRESULT WINAPI co_setdata(IDataObject *d, FORMATETC *fe, STGMEDIUM *m, BOOL release) { return E_NOTIMPL; }
static HRESULT WINAPI co_enum(IDataObject *d, DWORD dir, IEnumFORMATETC **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (dir != DATADIR_GET)
        return E_NOTIMPL;
    FMTENUM *f = ole_alloc(sizeof *f);
    if (!f)
        return E_OUTOFMEMORY;
    f->e.lpVtbl = &fe_vtbl;
    f->refs = 1;
    if (OpenClipboard(NULL)) {
        UINT cf = 0;
        while ((cf = EnumClipboardFormats(cf)) && f->n < 64)
            f->fmts[f->n++] = (CLIPFORMAT)cf;
        CloseClipboard();
    }
    *out = &f->e;
    return S_OK;
}
static HRESULT WINAPI co_advise(IDataObject *d, FORMATETC *fe, DWORD f, IAdviseSink *s, DWORD *c)
{
    return OLE_E_ADVISENOTSUPPORTED;
}
static HRESULT WINAPI co_unadvise(IDataObject *d, DWORD c) { return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT WINAPI co_enumadvise(IDataObject *d, IEnumSTATDATA **e) { return OLE_E_ADVISENOTSUPPORTED; }
static IDataObjectVtbl co_vtbl = { co_qi,       co_addref,  co_release, co_getdata, co_getdatahere, co_querygetdata,
                                   co_canonical, co_setdata, co_enum,    co_advise,  co_unadvise,    co_enumadvise };

HRESULT WINAPI OleGetClipboard(LPDATAOBJECT *out)
{
    if (!out)
        return E_INVALIDARG;
    if (clip_source && GetClipboardSequenceNumber() == clip_seq) {
        clip_source->lpVtbl->AddRef(clip_source);
        *out = clip_source;
        return S_OK;
    }
    CLIPOBJ *c = ole_alloc(sizeof *c);
    if (!c) {
        *out = NULL;
        return E_OUTOFMEMORY;
    }
    c->d.lpVtbl = &co_vtbl;
    c->refs = 1;
    *out = &c->d;
    return S_OK;
}

/* ------------------------------------------------------------------ STGMEDIUM */
void WINAPI ReleaseStgMedium(LPSTGMEDIUM m)
{
    if (!m)
        return;
    if (m->pUnkForRelease) {
        m->pUnkForRelease->lpVtbl->Release(m->pUnkForRelease);
        m->pUnkForRelease = NULL;
        m->tymed = TYMED_NULL;
        return;
    }
    switch (m->tymed) {
    case TYMED_HGLOBAL:
        if (m->hGlobal)
            GlobalFree(m->hGlobal);
        break;
    case TYMED_FILE:
        if (m->lpszFileName) {
            char a[MAX_PATH];
            WideCharToMultiByte(CP_ACP, 0, m->lpszFileName, -1, a, MAX_PATH, NULL, NULL);
            DeleteFileA(a);
            CoTaskMemFree(m->lpszFileName);
        }
        break;
    case TYMED_ISTREAM:
        if (m->pstm)
            m->pstm->lpVtbl->Release(m->pstm);
        break;
    case TYMED_ISTORAGE:
        if (m->pstg)
            m->pstg->lpVtbl->Release(m->pstg);
        break;
    case TYMED_GDI:
        if (m->hBitmap)
            DeleteObject(m->hBitmap);
        break;
    case TYMED_MFPICT:
        if (m->hMetaFilePict) {
            METAFILEPICT *mp = GlobalLock(m->hMetaFilePict);
            if (mp && mp->hMF)
                DeleteMetaFile(mp->hMF);
            GlobalUnlock(m->hMetaFilePict);
            GlobalFree(m->hMetaFilePict);
        }
        break;
    case TYMED_ENHMF:
        if (m->hEnhMetaFile)
            DeleteEnhMetaFile(m->hEnhMetaFile);
        break;
    }
    m->tymed = TYMED_NULL;
}

HANDLE WINAPI OleDuplicateData(HANDLE src, CLIPFORMAT cf, UINT flags)
{
    if (!src)
        return NULL;
    if (cf == CF_BITMAP || cf == CF_PALETTE || cf == CF_METAFILEPICT || cf == CF_ENHMETAFILE)
        return NULL;
    return dup_global(src);
}

/* ------------------------------------------------------------------ drag and drop */
static const char drop_prop[] = "OleDropTargetInterface";

HRESULT WINAPI RegisterDragDrop(HWND hwnd, LPDROPTARGET target)
{
    if (!target)
        return E_INVALIDARG;
    if (!IsWindow(hwnd))
        return DRAGDROP_E_INVALIDHWND;
    if (GetPropA(hwnd, drop_prop))
        return DRAGDROP_E_ALREADYREGISTERED;
    target->lpVtbl->AddRef(target);
    SetPropA(hwnd, drop_prop, target);
    return S_OK;
}

HRESULT WINAPI RevokeDragDrop(HWND hwnd)
{
    if (!IsWindow(hwnd))
        return DRAGDROP_E_INVALIDHWND;
    IDropTarget *t = RemovePropA(hwnd, drop_prop);
    if (!t)
        return DRAGDROP_E_NOTREGISTERED;
    t->lpVtbl->Release(t);
    return S_OK;
}

/* OLE drag and drop between windows is not provided: the drag is cancelled at once */
HRESULT WINAPI DoDragDrop(LPDATAOBJECT obj, LPDROPSOURCE src, DWORD ok, LPDWORD effect)
{
    if (effect)
        *effect = DROPEFFECT_NONE;
    if (!obj || !src || !effect)
        return E_INVALIDARG;
    return DRAGDROP_S_CANCEL;
}

/* ------------------------------------------------------------------ structured storage */
HRESULT WINAPI StgIsStorageFile(LPCOLESTR name)
{
    static const BYTE sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    char a[MAX_PATH];
    BYTE b[8];
    DWORD got = 0;
    if (!name)
        return STG_E_INVALIDNAME;
    WideCharToMultiByte(CP_ACP, 0, name, -1, a, MAX_PATH, NULL, NULL);
    HANDLE h = CreateFileA(a, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return STG_E_FILENOTFOUND;
    BOOL ok = ReadFile(h, b, 8, &got, NULL);
    CloseHandle(h);
    return (ok && got == 8 && !memcmp(b, sig, 8)) ? S_OK : S_FALSE;
}

HRESULT WINAPI StgIsStorageILockBytes(ILockBytes *l)
{
    static const BYTE sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    BYTE b[8];
    ULONG got = 0;
    ULARGE_INTEGER zero = { { 0, 0 } };
    if (!l)
        return STG_E_INVALIDPOINTER;
    if (FAILED(l->lpVtbl->ReadAt(l, zero, b, 8, &got)) || got != 8)
        return S_FALSE;
    return memcmp(b, sig, 8) ? S_FALSE : S_OK;
}

/* compound files are not implemented: opening reports what is wrong with the
 * request, creating reports an unsupported function */
HRESULT WINAPI StgOpenStorage(const OLECHAR *name, IStorage *prio, DWORD mode, SNB excl, DWORD res, IStorage **out)
{
    char a[MAX_PATH];
    if (!out)
        return STG_E_INVALIDPOINTER;
    *out = NULL;
    if (!name)
        return STG_E_INVALIDNAME;
    WideCharToMultiByte(CP_ACP, 0, name, -1, a, MAX_PATH, NULL, NULL);
    if (GetFileAttributesA(a) == INVALID_FILE_ATTRIBUTES)
        return STG_E_FILENOTFOUND;
    if (StgIsStorageFile(name) != S_OK)
        return STG_E_FILEALREADYEXISTS;
    return STG_E_INVALIDFUNCTION;
}
HRESULT WINAPI StgCreateDocfile(LPCOLESTR name, DWORD mode, DWORD res, IStorage **out)
{
    if (!out)
        return STG_E_INVALIDPOINTER;
    *out = NULL;
    return STG_E_INVALIDFUNCTION;
}
HRESULT WINAPI StgCreateDocfileOnILockBytes(ILockBytes *l, DWORD mode, DWORD res, IStorage **out)
{
    if (!out)
        return STG_E_INVALIDPOINTER;
    *out = NULL;
    return STG_E_INVALIDFUNCTION;
}
HRESULT WINAPI StgOpenStorageOnILockBytes(ILockBytes *l, IStorage *prio, DWORD mode, SNB excl, DWORD res,
                                          IStorage **out)
{
    if (!out)
        return STG_E_INVALIDPOINTER;
    *out = NULL;
    return StgIsStorageILockBytes(l) == S_OK ? STG_E_INVALIDFUNCTION : STG_E_FILEALREADYEXISTS;
}
HRESULT WINAPI StgSetTimes(const OLECHAR *name, const FILETIME *c, const FILETIME *a, const FILETIME *m)
{
    return STG_E_INVALIDFUNCTION;
}
HRESULT WINAPI ReadClassStg(IStorage *s, CLSID *c)
{
    STATSTG st;
    if (!s || !c)
        return E_INVALIDARG;
    HRESULT hr = s->lpVtbl->Stat(s, &st, STATFLAG_NONAME);
    if (SUCCEEDED(hr))
        *c = st.clsid;
    return hr;
}
HRESULT WINAPI WriteClassStg(IStorage *s, REFCLSID c) { return s ? s->lpVtbl->SetClass(s, c) : E_INVALIDARG; }
HRESULT WINAPI ReadFmtUserTypeStg(IStorage *s, CLIPFORMAT *cf, LPOLESTR *user)
{
    if (cf)
        *cf = 0;
    if (user)
        *user = NULL;
    return STG_E_INVALIDFUNCTION;
}
HRESULT WINAPI WriteFmtUserTypeStg(IStorage *s, CLIPFORMAT cf, LPOLESTR user) { return STG_E_INVALIDFUNCTION; }

HRESULT WINAPI PropVariantClear(PROPVARIANT *pv)
{
    if (!pv)
        return S_OK;
    switch (pv->vt) {
    case VT_LPSTR:
    case VT_LPWSTR:
    case VT_CLSID:
        CoTaskMemFree(pv->pszVal);
        break;
    case VT_BSTR: {
        typedef void(WINAPI * SFS)(BSTR);
        HMODULE oa = GetModuleHandleA("OLEAUT32.DLL");
        SFS f = oa ? (SFS)GetProcAddress(oa, "SysFreeString") : NULL;
        if (f)
            f(pv->bstrVal);
        break;
    }
    case VT_UNKNOWN:
    case VT_DISPATCH:
        if (pv->punkVal)
            pv->punkVal->lpVtbl->Release(pv->punkVal);
        break;
    case VT_STREAM:
    case VT_STREAMED_OBJECT:
        if (pv->pStream)
            pv->pStream->lpVtbl->Release(pv->pStream);
        break;
    case VT_BLOB:
    case VT_BLOB_OBJECT:
        CoTaskMemFree(pv->blob.pBlobData);
        break;
    }
    memset(pv, 0, sizeof *pv);
    return S_OK;
}
HRESULT WINAPI PropVariantCopy(PROPVARIANT *d, const PROPVARIANT *s)
{
    if (!d || !s)
        return E_INVALIDARG;
    *d = *s;
    switch (s->vt) {
    case VT_LPSTR:
        if (s->pszVal) {
            d->pszVal = CoTaskMemAlloc(lstrlenA(s->pszVal) + 1);
            if (!d->pszVal)
                return E_OUTOFMEMORY;
            lstrcpyA(d->pszVal, s->pszVal);
        }
        break;
    case VT_LPWSTR:
        if (s->pwszVal) {
            d->pwszVal = CoTaskMemAlloc((lstrlenW(s->pwszVal) + 1) * 2);
            if (!d->pwszVal)
                return E_OUTOFMEMORY;
            lstrcpyW(d->pwszVal, s->pwszVal);
        }
        break;
    case VT_UNKNOWN:
    case VT_DISPATCH:
        if (s->punkVal)
            s->punkVal->lpVtbl->AddRef(s->punkVal);
        break;
    case VT_STREAM:
        if (s->pStream)
            s->pStream->lpVtbl->AddRef(s->pStream);
        break;
    }
    return S_OK;
}
HRESULT WINAPI FreePropVariantArray(ULONG n, PROPVARIANT *v)
{
    for (ULONG i = 0; v && i < n; i++)
        PropVariantClear(&v[i]);
    return S_OK;
}

/* ------------------------------------------------------------------ error objects */
typedef struct {
    IErrorInfo ei;
    ICreateErrorInfo cei;
    LONG refs;
    GUID guid;
    WCHAR source[128], desc[512], helpfile[MAX_PATH];
    DWORD context;
} ERRINFO;

#define EI_FROM_C(p) ((ERRINFO *)((char *)(p)-offsetof(ERRINFO, cei)))

static ULONG ei_release_impl(ERRINFO *e)
{
    LONG r = InterlockedDecrement(&e->refs);
    if (!r)
        ole_free(e);
    return r;
}
static HRESULT ei_qi_impl(ERRINFO *e, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IErrorInfo))
        *out = &e->ei;
    else if (IsEqualIID(riid, &IID_ICreateErrorInfo))
        *out = &e->cei;
    else {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&e->refs);
    return S_OK;
}
static BSTR ei_bstr(const WCHAR *s)
{
    typedef BSTR(WINAPI * SAS)(const OLECHAR *);
    HMODULE oa = GetModuleHandleA("OLEAUT32.DLL");
    if (!oa)
        oa = LoadLibraryA("OLEAUT32.DLL");
    SAS f = oa ? (SAS)GetProcAddress(oa, "SysAllocString") : NULL;
    return f ? f(s) : NULL;
}
static HRESULT WINAPI ei_qi(IErrorInfo *p, REFIID riid, void **out) { return ei_qi_impl((ERRINFO *)p, riid, out); }
static ULONG WINAPI ei_addref(IErrorInfo *p) { return InterlockedIncrement(&((ERRINFO *)p)->refs); }
static ULONG WINAPI ei_release(IErrorInfo *p) { return ei_release_impl((ERRINFO *)p); }
static HRESULT WINAPI ei_guid(IErrorInfo *p, GUID *g)
{
    if (!g)
        return E_INVALIDARG;
    *g = ((ERRINFO *)p)->guid;
    return S_OK;
}
static HRESULT WINAPI ei_source(IErrorInfo *p, BSTR *b)
{
    if (!b)
        return E_INVALIDARG;
    *b = ei_bstr(((ERRINFO *)p)->source);
    return S_OK;
}
static HRESULT WINAPI ei_desc(IErrorInfo *p, BSTR *b)
{
    if (!b)
        return E_INVALIDARG;
    *b = ei_bstr(((ERRINFO *)p)->desc);
    return S_OK;
}
static HRESULT WINAPI ei_helpfile(IErrorInfo *p, BSTR *b)
{
    if (!b)
        return E_INVALIDARG;
    *b = ei_bstr(((ERRINFO *)p)->helpfile);
    return S_OK;
}
static HRESULT WINAPI ei_context(IErrorInfo *p, DWORD *c)
{
    if (!c)
        return E_INVALIDARG;
    *c = ((ERRINFO *)p)->context;
    return S_OK;
}
static IErrorInfoVtbl ei_vtbl = { ei_qi, ei_addref, ei_release, ei_guid, ei_source, ei_desc, ei_helpfile, ei_context };

static HRESULT WINAPI cei_qi(ICreateErrorInfo *p, REFIID riid, void **out) { return ei_qi_impl(EI_FROM_C(p), riid, out); }
static ULONG WINAPI cei_addref(ICreateErrorInfo *p) { return InterlockedIncrement(&EI_FROM_C(p)->refs); }
static ULONG WINAPI cei_release(ICreateErrorInfo *p) { return ei_release_impl(EI_FROM_C(p)); }
static HRESULT WINAPI cei_guid(ICreateErrorInfo *p, REFGUID g)
{
    EI_FROM_C(p)->guid = *g;
    return S_OK;
}
static HRESULT WINAPI cei_source(ICreateErrorInfo *p, LPOLESTR s)
{
    lstrcpynW(EI_FROM_C(p)->source, s ? s : L"", 128);
    return S_OK;
}
static HRESULT WINAPI cei_desc(ICreateErrorInfo *p, LPOLESTR s)
{
    lstrcpynW(EI_FROM_C(p)->desc, s ? s : L"", 512);
    return S_OK;
}
static HRESULT WINAPI cei_helpfile(ICreateErrorInfo *p, LPOLESTR s)
{
    lstrcpynW(EI_FROM_C(p)->helpfile, s ? s : L"", MAX_PATH);
    return S_OK;
}
static HRESULT WINAPI cei_context(ICreateErrorInfo *p, DWORD c)
{
    EI_FROM_C(p)->context = c;
    return S_OK;
}
static ICreateErrorInfoVtbl cei_vtbl = { cei_qi, cei_addref, cei_release, cei_guid, cei_source, cei_desc, cei_helpfile,
                                         cei_context };

HRESULT WINAPI CreateErrorInfo(ICreateErrorInfo **out)
{
    if (!out)
        return E_INVALIDARG;
    ERRINFO *e = ole_alloc(sizeof *e);
    if (!e) {
        *out = NULL;
        return E_OUTOFMEMORY;
    }
    e->ei.lpVtbl = &ei_vtbl;
    e->cei.lpVtbl = &cei_vtbl;
    e->refs = 1;
    *out = &e->cei;
    return S_OK;
}

HRESULT WINAPI SetErrorInfo(ULONG res, IErrorInfo *ei)
{
    THREADSTATE *t = ole_thread();
    if (!t)
        return E_OUTOFMEMORY;
    if (ei)
        ei->lpVtbl->AddRef(ei);
    if (t->error)
        t->error->lpVtbl->Release(t->error);
    t->error = ei;
    return S_OK;
}

HRESULT WINAPI GetErrorInfo(ULONG res, IErrorInfo **out)
{
    if (!out)
        return E_INVALIDARG;
    THREADSTATE *t = ole_thread();
    *out = t ? t->error : NULL;
    if (t)
        t->error = NULL; /* ownership passes to the caller */
    return *out ? S_OK : S_FALSE;
}

/* ------------------------------------------------------------------ compound documents: not provided */
#define NOTIMPL_OUT(out)                                                                                             \
    do {                                                                                                             \
        if (out)                                                                                                     \
            *(void **)(out) = NULL;                                                                                  \
        return E_NOTIMPL;                                                                                            \
    } while (0)

HRESULT WINAPI OleCreate(REFCLSID c, REFIID r, DWORD rf, LPFORMATETC fe, LPOLECLIENTSITE s, LPSTORAGE st, LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleCreateFromFile(REFCLSID c, LPCOLESTR f, REFIID r, DWORD rf, LPFORMATETC fe, LPOLECLIENTSITE s,
                                 LPSTORAGE st, LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleCreateFromData(LPDATAOBJECT d, REFIID r, DWORD rf, LPFORMATETC fe, LPOLECLIENTSITE s, LPSTORAGE st,
                                 LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleCreateLinkToFile(LPCOLESTR f, REFIID r, DWORD rf, LPFORMATETC fe, LPOLECLIENTSITE s, LPSTORAGE st,
                                   LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleCreateStaticFromData(LPDATAOBJECT d, REFIID r, DWORD rf, LPFORMATETC fe, LPOLECLIENTSITE s,
                                       LPSTORAGE st, LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleCreateDefaultHandler(REFCLSID c, LPUNKNOWN outer, REFIID r, LPVOID *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI OleCreateEmbeddingHelper(REFCLSID c, LPUNKNOWN outer, DWORD f, LPCLASSFACTORY cf, REFIID r, LPVOID *out)
{
    NOTIMPL_OUT(out);
}
HRESULT WINAPI OleLoad(LPSTORAGE st, REFIID r, LPOLECLIENTSITE s, LPVOID *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI OleLoadFromStream(LPSTREAM st, REFIID r, LPVOID *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI OleSave(LPPERSISTSTORAGE p, LPSTORAGE st, BOOL same) { return E_NOTIMPL; }
HRESULT WINAPI OleSaveToStream(LPPERSISTSTREAM p, LPSTREAM st) { return E_NOTIMPL; }
HRESULT WINAPI OleQueryCreateFromData(LPDATAOBJECT d) { return S_FALSE; }
HRESULT WINAPI OleQueryLinkFromData(LPDATAOBJECT d) { return S_FALSE; }
HRESULT WINAPI OleRun(LPUNKNOWN u) { return S_OK; }
BOOL WINAPI OleIsRunning(LPOLEOBJECT o) { return TRUE; }
HRESULT WINAPI OleLockRunning(LPUNKNOWN u, BOOL lock, BOOL last) { return S_OK; }
HRESULT WINAPI OleNoteObjectVisible(LPUNKNOWN u, BOOL v) { return S_OK; }
HRESULT WINAPI OleSetContainedObject(LPUNKNOWN u, BOOL c) { return S_OK; }
HRESULT WINAPI OleDraw(LPUNKNOWN u, DWORD aspect, HDC dc, LPCRECT r) { return E_NOTIMPL; }
HOLEMENU WINAPI OleCreateMenuDescriptor(HMENU m, LPOLEMENUGROUPWIDTHS w) { return NULL; }
HRESULT WINAPI OleDestroyMenuDescriptor(HOLEMENU m) { return S_OK; }
HRESULT WINAPI OleSetMenuDescriptor(HOLEMENU m, HWND f, HWND a, LPOLEINPLACEFRAME fr, LPOLEINPLACEACTIVEOBJECT o)
{
    return S_OK;
}
HRESULT WINAPI OleTranslateAccelerator(LPOLEINPLACEFRAME f, LPOLEINPLACEFRAMEINFO fi, LPMSG m) { return S_FALSE; }
BOOL WINAPI IsAccelerator(HACCEL h, int n, LPMSG m, WORD *cmd) { return FALSE; }
HRESULT WINAPI CreateOleAdviseHolder(LPOLEADVISEHOLDER *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI CreateDataAdviseHolder(LPDATAADVISEHOLDER *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI OleGetAutoConvert(REFCLSID old, LPCLSID out)
{
    if (out)
        *out = *old;
    return REGDB_E_KEYMISSING;
}
HRESULT WINAPI OleSetAutoConvert(REFCLSID old, REFCLSID n) { return S_OK; }
HGLOBAL WINAPI OleGetIconOfFile(LPOLESTR path, BOOL label) { return NULL; }
HGLOBAL WINAPI OleGetIconOfClass(REFCLSID c, LPOLESTR label, BOOL usetype) { return NULL; }
HGLOBAL WINAPI OleMetafilePictFromIconAndLabel(HICON icon, LPOLESTR label, LPOLESTR src, UINT idx) { return NULL; }

HRESULT WINAPI OleRegGetUserType(REFCLSID clsid, DWORD form, LPOLESTR *out)
{
    char g[40], key[128], val[256];
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    guid_to_ansi(clsid, g);
    ole_fmt(key, sizeof key, "CLSID\\%s", g);
    if (!lr_get_string(HKEY_CLASSES_ROOT, key, NULL, val, sizeof val) || !val[0])
        return REGDB_E_CLASSNOTREG;
    int n = MultiByteToWideChar(CP_ACP, 0, val, -1, NULL, 0);
    *out = CoTaskMemAlloc(n * 2);
    if (!*out)
        return E_OUTOFMEMORY;
    MultiByteToWideChar(CP_ACP, 0, val, -1, *out, n);
    return S_OK;
}
HRESULT WINAPI OleRegGetMiscStatus(REFCLSID clsid, DWORD aspect, DWORD *status)
{
    if (status)
        *status = 0;
    return S_OK;
}
HRESULT WINAPI OleRegEnumVerbs(REFCLSID clsid, LPENUMOLEVERB *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI OleRegEnumFormatEtc(REFCLSID clsid, DWORD dir, LPENUMFORMATETC *out) { NOTIMPL_OUT(out); }

HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID r, LPVOID *out) { NOTIMPL_OUT(out); }
HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
HRESULT WINAPI DllUnregisterServer(void) { return S_OK; }
