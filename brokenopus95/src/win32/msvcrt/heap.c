/* The C heap: malloc and friends on a private Win32 heap, the new handler
 * hook shared with operator new, and the _heap* inspection routines. */
#include "crt.h"

int crt_new_mode;
int (*crt_new_handler)(size_t);

static int call_new_handler(size_t n)
{
    int (*h)(size_t) = crt_new_handler;
    return h ? h(n) : 0;
}

static void *raw_alloc(size_t n, DWORD flags)
{
    if (n > 0xFFFFFFE0u) {
        errno = ENOMEM;
        return NULL;
    }
    for (;;) {
        void *p = HeapAlloc(crt_heap, flags, n ? n : 1);
        if (p)
            return p;
        if (!crt_new_mode || !call_new_handler(n)) {
            errno = ENOMEM;
            return NULL;
        }
    }
}

void *malloc(size_t n) { return raw_alloc(n, 0); }

void *crt_malloc_nofail(size_t n)
{
    void *p = raw_alloc(n, 0);
    if (!p)
        crt_rt_error(18, "R6018\r\n- unexpected heap error");
    return p;
}

void *calloc(size_t n, size_t m)
{
    if (m && n > 0xFFFFFFE0u / m) {
        errno = ENOMEM;
        return NULL;
    }
    return raw_alloc(n * m, HEAP_ZERO_MEMORY);
}

void free(void *p)
{
    if (p)
        HeapFree(crt_heap, 0, p);
}

void *realloc(void *p, size_t n)
{
    if (!p)
        return malloc(n);
    if (!n) {
        free(p);
        return NULL;
    }
    for (;;) {
        void *q = HeapReAlloc(crt_heap, 0, p, n);
        if (q)
            return q;
        if (!crt_new_mode || !call_new_handler(n)) {
            errno = ENOMEM;
            return NULL;
        }
    }
}

size_t _msize(void *p)
{
    if (!p)
        return (size_t)-1;
    return HeapSize(crt_heap, 0, p);
}

void *_expand(void *p, size_t n)
{
    if (!p || n > 0xFFFFFFE0u) {
        errno = p ? ENOMEM : EINVAL;
        return NULL;
    }
    void *q = HeapReAlloc(crt_heap, HEAP_REALLOC_IN_PLACE_ONLY, p, n ? n : 1);
    if (!q)
        errno = ENOMEM;
    return q;
}

void *_recalloc(void *p, size_t n, size_t m)
{
    if (m && n > 0xFFFFFFE0u / m) {
        errno = ENOMEM;
        return NULL;
    }
    size_t old = p ? _msize(p) : 0;
    void *q = realloc(p, n * m);
    if (q && n * m > old)
        memset((char *)q + old, 0, n * m - old);
    return q;
}

#define _HEAPEMPTY (-1)
#define _HEAPOK (-2)
#define _HEAPBADBEGIN (-3)
#define _HEAPBADNODE (-4)
#define _HEAPEND (-5)
#define _HEAPBADPTR (-6)
#define _FREEENTRY 0
#define _USEDENTRY 1

typedef struct {
    int *_pentry;
    size_t _size;
    int _useflag;
} heapinfo_t;

int _heapchk(void)
{
    return HeapValidate(crt_heap, 0, NULL) ? _HEAPOK : _HEAPBADNODE;
}

int _heapmin(void)
{
    HeapCompact(crt_heap, 0);
    return 0;
}

int _heapset(unsigned int fill)
{
    return _heapchk();
}

int _heapadd(void *p, size_t n)
{
    errno = ENOSYS;
    return -1;
}

size_t _heapused(size_t *used, size_t *commit)
{
    errno = ENOSYS;
    return 0;
}

int _heapwalk(heapinfo_t *hi)
{
    PROCESS_HEAP_ENTRY e;
    memset(&e, 0, sizeof e);
    if (hi->_pentry) {
        /* find the entry we returned last time, then step past it */
        int found = 0;
        while (HeapWalk(crt_heap, &e))
            if (e.lpData == hi->_pentry) {
                found = 1;
                break;
            }
        if (!found)
            return _HEAPBADPTR;
    }
    for (;;) {
        if (!HeapWalk(crt_heap, &e))
            return hi->_pentry ? _HEAPEND : _HEAPEMPTY;
        if (e.lpData && e.cbData)
            break;
    }
    hi->_pentry = e.lpData;
    hi->_size = e.cbData;
    hi->_useflag = (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) ? _USEDENTRY : _FREEENTRY;
    return _HEAPOK;
}

