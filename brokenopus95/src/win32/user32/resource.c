/* Icons, cursors, bitmaps and strings: resource loading (RT_GROUP_ICON,
 * RT_ICON, RT_GROUP_CURSOR, RT_CURSOR, RT_BITMAP, RT_STRING), .ICO/.CUR/.BMP
 * files, the system cursors and icons (drawn from parameters: no image data
 * is borrowed from anywhere) and icon drawing. Icons live in a shared table
 * so any process can draw any window's icon. */
#include "user.h"

#define MAX_ICONS 4096
#define ICON_BASE 0x10000
static ICONOBJ *icons[MAX_ICONS];
static HICON sys_cursors[20];
static HICON sys_icons[8];
static HBITMAP obm_cache[64];

/* ------------------------------------------------------------------ table */
ICONOBJ *icon_get(HICON h)
{
    u32 v = (u32)h;
    if (v < ICON_BASE || (v & 3))
        return NULL;
    u32 i = (v - ICON_BASE) >> 2;
    if (i >= MAX_ICONS)
        return NULL;
    return icons[i];
}

HICON icon_new(int w, int h, const u32 *argb, BOOL is_icon, int hx, int hy)
{
    if (w <= 0 || h <= 0 || w > 256 || h > 256)
        return NULL;
    ICONOBJ *ic = InfSharedZalloc(sizeof *ic);
    if (!ic)
        return NULL;
    ic->argb = InfSharedAlloc(w * h * 4);
    if (!ic->argb) {
        InfSharedFree(ic);
        return NULL;
    }
    if (argb)
        memcpy(ic->argb, argb, w * h * 4);
    else
        memset(ic->argb, 0, w * h * 4);
    ic->w = w;
    ic->h = h;
    ic->is_icon = is_icon;
    ic->hotx = hx;
    ic->hoty = hy;
    ic->pid = GetCurrentProcessId();
    LOCK();
    for (int i = 0; i < MAX_ICONS; i++)
        if (!icons[i]) {
            icons[i] = ic;
            UNLOCK();
            return (HICON)(ULONG_PTR)(ICON_BASE + i * 4);
        }
    UNLOCK();
    InfSharedFree(ic->argb);
    InfSharedFree(ic);
    return NULL;
}

static void icon_free_slot(HICON h)
{
    u32 i = ((u32)h - ICON_BASE) >> 2;
    ICONOBJ *ic = icons[i];
    icons[i] = NULL;
    if (ic) {
        if (ic->color)
            DeleteObject(ic->color);
        if (ic->mask)
            DeleteObject(ic->mask);
        InfSharedFree(ic->argb);
        InfSharedFree(ic);
    }
}

void icons_process_cleanup(DWORD pid)
{
    for (int i = 0; i < MAX_ICONS; i++)
        if (icons[i] && icons[i]->pid == pid)
            icon_free_slot((HICON)(ULONG_PTR)(ICON_BASE + i * 4));
}

BOOL WINAPI DestroyIcon(HICON h)
{
    LOCK();
    ICONOBJ *ic = icon_get(h);
    if (!ic || ic->pid == 0 || ic->shared) {
        UNLOCK();
        return ic != NULL;
    }
    icon_free_slot(h);
    UNLOCK();
    return TRUE;
}

BOOL WINAPI DestroyCursor(HCURSOR h) { return DestroyIcon(h); }

static HICON make_permanent(HICON h)
{
    ICONOBJ *ic = icon_get(h);
    if (ic)
        ic->pid = 0;
    return h;
}

/* ------------------------------------------------------------------ drawing */
/* composite onto the destination through a 32-bpp scratch DIB */
void icon_draw(HDC dc, int x, int y, ICONOBJ *ic, int cx, int cy, UINT flags)
{
    if (!ic || cx <= 0 || cy <= 0)
        return;
    BOOL mask_only = (flags & 0x80000000u) != 0;   /* internal: black where opaque, for DrawState */
    flags &= 0x7FFFFFFF;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = cx;
    bi.bmiHeader.biHeight = -cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dib)
        return;
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, dib);
    BitBlt(mem, 0, 0, cx, cy, dc, x, y, SRCCOPY);
    GdiFlush();
    u32 *px = bits;
    for (int j = 0; j < cy; j++) {
        int sy = j * ic->h / cy;
        for (int i = 0; i < cx; i++) {
            int sx = i * ic->w / cx;
            u32 s = ic->argb[sy * ic->w + sx];
            u32 a = s >> 24;
            u32 *d = &px[j * cx + i];
            if (mask_only) {
                if (a >= 0x80)
                    *d = 0;
                continue;
            }
            if ((flags & DI_NORMAL) == DI_MASK) {
                *d = a ? 0 : 0xFFFFFF;
                continue;
            }
            if ((flags & DI_NORMAL) == DI_IMAGE) {
                *d = a == 1 ? 0xFFFFFF : (s & 0xFFFFFF);
                continue;
            }
            if (a == 0)
                continue;
            if (a == 1) {
                *d = (*d ^ 0xFFFFFF) & 0xFFFFFF;
                continue;
            }
            if (a == 0xFF) {
                *d = s & 0xFFFFFF;
                continue;
            }
            /* partial alpha (32-bit icons) */
            u32 dr = (*d >> 16) & 255, dg = (*d >> 8) & 255, db = *d & 255;
            u32 sr = (s >> 16) & 255, sg = (s >> 8) & 255, sb = s & 255;
            dr = (sr * a + dr * (255 - a)) / 255;
            dg = (sg * a + dg * (255 - a)) / 255;
            db = (sb * a + db * (255 - a)) / 255;
            *d = (dr << 16) | (dg << 8) | db;
        }
    }
    BitBlt(dc, x, y, cx, cy, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    DeleteObject(dib);
}

BOOL WINAPI DrawIconEx(HDC dc, int x, int y, HICON h, int cx, int cy, UINT step, HBRUSH bg, UINT flags)
{
    LOCK();
    ICONOBJ *ic = icon_get(h);
    if (!ic) {
        UNLOCK();
        return FALSE;
    }
    if (!cx)
        cx = (flags & DI_DEFAULTSIZE) ? sys_metrics[ic->is_icon ? SM_CXICON : SM_CXCURSOR] : ic->w;
    if (!cy)
        cy = (flags & DI_DEFAULTSIZE) ? sys_metrics[ic->is_icon ? SM_CYICON : SM_CYCURSOR] : ic->h;
    UNLOCK();
    if (!(flags & DI_NORMAL))
        flags |= DI_NORMAL;
    if (bg) {
        RECT r = { x, y, x + cx, y + cy };
        FillRect(dc, &r, bg);
    }
    icon_draw(dc, x, y, ic, cx, cy, flags);
    return TRUE;
}

BOOL WINAPI DrawIcon(HDC dc, int x, int y, HICON h) { return DrawIconEx(dc, x, y, h, 0, 0, 0, NULL, DI_NORMAL | DI_DEFAULTSIZE); }

/* ------------------------------------------------------------------ DIB decoding */
static int dib_ncolors(const BITMAPINFOHEADER *bh)
{
    if (bh->biBitCount > 8)
        return bh->biCompression == BI_BITFIELDS ? 3 : 0;
    return bh->biClrUsed ? (int)bh->biClrUsed : 1 << bh->biBitCount;
}

