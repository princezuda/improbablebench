/* Layout and painting for Infinity Web.
 *
 * The document tree is walked once per width with an inherited style
 * (font, colour, link, alignment, white-space mode). Inline content is
 * poured into line boxes: words are measured with per-font character width
 * tables, wrapped at the right edge, and when a line is finished its items
 * are placed on a common baseline and shifted for centre/right alignment.
 * Block elements break lines and add collapsing vertical margins. Tables
 * are measured first (each cell's narrowest and widest layout, cached on
 * the node), columns are sized between those bounds to fit, then every cell
 * is laid out in its column and aligned vertically in its row.
 *
 * The result is a display list of text runs, rectangles, frames, rules,
 * bullets, images and form-control boxes, which page_paint draws and
 * page_hit_link searches. Characters outside Windows-1252 that code page
 * 437 has (box drawing, arrows, Greek, the infinity sign, card suits...)
 * are drawn with the OEM face so they come out as themselves. */
#include "web.h"

/* ------------------------------------------------------------------ fonts */
typedef struct font {
    int px, bold, italic, under, strike, mono, oem;
    HFONT h;
    int ascent, descent, height;
    int w[256];
} font;

static font fonts[80];
static int nfonts;
int find_hilite = -1;

static int get_font(HDC dc, int px, int bold, int italic, int under, int strike, int mono, int oem)
{
    for (int i = 0; i < nfonts; i++) {
        font *f = &fonts[i];
        if (f->px == px && f->bold == bold && f->italic == italic && f->under == under && f->strike == strike &&
            f->mono == mono && f->oem == oem)
            return i;
    }
    if (nfonts == (int)(sizeof fonts / sizeof fonts[0]))
        return 0;
    font *f = &fonts[nfonts];
    f->px = px;
    f->bold = bold;
    f->italic = italic;
    f->under = under;
    f->strike = strike;
    f->mono = mono;
    f->oem = oem;
    LOGFONTA lf;
    memset(&lf, 0, sizeof lf);
    lf.lfHeight = px;
    lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    lf.lfItalic = (BYTE)italic;
    lf.lfUnderline = (BYTE)under;
    lf.lfStrikeOut = (BYTE)strike;
    if (oem) {
        lf.lfCharSet = OEM_CHARSET;
        lstrcpyA(lf.lfFaceName, "Terminal");
    } else {
        lf.lfCharSet = ANSI_CHARSET;
        lstrcpyA(lf.lfFaceName, mono ? "Courier New" : "MS Sans Serif");
    }
    f->h = CreateFontIndirectA(&lf);
    HGDIOBJ old = SelectObject(dc, f->h);
    TEXTMETRICA tm;
    GetTextMetricsA(dc, &tm);
    f->ascent = tm.tmAscent;
    f->descent = tm.tmDescent;
    f->height = tm.tmHeight;
    GetCharWidthA(dc, 0, 255, f->w);
    SelectObject(dc, old);
    return nfonts++;
}

void layout_init(void) {}

/* ------------------------------------------------------------------ visited links */
static u32 *visited_set;
static int nvisited, capvisited;

static u32 url_hash(const char *u)
{
    u32 h = 2166136261u;
    for (; *u && *u != '#'; u++)
        h = (h ^ (u8)*u) * 16777619u;
    return h;
}

int visited(const char *url)
{
    u32 h = url_hash(url);
    for (int i = 0; i < nvisited; i++)
        if (visited_set[i] == h)
            return 1;
    return 0;
}

void mark_visited(const char *url)
{
    if (visited(url))
        return;
    if (nvisited == capvisited) {
        int nc = capvisited ? capvisited * 2 : 256;
        u32 *n = xalloc(nc * sizeof *n);
        if (visited_set)
            memcpy(n, visited_set, nvisited * sizeof *n);
        xfree(visited_set);
        visited_set = n;
        capvisited = nc;
    }
    visited_set[nvisited++] = url_hash(url);
}

/* ------------------------------------------------------------------ the page */
static void *grow(void *p, int *cap, int n, int size)
{
    if (n < *cap)
        return p;
    int nc = *cap ? *cap * 2 : 256;
    while (nc <= n)
        nc *= 2;
    void *q = xalloc((size_t)nc * size);
    if (p)
        memcpy(q, p, (size_t)*cap * size);
    xfree(p);
    *cap = nc;
    return q;
}

page *page_new(doc *d, const char *url)
{
    page *p = xalloc(sizeof *p);
    p->d = d;
    scpy(p->url, url, sizeof p->url);
    p->bg = d && d->has_bg ? d->bg : RGB(255, 255, 255);
    p->fg = d && d->has_fg ? d->fg : RGB(0, 0, 0);
    p->link = d && d->has_link ? d->link : RGB(0, 0, 0xEE);
    p->vlink = d && d->has_vlink ? d->vlink : RGB(0x55, 0x1A, 0x8B);
    return p;
}

void page_free(page *p)
{
    if (!p)
        return;
    xfree(p->items);
    xfree(p->text);
    for (int i = 0; i < p->nlinks; i++)
        xfree(p->links[i]);
    xfree(p->links);
    for (int i = 0; i < p->nimages; i++)
        if (p->images[i].bm)
            DeleteObject(p->images[i].bm);
    xfree(p->images);
    xfree(p->anchors);
    html_free(p->d);
    xfree(p);
}

static int add_link(page *p, const char *href)
{
    char abs[URL_MAX];
    url_resolve(p->d->base[0] ? p->d->base : p->url, href, abs, sizeof abs);
    for (int i = p->nlinks - 1; i >= 0 && i >= p->nlinks - 8; i--)
        if (sieq(p->links[i], abs))
            return i;
    p->links = grow(p->links, &p->caplinks, p->nlinks, sizeof *p->links);
    p->links[p->nlinks] = xstrdup(abs);
    return p->nlinks++;
}

static int add_image(page *p, const char *src, const char *alt)
{
    char abs[URL_MAX];
    url_resolve(p->d->base[0] ? p->d->base : p->url, src, abs, sizeof abs);
    for (int i = 0; i < p->nimages; i++)
        if (sieq(p->images[i].url, abs))
            return i;
    p->images = grow(p->images, &p->capimages, p->nimages, sizeof *p->images);
    image *im = &p->images[p->nimages];
    memset(im, 0, sizeof *im);
    scpy(im->url, abs, sizeof im->url);
    scpy(im->alt, alt ? alt : "", sizeof im->alt);
    return p->nimages++;
}

/* ------------------------------------------------------------------ layout state */
typedef struct style {
    int px;
    u8 bold, italic, under, strike, mono, pre, nowrap, sup, sub, hidden;
    u8 align;               /* 0 left, 1 centre, 2 right */
    COLORREF color;
    int link;
} style;

enum { MARK_NONE, MARK_DISC, MARK_CIRCLE, MARK_SQUARE };

typedef struct ctx {
    page *pg;
    HDC dc;
    int measure;            /* no items; track the widest line */
    int maxline;
    int left, right, y;
    int x;
    int line_first;         /* first item of the current line */
    int line_empty;
    int line_h;             /* height of the line's tallest font, for empty lines */
    int pend_space, space_w;
    int pend_margin;
    int align;
    int depth;
} ctx;

static item *new_item(ctx *c, int type)
{
    page *p = c->pg;
    p->items = grow(p->items, &p->capitems, p->nitems, sizeof *p->items);
    item *it = &p->items[p->nitems++];
    memset(it, 0, sizeof *it);
    it->type = (u8)type;
    it->link = -1;
    it->img = -1;
    return it;
}

static int add_text(page *p, const char *s, int n)
{
    p->text = grow(p->text, &p->captext, p->ntext + n + 1, 1);
    memcpy(p->text + p->ntext, s, n);
    int off = p->ntext;
    p->ntext += n;
    return off;
}

static int font_for(ctx *c, const style *s, int oem)
{
    int px = s->px;
    if (s->sup || s->sub)
        px = px > 16 ? px * 3 / 4 : 10;
    /* symbols from the OEM face stay regular: the ROM glyphs' one-pixel
     * counters (the infinity sign, box corners) fill in when emboldened */
    return get_font(c->dc, px, oem ? 0 : s->bold, s->italic, s->under, s->strike, s->mono, oem);
}

