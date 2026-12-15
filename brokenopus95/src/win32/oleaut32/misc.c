/* OLEAUT32: type libraries (none can be loaded), dispatch helpers, active
 * objects, pictures (BMP and ICO through IPicture) and the odds and ends. */
#include "oleaut.h"

#ifndef VAR_BOOLONOFF
#define VAR_BOOLONOFF 0x0400
#define VAR_BOOLYESNO 0x0800
#endif

HRESULT WINAPI VarBstrFromBool(VARIANT_BOOL b, LCID lcid, ULONG flags, BSTR *out)
{
    if (!out)
        return E_INVALIDARG;
    const char *s = b ? "True" : "False";
    if (flags & VAR_BOOLONOFF)
        s = b ? "On" : "Off";
    else if (flags & VAR_BOOLYESNO)
        s = b ? "Yes" : "No";
    *out = oa_bstr_from_ansi(s);
    return *out ? S_OK : E_OUTOFMEMORY;
}

/* ------------------------------------------------------------------ type libraries */
HRESULT WINAPI LoadTypeLib(LPCOLESTR file, ITypeLib **out)
{
    if (out)
        *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}
HRESULT WINAPI LoadTypeLibEx(LPCOLESTR file, REGKIND kind, ITypeLib **out)
{
    if (out)
        *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}
HRESULT WINAPI LoadRegTypeLib(REFGUID guid, WORD maj, WORD min, LCID lcid, ITypeLib **out)
{
    if (out)
        *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}
HRESULT WINAPI RegisterTypeLib(ITypeLib *tl, LPCOLESTR path, LPCOLESTR help)
{
    return tl ? TYPE_E_CANTLOADLIBRARY : E_INVALIDARG;
}
HRESULT WINAPI UnRegisterTypeLib(REFGUID guid, WORD maj, WORD min, LCID lcid, SYSKIND sys) { return S_OK; }
HRESULT WINAPI RegisterTypeLibForUser(ITypeLib *tl, OLECHAR *path, OLECHAR *help) { return TYPE_E_CANTLOADLIBRARY; }
HRESULT WINAPI UnRegisterTypeLibForUser(REFGUID g, WORD maj, WORD min, LCID lcid, SYSKIND sys) { return S_OK; }

typedef LONG(WINAPI *REGQUERY)(HKEY, LPCSTR, LPSTR, PLONG);

HRESULT WINAPI QueryPathOfRegTypeLib(REFGUID guid, USHORT maj, USHORT min, LCID lcid, LPBSTR path)
{
    char key[160], val[MAX_PATH];
    if (!path)
        return E_INVALIDARG;
    *path = NULL;
    HMODULE adv = LoadLibraryA("ADVAPI32.DLL");
    REGQUERY q = adv ? (REGQUERY)GetProcAddress(adv, "RegQueryValueA") : NULL;
    if (!q)
        return TYPE_E_LIBNOTREGISTERED;
    oa_fmt(key, sizeof key, "TypeLib\\{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\\%x.%x\\%x\\win32",
           (unsigned)guid->Data1, guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2],
           guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6], guid->Data4[7], maj, min, (unsigned)lcid);
    LONG n = sizeof val;
    if (q(HKEY_CLASSES_ROOT, key, val, &n) != ERROR_SUCCESS) {
        /* the language-neutral entry */
        char *p = key + lstrlenA(key) - 6;
        while (p > key && *p != '\\')
            p--;
        lstrcpyA(p, "\\0\\win32");
        n = sizeof val;
        if (q(HKEY_CLASSES_ROOT, key, val, &n) != ERROR_SUCCESS)
            return TYPE_E_LIBNOTREGISTERED;
    }
    *path = oa_bstr_from_ansi(val);
    return *path ? S_OK : E_OUTOFMEMORY;
}