/* convert a device-independent bitmap (colour part) into ARGB with the given mask */
static BOOL dib_to_argb(const BITMAPINFOHEADER *bh, const BYTE *bits, int w, int h, u32 *out)
{
    const RGBQUAD *pal = (const RGBQUAD *)((const BYTE *)bh + bh->biSize);
    int bpp = bh->biBitCount;
    int stride = ((w * bpp + 31) / 32) * 4;
    for (int y = 0; y < h; y++) {
        const BYTE *row = bits + (h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            u32 c = 0;
            switch (bpp) {
            case 1: {
                int i = (row[x >> 3] >> (7 - (x & 7))) & 1;
                c = (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 4: {
                int i = (row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15;
                c = (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 8: {
                int i = row[x];
                c = (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
                break;
            }
            case 16: {
                WORD v = ((const WORD *)row)[x];
                c = (((v >> 10) & 31) * 255 / 31) << 16 | (((v >> 5) & 31) * 255 / 31) << 8 | ((v & 31) * 255 / 31);
                break;
            }
            case 24:
                c = (row[x * 3 + 2] << 16) | (row[x * 3 + 1] << 8) | row[x * 3];
                break;
            case 32:
                c = ((const u32 *)row)[x];
                break;
            default:
                return FALSE;
            }
            out[y * w + x] = c;
        }
    }
    return TRUE;
}

/* an icon/cursor image resource: BITMAPINFOHEADER, colour table, XOR bits, AND bits */
HICON WINAPI CreateIconFromResourceEx(PBYTE data, DWORD size, BOOL is_icon, DWORD ver, int cx, int cy, UINT flags)
{
    if (!data || size < sizeof(BITMAPINFOHEADER))
        return NULL;
    int hx = 0, hy = 0;
    if (!is_icon) {
        hx = ((WORD *)data)[0];
        hy = ((WORD *)data)[1];
        data += 4;
        size -= 4;
    }
    BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)data;
    if (bh->biSize == 0x474E5089) {
        user_log("icon: PNG-compressed icon image not supported");
        return NULL;
    }
    if (bh->biSize < sizeof(BITMAPINFOHEADER) && bh->biSize != sizeof(BITMAPCOREHEADER))
        return NULL;
    int w = bh->biWidth, h = bh->biHeight / 2;
    if (w <= 0 || h <= 0 || w > 256 || h > 256)
        return NULL;
    int bpp = bh->biBitCount;
    int nc = dib_ncolors(bh);
    const BYTE *xorbits = data + bh->biSize + nc * 4;
    int xstride = ((w * bpp + 31) / 32) * 4;
    const BYTE *andbits = xorbits + xstride * h;
    int astride = ((w + 31) / 32) * 4;
    if ((DWORD)(andbits + astride * h - data) > size && bpp != 32)
        return NULL;
    u32 *argb = HeapAlloc(GetProcessHeap(), 0, w * h * 4);
    if (!argb)
        return NULL;
    if (!dib_to_argb(bh, xorbits, w, h, argb)) {
        HeapFree(GetProcessHeap(), 0, argb);
        return NULL;
    }
    BOOL has_alpha = FALSE;
    if (bpp == 32)
        for (int i = 0; i < w * h; i++)
            if (argb[i] >> 24)
                has_alpha = TRUE;
    BOOL have_and = (DWORD)(andbits + astride * h - data) <= size;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u32 *p = &argb[y * w + x];
            int andbit = have_and ? (andbits[(h - 1 - y) * astride + (x >> 3)] >> (7 - (x & 7))) & 1 : 0;
            if (has_alpha) {
                if (andbit && !(*p >> 24))
                    *p = 0;
                continue;
            }
            u32 c = *p & 0xFFFFFF;
            if (!andbit)
                *p = c | 0xFF000000;
            else if (c == 0)
                *p = 0;                      /* transparent */
            else
                *p = 0x01000000;             /* invert the screen */
        }
    HICON r = icon_new(w, h, argb, is_icon, hx, hy);
    HeapFree(GetProcessHeap(), 0, argb);
    return r;
}

HICON WINAPI CreateIconFromResource(PBYTE data, DWORD size, BOOL is_icon, DWORD ver)
{
    return CreateIconFromResourceEx(data, size, is_icon, ver, 0, 0, LR_DEFAULTCOLOR);
}

#pragma pack(push, 2)
typedef struct {
    BYTE w, h, colors, reserved;
    WORD planes, bpp;       /* cursors: hotspot x, y in file directories */
    DWORD bytes;
    WORD id;
} GRPENTRY;
typedef struct {
    WORD reserved, type, count;
} GRPDIR;
typedef struct {
    BYTE w, h, colors, reserved;
    WORD planes, bpp;
    DWORD bytes, offset;
} FILEENTRY;
#pragma pack(pop)

int WINAPI LookupIconIdFromDirectoryEx(PBYTE dir, BOOL is_icon, int cx, int cy, UINT flags)
{
    GRPDIR *d = (GRPDIR *)dir;
    if (!d || d->count == 0)
        return 0;
    if (!cx)
        cx = is_icon ? sys_metrics[SM_CXICON] : sys_metrics[SM_CXCURSOR];
    if (!cy)
        cy = is_icon ? sys_metrics[SM_CYICON] : sys_metrics[SM_CYCURSOR];
    GRPENTRY *e = (GRPENTRY *)(d + 1);
    int best = 0, bestscore = 0x7FFFFFFF;
    for (int i = 0; i < d->count; i++) {
        int w = e[i].w ? e[i].w : 256, h = e[i].h ? e[i].h : 256;
        if (!is_icon) {
            /* cursor directories: WORD w, WORD h(doubled) */
            WORD *cw = (WORD *)&e[i];
            w = cw[0];
            h = cw[1] / 2;
        }
        int bpp = is_icon ? e[i].bpp : 1;
        if (!bpp && e[i].colors)
            bpp = e[i].colors <= 2 ? 1 : e[i].colors <= 16 ? 4 : 8;
        int score = iabs(w - cx) * 100 + iabs(h - cy) * 100 + (32 - imin(bpp, 32));
        if ((flags & LR_MONOCHROME) && bpp != 1)
            score += 1000;
        if (score < bestscore) {
            bestscore = score;
            best = i;
        }
    }
    return e[best].id;
}

int WINAPI LookupIconIdFromDirectory(PBYTE dir, BOOL is_icon)
{
    return LookupIconIdFromDirectoryEx(dir, is_icon, 0, 0, LR_DEFAULTCOLOR);
}

static HICON load_icon_resource(HINSTANCE inst, LPCSTR name, BOOL is_icon, int cx, int cy, UINT flags)
{
    HRSRC r = FindResourceA(inst, name, is_icon ? (LPCSTR)RT_GROUP_ICON : (LPCSTR)RT_GROUP_CURSOR);
    if (!r)
        return NULL;
    PBYTE dir = LockResource(LoadResource(inst, r));
    if (!dir)
        return NULL;
    int id = LookupIconIdFromDirectoryEx(dir, is_icon, cx, cy, flags);
    HRSRC ri = FindResourceA(inst, MAKEINTRESOURCEA(id), is_icon ? (LPCSTR)RT_ICON : (LPCSTR)RT_CURSOR);
    if (!ri)
        return NULL;
    PBYTE data = LockResource(LoadResource(inst, ri));
    DWORD size = SizeofResource(inst, ri);
    return CreateIconFromResourceEx(data, size, is_icon, 0x30000, cx, cy, flags);
}

static HICON load_icon_file(const char *path, BOOL is_icon, int cx, int cy, UINT flags)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD size = GetFileSize(f, NULL), got = 0;
    if (size < 22 || size > 4 * 1024 * 1024) {
        CloseHandle(f);
        return NULL;
    }
    BYTE *buf = HeapAlloc(GetProcessHeap(), 0, size);
    if (!buf) {
        CloseHandle(f);
        return NULL;
    }
    ReadFile(f, buf, size, &got, NULL);
    CloseHandle(f);
    HICON result = NULL;
    /* animated cursors: the first 'icon' chunk of the RIFF ACON */
    if (got >= 12 && !memcmp(buf, "RIFF", 4) && !memcmp(buf + 8, "ACON", 4)) {
        for (DWORD o = 12; o + 8 <= got;) {
            DWORD len = *(DWORD *)(buf + o + 4);
            if (!memcmp(buf + o, "LIST", 4)) {
                o += 12;
                continue;
            }
            if (!memcmp(buf + o, "icon", 4)) {
                memmove(buf, buf + o + 8, len);
                got = len;
                break;
            }
            o += 8 + ((len + 1) & ~1u);
        }
    }
    GRPDIR *d = (GRPDIR *)buf;
    if (got >= 6 && d->reserved == 0 && (d->type == 1 || d->type == 2) && d->count) {
        FILEENTRY *e = (FILEENTRY *)(d + 1);
        if (!cx)
            cx = is_icon ? sys_metrics[SM_CXICON] : sys_metrics[SM_CXCURSOR];
        if (!cy)
            cy = is_icon ? sys_metrics[SM_CYICON] : sys_metrics[SM_CYCURSOR];
        int best = 0, bestscore = 0x7FFFFFFF;
        for (int i = 0; i < d->count && (BYTE *)&e[i + 1] <= buf + got; i++) {
            int w = e[i].w ? e[i].w : 256, h = e[i].h ? e[i].h : 256;
            int score = iabs(w - cx) * 100 + iabs(h - cy) * 100 - (d->type == 1 ? e[i].bpp : 0);
            if (score < bestscore) {
                bestscore = score;
                best = i;
            }
        }
        FILEENTRY *b = &e[best];
        if (b->offset < got && b->offset + b->bytes <= got) {
            if (d->type == 2) {
                /* .CUR: the hotspot is in the directory; resource images carry it inline */
                BYTE *tmp = HeapAlloc(GetProcessHeap(), 0, b->bytes + 4);
                if (tmp) {
                    ((WORD *)tmp)[0] = b->planes;
                    ((WORD *)tmp)[1] = b->bpp;
                    memcpy(tmp + 4, buf + b->offset, b->bytes);
                    result = CreateIconFromResourceEx(tmp, b->bytes + 4, FALSE, 0x30000, cx, cy, flags);
                    HeapFree(GetProcessHeap(), 0, tmp);
                }
            } else
                result = CreateIconFromResourceEx(buf + b->offset, b->bytes, TRUE, 0x30000, cx, cy, flags);
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return result;
}

HCURSOR WINAPI LoadCursorFromFileA(LPCSTR path) { return load_icon_file(path, FALSE, 0, 0, 0); }
HCURSOR WINAPI LoadCursorFromFileW(LPCWSTR path)
{
    char b[MAX_PATH];
    user_w2a_buf(path, -1, b, sizeof b);
    return LoadCursorFromFileA(b);
}

/* ------------------------------------------------------------------ system cursors (drawn from ASCII art) */
typedef struct {
    WORD id;
    int hx, hy;
    const char *art[32];
} CURSORART;

/* 'X' black, 'o' white, '*' invert the screen, anything else transparent */
static const CURSORART cursor_art[] = {
    { 32512, 0, 0, { /* arrow */
      "X", "XX", "XoX", "XooX", "XoooX", "XooooX", "XoooooX", "XooooooX", "XoooooooX", "XooooooooX",
      "XoooooXXXXX", "XooXooX", "XoX XooX", "XX  XooX", "X    XooX", "     XooX", "      XooX", "      XooX",
      "       XX" } },
    { 32513, 4, 8, { /* I-beam */
      "*** ***", "   *", "   *", "   *", "   *", "   *", "   *", "   *", "   *", "   *", "   *", "   *", "   *",
      "   *", "   *", "*** ***" } },
    { 32514, 10, 11, { /* hourglass */
      "XXXXXXXXXXXXXXXXXXXXX", "XoooooooooooooooooooX", "XXXXXXXXXXXXXXXXXXXXX", " XoooooooooooooooooX",
      " XoooooooooooooooooX", " XooXoXoXoXoXoXoXooX", " XoooXoXoXoXoXoXoooX", "  XoooXoXoXoXoXoooX",
      "   XoooXoXoXoXoooX", "    XoooXoXoXoooX", "     XoooXoXoooX", "      XoooXoooX", "       XooXooX",
      "      XoooooooX", "     XoooooooooX", "    XoooooXoooooX", "   XoooooooooooooX", "  XoooooXoXoXoooooX",
      " XoooooXoXoXoXooooX", " XoooXoXoXoXoXoXoooX", " XooXoXoXoXoXoXoXooX", "XXXXXXXXXXXXXXXXXXXXX",
      "XoooooooooooooooooooX", "XXXXXXXXXXXXXXXXXXXXX" } },
    { 32515, 10, 10, { /* cross */
      "          *", "          *", "          *", "          *", "          *", "          *", "          *",
      "          *", "          *", "", "*********   *********", "", "          *", "          *", "          *",
      "          *", "          *", "          *", "          *", "          *" } },
    { 32516, 5, 0, { /* up arrow */
      "     X", "    XoX", "   XoooX", "  XoooooX", " XoooooooX", "XoooooooooX", "XXXXoooXXXX", "   XoooX",
      "   XoooX", "   XoooX", "   XoooX", "   XoooX", "   XoooX", "   XoooX", "   XXXXX" } },
    { 32642, 7, 7, { /* size NW-SE */
      "XXXXXXX", "XoooooX", "XooooX", "XoooX", "XooXoX", "XoX XoX", "XX   XoX", "      XoX   XX", "       XoX XoX",
      "        XoXooX", "         XoooX", "        XooooX", "       XoooooX", "       XXXXXXX" } },
    { 32643, 7, 7, { /* size NE-SW */
      "       XXXXXXX", "       XoooooX", "        XooooX", "         XoooX", "        XoXooX", "       XoX XoX",
      "XX    XoX   XX", "XoX  XoX", "XooXXoX", "XoooooX", "XooooX", "XoooooX", "XooooooX", "XXXXXXXX" } },
    { 32644, 10, 4, { /* size W-E */
      "    XX          XX", "   XoX          XoX", "  XooX          XooX", " XoooXXXXXXXXXXXXoooX",
      "XooooooooooooooooooooX", " XoooXXXXXXXXXXXXoooX", "  XooX          XooX", "   XoX          XoX",
      "    XX          XX" } },
    { 32645, 4, 10, { /* size N-S */
      "    X", "   XoX", "  XoooX", " XoooooX", "XoooooooX", "XXXXoXXXX", "   XoX", "   XoX", "   XoX", "   XoX",
      "   XoX", "   XoX", "   XoX", "   XoX", "   XoX", "XXXXoXXXX", "XoooooooX", " XoooooX", "  XoooX", "   XoX",
      "    X" } },
    { 32646, 10, 10, { /* size all */
      "          X", "         XoX", "        XoooX", "       XoooooX", "       XXXoXXX", "          X",
      "    XX    X    XX", "   XoX    X    XoX", "  XooX    X    XooX", " XoooXXXXXXXXXXXoooX",
      "XoooooooooXoooooooooX", " XoooXXXXXXXXXXXoooX", "  XooX    X    XooX", "   XoX    X    XoX",
      "    XX    X    XX", "          X", "       XXXoXXX", "       XoooooX", "        XoooX", "         XoX",
      "          X" } },
    { 32648, 10, 10, { /* no */
      "      XXXXXXXX", "    XXooooooooXX", "   XooooooooooooX", "  XooooXXXXXXooooX", " XoooXX      XXoooX",
      " XooX       XooooX", "XoooX      XoooXoooX", "XooX      XoooX XooX", "XooX     XoooX  XooX",
      "XooX    XoooX   XooX", "XooX   XoooX    XooX", "XooX  XoooX     XooX", "XooX XoooX      XooX",
      "XoooXoooX      XoooX", " XooooX       XooX", " XoooXX      XXoooX", "  XooooXXXXXXooooX", "   XooooooooooooX",
      "    XXooooooooXX", "      XXXXXXXX" } },
    { 32649, 5, 0, { /* hand */
      "     XX", "    XooX", "    XooX", "    XooX", "    XooX", "    XooXXX", "    XooXooXXX", "    XooXooXooXX",
      "XXX XooXooXooXoX", "XooXXooooooooXooX", "XoooXooooooooooooX", " XooXooooooooooooX", "  XoooooooooooooX",
      "  XooooooooooooooX", "   XoooooooooooooX", "   XooooooooooooX", "    XoooooooooooX", "    XooooooooooX",
      "     XooooooooX", "     XooooooooX", "     XXXXXXXXXX" } },
    { 32650, 0, 0, { /* app starting: arrow + small hourglass */
      "X", "XX", "XoX", "XooX", "XoooX", "XooooX", "XoooooX", "XooooooX", "XoooooooX", "XooooooooX",
      "XoooooXXXXX", "XooXooX    XXXXXXXX", "XoX XooX   XooooooX", "XX  XooX   XXXXXXXX", "X    XooX   XooooX",
      "     XooX    XooX", "      XooX    XX", "      XooX   XooX", "       XX   XooooX", "           XooooooX",
      "           XXXXXXXX" } },
    { 32651, 0, 0, { /* help: arrow + ? */
      "X", "XX", "XoX", "XooX", "XoooX", "XooooX", "XoooooX", "XooooooX", "XoooooooX", "XooooooooX",
      "XoooooXXXXX", "XooXooX    XXXXX", "XoX XooX  XXoooXX", "XX  XooX  XooXooX", "X    XooX XXXXooX",
      "     XooX   XooX", "      XooX XooX", "      XooX XooX", "       XX  XXXX", "           XooX",
      "           XXXX" } },
};

static HICON cursor_from_art(const CURSORART *a)
{
    u32 px[32 * 32];
    memset(px, 0, sizeof px);
    for (int y = 0; y < 32 && a->art[y]; y++)
        for (int x = 0; x < 32 && a->art[y][x]; x++) {
            char c = a->art[y][x];
            if (c == 'X')
                px[y * 32 + x] = 0xFF000000;
            else if (c == 'o')
                px[y * 32 + x] = 0xFFFFFFFF;
            else if (c == '*')
                px[y * 32 + x] = 0x01000000;
        }
    return icon_new(32, 32, px, FALSE, a->hx, a->hy);
}

HCURSOR cursor_system(int id)
{
    for (unsigned i = 0; i < sizeof cursor_art / sizeof cursor_art[0] && i < 20; i++)
        if (cursor_art[i].id == id)
            return sys_cursors[i];
    if (id == 32640 || id == 32641)     /* IDC_SIZE, IDC_ICON: old names */
        return cursor_system(id == 32640 ? 32646 : 32512);
    return NULL;
}

BOOL WINAPI SetSystemCursor(HCURSOR h, DWORD id)
{
    for (unsigned i = 0; i < sizeof cursor_art / sizeof cursor_art[0] && i < 20; i++)
        if (cursor_art[i].id == id) {
            ICONOBJ *src = icon_get(h), *dst = icon_get(sys_cursors[i]);
            if (!src || !dst)
                return FALSE;
            LOCK();
            u32 *n = InfSharedAlloc(src->w * src->h * 4);
            if (n) {
                memcpy(n, src->argb, src->w * src->h * 4);
                InfSharedFree(dst->argb);
                dst->argb = n;
                dst->w = src->w;
                dst->h = src->h;
                dst->hotx = src->hotx;
                dst->hoty = src->hoty;
            }
            UNLOCK();
            if (GetCursor() == sys_cursors[i])
                cursor_set_image(sys_cursors[i]);
            return TRUE;
        }
    return FALSE;
}

/* ------------------------------------------------------------------ system icons (drawn from geometry) */
static double fsqrt(double x) { double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }

static u32 rgb(int r, int g, int b) { return 0xFF000000u | (r << 16) | (g << 8) | b; }

static void disc(u32 *px, int S, double cx, double cy, double r, u32 c)
{
    for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) {
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            if (dx * dx + dy * dy <= r * r)
                px[y * S + x] = c;
        }
}

static void box(u32 *px, int S, int x0, int y0, int x1, int y1, u32 c)
{
    for (int y = imax(0, y0); y < imin(S, y1); y++)
        for (int x = imax(0, x0); x < imin(S, x1); x++)
            px[y * S + x] = c;
}

/* glyphs from the ROM font scaled into the icon */
static void icon_glyph(u32 *px, int S, char ch, int x0, int y0, int scale, u32 c)
{
    static const char *glyphs[] = {
        "?", " XXX ", "X   X", "    X", "   X ", "  X  ", "     ", "  X  ",
        "!", "  X  ", "  X  ", "  X  ", "  X  ", "  X  ", "     ", "  X  ",
        "i", "  X  ", "     ", " XX  ", "  X  ", "  X  ", "  X  ", " XXX ",
    };
    for (unsigned g = 0; g < sizeof glyphs / sizeof glyphs[0]; g += 8) {
        if (glyphs[g][0] != ch)
            continue;
        for (int r = 0; r < 7; r++)
            for (int col = 0; col < 5; col++)
                if (glyphs[g + 1 + r][col] == 'X')
                    box(px, S, x0 + col * scale, y0 + r * scale, x0 + (col + 1) * scale, y0 + (r + 1) * scale, c);
    }
}

static HICON make_system_icon(int id, int S)
{
    u32 *px = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, S * S * 4);
    if (!px)
        return NULL;
    double k = S / 32.0;
    switch (id) {
    case 32512: /* application: a small window */
        box(px, S, (int)(2 * k), (int)(4 * k), (int)(30 * k), (int)(28 * k), rgb(0, 0, 0));
        box(px, S, (int)(3 * k), (int)(5 * k), (int)(29 * k), (int)(27 * k), rgb(255, 255, 255));
        box(px, S, (int)(3 * k), (int)(5 * k), (int)(29 * k), (int)(10 * k), rgb(0, 0, 128));
        break;
    case 32513: /* hand/error: red disc with a white cross */
        disc(px, S, 16 * k, 16 * k, 14 * k, rgb(0, 0, 0));
        disc(px, S, 16 * k, 16 * k, 13 * k, rgb(255, 0, 0));
        for (int i = (int)(9 * k); i < (int)(23 * k); i++)
            for (int t = -1; t <= 1; t++) {
                int a = i + t, b = (int)(32 * k) - 1 - i + t;
                if (a >= 0 && a < S)
                    px[i * S + a] = rgb(255, 255, 255);
                if (b >= 0 && b < S)
                    px[i * S + b] = rgb(255, 255, 255);
            }
        break;
    case 32514: /* question: white bubble, blue ? */
    case 32516: /* asterisk/information: white bubble, blue i */
        disc(px, S, 16 * k, 14 * k, 13 * k, rgb(0, 0, 0));
        disc(px, S, 16 * k, 14 * k, 12 * k, rgb(255, 255, 255));
        for (int y = (int)(24 * k); y < (int)(31 * k); y++)
            for (int x = (int)(8 * k); x < (int)(8 * k) + (int)((31 * k - y) / 2); x++)
                px[y * S + x] = rgb(255, 255, 255);
        icon_glyph(px, S, id == 32514 ? '?' : 'i', (int)(11 * k), (int)(6 * k), imax(1, (int)(2 * k)), rgb(0, 0, 255));
        break;
    case 32515: /* exclamation: yellow triangle, black ! */
        for (int y = (int)(2 * k); y < (int)(30 * k); y++) {
            double half = (y - 2 * k) * 0.55;
            for (int x = (int)(16 * k - half); x <= (int)(16 * k + half); x++)
                if (x >= 0 && x < S)
                    px[y * S + x] = (x == (int)(16 * k - half) || x == (int)(16 * k + half) || y == (int)(30 * k) - 1)
                                        ? rgb(0, 0, 0)
                                        : rgb(255, 255, 0);
        }
        icon_glyph(px, S, '!', (int)(11 * k), (int)(10 * k), imax(1, (int)(2 * k)), rgb(0, 0, 0));
        break;
    case 32517: /* the system logo: an infinity sign */
    default: {
        /* two rings drawn as a lemniscate: gold on the left, cyan on the right */
        double R = 7.5 * k, w = 2.4 * k;
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++) {
                double px0 = x + 0.5, py0 = y + 0.5;
                for (int side = -1; side <= 1; side += 2) {
                    double cx = 16 * k + side * R, cy = 16 * k;
                    double d = (px0 - cx) * (px0 - cx) + (py0 - cy) * (py0 - cy);
                    double dist = d > 0 ? fsqrt(d) : 0;
                    if (dist >= R - w && dist <= R + w)
                        px[y * S + x] = side < 0 ? rgb(255, 200, 40) : rgb(40, 220, 255);
                }
            }
        break;
    }
    }
    HICON h = icon_new(S, S, px, TRUE, S / 2, S / 2);
    HeapFree(GetProcessHeap(), 0, px);
    return h;
}

static HICON sys_icons_small[8];

HICON icon_system(int id)
{
    if (id < 32512 || id > 32517)
        return sys_icons[0];
    return sys_icons[id - 32512];
}

HICON icon_system_small(int id)
{
    if (id < 32512 || id > 32517)
        return sys_icons_small[0];
    return sys_icons_small[id - 32512];
}

void icons_init(void)
{
    for (unsigned i = 0; i < sizeof cursor_art / sizeof cursor_art[0] && i < 20; i++)
        sys_cursors[i] = make_permanent(cursor_from_art(&cursor_art[i]));
    for (int i = 0; i < 6; i++) {
        sys_icons[i] = make_permanent(make_system_icon(32512 + i, 32));
        sys_icons_small[i] = make_permanent(make_system_icon(32512 + i, 16));
    }
}

/* ------------------------------------------------------------------ Load* */
HICON WINAPI LoadIconA(HINSTANCE inst, LPCSTR name)
{
    if (!inst || inst == user_inst) {
        if (is_intresource(name))
            return icon_system((int)(ULONG_PTR)name);
        return icon_system(32512);
    }
    return load_icon_resource(inst, name, TRUE, sys_metrics[SM_CXICON], sys_metrics[SM_CYICON], 0);
}

HICON WINAPI LoadIconW(HINSTANCE inst, LPCWSTR name)
{
    if (is_intresource((LPCSTR)name))
        return LoadIconA(inst, (LPCSTR)name);
    char b[256];
    user_w2a_buf(name, -1, b, sizeof b);
    return LoadIconA(inst, b);
}

HCURSOR WINAPI LoadCursorA(HINSTANCE inst, LPCSTR name)
{
    if (!inst || inst == user_inst) {
        HCURSOR c = is_intresource(name) ? cursor_system((int)(ULONG_PTR)name) : NULL;
        return c ? c : cursor_system(32512);
    }
    return load_icon_resource(inst, name, FALSE, sys_metrics[SM_CXCURSOR], sys_metrics[SM_CYCURSOR], 0);
}

HCURSOR WINAPI LoadCursorW(HINSTANCE inst, LPCWSTR name)
{
    if (is_intresource((LPCSTR)name))
        return LoadCursorA(inst, (LPCSTR)name);
    char b[256];
    user_w2a_buf(name, -1, b, sizeof b);
    return LoadCursorA(inst, b);
}

HICON WINAPI CreateIcon(HINSTANCE inst, int w, int h, BYTE planes, BYTE bpp, const BYTE *andbits, const BYTE *xorbits)
{
    if (w <= 0 || h <= 0 || w > 256 || h > 256 || !andbits || !xorbits)
        return NULL;
    u32 *px = HeapAlloc(GetProcessHeap(), 0, w * h * 4);
    if (!px)
        return NULL;
    int astride = ((w + 15) / 16) * 2;
    int bits = planes * bpp;
    int xstride = ((w * bits + 15) / 16) * 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int a = (andbits[y * astride + (x >> 3)] >> (7 - (x & 7))) & 1;
            u32 c;
            if (bits == 1)
                c = ((xorbits[y * xstride + (x >> 3)] >> (7 - (x & 7))) & 1) ? 0xFFFFFF : 0;
            else if (bits == 32)
                c = ((u32 *)(xorbits + y * xstride))[x] & 0xFFFFFF;
            else if (bits == 24)
                c = (xorbits[y * xstride + x * 3 + 2] << 16) | (xorbits[y * xstride + x * 3 + 1] << 8) |
                    xorbits[y * xstride + x * 3];
            else
                c = 0;
            px[y * w + x] = !a ? (0xFF000000 | c) : c ? 0x01000000 : 0;
        }
    HICON r = icon_new(w, h, px, TRUE, w / 2, h / 2);
    HeapFree(GetProcessHeap(), 0, px);
    return r;
}

HCURSOR WINAPI CreateCursor(HINSTANCE inst, int hx, int hy, int w, int h, const void *andbits, const void *xorbits)
{
    HICON c = CreateIcon(inst, w, h, 1, 1, andbits, xorbits);
    ICONOBJ *ic = icon_get(c);
    if (ic) {
        ic->is_icon = FALSE;
        ic->hotx = hx;
        ic->hoty = hy;
    }
    return c;
}

/* bitmap -> ARGB via GetDIBits */
static u32 *bitmap_pixels(HBITMAP bm, int *w, int *h)
{
    BITMAP b;
    if (!GetObjectA(bm, sizeof b, &b))
        return NULL;
    *w = b.bmWidth;
    *h = b.bmHeight;
    u32 *px = HeapAlloc(GetProcessHeap(), 0, b.bmWidth * b.bmHeight * 4);
    if (!px)
        return NULL;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = b.bmWidth;
    bi.bmiHeader.biHeight = -b.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(NULL);
    GetDIBits(dc, bm, 0, b.bmHeight, px, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    return px;
}

HICON WINAPI CreateIconIndirect(PICONINFO ii)
{
    if (!ii || !ii->hbmMask)
        return NULL;
    int mw, mh;
    u32 *mask = bitmap_pixels(ii->hbmMask, &mw, &mh);
    if (!mask)
        return NULL;
    int w = mw, h = ii->hbmColor ? mh : mh / 2;
    u32 *color = NULL;
    int cw = 0, ch = 0;
    if (ii->hbmColor)
        color = bitmap_pixels(ii->hbmColor, &cw, &ch);
    u32 *px = HeapAlloc(GetProcessHeap(), 0, w * h * 4);
    BOOL alpha = FALSE;
    if (color && cw == w && ch >= h)
        for (int i = 0; i < w * h; i++)
            if (color[i] >> 24)
                alpha = TRUE;
    for (int y = 0; y < h && px; y++)
        for (int x = 0; x < w; x++) {
            int a = (mask[y * w + x] & 0xFFFFFF) != 0;
            u32 c = color ? (cw == w && y < ch ? color[y * w + x] : 0) : (mask[(y + h) * w + x] & 0xFFFFFF);
            if (alpha)
                px[y * w + x] = c;
            else
                px[y * w + x] = !a ? (0xFF000000 | (c & 0xFFFFFF)) : (c & 0xFFFFFF) ? 0x01000000 : 0;
        }
    HICON r = px ? icon_new(w, h, px, ii->fIcon, ii->xHotspot, ii->yHotspot) : NULL;
    if (px)
        HeapFree(GetProcessHeap(), 0, px);
    HeapFree(GetProcessHeap(), 0, mask);
    if (color)
        HeapFree(GetProcessHeap(), 0, color);
    return r;
}

BOOL WINAPI GetIconInfo(HICON h, PICONINFO ii)
{
    ICONOBJ *ic = icon_get(h);
    if (!ic || !ii)
        return FALSE;
    ii->fIcon = ic->is_icon;
    ii->xHotspot = ic->hotx;
    ii->yHotspot = ic->hoty;
    int w = ic->w, hh = ic->h;
    /* colour: black where transparent, white where inverting; mask: 1 where transparent or inverting */
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -hh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    u32 *c = HeapAlloc(GetProcessHeap(), 0, w * hh * 4);
    if (!c)
        return FALSE;
    int mstride = ((w + 15) / 16) * 2;
    BYTE *m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, mstride * hh);
    for (int i = 0; i < w * hh; i++) {
        u32 a = ic->argb[i] >> 24;
        c[i] = a == 0 ? 0 : a == 1 ? 0xFFFFFF : (ic->argb[i] & 0xFFFFFF);
        if (a < 2 && m)
            m[(i / w) * mstride + ((i % w) >> 3)] |= 0x80 >> ((i % w) & 7);
    }
    HDC dc = GetDC(NULL);
    ii->hbmColor = CreateDIBitmap(dc, &bi.bmiHeader, CBM_INIT, c, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    ii->hbmMask = CreateBitmap(w, hh, 1, 1, m);
    HeapFree(GetProcessHeap(), 0, c);
    if (m)
        HeapFree(GetProcessHeap(), 0, m);
    return TRUE;
}

HICON WINAPI CopyIcon(HICON h)
{
    ICONOBJ *ic = icon_get(h);
    if (!ic)
        return NULL;
    return icon_new(ic->w, ic->h, ic->argb, ic->is_icon, ic->hotx, ic->hoty);
}

/* ------------------------------------------------------------------ bitmaps */
static HBITMAP dib_to_ddb(const BITMAPINFO *bi, const void *bits, UINT flags)
{
    HDC dc = GetDC(NULL);
    HBITMAP r = NULL;
    if (flags & LR_CREATEDIBSECTION) {
        void *out = NULL;
        r = CreateDIBSection(dc, bi, DIB_RGB_COLORS, &out, NULL, 0);
        if (r && out) {
            const BITMAPINFOHEADER *bh = &bi->bmiHeader;
            int stride = ((bh->biWidth * bh->biBitCount + 31) / 32) * 4;
            memcpy(out, bits, stride * iabs(bh->biHeight));
        }
    } else if (flags & LR_MONOCHROME) {
        r = CreateBitmap(bi->bmiHeader.biWidth, iabs(bi->bmiHeader.biHeight), 1, 1, NULL);
        if (r)
            SetDIBits(dc, r, 0, iabs(bi->bmiHeader.biHeight), bits, bi, DIB_RGB_COLORS);
    } else
        r = CreateDIBitmap(dc, &bi->bmiHeader, CBM_INIT, bits, bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    return r;
}

/* LR_LOADMAP3DCOLORS / LR_LOADTRANSPARENT work on the colour table */
static BITMAPINFO *patch_colors(const BITMAPINFO *bi, UINT flags, int *size_out)
{
    const BITMAPINFOHEADER *bh = &bi->bmiHeader;
    int nc = dib_ncolors(bh);
    int sz = bh->biSize + nc * 4;
    BITMAPINFO *c = HeapAlloc(GetProcessHeap(), 0, sz);
    if (!c)
        return NULL;
    memcpy(c, bi, sz);
    if (bh->biBitCount <= 8) {
        RGBQUAD *pal = (RGBQUAD *)((BYTE *)c + bh->biSize);
        for (int i = 0; i < nc; i++) {
            u32 v = (pal[i].rgbRed << 16) | (pal[i].rgbGreen << 8) | pal[i].rgbBlue;
            COLORREF n = CLR_INVALID;
            if (flags & LR_LOADMAP3DCOLORS) {
                if (v == 0x808080)
                    n = GetSysColor(COLOR_3DSHADOW);
                else if (v == 0xC0C0C0)
                    n = GetSysColor(COLOR_3DFACE);
                else if (v == 0xDFDFDF || v == 0xE0E0E0)
                    n = GetSysColor(COLOR_3DLIGHT);
            }
            if (n != CLR_INVALID) {
                pal[i].rgbRed = GetRValue(n);
                pal[i].rgbGreen = GetGValue(n);
                pal[i].rgbBlue = GetBValue(n);
            }
        }
        if (flags & LR_LOADTRANSPARENT) {
            /* the colour of the top-left pixel becomes the window colour */
            const BYTE *bits = (const BYTE *)bi + sz;
            int h = bh->biHeight;
            int stride = ((bh->biWidth * bh->biBitCount + 31) / 32) * 4;
            const BYTE *first = h > 0 ? bits + (h - 1) * stride : bits;
            int idx = bh->biBitCount == 8 ? first[0] : bh->biBitCount == 4 ? first[0] >> 4 : first[0] >> 7;
            COLORREF w = GetSysColor(COLOR_WINDOW);
            pal[idx].rgbRed = GetRValue(w);
            pal[idx].rgbGreen = GetGValue(w);
            pal[idx].rgbBlue = GetBValue(w);
        }
    }
    *size_out = sz;
    return c;
}

static HBITMAP load_bitmap_info(const BITMAPINFO *bi, const void *bits, UINT flags)
{
    if (flags & (LR_LOADMAP3DCOLORS | LR_LOADTRANSPARENT)) {
        int sz;
        BITMAPINFO *c = patch_colors(bi, flags, &sz);
        if (c) {
            HBITMAP r = dib_to_ddb(c, bits, flags);
            HeapFree(GetProcessHeap(), 0, c);
            return r;
        }
    }
    return dib_to_ddb(bi, bits, flags);
}

HBITMAP obm_bitmap(int id);

static HBITMAP load_bitmap_resource(HINSTANCE inst, LPCSTR name, UINT flags)
{
    if (!inst && is_intresource(name))
        return obm_bitmap((int)(ULONG_PTR)name);
    HRSRC r = FindResourceA(inst, name, (LPCSTR)RT_BITMAP);
    if (!r)
        return NULL;
    const BITMAPINFO *bi = LockResource(LoadResource(inst, r));
    if (!bi)
        return NULL;
    const BITMAPINFOHEADER *bh = &bi->bmiHeader;
    int nc = bh->biSize == sizeof(BITMAPCOREHEADER) ? 0 : dib_ncolors(bh);
    const BYTE *bits = (const BYTE *)bi + bh->biSize + nc * 4;
    return load_bitmap_info(bi, bits, flags);
}

static HBITMAP load_bitmap_file(const char *path, UINT flags)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD size = GetFileSize(f, NULL), got = 0;
    if (size < sizeof(BITMAPFILEHEADER) + sizeof(BITMAPCOREHEADER) || size > 64 * 1024 * 1024) {
        CloseHandle(f);
        return NULL;
    }
    BYTE *buf = HeapAlloc(GetProcessHeap(), 0, size);
    if (!buf) {
        CloseHandle(f);
        return NULL;
    }
    ReadFile(f, buf, size, &got, NULL);
    CloseHandle(f);
    HBITMAP r = NULL;
    BITMAPFILEHEADER *fh = (BITMAPFILEHEADER *)buf;
    if (got == size && fh->bfType == 0x4D42 && fh->bfOffBits < size)
        r = load_bitmap_info((BITMAPINFO *)(buf + sizeof *fh), buf + fh->bfOffBits, flags);
    HeapFree(GetProcessHeap(), 0, buf);
    return r;
}

HBITMAP WINAPI LoadBitmapA(HINSTANCE inst, LPCSTR name) { return load_bitmap_resource(inst, name, 0); }
HBITMAP WINAPI LoadBitmapW(HINSTANCE inst, LPCWSTR name)
{
    if (is_intresource((LPCSTR)name))
        return LoadBitmapA(inst, (LPCSTR)name);
    char b[256];
    user_w2a_buf(name, -1, b, sizeof b);
    return LoadBitmapA(inst, b);
}

/* predefined OBM_ bitmaps, drawn with the frame-control code */
HBITMAP obm_bitmap(int id)
{
    int slot = id - 32730;
    if (slot < 0 || slot >= 64)
        return NULL;
    if (obm_cache[slot])
        return obm_cache[slot];
    int w = 16, h = 16;
    if (id == OBM_CHECKBOXES) {
        w = 13 * 4;
        h = 13 * 3;
    } else if (id == OBM_CHECK) {
        w = h = 13;
    }
    HDC sdc = GetDC(NULL);
    HBITMAP bm = CreateCompatibleBitmap(sdc, w, h);
    HDC dc = CreateCompatibleDC(sdc);
    ReleaseDC(NULL, sdc);
    HGDIOBJ o = SelectObject(dc, bm);
    RECT r = { 0, 0, w, h };
    FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
    switch (id) {
    case OBM_CLOSE:
        DrawFrameControl(dc, &r, DFC_CAPTION, DFCS_CAPTIONCLOSE);
        break;
    case OBM_UPARROW: case OBM_UPARROWD: case OBM_UPARROWI:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLUP | (id == OBM_UPARROWD ? DFCS_PUSHED : id == OBM_UPARROWI ? DFCS_INACTIVE : 0));
        break;
    case OBM_DNARROW: case OBM_DNARROWD: case OBM_DNARROWI:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLDOWN | (id == OBM_DNARROWD ? DFCS_PUSHED : id == OBM_DNARROWI ? DFCS_INACTIVE : 0));
        break;
    case OBM_LFARROW: case OBM_LFARROWD: case OBM_LFARROWI:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLLEFT | (id == OBM_LFARROWD ? DFCS_PUSHED : id == OBM_LFARROWI ? DFCS_INACTIVE : 0));
        break;
    case OBM_RGARROW: case OBM_RGARROWD: case OBM_RGARROWI:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLRIGHT | (id == OBM_RGARROWD ? DFCS_PUSHED : id == OBM_RGARROWI ? DFCS_INACTIVE : 0));
        break;
    case OBM_REDUCE: case OBM_REDUCED:
        DrawFrameControl(dc, &r, DFC_CAPTION, DFCS_CAPTIONMIN | (id == OBM_REDUCED ? DFCS_PUSHED : 0));
        break;
    case OBM_ZOOM: case OBM_ZOOMD:
        DrawFrameControl(dc, &r, DFC_CAPTION, DFCS_CAPTIONMAX | (id == OBM_ZOOMD ? DFCS_PUSHED : 0));
        break;
    case OBM_RESTORE: case OBM_RESTORED:
        DrawFrameControl(dc, &r, DFC_CAPTION, DFCS_CAPTIONRESTORE | (id == OBM_RESTORED ? DFCS_PUSHED : 0));
        break;
    case OBM_COMBO:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLCOMBOBOX);
        break;
    case OBM_MNARROW:
        SetTextColor(dc, 0);
        DrawFrameControl(dc, &r, DFC_MENU, DFCS_MENUARROW);
        break;
    case OBM_CHECK:
        SetTextColor(dc, 0);
        DrawFrameControl(dc, &r, DFC_MENU, DFCS_MENUCHECK);
        break;
    case OBM_SIZE:
    case OBM_BTSIZE:
        DrawFrameControl(dc, &r, DFC_SCROLL, DFCS_SCROLLSIZEGRIP);
        break;
    case OBM_CHECKBOXES:
        for (int row = 0; row < 3; row++)
            for (int col = 0; col < 4; col++) {
                RECT c = { col * 13, row * 13, col * 13 + 13, row * 13 + 13 };
                UINT st = row == 1 ? DFCS_BUTTONRADIO : DFCS_BUTTONCHECK;
                if (col & 1)
                    st |= DFCS_CHECKED;
                if (col & 2)
                    st |= DFCS_PUSHED;
                if (row == 2)
                    st = DFCS_BUTTON3STATE | ((col & 1) ? DFCS_CHECKED : 0) | ((col & 2) ? DFCS_PUSHED : 0);
                DrawFrameControl(dc, &c, DFC_BUTTON, st);
            }
        break;
    default:
        DrawEdge(dc, &r, EDGE_RAISED, BF_RECT);
        break;
    }
    SelectObject(dc, o);
    DeleteDC(dc);
    InfGdiSetOwner(bm, 0);
    obm_cache[slot] = bm;
    return bm;
}

