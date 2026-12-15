/* Doodle (DOODLE.EXE): the Infinity 95 paint program.
 *
 * The picture is a 32-bit DIB section selected into a memory DC; GDI draws
 * the shapes and text into it, the pencil / brush / eraser / airbrush /
 * fill write pixels directly. Tool box with option strip, 28-colour palette
 * (left button = foreground, right = background), zoom 1x-8x with scroll
 * bars, rectangular selection that moves, cuts, copies and pastes (CF_DIB,
 * plus CF_BITMAP), multi-level undo and redo, New with a size dialog, Open
 * any picture INFIMG.DLL reads (BMP / PNG / JPEG / WebP / GIF), Save as
 * BMP or PNG, flip / rotate / invert / resize.
 *
 * Command line: DOODLE.EXE [picture]
 */
#include "../../win32/infimg/appkit/kit.h"
#include "../../win32/infimg/infimg.h"

#define APP "Doodle"
enum {
    ID_CANVAS = 10, ID_TOOLS, ID_PALETTE,
    CM_NEW = 100, CM_OPEN, CM_SAVE, CM_SAVEAS, CM_EXIT,
    CM_UNDO = 120, CM_REDO, CM_CUT, CM_COPY, CM_PASTE, CM_CLEARSEL, CM_SELALL,
    CM_ZOOM1 = 140, CM_ZOOM2, CM_ZOOM4, CM_ZOOM8, CM_GRID,
    CM_FLIPH = 160, CM_FLIPV, CM_ROT90, CM_ROT180, CM_ROT270, CM_INVERT, CM_ATTRIB, CM_CLEARIMG,
    CM_EDITCOLOR = 180,
    CM_ABOUT = 190,
};

enum { T_SELECT, T_ERASER, T_FILL, T_PICK, T_ZOOM, T_PENCIL, T_BRUSH, T_AIR, T_TEXT, T_LINE, T_RECT, T_ELLIPSE,
       T_RRECT, T_COUNT };
static const char *tool_names[T_COUNT] = { "Select", "Eraser", "Fill With Color", "Pick Color", "Magnifier",
                                           "Pencil", "Brush", "Airbrush", "Text", "Line", "Rectangle", "Ellipse",
                                           "Rounded Rectangle" };

static HWND mainw, canvasw, toolw, palw;
static HMENU menubar;
static char path[MAX_PATH];
static BOOL dirty;

/* the picture */
static HBITMAP bmp;
static HDC cdc;
static DWORD *px;
static int iw, ih;

static int tool = T_PENCIL, prev_tool = T_PENCIL;
static int brush_size = 3, eraser_size = 8, air_size = 8, line_width = 1, shape_fill = 0; /* 0 outline, 1 both, 2 fill */
static COLORREF fg = RGB(0, 0, 0), bg = RGB(255, 255, 255);
static int zoom = 1;
static BOOL grid;
static int sx, sy;              /* scroll, in screen pixels */
static char status[128];

static const COLORREF palette_default[28] = {
    RGB(0, 0, 0), RGB(128, 128, 128), RGB(128, 0, 0), RGB(128, 128, 0), RGB(0, 128, 0), RGB(0, 128, 128),
    RGB(0, 0, 128), RGB(128, 0, 128), RGB(128, 128, 64), RGB(0, 64, 64), RGB(0, 128, 255), RGB(0, 64, 128),
    RGB(64, 0, 255), RGB(128, 64, 0),
    RGB(255, 255, 255), RGB(192, 192, 192), RGB(255, 0, 0), RGB(255, 255, 0), RGB(0, 255, 0), RGB(0, 255, 255),
    RGB(0, 0, 255), RGB(255, 0, 255), RGB(255, 255, 128), RGB(0, 255, 128), RGB(128, 255, 255), RGB(128, 128, 255),
    RGB(255, 0, 128), RGB(255, 128, 64),
};
static COLORREF palette[28];

/* ------------------------------------------------------------------ undo */
typedef struct {
    DWORD *px;
    int w, h;
} snap;
#define UNDO_MAX 24
static snap undo_stack[UNDO_MAX], redo_stack[UNDO_MAX];
static int nundo, nredo;

static void snap_free(snap *s)
{
    kit_free(s->px);
    s->px = NULL;
}

static BOOL snap_take(snap *s)
{
    s->px = kit_alloc((DWORD)iw * ih * 4);
    if (!s->px)
        return FALSE;
    memcpy(s->px, px, (size_t)iw * ih * 4);
    s->w = iw;
    s->h = ih;
    return TRUE;
}

static void set_status(const char *s);
static void resize_picture(int w, int h, const DWORD *src, int srcw, int srch, BOOL keep);

static void push_undo(void)
{
    if (nundo == UNDO_MAX) {
        snap_free(&undo_stack[0]);
        memmove(undo_stack, undo_stack + 1, sizeof(snap) * (UNDO_MAX - 1));
        nundo--;
    }
    /* bound the memory: drop the oldest while the stack is over 48 MB */
    size_t total = 0;
    for (int i = 0; i < nundo; i++)
        total += (size_t)undo_stack[i].w * undo_stack[i].h * 4;
    while (nundo && total > 48u * 1024 * 1024) {
        total -= (size_t)undo_stack[0].w * undo_stack[0].h * 4;
        snap_free(&undo_stack[0]);
        memmove(undo_stack, undo_stack + 1, sizeof(snap) * (UNDO_MAX - 1));
        nundo--;
    }
    if (snap_take(&undo_stack[nundo]))
        nundo++;
    for (int i = 0; i < nredo; i++)
        snap_free(&redo_stack[i]);
    nredo = 0;
}

static void restore_snap(snap *s)
{
    if (s->w != iw || s->h != ih)
        resize_picture(s->w, s->h, s->px, s->w, s->h, FALSE);
    else
        memcpy(px, s->px, (size_t)iw * ih * 4);
}

static void do_undo(BOOL redo)
{
    snap *from = redo ? redo_stack : undo_stack, *to = redo ? undo_stack : redo_stack;
    int *nf = redo ? &nredo : &nundo, *nt = redo ? &nundo : &nredo;
    if (!*nf) {
        MessageBeep(0);
        return;
    }
    snap cur;
    if (!snap_take(&cur))
        return;
    snap s = from[--*nf];
    restore_snap(&s);
    snap_free(&s);
    if (*nt == UNDO_MAX) {
        snap_free(&to[0]);
        memmove(to, to + 1, sizeof(snap) * (UNDO_MAX - 1));
        (*nt)--;
    }
    to[(*nt)++] = cur;
    dirty = TRUE;
    InvalidateRect(canvasw, NULL, FALSE);
}

/* ------------------------------------------------------------------ picture */
static inline DWORD to_px(COLORREF c) { return 0xff000000u | (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c); }
static inline COLORREF from_px(DWORD p) { return RGB((p >> 16) & 255, (p >> 8) & 255, p & 255); }

static void update_scroll(void);

