/* The virtual display: SCREEN modes, text cells, graphics pages, palettes,
 * text output with scrolling, the font at 8/14/16 lines and rendering to
 * 32-bit pixels for the front-ends. */
#include "qb.h"

/* ------------------------------------------------------------------ font */
static uint8_t font14[256 * 14], font16[256 * 16], font8b[256 * 8];
static int font_ready;

/* box drawing: code -> up, down, left, right (0 none, 1 single, 2 double) */
static const uint8_t boxes[][5] = {
    { 179, 1, 1, 0, 0 }, { 180, 1, 1, 1, 0 }, { 181, 1, 1, 2, 0 }, { 182, 2, 2, 1, 0 }, { 183, 0, 2, 1, 0 },
    { 184, 0, 1, 2, 0 }, { 185, 2, 2, 2, 0 }, { 186, 2, 2, 0, 0 }, { 187, 0, 2, 2, 0 }, { 188, 2, 0, 2, 0 },
    { 189, 2, 0, 1, 0 }, { 190, 1, 0, 2, 0 }, { 191, 0, 1, 1, 0 }, { 192, 1, 0, 0, 1 }, { 193, 1, 0, 1, 1 },
    { 194, 0, 1, 1, 1 }, { 195, 1, 1, 0, 1 }, { 196, 0, 0, 1, 1 }, { 197, 1, 1, 1, 1 }, { 198, 1, 1, 0, 2 },
    { 199, 2, 2, 0, 1 }, { 200, 2, 0, 0, 2 }, { 201, 0, 2, 0, 2 }, { 202, 2, 0, 2, 2 }, { 203, 0, 2, 2, 2 },
    { 204, 2, 2, 0, 2 }, { 205, 0, 0, 2, 2 }, { 206, 2, 2, 2, 2 }, { 207, 1, 0, 2, 2 }, { 208, 2, 0, 1, 1 },
    { 209, 0, 1, 2, 2 }, { 210, 0, 2, 1, 1 }, { 211, 2, 0, 0, 1 }, { 212, 1, 0, 0, 2 }, { 213, 0, 1, 0, 2 },
    { 214, 0, 2, 0, 1 }, { 215, 2, 2, 1, 1 }, { 216, 1, 1, 2, 2 }, { 217, 1, 0, 1, 0 }, { 218, 0, 1, 0, 1 },
};

static void setpx(uint8_t *g, int x, int y, int h, int on)
{
    if (x < 0 || x > 7 || y < 0 || y >= h)
        return;
    if (on)
        g[y] |= (uint8_t)(0x80 >> x);
    else
        g[y] &= (uint8_t)~(0x80 >> x);
}

static void fillr(uint8_t *g, int x0, int x1, int y0, int y1, int h, int on)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            setpx(g, x, y, h, on);
}

static void make_box(uint8_t *g, int h, int u, int d, int l, int r)
{
    int cy = h / 2;
    int vs = u > d ? u : d, hs = l > r ? l : r;
    int jx0 = vs == 2 ? 2 : 3, jx1 = vs == 2 ? 5 : 4;
    int jy0 = hs == 2 ? cy - 1 : cy, jy1 = hs == 2 ? cy + 1 : cy;
    memset(g, 0, h);
    /* bands */
    if (u)
        fillr(g, u == 2 ? 2 : 3, u == 2 ? 5 : 4, 0, jy1, h, 1);
    if (d)
        fillr(g, d == 2 ? 2 : 3, d == 2 ? 5 : 4, jy0, h - 1, h, 1);
    if (l)
        fillr(g, 0, jx1, l == 2 ? cy - 1 : cy, l == 2 ? cy + 1 : cy, h, 1);
    if (r)
        fillr(g, jx0, 7, r == 2 ? cy - 1 : cy, r == 2 ? cy + 1 : cy, h, 1);
    /* hollow out the double lines */
    if (u == 2)
        fillr(g, 3, 4, 0, hs == 2 ? cy : hs == 1 ? cy - 1 : (d == 2 ? h - 1 : cy), h, 0);
    if (d == 2)
        fillr(g, 3, 4, hs == 2 ? cy : hs == 1 ? cy + 1 : (u == 2 ? 0 : cy), h - 1, h, 0);
    if (l == 2)
        fillr(g, 0, vs == 2 ? 4 : vs == 1 ? 2 : (r == 2 ? 7 : 4), cy, cy, h, 0);
    if (r == 2)
        fillr(g, vs == 2 ? 3 : vs == 1 ? 5 : (l == 2 ? 0 : 3), 7, cy, cy, h, 0);
}

