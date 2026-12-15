/* OLE32 internal definitions. */
#ifndef OLE_H
#define OLE_H
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <ole2.h>
#include "../shell32/latereg.h"

typedef struct {
    LONG com_inits;   /* CoInitialize(Ex) nesting */
    LONG ole_inits;   /* OleInitialize nesting */
    DWORD model;      /* COINIT_* of the first CoInitializeEx */
    IErrorInfo *error;
} THREADSTATE;

THREADSTATE *ole_thread(void);
void ole_log(const char *fmt, ...);
int ole_fmt(char *out, int n, const char *fmt, ...);
void *ole_alloc(SIZE_T n);
void ole_free(void *p);
extern HINSTANCE ole_inst;

/* guid.c */
int guid_to_ansi(REFGUID g, char *out);            /* {...}, 38 chars + NUL */
BOOL guid_from_ansi(const char *s, GUID *g);

/* com.c */
HRESULT com_class_object(REFCLSID clsid, DWORD ctx, REFIID riid, void **out);

/* the process-heap IMalloc (malloc.c) */
extern IMalloc ole_malloc;

#define OLE_ARRAY(a) (sizeof(a) / sizeof((a)[0]))
#endif
