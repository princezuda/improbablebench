/* Win16 resources turned into USER32/GDI32 objects: menus, dialogs,
 * icons, cursors, bitmaps, strings and accelerator tables. The 16-bit
 * formats differ from the 32-bit ones (ANSI strings, byte counts, WORD
 * coordinates), so each is converted rather than handed over. */
#include "w16.h"

/* ------------------------------------------------------------------ menus */
static const u8 *menu_items(HMENU menu, const u8 *p, const u8 *end, int depth)
{
    for (int guard = 0; p + 2 <= end && guard < 1000; guard++) {
        u16 flags = *(u16 *)p;
        p += 2;
        u16 id = 0;
        if (!(flags & MF_POPUP)) {
            id = *(u16 *)p;
            p += 2;
        }
        const char *text = (const char *)p;
        while (p < end && *p)
            p++;
        p++;
        u16 f = flags & ~(MF_END | MF_POPUP);
        if (flags & MF_POPUP) {
            HMENU sub = CreatePopupMenu();
            if (depth < 8)
                p = menu_items(sub, p, end, depth + 1);
            AppendMenuA(menu, f | MF_POPUP | MF_STRING, (UINT_PTR)sub, text);
        } else if (!text[0] && !id && !(flags & ~MF_END)) {
            AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
        } else {
            AppendMenuA(menu, (f & MF_SEPARATOR) ? MF_SEPARATOR : (f | MF_STRING), id, text);
        }
        if (flags & MF_END)
            break;
    }
    return p;
}

HMENU menu_from_template16(const u8 *p)
{
    if (!p)
        return NULL;
    u16 version = *(u16 *)p, hdr = *(u16 *)(p + 2);
    (void)version;
    HMENU m = CreateMenu();
    if (!m)
        return NULL;
    menu_items(m, p + 4 + hdr, p + 0x10000, 0);
    return m;
}

/* ------------------------------------------------------------------ strings */
int string_from_module(struct module16 *m, u16 id, char *buf, int n)
{
    u32 len;
    const u8 *p = res_data(m, RES_INT(6), RES_INT((id >> 4) + 1), &len);
    if (!p || n <= 0)
        return 0;
    const u8 *end = p + len;
    for (int i = 0; i < (id & 15) && p < end; i++)
        p += 1 + p[0];
    if (p >= end)
        return 0;
    int l = p[0];
    if (l >= n)
        l = n - 1;
    memcpy(buf, p + 1, l);
    buf[l] = 0;
    return l;
}

/* ------------------------------------------------------------------ icons, cursors, bitmaps */
HICON icon_from_module(struct module16 *m, const char *name, bool cursor)
{
    u32 len;
    const u8 *dir = res_data(m, RES_INT(cursor ? 12 : 14), name, &len);
    if (!dir)
        return NULL;
    int cx = GetSystemMetrics(cursor ? SM_CXCURSOR : SM_CXICON), cy = GetSystemMetrics(cursor ? SM_CYCURSOR : SM_CYICON);
    int id = LookupIconIdFromDirectoryEx((PBYTE)dir, !cursor, cx, cy, 0);
    if (!id) {
        /* first entry */
        if (len >= 6 + 14 && *(u16 *)(dir + 4))
            id = *(u16 *)(dir + 6 + 12);
    }
    if (!id)
        return NULL;
    u32 ilen;
    const u8 *img = res_data(m, RES_INT(cursor ? 1 : 3), RES_INT(id), &ilen);
    if (!img)
        return NULL;
    return CreateIconFromResourceEx((PBYTE)img, ilen, !cursor, 0x00030000, cursor ? 0 : cx, cursor ? 0 : cy, 0);
}