static void make_special(uint8_t *font, int h)
{
    for (unsigned i = 0; i < sizeof boxes / sizeof boxes[0]; i++)
        make_box(font + boxes[i][0] * h, h, boxes[i][1], boxes[i][2], boxes[i][3], boxes[i][4]);
    for (int y = 0; y < h; y++) {
        font[176 * h + y] = (y & 1) ? 0x22 : 0x88;
        font[177 * h + y] = (y & 1) ? 0x55 : 0xAA;
        font[178 * h + y] = (y & 1) ? 0xDD : 0x77;
        font[219 * h + y] = 0xFF;
        font[220 * h + y] = y >= h / 2 ? 0xFF : 0;
        font[221 * h + y] = 0xF0;
        font[222 * h + y] = 0x0F;
        font[223 * h + y] = y < h / 2 ? 0xFF : 0;
    }
}

static void font_setup(void)
{
    memcpy(font8b, qb_font8, 2048);
    for (int c = 0; c < 256; c++) {
        for (int y = 0; y < 16; y++)
            font16[c * 16 + y] = qb_font8[c * 8 + y / 2];
        for (int y = 0; y < 14; y++)
            font14[c * 14 + y] = qb_font8[c * 8 + (y * 8 + 4) / 14];
    }
    make_special(font8b, 8);
    make_special(font14, 14);
    make_special(font16, 16);
    font_ready = 1;
}

const uint8_t *qb_font(int height)
{
    if (!font_ready)
        font_setup();
    return height >= 16 ? font16 : height >= 14 ? font14 : font8b;
}

/* -------------------------------------------------------------- palettes */
static const uint8_t ega_default[16] = { 0, 1, 2, 3, 4, 5, 20, 7, 56, 57, 58, 59, 60, 61, 62, 63 };

uint32_t scr_ega_rgb(int v)
{
    int r = ((v & 4) ? 0xAA : 0) + ((v & 32) ? 0x55 : 0);
    int g = ((v & 2) ? 0xAA : 0) + ((v & 16) ? 0x55 : 0);
    int b = ((v & 1) ? 0xAA : 0) + ((v & 8) ? 0x55 : 0);
    return (uint32_t)(r << 16 | g << 8 | b);
}

static int c6to8(int v) { v &= 63; return (v << 2) | (v >> 4); }

uint32_t scr_vga_rgb(int32_t v)
{
    int r = v & 63, g = (v >> 8) & 63, b = (v >> 16) & 63;
    return (uint32_t)(c6to8(r) << 16 | c6to8(g) << 8 | c6to8(b));
}

static int32_t vga_val(int r, int g, int b) { return (int32_t)(b << 16 | g << 8 | r); }

/* the standard 256-colour table: EGA colours, a grey ramp, then three
 * intensity bands of 24 hues at three saturations */