/* ------------------------------------------------------------------ LoadImage / CopyImage */
typedef struct {
    HINSTANCE inst;
    char name[64];
    UINT type;
    int cx, cy;
    HANDLE h;
    DWORD pid;
} SHAREDIMG;
static SHAREDIMG shared_images[256];

static HANDLE shared_lookup(HINSTANCE inst, LPCSTR name, UINT type, int cx, int cy)
{
    DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 256; i++) {
        SHAREDIMG *s = &shared_images[i];
        if (!s->h || s->pid != pid || s->inst != inst || s->type != type || s->cx != cx || s->cy != cy)
            continue;
        if (is_intresource(name) ? (s->name[0] == 0 && *(LPCSTR *)(s->name + 4) == name)
                                 : !lstrcmpiA(s->name, name))
            return s->h;
    }
    return NULL;
}

static void shared_store(HINSTANCE inst, LPCSTR name, UINT type, int cx, int cy, HANDLE h)
{
    DWORD pid = GetCurrentProcessId();
    for (int i = 0; i < 256; i++) {
        SHAREDIMG *s = &shared_images[i];
        if (s->h && s->pid == pid)
            continue;
        s->inst = inst;
        s->type = type;
        s->cx = cx;
        s->cy = cy;
        s->h = h;
        s->pid = pid;
        memset(s->name, 0, sizeof s->name);
        if (is_intresource(name))
            *(LPCSTR *)(s->name + 4) = name;
        else
            lstrcpynA(s->name, name, sizeof s->name);
        ICONOBJ *ic = icon_get(h);
        if (ic)
            ic->shared = TRUE;
        return;
    }
}