/* finish the current line: baseline, alignment, advance y */
static void flush_line(ctx *c, int force)
{
    page *p = c->pg;
    if (c->line_empty && !force) {
        /* markers alone on a line stay for the next line */
        c->pend_space = 0;
        return;
    }
    int asc = 0, desc = 0;
    if (!c->measure) {
        for (int i = c->line_first; i < p->nitems; i++) {
            item *it = &p->items[i];
            int a, d;
            if (it->type == IT_TEXT) {
                a = fonts[it->font].ascent;
                d = fonts[it->font].descent;
                if (it->sub == 1)
                    a += 4;         /* superscript sits higher */
                if (it->sub == 2)
                    d += 3;
            } else if (it->type == IT_BULLET) {
                a = 8;
                d = 0;
            } else {
                a = it->h;
                d = 0;
            }
            if (a > asc)
                asc = a;
            if (d > desc)
                desc = d;
        }
    }
    int h = asc + desc;
    if (h < c->line_h)
        h = c->line_h;
    if (!asc && c->line_h) {
        asc = c->line_h * 13 / 16;
    }
    if (c->measure) {
        int w = c->x - c->left;
        if (w > c->maxline)
            c->maxline = w;
    } else {
        int base = c->y + asc;
        int shift = 0, width = c->right - c->left, used = c->x - c->left;
        if (c->align == 1 && used < width)
            shift = (width - used) / 2;
        else if (c->align == 2 && used < width)
            shift = width - used;
        for (int i = c->line_first; i < p->nitems; i++) {
            item *it = &p->items[i];
            if (it->type == IT_TEXT) {
                it->y = base - fonts[it->font].ascent - (it->sub == 1 ? 4 : 0) + (it->sub == 2 ? 3 : 0);
                it->h = fonts[it->font].height;
            } else if (it->type == IT_BULLET)
                it->y = base - 7;
            else
                it->y = base - it->h;
            if (it->sub != 9)       /* list markers keep their place */
                it->x += shift;
        }
    }
    c->y += h;
    c->x = c->left;
    c->line_first = p->nitems;
    c->line_empty = 1;
    c->line_h = 0;
    c->pend_space = 0;
}

static void vspace(ctx *c, int m)
{
    flush_line(c, 0);
    if (m > c->pend_margin)
        c->pend_margin = m;
}

static void begin_content(ctx *c)
{
    if (c->line_empty && c->pend_margin) {
        c->y += c->pend_margin;
        c->pend_margin = 0;
    }
}

/* place one unbreakable piece of text (already converted), width w */
static void place_run(ctx *c, const style *s, int f, const char *bytes, int n, int w, int oem)
{
    page *p = c->pg;
    if (c->measure) {
        c->x += w;
        c->line_empty = 0;
        return;
    }
    /* merge with the previous run on this line when it continues it */
    if (p->nitems > c->line_first) {
        item *last = &p->items[p->nitems - 1];
        if (last->type == IT_TEXT && last->font == f && last->color == s->color && last->link == s->link &&
            last->oem == oem && last->x + last->w == c->x && last->str + last->len == p->ntext &&
            last->sub == (s->sup ? 1 : s->sub ? 2 : 0)) {
            add_text(p, bytes, n);
            last->len += n;
            last->w += w;
            c->x += w;
            c->line_empty = 0;
            return;
        }
    }
    item *it = new_item(c, IT_TEXT);
    it->font = (u8)f;
    it->oem = (u8)oem;
    it->color = s->color;
    it->link = s->link;
    it->sub = s->sup ? 1 : s->sub ? 2 : 0;
    it->x = c->x;
    it->w = w;
    it->str = add_text(p, bytes, n);
    it->len = n;
    c->x += w;
    c->line_empty = 0;
}

/* a word: UTF-16 without break opportunities */
static void place_word(ctx *c, const style *s, const u16 *w, int n)
{
    int fa = font_for(c, s, 0), fo = -1;
    /* convert and measure */
    char buf[512];
    u8 cls[512];
    int m = 0, width = 0;
    for (int i = 0; i < n && m < 510; i++) {
        u32 ch = w[i];
        if (ch == 0xAD || ch == 0x200B || ch == 0x200C || ch == 0x200D || ch == 0xFEFF || ch == 0x200E ||
            ch == 0x200F)
            continue;
        if (ch == 0xA0 || ch == 0x2002 || ch == 0x2003 || ch == 0x2009 || ch == 0x202F)
            ch = ' ';
        u8 b = uni_to_1252(ch);
        int oem = 0;
        if (!b || (b >= 0x80 && b < 0xA0 && !fonts[fa].w[b])) {
            u8 o = uni_to_437(ch);
            if (o) {
                b = o;
                oem = 1;
            } else
                b = ch == 0x2010 || ch == 0x2011 || ch == 0x2212 ? '-' : ch == 0x2032 ? '\'' : ch == 0x2033 ? '"' : '?';
        }
        if (oem && fo < 0)
            fo = font_for(c, s, 1);
        buf[m] = (char)b;
        cls[m] = (u8)oem;
        width += fonts[oem ? fo : fa].w[b];
        m++;
    }
    if (!m)
        return;
    int line_w = c->right - c->left;
    int sp = c->pend_space && !c->line_empty ? c->space_w : 0;
    if (!s->nowrap && !s->pre && !c->line_empty && c->x + sp + width > c->right && line_w > 0)
        flush_line(c, 0), sp = 0;
    begin_content(c);
    if (fonts[fa].height > c->line_h)
        c->line_h = fonts[fa].height;
    if (sp) {
        /* the space goes into the previous run when it matches */
        page *p = c->pg;
        item *last = !c->measure && p->nitems > c->line_first ? &p->items[p->nitems - 1] : NULL;
        if (last && last->type == IT_TEXT && last->font == fa && last->color == s->color && last->link == s->link &&
            !last->oem && last->x + last->w == c->x && last->str + last->len == p->ntext) {
            add_text(p, " ", 1);
            last->len++;
            last->w += sp;
        }
        c->x += sp;
    }
    c->pend_space = 0;
    /* runs of one class */
    int i = 0;
    while (i < m) {
        int j = i, rw = 0;
        while (j < m && cls[j] == cls[i]) {
            rw += fonts[cls[i] ? fo : fa].w[(u8)buf[j]];
            j++;
        }
        place_run(c, s, cls[i] ? fo : fa, buf + i, j - i, rw, cls[i]);
        i = j;
    }
}