static int32_t vga_default(int i)
{
    static const uint8_t ega6[16][3] = {
        { 0, 0, 0 }, { 0, 0, 42 }, { 0, 42, 0 }, { 0, 42, 42 }, { 42, 0, 0 }, { 42, 0, 42 }, { 42, 21, 0 },
        { 42, 42, 42 }, { 21, 21, 21 }, { 21, 21, 63 }, { 21, 63, 21 }, { 21, 63, 63 }, { 63, 21, 21 },
        { 63, 21, 63 }, { 63, 63, 21 }, { 63, 63, 63 },
    };
    static const uint8_t grey[16] = { 0, 5, 8, 11, 14, 17, 20, 24, 28, 32, 36, 40, 45, 50, 56, 63 };
    static const uint8_t lv[3][3][5] = {
        { { 0, 16, 31, 47, 63 }, { 31, 39, 47, 55, 63 }, { 45, 49, 54, 58, 63 } },
        { { 0, 7, 14, 21, 28 }, { 14, 17, 21, 24, 28 }, { 20, 22, 24, 26, 28 } },
        { { 0, 4, 8, 12, 16 }, { 8, 10, 12, 14, 16 }, { 11, 12, 13, 15, 16 } },
    };
    if (i < 16)
        return vga_val(ega6[i][0], ega6[i][1], ega6[i][2]);
    if (i < 32)
        return vga_val(grey[i - 16], grey[i - 16], grey[i - 16]);
    if (i >= 248)
        return 0;
    int k = i - 32;
    int band = k / 72, sat = (k % 72) / 24, hue = k % 24;
    const uint8_t *v = lv[band][sat];
    int r, g, b;
    if (hue < 5) { r = hue; g = 0; b = 4; }
    else if (hue < 9) { r = 4; g = 0; b = 8 - hue; }
    else if (hue < 13) { r = 4; g = hue - 8; b = 0; }
    else if (hue < 17) { r = 16 - hue; g = 4; b = 0; }
    else if (hue < 21) { r = 0; g = 4; b = hue - 16; }
    else { r = 0; g = 24 - hue; b = 4; }
    return vga_val(v[r], v[g], v[b]);
}

void scr_set_palette(Screen *s, int attr, int32_t color)
{
    if (attr < 0 || attr > 255)
        return;
    s->palval[attr] = color;
    if (s->ega64)
        s->pal[attr] = scr_ega_rgb(color);
    else
        s->pal[attr] = scr_vga_rgb(color);
    s->dirty++;
}

void scr_default_palette(Screen *s)
{
    if (s->mode == 12 || s->mode == 13 || s->mode == 11) {
        s->ega64 = 0;
        for (int i = 0; i < 256; i++)
            scr_set_palette(s, i, vga_default(i));
        if (s->mode == 11)
            scr_set_palette(s, 1, vga_val(63, 63, 63));
        return;
    }
    s->ega64 = 1;
    for (int i = 0; i < 256; i++)
        scr_set_palette(s, i, ega_default[i & 15]);
    if (s->mode == 1) {
        static const uint8_t p1[4] = { 0, 59, 61, 63 }, p0[4] = { 0, 58, 60, 62 };
        for (int i = 0; i < 4; i++)
            scr_set_palette(s, i, s->cga_pal ? p1[i] : p0[i]);
        scr_set_palette(s, 0, ega_default[s->border & 15]);
    } else if (s->mode == 2) {
        scr_set_palette(s, 1, 63);
    } else if (s->mode == 10) {
        scr_set_palette(s, 1, 7);
        scr_set_palette(s, 2, 7);
        scr_set_palette(s, 3, 63);
    }
}

/* ----------------------------------------------------------------- modes */
typedef struct { int mode, w, h, cols, rows, ch, colors, pages; } ModeInfo;
static const ModeInfo modes[] = {
    { 0, 640, 400, 80, 25, 16, 16, 8 },
    { 1, 320, 200, 40, 25, 8, 4, 1 },
    { 2, 640, 200, 80, 25, 8, 2, 1 },
    { 7, 320, 200, 40, 25, 8, 16, 8 },
    { 8, 640, 200, 80, 25, 8, 16, 4 },
    { 9, 640, 350, 80, 25, 14, 16, 2 },
    { 10, 640, 350, 80, 25, 14, 4, 2 },
    { 11, 640, 480, 80, 30, 16, 2, 1 },
    { 12, 640, 480, 80, 30, 16, 16, 1 },
    { 13, 320, 200, 40, 25, 8, 256, 1 },
};

static const ModeInfo *mode_info(int m)
{
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; i++)
        if (modes[i].mode == m)
            return &modes[i];
    return 0;
}

static void free_pages(Screen *s)
{
    for (int i = 0; i < 8; i++) {
        qb_free(s->pix[i]);
        qb_free(s->chars[i]);
        qb_free(s->attrs[i]);
        s->pix[i] = 0;
        s->chars[i] = 0;
        s->attrs[i] = 0;
    }
}