HANDLE WINAPI LoadImageA(HINSTANCE inst, LPCSTR name, UINT type, int cx, int cy, UINT flags)
{
    if (flags & LR_DEFAULTSIZE) {
        if (!cx)
            cx = type == IMAGE_CURSOR ? sys_metrics[SM_CXCURSOR] : sys_metrics[SM_CXICON];
        if (!cy)
            cy = type == IMAGE_CURSOR ? sys_metrics[SM_CYCURSOR] : sys_metrics[SM_CYICON];
    }
    if ((flags & LR_SHARED) && !(flags & LR_LOADFROMFILE)) {
        HANDLE s = shared_lookup(inst, name, type, cx, cy);
        if (s)
            return s;
    }
    HANDLE r = NULL;
    switch (type) {
    case IMAGE_BITMAP:
        r = (flags & LR_LOADFROMFILE) ? load_bitmap_file(name, flags) : load_bitmap_resource(inst, name, flags);
        break;
    case IMAGE_ICON:
    case IMAGE_CURSOR: {
        BOOL icon = type == IMAGE_ICON;
        if (flags & LR_LOADFROMFILE)
            r = load_icon_file(name, icon, cx, cy, flags);
        else if (!inst || inst == user_inst)
            r = icon ? (cx && cx <= 16 ? icon_system_small((int)(ULONG_PTR)name) : LoadIconA(NULL, name))
                     : LoadCursorA(NULL, name);
        else
            r = load_icon_resource(inst, name, icon, cx, cy, flags);
        break;
    }
    }
    if (r && (flags & LR_SHARED) && !(flags & LR_LOADFROMFILE))
        shared_store(inst, name, type, cx, cy, r);
    return r;
}

