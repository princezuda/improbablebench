/* The clipboard. Data put on it is copied into shared memory, so it
 * survives the process that put it there and can be read by any other;
 * each process receives its own HGLOBAL copy when it asks for a format.
 * Text formats (CF_TEXT, CF_OEMTEXT, CF_UNICODETEXT) and bitmap formats
 * (CF_BITMAP, CF_DIB) are synthesised from each other. Delayed rendering
 * (SetClipboardData with NULL) asks the owner with WM_RENDERFORMAT. */
#include "user.h"

#define MAX_FORMATS 32
typedef struct {
    UINT fmt;
    void *data;         /* shared copy (HGLOBAL formats) */
    DWORD size;
    HANDLE handle;      /* GDI handle formats (CF_BITMAP, CF_PALETTE) */
    BOOL delayed;
} CLIPFMT;

static CLIPFMT clip[MAX_FORMATS];
static int nclip;
static HWND clip_owner, clip_open_hwnd, clip_viewer;
static DWORD clip_open_tid, clip_open_pid;
static BOOL clip_changed;
static DWORD clip_seq = 1;

/* handles handed to a process: freed by that process on its next clipboard call */
typedef struct {
    DWORD pid;
    UINT fmt;
    HGLOBAL h;
} GIVEN;
static GIVEN given[64];

static void free_given_for_me(void)
{
    DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 64; i++)
        if (given[i].h && given[i].pid == pid) {
            GlobalFree(given[i].h);
            given[i].h = NULL;
        }
}

static void remember_given(UINT fmt, HGLOBAL h)
{
    DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 64; i++)
        if (given[i].h && given[i].pid == pid && given[i].fmt == fmt) {
            GlobalFree(given[i].h);
            given[i].h = NULL;
        }
    for (int i = 0; i < 64; i++)
        if (!given[i].h) {
            given[i].pid = pid;
            given[i].fmt = fmt;
            given[i].h = h;
            return;
        }
}

static CLIPFMT *find(UINT fmt)
{
    for (int i = 0; i < nclip; i++)
        if (clip[i].fmt == fmt)
            return &clip[i];
    return NULL;
}

static void clear_all(void)
{
    for (int i = 0; i < nclip; i++) {
        if (clip[i].data)
            InfSharedFree(clip[i].data);
        if (clip[i].handle)
            DeleteObject(clip[i].handle);
    }
    nclip = 0;
}

void clipboard_process_cleanup(DWORD pid)
{
    if (clip_open_pid == pid) {
        clip_open_hwnd = NULL;
        clip_open_tid = clip_open_pid = 0;
    }
    for (int i = 0; i < 64; i++)
        if (given[i].pid == pid)
            given[i].h = NULL;
    /* delayed formats of a vanished owner can never be rendered */
    if (clip_owner && !wnd_get(clip_owner))
        for (int i = 0; i < nclip; i++)
            if (clip[i].delayed) {
                clip[i] = clip[--nclip];
                i--;
            }
}