static int is_ws(u16 ch) { return ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t' || ch == '\f'; }

static void layout_text(ctx *c, const style *s, const u16 *t, int n)
{
    if (s->hidden)
        return;
    int fa = font_for(c, s, 0);
    if (s->pre) {
        /* lines kept, tabs to 8 columns, no wrapping */
        int i = 0, col = 0;
        u16 buf[400];
        int bl = 0;
        while (i <= n) {
            u16 ch = i < n ? t[i] : '\n';
            if (ch == '\r') {
                i++;
                continue;
            }
            if (ch == '\n' || bl >= 390) {
                if (bl) {
                    int save = c->pend_space;
                    c->pend_space = 0;
                    place_word(c, s, buf, bl);
                    c->pend_space = save;
                }
                bl = 0;
                if (ch == '\n' && i < n) {
                    if (c->line_empty)
                        c->line_h = fonts[fa].height;
                    begin_content(c);
                    flush_line(c, 1);
                    col = 0;
                }
                if (ch != '\n')
                    continue;
                i++;
                continue;
            }
            if (ch == '\t') {
                do {
                    buf[bl++] = ' ';
                    col++;
                } while (col % 8 && bl < 390);
            } else {
                buf[bl++] = ch;
                col++;
            }
            i++;
        }
        return;
    }
    int i = 0;
    while (i < n) {
        if (is_ws(t[i])) {
            while (i < n && is_ws(t[i]))
                i++;
            if (!c->line_empty) {
                c->pend_space = 1;
                c->space_w = fonts[fa].w[' '];
            }
            continue;
        }
        int st = i;
        while (i < n && !is_ws(t[i]))
            i++;
        /* long words may break after '/', '-' or '?' so URLs wrap */
        int a = st;
        while (a < i) {
            int b = i;
            if (i - a > 30) {
                b = a + 1;
                while (b < i && !(t[b - 1] == '/' || t[b - 1] == '-' || t[b - 1] == '?' || t[b - 1] == '&') )
                    b++;
                if (b - a < 4 && b < i)
                    b = i;
            }
            place_word(c, s, t + a, b - a);
            a = b;
        }
    }
}

/* ------------------------------------------------------------------ helpers for attributes */
static int attr_int(const node *n, const char *name, int def)
{
    const char *v = node_attr(n, name);
    if (!v)
        return def;
    while (*v == ' ')
        v++;
    int neg = *v == '-', x = 0, any = 0;
    if (*v == '-' || *v == '+')
        v++;
    while (*v >= '0' && *v <= '9')
        x = x * 10 + (*v++ - '0'), any = 1;
    return any ? (neg ? -x : x) : def;
}

/* "50", "50%" -> pixels of avail; -1 when absent */
static int attr_len(const node *n, const char *name, int avail)
{
    const char *v = node_attr(n, name);
    if (!v)
        return -1;
    int x = 0, any = 0;
    while (*v == ' ')
        v++;
    while (*v >= '0' && *v <= '9')
        x = x * 10 + (*v++ - '0'), any = 1;
    if (*v == '.')
        while (*++v >= '0' && *v <= '9')
            ;
    if (!any)
        return -1;
    if (*v == '%')
        return avail * x / 100;
    return x;
}

static int attr_align(const node *n, int def)
{
    const char *a = node_attr(n, "align");
    if (!a)
        return def;
    if (sieq(a, "center") || sieq(a, "middle"))
        return 1;
    if (sieq(a, "right"))
        return 2;
    if (sieq(a, "left") || sieq(a, "justify"))
        return 0;
    return def;
}

static int html_size_px(int size)
{
    static const int px[8] = { 13, 10, 13, 13, 16, 21, 26, 39 };
    if (size < 1)
        size = 1;
    if (size > 7)
        size = 7;
    return px[size];
}

static int css_px(int px)
{
    if (px <= 11)
        return 13;
    if (px <= 15)
        return 13;
    if (px <= 19)
        return 16;
    if (px <= 23)
        return 21;
    if (px <= 32)
        return 26;
    return 39;
}

static void layout_children(ctx *c, const node *n, const style *s);
static void layout_node(ctx *c, const node *n, const style *s);

/* ------------------------------------------------------------------ measuring */
static void measure_node(ctx *parent, const node *n, const style *s, int *minw, int *maxw);

/* the narrowest and widest a cell's content can be laid out */
static void measure_children(ctx *parent, const node *n, const style *s, int *minw, int *maxw)
{
    ctx m;
    memset(&m, 0, sizeof m);
    m.pg = parent->pg;
    m.dc = parent->dc;
    m.measure = 1;
    m.line_empty = 1;
    m.depth = parent->depth + 1;
    m.left = 0;
    m.right = 1000000;
    m.x = 0;
    layout_children(&m, n, s);
    flush_line(&m, 0);
    *maxw = m.maxline;
    memset(&m, 0, sizeof m);
    m.pg = parent->pg;
    m.dc = parent->dc;
    m.measure = 1;
    m.line_empty = 1;
    m.depth = parent->depth + 1;
    m.left = 0;
    m.right = 1;
    layout_children(&m, n, s);
    flush_line(&m, 0);
    *minw = m.maxline;
    if (*minw > *maxw)
        *maxw = *minw;
}

/* ------------------------------------------------------------------ tables */
typedef struct cell {
    const node *n;
    int col, span;
    int minw, maxw, fixed;
    int first, last;        /* item range */
    int h;
    int valign;             /* 0 middle, 1 top, 2 bottom */
    int bgitem;
} cell;

typedef struct row {
    const node *n;
    int first, ncells;
} row;

#define MAXCOLS 64

static void collect_rows(const node *t, row *rows, int *nrows, int maxrows, cell *cells, int *ncells, int maxcells)
{
    for (const node *r = t->first; r; r = r->next) {
        if (r->tag == T_THEAD || r->tag == T_TBODY || r->tag == T_TFOOT) {
            collect_rows(r, rows, nrows, maxrows, cells, ncells, maxcells);
            continue;
        }
        if (r->tag != T_TR || *nrows >= maxrows || r->css.display_none)
            continue;
        row *rw = &rows[(*nrows)++];
        rw->n = r;
        rw->first = *ncells;
        rw->ncells = 0;
        for (const node *d = r->first; d; d = d->next) {
            if ((d->tag != T_TD && d->tag != T_TH) || *ncells >= maxcells || d->css.display_none)
                continue;
            cell *ce = &cells[(*ncells)++];
            memset(ce, 0, sizeof *ce);
            ce->n = d;
            int span = attr_int(d, "colspan", 1);
            ce->span = span < 1 ? 1 : span > MAXCOLS ? MAXCOLS : span;
            rw->ncells++;
        }
    }
}

static void cell_style(const node *d, const style *s, style *cs)
{
    *cs = *s;
    cs->align = (u8)attr_align(d, d->tag == T_TH ? 1 : 0);
    if (d->tag == T_TH)
        cs->bold = 1;
    if (node_attr(d, "nowrap"))
        cs->nowrap = 1;
}

static void layout_table(ctx *c, const node *t, const style *s)
{
    page *p = c->pg;
    enum { MAXROWS = 1000, MAXCELLS = 6000 };
    row *rows = xalloc(MAXROWS * sizeof *rows);
    cell *cells = xalloc(MAXCELLS * sizeof *cells);
    int nrows = 0, ncells = 0;
    collect_rows(t, rows, &nrows, MAXROWS, cells, &ncells, MAXCELLS);
    int border = node_attr(t, "border") ? attr_int(t, "border", 1) : 0;
    if (border < 0)
        border = 0;
    int spacing = attr_int(t, "cellspacing", 2), pad = attr_int(t, "cellpadding", 1);
    if (spacing < 0)
        spacing = 0;
    if (pad < 0)
        pad = 0;
    int cpad = pad + (border ? 1 : 0);
    int avail = c->right - c->left;
    /* column assignment */
    int ncols = 0;
    for (int r = 0; r < nrows; r++) {
        int col = 0;
        for (int k = 0; k < rows[r].ncells; k++) {
            cell *ce = &cells[rows[r].first + k];
            ce->col = col;
            if (col + ce->span > MAXCOLS)
                ce->span = MAXCOLS - col > 0 ? MAXCOLS - col : 1;
            col += ce->span;
            if (col > MAXCOLS)
                col = MAXCOLS;
        }
        if (col > ncols)
            ncols = col;
    }
    int tw_attr = attr_len(t, "width", avail);
    int colmin[MAXCOLS], colmax[MAXCOLS], colw[MAXCOLS], colfix[MAXCOLS];
    for (int i = 0; i < MAXCOLS; i++)
        colmin[i] = colmax[i] = colw[i] = colfix[i] = 0;
    /* measure cells */
    for (int i = 0; i < ncells; i++) {
        cell *ce = &cells[i];
        node *nd = (node *)ce->n;
        style cs;
        cell_style(nd, s, &cs);
        if (nd->minw < 0 || c->depth > 12)
            measure_children(c, nd, &cs, &nd->minw, &nd->maxw);
        ce->minw = nd->minw + 2 * cpad;
        ce->maxw = nd->maxw + 2 * cpad;
        int fw = attr_len(nd, "width", tw_attr > 0 ? tw_attr : avail);
        if (fw > 0 && !(node_attr(nd, "width") && sistr(node_attr(nd, "width"), "%") && tw_attr <= 0 && 0)) {
            ce->fixed = fw;
            if (ce->maxw < fw)
                ce->maxw = fw;
        }
        if (cs.nowrap && ce->minw < ce->maxw)
            ce->minw = ce->maxw;
    }
    /* single-column cells first, then spread spanning cells */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < ncells; i++) {
            cell *ce = &cells[i];
            if ((ce->span == 1) != (pass == 0))
                continue;
            if (ce->span == 1) {
                if (ce->minw > colmin[ce->col])
                    colmin[ce->col] = ce->minw;
                if (ce->maxw > colmax[ce->col])
                    colmax[ce->col] = ce->maxw;
                if (ce->fixed > colfix[ce->col])
                    colfix[ce->col] = ce->fixed;
            } else {
                int smin = 0, smax = 0;
                for (int k = 0; k < ce->span; k++) {
                    smin += colmin[ce->col + k];
                    smax += colmax[ce->col + k];
                }
                smin += (ce->span - 1) * spacing;
                smax += (ce->span - 1) * spacing;
                if (ce->minw > smin)
                    for (int k = 0; k < ce->span; k++)
                        colmin[ce->col + k] += (ce->minw - smin + ce->span - 1) / ce->span;
                if (ce->maxw > smax)
                    for (int k = 0; k < ce->span; k++)
                        colmax[ce->col + k] += (ce->maxw - smax + ce->span - 1) / ce->span;
            }
        }
    int summin = 0, summax = 0;
    for (int i = 0; i < ncols; i++) {
        if (colfix[i] && colfix[i] > colmin[i])
            colmax[i] = colfix[i];
        if (colmax[i] < colmin[i])
            colmax[i] = colmin[i];
        summin += colmin[i];
        summax += colmax[i];
    }
    int extra = (ncols + 1) * spacing + 2 * border;
    int tw;
    if (tw_attr > 0)
        tw = tw_attr < summin + extra ? summin + extra : tw_attr;
    else
        tw = summax + extra <= avail ? summax + extra : (summin + extra > avail ? summin + extra : avail);
    if (c->measure) {
        /* report: the narrowest and widest this table can be */
        int want = tw_attr > 0 && !(node_attr(t, "width") && sistr(node_attr(t, "width"), "%")) ? tw : 0;
        int w = c->right <= 1 ? (want ? want : summin + extra) : (want ? want : summax + extra);
        flush_line(c, 0);
        if (w > c->maxline)
            c->maxline = w;
        xfree(rows);
        xfree(cells);
        return;
    }
    int inner = tw - extra;
    if (inner >= summax) {
        /* widen: share the extra by the columns' natural widths */
        int left = inner - summax;
        for (int i = 0; i < ncols; i++) {
            int add = summax ? (int)((long long)left * colmax[i] / summax) : left / (ncols ? ncols : 1);
            colw[i] = colmax[i] + (tw_attr > 0 ? add : 0);
        }
    } else if (inner >= summin) {
        int span = summax - summin, left = inner - summin;
        for (int i = 0; i < ncols; i++)
            colw[i] = colmin[i] + (span ? (int)((long long)left * (colmax[i] - colmin[i]) / span) : 0);
    } else
        for (int i = 0; i < ncols; i++)
            colw[i] = colmin[i];
    int colx[MAXCOLS + 1];
    /* position */
    int talign = attr_align(t, -1);
    if (talign < 0)
        talign = t->parent && t->parent->tag == T_CENTER ? 1 : c->align == 1 ? 1 : 0;
    flush_line(c, 0);
    begin_content(c);
    int tx = c->left;
    if (talign == 1 && tw < avail)
        tx += (avail - tw) / 2;
    else if (talign == 2 && tw < avail)
        tx += avail - tw;
    colx[0] = tx + border + spacing;
    for (int i = 0; i < ncols; i++)
        colx[i + 1] = colx[i] + colw[i] + spacing;
    int ty = c->y;
    /* table background and caption */
    int bgitem = -1;
    int okc;
    COLORREF tbg = 0;
    const char *tbgs = node_attr(t, "bgcolor");
    int has_tbg = tbgs && (tbg = parse_color(tbgs, &okc), okc);
    if (t->css.has_bg)
        tbg = t->css.bg, has_tbg = 1;
    if (has_tbg) {
        bgitem = p->nitems;
        item *it = new_item(c, IT_RECT);
        it->color = tbg;
    }
    for (const node *cap = t->first; cap; cap = cap->next)
        if (cap->tag == T_CAPTION) {
            ctx sub = *c;
            sub.left = tx;
            sub.right = tx + tw;
            sub.align = 1;
            sub.line_first = p->nitems;
            sub.line_empty = 1;
            sub.pend_margin = 0;
            layout_children(&sub, cap, s);
            flush_line(&sub, 0);
            ty = sub.y + 2;
        }
    int tabletop = ty;
    int y = ty + border + spacing;
    for (int r = 0; r < nrows; r++) {
        row *rw = &rows[r];
        const node *rn = rw->n;
        COLORREF rbg = 0;
        const char *rbgs = node_attr(rn, "bgcolor");
        int has_rbg = rbgs && (rbg = parse_color(rbgs, &okc), okc);
        if (rn->css.has_bg)
            rbg = rn->css.bg, has_rbg = 1;
        int rvalign = 0;
        const char *va = node_attr(rn, "valign");
        if (va)
            rvalign = sieq(va, "top") ? 1 : sieq(va, "bottom") ? 2 : 0;
        int rowh = 0;
        for (int k = 0; k < rw->ncells; k++) {
            cell *ce = &cells[rw->first + k];
            const node *d = ce->n;
            int x0 = colx[ce->col], x1 = colx[ce->col + ce->span] - spacing;
            COLORREF cbg = 0;
            const char *cbgs = node_attr(d, "bgcolor");
            int has_cbg = cbgs && (cbg = parse_color(cbgs, &okc), okc);
            if (d->css.has_bg)
                cbg = d->css.bg, has_cbg = 1;
            if (!has_cbg && has_rbg)
                cbg = rbg, has_cbg = 1;
            ce->bgitem = -1;
            if (has_cbg) {
                ce->bgitem = p->nitems;
                item *it = new_item(c, IT_RECT);
                it->color = cbg;
                it->x = x0;
                it->w = x1 - x0;
                it->y = y;
            }
            va = node_attr(d, "valign");
            ce->valign = va ? (sieq(va, "top") ? 1 : sieq(va, "bottom") ? 2 : 0) : rvalign;
            style cs;
            cell_style(d, s, &cs);
            if (rn && !node_attr(d, "align") && node_attr(rn, "align"))
                cs.align = (u8)attr_align(rn, cs.align);
            ctx sub;
            memset(&sub, 0, sizeof sub);
            sub.pg = p;
            sub.dc = c->dc;
            sub.depth = c->depth + 1;
            sub.left = x0 + cpad;
            sub.right = x1 - cpad;
            if (sub.right < sub.left)
                sub.right = sub.left;
            sub.x = sub.left;
            sub.y = y + cpad;
            sub.line_first = p->nitems;
            sub.line_empty = 1;
            sub.align = cs.align;
            ce->first = p->nitems;
            layout_children(&sub, d, &cs);
            flush_line(&sub, 0);
            ce->last = p->nitems;
            ce->h = sub.y - y + cpad;
            int fixh = attr_len(d, "height", 0);
            if (fixh > ce->h)
                ce->h = fixh;
            if (ce->h > rowh)
                rowh = ce->h;
        }
        int fixrh = attr_len(rn, "height", 0);
        if (fixrh > rowh)
            rowh = fixrh;
        if (!rw->ncells)
            rowh = 0;
        for (int k = 0; k < rw->ncells; k++) {
            cell *ce = &cells[rw->first + k];
            int dy = ce->valign == 1 ? 0 : ce->valign == 2 ? rowh - ce->h : (rowh - ce->h) / 2;
            if (dy > 0)
                for (int i = ce->first; i < ce->last; i++)
                    p->items[i].y += dy;
            if (ce->bgitem >= 0)
                p->items[ce->bgitem].h = rowh;
            if (border) {
                item *fr = new_item(c, IT_FRAME);
                fr->sub = 1;
                fr->x = colx[ce->col];
                fr->w = colx[ce->col + ce->span] - spacing - fr->x;
                fr->y = y;
                fr->h = rowh;
            }
        }
        y += rowh + (rw->ncells ? spacing : 0);
    }
    int th = y - tabletop + border;
    if (bgitem >= 0) {
        item *it = &p->items[bgitem];
        it->x = tx;
        it->w = tw;
        it->y = tabletop;
        it->h = th;
    }
    if (border) {
        item *fr = new_item(c, IT_FRAME);
        fr->sub = 0;
        fr->x = tx;
        fr->w = tw;
        fr->y = tabletop;
        fr->h = th;
        fr->color = (COLORREF)border;
    }
    c->y = tabletop + th;
    c->x = c->left;
    c->line_first = p->nitems;
    c->line_empty = 1;
    xfree(rows);
    xfree(cells);
}