static BOOL make_picture(int w, int h)
{
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP nb = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!nb || !bits) {
        if (nb)
            DeleteObject(nb);
        kit_msgbox(mainw, "There is not enough memory for a picture of that size.", APP, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    if (!cdc) {
        HDC s = GetDC(NULL);
        cdc = CreateCompatibleDC(s);
        ReleaseDC(NULL, s);
    }
    HGDIOBJ old = SelectObject(cdc, nb);
    if (bmp) {
        (void)old;
        DeleteObject(bmp);
    }
    bmp = nb;
    px = bits;
    iw = w;
    ih = h;
    return TRUE;
}

static void resize_picture(int w, int h, const DWORD *src, int srcw, int srch, BOOL keep)
{
    DWORD *copy = NULL;
    if (keep && !src) {
        copy = kit_alloc((DWORD)iw * ih * 4);
        if (copy)
            memcpy(copy, px, (size_t)iw * ih * 4);
        src = copy;
        srcw = iw;
        srch = ih;
    }
    if (!make_picture(w, h)) {
        kit_free(copy);
        return;
    }
    DWORD b = to_px(bg);
    for (int i = 0; i < w * h; i++)
        px[i] = b;
    if (src)
        for (int y = 0; y < h && y < srch; y++)
            memcpy(px + (size_t)y * w, src + (size_t)y * srcw, (size_t)(w < srcw ? w : srcw) * 4);
    kit_free(copy);
    update_scroll();
    InvalidateRect(canvasw, NULL, TRUE);
}

static void update_title(void)
{
    char t[MAX_PATH + 32];
    kit_fmt(t, sizeof t, "%s - %s", path[0] ? kit_path_name(path) : "untitled", APP);
    SetWindowTextA(mainw, t);
}

static void clamp_scroll(void)
{
    RECT r;
    GetClientRect(canvasw, &r);
    int cw = iw * zoom + 8, ch = ih * zoom + 8;
    int mx = cw - r.right, my = ch - r.bottom;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (sx > mx) sx = mx;
    if (sy > my) sy = my;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
}

static void update_scroll(void)
{
    if (!canvasw)
        return;
    RECT r;
    GetClientRect(canvasw, &r);
    int cw = iw * zoom + 8, ch = ih * zoom + 8;
    clamp_scroll();
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_ALL;
    ShowScrollBar(canvasw, SB_HORZ, cw > r.right);
    ShowScrollBar(canvasw, SB_VERT, ch > r.bottom);
    GetClientRect(canvasw, &r);
    clamp_scroll();
    if (cw > r.right) {
        si.nMax = cw - 1;
        si.nPage = r.right;
        si.nPos = sx;
        SetScrollInfo(canvasw, SB_HORZ, &si, TRUE);
    }
    if (ch > r.bottom) {
        si.nMax = ch - 1;
        si.nPage = r.bottom;
        si.nPos = sy;
        SetScrollInfo(canvasw, SB_VERT, &si, TRUE);
    }
}

/* ------------------------------------------------------------------ selection */
static BOOL have_sel;           /* a selection rectangle exists */
static RECT sel;                /* in image coordinates */
static DWORD *float_px;         /* lifted pixels (floating), NULL while not lifted */
static int float_w, float_h;

static void sel_norm(RECT *r)
{
    if (r->left > r->right) { int t = r->left; r->left = r->right; r->right = t; }
    if (r->top > r->bottom) { int t = r->top; r->top = r->bottom; r->bottom = t; }
}

static void commit_float(void)
{
    if (!float_px)
        return;
    for (int y = 0; y < float_h; y++) {
        int dy = sel.top + y;
        if (dy < 0 || dy >= ih)
            continue;
        for (int x = 0; x < float_w; x++) {
            int dx = sel.left + x;
            if (dx >= 0 && dx < iw)
                px[dy * iw + dx] = float_px[y * float_w + x];
        }
    }
    kit_free(float_px);
    float_px = NULL;
    dirty = TRUE;
}

static void drop_selection(void)
{
    commit_float();
    have_sel = FALSE;
    InvalidateRect(canvasw, NULL, FALSE);
}

/* lift the selected pixels so they can move; the hole takes the background */
static BOOL lift_selection(BOOL leave_hole)
{
    if (float_px || !have_sel)
        return float_px != NULL;
    RECT r = sel;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > iw) r.right = iw;
    if (r.bottom > ih) r.bottom = ih;
    if (r.right <= r.left || r.bottom <= r.top)
        return FALSE;
    sel = r;
    float_w = r.right - r.left;
    float_h = r.bottom - r.top;
    float_px = kit_alloc((DWORD)float_w * float_h * 4);
    if (!float_px)
        return FALSE;
    DWORD b = to_px(bg);
    for (int y = 0; y < float_h; y++)
        for (int x = 0; x < float_w; x++) {
            DWORD *p = &px[(r.top + y) * iw + r.left + x];
            float_px[y * float_w + x] = *p;
            if (leave_hole)
                *p = b;
        }
    return TRUE;
}

/* ------------------------------------------------------------------ painting helpers */
static void stamp(int cx, int cy, int size, DWORD c, BOOL round)
{
    int r = size / 2;
    for (int y = cy - r; y < cy - r + size; y++) {
        if (y < 0 || y >= ih)
            continue;
        for (int x = cx - r; x < cx - r + size; x++) {
            if (x < 0 || x >= iw)
                continue;
            if (round && size > 2) {
                int dx = 2 * (x - cx) + (size & 1 ? 0 : 1), dy = 2 * (y - cy) + (size & 1 ? 0 : 1);
                if (dx * dx + dy * dy > size * size)
                    continue;
            }
            px[y * iw + x] = c;
        }
    }
}

static void stroke(int x0, int y0, int x1, int y1, int size, DWORD c, BOOL round)
{
    int dx = x1 - x0, dy = y1 - y0;
    int n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    if (!n) {
        stamp(x0, y0, size, c, round);
        return;
    }
    for (int i = 0; i <= n; i++)
        stamp(x0 + dx * i / n, y0 + dy * i / n, size, c, round);
}

static void flood(int x, int y, DWORD c)
{
    if (x < 0 || y < 0 || x >= iw || y >= ih)
        return;
    DWORD target = px[y * iw + x];
    if (target == c)
        return;
    int cap = 4096, n = 0;
    POINT *st = kit_alloc(sizeof(POINT) * cap);
    if (!st)
        return;
    st[n].x = x;
    st[n].y = y;
    n++;
    while (n) {
        POINT p = st[--n];
        int lx = p.x;
        DWORD *row = px + p.y * iw;
        if (row[lx] != target)
            continue;
        while (lx > 0 && row[lx - 1] == target)
            lx--;
        int rx = p.x;
        while (rx < iw - 1 && row[rx + 1] == target)
            rx++;
        for (int i = lx; i <= rx; i++)
            row[i] = c;
        for (int dir = -1; dir <= 1; dir += 2) {
            int ny = p.y + dir;
            if (ny < 0 || ny >= ih)
                continue;
            DWORD *nr = px + ny * iw;
            BOOL in = FALSE;
            for (int i = lx; i <= rx; i++) {
                if (nr[i] == target) {
                    if (!in) {
                        if (n == cap) {
                            POINT *ns = kit_realloc(st, sizeof(POINT) * cap * 2);
                            if (!ns) {
                                kit_free(st);
                                return;
                            }
                            st = ns;
                            cap *= 2;
                        }
                        st[n].x = i;
                        st[n].y = ny;
                        n++;
                        in = TRUE;
                    }
                } else
                    in = FALSE;
            }
        }
    }
    kit_free(st);
}

static void shape(int t, int x0, int y0, int x1, int y1, COLORREF line, COLORREF fill)
{
    HPEN pen = CreatePen(PS_SOLID, line_width, line);
    HBRUSH br = CreateSolidBrush(fill);
    HGDIOBJ op = SelectObject(cdc, (t != T_LINE && shape_fill == 2) ? GetStockObject(NULL_PEN) : pen);
    HGDIOBJ ob = SelectObject(cdc, (t == T_LINE || shape_fill == 0) ? GetStockObject(NULL_BRUSH) : br);
    if (t == T_LINE) {
        MoveToEx(cdc, x0, y0, NULL);
        LineTo(cdc, x1, y1);
        SetPixelV(cdc, x1, y1, line);
    } else {
        RECT r = { x0, y0, x1, y1 };
        sel_norm(&r);
        r.right++;
        r.bottom++;
        if (shape_fill == 2) {
            r.right++;
            r.bottom++;
        }
        if (t == T_RECT)
            Rectangle(cdc, r.left, r.top, r.right, r.bottom);
        else if (t == T_ELLIPSE)
            Ellipse(cdc, r.left, r.top, r.right, r.bottom);
        else
            RoundRect(cdc, r.left, r.top, r.right, r.bottom, 16, 16);
    }
    SelectObject(cdc, op);
    SelectObject(cdc, ob);
    DeleteObject(pen);
    DeleteObject(br);
    GdiFlush();
}

/* GDI leaves the fourth byte alone or zero; keep the picture opaque */
static void fix_alpha(void)
{
    size_t n = (size_t)iw * ih;
    for (size_t i = 0; i < n; i++)
        px[i] |= 0xff000000u;
}

/* ------------------------------------------------------------------ files */
static const char *open_filter = "All Pictures|*.bmp;*.png;*.jpg;*.jpeg;*.gif;*.webp|Bitmap (*.bmp)|*.bmp|"
                                 "PNG (*.png)|*.png|JPEG (*.jpg)|*.jpg;*.jpeg|WebP (*.webp)|*.webp|GIF (*.gif)|*.gif|"
                                 "All Files (*.*)|*.*";
static const char *save_filter = "24-bit Bitmap (*.bmp)|*.bmp|PNG (*.png)|*.png";

static BOOL save_to(const char *p)
{
    commit_float();
    fix_alpha();
    BOOL png = !kit_stricmp(kit_path_ext(p), ".png");
    BOOL ok = png ? InfImageSavePngA(bmp, p) : InfImageSaveBmpA(bmp, p);
    if (!ok) {
        kit_error(mainw, APP, "Cannot save the picture to %s.", p);
        return FALSE;
    }
    dirty = FALSE;
    kit_log("saved %s (%dx%d, %s)", p, iw, ih, png ? "PNG" : "BMP");
    return TRUE;
}

