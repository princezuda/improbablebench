/* SAFEARRAYs. The descriptor's bounds are stored in reverse order of the
 * SafeArrayCreate argument (rgsabound[0] is the last dimension), indices
 * passed to Get/PutElement are in creation order and the first dimension
 * varies fastest in memory, as with OLE. Sixteen bytes before the
 * descriptor hold the element IID (FADF_HAVEIID) or, in their last four
 * bytes, the VARTYPE (FADF_HAVEVARTYPE). */
#include "oleaut.h"

#define HDR 16

static ULONG elem_size(VARTYPE vt)
{
    switch (vt) {
    case VT_I1: case VT_UI1: return 1;
    case VT_I2: case VT_UI2: case VT_BOOL: return 2;
    case VT_I4: case VT_UI4: case VT_R4: case VT_INT: case VT_UINT: case VT_ERROR: return 4;
    case VT_BSTR: case VT_DISPATCH: case VT_UNKNOWN: return sizeof(void *);
    case VT_I8: case VT_UI8: case VT_R8: case VT_CY: case VT_DATE: return 8;
    case VT_DECIMAL: return sizeof(DECIMAL);
    case VT_VARIANT: return sizeof(VARIANT);
    case VT_RECORD: return 0;
    }
    return 0;
}

static ULONG cell_count(const SAFEARRAY *psa)
{
    ULONG n = 1;
    for (USHORT i = 0; i < psa->cDims; i++)
        n *= psa->rgsabound[i].cElements;
    return psa->cDims ? n : 0;
}

static DWORD *vt_slot(SAFEARRAY *psa) { return (DWORD *)psa - 1; }
static GUID *iid_slot(SAFEARRAY *psa) { return (GUID *)((BYTE *)psa - HDR); }

HRESULT WINAPI SafeArrayAllocDescriptor(UINT dims, SAFEARRAY **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!dims || dims > 0x10000)
        return E_INVALIDARG;
    BYTE *p = CoTaskMemAlloc(HDR + sizeof(SAFEARRAY) + (dims - 1) * sizeof(SAFEARRAYBOUND));
    if (!p)
        return E_OUTOFMEMORY;
    memset(p, 0, HDR + sizeof(SAFEARRAY) + (dims - 1) * sizeof(SAFEARRAYBOUND));
    SAFEARRAY *psa = (SAFEARRAY *)(p + HDR);
    psa->cDims = (USHORT)dims;
    *out = psa;
    return S_OK;
}

HRESULT WINAPI SafeArrayAllocDescriptorEx(VARTYPE vt, UINT dims, SAFEARRAY **out)
{
    ULONG size = elem_size(vt);
    if (!size && vt != VT_RECORD)
        return E_INVALIDARG;
    HRESULT hr = SafeArrayAllocDescriptor(dims, out);
    if (FAILED(hr))
        return hr;
    SAFEARRAY *psa = *out;
    psa->cbElements = size;
    switch (vt) {
    case VT_BSTR: psa->fFeatures = FADF_BSTR; break;
    case VT_UNKNOWN: psa->fFeatures = FADF_UNKNOWN; break;
    case VT_DISPATCH: psa->fFeatures = FADF_DISPATCH; break;
    case VT_VARIANT: psa->fFeatures = FADF_VARIANT; break;
    case VT_RECORD: psa->fFeatures = FADF_RECORD; break;
    }
    if (vt == VT_UNKNOWN || vt == VT_DISPATCH) {
        psa->fFeatures |= FADF_HAVEIID;
        *iid_slot(psa) = vt == VT_UNKNOWN ? IID_IUnknown : IID_IDispatch;
    } else if (vt != VT_RECORD) {
        psa->fFeatures |= FADF_HAVEVARTYPE;
        *vt_slot(psa) = vt;
    }
    return S_OK;
}