/* ------------------------------------------------------------------ elements */
static void list_marker(ctx *c, const style *s, int kind, int number, int numtype)
{
    if (c->measure)
        return;
    begin_content(c);
    if (kind == MARK_NONE) {
        char buf[16];
        int n;
        if (numtype == 'a' || numtype == 'A') {
            int v = number - 1;
            char t[8];
            int k = 0;
            do {
                t[k++] = (char)((numtype == 'a' ? 'a' : 'A') + v % 26);
                v = v / 26 - 1;
            } while (v >= 0 && k < 6);
            n = 0;
            while (k)
                buf[n++] = t[--k];
            buf[n++] = '.';
            buf[n] = 0;
        } else if (numtype == 'i' || numtype == 'I') {
            static const char *const r[] = { "", "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x",
                                             "xi", "xii", "xiii", "xiv", "xv", "xvi", "xvii", "xviii", "xix", "xx" };
            n = rtl_snprintf(buf, sizeof buf, "%s.", number > 0 && number <= 20 ? r[number] : "?");
            if (numtype == 'I')
                for (int i = 0; i < n; i++)
                    if (buf[i] >= 'a' && buf[i] <= 'z')
                        buf[i] -= 32;
        } else
            n = rtl_snprintf(buf, sizeof buf, "%d.", number);
        int f = font_for(c, s, 0), w = 0;
        for (int i = 0; i < n; i++)
            w += fonts[f].w[(u8)buf[i]];
        item *it = new_item(c, IT_TEXT);
        it->font = (u8)f;
        it->color = s->color;
        it->x = c->left - w - 6;
        it->w = w;
        it->str = add_text(c->pg, buf, n);
        it->len = n;
        it->sub = 9;
    } else {
        item *it = new_item(c, IT_BULLET);
        it->sub = (u8)kind;
        it->x = c->left - 12;
        it->w = 6;
        it->h = 6;
        it->color = s->color;
    }
    int f = font_for(c, s, 0);
    if (fonts[f].height > c->line_h)
        c->line_h = fonts[f].height;
}