static void alloc_pages(Screen *s)
{
    for (int i = 0; i < s->npages; i++) {
        if (s->mode != 0)
            s->pix[i] = qb_alloc((size_t)s->w * s->h);
        s->chars[i] = qb_alloc((size_t)s->cols * s->rows);
        s->attrs[i] = qb_alloc((size_t)s->cols * s->rows);
        memset(s->chars[i], ' ', (size_t)s->cols * s->rows);
        memset(s->attrs[i], 7, (size_t)s->cols * s->rows);
    }
}

void gfx_reset_view(Screen *s);

static void reset_text_state(Screen *s)
{
    s->crow = 1;
    s->ccol = 1;
    s->vtop = 1;
    s->vbot = s->rows > 1 ? s->rows - 1 : 1;
    s->wrap = s->cols;
    s->fg = s->mode == 0 ? 7 : s->ncolors - 1;
    if (s->mode == 13 || s->mode == 12 || s->mode == 9 || s->mode == 7 || s->mode == 8)
        s->fg = 15;
    s->bg = 0;
    s->cur_start = s->ch - 2;
    s->cur_stop = s->ch - 1;
}

int scr_set_mode(Screen *s, int mode, int apage, int vpage)
{
    const ModeInfo *m = mode_info(mode);
    if (!m)
        return E_ILLFUNC;
    if (apage < 0)
        apage = 0;
    if (vpage < 0)
        vpage = apage;
    if (apage >= m->pages || vpage >= m->pages)
        return E_ILLFUNC;
    if (mode == s->mode && s->chars[0]) {
        s->apage = apage;
        s->vpage = vpage;
        s->dirty++;
        return 0;
    }
    plat_screen_lock();
    free_pages(s);
    s->mode = mode;
    s->w = m->w;
    s->h = m->h;
    s->cols = m->cols;
    s->rows = m->rows;
    s->cw = 8;
    s->ch = m->ch;
    s->ncolors = m->colors;
    s->maxattr = m->colors - 1;
    s->npages = m->pages;
    s->apage = apage;
    s->vpage = vpage;
    s->cga_pal = 1;
    s->border = 0;
    alloc_pages(s);
    reset_text_state(s);
    scr_default_palette(s);
    gfx_reset_view(s);
    s->dirty++;
    plat_screen_unlock();
    plat_screen_mode_changed(mode);
    return 0;
}

/* WIDTH cols[, rows] */
int scr_set_width(Screen *s, int cols, int rows)
{
    if (cols <= 0)
        cols = s->cols;
    if (rows <= 0)
        rows = s->rows;
    if (s->mode == 0) {
        if ((cols != 40 && cols != 80) || (rows != 25 && rows != 43 && rows != 50))
            return E_ILLFUNC;
        if (cols == s->cols && rows == s->rows)
            return 0;
        plat_screen_lock();
        free_pages(s);
        s->cols = cols;
        s->rows = rows;
        s->ch = rows == 25 ? 16 : 8;
        s->w = cols * 8;
        s->h = rows * s->ch;
        s->npages = rows == 25 ? 8 : 4;
        s->apage = s->vpage = 0;
        alloc_pages(s);
        reset_text_state(s);
        s->dirty++;
        plat_screen_unlock();
        plat_screen_mode_changed(0);
        return 0;
    }
    /* graphics modes: 40 <-> 80 switches between the matching modes */
    if (cols == 80 && s->cols == 40)
        return scr_set_mode(s, s->mode == 13 ? 12 : 2, 0, 0);
    if (cols == 40 && s->cols == 80 && (s->mode == 2 || s->mode == 8))
        return scr_set_mode(s, 1, 0, 0);
    if (s->mode == 12 && (rows == 60 || rows == 30) && rows != s->rows) {
        plat_screen_lock();
        for (int i = 0; i < s->npages; i++) {
            qb_free(s->chars[i]);
            qb_free(s->attrs[i]);
        }
        s->rows = rows;
        s->ch = 480 / rows;
        for (int i = 0; i < s->npages; i++) {
            s->chars[i] = qb_alloc((size_t)s->cols * s->rows);
            s->attrs[i] = qb_alloc((size_t)s->cols * s->rows);
            memset(s->chars[i], ' ', (size_t)s->cols * s->rows);
        }
        reset_text_state(s);
        plat_screen_unlock();
    }
    return 0;
}

Screen *scr_new(void)
{
    Screen *s = qb_alloc(sizeof(Screen));
    s->mode = -1;
    scr_set_mode(s, 0, 0, 0);
    return s;
}