BOOL WINAPI OpenClipboard(HWND h)
{
    LOCK();
    if (clip_open_tid && clip_open_tid != GetCurrentThreadId()) {
        /* a dead opener must not lock everyone out */
        if (queue_for_thread(clip_open_tid)) {
            UNLOCK();
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
    }
    clip_open_tid = GetCurrentThreadId();
    clip_open_pid = GetCurrentProcessId();
    clip_open_hwnd = h;
    clip_changed = FALSE;
    free_given_for_me();
    UNLOCK();
    return TRUE;
}

BOOL WINAPI CloseClipboard(void)
{
    LOCK();
    if (clip_open_tid != GetCurrentThreadId()) {
        UNLOCK();
        SetLastError(ERROR_CLIPBOARD_NOT_OPEN);
        return FALSE;
    }
    clip_open_tid = clip_open_pid = 0;
    clip_open_hwnd = NULL;
    BOOL changed = clip_changed;
    HWND viewer = clip_viewer;
    UNLOCK();
    if (changed && viewer)
        SendNotifyMessageA(viewer, WM_DRAWCLIPBOARD, 0, 0);
    return TRUE;
}

BOOL WINAPI EmptyClipboard(void)
{
    LOCK();
    if (clip_open_tid != GetCurrentThreadId()) {
        UNLOCK();
        SetLastError(ERROR_CLIPBOARD_NOT_OPEN);
        return FALSE;
    }
    HWND old = clip_owner;
    UNLOCK();
    if (old && old != clip_open_hwnd && IsWindow(old))
        SendMessageTimeoutA(old, WM_DESTROYCLIPBOARD, 0, 0, SMTO_ABORTIFHUNG, 2000, NULL);
    LOCK();
    clear_all();
    clip_owner = clip_open_hwnd;
    clip_changed = TRUE;
    clip_seq++;
    UNLOCK();
    return TRUE;
}

static BOOL is_gdi_format(UINT fmt) { return fmt == CF_BITMAP || fmt == CF_PALETTE || fmt == CF_DSPBITMAP; }

HANDLE WINAPI SetClipboardData(UINT fmt, HANDLE h)
{
    LOCK();
    if (clip_open_tid != GetCurrentThreadId() && h) {
        /* WM_RENDERFORMAT answers arrive while someone else has it open */
        BOOL rendering = FALSE;
        CLIPFMT *c = find(fmt);
        if (c && c->delayed)
            rendering = TRUE;
        if (!rendering) {
            UNLOCK();
            SetLastError(ERROR_CLIPBOARD_NOT_OPEN);
            return NULL;
        }
    }
    CLIPFMT *c = find(fmt);
    if (!c) {
        if (nclip >= MAX_FORMATS) {
            UNLOCK();
            return NULL;
        }
        c = &clip[nclip++];
        memset(c, 0, sizeof *c);
        c->fmt = fmt;
    } else {
        if (c->data)
            InfSharedFree(c->data);
        if (c->handle)
            DeleteObject(c->handle);
        c->data = NULL;
        c->handle = NULL;
    }
    c->delayed = h == NULL;
    if (h) {
        if (is_gdi_format(fmt)) {
            /* the clipboard owns the object now, for the life of the system */
            c->handle = h;
            InfGdiSetOwner(h, 0);
        } else if (fmt == CF_METAFILEPICT || fmt == CF_ENHMETAFILE) {
            c->delayed = FALSE;
        } else {
            DWORD sz = GlobalSize(h);
            void *src = GlobalLock(h);
            if (src && sz) {
                c->data = InfSharedAlloc(sz);
                if (c->data) {
                    memcpy(c->data, src, sz);
                    c->size = sz;
                }
            }
            GlobalUnlock(h);
        }
    }
    clip_changed = TRUE;
    clip_seq++;
    UNLOCK();
    return h;
}

static HGLOBAL give(UINT fmt, const void *data, DWORD size)
{
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, size ? size : 1);
    if (!g)
        return NULL;
    void *p = GlobalLock(g);
    if (p && data)
        memcpy(p, data, size);
    GlobalUnlock(g);
    remember_given(fmt, g);
    return g;
}

static void render_delayed(UINT fmt)
{
    CLIPFMT *c = find(fmt);
    if (!c || !c->delayed)
        return;
    HWND owner = clip_owner;
    UNLOCK();
    if (owner && IsWindow(owner))
        SendMessageTimeoutA(owner, WM_RENDERFORMAT, fmt, 0, SMTO_ABORTIFHUNG, 5000, NULL);
    LOCK();
}