HBITMAP dib_to_bitmap(const u8 *p, u32 len)
{
    if (!p || len < 12)
        return NULL;
    u32 hsize = *(u32 *)p;
    u32 off;
    u8 tmp[40 + 256 * 4];
    const BITMAPINFO *bi;
    if (hsize == 12) {
        /* OS/2 BITMAPCOREHEADER: widen to a BITMAPINFOHEADER */
        const BITMAPCOREHEADER *ch = (const BITMAPCOREHEADER *)p;
        BITMAPINFOHEADER *h = (BITMAPINFOHEADER *)tmp;
        memset(h, 0, 40);
        h->biSize = 40;
        h->biWidth = ch->bcWidth;
        h->biHeight = ch->bcHeight;
        h->biPlanes = 1;
        h->biBitCount = ch->bcBitCount;
        int nc = ch->bcBitCount <= 8 ? 1 << ch->bcBitCount : 0;
        const u8 *pal = p + 12;
        RGBQUAD *q = (RGBQUAD *)(tmp + 40);
        for (int i = 0; i < nc; i++) {
            q[i].rgbBlue = pal[i * 3];
            q[i].rgbGreen = pal[i * 3 + 1];
            q[i].rgbRed = pal[i * 3 + 2];
            q[i].rgbReserved = 0;
        }
        off = 12 + nc * 3;
        bi = (const BITMAPINFO *)tmp;
    } else {
        const BITMAPINFOHEADER *h = (const BITMAPINFOHEADER *)p;
        int nc = h->biClrUsed ? (int)h->biClrUsed : (h->biBitCount <= 8 ? 1 << h->biBitCount : 0);
        off = hsize + nc * 4 + (h->biCompression == BI_BITFIELDS ? 12 : 0);
        bi = (const BITMAPINFO *)p;
    }
    if (off > len)
        return NULL;
    HDC dc = GetDC(NULL);
    HBITMAP b = CreateDIBitmap(dc, &bi->bmiHeader, CBM_INIT, p + off, bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    return b;
}

HBITMAP bitmap_from_module(struct module16 *m, const char *name)
{
    u32 len;
    const u8 *p = res_data(m, RES_INT(2), name, &len);
    return dib_to_bitmap(p, len);
}

/* ------------------------------------------------------------------ accelerators */
u16 accel_load(struct module16 *m, const char *name)
{
    u32 len;
    const u8 *p = res_data(m, RES_INT(9), name, &len);
    if (!p)
        return 0;
    ACCEL a[256];
    int n = 0;
    for (u32 o = 0; o + 5 <= len && n < 256; o += 5) {
        u8 f = p[o];
        a[n].fVirt = f & 0x7F;
        a[n].key = *(u16 *)(p + o + 1);
        a[n].cmd = *(u16 *)(p + o + 3);
        n++;
        if (f & 0x80)
            break;
    }
    HACCEL h = CreateAcceleratorTableA(a, n);
    return HU16(h);
}

/* ------------------------------------------------------------------ dialogs */
static u8 *wput(u8 *d, u16 v) { *(u16 *)d = v; return d + 2; }
static const u8 *sz16_to_w(const u8 *s, u8 **d)
{
    /* ANSI string -> UTF-16 in the 32-bit template */
    while (*s) {
        *d = wput(*d, (u8)*s);
        s++;
    }
    *d = wput(*d, 0);
    return s + 1;
}
static u8 *align4(u8 *p, u8 *base) { while ((p - base) & 3) *p++ = 0; return p; }

/* static icon controls name an icon in the 16-bit module: set them up when
 * the dialog initialises */
struct iconfix { u16 id; u16 ord; char name[32]; };
static struct iconfix iconfix[16];
static int niconfix;
static struct module16 *iconfix_mod;

void dlg_fixup_icons(HWND h)
{
    for (int i = 0; i < niconfix; i++) {
        HWND c = GetDlgItem(h, iconfix[i].id);
        if (!c)
            continue;
        HICON ic = icon_from_module(iconfix_mod, iconfix[i].ord ? RES_INT(iconfix[i].ord) : iconfix[i].name, false);
        if (!ic)
            ic = LoadIconA(NULL, IDI_APPLICATION);
        SendMessageA(c, STM_SETICON, (WPARAM)ic, 0);
    }
    niconfix = 0;
}

static const char *const predefined[6] = { "Button", "Edit", "Static", "ListBox", "ScrollBar", "ComboBox" };

/* 16-bit DLGTEMPLATE -> 32-bit (Unicode) DLGTEMPLATE */
static u8 *convert_template(const u8 *s, struct module16 *m, char *menuname, int mn)
{
    u8 *out = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 0x10000);
    if (!out)
        return NULL;
    u8 *d = out;
    u32 style = *(u32 *)s;
    u8 cdit = s[4];
    const u8 *p = s + 5;
    *(u32 *)d = style;
    *(u32 *)(d + 4) = 0;
    *(u16 *)(d + 8) = cdit;
    memcpy(d + 10, p, 8);                   /* x y cx cy */
    p += 8;
    d += 18;
    /* menu: loaded by us after creation */
    menuname[0] = 0;
    if (*p == 0xFF) {
        rtl_snprintf(menuname, mn, "#%u", *(u16 *)(p + 1));
        p += 3;
    } else {
        w16_strncpy(menuname, (const char *)p, mn);
        while (*p)
            p++;
        p++;
    }
    d = wput(d, 0);
    /* class */
    if (*p == 0) {
        d = wput(d, 0);
        p++;
    } else {
        p = sz16_to_w(p, &d);
    }
    /* caption */
    p = sz16_to_w(p, &d);
    if (style & DS_SETFONT) {
        d = wput(d, *(u16 *)p);
        p += 2;
        p = sz16_to_w(p, &d);
    }
    niconfix = 0;
    iconfix_mod = m;
    for (int i = 0; i < cdit; i++) {
        d = align4(d, out);
        s16 x = *(s16 *)p, y = *(s16 *)(p + 2), cx = *(s16 *)(p + 4), cy = *(s16 *)(p + 6);
        u16 id = *(u16 *)(p + 8);
        u32 st = *(u32 *)(p + 10);
        p += 14;
        *(u32 *)d = st;
        *(u32 *)(d + 4) = 0;
        *(s16 *)(d + 8) = x;
        *(s16 *)(d + 10) = y;
        *(s16 *)(d + 12) = cx;
        *(s16 *)(d + 14) = cy;
        *(u16 *)(d + 16) = id;
        d += 18;
        int cls = -1;
        if (*p & 0x80) {
            cls = *p - 0x80;
            d = wput(d, 0xFFFF);
            d = wput(d, *p);
            p++;
        } else {
            p = sz16_to_w(p, &d);
        }
        /* text */
        bool icon = cls == 2 && (st & 0x1F) == SS_ICON;
        if (*p == 0xFF) {
            u16 ord = *(u16 *)(p + 1);
            if (icon && niconfix < 16) {
                iconfix[niconfix].id = id;
                iconfix[niconfix].ord = ord;
                niconfix++;
                d = wput(d, 0);
            } else {
                d = wput(d, 0xFFFF);
                d = wput(d, ord);
            }
            p += 3;
        } else if (icon && *p && niconfix < 16) {
            iconfix[niconfix].id = id;
            iconfix[niconfix].ord = 0;
            w16_strncpy(iconfix[niconfix].name, (const char *)p, 32);
            niconfix++;
            while (*p)
                p++;
            p++;
            d = wput(d, 0);
        } else {
            p = sz16_to_w(p, &d);
        }
        /* creation data */
        u8 extra = *p++;
        d = wput(d, extra);
        if (extra) {
            memcpy(d, p, extra);
            d += extra;
            p += extra;
        }
        (void)predefined;
        if (d - out > 0xF000)
            break;
    }
    return out;
}