HRESULT WINAPI SafeArrayAllocData(SAFEARRAY *psa)
{
    if (!psa)
        return E_INVALIDARG;
    ULONG n = cell_count(psa) * psa->cbElements;
    psa->pvData = CoTaskMemAlloc(n ? n : 1);
    if (!psa->pvData)
        return E_OUTOFMEMORY;
    memset(psa->pvData, 0, n ? n : 1);
    return S_OK;
}

static SAFEARRAY *create(VARTYPE vt, UINT dims, const SAFEARRAYBOUND *b)
{
    SAFEARRAY *psa = NULL;
    if (!b || !dims)
        return NULL;
    if (vt == VT_EMPTY || vt == VT_NULL || vt == VT_RECORD || !elem_size(vt))
        return NULL;
    if (FAILED(SafeArrayAllocDescriptorEx(vt, dims, &psa)))
        return NULL;
    for (UINT i = 0; i < dims; i++)
        psa->rgsabound[dims - 1 - i] = b[i];
    if (FAILED(SafeArrayAllocData(psa))) {
        SafeArrayDestroyDescriptor(psa);
        return NULL;
    }
    return psa;
}

SAFEARRAY *WINAPI SafeArrayCreate(VARTYPE vt, UINT dims, SAFEARRAYBOUND *b) { return create(vt, dims, b); }
SAFEARRAY *WINAPI SafeArrayCreateEx(VARTYPE vt, UINT dims, SAFEARRAYBOUND *b, PVOID extra)
{
    SAFEARRAY *psa = create(vt, dims, b);
    if (psa && extra && (vt == VT_UNKNOWN || vt == VT_DISPATCH))
        *iid_slot(psa) = *(GUID *)extra;
    return psa;
}
SAFEARRAY *WINAPI SafeArrayCreateVector(VARTYPE vt, LONG lbound, ULONG n)
{
    SAFEARRAYBOUND b = { n, lbound };
    return create(vt, 1, &b);
}
SAFEARRAY *WINAPI SafeArrayCreateVectorEx(VARTYPE vt, LONG lbound, ULONG n, PVOID extra)
{
    SAFEARRAYBOUND b = { n, lbound };
    return SafeArrayCreateEx(vt, 1, &b, extra);
}

static void release_cells(SAFEARRAY *psa, ULONG first)
{
    ULONG n = cell_count(psa);
    if (!psa->pvData)
        return;
    for (ULONG i = first; i < n; i++) {
        void *cell = (BYTE *)psa->pvData + i * psa->cbElements;
        if (psa->fFeatures & FADF_BSTR) {
            SysFreeString(*(BSTR *)cell);
            *(BSTR *)cell = NULL;
        } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
            IUnknown *u = *(IUnknown **)cell;
            if (u)
                u->lpVtbl->Release(u);
            *(IUnknown **)cell = NULL;
        } else if (psa->fFeatures & FADF_VARIANT)
            VariantClear(cell);
    }
}

HRESULT WINAPI SafeArrayDestroyData(SAFEARRAY *psa)
{
    if (!psa)
        return E_INVALIDARG;
    if (psa->cLocks)
        return DISP_E_ARRAYISLOCKED;
    release_cells(psa, 0);
    if (!(psa->fFeatures & (FADF_STATIC | FADF_AUTO | FADF_EMBEDDED)) && psa->pvData) {
        CoTaskMemFree(psa->pvData);
        psa->pvData = NULL;
    }
    return S_OK;
}

HRESULT WINAPI SafeArrayDestroyDescriptor(SAFEARRAY *psa)
{
    if (!psa)
        return E_INVALIDARG;
    if (psa->cLocks)
        return DISP_E_ARRAYISLOCKED;
    if (!(psa->fFeatures & (FADF_STATIC | FADF_AUTO | FADF_EMBEDDED)))
        CoTaskMemFree((BYTE *)psa - HDR);
    return S_OK;
}

HRESULT WINAPI SafeArrayDestroy(SAFEARRAY *psa)
{
    if (!psa)
        return S_OK;
    if (psa->cLocks)
        return DISP_E_ARRAYISLOCKED;
    HRESULT hr = SafeArrayDestroyData(psa);
    if (FAILED(hr))
        return hr;
    return SafeArrayDestroyDescriptor(psa);
}