HANDLE WINAPI GetClipboardData(UINT fmt)
{
    LOCK();
    if (clip_open_tid != GetCurrentThreadId()) {
        UNLOCK();
        SetLastError(ERROR_CLIPBOARD_NOT_OPEN);
        return NULL;
    }
    render_delayed(fmt);
    CLIPFMT *c = find(fmt);
    HANDLE r = NULL;
    if (c && !c->delayed) {
        if (c->handle)
            r = c->handle;
        else if (c->data)
            r = give(fmt, c->data, c->size);
        UNLOCK();
        return r;
    }
    /* synthesised formats */
    if (fmt == CF_TEXT || fmt == CF_OEMTEXT || fmt == CF_UNICODETEXT) {
        CLIPFMT *s = NULL;
        UINT from = 0;
        static const UINT order[3] = { CF_UNICODETEXT, CF_TEXT, CF_OEMTEXT };
        for (int i = 0; i < 3 && !s; i++)
            if (order[i] != fmt) {
                render_delayed(order[i]);
                CLIPFMT *t = find(order[i]);
                if (t && t->data) {
                    s = t;
                    from = order[i];
                }
            }
        if (s) {
            /* through Unicode */
            int n = 0;
            WCHAR *w = NULL;
            if (from == CF_UNICODETEXT) {
                n = s->size / 2;
                w = HeapAlloc(GetProcessHeap(), 0, (n + 1) * 2);
                if (w)
                    memcpy(w, s->data, n * 2);
            } else {
                n = s->size;
                w = HeapAlloc(GetProcessHeap(), 0, (n + 1) * 2);
                if (w)
                    n = MultiByteToWideChar(from == CF_OEMTEXT ? CP_OEMCP : CP_ACP, 0, s->data, s->size, w, n + 1);
            }
            if (w) {
                if (fmt == CF_UNICODETEXT)
                    r = give(fmt, w, n * 2);
                else {
                    char *a = HeapAlloc(GetProcessHeap(), 0, n * 2 + 1);
                    if (a) {
                        int k = WideCharToMultiByte(fmt == CF_OEMTEXT ? CP_OEMCP : CP_ACP, 0, w, n, a, n * 2, "?", NULL);
                        r = give(fmt, a, k);
                        HeapFree(GetProcessHeap(), 0, a);
                    }
                }
                HeapFree(GetProcessHeap(), 0, w);
            }
        }
    } else if (fmt == CF_DIB) {
        render_delayed(CF_BITMAP);
        CLIPFMT *b = find(CF_BITMAP);
        if (b && b->handle) {
            BITMAP bm;
            if (GetObjectA(b->handle, sizeof bm, &bm)) {
                DWORD stride = ((bm.bmWidth * 24 + 31) / 32) * 4;
                DWORD sz = sizeof(BITMAPINFOHEADER) + stride * bm.bmHeight;
                BYTE *buf = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
                if (buf) {
                    BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)buf;
                    bh->biSize = sizeof *bh;
                    bh->biWidth = bm.bmWidth;
                    bh->biHeight = bm.bmHeight;
                    bh->biPlanes = 1;
                    bh->biBitCount = 24;
                    HDC dc = GetDC(NULL);
                    GetDIBits(dc, b->handle, 0, bm.bmHeight, buf + sizeof *bh, (BITMAPINFO *)bh, DIB_RGB_COLORS);
                    ReleaseDC(NULL, dc);
                    r = give(fmt, buf, sz);
                    HeapFree(GetProcessHeap(), 0, buf);
                }
            }
        }
    } else if (fmt == CF_BITMAP) {
        render_delayed(CF_DIB);
        CLIPFMT *d = find(CF_DIB);
        if (d && d->data && d->size >= sizeof(BITMAPINFOHEADER)) {
            BITMAPINFOHEADER *bh = d->data;
            int nc = bh->biBitCount <= 8 ? (bh->biClrUsed ? bh->biClrUsed : 1u << bh->biBitCount)
                                         : (bh->biCompression == BI_BITFIELDS ? 3 : 0);
            HDC dc = GetDC(NULL);
            HBITMAP bm = CreateDIBitmap(dc, bh, CBM_INIT, (BYTE *)bh + bh->biSize + nc * 4, (BITMAPINFO *)bh,
                                        DIB_RGB_COLORS);
            ReleaseDC(NULL, dc);
            if (bm && nclip < MAX_FORMATS) {
                InfGdiSetOwner(bm, 0);
                CLIPFMT *n = &clip[nclip++];
                memset(n, 0, sizeof *n);
                n->fmt = CF_BITMAP;
                n->handle = bm;
                r = bm;
            }
        }
    }
    UNLOCK();
    return r;
}