HANDLE WINAPI LoadImageW(HINSTANCE inst, LPCWSTR name, UINT type, int cx, int cy, UINT flags)
{
    if (is_intresource((LPCSTR)name))
        return LoadImageA(inst, (LPCSTR)name, type, cx, cy, flags);
    char b[MAX_PATH];
    user_w2a_buf(name, -1, b, sizeof b);
    return LoadImageA(inst, b, type, cx, cy, flags);
}

HANDLE WINAPI CopyImage(HANDLE h, UINT type, int cx, int cy, UINT flags)
{
    if (type == IMAGE_BITMAP) {
        BITMAP b;
        if (!GetObjectA(h, sizeof b, &b))
            return NULL;
        if (!cx)
            cx = b.bmWidth;
        if (!cy)
            cy = b.bmHeight;
        HDC sdc = GetDC(NULL);
        HBITMAP n = (flags & LR_MONOCHROME) ? CreateBitmap(cx, cy, 1, 1, NULL) : CreateCompatibleBitmap(sdc, cx, cy);
        HDC s = CreateCompatibleDC(sdc), d = CreateCompatibleDC(sdc);
        ReleaseDC(NULL, sdc);
        HGDIOBJ os = SelectObject(s, h), od = SelectObject(d, n);
        StretchBlt(d, 0, 0, cx, cy, s, 0, 0, b.bmWidth, b.bmHeight, SRCCOPY);
        SelectObject(s, os);
        SelectObject(d, od);
        DeleteDC(s);
        DeleteDC(d);
        if (flags & LR_COPYDELETEORG)
            DeleteObject(h);
        return n;
    }
    ICONOBJ *ic = icon_get(h);
    if (!ic)
        return NULL;
    if (!cx || !cy || (cx == ic->w && cy == ic->h)) {
        HICON r = icon_new(ic->w, ic->h, ic->argb, ic->is_icon, ic->hotx, ic->hoty);
        if (flags & LR_COPYDELETEORG)
            DestroyIcon(h);
        return r;
    }
    u32 *px = HeapAlloc(GetProcessHeap(), 0, cx * cy * 4);
    if (!px)
        return NULL;
    for (int y = 0; y < cy; y++)
        for (int x = 0; x < cx; x++)
            px[y * cx + x] = ic->argb[(y * ic->h / cy) * ic->w + x * ic->w / cx];
    HICON r = icon_new(cx, cy, px, ic->is_icon, ic->hotx * cx / ic->w, ic->hoty * cy / ic->h);
    HeapFree(GetProcessHeap(), 0, px);
    if (flags & LR_COPYDELETEORG)
        DestroyIcon(h);
    return r;
}