static void layout_image(ctx *c, const node *n, const style *s)
{
    page *p = c->pg;
    const char *src = node_attr(n, "src");
    if (!src || !*src) {
        /* lazy-loading pages keep the real one elsewhere */
        src = node_attr(n, "data-src");
        if (!src)
            return;
    }
    const char *alt = node_attr(n, "alt");
    int idx = ((node *)n)->img;
    if (idx < 0 && !c->measure)
        idx = ((node *)n)->img = add_image(p, src, alt);
    image *im = idx >= 0 ? &p->images[idx] : NULL;
    int avail = c->right - c->left;
    int w = attr_len(n, "width", avail), h = attr_len(n, "height", 0);
    int nw = im && im->state == 1 ? im->w : 0, nh = im && im->state == 1 ? im->h : 0;
    if (w <= 0 && h <= 0 && nw) {
        w = nw;
        h = nh;
    } else if (w > 0 && h <= 0) {
        h = nw ? nh * w / nw : w;
        if (!nw && !(im && im->state == 2))
            h = 0;
    } else if (h > 0 && w <= 0) {
        w = nh ? nw * h / nh : h;
    }
    if (w <= 0 || h <= 0) {
        /* not loaded (yet) and no size given: a box for the alt text */
        int f = font_for(c, s, 0), tw = 0;
        for (const char *a = alt ? alt : ""; *a; a++)
            tw += fonts[f].w[(u8)*a];
        if (w <= 0)
            w = alt && *alt ? tw + 22 : 20;
        if (h <= 0)
            h = alt && *alt ? fonts[f].height + 6 : 20;
    }
    if (w > 4000)
        w = 4000;
    if (h > 8000)
        h = 8000;
    int sp = c->pend_space && !c->line_empty ? c->space_w : 0;
    if (!s->nowrap && !c->line_empty && c->x + sp + w > c->right)
        flush_line(c, 0), sp = 0;
    begin_content(c);
    c->x += sp;
    c->pend_space = 0;
    int hs = attr_int(n, "hspace", 0);
    if (hs > 0 && hs < 50)
        c->x += hs;
    if (!c->measure) {
        item *it = new_item(c, IT_IMG);
        it->x = c->x;
        it->w = w;
        it->h = h;
        it->img = idx;
        it->link = s->link;
        it->color = s->color;
    }
    c->x += w + (hs > 0 && hs < 50 ? hs : 0);
    c->line_empty = 0;
}

static void layout_control(ctx *c, const node *n, const style *s)
{
    const char *type = node_attr(n, "type");
    int kind, w, h;
    const char *label = "";
    int f = font_for(c, s, 0);
    int fh = fonts[f].height;
    if (n->tag == T_INPUT) {
        if (type && sieq(type, "hidden"))
            return;
        if (type && (sieq(type, "submit") || sieq(type, "button") || sieq(type, "reset") || sieq(type, "image"))) {
            kind = 2;
            label = node_attr(n, "value");
            if (!label)
                label = sieq(type, "reset") ? "Reset" : "Submit";
        } else if (type && sieq(type, "checkbox"))
            kind = 3;
        else if (type && sieq(type, "radio"))
            kind = 4;
        else {
            kind = 1;
            label = node_attr(n, "value");
            if (!label)
                label = node_attr(n, "placeholder");
            if (!label)
                label = "";
        }
    } else if (n->tag == T_BUTTON) {
        kind = 2;
        label = "";
    } else if (n->tag == T_SELECT) {
        kind = 5;
        for (const node *o = n->first; o; o = o->next)
            if (o->tag == T_OPTION && o->first && o->first->tag == T_TEXT) {
                static char buf[64];
                utf16_to_ansi(o->first->text, o->first->textlen, buf, sizeof buf);
                label = buf;
                break;
            }
    } else {
        kind = 6;
    }
    int tw = 0;
    char lab[96];
    scpy(lab, label, sizeof lab);
    if (n->tag == T_BUTTON && n->first) {
        /* the button's own text */
        for (const node *t = n->first; t; t = t->next)
            if (t->tag == T_TEXT) {
                utf16_to_ansi(t->text, t->textlen, lab, sizeof lab);
                break;
            }
        int o = 0, sp = 1;
        for (int i = 0; lab[i]; i++) {
            int ws = lab[i] == ' ' || lab[i] == '\n' || lab[i] == '\r' || lab[i] == '\t';
            if (ws && sp)
                continue;
            lab[o++] = ws ? ' ' : lab[i];
            sp = ws;
        }
        while (o && lab[o - 1] == ' ')
            o--;
        lab[o] = 0;
    }
    for (int i = 0; lab[i]; i++)
        tw += fonts[f].w[(u8)lab[i]];
    switch (kind) {
    case 1: {
        int size = attr_int(n, "size", 20);
        if (size < 1 || size > 200)
            size = 20;
        w = size * 7 + 6;
        h = fh + 6;
        break;
    }
    case 2: w = tw + 16; h = fh + 8; break;
    case 3: case 4: w = 13; h = 13; break;
    case 5: w = tw + 30; h = fh + 6; break;
    default: {
        int cols = attr_int(n, "cols", 30), rows = attr_int(n, "rows", 3);
        if (cols < 1 || cols > 200)
            cols = 30;
        if (rows < 1 || rows > 50)
            rows = 3;
        w = cols * 7 + 8;
        h = rows * fh + 6;
        break;
    }
    }
    if (w > c->right - c->left && c->right - c->left > 20)
        w = c->right - c->left;
    int sp = c->pend_space && !c->line_empty ? c->space_w : 0;
    if (!c->line_empty && c->x + sp + w > c->right)
        flush_line(c, 0), sp = 0;
    begin_content(c);
    c->x += sp;
    c->pend_space = 0;
    if (!c->measure) {
        item *it = new_item(c, IT_BOX);
        it->sub = (u8)kind;
        it->x = c->x;
        it->w = w;
        it->h = h;
        it->font = (u8)f;
        it->color = s->color;
        it->link = s->link;
        it->str = add_text(c->pg, lab, slen(lab));
        it->len = slen(lab);
        if (kind == 3 || kind == 4)
            it->color2 = node_attr(n, "checked") ? 1 : 0;
    }
    c->x += w;
    c->line_empty = 0;
    if (h > c->line_h)
        c->line_h = h;
}