static BOOL save_as(void)
{
    char p[MAX_PATH];
    if (path[0]) {
        lstrcpynA(p, path, sizeof p);
        const char *x = kit_path_ext(p);
        if (kit_stricmp(x, ".png") && kit_stricmp(x, ".bmp")) {
            /* JPEG / WebP / GIF are saved as PNG */
            p[lstrlenA(p) - lstrlenA(x)] = 0;
            lstrcatA(p, ".png");
        }
    } else
        lstrcpyA(p, "C:\\untitled.bmp");
    if (!kit_file_dialog(mainw, TRUE, "Save As", save_filter, "bmp", p, sizeof p))
        return FALSE;
    const char *x = kit_path_ext(p);
    if (kit_stricmp(x, ".png") && kit_stricmp(x, ".bmp"))
        lstrcatA(p, ".bmp");
    if (!save_to(p))
        return FALSE;
    lstrcpynA(path, p, sizeof path);
    update_title();
    return TRUE;
}

static BOOL save(void)
{
    if (!path[0])
        return save_as();
    const char *x = kit_path_ext(path);
    if (kit_stricmp(x, ".png") && kit_stricmp(x, ".bmp"))
        return save_as();
    return save_to(path);
}

static BOOL confirm_discard(void)
{
    if (!dirty && !float_px)
        return TRUE;
    char m[MAX_PATH + 60];
    kit_fmt(m, sizeof m, "Save changes to %s?", path[0] ? path : "untitled");
    int r = kit_msgbox(mainw, m, APP, MB_YESNOCANCEL | MB_ICONEXCLAMATION);
    if (r == IDCANCEL)
        return FALSE;
    if (r == IDYES)
        return save();
    return TRUE;
}

static void clear_history(void)
{
    for (int i = 0; i < nundo; i++)
        snap_free(&undo_stack[i]);
    for (int i = 0; i < nredo; i++)
        snap_free(&redo_stack[i]);
    nundo = nredo = 0;
}

static BOOL load(const char *p)
{
    int w = 0, h = 0;
    HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));
    DWORD t0 = GetTickCount();
    HBITMAP b = InfImageLoadA(p, &w, &h);
    SetCursor(old);
    if (!b) {
        char m[MAX_PATH + 120];
        kit_fmt(m, sizeof m, "Cannot open %s.\n\nIt is not a picture Doodle can read, or it is damaged.", p);
        kit_msgbox(mainw, m, APP, MB_OK | MB_ICONEXCLAMATION);
        return FALSE;
    }
    DIBSECTION ds;
    if (GetObjectA(b, sizeof ds, &ds) < (int)sizeof ds || !ds.dsBm.bmBits) {
        DeleteObject(b);
        return FALSE;
    }
    drop_selection();
    if (!make_picture(w, h)) {
        DeleteObject(b);
        return FALSE;
    }
    /* composite on white: Doodle pictures are opaque */
    const DWORD *s = ds.dsBm.bmBits;
    for (int i = 0; i < w * h; i++) {
        DWORD c = s[i];
        unsigned a = c >> 24;
        if (a == 255)
            px[i] = c;
        else {
            unsigned r = (((c >> 16) & 255) * a + 255 * (255 - a)) / 255, g = (((c >> 8) & 255) * a + 255 * (255 - a)) / 255,
                     bb = ((c & 255) * a + 255 * (255 - a)) / 255;
            px[i] = 0xff000000u | (r << 16) | (g << 8) | bb;
        }
    }
    DeleteObject(b);
    clear_history();
    lstrcpynA(path, p, sizeof path);
    dirty = FALSE;
    sx = sy = 0;
    update_title();
    update_scroll();
    InvalidateRect(canvasw, NULL, TRUE);
    kit_log("opened %s: %dx%d in %u ms", p, w, h, GetTickCount() - t0);
    return TRUE;
}

/* ------------------------------------------------------------------ clipboard */
static void clip_copy(void)
{
    if (!have_sel) {
        MessageBeep(0);
        return;
    }
    RECT r = sel;
    const DWORD *src = float_px;
    int sw = float_w;
    if (!src) {
        if (r.left < 0) r.left = 0;
        if (r.top < 0) r.top = 0;
        if (r.right > iw) r.right = iw;
        if (r.bottom > ih) r.bottom = ih;
    }
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0)
        return;
    int stride = (w * 3 + 3) & ~3;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + stride * h);
    if (!g)
        return;
    BITMAPINFOHEADER *bh = GlobalLock(g);
    memset(bh, 0, sizeof *bh);
    bh->biSize = sizeof *bh;
    bh->biWidth = w;
    bh->biHeight = h;
    bh->biPlanes = 1;
    bh->biBitCount = 24;
    bh->biSizeImage = stride * h;
    BYTE *bits = (BYTE *)(bh + 1);
    for (int y = 0; y < h; y++) {
        BYTE *d = bits + (h - 1 - y) * stride;
        for (int x = 0; x < w; x++) {
            DWORD c = src ? src[y * sw + x] : px[(r.top + y) * iw + r.left + x];
            d[x * 3] = (BYTE)c;
            d[x * 3 + 1] = (BYTE)(c >> 8);
            d[x * 3 + 2] = (BYTE)(c >> 16);
        }
    }
    GlobalUnlock(g);
    if (!OpenClipboard(mainw)) {
        GlobalFree(g);
        return;
    }
    EmptyClipboard();
    SetClipboardData(CF_DIB, g);
    /* a device bitmap too, for programs that only take CF_BITMAP */
    HDC s = GetDC(NULL);
    HBITMAP db = CreateCompatibleBitmap(s, w, h);
    HDC t = CreateCompatibleDC(s);
    if (db && t) {
        HGDIOBJ o = SelectObject(t, db);
        if (src) {
            BITMAPINFO bi;
            memset(&bi, 0, sizeof bi);
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            SetDIBitsToDevice(t, 0, 0, w, h, 0, 0, 0, h, src, &bi, DIB_RGB_COLORS);
        } else
            BitBlt(t, 0, 0, w, h, cdc, r.left, r.top, SRCCOPY);
        SelectObject(t, o);
        SetClipboardData(CF_BITMAP, db);
    }
    if (t)
        DeleteDC(t);
    ReleaseDC(NULL, s);
    CloseClipboard();
}

static void clip_paste(void)
{
    if (!OpenClipboard(mainw))
        return;
    DWORD *np = NULL;
    int w = 0, h = 0;
    HGLOBAL g = GetClipboardData(CF_DIB);
    if (g) {
        BITMAPINFOHEADER *bh = GlobalLock(g);
        if (bh && (bh->biBitCount == 24 || bh->biBitCount == 32) && (bh->biCompression == BI_RGB || bh->biCompression == BI_BITFIELDS)) {
            w = bh->biWidth;
            h = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight;
            BOOL td = bh->biHeight < 0;
            int bpp = bh->biBitCount / 8, stride = (w * bh->biBitCount / 8 + 3) & ~3;
            const BYTE *bits = (const BYTE *)bh + bh->biSize + (bh->biCompression == BI_BITFIELDS && bh->biSize == 40 ? 12 : 0) +
                               bh->biClrUsed * 4;
            if (w > 0 && h > 0 && w <= 16384 && h <= 16384)
                np = kit_alloc((DWORD)w * h * 4);
            if (np)
                for (int y = 0; y < h; y++) {
                    const BYTE *s = bits + (td ? y : h - 1 - y) * stride;
                    for (int x = 0; x < w; x++)
                        np[y * w + x] = 0xff000000u | (s[x * bpp + 2] << 16) | (s[x * bpp + 1] << 8) | s[x * bpp];
                }
        }
        GlobalUnlock(g);
    }
    if (!np) {
        HBITMAP hb = GetClipboardData(CF_BITMAP);
        BITMAP bm;
        if (hb && GetObjectA(hb, sizeof bm, &bm)) {
            w = bm.bmWidth;
            h = bm.bmHeight;
            np = kit_alloc((DWORD)w * h * 4);
            BITMAPINFO bi;
            memset(&bi, 0, sizeof bi);
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            HDC s = GetDC(NULL);
            if (np && !GetDIBits(s, hb, 0, h, np, &bi, DIB_RGB_COLORS)) {
                kit_free(np);
                np = NULL;
            }
            ReleaseDC(NULL, s);
            if (np)
                for (int i = 0; i < w * h; i++)
                    np[i] |= 0xff000000u;
        }
    }
    CloseClipboard();
    if (!np) {
        MessageBeep(0);
        return;
    }
    drop_selection();
    push_undo();
    if (w > iw || h > ih) {
        char m[160];
        kit_fmt(m, sizeof m, "The image in the clipboard is larger than the picture (%dx%d).\n\nEnlarge the picture?", w, h);
        if (kit_msgbox(mainw, m, APP, MB_YESNO | MB_ICONQUESTION) == IDYES)
            resize_picture(w > iw ? w : iw, h > ih ? h : ih, NULL, 0, 0, TRUE);
    }
    float_px = np;
    float_w = w;
    float_h = h;
    /* at the top left of what is visible */
    sel.left = sx / zoom;
    sel.top = sy / zoom;
    sel.right = sel.left + w;
    sel.bottom = sel.top + h;
    have_sel = TRUE;
    tool = T_SELECT;
    InvalidateRect(toolw, NULL, FALSE);
    InvalidateRect(canvasw, NULL, FALSE);
    dirty = TRUE;
}