void scr_free(Screen *s)
{
    if (!s)
        return;
    free_pages(s);
    qb_free(s);
}

/* ------------------------------------------------------------ text cells */
int scr_text_attr(Screen *s)
{
    if (s->mode == 0)
        return ((s->bg & 7) << 4) | (s->fg & 15) | ((s->fg & 16) ? 0x80 : 0);
    return s->fg;
}

void scr_draw_char(Screen *s, int page, int row, int col, int c, int fgc, int bgc)
{
    uint8_t *pix = s->pix[page];
    if (!pix)
        return;
    const uint8_t *g = qb_font(s->ch) + (c & 255) * (s->ch >= 14 ? s->ch : 8);
    int gh = s->ch >= 14 ? s->ch : 8;
    int x0 = (col - 1) * 8, y0 = (row - 1) * s->ch;
    for (int y = 0; y < s->ch && y0 + y < s->h; y++) {
        uint8_t bits = y < gh ? g[y] : 0;
        uint8_t *p = pix + (size_t)(y0 + y) * s->w + x0;
        for (int x = 0; x < 8; x++)
            p[x] = (uint8_t)((bits & (0x80 >> x)) ? fgc : bgc);
    }
}

void scr_put_cell(Screen *s, int row, int col, int c, int attr)
{
    if (row < 1 || row > s->rows || col < 1 || col > s->cols)
        return;
    int i = (row - 1) * s->cols + (col - 1);
    s->chars[s->apage][i] = (uint8_t)c;
    s->attrs[s->apage][i] = (uint8_t)attr;
    if (s->mode != 0)
        scr_draw_char(s, s->apage, row, col, c, attr, 0);
    s->dirty++;
}

static void clear_rows(Screen *s, int r0, int r1)
{
    int attr = s->mode == 0 ? ((s->bg & 7) << 4) | (s->fg & 15) : 0;
    for (int r = r0; r <= r1; r++) {
        memset(s->chars[s->apage] + (r - 1) * s->cols, ' ', s->cols);
        memset(s->attrs[s->apage] + (r - 1) * s->cols, attr, s->cols);
        if (s->mode != 0) {
            int y0 = (r - 1) * s->ch, y1 = r * s->ch;
            if (y1 > s->h)
                y1 = s->h;
            if (y0 < y1)
                memset(s->pix[s->apage] + (size_t)y0 * s->w, s->mode == 1 || s->mode == 7 || s->mode == 8 ||
                                                              s->mode == 9 || s->mode == 13 || s->mode == 12 ? 0 : 0,
                       (size_t)(y1 - y0) * s->w);
        }
    }
    s->dirty++;
}

void scr_scroll_up(Screen *s)
{
    int t = s->vtop, b = s->vbot;
    if (b > t) {
        memmove(s->chars[s->apage] + (t - 1) * s->cols, s->chars[s->apage] + t * s->cols, (size_t)(b - t) * s->cols);
        memmove(s->attrs[s->apage] + (t - 1) * s->cols, s->attrs[s->apage] + t * s->cols, (size_t)(b - t) * s->cols);
        if (s->mode != 0) {
            size_t rowbytes = (size_t)s->w * s->ch;
            uint8_t *base = s->pix[s->apage] + (size_t)(t - 1) * rowbytes;
            memmove(base, base + rowbytes, (size_t)(b - t) * rowbytes);
        }
    }
    clear_rows(s, b, b);
}

void scr_newline(Screen *s)
{
    s->ccol = 1;
    if (s->crow >= s->vbot) {
        if (s->crow == s->vbot || s->crow > s->vbot) {
            scr_scroll_up(s);
            s->crow = s->vbot;
        }
    } else
        s->crow++;
}

void scr_locate(Screen *s, int row, int col)
{
    s->crow = row;
    s->ccol = col;
}