static void add_anchor(ctx *c, const char *name)
{
    if (c->measure || !name || !*name)
        return;
    page *p = c->pg;
    p->anchors = grow(p->anchors, &p->capanchors, p->nanchors, sizeof *p->anchors);
    scpy(p->anchors[p->nanchors].name, name, sizeof p->anchors[0].name);
    p->anchors[p->nanchors].y = c->y + (c->line_empty ? c->pend_margin : 0);
    p->nanchors++;
}

static int is_block(int t)
{
    switch (t) {
    case T_ADDRESS: case T_ARTICLE: case T_ASIDE: case T_BLOCKQUOTE: case T_CENTER: case T_DETAILS: case T_DIR:
    case T_DIV: case T_DL: case T_DD: case T_DT: case T_FIELDSET: case T_FIGCAPTION: case T_FIGURE: case T_FOOTER:
    case T_FORM: case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: case T_HEADER: case T_HR:
    case T_LI: case T_MAIN: case T_MENU: case T_NAV: case T_OL: case T_P: case T_PRE: case T_SECTION:
    case T_TABLE: case T_UL: case T_CAPTION: case T_LEGEND: case T_SUMMARY: case T_NOSCRIPT: case T_FRAMESET:
    case T_NOFRAMES: case T_MARQUEE:
        return 1;
    }
    return 0;
}

static void layout_node(ctx *c, const node *n, const style *ps)
{
    if (n->tag == T_TEXT) {
        layout_text(c, ps, n->text, n->textlen);
        return;
    }
    if (n->css.display_none)
        return;
    int t = n->tag;
    switch (t) {
    case T_SCRIPT: case T_STYLE: case T_HEAD: case T_TITLE: case T_TEMPLATE: case T_SVG: case T_OPTION:
    case T_OPTGROUP: case T_MAP: case T_AREA: case T_OBJECT: case T_EMBED: case T_VIDEO: case T_AUDIO:
    case T_CANVAS:
        if (t != T_OBJECT && t != T_VIDEO && t != T_AUDIO)
            return;
        /* object/video/audio: show the fallback content */
        break;
    default:
        break;
    }
    if (c->depth > 60)
        return;
    style s = *ps;
    int block = is_block(t) || n->css.display_block;
    if (n->css.display_inline)
        block = 0;
    int margin = 0, indent_l = 0, indent_r = 0, saved_align = c->align, set_align = -1;
    int marker_kind = -1, restore_lr = 0, saved_left = c->left, saved_right = c->right;
    switch (t) {
    case T_B: case T_STRONG: s.bold = 1; break;
    case T_I: case T_EM: case T_CITE: case T_VAR: case T_DFN: case T_ADDRESS: s.italic = 1; break;
    case T_U: case T_INS: s.under = 1; break;
    case T_S: case T_STRIKE: case T_DEL: s.strike = 1; break;
    case T_TT: case T_CODE: case T_KBD: case T_SAMP: s.mono = 1; break;
    case T_BIG: s.px = s.px < 16 ? 16 : s.px < 21 ? 21 : s.px; break;
    case T_SMALL: break;
    case T_SUP: s.sup = 1; break;
    case T_SUB: s.sub = 1; break;
    case T_NOBR: s.nowrap = 1; break;
    case T_MARK: break;
    case T_Q: {
        static const u16 lq[1] = { 0x201C };
        layout_text(c, &s, lq, 1);
        break;
    }
    case T_FONT: {
        const char *col = node_attr(n, "color");
        int ok;
        if (col) {
            COLORREF cc = parse_color(col, &ok);
            if (ok)
                s.color = cc;
        }
        const char *sz = node_attr(n, "size");
        if (sz) {
            int v = attr_int(n, "size", 3);
            if (sz[0] == '+' || sz[0] == '-')
                v = 3 + v;
            s.px = html_size_px(v);
        }
        const char *face = node_attr(n, "face");
        if (face && (sistr(face, "courier") || sistr(face, "mono") || sistr(face, "fixed")))
            s.mono = 1;
        break;
    }
    case T_A: {
        const char *href = node_attr(n, "href");
        if (href && *href && !sineq(href, "javascript:", 11)) {
            s.link = add_link(c->pg, href);
            s.color = visited(c->pg->links[s.link]) ? c->pg->vlink : c->pg->link;
            s.under = 1;
        }
        const char *name = node_attr(n, "name");
        if (name)
            add_anchor(c, name);
        break;
    }
    case T_H1: s.px = 26; s.bold = 1; margin = 14; break;
    case T_H2: s.px = 21; s.bold = 1; margin = 12; break;
    case T_H3: s.px = 16; s.bold = 1; margin = 10; break;
    case T_H4: s.bold = 1; margin = 10; break;
    case T_H5: s.bold = 1; margin = 8; break;
    case T_H6: s.bold = 1; margin = 8; break;
    case T_P: margin = 10; break;
    case T_PRE: case T_LISTING: case T_XMP: s.pre = 1; s.mono = 1; margin = 10; break;
    case T_BLOCKQUOTE: margin = 10; indent_l = 40; indent_r = 40; break;
    case T_UL: case T_OL: case T_DIR: case T_MENU: {
        int nested = 0;
        for (const node *a = n->parent; a; a = a->parent)
            if (a->tag == T_UL || a->tag == T_OL || a->tag == T_DIR || a->tag == T_MENU)
                nested = 1;
        margin = nested ? 0 : 10;
        indent_l = 40;
        break;
    }
    case T_LI: marker_kind = 1; break;
    case T_DL: margin = 10; break;
    case T_DD: indent_l = 40; break;
    case T_DT: break;
    case T_CENTER: set_align = 1; break;
    case T_DIV: case T_SECTION: case T_ARTICLE: case T_HEADER: case T_FOOTER: case T_NAV: case T_MAIN:
    case T_ASIDE: case T_FIGURE:
        break;
    case T_FIGCAPTION: case T_CAPTION: break;
    case T_FIELDSET: margin = 8; indent_l = 8; indent_r = 8; break;
    case T_FORM: margin = 0; break;
    case T_HR: {
        vspace(c, 8);
        begin_content(c);
        int avail = c->right - c->left;
        int w = attr_len(n, "width", avail);
        if (w <= 0 || w > avail)
            w = avail;
        int size = attr_int(n, "size", 2);
        if (size < 1 || size > 50)
            size = 2;
        int al = attr_align(n, 1);
        int x = c->left + (al == 1 ? (avail - w) / 2 : al == 2 ? avail - w : 0);
        if (!c->measure) {
            item *it = new_item(c, IT_HR);
            it->x = x;
            it->y = c->y;
            it->w = w;
            it->h = size;
            it->sub = node_attr(n, "noshade") ? 1 : 0;
            it->color = s.color;
        }
        c->y += size;
        c->line_first = c->pg->nitems;
        vspace(c, 8);
        return;
    }
    case T_BR:
        if (c->line_empty) {
            int f = font_for(c, &s, 0);
            if (!c->line_h)
                c->line_h = fonts[f].height;
            begin_content(c);
        }
        flush_line(c, 1);
        return;
    case T_WBR:
        return;
    case T_IMG:
        if (!s.hidden)
            layout_image(c, n, &s);
        return;
    case T_INPUT: case T_SELECT: case T_TEXTAREA: case T_BUTTON:
        if (!s.hidden)
            layout_control(c, n, &s);
        if (t != T_BUTTON || 1)
            return;
        break;
    case T_TABLE:
        vspace(c, 0);
        layout_table(c, n, &s);
        vspace(c, 0);
        return;
    case T_IFRAME: case T_FRAME: {
        const char *src = node_attr(n, "src");
        if (src && *src) {
            style ls = s;
            ls.link = add_link(c->pg, src);
            ls.color = c->pg->link;
            ls.under = 1;
            static const u16 fr[] = { '[', 'f', 'r', 'a', 'm', 'e', ':', ' ' };
            if (t == T_FRAME)
                vspace(c, 4);
            layout_text(c, &s, fr, 8);
            char abs[URL_MAX];
            scpy(abs, c->pg->links[ls.link], sizeof abs);
            u16 w[URL_MAX];
            int k = 0;
            for (; abs[k] && k < URL_MAX - 2; k++)
                w[k] = (u8)abs[k];
            w[k++] = ']';
            layout_text(c, &ls, w, k - 1);
            static const u16 cl[] = { ']' };
            layout_text(c, &s, cl, 1);
            if (t == T_FRAME)
                vspace(c, 4);
        }
        return;
    }
    default:
        break;
    }
    /* CSS */
    if (n->css.has_color)
        s.color = n->css.color;
    if (n->css.bold)
        s.bold = n->css.bold == 1;
    if (n->css.italic)
        s.italic = n->css.italic == 1;
    if (n->css.underline)
        s.under = 1;
    if (n->css.nounder)
        s.under = 0;
    if (n->css.whitespace_pre)
        s.pre = 1;
    if (n->css.has_fontsize && !(t >= T_H1 && t <= T_H6))
        s.px = css_px(n->css.fontsize);
    if (n->css.align)
        set_align = n->css.align - 1;
    if (block) {
        int a = attr_align(n, -1);
        if (a >= 0 && t != T_TABLE && t != T_IMG)
            set_align = a;
    }
    if (block) {
        if (t == T_LI || t == T_DT || t == T_DD)
            flush_line(c, 0);
        vspace(c, margin);
        if (indent_l || indent_r) {
            restore_lr = 1;
            c->left += indent_l;
            c->right -= indent_r;
            if (c->right < c->left + 20)
                c->right = c->left + 20;
            c->x = c->left;
        }
        if (set_align >= 0) {
            c->align = set_align;
            s.align = (u8)set_align;
        }
    } else if (set_align >= 0) {
        /* inline elements do not align; a stray align on an inline element is ignored */
    }
    if (marker_kind > 0) {
        /* bullet or number, from the enclosing list */
        const node *list = n->parent;
        while (list && list->tag != T_UL && list->tag != T_OL && list->tag != T_DIR && list->tag != T_MENU)
            list = list->parent;
        if (list && list->tag == T_OL) {
            int num = attr_int(list, "start", 1);
            for (const node *sib = list->first; sib && sib != n; sib = sib->next)
                if (sib->tag == T_LI && !sib->css.display_none)
                    num++;
            num = attr_int(n, "value", num);
            const char *ty = node_attr(list, "type");
            list_marker(c, &s, MARK_NONE, num, ty ? ty[0] : '1');
        } else {
            int level = 0;
            for (const node *a = n->parent; a; a = a->parent)
                if (a->tag == T_UL || a->tag == T_DIR || a->tag == T_MENU)
                    level++;
            const char *ty = list ? node_attr(list, "type") : NULL;
            int kind = level <= 1 ? MARK_DISC : level == 2 ? MARK_CIRCLE : MARK_SQUARE;
            if (ty)
                kind = sieq(ty, "circle") ? MARK_CIRCLE : sieq(ty, "square") ? MARK_SQUARE : MARK_DISC;
            if (list && sistr(node_attr(list, "style") ? node_attr(list, "style") : "", "list-style:none"))
                kind = -1;
            if (list && sistr(node_attr(list, "style") ? node_attr(list, "style") : "", "list-style-type:none"))
                kind = -1;
            if (kind > 0)
                list_marker(c, &s, kind, 0, 0);
        }
    }
    const char *id = node_attr(n, "id");
    if (id)
        add_anchor(c, id);
    /* a coloured block background */
    int bgi = -1, bg_y = 0;
    if (block && n->css.has_bg && !c->measure && t != T_TABLE) {
        flush_line(c, 0);
        begin_content(c);
        bgi = c->pg->nitems;
        item *it = new_item(c, IT_RECT);
        it->color = n->css.bg;
        bg_y = c->y;
        c->line_first = c->pg->nitems;
    }
    c->depth++;
    layout_children(c, n, &s);
    c->depth--;
    if (t == T_Q) {
        static const u16 rq[1] = { 0x201D };
        layout_text(c, &s, rq, 1);
    }
    if (block) {
        flush_line(c, 0);
        if (bgi >= 0) {
            item *it = &c->pg->items[bgi];
            it->x = c->left;
            it->w = c->right - c->left;
            it->y = bg_y;
            it->h = c->y - bg_y;
        }
        vspace(c, margin);
        if (restore_lr) {
            c->left = saved_left;
            c->right = saved_right;
            c->x = c->left;
        }
        c->align = saved_align;
    }
}