HANDLE _get_heap_handle(void) { return crt_heap; }

static size_t sbh_threshold;
size_t _get_sbh_threshold(void) { return sbh_threshold; }
int _set_sbh_threshold(size_t n)
{
    if (n > 1016)
        return 0;
    sbh_threshold = n;
    return 1;
}

int _set_new_mode(int mode)
{
    int old = crt_new_mode;
    crt_new_mode = mode;
    return old;
}

int _query_new_mode(void) { return crt_new_mode; }

typedef int(CDECL *PNH)(size_t);

PNH _set_new_handler(PNH h)
{
    PNH old = crt_new_handler;
    crt_new_handler = h;
    return old;
}

PNH _query_new_handler(void) { return crt_new_handler; }

/* C++ spellings of the same hooks */
PNH cxx_set_new_handler(PNH h) ASMNAME("?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z");
PNH cxx_set_new_handler(PNH h) { return _set_new_handler(h); }
PNH cxx_query_new_handler(void) ASMNAME("?_query_new_handler@@YAP6AHI@ZXZ");
PNH cxx_query_new_handler(void) { return crt_new_handler; }
int cxx_set_new_mode(int m) ASMNAME("?_set_new_mode@@YAHH@Z");
int cxx_set_new_mode(int m) { return _set_new_mode(m); }
int cxx_query_new_mode(void) ASMNAME("?_query_new_mode@@YAHXZ");
int cxx_query_new_mode(void) { return crt_new_mode; }

/* the standard set_new_handler takes a void(void) function; adapt it */
typedef void(CDECL *new_handler_t)(void);
static new_handler_t std_handler;
static int CDECL std_handler_thunk(size_t n)
{
    if (std_handler) {
        std_handler();
        return 1;
    }
    return 0;
}

new_handler_t cxx_set_new_handler_std(new_handler_t h) ASMNAME("?set_new_handler@@YAP6AXXZP6AXXZ@Z");
new_handler_t cxx_set_new_handler_std(new_handler_t h)
{
    new_handler_t old = std_handler;
    std_handler = h;
    crt_new_handler = h ? std_handler_thunk : NULL;
    return old;
}

/* operator new / delete (the runtime's new returns NULL on failure) */
void *cxx_new(size_t n) ASMNAME("??2@YAPAXI@Z");
void *cxx_new(size_t n)
{
    for (;;) {
        void *p = HeapAlloc(crt_heap, 0, n ? n : 1);
        if (p)
            return p;
        if (!call_new_handler(n))
            return NULL;
    }
}

void cxx_delete(void *p) ASMNAME("??3@YAXPAX@Z");
void cxx_delete(void *p) { free(p); }

void *cxx_new_array(size_t n) ASMNAME("??_U@YAPAXI@Z");
void *cxx_new_array(size_t n) { return cxx_new(n); }

void cxx_delete_array(void *p) ASMNAME("??_V@YAXPAX@Z");
void cxx_delete_array(void *p) { free(p); }

/* debug-heap flavoured operator new(size, blocktype, file, line) */
void *cxx_new_dbg(size_t n, int type, const char *file, int line) ASMNAME("??2@YAPAXIHPBDH@Z");
void *cxx_new_dbg(size_t n, int type, const char *file, int line) { return cxx_new(n); }

void *_malloc_dbg(size_t n, int type, const char *f, int l) { return malloc(n); }
void *_calloc_dbg(size_t n, size_t m, int type, const char *f, int l) { return calloc(n, m); }
void *_realloc_dbg(void *p, size_t n, int type, const char *f, int l) { return realloc(p, n); }
void _free_dbg(void *p, int type) { free(p); }
size_t _msize_dbg(void *p, int type) { return _msize(p); }