/* ------------------------------------------------------------------ image operations */
static void transform(int op)
{
    commit_float();
    have_sel = FALSE;
    push_undo();
    int w = iw, h = ih;
    DWORD *src = kit_alloc((DWORD)w * h * 4);
    if (!src)
        return;
    memcpy(src, px, (size_t)w * h * 4);
    int nw = (op == CM_ROT90 || op == CM_ROT270) ? h : w, nh = (op == CM_ROT90 || op == CM_ROT270) ? w : h;
    if (nw != w)
        make_picture(nw, nh);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            DWORD c = src[y * w + x];
            int dx = x, dy = y;
            switch (op) {
            case CM_FLIPH: dx = w - 1 - x; break;
            case CM_FLIPV: dy = h - 1 - y; break;
            case CM_ROT180: dx = w - 1 - x; dy = h - 1 - y; break;
            case CM_ROT90: dx = h - 1 - y; dy = x; break;
            case CM_ROT270: dx = y; dy = w - 1 - x; break;
            case CM_INVERT: c = 0xff000000u | (~c & 0xffffff); break;
            }
            px[dy * nw + dx] = c;
        }
    kit_free(src);
    dirty = TRUE;
    update_scroll();
    InvalidateRect(canvasw, NULL, TRUE);
}

typedef struct {
    int w, h;
} sizectx;

static INT_PTR size_proc(HWND d, UINT m, WPARAM wp, LPARAM lp, void *c)
{
    sizectx *s = c;
    if (m == WM_INITDIALOG) {
        char b[16];
        kit_fmt(b, sizeof b, "%d", s->w);
        kit_dlg_settext(d, 101, b);
        kit_fmt(b, sizeof b, "%d", s->h);
        kit_dlg_settext(d, 102, b);
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(wp) == 103) {
        kit_dlg_settext(d, 101, "640");
        kit_dlg_settext(d, 102, "480");
        return TRUE;
    }
    if (m == WM_COMMAND && LOWORD(wp) == IDOK) {
        BOOL ok1, ok2;
        int w = kit_dlg_getint(d, 101, &ok1), h = kit_dlg_getint(d, 102, &ok2);
        if (!ok1 || !ok2 || w < 1 || h < 1 || w > 8192 || h > 8192) {
            kit_msgbox(d, "Width and height must be whole numbers from 1 to 8192.", APP, MB_OK | MB_ICONEXCLAMATION);
            return TRUE;
        }
        s->w = w;
        s->h = h;
        kit_dlg_end(d, IDOK);
        return TRUE;
    }
    return FALSE;
}

static BOOL ask_size(const char *title, int *w, int *h)
{
    sizectx s = { *w, *h };
    HWND d = kit_dlg_begin(mainw, title, 260, 110);
    kit_dlg_item(d, "Static", "&Width (pixels):", WS_VISIBLE, 12, 16, 100, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER, 115, 12, 60, 22, 101);
    kit_dlg_item(d, "Static", "&Height (pixels):", WS_VISIBLE, 12, 46, 100, 16, 0);
    kit_dlg_item(d, "Edit", "", WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER, 115, 42, 60, 22, 102);
    kit_dlg_item(d, "Button", "OK", WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 185, 10, 65, 23, IDOK);
    kit_dlg_item(d, "Button", "Cancel", WS_VISIBLE | WS_TABSTOP, 185, 38, 65, 23, IDCANCEL);
    kit_dlg_item(d, "Button", "&Default", WS_VISIBLE | WS_TABSTOP, 185, 66, 65, 23, 103);
    if (kit_dlg_run(d, size_proc, &s) != IDOK)
        return FALSE;
    *w = s.w;
    *h = s.h;
    return TRUE;
}

/* ------------------------------------------------------------------ canvas window */
static BOOL drawing;
static int drag_button;         /* 1 left, 2 right */
static POINT start_pt, last_pt;
static snap drag_base;          /* the picture before the current shape */
static enum { SEL_NONE, SEL_MAKE, SEL_MOVE } sel_mode;
static POINT move_off;

static void img_point(LPARAM l, POINT *p)
{
    int x = (short)LOWORD(l), y = (short)HIWORD(l);
    p->x = (x + sx - 4) >= 0 ? (x + sx - 4) / zoom : -1 - (-(x + sx - 4) - 1) / zoom;
    p->y = (y + sy - 4) >= 0 ? (y + sy - 4) / zoom : -1 - (-(y + sy - 4) - 1) / zoom;
}

static void show_pos(POINT p)
{
    char s[96];
    if (p.x >= 0 && p.y >= 0 && p.x < iw && p.y < ih)
        kit_fmt(s, sizeof s, "%d,%d   (%dx%d)", p.x, p.y, iw, ih);
    else
        kit_fmt(s, sizeof s, "(%dx%d)", iw, ih);
    set_status(s);
}

static void text_tool(POINT p, COLORREF c)
{
    char t[256] = "";
    if (!kit_input(mainw, "Text", "Type the text to put on the picture:", t, sizeof t) || !t[0])
        return;
    push_undo();
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = 16 + line_width * 4;
    lf.lfWeight = FW_NORMAL;
    lstrcpyA(lf.lfFaceName, "MS Sans Serif");
    HFONT f = CreateFontIndirectA(&lf);
    HGDIOBJ of = SelectObject(cdc, f ? f : kit_font);
    SetBkMode(cdc, TRANSPARENT);
    SetTextColor(cdc, c);
    TextOutA(cdc, p.x, p.y, t, lstrlenA(t));
    SelectObject(cdc, of);
    if (f)
        DeleteObject(f);
    GdiFlush();
    fix_alpha();
    dirty = TRUE;
    InvalidateRect(canvasw, NULL, FALSE);
}

static void airbrush_spray(POINT p, DWORD c)
{
    static DWORD seed = 12345;
    int r = air_size;
    for (int i = 0; i < r * 2; i++) {
        seed = seed * 1103515245u + 12345u;
        int dx = (int)((seed >> 8) % (2 * r + 1)) - r;
        seed = seed * 1103515245u + 12345u;
        int dy = (int)((seed >> 8) % (2 * r + 1)) - r;
        if (dx * dx + dy * dy > r * r)
            continue;
        int x = p.x + dx, y = p.y + dy;
        if (x >= 0 && y >= 0 && x < iw && y < ih)
            px[y * iw + x] = c;
    }
}