/* ------------------------------------------------------------------ strings */
int WINAPI LoadStringW(HINSTANCE inst, UINT id, LPWSTR buf, int n)
{
    HRSRC r = FindResourceA(inst, MAKEINTRESOURCEA((id >> 4) + 1), (LPCSTR)RT_STRING);
    if (!r) {
        if (buf && n > 0)
            buf[0] = 0;
        return 0;
    }
    const WCHAR *p = LockResource(LoadResource(inst, r));
    if (!p) {
        if (buf && n > 0)
            buf[0] = 0;
        return 0;
    }
    for (UINT i = 0; i < (id & 15); i++)
        p += *p + 1;
    int len = *p;
    if (n == 0 && buf) {
        /* read-only pointer to the resource string */
        *(const WCHAR **)buf = p + 1;
        return len;
    }
    if (!buf || n <= 0)
        return 0;
    int k = len < n - 1 ? len : n - 1;
    memcpy(buf, p + 1, k * 2);
    buf[k] = 0;
    return k;
}

int WINAPI LoadStringA(HINSTANCE inst, UINT id, LPSTR buf, int n)
{
    if (!buf || n <= 0)
        return 0;
    WCHAR tmp[1024];
    int len = LoadStringW(inst, id, tmp, 1024);
    if (!len) {
        buf[0] = 0;
        return 0;
    }
    int k = WideCharToMultiByte(CP_ACP, 0, tmp, len, buf, n - 1, NULL, NULL);
    if (k < 0)
        k = 0;
    buf[k] = 0;
    return k;
}