int dlg_box(u16 hinst, const u8 *tmpl, HWND owner, SEGPTR proc, u32 param, bool modal, HWND *hout)
{
    struct module16 *m = module_by_handle(hinst);
    if (!m)
        m = task_module;
    char menuname[64];
    u8 *t = convert_template(tmpl, m, menuname, sizeof menuname);
    if (!t)
        return -1;
    DLGPROC dp = (DLGPROC)thunk32_for(proc, CB_DLGPROC);
    int r = 0;
    if (modal) {
        r = (int)DialogBoxIndirectParamA(GetModuleHandleA(NULL), (LPCDLGTEMPLATEA)t, owner, dp, param);
    } else {
        HWND h = CreateDialogIndirectParamA(GetModuleHandleA(NULL), (LPCDLGTEMPLATEA)t, owner, dp, param);
        if (h) {
            set_hinst16_of_window(h, m->hinstance);
            if (menuname[0]) {
                u32 len;
                const u8 *mp = res_data(m, RES_INT(4), menuname[0] == '#' ? RES_INT(0) : menuname, &len);
                if (menuname[0] == '#') {
                    u16 v = 0;
                    for (const char *q = menuname + 1; *q; q++)
                        v = v * 10 + (*q - '0');
                    mp = res_data(m, RES_INT(4), RES_INT(v), &len);
                }
                if (mp)
                    SetMenu(h, menu_from_template16(mp));
            }
        }
        if (hout)
            *hout = h;
        r = h ? 1 : 0;
    }
    HeapFree(GetProcessHeap(), 0, t);
    return r;
}

int w16_messagebox(HWND owner, const char *text, const char *title, UINT type)
{
    return MessageBoxA(owner, text ? text : "", title ? title : "Error", type);
}