static void canvas_paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT cr;
    GetClientRect(h, &cr);
    HDC mdc = CreateCompatibleDC(dc);
    HBITMAP mb = CreateCompatibleBitmap(dc, cr.right > 0 ? cr.right : 1, cr.bottom > 0 ? cr.bottom : 1);
    HGDIOBJ ob = SelectObject(mdc, mb);
    FillRect(mdc, &cr, GetSysColorBrush(COLOR_APPWORKSPACE));
    int ox = 4 - sx, oy = 4 - sy;
    /* visible part of the picture only */
    int x0 = sx / zoom, y0 = sy / zoom;
    int x1 = (sx + cr.right) / zoom + 1, y1 = (sy + cr.bottom) / zoom + 1;
    if (x1 > iw) x1 = iw;
    if (y1 > ih) y1 = ih;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > x0 && y1 > y0) {
        if (zoom == 1)
            BitBlt(mdc, ox + x0, oy + y0, x1 - x0, y1 - y0, cdc, x0, y0, SRCCOPY);
        else
            StretchBlt(mdc, ox + x0 * zoom, oy + y0 * zoom, (x1 - x0) * zoom, (y1 - y0) * zoom, cdc, x0, y0, x1 - x0,
                       y1 - y0, SRCCOPY);
    }
    /* the floating selection */
    if (float_px) {
        BITMAPINFO bi;
        memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = float_w;
        bi.bmiHeader.biHeight = -float_h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        StretchDIBits(mdc, ox + sel.left * zoom, oy + sel.top * zoom, float_w * zoom, float_h * zoom, 0, 0, float_w,
                      float_h, float_px, &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    if (grid && zoom >= 4) {
        HPEN gp = CreatePen(PS_SOLID, 1, RGB(128, 128, 128));
        HGDIOBJ op = SelectObject(mdc, gp);
        for (int x = x0; x <= x1; x++) {
            MoveToEx(mdc, ox + x * zoom, oy + y0 * zoom, NULL);
            LineTo(mdc, ox + x * zoom, oy + y1 * zoom);
        }
        for (int y = y0; y <= y1; y++) {
            MoveToEx(mdc, ox + x0 * zoom, oy + y * zoom, NULL);
            LineTo(mdc, ox + x1 * zoom, oy + y * zoom);
        }
        SelectObject(mdc, op);
        DeleteObject(gp);
    }
    if (have_sel) {
        RECT r = sel;
        sel_norm(&r);
        RECT sr = { ox + r.left * zoom - 1, oy + r.top * zoom - 1, ox + r.right * zoom + 1, oy + r.bottom * zoom + 1 };
        DrawFocusRect(mdc, &sr);
    }
    BitBlt(dc, 0, 0, cr.right, cr.bottom, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, ob);
    DeleteObject(mb);
    DeleteDC(mdc);
    EndPaint(h, &ps);
}

static LRESULT CALLBACK canvas_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        canvas_paint(h);
        return 0;
    case WM_SIZE:
        update_scroll();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_HSCROLL:
    case WM_VSCROLL: {
        int bar = m == WM_HSCROLL ? SB_HORZ : SB_VERT;
        SCROLLINFO si;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_ALL;
        GetScrollInfo(h, bar, &si);
        int *pos = bar == SB_HORZ ? &sx : &sy;
        switch (LOWORD(w)) {
        case SB_LINEUP: *pos -= 16; break;
        case SB_LINEDOWN: *pos += 16; break;
        case SB_PAGEUP: *pos -= (int)si.nPage; break;
        case SB_PAGEDOWN: *pos += (int)si.nPage; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: *pos = si.nTrackPos; break;
        case SB_TOP: *pos = 0; break;
        case SB_BOTTOM: *pos = si.nMax; break;
        }
        update_scroll();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int d = (short)HIWORD(w) / WHEEL_DELTA;
        if (GetKeyState(VK_SHIFT) < 0)
            sx -= d * 48;
        else
            sy -= d * 48;
        update_scroll();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            SetCursor(LoadCursorA(NULL, tool == T_SELECT ? IDC_ARROW : tool == T_TEXT ? IDC_IBEAM : IDC_CROSS));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (drawing)
            return 0;
        SetFocus(h);
        POINT p;
        img_point(l, &p);
        drag_button = m == WM_LBUTTONDOWN ? 1 : 2;
        COLORREF c = drag_button == 1 ? fg : bg, c2 = drag_button == 1 ? bg : fg;
        start_pt = last_pt = p;
        switch (tool) {
        case T_SELECT: {
            RECT r = sel;
            sel_norm(&r);
            if (have_sel && p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) {
                if (!float_px) {
                    push_undo();
                    lift_selection(TRUE);
                }
                sel_mode = SEL_MOVE;
                move_off.x = p.x - sel.left;
                move_off.y = p.y - sel.top;
            } else {
                drop_selection();
                have_sel = TRUE;
                sel.left = sel.right = p.x;
                sel.top = sel.bottom = p.y;
                sel_mode = SEL_MAKE;
            }
            break;
        }
        case T_FILL:
            push_undo();
            flood(p.x, p.y, to_px(c));
            dirty = TRUE;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        case T_PICK:
            if (p.x >= 0 && p.y >= 0 && p.x < iw && p.y < ih) {
                if (drag_button == 1)
                    fg = from_px(px[p.y * iw + p.x]);
                else
                    bg = from_px(px[p.y * iw + p.x]);
                InvalidateRect(palw, NULL, FALSE);
            }
            tool = prev_tool;
            InvalidateRect(toolw, NULL, FALSE);
            return 0;
        case T_ZOOM: {
            int nz = drag_button == 1 ? (zoom < 8 ? zoom * 2 : 8) : (zoom > 1 ? zoom / 2 : 1);
            SendMessageA(mainw, WM_COMMAND, nz == 1 ? CM_ZOOM1 : nz == 2 ? CM_ZOOM2 : nz == 4 ? CM_ZOOM4 : CM_ZOOM8, 0);
            /* keep the clicked point in view */
            RECT cr;
            GetClientRect(h, &cr);
            sx = p.x * zoom - cr.right / 2;
            sy = p.y * zoom - cr.bottom / 2;
            update_scroll();
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        case T_TEXT:
            text_tool(p, c);
            return 0;
        default:
            drop_selection();
            push_undo();
            if (tool == T_LINE || tool == T_RECT || tool == T_ELLIPSE || tool == T_RRECT)
                snap_take(&drag_base);
            else if (tool == T_PENCIL)
                stroke(p.x, p.y, p.x, p.y, 1, to_px(c), FALSE);
            else if (tool == T_BRUSH)
                stroke(p.x, p.y, p.x, p.y, brush_size, to_px(c), TRUE);
            else if (tool == T_ERASER)
                stroke(p.x, p.y, p.x, p.y, eraser_size, to_px(bg), FALSE);
            else if (tool == T_AIR) {
                airbrush_spray(p, to_px(c));
                SetTimer(h, 1, 40, NULL);
            }
            dirty = TRUE;
            break;
        }
        (void)c2;
        drawing = TRUE;
        SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (drawing && tool == T_AIR) {
            airbrush_spray(last_pt, to_px(drag_button == 1 ? fg : bg));
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE: {
        POINT p;
        img_point(l, &p);
        show_pos(p);
        if (!drawing)
            return 0;
        COLORREF c = drag_button == 1 ? fg : bg, c2 = drag_button == 1 ? bg : fg;
        switch (tool) {
        case T_SELECT:
            if (sel_mode == SEL_MAKE) {
                sel.right = p.x + (p.x >= sel.left ? 1 : 0);
                sel.bottom = p.y + (p.y >= sel.top ? 1 : 0);
            } else if (sel_mode == SEL_MOVE) {
                int w = sel.right - sel.left, hh = sel.bottom - sel.top;
                sel.left = p.x - move_off.x;
                sel.top = p.y - move_off.y;
                sel.right = sel.left + w;
                sel.bottom = sel.top + hh;
                dirty = TRUE;
            }
            break;
        case T_PENCIL: stroke(last_pt.x, last_pt.y, p.x, p.y, 1, to_px(c), FALSE); break;
        case T_BRUSH: stroke(last_pt.x, last_pt.y, p.x, p.y, brush_size, to_px(c), TRUE); break;
        case T_ERASER: stroke(last_pt.x, last_pt.y, p.x, p.y, eraser_size, to_px(bg), FALSE); break;
        case T_AIR: airbrush_spray(p, to_px(c)); break;
        case T_LINE:
        case T_RECT:
        case T_ELLIPSE:
        case T_RRECT:
            if (drag_base.px) {
                memcpy(px, drag_base.px, (size_t)iw * ih * 4);
                int ex = p.x, ey = p.y;
                if (GetKeyState(VK_SHIFT) < 0 && tool != T_LINE) {
                    /* square / circle */
                    int dx = ex - start_pt.x, dy = ey - start_pt.y;
                    int s = (dx < 0 ? -dx : dx) < (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
                    ex = start_pt.x + (dx < 0 ? -s : s);
                    ey = start_pt.y + (dy < 0 ? -s : s);
                }
                shape(tool, start_pt.x, start_pt.y, ex, ey, c, c2);
                fix_alpha();
            }
            break;
        }
        last_pt = p;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (!drawing)
            return 0;
        drawing = FALSE;
        ReleaseCapture();
        KillTimer(h, 1);
        if (tool == T_SELECT) {
            if (sel_mode == SEL_MAKE) {
                sel_norm(&sel);
                if (sel.right - sel.left < 1 || sel.bottom - sel.top < 1)
                    have_sel = FALSE;
            }
            sel_mode = SEL_NONE;
        }
        if (drag_base.px)
            snap_free(&drag_base);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CAPTURECHANGED:
        if (drawing) {
            drawing = FALSE;
            KillTimer(h, 1);
            if (drag_base.px)
                snap_free(&drag_base);
        }
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            if (drawing && drag_base.px) {
                memcpy(px, drag_base.px, (size_t)iw * ih * 4);
                drawing = FALSE;
                ReleaseCapture();
                snap_free(&drag_base);
            }
            drop_selection();
        } else if (w == VK_DELETE && have_sel)
            SendMessageA(mainw, WM_COMMAND, CM_CLEARSEL, 0);
        else if (have_sel && (w == VK_LEFT || w == VK_RIGHT || w == VK_UP || w == VK_DOWN)) {
            if (!float_px) {
                push_undo();
                lift_selection(TRUE);
            }
            int dx = w == VK_LEFT ? -1 : w == VK_RIGHT ? 1 : 0, dy = w == VK_UP ? -1 : w == VK_DOWN ? 1 : 0;
            OffsetRect(&sel, dx, dy);
            dirty = TRUE;
        } else if (w == VK_PRIOR || w == VK_NEXT) {
            RECT cr;
            GetClientRect(h, &cr);
            sy += (w == VK_NEXT ? 1 : -1) * cr.bottom;
            update_scroll();
        } else if (w == VK_HOME) {
            sx = sy = 0;
            update_scroll();
        }
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

/* ------------------------------------------------------------------ tool box */
#define TB_W 56
#define TCELL 25
static const struct {
    int t;
} tool_order[T_COUNT] = { { T_SELECT }, { T_ERASER }, { T_FILL }, { T_PICK }, { T_ZOOM }, { T_PENCIL }, { T_BRUSH },
                          { T_AIR }, { T_TEXT }, { T_LINE }, { T_RECT }, { T_ELLIPSE }, { T_RRECT } };

static void draw_tool_glyph(HDC dc, int t, RECT r)
{
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    HPEN p = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    HGDIOBJ op = SelectObject(dc, p), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    switch (t) {
    case T_SELECT: {
        HPEN d = CreatePen(PS_DOT, 1, RGB(0, 0, 0));
        SelectObject(dc, d);
        Rectangle(dc, cx - 7, cy - 6, cx + 7, cy + 6);
        SelectObject(dc, p);
        DeleteObject(d);
        break;
    }
    case T_ERASER: {
        RECT e = { cx - 6, cy - 4, cx + 6, cy + 5 };
        FillRect(dc, &e, GetStockObject(WHITE_BRUSH));
        FrameRect(dc, &e, GetStockObject(BLACK_BRUSH));
        RECT e2 = { cx - 6, cy - 4, cx - 1, cy + 5 };
        kit_fill(dc, &e2, RGB(255, 128, 128));
        break;
    }
    case T_FILL: {
        POINT b[4] = { { cx - 6, cy }, { cx, cy - 6 }, { cx + 6, cy }, { cx, cy + 6 } };
        HBRUSH br = CreateSolidBrush(RGB(160, 160, 160));
        SelectObject(dc, br);
        Polygon(dc, b, 4);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        DeleteObject(br);
        RECT drip = { cx + 5, cy, cx + 8, cy + 7 };
        kit_fill(dc, &drip, RGB(0, 0, 255));
        break;
    }
    case T_PICK:
        MoveToEx(dc, cx - 6, cy + 6, NULL);
        LineTo(dc, cx + 3, cy - 3);
        Ellipse(dc, cx + 1, cy - 7, cx + 8, cy);
        break;
    case T_ZOOM:
        Ellipse(dc, cx - 7, cy - 7, cx + 3, cy + 3);
        MoveToEx(dc, cx + 2, cy + 2, NULL);
        LineTo(dc, cx + 7, cy + 7);
        MoveToEx(dc, cx + 3, cy + 2, NULL);
        LineTo(dc, cx + 7, cy + 6);
        break;
    case T_PENCIL:
        MoveToEx(dc, cx - 6, cy + 6, NULL);
        LineTo(dc, cx + 5, cy - 5);
        MoveToEx(dc, cx - 5, cy + 6, NULL);
        LineTo(dc, cx + 6, cy - 5);
        SetPixel(dc, cx - 7, cy + 7, RGB(0, 0, 0));
        break;
    case T_BRUSH: {
        MoveToEx(dc, cx + 6, cy - 6, NULL);
        LineTo(dc, cx - 1, cy + 1);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 0));
        SelectObject(dc, br);
        Ellipse(dc, cx - 6, cy, cx + 1, cy + 7);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        DeleteObject(br);
        break;
    }
    case T_AIR: {
        RECT can = { cx - 3, cy - 2, cx + 3, cy + 8 };
        FillRect(dc, &can, GetStockObject(GRAY_BRUSH));
        for (int i = 0; i < 9; i++)
            SetPixel(dc, cx - 7 + (i * 5) % 8, cy - 7 + (i * 3) % 5, RGB(0, 0, 0));
        break;
    }
    case T_TEXT: {
        HGDIOBJ of = SelectObject(dc, kit_font_bold);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0, 0, 0));
        DrawTextA(dc, "A", 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, of);
        break;
    }
    case T_LINE:
        MoveToEx(dc, cx - 7, cy + 6, NULL);
        LineTo(dc, cx + 7, cy - 6);
        break;
    case T_RECT: Rectangle(dc, cx - 7, cy - 5, cx + 7, cy + 5); break;
    case T_ELLIPSE: Ellipse(dc, cx - 7, cy - 5, cx + 7, cy + 5); break;
    case T_RRECT: RoundRect(dc, cx - 7, cy - 5, cx + 7, cy + 5, 6, 6); break;
    }
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(p);
}

static int option_count(void)
{
    switch (tool) {
    case T_BRUSH: return 4;
    case T_ERASER: return 4;
    case T_AIR: return 3;
    case T_LINE: return 5;
    case T_RECT: case T_ELLIPSE: case T_RRECT: return 3;
    case T_ZOOM: return 4;
    default: return 0;
    }
}

static const int brush_sizes[4] = { 1, 3, 5, 8 }, eraser_sizes[4] = { 4, 6, 8, 12 }, air_sizes[3] = { 4, 8, 12 };

static void tool_paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT r;
    GetClientRect(h, &r);
    FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
    for (int i = 0; i < T_COUNT; i++) {
        int t = tool_order[i].t;
        RECT c = { 3 + (i % 2) * TCELL, 3 + (i / 2) * TCELL, 3 + (i % 2) * TCELL + TCELL, 3 + (i / 2) * TCELL + TCELL };
        if (t == tool) {
            FillRect(dc, &c, GetSysColorBrush(COLOR_3DHILIGHT));
            DrawEdge(dc, &c, EDGE_SUNKEN, BF_RECT);
        } else
            DrawEdge(dc, &c, EDGE_RAISED, BF_RECT);
        draw_tool_glyph(dc, t, c);
    }
    /* option box */
    int oy = 3 + ((T_COUNT + 1) / 2) * TCELL + 6;
    RECT ob = { 4, oy, 4 + 2 * TCELL - 2, oy + 70 };
    DrawEdge(dc, &ob, EDGE_SUNKEN, BF_RECT);
    int n = option_count();
    for (int k = 0; k < n; k++) {
        RECT o = { ob.left + 3, ob.top + 3 + k * 13, ob.right - 3, ob.top + 3 + k * 13 + 12 };
        BOOL cur = FALSE;
        switch (tool) {
        case T_BRUSH: cur = brush_size == brush_sizes[k]; break;
        case T_ERASER: cur = eraser_size == eraser_sizes[k]; break;
        case T_AIR: cur = air_size == air_sizes[k]; break;
        case T_LINE: cur = line_width == k + 1; break;
        case T_ZOOM: cur = zoom == (1 << k); break;
        default: cur = shape_fill == k; break;
        }
        if (cur)
            FillRect(dc, &o, GetSysColorBrush(COLOR_HIGHLIGHT));
        COLORREF ink = cur ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(0, 0, 0);
        int cy = (o.top + o.bottom) / 2, cx = (o.left + o.right) / 2;
        HBRUSH ib = CreateSolidBrush(ink);
        if (tool == T_BRUSH || tool == T_ERASER || tool == T_AIR) {
            int s = tool == T_BRUSH ? brush_sizes[k] : tool == T_ERASER ? eraser_sizes[k] / 2 : air_sizes[k] / 2;
            RECT d = { cx - s / 2, cy - s / 2, cx - s / 2 + (s > 1 ? s : 1), cy - s / 2 + (s > 1 ? s : 1) };
            FillRect(dc, &d, ib);
        } else if (tool == T_LINE) {
            RECT d = { o.left + 3, cy - k / 2, o.right - 3, cy - k / 2 + k + 1 };
            FillRect(dc, &d, ib);
        } else if (tool == T_ZOOM) {
            char t[8];
            kit_fmt(t, sizeof t, "%dx", 1 << k);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, ink);
            HGDIOBJ of = SelectObject(dc, kit_font);
            DrawTextA(dc, t, -1, &o, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, of);
        } else {
            RECT d = { o.left + 6, o.top + 2, o.right - 6, o.bottom - 2 };
            if (k >= 1) {
                RECT in = { d.left + 1, d.top + 1, d.right - 1, d.bottom - 1 };
                kit_fill(dc, &in, RGB(128, 128, 128));
            }
            if (k <= 1)
                FrameRect(dc, &d, ib);
        }
        DeleteObject(ib);
    }
    EndPaint(h, &ps);
}