static void layout_children(ctx *c, const node *n, const style *s)
{
    for (const node *ch = n->first; ch; ch = ch->next)
        layout_node(c, ch, s);
}

void page_layout(page *p, int width, HDC dc)
{
    p->nitems = 0;
    p->ntext = 0;
    p->nanchors = 0;
    p->width = width;
    ctx c;
    memset(&c, 0, sizeof c);
    c.pg = p;
    c.dc = dc;
    c.left = 10;
    c.right = width - 10;
    if (c.right < c.left + 40)
        c.right = c.left + 40;
    c.x = c.left;
    c.y = 6;
    c.line_empty = 1;
    style s;
    memset(&s, 0, sizeof s);
    s.px = 13;
    s.color = p->fg;
    s.link = -1;
    if (p->source) {
        s.mono = 1;
        s.pre = 1;
    }
    /* table measurements depend on image sizes, so start afresh */
    struct stack { const node *n; } st[512];
    int sp = 0;
    if (p->d->root)
        st[sp++].n = p->d->root;
    while (sp) {
        node *n = (node *)st[--sp].n;
        n->minw = n->maxw = -1;
        for (const node *ch = n->first; ch; ch = ch->next)
            if (ch->tag != T_TEXT && sp < 512)
                st[sp++].n = ch;
    }
    layout_children(&c, p->d->root, &s);
    flush_line(&c, 0);
    p->height = c.y + c.pend_margin + 10;
    /* the widest item decides the scrollable width */
}