BOOL WINAPI IsClipboardFormatAvailable(UINT fmt)
{
    LOCK();
    BOOL r = find(fmt) != NULL;
    if (!r && (fmt == CF_TEXT || fmt == CF_OEMTEXT || fmt == CF_UNICODETEXT))
        r = find(CF_TEXT) || find(CF_OEMTEXT) || find(CF_UNICODETEXT);
    if (!r && (fmt == CF_DIB || fmt == CF_BITMAP))
        r = find(CF_DIB) || find(CF_BITMAP);
    UNLOCK();
    return r;
}

int WINAPI CountClipboardFormats(void)
{
    LOCK();
    int n = nclip;
    UNLOCK();
    return n;
}

UINT WINAPI EnumClipboardFormats(UINT fmt)
{
    LOCK();
    UINT r = 0;
    if (!fmt)
        r = nclip ? clip[0].fmt : 0;
    else
        for (int i = 0; i < nclip - 1; i++)
            if (clip[i].fmt == fmt) {
                r = clip[i + 1].fmt;
                break;
            }
    UNLOCK();
    SetLastError(0);
    return r;
}

int WINAPI GetPriorityClipboardFormat(UINT *list, int n)
{
    if (!nclip)
        return 0;
    for (int i = 0; i < n; i++)
        if (IsClipboardFormatAvailable(list[i]))
            return list[i];
    return -1;
}

HWND WINAPI GetClipboardOwner(void) { return clip_owner && IsWindow(clip_owner) ? clip_owner : NULL; }
HWND WINAPI GetOpenClipboardWindow(void) { return clip_open_hwnd; }
HWND WINAPI GetClipboardViewer(void) { return clip_viewer; }
DWORD WINAPI GetClipboardSequenceNumber(void) { return clip_seq; }

HWND WINAPI SetClipboardViewer(HWND h)
{
    HWND old = clip_viewer;
    clip_viewer = h;
    return old;
}

BOOL WINAPI ChangeClipboardChain(HWND remove, HWND next)
{
    if (clip_viewer == remove) {
        clip_viewer = next;
        return TRUE;
    }
    if (clip_viewer && IsWindow(clip_viewer))
        SendMessageTimeoutA(clip_viewer, WM_CHANGECBCHAIN, (WPARAM)remove, (LPARAM)next, SMTO_ABORTIFHUNG, 2000, NULL);
    return TRUE;
}

static const struct {
    UINT fmt;
    const char *name;
} std_names[] = {
    { CF_TEXT, "CF_TEXT" }, { CF_BITMAP, "CF_BITMAP" }, { CF_METAFILEPICT, "CF_METAFILEPICT" },
    { CF_SYLK, "CF_SYLK" }, { CF_DIF, "CF_DIF" }, { CF_TIFF, "CF_TIFF" }, { CF_OEMTEXT, "CF_OEMTEXT" },
    { CF_DIB, "CF_DIB" }, { CF_PALETTE, "CF_PALETTE" }, { CF_UNICODETEXT, "CF_UNICODETEXT" },
};

int WINAPI GetClipboardFormatNameA(UINT fmt, LPSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    if (fmt < 0xC000) {
        for (unsigned i = 0; i < sizeof std_names / sizeof std_names[0]; i++)
            if (std_names[i].fmt == fmt) {
                lstrcpynA(buf, std_names[i].name, n);
                return lstrlenA(buf);
            }
        buf[0] = 0;
        return 0;
    }
    LOCK();
    int r = user_atom_name((ATOM)fmt, buf, n);
    UNLOCK();
    return r;
}

int WINAPI GetClipboardFormatNameW(UINT fmt, LPWSTR buf, int n)
{
    char b[256];
    int r = GetClipboardFormatNameA(fmt, b, sizeof b);
    if (n > 0)
        user_a2w(b, buf, n);
    return r;
}