/* icon groups of a module, in resource order */
typedef struct {
    LPSTR names[256];
    char strs[256][32];
    int n;
} ICONLIST;

static BOOL CALLBACK collect_group(HMODULE m, LPCSTR type, LPSTR name, LONG_PTR p)
{
    ICONLIST *l = (ICONLIST *)p;
    if (l->n >= 256)
        return FALSE;
    if ((ULONG_PTR)name < 0x10000)
        l->names[l->n] = name;
    else {
        lstrcpynA(l->strs[l->n], name, 32);
        l->names[l->n] = l->strs[l->n];
    }
    l->n++;
    return TRUE;
}

UINT WINAPI PrivateExtractIconsA(LPCSTR file, int idx, int cx, int cy, HICON *icons_out, UINT *ids, UINT n, UINT flags)
{
    if (!file)
        return 0;
    int fl = lstrlenA(file);
    cx &= 0xFFFF;
    cy &= 0xFFFF;
    if (fl > 4 && !lstrcmpiA(file + fl - 4, ".ico")) {
        if (!icons_out)
            return 1;
        if (idx != 0 || !n)
            return 0;
        icons_out[0] = load_icon_file(file, TRUE, cx, cy, flags);
        if (ids)
            ids[0] = 0;
        return icons_out[0] ? 1 : 0;
    }
    HMODULE m = LoadLibraryExA(file, NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (!m)
        return icons_out ? 0 : (UINT)-1;
    ICONLIST *l = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *l);
    UINT got = 0;
    if (l) {
        EnumResourceNamesA(m, (LPCSTR)RT_GROUP_ICON, collect_group, (LONG_PTR)l);
        if (!icons_out)
            got = l->n;
        else {
            int first = idx;
            if (idx < 0) {
                /* a negative index names a resource id */
                first = -1;
                for (int i = 0; i < l->n; i++)
                    if ((ULONG_PTR)l->names[i] == (ULONG_PTR)-idx)
                        first = i;
            }
            for (int i = first; first >= 0 && i < l->n && got < n; i++) {
                HICON h = load_icon_resource(m, l->names[i], TRUE, cx, cy, flags);
                if (!h)
                    continue;
                icons_out[got] = h;
                if (ids)
                    ids[got] = (ULONG_PTR)l->names[i] < 0x10000 ? (UINT)(ULONG_PTR)l->names[i] : 0;
                got++;
            }
        }
        HeapFree(GetProcessHeap(), 0, l);
    }
    FreeLibrary(m);
    return got;
}

BOOL WINAPI GetCursorFrameInfo(HCURSOR h, DWORD a, DWORD b, DWORD *rate, DWORD *steps)
{
    if (rate)
        *rate = 0;
    if (steps)
        *steps = 1;
    return icon_get(h) != NULL;
}
