/* Dynamic pointer arrays (DPA) and dynamic structure arrays (DSA). Their
 * leading fields are laid out the way the headers' accessor macros expect
 * (the item count first, then the item storage). */
#include "cc.h"

typedef struct _DPA {
    int count;
    void **ptrs;
    HANDLE heap;
    int grow;
    int alloc;
} DPA_;

typedef struct _DSA {
    int count;
    BYTE *items;
    int alloc;
    int size;
    int grow;
} DSA_;

typedef int(CALLBACK *DPACMP)(void *, void *, LPARAM);
typedef int(CALLBACK *DPAENUM)(void *, void *);
typedef void *(CALLBACK *DPAMERGE)(UINT, void *, void *, LPARAM);

/* ------------------------------------------------------------------ DPA */
HDPA WINAPI DPA_CreateEx(INT grow, HANDLE heap)
{
    if (!heap)
        heap = GetProcessHeap();
    DPA_ *d = HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof *d);
    if (!d)
        return NULL;
    d->heap = heap;
    d->grow = grow > 0 ? grow : 8;
    return (HDPA)d;
}

HDPA WINAPI DPA_Create(INT grow) { return DPA_CreateEx(grow, NULL); }

BOOL WINAPI DPA_Destroy(HDPA h)
{
    DPA_ *d = (DPA_ *)h;
    if (!d)
        return FALSE;
    if (d->ptrs)
        HeapFree(d->heap, 0, d->ptrs);
    return HeapFree(d->heap, 0, d);
}

BOOL WINAPI DPA_Grow(HDPA h, INT n)
{
    DPA_ *d = (DPA_ *)h;
    if (!d)
        return FALSE;
    if (n <= d->alloc)
        return TRUE;
    n = ((n + d->grow - 1) / d->grow) * d->grow;
    void **p = d->ptrs ? HeapReAlloc(d->heap, HEAP_ZERO_MEMORY, d->ptrs, n * sizeof(void *))
                       : HeapAlloc(d->heap, HEAP_ZERO_MEMORY, n * sizeof(void *));
    if (!p)
        return FALSE;
    d->ptrs = p;
    d->alloc = n;
    return TRUE;
}

HDPA WINAPI DPA_Clone(HDPA src, HDPA dst)
{
    DPA_ *s = (DPA_ *)src, *d = (DPA_ *)dst;
    if (!s)
        return NULL;
    if (!d) {
        d = (DPA_ *)DPA_CreateEx(s->grow, s->heap);
        if (!d)
            return NULL;
    }
    d->count = 0;
    if (!DPA_Grow((HDPA)d, s->count ? s->count : 1))
        return NULL;
    if (s->count)
        memcpy(d->ptrs, s->ptrs, s->count * sizeof(void *));
    d->count = s->count;
    return (HDPA)d;
}

LPVOID WINAPI DPA_GetPtr(HDPA h, INT_PTR i)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || i < 0 || i >= d->count)
        return NULL;
    return d->ptrs[i];
}

INT WINAPI DPA_GetPtrIndex(HDPA h, LPCVOID p)
{
    DPA_ *d = (DPA_ *)h;
    if (!d)
        return -1;
    for (int i = 0; i < d->count; i++)
        if (d->ptrs[i] == p)
            return i;
    return -1;
}

INT WINAPI DPA_InsertPtr(HDPA h, INT i, LPVOID p)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || i < 0)
        return -1;
    if (i > d->count)
        i = d->count;
    if (!DPA_Grow(h, d->count + 1))
        return -1;
    memmove(d->ptrs + i + 1, d->ptrs + i, (d->count - i) * sizeof(void *));
    d->ptrs[i] = p;
    d->count++;
    return i;
}

BOOL WINAPI DPA_SetPtr(HDPA h, INT i, LPVOID p)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || i < 0)
        return FALSE;
    if (i >= d->count) {
        if (!DPA_Grow(h, i + 1))
            return FALSE;
        d->count = i + 1;
    }
    d->ptrs[i] = p;
    return TRUE;
}