HRESULT WINAPI SafeArrayLock(SAFEARRAY *psa)
{
    if (!psa)
        return E_INVALIDARG;
    if (psa->cLocks >= 0xFFFF)
        return E_UNEXPECTED;
    psa->cLocks++;
    return S_OK;
}

HRESULT WINAPI SafeArrayUnlock(SAFEARRAY *psa)
{
    if (!psa)
        return E_INVALIDARG;
    if (!psa->cLocks)
        return E_UNEXPECTED;
    psa->cLocks--;
    return S_OK;
}

HRESULT WINAPI SafeArrayAccessData(SAFEARRAY *psa, void **data)
{
    if (!psa || !data)
        return E_INVALIDARG;
    HRESULT hr = SafeArrayLock(psa);
    *data = SUCCEEDED(hr) ? psa->pvData : NULL;
    return hr;
}

HRESULT WINAPI SafeArrayUnaccessData(SAFEARRAY *psa) { return SafeArrayUnlock(psa); }

UINT WINAPI SafeArrayGetDim(SAFEARRAY *psa) { return psa ? psa->cDims : 0; }
UINT WINAPI SafeArrayGetElemsize(SAFEARRAY *psa) { return psa ? psa->cbElements : 0; }

HRESULT WINAPI SafeArrayGetUBound(SAFEARRAY *psa, UINT dim, LONG *out)
{
    if (!psa || !out)
        return E_INVALIDARG;
    if (!dim || dim > psa->cDims)
        return DISP_E_BADINDEX;
    SAFEARRAYBOUND *b = &psa->rgsabound[psa->cDims - dim];
    *out = b->lLbound + (LONG)b->cElements - 1;
    return S_OK;
}

HRESULT WINAPI SafeArrayGetLBound(SAFEARRAY *psa, UINT dim, LONG *out)
{
    if (!psa || !out)
        return E_INVALIDARG;
    if (!dim || dim > psa->cDims)
        return DISP_E_BADINDEX;
    *out = psa->rgsabound[psa->cDims - dim].lLbound;
    return S_OK;
}

/* indices[k] belongs to creation dimension k (stored at rgsabound[cDims-1-k]) */
HRESULT WINAPI SafeArrayPtrOfIndex(SAFEARRAY *psa, LONG *idx, void **out)
{
    if (!psa || !idx || !out)
        return E_INVALIDARG;
    if (!psa->pvData)
        return E_INVALIDARG;
    ULONG cell = 0, stride = 1;
    for (int k = 0; k < psa->cDims; k++) {
        SAFEARRAYBOUND *b = &psa->rgsabound[psa->cDims - 1 - k];
        LONG off = idx[k] - b->lLbound;
        if (off < 0 || (ULONG)off >= b->cElements)
            return DISP_E_BADINDEX;
        cell += off * stride;
        stride *= b->cElements;
    }
    *out = (BYTE *)psa->pvData + cell * psa->cbElements;
    return S_OK;
}

HRESULT WINAPI SafeArrayGetElement(SAFEARRAY *psa, LONG *idx, void *out)
{
    void *cell;
    if (!psa || !idx || !out)
        return E_INVALIDARG;
    HRESULT hr = SafeArrayLock(psa);
    if (FAILED(hr))
        return hr;
    hr = SafeArrayPtrOfIndex(psa, idx, &cell);
    if (SUCCEEDED(hr)) {
        if (psa->fFeatures & FADF_BSTR) {
            BSTR s = *(BSTR *)cell;
            *(BSTR *)out = s ? SysAllocStringByteLen((LPCSTR)s, SysStringByteLen(s)) : NULL;
            if (s && !*(BSTR *)out)
                hr = E_OUTOFMEMORY;
        } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
            IUnknown *u = *(IUnknown **)cell;
            if (u)
                u->lpVtbl->AddRef(u);
            *(IUnknown **)out = u;
        } else if (psa->fFeatures & FADF_VARIANT) {
            VariantInit(out);
            hr = VariantCopy(out, cell);
        } else
            memcpy(out, cell, psa->cbElements);
    }
    SafeArrayUnlock(psa);
    return hr;
}