void scr_cls(Screen *s, int what)
{
    if (what == 2) {
        clear_rows(s, s->vtop, s->vbot);
        s->crow = s->vtop;
        s->ccol = 1;
        return;
    }
    if (what == 1) {
        if (s->mode != 0) {
            for (int y = s->vy1; y <= s->vy2; y++)
                memset(s->pix[s->apage] + (size_t)y * s->w + s->vx1, 0, s->vx2 - s->vx1 + 1);
            s->dirty++;
        }
        return;
    }
    clear_rows(s, 1, s->rows);
    if (s->mode != 0)
        memset(s->pix[s->apage], 0, (size_t)s->w * s->h);
    s->crow = s->vtop;
    s->ccol = 1;
    s->dirty++;
}

/* one character with the control codes PRINT honours */
void scr_putc(Screen *s, int c)
{
    c &= 255;
    switch (c) {
    case 7:
        plat_tone(800, 250);
        return;
    case 9: {
        int n = 8 - ((s->ccol - 1) % 8);
        while (n--)
            scr_putc(s, ' ');
        return;
    }
    case 10:
    case 13:
        scr_newline(s);
        return;
    case 11:
        s->crow = s->vtop;
        s->ccol = 1;
        return;
    case 12:
        scr_cls(s, 2);
        return;
    case 28:
        if (s->ccol < s->cols)
            s->ccol++;
        return;
    case 29:
        if (s->ccol > 1)
            s->ccol--;
        return;
    case 30:
        if (s->crow > s->vtop)
            s->crow--;
        return;
    case 31:
        if (s->crow < s->vbot)
            s->crow++;
        return;
    }
    if (s->ccol > s->wrap || s->ccol > s->cols)
        scr_newline(s);
    scr_put_cell(s, s->crow, s->ccol, c, scr_text_attr(s));
    s->ccol++;
}

void scr_puts(Screen *s, const char *p, int n)
{
    for (int i = 0; i < n; i++)
        scr_putc(s, (unsigned char)p[i]);
}

/* ------------------------------------------------------------- rendering */
void scr_render_cells(const uint8_t *chars, const uint8_t *attrs, int cols, int rows, int cw, int ch,
                      const uint32_t *pal, uint32_t *out, int stride, int blink, int cur_row, int cur_col,
                      int cur_start, int cur_stop)
{
    const uint8_t *font = qb_font(ch);
    int gh = ch >= 14 ? ch : 8;
    for (int r = 0; r < rows; r++) {
        for (int cidx = 0; cidx < cols; cidx++) {
            int c = chars[r * cols + cidx], a = attrs[r * cols + cidx];
            uint32_t fg = pal[a & 15], bg = pal[(a >> 4) & 7];
            int hide = (a & 0x80) && !blink;
            const uint8_t *g = font + c * gh;
            for (int y = 0; y < ch; y++) {
                uint8_t bits = hide || y >= gh ? 0 : g[y];
                if (r + 1 == cur_row && cidx + 1 == cur_col && y >= cur_start && y <= cur_stop)
                    bits = 0xFF;
                uint32_t *o = out + (size_t)(r * ch + y) * stride + cidx * cw;
                for (int x = 0; x < cw; x++)
                    o[x] = (x < 8 && (bits & (0x80 >> x))) ? fg : bg;
            }
        }
    }
}

void scr_render(Screen *s, uint32_t *out, int *w, int *h, int blink, int cursor)
{
    *w = s->w;
    *h = s->h;
    int vp = s->vpage;
    if (s->mode == 0) {
        scr_render_cells(s->chars[vp], s->attrs[vp], s->cols, s->rows, 8, s->ch, s->pal, out, s->w, blink,
                         cursor && vp == s->apage ? s->crow : 0, s->ccol, s->cur_start, s->cur_stop);
        return;
    }
    const uint8_t *pix = s->pix[vp];
    size_t n = (size_t)s->w * s->h;
    for (size_t i = 0; i < n; i++)
        out[i] = s->pal[pix[i]];
    if (cursor && blink && vp == s->apage && s->crow >= 1 && s->crow <= s->rows && s->ccol >= 1 &&
        s->ccol <= s->cols) {
        int y0 = s->crow * s->ch - 2, x0 = (s->ccol - 1) * 8;
        uint32_t c = s->pal[s->fg & 255];
        for (int y = y0; y < y0 + 2 && y < s->h; y++)
            for (int x = x0; x < x0 + 8 && x < s->w; x++)
                out[(size_t)y * s->w + x] = c;
    }
}