LPVOID WINAPI DPA_DeletePtr(HDPA h, INT i)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || i < 0 || i >= d->count)
        return NULL;
    void *p = d->ptrs[i];
    memmove(d->ptrs + i, d->ptrs + i + 1, (d->count - i - 1) * sizeof(void *));
    d->count--;
    return p;
}

BOOL WINAPI DPA_DeleteAllPtrs(HDPA h)
{
    DPA_ *d = (DPA_ *)h;
    if (!d)
        return FALSE;
    if (d->ptrs)
        HeapFree(d->heap, 0, d->ptrs);
    d->ptrs = NULL;
    d->count = d->alloc = 0;
    return TRUE;
}

/* merge sort: stable, like the original, and never recursion-deep */
static void msort(void **a, void **tmp, int n, DPACMP cmp, LPARAM lp)
{
    for (int width = 1; width < n; width *= 2) {
        for (int lo = 0; lo < n; lo += 2 * width) {
            int mid = lo + width, hi = lo + 2 * width;
            if (mid > n)
                mid = n;
            if (hi > n)
                hi = n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi)
                tmp[k++] = cmp(a[i], a[j], lp) <= 0 ? a[i++] : a[j++];
            while (i < mid)
                tmp[k++] = a[i++];
            while (j < hi)
                tmp[k++] = a[j++];
        }
        memcpy(a, tmp, n * sizeof(void *));
    }
}

BOOL WINAPI DPA_Sort(HDPA h, PFNDPACOMPARE cmp, LPARAM lp)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || !cmp)
        return FALSE;
    if (d->count < 2)
        return TRUE;
    void **tmp = CC_ALLOC(d->count * sizeof(void *));
    if (!tmp)
        return FALSE;
    msort(d->ptrs, tmp, d->count, (DPACMP)cmp, lp);
    CC_FREE(tmp);
    return TRUE;
}

INT WINAPI DPA_Search(HDPA h, LPVOID find, INT start, PFNDPACOMPARE cmp, LPARAM lp, UINT opts)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || !cmp)
        return -1;
    DPACMP c = (DPACMP)cmp;
    if (!(opts & DPAS_SORTED)) {
        for (int i = start < 0 ? 0 : start; i < d->count; i++)
            if (!c(find, d->ptrs[i], lp))
                return i;
        return -1;
    }
    int lo = 0, hi = d->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, r = c(find, d->ptrs[mid], lp);
        if (!r)
            return mid;
        if (r < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    if (opts & (DPAS_INSERTBEFORE | DPAS_INSERTAFTER))
        return lo;
    return -1;
}

void WINAPI DPA_EnumCallback(HDPA h, PFNDPAENUMCALLBACK fn, LPVOID data)
{
    DPA_ *d = (DPA_ *)h;
    if (!d || !fn)
        return;
    for (int i = 0; i < d->count; i++)
        if (!((DPAENUM)fn)(d->ptrs[i], data))
            break;
}

void WINAPI DPA_DestroyCallback(HDPA h, PFNDPAENUMCALLBACK fn, LPVOID data)
{
    DPA_EnumCallback(h, fn, data);
    DPA_Destroy(h);
}

/* both arrays sorted by cmp; merge src into dst calling the merge callback */
BOOL WINAPI DPA_Merge(HDPA dst, HDPA src, DWORD flags, PFNDPACOMPARE cmp, PFNDPAMERGE merge, LPARAM lp)
{
    DPA_ *d = (DPA_ *)dst, *s = (DPA_ *)src;
    if (!d || !s || !cmp || !merge)
        return FALSE;
    DPACMP c = (DPACMP)cmp;
    DPAMERGE m = (DPAMERGE)merge;
    if (!(flags & DPAM_SORTED)) {
        DPA_Sort(dst, cmp, lp);
        DPA_Sort(src, cmp, lp);
    }
    int i = d->count - 1, j = s->count - 1;
    while (i >= 0 || j >= 0) {
        int r = i < 0 ? 1 : j < 0 ? -1 : c(d->ptrs[i], s->ptrs[j], lp);
        if (!r) {
            void *p = m(DPAMM_MERGE, d->ptrs[i], s->ptrs[j], lp);
            if (p)
                d->ptrs[i] = p;
            i--;
            j--;
        } else if (r > 0) {
            /* only in src: insert after i */
            if (flags & DPAM_UNION) {
                void *p = m(DPAMM_INSERT, s->ptrs[j], NULL, lp);
                if (p)
                    DPA_InsertPtr(dst, i + 1, p);
            }
            j--;
        } else {
            /* only in dst */
            if (flags & DPAM_INTERSECT) {
                void *p = DPA_DeletePtr(dst, i);
                m(DPAMM_DELETE, p, NULL, lp);
            }
            i--;
        }
    }
    return TRUE;
}