static LRESULT CALLBACK tool_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_PAINT:
        tool_paint(h);
        return 0;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(l), y = (short)HIWORD(l);
        int col = (x - 3) / TCELL, row = (y - 3) / TCELL;
        int i = row * 2 + col;
        if (x >= 3 && col < 2 && i >= 0 && i < T_COUNT && y >= 3) {
            int t = tool_order[i].t;
            if (t != T_SELECT)
                drop_selection();
            if (t == T_PICK && tool != T_PICK)
                prev_tool = tool;
            tool = t;
            char s[64];
            kit_fmt(s, sizeof s, "%s", tool_names[t]);
            set_status(s);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        int oy = 3 + ((T_COUNT + 1) / 2) * TCELL + 6;
        int k = (y - oy - 3) / 13;
        if (y > oy && k >= 0 && k < option_count()) {
            switch (tool) {
            case T_BRUSH: brush_size = brush_sizes[k]; break;
            case T_ERASER: eraser_size = eraser_sizes[k]; break;
            case T_AIR: air_size = air_sizes[k]; break;
            case T_LINE: line_width = k + 1; break;
            case T_ZOOM: SendMessageA(mainw, WM_COMMAND, CM_ZOOM1 + k, 0); break;
            default: shape_fill = k; break;
            }
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

/* ------------------------------------------------------------------ palette */
#define PAL_H 46
#define PCELL 16

static void pal_paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT r;
    GetClientRect(h, &r);
    FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
    /* current colours: background square behind the foreground one */
    RECT well = { 4, 6, 36, 38 };
    DrawEdge(dc, &well, EDGE_SUNKEN, BF_RECT);
    RECT bgr = { 16, 18, 30, 32 }, fgr = { 9, 11, 23, 25 };
    kit_fill(dc, &bgr, bg);
    DrawEdge(dc, &bgr, BDR_RAISEDINNER, BF_RECT);
    kit_fill(dc, &fgr, fg);
    DrawEdge(dc, &fgr, BDR_RAISEDINNER, BF_RECT);
    for (int i = 0; i < 28; i++) {
        RECT c = { 42 + (i % 14) * PCELL, 6 + (i / 14) * PCELL, 42 + (i % 14) * PCELL + PCELL, 6 + (i / 14) * PCELL + PCELL };
        DrawEdge(dc, &c, EDGE_SUNKEN, BF_RECT);
        RECT in = { c.left + 2, c.top + 2, c.right - 2, c.bottom - 2 };
        kit_fill(dc, &in, palette[i]);
    }
    HGDIOBJ of = SelectObject(dc, kit_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    RECT st = { 42 + 14 * PCELL + 12, 6, r.right - 4, 38 };
    DrawTextA(dc, status, -1, &st, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    EndPaint(h, &ps);
}

static void set_status(const char *s)
{
    if (!lstrcmpA(s, status))
        return;
    lstrcpynA(status, s, sizeof status);
    if (palw)
        InvalidateRect(palw, NULL, FALSE);
}

static int pal_hit(LPARAM l)
{
    int x = (short)LOWORD(l) - 42, y = (short)HIWORD(l) - 6;
    if (x < 0 || y < 0 || x >= 14 * PCELL || y >= 2 * PCELL)
        return -1;
    return (y / PCELL) * 14 + x / PCELL;
}

static void edit_color(int i)
{
    char b[32];
    kit_fmt(b, sizeof b, "%d, %d, %d", GetRValue(palette[i]), GetGValue(palette[i]), GetBValue(palette[i]));
    if (!kit_input(mainw, "Edit Colors", "Red, green, blue (0-255 each):", b, sizeof b))
        return;
    int v[3] = { 0, 0, 0 }, k = 0;
    for (char *p = b; *p && k < 3; p++) {
        if (*p >= '0' && *p <= '9') {
            int n = 0;
            while (*p >= '0' && *p <= '9')
                n = n * 10 + (*p++ - '0');
            v[k++] = n > 255 ? 255 : n;
            if (!*p)
                break;
        }
    }
    if (k != 3) {
        kit_msgbox(mainw, "Type three numbers separated by commas, for example 255, 128, 0.", APP, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    palette[i] = RGB(v[0], v[1], v[2]);
    fg = palette[i];
    InvalidateRect(palw, NULL, FALSE);
}

static LRESULT CALLBACK pal_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_PAINT:
        pal_paint(h);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        int i = pal_hit(l);
        if (i >= 0) {
            if (m == WM_LBUTTONDOWN)
                fg = palette[i];
            else
                bg = palette[i];
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int i = pal_hit(l);
        if (i >= 0)
            edit_color(i);
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

/* ------------------------------------------------------------------ main window */
static void layout(void)
{
    RECT r;
    kit_client_rect(mainw, &r);
    MoveWindow(toolw, 0, r.top, TB_W, r.bottom - r.top - PAL_H, TRUE);
    MoveWindow(canvasw, TB_W, r.top, r.right - TB_W, r.bottom - r.top - PAL_H, TRUE);
    MoveWindow(palw, 0, r.bottom - PAL_H, r.right, PAL_H, TRUE);
}

static void set_zoom(int z)
{
    RECT cr;
    GetClientRect(canvasw, &cr);
    /* keep the centre of the view where it was */
    int cx = (sx + cr.right / 2) / zoom, cy = (sy + cr.bottom / 2) / zoom;
    zoom = z;
    sx = cx * zoom - cr.right / 2;
    sy = cy * zoom - cr.bottom / 2;
    update_scroll();
    InvalidateRect(canvasw, NULL, TRUE);
    InvalidateRect(toolw, NULL, FALSE);
}

static void update_menus(void)
{
    kit_menu_enable(menubar, CM_UNDO, nundo > 0);
    kit_menu_enable(menubar, CM_REDO, nredo > 0);
    kit_menu_enable(menubar, CM_CUT, have_sel);
    kit_menu_enable(menubar, CM_COPY, have_sel);
    kit_menu_enable(menubar, CM_CLEARSEL, have_sel);
    kit_menu_enable(menubar, CM_PASTE, IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP));
    kit_menu_check(menubar, CM_ZOOM1, zoom == 1);
    kit_menu_check(menubar, CM_ZOOM2, zoom == 2);
    kit_menu_check(menubar, CM_ZOOM4, zoom == 4);
    kit_menu_check(menubar, CM_ZOOM8, zoom == 8);
    kit_menu_check(menubar, CM_GRID, grid);
}

static void command(int id)
{
    switch (id) {
    case CM_NEW: {
        if (!confirm_discard())
            break;
        int w = iw, h = ih;
        if (!ask_size("New Picture", &w, &h))
            break;
        drop_selection();
        clear_history();
        if (!make_picture(w, h))
            break;
        DWORD b = to_px(RGB(255, 255, 255));
        for (int i = 0; i < w * h; i++)
            px[i] = b;
        path[0] = 0;
        dirty = FALSE;
        sx = sy = 0;
        update_title();
        update_scroll();
        InvalidateRect(canvasw, NULL, TRUE);
        break;
    }
    case CM_OPEN: {
        if (!confirm_discard())
            break;
        char p[MAX_PATH];
        lstrcpynA(p, path[0] ? path : "C:\\", sizeof p);
        if (kit_file_dialog(mainw, FALSE, "Open", open_filter, NULL, p, sizeof p))
            load(p);
        break;
    }
    case CM_SAVE: save(); break;
    case CM_SAVEAS: save_as(); break;
    case CM_EXIT: SendMessageA(mainw, WM_CLOSE, 0, 0); break;
    case CM_UNDO: drop_selection(); do_undo(FALSE); break;
    case CM_REDO: drop_selection(); do_undo(TRUE); break;
    case CM_COPY: clip_copy(); break;
    case CM_CUT:
    case CM_CLEARSEL:
        if (!have_sel)
            break;
        if (id == CM_CUT)
            clip_copy();
        if (float_px) {
            kit_free(float_px);
            float_px = NULL;
        } else {
            push_undo();
            lift_selection(TRUE);
            kit_free(float_px);
            float_px = NULL;
        }
        have_sel = FALSE;
        dirty = TRUE;
        InvalidateRect(canvasw, NULL, FALSE);
        break;
    case CM_PASTE: clip_paste(); break;
    case CM_SELALL:
        drop_selection();
        tool = T_SELECT;
        have_sel = TRUE;
        SetRect(&sel, 0, 0, iw, ih);
        InvalidateRect(toolw, NULL, FALSE);
        InvalidateRect(canvasw, NULL, FALSE);
        break;
    case CM_ZOOM1: set_zoom(1); break;
    case CM_ZOOM2: set_zoom(2); break;
    case CM_ZOOM4: set_zoom(4); break;
    case CM_ZOOM8: set_zoom(8); break;
    case CM_GRID:
        grid = !grid;
        InvalidateRect(canvasw, NULL, FALSE);
        break;
    case CM_FLIPH: case CM_FLIPV: case CM_ROT90: case CM_ROT180: case CM_ROT270: case CM_INVERT:
        transform(id);
        break;
    case CM_ATTRIB: {
        int w = iw, h = ih;
        if (ask_size("Attributes", &w, &h) && (w != iw || h != ih)) {
            drop_selection();
            push_undo();
            resize_picture(w, h, NULL, 0, 0, TRUE);
            dirty = TRUE;
        }
        break;
    }
    case CM_CLEARIMG: {
        drop_selection();
        push_undo();
        DWORD b = to_px(bg);
        for (int i = 0; i < iw * ih; i++)
            px[i] = b;
        dirty = TRUE;
        InvalidateRect(canvasw, NULL, FALSE);
        break;
    }
    case CM_EDITCOLOR: {
        for (int i = 0; i < 28; i++)
            if (palette[i] == fg) {
                edit_color(i);
                return;
            }
        edit_color(0);
        break;
    }
    case CM_ABOUT:
        kit_msgbox(mainw, "Doodle\nThe Infinity 95 paint program.\n\nLeft button paints with the foreground colour, "
                          "right button with the background colour.", "About Doodle", MB_OK | MB_ICONINFORMATION);
        break;
    }
}

static void build_menus(void)
{
    menubar = kit_menu_bar();
    HMENU f = kit_menu_popup(), e = kit_menu_popup(), v = kit_menu_popup(), zm = kit_menu_popup(),
          im = kit_menu_popup(), o = kit_menu_popup(), h = kit_menu_popup();
    kit_menu_add(f, CM_NEW, "&New...\tCtrl+N");
    kit_menu_add(f, CM_OPEN, "&Open...\tCtrl+O");
    kit_menu_add(f, CM_SAVE, "&Save\tCtrl+S");
    kit_menu_add(f, CM_SAVEAS, "Save &As...");
    kit_menu_sep(f);
    kit_menu_add(f, CM_EXIT, "E&xit");
    kit_menu_add(e, CM_UNDO, "&Undo\tCtrl+Z");
    kit_menu_add(e, CM_REDO, "&Repeat\tCtrl+Y");
    kit_menu_sep(e);
    kit_menu_add(e, CM_CUT, "Cu&t\tCtrl+X");
    kit_menu_add(e, CM_COPY, "&Copy\tCtrl+C");
    kit_menu_add(e, CM_PASTE, "&Paste\tCtrl+V");
    kit_menu_add(e, CM_CLEARSEL, "C&lear Selection\tDel");
    kit_menu_add(e, CM_SELALL, "Select &All\tCtrl+A");
    kit_menu_add(zm, CM_ZOOM1, "&Normal Size\tCtrl+1");
    kit_menu_add(zm, CM_ZOOM2, "&2x\tCtrl+2");
    kit_menu_add(zm, CM_ZOOM4, "&4x\tCtrl+4");
    kit_menu_add(zm, CM_ZOOM8, "&8x\tCtrl+8");
    kit_menu_sep(zm);
    kit_menu_add(zm, CM_GRID, "Show &Grid\tCtrl+G");
    kit_menu_sub(v, zm, "&Zoom");
    kit_menu_add(im, CM_FLIPH, "Flip &Horizontal");
    kit_menu_add(im, CM_FLIPV, "Flip &Vertical");
    kit_menu_add(im, CM_ROT90, "Rotate &90 Degrees");
    kit_menu_add(im, CM_ROT180, "Rotate &180 Degrees");
    kit_menu_add(im, CM_ROT270, "Rotate &270 Degrees");
    kit_menu_sep(im);
    kit_menu_add(im, CM_INVERT, "&Invert Colors\tCtrl+I");
    kit_menu_add(im, CM_ATTRIB, "&Attributes...\tCtrl+E");
    kit_menu_add(im, CM_CLEARIMG, "&Clear Image\tCtrl+Shift+N");
    kit_menu_add(o, CM_EDITCOLOR, "&Edit Colors...");
    kit_menu_add(h, CM_ABOUT, "&About Doodle");
    kit_menu_sub(menubar, f, "&File");
    kit_menu_sub(menubar, e, "&Edit");
    kit_menu_sub(menubar, v, "&View");
    kit_menu_sub(menubar, im, "&Image");
    kit_menu_sub(menubar, o, "&Options");
    kit_menu_sub(menubar, h, "&Help");
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        if (canvasw)
            layout();
        return 0;
    case WM_SETFOCUS:
        if (canvasw)
            SetFocus(canvasw);
        return 0;
    case WM_INITMENUPOPUP:
        update_menus();
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) >= CM_NEW)
            command(LOWORD(w));
        return 0;
    case WM_CLOSE:
        if (confirm_discard())
            DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static const kit_accel accels[] = {
    { 1, 0, 0, 'N', CM_NEW }, { 1, 0, 0, 'O', CM_OPEN }, { 1, 0, 0, 'S', CM_SAVE }, { 1, 0, 0, 'Z', CM_UNDO },
    { 1, 0, 0, 'Y', CM_REDO }, { 1, 0, 0, 'X', CM_CUT }, { 1, 0, 0, 'C', CM_COPY }, { 1, 0, 0, 'V', CM_PASTE },
    { 1, 0, 0, 'A', CM_SELALL }, { 1, 0, 0, '1', CM_ZOOM1 }, { 1, 0, 0, '2', CM_ZOOM2 }, { 1, 0, 0, '4', CM_ZOOM4 },
    { 1, 0, 0, '8', CM_ZOOM8 }, { 1, 0, 0, 'G', CM_GRID }, { 1, 0, 0, 'I', CM_INVERT }, { 1, 0, 0, 'E', CM_ATTRIB },
    { 1, 1, 0, 'N', CM_CLEARIMG },
};

static void reg(const char *name, WNDPROC p, HBRUSH bgb, UINT style)
{
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = style;
    wc.lpfnWndProc = p;
    wc.hInstance = kit_inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = bgb;
    wc.lpszClassName = name;
    wc.hIcon = LoadIconA(kit_inst, MAKEINTRESOURCEA(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconA(NULL, IDI_APPLICATION);
    RegisterClassA(&wc);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    kit_init(inst);
    memcpy(palette, palette_default, sizeof palette);
    reg("DoodleMain", main_proc, (HBRUSH)(COLOR_BTNFACE + 1), 0);
    reg("DoodleCanvas", canvas_proc, NULL, CS_DBLCLKS);
    reg("DoodleTools", tool_proc, (HBRUSH)(COLOR_BTNFACE + 1), 0);
    reg("DoodlePalette", pal_proc, (HBRUSH)(COLOR_BTNFACE + 1), CS_DBLCLKS);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = 700 < sw ? 700 : sw, hh = 520 < sh ? 520 : sh;
    mainw = CreateWindowExA(0, "DoodleMain", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, (sw - w) / 2 > 0 ? (sw - w) / 3 : 0,
                            (sh - hh) / 4, w, hh, NULL, NULL, inst, NULL);
    if (!mainw)
        return 1;
    toolw = CreateWindowExA(0, "DoodleTools", "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, mainw, (HMENU)ID_TOOLS, inst, NULL);
    canvasw = CreateWindowExA(WS_EX_CLIENTEDGE, "DoodleCanvas", "", WS_CHILD | WS_VISIBLE | WS_HSCROLL | WS_VSCROLL | WS_TABSTOP,
                              0, 0, 10, 10, mainw, (HMENU)ID_CANVAS, inst, NULL);
    palw = CreateWindowExA(0, "DoodlePalette", "", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, mainw, (HMENU)ID_PALETTE, inst, NULL);
    build_menus();
    kit_menu_set(mainw, menubar);
    if (!make_picture(400, 300))
        return 1;
    DWORD white = to_px(RGB(255, 255, 255));
    for (int i = 0; i < iw * ih; i++)
        px[i] = white;
    layout();
    update_title();
    kit_fmt(status, sizeof status, "For Help, click About Doodle on the Help menu.");
    ShowWindow(mainw, show);
    UpdateWindow(mainw);
    char p[MAX_PATH];
    const char *c = cmd;
    while (*c == ' ')
        c++;
    int k = 0;
    if (*c == '"') {
        c++;
        while (*c && *c != '"' && k < MAX_PATH - 1)
            p[k++] = *c++;
    } else
        while (*c && k < MAX_PATH - 1)
            p[k++] = *c++;
    p[k] = 0;
    while (k && p[k - 1] == ' ')
        p[--k] = 0;
    if (p[0])
        load(p);
    SetFocus(canvasw);
    return kit_run(mainw, accels, KIT_ARRAY(accels));
}