/* for BSTR/interface arrays data IS the BSTR / interface pointer; otherwise it points at the value */
HRESULT WINAPI SafeArrayPutElement(SAFEARRAY *psa, LONG *idx, void *data)
{
    void *cell;
    if (!psa || !idx)
        return E_INVALIDARG;
    HRESULT hr = SafeArrayLock(psa);
    if (FAILED(hr))
        return hr;
    hr = SafeArrayPtrOfIndex(psa, idx, &cell);
    if (SUCCEEDED(hr)) {
        if (psa->fFeatures & FADF_BSTR) {
            BSTR s = data, n = NULL;
            if (s) {
                n = SysAllocStringByteLen((LPCSTR)s, SysStringByteLen(s));
                if (!n)
                    hr = E_OUTOFMEMORY;
            }
            if (SUCCEEDED(hr)) {
                SysFreeString(*(BSTR *)cell);
                *(BSTR *)cell = n;
            }
        } else if (psa->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
            IUnknown *u = data, *old = *(IUnknown **)cell;
            if (u)
                u->lpVtbl->AddRef(u);
            if (old)
                old->lpVtbl->Release(old);
            *(IUnknown **)cell = u;
        } else if (psa->fFeatures & FADF_VARIANT) {
            if (!data)
                hr = E_INVALIDARG;
            else
                hr = VariantCopy(cell, data);
        } else if (data)
            memcpy(cell, data, psa->cbElements);
        else
            hr = E_INVALIDARG;
    }
    SafeArrayUnlock(psa);
    return hr;
}

HRESULT WINAPI SafeArrayCopyData(SAFEARRAY *src, SAFEARRAY *dst)
{
    if (!src || !dst || src->cDims != dst->cDims || src->cbElements != dst->cbElements)
        return E_INVALIDARG;
    for (USHORT i = 0; i < src->cDims; i++)
        if (src->rgsabound[i].cElements != dst->rgsabound[i].cElements)
            return E_INVALIDARG;
    ULONG n = cell_count(src);
    release_cells(dst, 0);
    for (ULONG i = 0; i < n; i++) {
        void *s = (BYTE *)src->pvData + i * src->cbElements, *d = (BYTE *)dst->pvData + i * dst->cbElements;
        if (src->fFeatures & FADF_BSTR) {
            BSTR b = *(BSTR *)s;
            *(BSTR *)d = b ? SysAllocStringByteLen((LPCSTR)b, SysStringByteLen(b)) : NULL;
        } else if (src->fFeatures & (FADF_UNKNOWN | FADF_DISPATCH)) {
            IUnknown *u = *(IUnknown **)s;
            if (u)
                u->lpVtbl->AddRef(u);
            *(IUnknown **)d = u;
        } else if (src->fFeatures & FADF_VARIANT) {
            VariantInit(d);
            HRESULT hr = VariantCopy(d, s);
            if (FAILED(hr))
                return hr;
        } else
            memcpy(d, s, src->cbElements);
    }
    return S_OK;
}

HRESULT WINAPI SafeArrayCopy(SAFEARRAY *src, SAFEARRAY **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!src)
        return S_OK;
    SAFEARRAY *d;
    HRESULT hr = SafeArrayAllocDescriptor(src->cDims, &d);
    if (FAILED(hr))
        return hr;
    memcpy((BYTE *)d - HDR, (BYTE *)src - HDR, HDR);
    d->fFeatures = src->fFeatures & ~(FADF_AUTO | FADF_STATIC | FADF_EMBEDDED | FADF_FIXEDSIZE);
    d->cbElements = src->cbElements;
    memcpy(d->rgsabound, src->rgsabound, src->cDims * sizeof(SAFEARRAYBOUND));
    if (src->pvData) {
        hr = SafeArrayAllocData(d);
        if (SUCCEEDED(hr))
            hr = SafeArrayCopyData(src, d);
        if (FAILED(hr)) {
            SafeArrayDestroy(d);
            return hr;
        }
    }
    *out = d;
    return S_OK;
}