/* ------------------------------------------------------------------ DSA */
HDSA WINAPI DSA_Create(INT size, INT grow)
{
    if (size <= 0)
        return NULL;
    DSA_ *d = CC_ALLOC(sizeof *d);
    if (!d)
        return NULL;
    d->size = size;
    d->grow = grow > 0 ? grow : 8;
    return (HDSA)d;
}

BOOL WINAPI DSA_Destroy(HDSA h)
{
    DSA_ *d = (DSA_ *)h;
    if (!d)
        return FALSE;
    CC_FREE(d->items);
    CC_FREE(d);
    return TRUE;
}

BOOL WINAPI DSA_GetItem(HDSA h, INT i, LPVOID out)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || !out || i < 0 || i >= d->count)
        return FALSE;
    memcpy(out, d->items + i * d->size, d->size);
    return TRUE;
}

LPVOID WINAPI DSA_GetItemPtr(HDSA h, INT i)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || i < 0 || i >= d->count)
        return NULL;
    return d->items + i * d->size;
}

static BOOL dsa_grow(DSA_ *d, int n)
{
    if (n <= d->alloc)
        return TRUE;
    n = ((n + d->grow - 1) / d->grow) * d->grow;
    BYTE *p = CC_REALLOC(d->items, n * d->size);
    if (!p)
        return FALSE;
    d->items = p;
    d->alloc = n;
    return TRUE;
}

INT WINAPI DSA_InsertItem(HDSA h, INT i, const void *item)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || i < 0)
        return -1;
    if (i > d->count)
        i = d->count;
    if (!dsa_grow(d, d->count + 1))
        return -1;
    memmove(d->items + (i + 1) * d->size, d->items + i * d->size, (d->count - i) * d->size);
    if (item)
        memcpy(d->items + i * d->size, item, d->size);
    else
        memset(d->items + i * d->size, 0, d->size);
    d->count++;
    return i;
}

BOOL WINAPI DSA_SetItem(HDSA h, INT i, const void *item)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || i < 0)
        return FALSE;
    if (i >= d->count) {
        if (!dsa_grow(d, i + 1))
            return FALSE;
        d->count = i + 1;
    }
    memcpy(d->items + i * d->size, item, d->size);
    return TRUE;
}

BOOL WINAPI DSA_DeleteItem(HDSA h, INT i)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || i < 0 || i >= d->count)
        return FALSE;
    memmove(d->items + i * d->size, d->items + (i + 1) * d->size, (d->count - i - 1) * d->size);
    d->count--;
    return TRUE;
}

BOOL WINAPI DSA_DeleteAllItems(HDSA h)
{
    DSA_ *d = (DSA_ *)h;
    if (!d)
        return FALSE;
    CC_FREE(d->items);
    d->items = NULL;
    d->count = d->alloc = 0;
    return TRUE;
}

void WINAPI DSA_EnumCallback(HDSA h, PFNDSAENUMCALLBACK fn, LPVOID data)
{
    DSA_ *d = (DSA_ *)h;
    if (!d || !fn)
        return;
    for (int i = 0; i < d->count; i++)
        if (!((DPAENUM)fn)(d->items + i * d->size, data))
            break;
}

void WINAPI DSA_DestroyCallback(HDSA h, PFNDSAENUMCALLBACK fn, LPVOID data)
{
    DSA_EnumCallback(h, fn, data);
    DSA_Destroy(h);
}