HRESULT WINAPI CreateTypeLib(SYSKIND sys, LPCOLESTR file, ICreateTypeLib **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateTypeLib2(SYSKIND sys, LPCOLESTR file, ICreateTypeLib2 **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateDispTypeInfo(INTERFACEDATA *id, LCID lcid, ITypeInfo **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI CreateStdDispatch(IUnknown *outer, void *obj, ITypeInfo *ti, IUnknown **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI DispGetIDsOfNames(ITypeInfo *ti, OLECHAR **names, UINT n, DISPID *ids)
{
    if (!ti)
        return E_INVALIDARG;
    return ti->lpVtbl->GetIDsOfNames(ti, names, n, ids);
}
HRESULT WINAPI DispInvoke(void *obj, ITypeInfo *ti, DISPID id, WORD flags, DISPPARAMS *dp, VARIANT *res,
                          EXCEPINFO *ei, UINT *argerr)
{
    if (!ti)
        return E_INVALIDARG;
    return ti->lpVtbl->Invoke(ti, obj, id, flags, dp, res, ei, argerr);
}

/* the position-th argument (named ones by DISPID) coerced to vt */
HRESULT WINAPI DispGetParam(DISPPARAMS *dp, UINT position, VARTYPE vt, VARIANT *out, UINT *argerr)
{
    if (!dp || !out)
        return E_INVALIDARG;
    UINT idx = (UINT)-1;
    for (UINT i = 0; i < dp->cNamedArgs; i++)
        if (dp->rgdispidNamedArgs[i] == (DISPID)position)
            idx = i;
    if (idx == (UINT)-1) {
        if (position >= dp->cArgs - dp->cNamedArgs)
            return DISP_E_PARAMNOTFOUND;
        idx = dp->cArgs - 1 - position;
    }
    VariantInit(out);
    HRESULT hr = VariantChangeType(out, &dp->rgvarg[idx], 0, vt);
    if (FAILED(hr) && argerr)
        *argerr = idx;
    return hr == DISP_E_TYPEMISMATCH || hr == DISP_E_OVERFLOW ? DISP_E_TYPEMISMATCH : hr;
}

HRESULT WINAPI DispCallFunc(void *obj, ULONG_PTR off, CALLCONV cc, VARTYPE ret, UINT n, VARTYPE *types,
                            VARIANTARG **args, VARIANT *result)
{
    return E_NOTIMPL;
}

ULONG WINAPI LHashValOfNameSysA(SYSKIND sys, LCID lcid, LPCSTR s)
{
    ULONG h = 0x2A5A5A5A;
    if (!s)
        return 0;
    for (; *s; s++) {
        char c = *s;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        h = h * 37 + (BYTE)c;
    }
    return (h & 0xFFFF) | ((lcid & 0xFF) << 16);
}
ULONG WINAPI LHashValOfNameSys(SYSKIND sys, LCID lcid, LPCOLESTR s)
{
    char a[256];
    if (!s)
        return 0;
    oa_w2a(s, a, sizeof a);
    return LHashValOfNameSysA(sys, lcid, a);
}

/* ------------------------------------------------------------------ active objects (this process only) */
static struct {
    CLSID clsid;
    IUnknown *obj;
    DWORD token;
} actives[16];
static DWORD next_token = 1;

HRESULT WINAPI RegisterActiveObject(IUnknown *obj, REFCLSID clsid, DWORD flags, DWORD *token)
{
    if (!obj || !clsid)
        return E_INVALIDARG;
    for (unsigned i = 0; i < OA_ARRAY(actives); i++)
        if (!actives[i].obj) {
            actives[i].clsid = *clsid;
            actives[i].obj = obj;
            actives[i].token = next_token++;
            obj->lpVtbl->AddRef(obj);
            if (token)
                *token = actives[i].token;
            return S_OK;
        }
    return E_OUTOFMEMORY;
}
HRESULT WINAPI RevokeActiveObject(DWORD token, void *res)
{
    for (unsigned i = 0; i < OA_ARRAY(actives); i++)
        if (actives[i].obj && actives[i].token == token) {
            actives[i].obj->lpVtbl->Release(actives[i].obj);
            actives[i].obj = NULL;
            return S_OK;
        }
    return E_INVALIDARG;
}
HRESULT WINAPI GetActiveObject(REFCLSID clsid, void *res, IUnknown **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    for (unsigned i = 0; i < OA_ARRAY(actives); i++)
        if (actives[i].obj && IsEqualCLSID(&actives[i].clsid, clsid)) {
            *out = actives[i].obj;
            (*out)->lpVtbl->AddRef(*out);
            return S_OK;
        }
    return MK_E_UNAVAILABLE;
}

/* ------------------------------------------------------------------ misc */
ULONG WINAPI OaBuildVersion(void) { return MAKELONG(0x0FAB, 0x0002); }
void WINAPI SetOaNoCache(void) {}
HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
HRESULT WINAPI DllRegisterServer(void) { return S_OK; }
HRESULT WINAPI DllUnregisterServer(void) { return S_OK; }
HRESULT WINAPI GetRecordInfoFromGuids(REFGUID lib, ULONG maj, ULONG min, LCID lcid, REFGUID type, IRecordInfo **out)
{
    if (out)
        *out = NULL;
    return TYPE_E_CANTLOADLIBRARY;
}
HRESULT WINAPI GetRecordInfoFromTypeInfo(ITypeInfo *ti, IRecordInfo **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI GetAltMonthNames(LCID lcid, LPOLESTR **names)
{
    if (names)
        *names = NULL;
    return S_OK;
}

HRESULT WINAPI OleTranslateColor(OLE_COLOR c, HPALETTE pal, COLORREF *out)
{
    COLORREF r;
    switch (c >> 24) {
    case 0x00:
        r = c;
        break;
    case 0x01:
        r = PALETTEINDEX(c & 0xFFFF);
        break;
    case 0x02:
        r = c;
        break;
    case 0x80:
        if ((c & 0xFFFF) > COLOR_MENUBAR)
            return E_INVALIDARG;
        r = GetSysColor(c & 0xFFFF);
        break;
    default:
        return E_INVALIDARG;
    }
    if (out)
        *out = r;
    return S_OK;
}

HCURSOR WINAPI OleIconToCursor(HINSTANCE inst, HICON icon) { return CopyIcon(icon); }

HRESULT WINAPI OleCreateFontIndirect(LPFONTDESC fd, REFIID riid, void **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI OleCreatePropertyFrame(HWND owner, UINT x, UINT y, LPCOLESTR caption, ULONG n, IUnknown **objs,
                                      ULONG npages, LPCLSID pages, LCID lcid, DWORD res, void *res2)
{
    return E_NOTIMPL;
}
HRESULT WINAPI OleCreatePropertyFrameIndirect(LPOCPFIPARAMS p) { return E_NOTIMPL; }

/* ------------------------------------------------------------------ pictures */
typedef struct {
    IPicture pic;
    LONG refs;
    SHORT type;      /* PICTYPE_BITMAP / PICTYPE_ICON */
    HANDLE handle;
    BOOL own;
    OLE_XSIZE_HIMETRIC w;
    OLE_YSIZE_HIMETRIC h;
    int pw, ph;      /* pixels */
    HDC curdc;
    BOOL keep;
} PIC;

#define PC(x) ((PIC *)(x))
static int himetric(int px) { return MulDiv(px, 2540, 96); }

static HRESULT WINAPI pic_qi(IPicture *p, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IPicture)) {
        *out = p;
        p->lpVtbl->AddRef(p);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI pic_addref(IPicture *p) { return InterlockedIncrement(&PC(p)->refs); }
static ULONG WINAPI pic_release(IPicture *p)
{
    LONG r = InterlockedDecrement(&PC(p)->refs);
    if (!r) {
        if (PC(p)->own && PC(p)->handle) {
            if (PC(p)->type == PICTYPE_ICON)
                DestroyIcon(PC(p)->handle);
            else
                DeleteObject(PC(p)->handle);
        }
        CoTaskMemFree(p);
    }
    return r;
}
static HRESULT WINAPI pic_handle(IPicture *p, OLE_HANDLE *h)
{
    if (!h)
        return E_POINTER;
    *h = (OLE_HANDLE)(ULONG_PTR)PC(p)->handle;
    return S_OK;
}
static HRESULT WINAPI pic_hpal(IPicture *p, OLE_HANDLE *h)
{
    if (!h)
        return E_POINTER;
    *h = 0;
    return S_OK;
}
static HRESULT WINAPI pic_type(IPicture *p, SHORT *t)
{
    if (!t)
        return E_POINTER;
    *t = PC(p)->type;
    return S_OK;
}
static HRESULT WINAPI pic_width(IPicture *p, OLE_XSIZE_HIMETRIC *w)
{
    if (!w)
        return E_POINTER;
    *w = PC(p)->w;
    return S_OK;
}
static HRESULT WINAPI pic_height(IPicture *p, OLE_YSIZE_HIMETRIC *h)
{
    if (!h)
        return E_POINTER;
    *h = PC(p)->h;
    return S_OK;
}
static HRESULT WINAPI pic_render(IPicture *p, HDC dc, LONG x, LONG y, LONG cx, LONG cy, OLE_XPOS_HIMETRIC sx,
                                 OLE_YPOS_HIMETRIC sy, OLE_XSIZE_HIMETRIC scx, OLE_YSIZE_HIMETRIC scy, LPCRECT bounds)
{
    PIC *pc = PC(p);
    if (!dc)
        return E_INVALIDARG;
    if (pc->type == PICTYPE_ICON)
        return DrawIconEx(dc, x, y, pc->handle, cx, cy, 0, NULL, DI_NORMAL) ? S_OK : E_FAIL;
    if (pc->type != PICTYPE_BITMAP)
        return E_FAIL;
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, pc->handle);
    /* source rectangle in pixels; HIMETRIC y grows upward from the bottom */
    int srcx = MulDiv(sx, pc->pw, pc->w ? pc->w : 1), srcw = MulDiv(scx, pc->pw, pc->w ? pc->w : 1);
    int srch = MulDiv(scy, pc->ph, pc->h ? pc->h : 1);
    int srcy = MulDiv(sy, pc->ph, pc->h ? pc->h : 1);
    if (srch < 0) {
        /* the usual call passes (0, hmHeight, hmWidth, -hmHeight) */
        srcy = pc->ph - srcy;
        srch = -srch;
    }
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchBlt(dc, x, y, cx, cy, mem, srcx, srcy, srcw, srch, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    return S_OK;
}
static HRESULT WINAPI pic_sethpal(IPicture *p, OLE_HANDLE h) { return E_NOTIMPL; }
static HRESULT WINAPI pic_curdc(IPicture *p, HDC *dc)
{
    if (!dc)
        return E_POINTER;
    *dc = PC(p)->curdc;
    return S_OK;
}
static HRESULT WINAPI pic_select(IPicture *p, HDC dc, HDC *old, OLE_HANDLE *h)
{
    PIC *pc = PC(p);
    if (pc->type != PICTYPE_BITMAP)
        return E_FAIL;
    if (old)
        *old = pc->curdc;
    SelectObject(dc, pc->handle);
    pc->curdc = dc;
    if (h)
        *h = (OLE_HANDLE)(ULONG_PTR)pc->handle;
    return S_OK;
}
static HRESULT WINAPI pic_getkeep(IPicture *p, BOOL *k)
{
    if (!k)
        return E_POINTER;
    *k = PC(p)->keep;
    return S_OK;
}
static HRESULT WINAPI pic_putkeep(IPicture *p, BOOL k)
{
    PC(p)->keep = k;
    return S_OK;
}
static HRESULT WINAPI pic_changed(IPicture *p) { return S_OK; }
static HRESULT WINAPI pic_save(IPicture *p, LPSTREAM s, BOOL save_mem, LONG *size) { return E_NOTIMPL; }
static HRESULT WINAPI pic_attrs(IPicture *p, DWORD *a)
{
    if (!a)
        return E_POINTER;
    *a = PC(p)->type == PICTYPE_ICON ? PICTURE_TRANSPARENT | PICTURE_SCALABLE : PICTURE_SCALABLE;
    return S_OK;
}
static IPictureVtbl pic_vtbl = { pic_qi,     pic_addref, pic_release, pic_handle, pic_hpal,    pic_type,
                                 pic_width,  pic_height, pic_render,  pic_sethpal, pic_curdc,  pic_select,
                                 pic_getkeep, pic_putkeep, pic_changed, pic_save,  pic_attrs };

static HRESULT pic_new(SHORT type, HANDLE h, BOOL own, int w, int hgt, REFIID riid, void **out)
{
    PIC *p = CoTaskMemAlloc(sizeof *p);
    if (!p)
        return E_OUTOFMEMORY;
    memset(p, 0, sizeof *p);
    p->pic.lpVtbl = &pic_vtbl;
    p->refs = 1;
    p->type = type;
    p->handle = h;
    p->own = own;
    p->pw = w;
    p->ph = hgt;
    p->w = himetric(w);
    p->h = himetric(hgt);
    HRESULT hr = pic_qi(&p->pic, riid, out);
    pic_release(&p->pic);
    return hr;
}

HRESULT WINAPI OleCreatePictureIndirect(LPPICTDESC pd, REFIID riid, BOOL own, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!pd)
        return pic_new(PICTYPE_NONE, NULL, FALSE, 0, 0, riid, out);
    if (pd->picType == PICTYPE_BITMAP) {
        BITMAP bm;
        if (!GetObjectA(pd->bmp.hbitmap, sizeof bm, &bm))
            return E_INVALIDARG;
        return pic_new(PICTYPE_BITMAP, pd->bmp.hbitmap, own, bm.bmWidth, bm.bmHeight, riid, out);
    }
    if (pd->picType == PICTYPE_ICON) {
        ICONINFO ii;
        int w = GetSystemMetrics(SM_CXICON), h = GetSystemMetrics(SM_CYICON);
        if (GetIconInfo(pd->icon.hicon, &ii)) {
            BITMAP bm;
            if (ii.hbmColor && GetObjectA(ii.hbmColor, sizeof bm, &bm)) {
                w = bm.bmWidth;
                h = bm.bmHeight;
            }
            if (ii.hbmColor)
                DeleteObject(ii.hbmColor);
            if (ii.hbmMask)
                DeleteObject(ii.hbmMask);
        }
        return pic_new(PICTYPE_ICON, pd->icon.hicon, own, w, h, riid, out);
    }
    return E_NOTIMPL;
}

/* BMP and ICO data from a stream */
HRESULT WINAPI OleLoadPicture(LPSTREAM s, LONG size, BOOL runmode, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!s)
        return E_INVALIDARG;
    if (size <= 0) {
        STATSTG st;
        LARGE_INTEGER zero = { { 0, 0 } };
        ULARGE_INTEGER cur;
        if (FAILED(s->lpVtbl->Seek(s, zero, STREAM_SEEK_CUR, &cur)) || FAILED(s->lpVtbl->Stat(s, &st, STATFLAG_NONAME)))
            return E_INVALIDARG;
        size = (LONG)(st.cbSize.QuadPart - cur.QuadPart);
    }
    if (size < 6 || size > 64 * 1024 * 1024)
        return CTL_E_INVALIDPICTURE;
    BYTE *buf = CoTaskMemAlloc(size);
    if (!buf)
        return E_OUTOFMEMORY;
    ULONG got = 0;
    HRESULT hr = s->lpVtbl->Read(s, buf, size, &got);
    if (FAILED(hr) || got < 6) {
        CoTaskMemFree(buf);
        return CTL_E_INVALIDPICTURE;
    }
    hr = E_NOTIMPL;
    if (buf[0] == 'B' && buf[1] == 'M' && got > sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) {
        BITMAPFILEHEADER *fh = (BITMAPFILEHEADER *)buf;
        BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)(buf + sizeof *fh);
        if (fh->bfOffBits < got) {
            HDC dc = GetDC(NULL);
            HBITMAP bmp = CreateDIBitmap(dc, bh, CBM_INIT, buf + fh->bfOffBits, (BITMAPINFO *)bh, DIB_RGB_COLORS);
            ReleaseDC(NULL, dc);
            if (bmp)
                hr = pic_new(PICTYPE_BITMAP, bmp, TRUE, bh->biWidth, bh->biHeight < 0 ? -bh->biHeight : bh->biHeight,
                             riid, out);
            else
                hr = CTL_E_INVALIDPICTURE;
        } else
            hr = CTL_E_INVALIDPICTURE;
    } else if (buf[0] == 0 && buf[1] == 0 && buf[2] == 1 && buf[3] == 0) {
        WORD n = *(WORD *)(buf + 4);
        int best = -1, bw = 0;
        for (int i = 0; i < n && 6 + (i + 1) * 16 <= (int)got; i++) {
            BYTE *e = buf + 6 + i * 16;
            int w = e[0] ? e[0] : 256;
            if (best < 0 || (w == 32) || (bw != 32 && w > bw)) {
                best = i;
                bw = w;
            }
        }
        if (best >= 0) {
            BYTE *e = buf + 6 + best * 16;
            DWORD bytes = *(DWORD *)(e + 8), off = *(DWORD *)(e + 12);
            HICON ic = (off < got && bytes <= got - off)
                           ? CreateIconFromResourceEx(buf + off, bytes, TRUE, 0x30000, bw, bw, LR_DEFAULTCOLOR)
                           : NULL;
            hr = ic ? pic_new(PICTYPE_ICON, ic, TRUE, bw, bw, riid, out) : CTL_E_INVALIDPICTURE;
        } else
            hr = CTL_E_INVALIDPICTURE;
    }
    CoTaskMemFree(buf);
    return hr;
}

HRESULT WINAPI OleLoadPictureEx(LPSTREAM s, LONG size, BOOL runmode, REFIID riid, DWORD x, DWORD y, DWORD flags,
                                void **out)
{
    return OleLoadPicture(s, size, runmode, riid, out);
}

HRESULT WINAPI OleLoadPicturePath(LPOLESTR path, LPUNKNOWN caller, DWORD res, OLE_COLOR clr, REFIID riid, void **out)
{
    char a[MAX_PATH];
    if (!path || !out)
        return E_INVALIDARG;
    *out = NULL;
    oa_w2a(path, a, MAX_PATH);
    const char *p = a;
    if (lstrlenA(a) > 8 && CompareStringA(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, a, 8, "file:///", 8) == CSTR_EQUAL)
        p = a + 8;
    HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    DWORD n = GetFileSize(h, NULL), got = 0;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n ? n : 1);
    void *m = g ? GlobalLock(g) : NULL;
    BOOL ok = m && ReadFile(h, m, n, &got, NULL) && got == n;
    CloseHandle(h);
    if (m)
        GlobalUnlock(g);
    if (!ok) {
        if (g)
            GlobalFree(g);
        return E_FAIL;
    }
    IStream *s;
    HRESULT hr = CreateStreamOnHGlobal(g, TRUE, &s);
    if (FAILED(hr)) {
        GlobalFree(g);
        return hr;
    }
    hr = OleLoadPicture(s, n, FALSE, riid, out);
    s->lpVtbl->Release(s);
    return hr;
}

HRESULT WINAPI OleLoadPictureFile(VARIANT file, LPDISPATCH *out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}
HRESULT WINAPI OleSavePictureFile(LPDISPATCH pic, BSTR file) { return E_NOTIMPL; }

HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID r, void **out)
{
    if (out)
        *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

/* user-marshal helpers: no marshalling happens, report sizes only */
ULONG WINAPI VARIANT_UserSize(ULONG *flags, ULONG start, VARIANT *v) { return start + sizeof(VARIANT); }