/* only the last dimension (rgsabound[0], the slowest varying) may change */
HRESULT WINAPI SafeArrayRedim(SAFEARRAY *psa, SAFEARRAYBOUND *nb)
{
    if (!psa || !nb)
        return E_INVALIDARG;
    if (psa->cLocks || (psa->fFeatures & FADF_FIXEDSIZE))
        return DISP_E_ARRAYISLOCKED;
    SAFEARRAYBOUND *b = &psa->rgsabound[0];
    ULONG old_cells = cell_count(psa);
    ULONG per = b->cElements ? old_cells / b->cElements : 1;
    if (!b->cElements) {
        per = 1;
        for (USHORT i = 1; i < psa->cDims; i++)
            per *= psa->rgsabound[i].cElements;
    }
    ULONG new_cells = per * nb->cElements;
    if (new_cells < old_cells)
        release_cells(psa, new_cells);
    ULONG nbytes = new_cells * psa->cbElements;
    void *nd = CoTaskMemAlloc(nbytes ? nbytes : 1);
    if (!nd)
        return E_OUTOFMEMORY;
    memset(nd, 0, new_cells * psa->cbElements);
    if (psa->pvData) {
        ULONG keep = (new_cells < old_cells ? new_cells : old_cells) * psa->cbElements;
        memcpy(nd, psa->pvData, keep);
        if (!(psa->fFeatures & (FADF_STATIC | FADF_AUTO | FADF_EMBEDDED)))
            CoTaskMemFree(psa->pvData);
    }
    psa->pvData = nd;
    *b = *nb;
    return S_OK;
}

HRESULT WINAPI SafeArrayGetVartype(SAFEARRAY *psa, VARTYPE *vt)
{
    if (!psa || !vt)
        return E_INVALIDARG;
    if (psa->fFeatures & FADF_RECORD)
        *vt = VT_RECORD;
    else if (psa->fFeatures & FADF_HAVEIID)
        *vt = (psa->fFeatures & FADF_DISPATCH) ? VT_DISPATCH : VT_UNKNOWN;
    else if (psa->fFeatures & FADF_HAVEVARTYPE)
        *vt = (VARTYPE)*vt_slot(psa);
    else if (psa->fFeatures & FADF_BSTR)
        *vt = VT_BSTR;
    else if (psa->fFeatures & FADF_VARIANT)
        *vt = VT_VARIANT;
    else if (psa->fFeatures & FADF_DISPATCH)
        *vt = VT_DISPATCH;
    else if (psa->fFeatures & FADF_UNKNOWN)
        *vt = VT_UNKNOWN;
    else
        return E_INVALIDARG;
    return S_OK;
}

HRESULT WINAPI SafeArraySetIID(SAFEARRAY *psa, REFGUID iid)
{
    if (!psa || !iid || !(psa->fFeatures & FADF_HAVEIID))
        return E_INVALIDARG;
    *iid_slot(psa) = *iid;
    return S_OK;
}

HRESULT WINAPI SafeArrayGetIID(SAFEARRAY *psa, GUID *iid)
{
    if (!psa || !iid || !(psa->fFeatures & FADF_HAVEIID))
        return E_INVALIDARG;
    *iid = *iid_slot(psa);
    return S_OK;
}

HRESULT WINAPI SafeArraySetRecordInfo(SAFEARRAY *psa, IRecordInfo *ri) { return E_NOTIMPL; }
HRESULT WINAPI SafeArrayGetRecordInfo(SAFEARRAY *psa, IRecordInfo **ri)
{
    if (ri)
        *ri = NULL;
    return E_NOTIMPL;
}