/* ------------------------------------------------------------------ painting */
static void fill(HDC dc, int x, int y, int w, int h, COLORREF col)
{
    RECT r = { x, y, x + w, y + h };
    HBRUSH b = CreateSolidBrush(col);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void hline(HDC dc, int x0, int x1, int y, COLORREF col) { fill(dc, x0, y, x1 - x0, 1, col); }
static void vline(HDC dc, int x, int y0, int y1, COLORREF col) { fill(dc, x, y0, 1, y1 - y0, col); }

static void frame3d(HDC dc, int x, int y, int w, int h, int raised, int thick)
{
    COLORREF hi = RGB(255, 255, 255), lo = RGB(128, 128, 128);
    for (int i = 0; i < thick; i++) {
        hline(dc, x + i, x + w - i, y + i, raised ? hi : lo);
        vline(dc, x + i, y + i, y + h - i, raised ? hi : lo);
        hline(dc, x + i, x + w - i, y + h - 1 - i, raised ? lo : hi);
        vline(dc, x + w - 1 - i, y + i, y + h - i, raised ? lo : hi);
    }
}

static void draw_img(HDC dc, page *p, item *it, int y)
{
    image *im = it->img >= 0 ? &p->images[it->img] : NULL;
    if (im && im->state == 1 && im->bm) {
        HDC m = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(m, im->bm);
        if (im->w == it->w && im->h == it->h)
            BitBlt(dc, it->x, y, it->w, it->h, m, 0, 0, SRCCOPY);
        else
            StretchBlt(dc, it->x, y, it->w, it->h, m, 0, 0, im->w, im->h, SRCCOPY);
        SelectObject(m, old);
        DeleteDC(m);
        if (it->link >= 0 && 0)
            frame3d(dc, it->x, y, it->w, it->h, 0, 1);
        return;
    }
    /* placeholder: a sunken box with a little picture and the alt text */
    frame3d(dc, it->x, y, it->w, it->h, 0, 1);
    int ix = it->x + 3, iy = y + 3;
    if (it->w > 16 && it->h > 14) {
        int broken = im && im->state == 2;
        fill(dc, ix, iy, 12, 10, broken ? RGB(255, 255, 255) : RGB(192, 220, 255));
        hline(dc, ix, ix + 12, iy, RGB(0, 0, 0));
        hline(dc, ix, ix + 12, iy + 9, RGB(0, 0, 0));
        vline(dc, ix, iy, iy + 10, RGB(0, 0, 0));
        vline(dc, ix + 11, iy, iy + 10, RGB(0, 0, 0));
        if (broken) {
            for (int k = 0; k < 8; k++) {
                SetPixel(dc, ix + 2 + k, iy + 1 + k, RGB(200, 0, 0));
                SetPixel(dc, ix + 9 - k, iy + 1 + k, RGB(200, 0, 0));
            }
        } else {
            fill(dc, ix + 2, iy + 5, 3, 4, RGB(0, 128, 0));
            fill(dc, ix + 6, iy + 3, 4, 6, RGB(0, 100, 0));
        }
    }
    if (im && im->alt[0] && it->w > 20) {
        RECT r = { it->x + 18, y + 2, it->x + it->w - 2, y + it->h - 2 };
        int f = get_font(dc, 13, 0, 0, 0, 0, 0, 0);
        HGDIOBJ old = SelectObject(dc, fonts[f].h);
        SetTextColor(dc, RGB(64, 64, 64));
        DrawTextA(dc, im->alt, -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
    }
}

static void draw_box(HDC dc, page *p, item *it, int y)
{
    int x = it->x, w = it->w, h = it->h;
    COLORREF face = RGB(192, 192, 192), white = RGB(255, 255, 255);
    HGDIOBJ old = SelectObject(dc, fonts[it->font].h);
    SetTextColor(dc, RGB(0, 0, 0));
    switch (it->sub) {
    case 1: case 6:
        fill(dc, x, y, w, h, white);
        frame3d(dc, x, y, w, h, 0, 2);
        if (it->len)
            ExtTextOutA(dc, x + 4, y + 3, ETO_CLIPPED, &(RECT){ x + 3, y + 2, x + w - 3, y + h - 2 },
                        p->text + it->str, it->len, NULL);
        break;
    case 2:
        fill(dc, x, y, w, h, face);
        frame3d(dc, x, y, w, h, 1, 2);
        ExtTextOutA(dc, x + 8, y + 4, ETO_CLIPPED, &(RECT){ x + 2, y + 2, x + w - 2, y + h - 2 }, p->text + it->str,
                    it->len, NULL);
        break;
    case 3: case 4:
        fill(dc, x, y, w, h, white);
        frame3d(dc, x, y, w, h, 0, 2);
        if (it->color2)
            fill(dc, x + 4, y + 4, w - 8, h - 8, RGB(0, 0, 0));
        break;
    case 5:
        fill(dc, x, y, w, h, white);
        frame3d(dc, x, y, w, h, 0, 2);
        fill(dc, x + w - 18, y + 2, 16, h - 4, face);
        frame3d(dc, x + w - 18, y + 2, 16, h - 4, 1, 1);
        for (int k = 0; k < 4; k++)
            hline(dc, x + w - 14 + k, x + w - 7 - k, y + h / 2 - 2 + k, RGB(0, 0, 0));
        ExtTextOutA(dc, x + 4, y + 3, ETO_CLIPPED, &(RECT){ x + 3, y + 2, x + w - 19, y + h - 2 }, p->text + it->str,
                    it->len, NULL);
        break;
    }
    SelectObject(dc, old);
}

void page_paint(page *p, HDC dc, int scrolly, const RECT *clip, int hover)
{
    fill(dc, clip->left, clip->top, clip->right - clip->left, clip->bottom - clip->top, p->bg);
    SetBkMode(dc, TRANSPARENT);
    int top = clip->top + scrolly, bottom = clip->bottom + scrolly;
    for (int i = 0; i < p->nitems; i++) {
        item *it = &p->items[i];
        int ih = it->h > 0 ? it->h : 20;
        if (it->y + ih < top || it->y > bottom)
            continue;
        int y = it->y - scrolly;
        switch (it->type) {
        case IT_TEXT: {
            HGDIOBJ old = SelectObject(dc, fonts[it->font].h);
            COLORREF col = it->color;
            if (it->link >= 0 && it->link == hover)
                col = RGB(255, 0, 0);
            SetTextColor(dc, col);
            ExtTextOutA(dc, it->x, y, 0, NULL, p->text + it->str, it->len, NULL);
            SelectObject(dc, old);
            if (i == find_hilite) {
                RECT r = { it->x, y, it->x + it->w, y + it->h };
                InvertRect(dc, &r);
            }
            break;
        }
        case IT_RECT:
            fill(dc, it->x, y, it->w, it->h, it->color);
            break;
        case IT_FRAME:
            if (it->sub == 0)
                frame3d(dc, it->x, y, it->w, it->h, 1, (int)it->color > 0 && (int)it->color < 8 ? (int)it->color : 1);
            else
                frame3d(dc, it->x, y, it->w, it->h, 0, 1);
            break;
        case IT_HR:
            if (it->sub)
                fill(dc, it->x, y, it->w, it->h, RGB(128, 128, 128));
            else
                frame3d(dc, it->x, y, it->w, it->h < 2 ? 2 : it->h, 0, 1);
            break;
        case IT_BULLET: {
            HBRUSH b = CreateSolidBrush(it->color);
            HPEN pen = CreatePen(PS_SOLID, 1, it->color);
            HGDIOBJ ob = SelectObject(dc, it->sub == MARK_CIRCLE ? GetStockObject(NULL_BRUSH) : b);
            HGDIOBJ op = SelectObject(dc, pen);
            if (it->sub == MARK_SQUARE)
                Rectangle(dc, it->x, y, it->x + 6, y + 6);
            else
                Ellipse(dc, it->x, y, it->x + 6, y + 6);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            DeleteObject(pen);
            break;
        }
        case IT_IMG:
            draw_img(dc, p, it, y);
            break;
        case IT_BOX:
            draw_box(dc, p, it, y);
            break;
        }
    }
}

int page_hit_link(page *p, int x, int y)
{
    for (int i = p->nitems - 1; i >= 0; i--) {
        item *it = &p->items[i];
        if (it->link < 0)
            continue;
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + (it->h ? it->h : 14))
            return it->link;
    }
    return -1;
}

int page_anchor_y(page *p, const char *name)
{
    for (int i = 0; i < p->nanchors; i++)
        if (!lstrcmpA(p->anchors[i].name, name))
            return p->anchors[i].y;
    for (int i = 0; i < p->nanchors; i++)
        if (sieq(p->anchors[i].name, name))
            return p->anchors[i].y;
    return -1;
}

int page_find(page *p, const char *what, int from, int *y)
{
    int wl = slen(what);
    if (!wl)
        return -1;
    for (int k = 0; k < p->nitems; k++) {
        int i = (from + 1 + k) % p->nitems;
        item *it = &p->items[i];
        if (it->type != IT_TEXT || it->oem)
            continue;
        for (int j = 0; j + wl <= it->len; j++)
            if (sineq(p->text + it->str + j, what, wl)) {
                *y = it->y;
                return i;
            }
    }
    return -1;
}
