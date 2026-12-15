/* EDIT: the single-line and multi-line edit control (class "Edit").
 *
 * Design
 * ------
 * USER32 is shared by every process, so nothing here is kept in a global:
 * each control's state is one block from the owner process heap, stored in
 * window long 0 (CTL_EXTRA). The procedure is ANSI and runs on the owner
 * thread only, so the block needs no locking.
 *
 * Text. One contiguous NUL-terminated ANSI buffer inside a LocalAlloc
 * (LMEM_MOVEABLE) handle of the owner process. The control keeps it locked;
 * EM_GETHANDLE returns the real handle and EM_SETHANDLE adopts the caller's.
 * Growth is geometric, so typing costs one memmove of the tail.
 *
 * Lines. An array of {start, length, pixel width, break}. A break is CRLF (a
 * hard break, 2 characters), CRCRLF (a soft break stored by EM_FMTLINES, 3
 * characters), WRAP (a word-wrap point, no characters) or END. An edit lays
 * out again only what it damaged: layout restarts at the line holding the
 * edit (earlier lines only when a wrap point before it could move) and stops
 * as soon as a new line begins where an old line after the edit began,
 * shifted by the size change; the tail of the array is only shifted. Typing
 * into a megabyte re-lays one line (one paragraph when wrapping) and adds a
 * delta to an int per following line. The widest line is tracked for the
 * horizontal scroll range and recomputed only when it may have shrunk.
 *
 * Measurement. A 256-entry advance table read from the font with
 * GetCharWidthA, so no GDI call is made per character. Tabs expand to the
 * EM_SETTABSTOPS stops (default every 32 dialog units, i.e. 8 average
 * characters). Proportional fonts work because every x is a sum of advances.
 *
 * Painting. WM_PAINT draws only the rows inside the update rectangle, each
 * row as runs split at tabs and at the selection edges, with the brush and
 * colours from WM_CTLCOLOREDIT (WM_CTLCOLORSTATIC when read-only or
 * disabled). Edits invalidate only the rows that changed (down to the bottom
 * when the line count changed); scrolling moves pixels with ScrollWindowEx.
 *
 * Undo. The Windows single level: position, inserted length and removed text
 * of the last operation. Undo swaps them, so undoing twice redoes. Runs of
 * typing, of Backspace and of Delete coalesce into one step.
 */
#include "user.h"

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A
#endif
#ifndef WHEEL_DELTA
#define WHEEL_DELTA 120
#endif

#define ED_TIMER 1
#define ED_MAXTABS 64
#define ED_DEFLIMIT 30000       /* single line, Windows 95 */
#define ED_DEFLIMIT_ML 0xFFFF   /* multi-line, Windows 95 */
#define ED_MAXLIMIT 0x7FFFFFFE  /* EM_LIMITTEXT(0) */
#define ED_WHEEL_LINES 3
#define ED_OFFSCREEN (-30000)

typedef int(CALLBACK *ED_WBPROC)(LPSTR, int, int, int);

enum { BRK_END, BRK_WRAP, BRK_CRLF, BRK_SOFT };

typedef struct EDLINE {
    int start;                  /* index of the first character */
    int len;                    /* characters shown (the break is not counted) */
    int width;                  /* pixels, tabs expanded */
    int brk;                    /* BRK_* */
} EDLINE;

/* undo kinds, for coalescing */
enum { UK_OTHER, UK_TYPE, UK_BACK, UK_DEL };

/* replace_range flags */
enum { R_UNDO = 1, R_NOTIFY = 2, R_LIMIT = 4, R_SCROLL = 8, R_USER = 16, R_CONVERT = 32 };
#define R_TYPING (R_UNDO | R_NOTIFY | R_LIMIT | R_SCROLL | R_USER | R_CONVERT)

/* set_sel flags */
enum { SS_SCROLL = 1, SS_GOAL = 2 };

typedef struct EDIT {
    HWND hwnd;
    DWORD style;                /* refreshed on every message */
    BOOL multi;                 /* ES_MULTILINE, fixed at creation */
    BOOL wrap;                  /* multi-line without ES_AUTOHSCROLL and WS_HSCROLL */
    BOOL in_combo;              /* the edit field of a combo box */

    HLOCAL hloc;                /* text buffer, kept locked */
    char *text;
    int len, cap;               /* cap excludes the terminating NUL */
    BOOL handle_out;            /* the application knows the handle */
    int limit;

    EDLINE *lines;
    int nlines, lcap;
    EDLINE *tmp;                /* scratch for relayout */
    int tcap;
    int maxw;
    BOOL maxw_dirty;

    int anchor, caret;          /* selection: fixed end, moving end */
    BOOL eol;                   /* caret on a wrap point shows at the end of the upper line */
    int goal_x;                 /* column kept by Up/Down, -1 none */

    int top;                    /* first visible line */
    int xoff;                   /* horizontal scroll in pixels */
    RECT crect;                 /* client rectangle */
    RECT fmt;                   /* formatting rectangle */
    BOOL user_fmt;
    RECT ufmt;
    int wrapw;
    int lmargin, rmargin;

    HFONT font;                 /* NULL: the DC's system font */
    int lineh, avew;
    int cw[256];
    int tabdlu[ED_MAXTABS];
    int tabpx[ED_MAXTABS];
    int ntabs;
    int deftab;
    unsigned char pwchar;

    BOOL focused, modified, fmtlines, dragging, timer_on;
    int wheel;

    char *ubuf;                 /* text the last operation removed */
    int ulen, ucap;
    int upos, uins, ukind;      /* where, and how much it inserted */
    BOOL ucan;

    ED_WBPROC wbproc;

    BOOL sbv_ok, sbh_ok;
    int sbv[3], sbh[3];         /* last max, page, pos given to SetScrollInfo */
    BOOL in_sb, sb_again;
} EDIT;

/* ================================================================== small helpers */
static inline int e_min(int a, int b) { return a < b ? a : b; }
static inline int e_max(int a, int b) { return a > b ? a : b; }
static inline int e_abs(int a) { return a < 0 ? -a : a; }
static inline int e_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void *e_alloc(int n) { return HeapAlloc(GetProcessHeap(), 0, n > 0 ? n : 1); }
static void e_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

static BOOL e_grow(void **p, int *cap, int need, int elem)
{
    if (need <= *cap)
        return TRUE;
    int nc = *cap ? *cap : 16;
    while (nc < need)
        nc = nc < (1 << 20) ? nc * 2 : nc + nc / 2;
    void *q = *p ? HeapReAlloc(GetProcessHeap(), 0, *p, (SIZE_T)nc * elem) : HeapAlloc(GetProcessHeap(), 0, (SIZE_T)nc * elem);
    if (!q)
        return FALSE;
    *p = q;
    *cap = nc;
    return TRUE;
}

/* memmove to a higher, overlapping address, four bytes at a time: the rtl's
 * memmove copies that direction a byte at a time, and inserting into a
 * megabyte moves the whole tail up on every keystroke. Each word is read
 * before anything below it is written, so any distance is safe. */
static void move_up(char *d, const char *s, int n)
{
    while (n > 0 && ((ULONG_PTR)(d + n) & 3)) {
        n--;
        d[n] = s[n];
    }
    while (n >= 4) {
        n -= 4;
        *(DWORD *)(d + n) = *(const DWORD *)(s + n);
    }
    while (n > 0) {
        n--;
        d[n] = s[n];
    }
}

static BOOL rc_and(RECT *d, const RECT *a, const RECT *b)
{
    RECT r;
    r.left = e_max(a->left, b->left);
    r.top = e_max(a->top, b->top);
    r.right = e_min(a->right, b->right);
    r.bottom = e_min(a->bottom, b->bottom);
    if (r.left >= r.right || r.top >= r.bottom) {
        d->left = d->top = d->right = d->bottom = 0;
        return FALSE;
    }
    *d = r;
    return TRUE;
}

static void fill(HDC dc, const RECT *r, HBRUSH b)
{
    if (r->right <= r->left || r->bottom <= r->top || !b)
        return;
    HGDIOBJ o = SelectObject(dc, b);
    PatBlt(dc, r->left, r->top, r->right - r->left, r->bottom - r->top, PATCOPY);
    SelectObject(dc, o);
}

static EDIT *ed_get(HWND h) { return (EDIT *)GetWindowLongA(h, 0); }
static BOOL ed_alive(EDIT *ed, HWND h) { return IsWindow(h) && ed_get(h) == ed; }

static void beep(void) { MessageBeep(0); }

/* ------------------------------------------------------------------ character conversion */
static unsigned char to_upper(unsigned char c)
{
    if (c >= 'a' && c <= 'z')
        return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    if (c == 0x9A || c == 0x9C || c == 0x9E)
        return c - 16;
    if (c == 0xFF)
        return 0x9F;
    return c;
}

static unsigned char to_lower(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c == 0x8A || c == 0x8C || c == 0x8E)
        return c + 16;
    if (c == 0x9F)
        return 0xFF;
    return c;
}

/* ES_OEMCONVERT: what an ANSI character becomes after a trip through the
 * US OEM code page and back. 0 = survives unchanged. */
static const unsigned char oem_trip[128] = {
    /* 80 */ '?', '?', ',', 0, '"', '.', '+', '+', '^', '%', 'S', '<', 'O', '?', 'Z', '?',
    /* 90 */ '?', '\'', '\'', '"', '"', 0xB7, '-', '-', '~', 'T', 's', '>', 'o', '?', 'z', 'Y',
    /* A0 */ 0, 0, 0, 0, '?', 0, '|', 0, '"', 'c', 0, 0, 0, '-', 'r', '-',
    /* B0 */ 0, 0, 0, '3', '\'', 0, 0, 0, ',', '1', 0, 0, 0, 0, '?', 0,
    /* C0 */ 'A', 'A', 'A', 'A', 0, 0, 0, 0, 'E', 0, 'E', 'E', 'I', 'I', 'I', 'I',
    /* D0 */ 'D', 0, 'O', 'O', 'O', 'O', 0, 'x', 'O', 'U', 'U', 'U', 0, 'Y', '?', 0,
    /* E0 */ 0, 0, 0, 'a', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* F0 */ 'd', 0, 0, 0, 0, 'o', 0, 0, 'o', 0, 0, 0, 0, 'y', '?', 0,
};

static void convert_chars(EDIT *ed, char *s, int n)
{
    DWORD st = ed->style;
    if (!(st & (ES_UPPERCASE | ES_LOWERCASE | ES_OEMCONVERT)))
        return;
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((st & ES_OEMCONVERT) && c >= 0x80 && oem_trip[c - 0x80])
            c = oem_trip[c - 0x80];
        if (st & ES_UPPERCASE)
            c = to_upper(c);
        else if (st & ES_LOWERCASE)
            c = to_lower(c);
        s[i] = (char)c;
    }
}

/* word classes: 0 blank, 1 word, 2 punctuation, 3 line break */
static int wclass(unsigned char c)
{
    if (c == '\r' || c == '\n')
        return 3;
    if (c == ' ' || c == '\t')
        return 0;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '\'')
        return 1;
    if ((c >= 0xC0 && c != 0xD7 && c != 0xF7) || c == 0x83 || c == 0x8A || c == 0x8C || c == 0x8E || c == 0x9A ||
        c == 0x9C || c == 0x9E || c == 0x9F || c == 0xAA || c == 0xB5 || c == 0xBA)
        return 1;
    return 2;
}

/* ================================================================== text buffer */
static BOOL buf_reserve(EDIT *ed, int need)
{
    if (need <= ed->cap)
        return TRUE;
    if (need < 0 || need > ED_MAXLIMIT)
        return FALSE;
    int nc = need + need / 2 + 256;
    if (nc < need || nc > ED_MAXLIMIT)
        nc = need;
    LocalUnlock(ed->hloc);
    HLOCAL h = LocalReAlloc(ed->hloc, (SIZE_T)nc + 1, LMEM_MOVEABLE);
    if (!h) {
        ed->text = LocalLock(ed->hloc);
        return FALSE;
    }
    ed->hloc = h;
    ed->text = LocalLock(h);
    if (!ed->text)
        return FALSE;
    ed->cap = nc;
    return TRUE;
}

/* give back memory after the text shrank a lot */
static void buf_trim(EDIT *ed)
{
    if (ed->cap <= 65536 || ed->len >= ed->cap / 4)
        return;
    int nc = ed->len + ed->len / 2 + 256;
    LocalUnlock(ed->hloc);
    HLOCAL h = LocalReAlloc(ed->hloc, (SIZE_T)nc + 1, LMEM_MOVEABLE);
    if (h) {
        ed->hloc = h;
        ed->cap = nc;
    }
    ed->text = LocalLock(ed->hloc);
}

static BOOL overlaps_buffer(EDIT *ed, const char *s, int n)
{
    return s && n > 0 && s < ed->text + ed->cap + 1 && s + n > ed->text;
}

/* ================================================================== measurement */
static int tab_adv(const EDIT *ed, int x)
{
    int n = ed->ntabs;
    if (x < 0)
        x = 0;
    if (n <= 1) {
        int step = n ? ed->tabpx[0] : ed->deftab;
        if (step < 1)
            step = 1;
        return step - x % step;
    }
    for (int i = 0; i < n; i++)
        if (ed->tabpx[i] > x)
            return ed->tabpx[i] - x;
    int last = ed->tabpx[n - 1], step = last - ed->tabpx[n - 2];
    if (step < 1)
        step = ed->deftab > 0 ? ed->deftab : 1;
    int k = (x - last) / step + 1;
    return last + k * step - x;
}

/* advance of character c drawn at x (relative to the line's origin) */
static inline int cadv(const EDIT *ed, unsigned char c, int x)
{
    if (ed->multi)
        return c == '\t' ? tab_adv(ed, x) : ed->cw[c];
    return ed->pwchar ? ed->cw[ed->pwchar] : ed->cw[c];
}

static void tabs_to_pixels(EDIT *ed)
{
    ed->deftab = e_max(1, 32 * ed->avew / 4);
    for (int i = 0; i < ed->ntabs; i++)
        ed->tabpx[i] = e_max(1, (ed->tabdlu[i] * ed->avew + 2) / 4);
}

static void font_metrics(EDIT *ed)
{
    TEXTMETRICA tm;
    memset(&tm, 0, sizeof tm);
    HDC dc = GetDC(ed->hwnd);
    BOOL got_widths = FALSE;
    if (dc) {
        HGDIOBJ old = ed->font ? SelectObject(dc, ed->font) : NULL;
        GetTextMetricsA(dc, &tm);
        got_widths = GetCharWidthA(dc, 0, 255, ed->cw);
        if (old)
            SelectObject(dc, old);
        ReleaseDC(ed->hwnd, dc);
    }
    ed->lineh = tm.tmHeight > 0 ? tm.tmHeight : 16;
    ed->avew = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    for (int i = 0; i < 256; i++)
        if (!got_widths || ed->cw[i] < 0)
            ed->cw[i] = got_widths ? 0 : ed->avew;
    tabs_to_pixels(ed);
}

static int font_margin(EDIT *ed) { return ed->avew / 4 + 1; }

/* ================================================================== layout */
static inline int brk_len(int b) { return b == BRK_CRLF ? 2 : b == BRK_SOFT ? 3 : 0; }
static inline int line_next(const EDLINE *l) { return l->start + l->len + brk_len(l->brk); }
static inline int fmtw(const EDIT *ed) { return e_max(0, ed->fmt.right - ed->fmt.left); }

static int visfull(const EDIT *ed)
{
    int n = ed->lineh > 0 ? (ed->fmt.bottom - ed->fmt.top) / ed->lineh : 1;
    return n < 1 ? 1 : n;
}

/* lay out the line that starts at s */
static void layout_one(const EDIT *ed, int s, EDLINE *ln)
{
    const unsigned char *t = (const unsigned char *)ed->text;
    int n = ed->len, x = 0, i;
    ln->start = s;
    if (!ed->multi) {
        for (i = s; i < n; i++)
            x += cadv(ed, t[i], x);
        ln->len = n - s;
        ln->width = x;
        ln->brk = BRK_END;
        return;
    }
    int bi = -1, bx = 0;
    for (i = s; i < n; i++) {
        unsigned c = t[i];
        if (c == '\r') {
            /* the buffer is NUL-terminated, so looking ahead is safe */
            if (t[i + 1] == '\n') {
                ln->len = i - s;
                ln->width = x;
                ln->brk = BRK_CRLF;
                return;
            }
            if (t[i + 1] == '\r' && t[i + 2] == '\n') {
                ln->len = i - s;
                ln->width = x;
                ln->brk = BRK_SOFT;
                return;
            }
        }
        int w = c == '\t' ? tab_adv(ed, x) : ed->cw[c];
        if (ed->wrap && x + w > ed->wrapw && i > s && c != ' ' && c != '\t') {
            if (bi > s) {
                ln->len = bi - s;
                ln->width = bx;
            } else {
                ln->len = i - s;
                ln->width = x;
            }
            ln->brk = BRK_WRAP;
            return;
        }
        x += w;
        if (c == ' ' || c == '\t') {
            bi = i + 1;
            bx = x;
        }
    }
    ln->len = n - s;
    ln->width = x;
    ln->brk = BRK_END;
}

/* the line holding character position pos (a wrap point belongs to the lower line) */
static int line_of(const EDIT *ed, int pos)
{
    int lo = 0, hi = ed->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (ed->lines[mid].start <= pos)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static int line_of_eol(const EDIT *ed, int pos, BOOL eol)
{
    int li = line_of(ed, pos);
    if (eol && li > 0 && pos == ed->lines[li].start && ed->lines[li - 1].brk == BRK_WRAP)
        li--;
    return li;
}

static BOOL at_wrap(const EDIT *ed, int pos)
{
    int li = line_of(ed, pos);
    return li > 0 && ed->lines[li].start == pos && ed->lines[li - 1].brk == BRK_WRAP;
}

/* when memory runs out: one line covering everything is always valid */
static void lines_fallback(EDIT *ed)
{
    ed->nlines = 1;
    ed->lines[0].start = 0;
    ed->lines[0].len = ed->len;
    ed->lines[0].width = 0;
    ed->lines[0].brk = BRK_END;
    ed->maxw_dirty = TRUE;
}

static int get_maxw(EDIT *ed)
{
    if (ed->maxw_dirty) {
        int m = 0;
        for (int i = 0; i < ed->nlines; i++)
            if (ed->lines[i].width > m)
                m = ed->lines[i].width;
        ed->maxw = m;
        ed->maxw_dirty = FALSE;
    }
    return ed->maxw;
}

static void layout_all(EDIT *ed)
{
    int s = 0;
    ed->nlines = 0;
    for (;;) {
        if (!e_grow((void **)&ed->lines, &ed->lcap, ed->nlines + 1, sizeof(EDLINE))) {
            lines_fallback(ed);
            break;
        }
        EDLINE *ln = &ed->lines[ed->nlines++];
        layout_one(ed, s, ln);
        if (ln->brk == BRK_END)
            break;
        s = line_next(ln);
    }
    ed->maxw_dirty = TRUE;
}

static BOOL has_blank(const EDIT *ed, int from, int to)
{
    for (int i = from; i < to; i++)
        if (ed->text[i] == ' ' || ed->text[i] == '\t')
            return TRUE;
    return FALSE;
}

/* The text now holds n new characters at a where [a, b) used to be. Fix the
 * line array; report the first changed line and how many lines replaced how
 * many (nold < 0: everything was laid out again). */
static void relayout(EDIT *ed, int a, int b, int n, int *first, int *nnew, int *nold)
{
    int delta = n - (b - a);
    int L = line_of(ed, a);
    if (ed->wrap) {
        /* a wrapped line's break depends on the first word of the next line:
         * go back while the edit lies inside that word */
        int lim = a;
        while (L > 0 && ed->lines[L - 1].brk == BRK_WRAP && !has_blank(ed, ed->lines[L].start, lim)) {
            lim = ed->lines[L].start;
            L--;
        }
    }
    int s = ed->lines[L].start, M = L, cnt = 0, stop = a + n;
    for (;;) {
        if (!e_grow((void **)&ed->tmp, &ed->tcap, cnt + 1, sizeof(EDLINE))) {
            layout_all(ed);
            *first = 0;
            *nnew = ed->nlines;
            *nold = -1;
            return;
        }
        EDLINE *ln = &ed->tmp[cnt++];
        layout_one(ed, s, ln);
        if (ln->brk == BRK_END) {
            M = ed->nlines;
            break;
        }
        int next = line_next(ln);
        if (next >= stop) {
            /* resynchronise with an untouched old line */
            while (M < ed->nlines && (ed->lines[M].start < b || ed->lines[M].start + delta < next))
                M++;
            if (M < ed->nlines && ed->lines[M].start + delta == next)
                break;
        }
        s = next;
    }
    int old = M - L, total = ed->nlines - old + cnt;
    if (!e_grow((void **)&ed->lines, &ed->lcap, total, sizeof(EDLINE))) {
        lines_fallback(ed);
        *first = 0;
        *nnew = 1;
        *nold = -1;
        return;
    }
    for (int i = L; i < M; i++)
        if (ed->lines[i].width >= ed->maxw)
            ed->maxw_dirty = TRUE;
    memmove(&ed->lines[L + cnt], &ed->lines[M], (ed->nlines - M) * sizeof(EDLINE));
    memcpy(&ed->lines[L], ed->tmp, cnt * sizeof(EDLINE));
    ed->nlines = total;
    if (delta)
        for (int i = L + cnt; i < total; i++)
            ed->lines[i].start += delta;
    if (!ed->maxw_dirty)
        for (int i = 0; i < cnt; i++)
            if (ed->tmp[i].width > ed->maxw)
                ed->maxw = ed->tmp[i].width;
    *first = L;
    *nnew = cnt;
    *nold = old;
}

/* ================================================================== positions */
static int norm_pos(const EDIT *ed, int p)
{
    if (p < 0)
        p = 0;
    if (p > ed->len)
        p = ed->len;
    const EDLINE *l = &ed->lines[line_of(ed, p)];
    if (p > l->start + l->len)
        p = l->start + l->len;      /* never inside a line break */
    return p;
}

/* like norm_pos, but a position inside a line break moves past it: where
 * the caret goes after an edit that itself formed the break */
static int norm_fwd(const EDIT *ed, int p)
{
    if (p < 0)
        p = 0;
    if (p > ed->len)
        p = ed->len;
    int li = line_of(ed, p);
    const EDLINE *l = &ed->lines[li];
    if (p > l->start + l->len)
        p = li + 1 < ed->nlines ? ed->lines[li + 1].start : l->start + l->len;
    return p;
}

static int next_pos(const EDIT *ed, int p)
{
    if (p >= ed->len)
        return ed->len;
    int li = line_of(ed, p);
    const EDLINE *l = &ed->lines[li];
    if (p < l->start + l->len)
        return p + 1;
    return li + 1 < ed->nlines ? ed->lines[li + 1].start : ed->len;
}

static int prev_pos(const EDIT *ed, int p)
{
    if (p <= 0)
        return 0;
    int li = line_of(ed, p);
    const EDLINE *l = &ed->lines[li];
    if (p > l->start)
        return p - 1;
    if (li == 0)
        return 0;
    const EDLINE *pl = &ed->lines[li - 1];
    return pl->brk == BRK_WRAP ? p - 1 : pl->start + pl->len;
}

/* x of the line's origin inside the formatting rectangle (alignment) */
static int line_x0(const EDIT *ed, int li)
{
    int align = ed->style & (ES_CENTER | ES_RIGHT);
    if (!align)
        return 0;
    int w = fmtw(ed), lw = ed->lines[li].width;
    if (lw >= w)
        return 0;
    if (align & ES_RIGHT)
        return e_max(0, w - lw - 1);
    return (w - lw) / 2;
}

/* pixels from the line's origin to position pos */
static int line_pos_x(const EDIT *ed, int li, int pos)
{
    const EDLINE *l = &ed->lines[li];
    const unsigned char *t = (const unsigned char *)ed->text;
    int end = e_min(pos, l->start + l->len), x = 0;
    for (int i = l->start; i < end; i++)
        x += cadv(ed, t[i], x);
    return x;
}

/* the position nearest to tx pixels from the line's origin */
static int pos_at_x(const EDIT *ed, int li, int tx, BOOL *eol)
{
    const EDLINE *l = &ed->lines[li];
    const unsigned char *t = (const unsigned char *)ed->text;
    int i = l->start, end = l->start + l->len, x = 0;
    if (eol)
        *eol = FALSE;
    if (tx <= 0)
        return i;
    for (; i < end; i++) {
        int w = cadv(ed, t[i], x);
        if (tx < x + (w + 1) / 2)
            return i;
        x += w;
    }
    if (eol)
        *eol = l->brk == BRK_WRAP;
    return end;
}

static void pos_to_client(const EDIT *ed, int pos, BOOL eol, int *px, int *py)
{
    int li = line_of_eol(ed, pos, eol);
    *px = ed->fmt.left - ed->xoff + line_x0(ed, li) + line_pos_x(ed, li, pos);
    *py = ed->fmt.top + (li - ed->top) * ed->lineh;
}

static int client_to_pos(const EDIT *ed, int x, int y, BOOL *eol)
{
    int li = 0;
    if (ed->multi) {
        int dy = y - ed->fmt.top;
        int row = dy >= 0 ? dy / ed->lineh : -((-dy + ed->lineh - 1) / ed->lineh);
        li = e_clamp(ed->top + row, 0, ed->nlines - 1);
    }
    return pos_at_x(ed, li, x - (ed->fmt.left - ed->xoff + line_x0(ed, li)), eol);
}

/* ================================================================== geometry */
static void calc_fmt(EDIT *ed)
{
    RECT c;
    GetClientRect(ed->hwnd, &c);
    ed->crect = c;
    RECT r;
    if (ed->user_fmt)
        r = ed->ufmt;
    else {
        r = c;
        r.left += ed->lmargin;
        r.right -= ed->rmargin;
        if (!ed->multi) {
            int off = (r.bottom - r.top - ed->lineh) / 2;
            off = e_clamp(off, 0, 2);
            r.top += off;
            r.bottom = r.top + ed->lineh;
        }
    }
    if (r.right < r.left)
        r.right = r.left;
    if (r.bottom < r.top)
        r.bottom = r.top;
    ed->fmt = r;
    /* a window with no width yet (created at 0x0, sized later) does not wrap */
    ed->wrapw = r.right > r.left ? r.right - r.left : 0x3FFFFFFF;
}

static int max_top(const EDIT *ed) { return ed->multi ? e_max(0, ed->nlines - visfull(ed)) : 0; }

static BOOL hscroll_allowed(const EDIT *ed)
{
    if (ed->wrap)
        return FALSE;
    return ed->multi || (ed->style & ES_AUTOHSCROLL);
}

static int max_xoff(EDIT *ed)
{
    if (!hscroll_allowed(ed))
        return 0;
    int w = fmtw(ed);
    return e_max(0, get_maxw(ed) + w / 4 + 1 - w);
}

/* ================================================================== invalidation */
static void inval_fmt(EDIT *ed)
{
    RECT r;
    if (rc_and(&r, &ed->fmt, &ed->crect))
        InvalidateRect(ed->hwnd, &r, FALSE);
}

/* rows of lines [l0, l1); a large l1 reaches the bottom of the rectangle */
static void inval_rows(EDIT *ed, int l0, int l1)
{
    if (!ed->multi) {
        inval_fmt(ed);
        return;
    }
    int vis_end = ed->top + visfull(ed) + 2;
    l0 = e_max(l0, ed->top);
    BOOL to_bottom = l1 >= vis_end;
    if (l1 > vis_end)
        l1 = vis_end;
    if (l0 >= l1)
        return;
    RECT r;
    r.left = ed->fmt.left;
    r.right = ed->fmt.right;
    r.top = ed->fmt.top + (l0 - ed->top) * ed->lineh;
    r.bottom = to_bottom ? ed->fmt.bottom : ed->fmt.top + (l1 - ed->top) * ed->lineh;
    RECT c;
    if (rc_and(&c, &r, &ed->fmt) && rc_and(&c, &c, &ed->crect))
        InvalidateRect(ed->hwnd, &c, FALSE);
}

static void inval_chars(EDIT *ed, int p0, int p1)
{
    if (p0 > p1) {
        int t = p0;
        p0 = p1;
        p1 = t;
    }
    int l0 = line_of(ed, p0), l1 = line_of(ed, p1);
    if (l0 > 0 && ed->lines[l0].start == p0)
        l0--;       /* a wrap point may be drawn at the end of the line above */
    inval_rows(ed, l0, l1 + 1);
}

static BOOL sel_visible(const EDIT *ed) { return ed->focused || (ed->style & ES_NOHIDESEL); }

static void inval_sel(EDIT *ed)
{
    if (ed->anchor != ed->caret)
        inval_chars(ed, ed->anchor, ed->caret);
}

/* ================================================================== caret, scroll bars, scrolling */
static void update_caret(EDIT *ed)
{
    if (!ed->focused)
        return;
    int x, y;
    pos_to_client(ed, ed->caret, ed->eol, &x, &y);
    if (x < ed->fmt.left - 1 || x > ed->fmt.right || y < ed->fmt.top || y >= ed->fmt.bottom)
        x = y = ED_OFFSCREEN;
    SetCaretPos(x, y);
}

static void update_scrollbars(EDIT *ed)
{
    if (ed->in_sb) {
        ed->sb_again = TRUE;
        return;
    }
    ed->in_sb = TRUE;
    for (int pass = 0; pass < 3; pass++) {
        ed->sb_again = FALSE;
        DWORD st = GetWindowLongA(ed->hwnd, GWL_STYLE);
        if (st & WS_VSCROLL) {
            int v[3];
            v[0] = ed->multi ? e_max(0, ed->nlines - 1) : 0;
            v[1] = ed->multi ? visfull(ed) : 1;
            v[2] = ed->multi ? ed->top : 0;
            if (!ed->sbv_ok || v[0] != ed->sbv[0] || v[1] != ed->sbv[1] || v[2] != ed->sbv[2]) {
                SCROLLINFO si;
                memset(&si, 0, sizeof si);
                si.cbSize = sizeof si;
                si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
                si.nMin = 0;
                si.nMax = v[0];
                si.nPage = v[1];
                si.nPos = v[2];
                memcpy(ed->sbv, v, sizeof v);
                ed->sbv_ok = TRUE;
                SetScrollInfo(ed->hwnd, SB_VERT, &si, TRUE);
            }
        }
        if (st & WS_HSCROLL) {
            int w = fmtw(ed), v[3];
            v[0] = hscroll_allowed(ed) ? get_maxw(ed) + w / 4 : 0;
            v[1] = e_max(1, w);
            v[2] = ed->xoff;
            if (!ed->sbh_ok || v[0] != ed->sbh[0] || v[1] != ed->sbh[1] || v[2] != ed->sbh[2]) {
                SCROLLINFO si;
                memset(&si, 0, sizeof si);
                si.cbSize = sizeof si;
                si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
                si.nMin = 0;
                si.nMax = v[0];
                si.nPage = v[1];
                si.nPos = v[2];
                memcpy(ed->sbh, v, sizeof v);
                ed->sbh_ok = TRUE;
                SetScrollInfo(ed->hwnd, SB_HORZ, &si, TRUE);
            }
        }
        if (!ed->sb_again)
            break;
    }
    ed->in_sb = FALSE;
}

/* move the view; pixels already on screen are moved rather than redrawn */
static void scroll_view(EDIT *ed, int ntop, int nx)
{
    ntop = e_clamp(ntop, 0, max_top(ed));
    nx = e_clamp(nx, 0, max_xoff(ed));
    int dl = ed->top - ntop, dx = ed->xoff - nx;
    if (!dl && !dx)
        return;
    ed->top = ntop;
    ed->xoff = nx;
    RECT r;
    if (rc_and(&r, &ed->fmt, &ed->crect)) {
        int dy = e_abs(dl) < rect_h(&r) ? dl * ed->lineh : rect_h(&r);
        if (e_abs(dy) < rect_h(&r) && e_abs(dx) < rect_w(&r) && IsWindowVisible(ed->hwnd))
            ScrollWindowEx(ed->hwnd, dx, dy, &r, &r, NULL, NULL, SW_INVALIDATE);
        else
            InvalidateRect(ed->hwnd, &r, FALSE);
    }
    update_caret(ed);
    update_scrollbars(ed);
}

static void ensure_visible(EDIT *ed)
{
    int li = line_of_eol(ed, ed->caret, ed->eol);
    int ntop = ed->top, nx = ed->xoff;
    if (ed->multi) {
        int vis = visfull(ed);
        if (li < ntop)
            ntop = li;
        else if (li >= ntop + vis)
            ntop = li - vis + 1;
    }
    if (hscroll_allowed(ed)) {
        int w = fmtw(ed), jump = e_max(ed->avew, w / 4);
        int x = line_x0(ed, li) + line_pos_x(ed, li, ed->caret);
        if (x < nx)
            nx = e_max(0, x - jump);
        else if (x >= nx + w)
            nx = x - w + jump;
    }
    scroll_view(ed, ntop, nx);
}

/* ================================================================== notifications */
static BOOL notify(EDIT *ed, WORD code)
{
    HWND h = ed->hwnd, p = GetParent(h);
    if (p) {
        WORD id = (WORD)GetWindowLongA(h, GWL_ID);
        SendMessageA(p, WM_COMMAND, MAKEWPARAM(id, code), (LPARAM)h);
    }
    return ed_alive(ed, h);
}

/* ================================================================== selection */
static void set_sel(EDIT *ed, int anchor, int caret, BOOL eol, int flags)
{
    anchor = norm_pos(ed, anchor);
    caret = norm_pos(ed, caret);
    if (eol && !at_wrap(ed, caret))
        eol = FALSE;
    if (sel_visible(ed)) {
        int o0 = e_min(ed->anchor, ed->caret), o1 = e_max(ed->anchor, ed->caret);
        int n0 = e_min(anchor, caret), n1 = e_max(anchor, caret);
        if (o0 != n0 || o1 != n1) {
            if (o0 == o1)
                inval_chars(ed, n0, n1);
            else if (n0 == n1)
                inval_chars(ed, o0, o1);
            else {
                inval_chars(ed, e_min(o0, n0), e_max(o0, n0));
                inval_chars(ed, e_min(o1, n1), e_max(o1, n1));
            }
        }
    }
    ed->anchor = anchor;
    ed->caret = caret;
    ed->eol = eol;
    if (!(flags & SS_GOAL))
        ed->goal_x = -1;
    if (flags & SS_SCROLL)
        ensure_visible(ed);
    update_caret(ed);
}

static void move_to(EDIT *ed, int pos, BOOL eol, BOOL extend, int flags)
{
    set_sel(ed, extend ? ed->anchor : pos, pos, eol, SS_SCROLL | flags);
}

/* ================================================================== undo */
static void undo_clear(EDIT *ed)
{
    ed->ucan = FALSE;
    ed->ulen = 0;
    ed->uins = 0;
    ed->upos = 0;
    ed->ukind = UK_OTHER;
    if (ed->ucap > 4096) {
        e_free(ed->ubuf);
        ed->ubuf = NULL;
        ed->ucap = 0;
    }
}

static BOOL undo_room(EDIT *ed, int n) { return e_grow((void **)&ed->ubuf, &ed->ucap, n, 1); }

static void undo_record(EDIT *ed, int a, const char *del, int ndel, int nins, int kind)
{
    if (ed->ucan) {
        if (kind == UK_TYPE && ed->ukind == UK_TYPE && ndel == 0 && a == ed->upos + ed->uins) {
            ed->uins += nins;
            return;
        }
        if (kind == UK_BACK && nins == 0) {
            if (ed->ukind == UK_TYPE && ed->uins >= ndel && a + ndel == ed->upos + ed->uins) {
                ed->uins -= ndel;       /* rubbed out what was just typed */
                return;
            }
            if (ed->ukind == UK_BACK && a + ndel == ed->upos && undo_room(ed, ed->ulen + ndel)) {
                move_up(ed->ubuf + ndel, ed->ubuf, ed->ulen);
                memcpy(ed->ubuf, del, ndel);
                ed->ulen += ndel;
                ed->upos = a;
                return;
            }
        }
        if (kind == UK_DEL && ed->ukind == UK_DEL && nins == 0 && a == ed->upos && undo_room(ed, ed->ulen + ndel)) {
            memcpy(ed->ubuf + ed->ulen, del, ndel);
            ed->ulen += ndel;
            return;
        }
    }
    if (ndel && !undo_room(ed, ndel)) {
        undo_clear(ed);
        return;
    }
    if (ndel)
        memcpy(ed->ubuf, del, ndel);
    ed->ulen = ndel;
    ed->upos = a;
    ed->uins = nins;
    ed->ukind = kind;
    ed->ucan = TRUE;
}

/* ================================================================== changing the text */
/* replace [a, b) with n characters; lays out and invalidates. Nothing else. */
static BOOL apply_change(EDIT *ed, int a, int b, const char *s, int n)
{
    int newlen = ed->len - (b - a) + n;
    if (!buf_reserve(ed, newlen))
        return FALSE;
    char *t = ed->text;
    if (a + n > b)
        move_up(t + a + n, t + b, ed->len - b + 1);
    else if (a + n < b)
        memmove(t + a + n, t + b, ed->len - b + 1);
    if (n)
        memcpy(t + a, s, n);
    ed->len = newlen;
    int first, nnew, nold;
    relayout(ed, a, b, n, &first, &nnew, &nold);
    if (!ed->multi || nold < 0)
        inval_rows(ed, 0, 0x7FFFFFFF);
    else if (nnew == nold)
        inval_rows(ed, first, first + nnew);
    else
        inval_rows(ed, first, 0x7FFFFFFF);
    return TRUE;
}

/* after a change: view, scroll bars, caret and the parent. FALSE: the window is gone */
static BOOL finish_change(EDIT *ed, int flags, BOOL maxtext)
{
    HWND h = ed->hwnd;
    scroll_view(ed, ed->top, ed->xoff);
    if (flags & R_SCROLL)
        ensure_visible(ed);
    update_scrollbars(ed);
    update_caret(ed);
    if (maxtext && !notify(ed, EN_MAXTEXT))
        return FALSE;
    if (flags & R_NOTIFY) {
        if (!notify(ed, EN_UPDATE))
            return FALSE;
        UpdateWindow(h);
        if (!notify(ed, EN_CHANGE))
            return FALSE;
    }
    return TRUE;
}

static int span_width(const EDIT *ed, int a, int b)
{
    int w = 0;
    for (int i = a; i < b; i++)
        w += cadv(ed, (unsigned char)ed->text[i], 0);
    return w;
}

/* The one path for edits made by the user or by EM_REPLACESEL.
 * Returns 1 changed, 0 nothing done, -1 the window was destroyed. */
static int replace_range(EDIT *ed, int a, int b, const char *s, int n, int flags, int kind)
{
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    a = norm_pos(ed, a);
    b = norm_pos(ed, b);
    if (n < 0)
        n = 0;
    char *ins = NULL;
    if (n) {
        ins = e_alloc(n + 1);
        if (!ins) {
            notify(ed, EN_ERRSPACE);
            return 0;
        }
        memcpy(ins, s, n);
        ins[n] = 0;
        if (flags & R_CONVERT)
            convert_chars(ed, ins, n);
    }
    BOOL maxtext = FALSE;
    if (flags & R_LIMIT) {
        int room = ed->limit - (ed->len - (b - a));
        if (room < 0)
            room = 0;
        if (n > room) {
            n = room;
            if (n > 0 && ins[n - 1] == '\r' && ins[n] == '\n')
                n--;        /* never keep half a line break */
            maxtext = TRUE;
        }
    }
    if ((flags & R_USER) && !ed->multi && !(ed->style & ES_AUTOHSCROLL)) {
        /* no horizontal scrolling: only what fits may be typed */
        int room = fmtw(ed) - (ed->lines[0].width - span_width(ed, a, b));
        int k = 0, w = 0;
        while (k < n) {
            int cw = cadv(ed, (unsigned char)ins[k], 0);
            if (w + cw > room)
                break;
            w += cw;
            k++;
        }
        if (k < n) {
            n = k;
            maxtext = TRUE;
        }
    }
    if (n == 0 && a == b) {
        e_free(ins);
        if (maxtext) {
            if (flags & R_USER)
                beep();
            if (!notify(ed, EN_MAXTEXT))
                return -1;
        }
        return 0;
    }
    int ndel = b - a;
    char *del = NULL;
    if (ndel) {
        del = e_alloc(ndel);
        if (!del) {
            e_free(ins);
            notify(ed, EN_ERRSPACE);
            return 0;
        }
        memcpy(del, ed->text + a, ndel);
    }
    int old_lines = ed->nlines;
    if (sel_visible(ed))
        inval_sel(ed);
    if (!apply_change(ed, a, b, ins, n)) {
        e_free(ins);
        e_free(del);
        return notify(ed, EN_ERRSPACE) ? 0 : -1;
    }
    if ((flags & R_USER) && ed->multi && !(ed->style & (ES_AUTOVSCROLL | WS_VSCROLL)) &&
        ed->nlines > old_lines && ed->nlines > visfull(ed)) {
        /* no vertical scrolling: the text may not grow past the window */
        apply_change(ed, a, a + n, del, ndel);
        e_free(ins);
        e_free(del);
        beep();
        return notify(ed, EN_MAXTEXT) ? 0 : -1;
    }
    if (flags & R_UNDO)
        undo_record(ed, a, del, ndel, n, kind);
    else
        undo_clear(ed);
    e_free(ins);
    e_free(del);
    ed->modified = TRUE;
    ed->anchor = ed->caret = norm_fwd(ed, a + n);
    ed->eol = FALSE;
    ed->goal_x = -1;
    return finish_change(ed, flags, maxtext) ? 1 : -1;
}

static int replace_sel(EDIT *ed, const char *s, int n, int flags, int kind)
{
    return replace_range(ed, ed->anchor, ed->caret, s, n, flags, kind);
}

/* WM_SETTEXT, creation: replace everything, reset the view */
static BOOL set_text(EDIT *ed, const char *s, BOOL notify_change)
{
    if (!s)
        s = "";
    int n = lstrlenA(s);
    char *copy = NULL;
    if ((ed->style & (ES_UPPERCASE | ES_LOWERCASE | ES_OEMCONVERT)) || overlaps_buffer(ed, s, n + 1)) {
        copy = e_alloc(n + 1);
        if (!copy) {
            notify(ed, EN_ERRSPACE);
            return FALSE;
        }
        memcpy(copy, s, n + 1);
        convert_chars(ed, copy, n);
        s = copy;
    }
    if (!buf_reserve(ed, n)) {
        e_free(copy);
        notify(ed, EN_ERRSPACE);
        return FALSE;
    }
    memcpy(ed->text, s, n);
    ed->text[n] = 0;
    ed->len = n;
    e_free(copy);
    buf_trim(ed);
    layout_all(ed);
    undo_clear(ed);
    ed->modified = FALSE;
    ed->anchor = ed->caret = 0;
    ed->eol = FALSE;
    ed->goal_x = -1;
    ed->top = 0;
    ed->xoff = 0;
    InvalidateRect(ed->hwnd, NULL, FALSE);
    update_scrollbars(ed);
    update_caret(ed);
    if (notify_change) {
        if (!notify(ed, EN_UPDATE))
            return TRUE;
        UpdateWindow(ed->hwnd);
        notify(ed, EN_CHANGE);
    }
    return TRUE;
}

/* the view after the text was rebuilt wholesale */
static void after_rebuild(EDIT *ed, int anchor, int caret)
{
    layout_all(ed);
    undo_clear(ed);
    ed->anchor = norm_pos(ed, anchor);
    ed->caret = norm_pos(ed, caret);
    ed->eol = FALSE;
    ed->goal_x = -1;
    ed->top = e_clamp(ed->top, 0, max_top(ed));
    ed->xoff = e_clamp(ed->xoff, 0, max_xoff(ed));
    InvalidateRect(ed->hwnd, NULL, FALSE);
    update_scrollbars(ed);
    update_caret(ed);
}

/* EM_FMTLINES(FALSE): drop stored soft breaks */
static void strip_soft_breaks(EDIT *ed)
{
    char *t = ed->text;
    int r = 0, w = 0, n = ed->len, na = -1, nc = -1;
    BOOL any = FALSE;
    while (r < n) {
        if (t[r] == '\r' && t[r + 1] == '\r' && t[r + 2] == '\n') {
            if (na < 0 && ed->anchor >= r && ed->anchor < r + 3)
                na = w;
            if (nc < 0 && ed->caret >= r && ed->caret < r + 3)
                nc = w;
            r += 3;
            any = TRUE;
            continue;
        }
        if (na < 0 && ed->anchor == r)
            na = w;
        if (nc < 0 && ed->caret == r)
            nc = w;
        t[w++] = t[r++];
    }
    if (!any)
        return;
    if (na < 0)
        na = w;
    if (nc < 0)
        nc = w;
    t[w] = 0;
    ed->len = w;
    after_rebuild(ed, na, nc);
}

/* EM_GETHANDLE with EM_FMTLINES(TRUE): the buffer must hold the soft breaks */
static void store_soft_breaks(EDIT *ed)
{
    int k = 0;
    for (int i = 0; i < ed->nlines; i++)
        if (ed->lines[i].brk == BRK_WRAP)
            k++;
    if (!k || ed->len + 3 * k > ED_MAXLIMIT)
        return;
    int nl = ed->len + 3 * k, n = 0, added = 0, na = ed->anchor, nc = ed->caret;
    char *tmp = e_alloc(nl + 1);
    if (!tmp)
        return;
    for (int i = 0; i < ed->nlines; i++) {
        const EDLINE *l = &ed->lines[i];
        int seg = line_next(l) - l->start;
        if (ed->anchor >= l->start && ed->anchor < l->start + seg)
            na = ed->anchor + added;
        if (ed->caret >= l->start && ed->caret < l->start + seg)
            nc = ed->caret + added;
        memcpy(tmp + n, ed->text + l->start, seg);
        n += seg;
        if (l->brk == BRK_WRAP) {
            memcpy(tmp + n, "\r\r\n", 3);
            n += 3;
            added += 3;
        }
    }
    if (ed->anchor >= ed->len)
        na = nl;
    if (ed->caret >= ed->len)
        nc = nl;
    tmp[n] = 0;
    if (buf_reserve(ed, nl)) {
        memcpy(ed->text, tmp, nl + 1);
        ed->len = nl;
        after_rebuild(ed, na, nc);
    }
    e_free(tmp);
}

/* ================================================================== undo, clipboard */
static BOOL do_undo(EDIT *ed)
{
    if (!ed->ucan || (ed->style & ES_READONLY))
        return FALSE;
    int a = e_min(ed->upos, ed->len), b = e_min(ed->upos + ed->uins, ed->len);
    int nrem = b - a;
    char *removed = e_alloc(nrem);
    char *reins = e_alloc(ed->ulen);
    if (!removed || !reins) {
        e_free(removed);
        e_free(reins);
        return FALSE;
    }
    memcpy(removed, ed->text + a, nrem);
    if (ed->ulen)
        memcpy(reins, ed->ubuf, ed->ulen);
    int nins = ed->ulen;
    if (sel_visible(ed))
        inval_sel(ed);
    if (!apply_change(ed, a, b, reins, nins)) {
        e_free(removed);
        e_free(reins);
        notify(ed, EN_ERRSPACE);
        return FALSE;
    }
    /* the undo of the undo puts it back */
    if (undo_room(ed, nrem)) {
        memcpy(ed->ubuf, removed, nrem);
        ed->ulen = nrem;
        ed->upos = a;
        ed->uins = nins;
        ed->ukind = UK_OTHER;
        ed->ucan = TRUE;
    } else
        undo_clear(ed);
    e_free(removed);
    e_free(reins);
    ed->modified = TRUE;
    ed->anchor = norm_pos(ed, a);
    ed->caret = norm_fwd(ed, a + nins);
    ed->eol = FALSE;
    ed->goal_x = -1;
    finish_change(ed, R_NOTIFY | R_SCROLL, FALSE);
    return TRUE;
}

static void do_copy(EDIT *ed)
{
    int s0 = e_min(ed->anchor, ed->caret), s1 = e_max(ed->anchor, ed->caret);
    if (s0 == s1 || ed->pwchar)
        return;
    int n = s1 - s0;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, (SIZE_T)n + 1);
    if (!g)
        return;
    char *p = GlobalLock(g);
    if (!p) {
        GlobalFree(g);
        return;
    }
    memcpy(p, ed->text + s0, n);
    p[n] = 0;
    GlobalUnlock(g);
    if (!OpenClipboard(ed->hwnd)) {
        GlobalFree(g);
        return;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_TEXT, g))
        GlobalFree(g);
    CloseClipboard();
}

static int do_clear(EDIT *ed)
{
    if ((ed->style & ES_READONLY) || ed->anchor == ed->caret)
        return 0;
    return replace_sel(ed, NULL, 0, R_UNDO | R_NOTIFY | R_SCROLL, UK_OTHER);
}

static void do_cut(EDIT *ed)
{
    if ((ed->style & ES_READONLY) || ed->pwchar || ed->anchor == ed->caret)
        return;
    do_copy(ed);
    do_clear(ed);
}

static void do_paste(EDIT *ed)
{
    if (ed->style & ES_READONLY)
        return;
    if (!OpenClipboard(ed->hwnd))
        return;
    char *copy = NULL;
    int n = 0;
    HANDLE g = GetClipboardData(CF_TEXT);
    if (g) {
        const char *p = GlobalLock(g);
        if (p) {
            int size = (int)GlobalSize(g);
            if (size <= 0)
                size = 0x7FFFFFFF;
            while (n < size && p[n])
                n++;
            if (!ed->multi) {
                /* a single line takes the first line only */
                int k = 0;
                while (k < n && p[k] != '\r' && p[k] != '\n')
                    k++;
                n = k;
            }
            copy = e_alloc(n + 1);
            if (copy)
                memcpy(copy, p, n);
            GlobalUnlock(g);
        }
    }
    CloseClipboard();
    if (!copy)
        return;
    replace_sel(ed, copy, n, R_UNDO | R_NOTIFY | R_LIMIT | R_SCROLL | R_USER | R_CONVERT, UK_OTHER);
    e_free(copy);
}

/* ================================================================== words */
static int word_right(EDIT *ed, int p)
{
    if (ed->wbproc)
        return norm_pos(ed, ed->wbproc(ed->text, p, ed->len, WB_RIGHT));
    const unsigned char *t = (const unsigned char *)ed->text;
    int n = ed->len;
    if (p >= n)
        return n;
    int c = wclass(t[p]);
    if (c == 3)
        p = next_pos(ed, p);
    else if (c != 0)
        while (p < n && wclass(t[p]) == c)
            p++;
    while (p < n && wclass(t[p]) == 0)
        p++;
    return norm_pos(ed, p);
}

static int word_left(EDIT *ed, int p)
{
    if (ed->wbproc)
        return norm_pos(ed, ed->wbproc(ed->text, p, ed->len, WB_LEFT));
    const unsigned char *t = (const unsigned char *)ed->text;
    if (p <= 0)
        return 0;
    while (p > 0 && wclass(t[p - 1]) == 0)
        p--;
    if (p > 0 && wclass(t[p - 1]) == 3)
        return prev_pos(ed, p);
    int c = p > 0 ? wclass(t[p - 1]) : 0;
    while (p > 0 && wclass(t[p - 1]) == c)
        p--;
    return p;
}

static void select_word(EDIT *ed, int p)
{
    const unsigned char *t = (const unsigned char *)ed->text;
    const EDLINE *l = &ed->lines[line_of(ed, p)];
    int ls = l->start, le = l->start + l->len, s, e;
    if (p >= le && p > ls)
        p = le - 1;
    if (p >= le) {
        set_sel(ed, p, p, FALSE, SS_SCROLL);
        return;
    }
    if (ed->wbproc) {
        s = ed->wbproc(ed->text, p + 1, ed->len, WB_LEFT);
        e = ed->wbproc(ed->text, p, ed->len, WB_RIGHT);
        if (s > p)
            s = p;
        if (e <= p)
            e = p + 1;
    } else {
        int c = wclass(t[p]);
        s = e = p;
        while (s > ls && wclass(t[s - 1]) == c)
            s--;
        while (e < le && wclass(t[e]) == c)
            e++;
        if (c != 0)
            while (e < le && wclass(t[e]) == 0)
                e++;
    }
    set_sel(ed, s, e, TRUE, SS_SCROLL);
}

/* ================================================================== painting */
static HBRUSH ctl_brush(EDIT *ed, HDC dc)
{
    BOOL gray = (ed->style & (ES_READONLY | WS_DISABLED)) != 0;
    int bg = gray ? COLOR_3DFACE : COLOR_WINDOW;
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    SetBkColor(dc, GetSysColor(bg));
    HWND p = GetParent(ed->hwnd);
    HBRUSH br = NULL;
    if (p)
        br = (HBRUSH)SendMessageA(p, gray ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT, (WPARAM)dc, (LPARAM)ed->hwnd);
    if (!br)
        br = GetSysColorBrush(bg);
    return br;
}

static void out_text(EDIT *ed, HDC dc, int x, int y, int from, int n)
{
    if (!ed->pwchar) {
        ExtTextOutA(dc, x, y, 0, NULL, ed->text + from, n, NULL);
        return;
    }
    char buf[128];
    int w = ed->cw[ed->pwchar];
    memset(buf, ed->pwchar, sizeof buf);
    while (n > 0) {
        int k = n > (int)sizeof buf ? (int)sizeof buf : n;
        ExtTextOutA(dc, x, y, 0, NULL, buf, k, NULL);
        x += k * w;
        n -= k;
    }
}

typedef struct PAINTCTX {
    HDC dc;
    RECT vis;                   /* formatting rectangle within the update area */
    int s0, s1;                 /* highlighted range */
    COLORREF text, hitext;
    HBRUSH hibrush;
} PAINTCTX;

static void draw_line(EDIT *ed, const PAINTCTX *pc, int li, int y)
{
    const EDLINE *ln = &ed->lines[li];
    const unsigned char *t = (const unsigned char *)ed->text;
    int ox = ed->fmt.left - ed->xoff + line_x0(ed, li);
    int i = ln->start, end = ln->start + ln->len, x = 0;
    int vl = pc->vis.left - ox, vr = pc->vis.right - ox;
    while (i < end) {               /* skip what lies left of the view */
        int w = cadv(ed, t[i], x);
        if (x + w > vl)
            break;
        x += w;
        i++;
    }
    while (i < end && x < vr) {
        BOOL sel = i >= pc->s0 && i < pc->s1;
        int stop = end;
        if (sel) {
            if (pc->s1 < stop)
                stop = pc->s1;
        } else if (pc->s0 > i && pc->s0 < stop)
            stop = pc->s0;
        if (ed->multi && t[i] == '\t') {
            int w = tab_adv(ed, x);
            if (sel) {
                RECT r = { ox + x, y, ox + x + w, y + ed->lineh };
                fill(pc->dc, &r, pc->hibrush);
            }
            x += w;
            i++;
            continue;
        }
        int j = i, rx = x;
        while (j < stop && rx < vr && !(ed->multi && t[j] == '\t')) {
            rx += cadv(ed, t[j], rx);
            j++;
        }
        if (sel) {
            RECT r = { ox + x, y, ox + rx, y + ed->lineh };
            fill(pc->dc, &r, pc->hibrush);
            SetTextColor(pc->dc, pc->hitext);
        } else
            SetTextColor(pc->dc, pc->text);
        out_text(ed, pc->dc, ox + x, y, i, j - i);
        x = rx;
        i = j;
    }
}

static void paint(EDIT *ed, HDC dc, const RECT *area)
{
    HWND h = ed->hwnd;
    RECT upd;
    if (!rc_and(&upd, area, &ed->crect))
        return;
    int saved = SaveDC(dc);
    HBRUSH br = ctl_brush(ed, dc);
    if (!ed_alive(ed, h))
        return;
    PAINTCTX pc;
    pc.dc = dc;
    pc.text = (ed->style & WS_DISABLED) ? GetSysColor(COLOR_GRAYTEXT) : GetTextColor(dc);
    pc.hitext = GetSysColor(COLOR_HIGHLIGHTTEXT);
    pc.hibrush = GetSysColorBrush(COLOR_HIGHLIGHT);
    pc.s0 = pc.s1 = -1;
    if (sel_visible(ed) && ed->anchor != ed->caret) {
        pc.s0 = e_min(ed->anchor, ed->caret);
        pc.s1 = e_max(ed->anchor, ed->caret);
    }
    if (ed->font)
        SelectObject(dc, ed->font);
    SetBkMode(dc, TRANSPARENT);
    SetTextAlign(dc, TA_LEFT | TA_TOP | TA_NOUPDATECP);

    RECT f;
    BOOL hasf = rc_and(&f, &ed->fmt, &ed->crect);
    /* around the formatting rectangle */
    if (!hasf)
        fill(dc, &upd, br);
    else {
        RECT r = upd;
        r.bottom = e_min(upd.bottom, f.top);
        fill(dc, &r, br);
        r = upd;
        r.top = e_max(upd.top, f.bottom);
        fill(dc, &r, br);
        r.top = e_max(upd.top, f.top);
        r.bottom = e_min(upd.bottom, f.bottom);
        r.left = upd.left;
        r.right = e_min(upd.right, f.left);
        fill(dc, &r, br);
        r.left = e_max(upd.left, f.right);
        r.right = upd.right;
        fill(dc, &r, br);
    }
    if (hasf && rc_and(&pc.vis, &f, &upd)) {
        IntersectClipRect(dc, f.left, f.top, f.right, f.bottom);
        int row = (pc.vis.top - ed->fmt.top) / ed->lineh;
        int y = ed->fmt.top + row * ed->lineh;
        for (int li = ed->top + row; y < pc.vis.bottom; li++, y += ed->lineh) {
            RECT r = { pc.vis.left, e_max(y, pc.vis.top), pc.vis.right, e_min(y + ed->lineh, pc.vis.bottom) };
            fill(dc, &r, br);
            if (li < ed->nlines)
                draw_line(ed, &pc, li, y);
        }
    }
    RestoreDC(dc, saved);
}

/* ================================================================== keyboard */
static BOOL key_down(BOOL *shift, BOOL *ctrl)
{
    *shift = GetKeyState(VK_SHIFT) < 0;
    *ctrl = GetKeyState(VK_CONTROL) < 0;
    return TRUE;
}

static void vertical_move(EDIT *ed, int lines, BOOL shift)
{
    int li = line_of_eol(ed, ed->caret, ed->eol);
    if (ed->goal_x < 0)
        ed->goal_x = line_x0(ed, li) + line_pos_x(ed, li, ed->caret);
    int nl = e_clamp(li + lines, 0, ed->nlines - 1);
    if (nl == li) {
        if (!shift && ed->anchor != ed->caret)
            set_sel(ed, ed->caret, ed->caret, ed->eol, SS_SCROLL | SS_GOAL);
        return;
    }
    BOOL eol;
    int p = pos_at_x(ed, nl, ed->goal_x - line_x0(ed, nl), &eol);
    move_to(ed, p, eol, shift, SS_GOAL);
}

static void on_keydown(EDIT *ed, UINT vk)
{
    BOOL shift, ctrl;
    key_down(&shift, &ctrl);
    int s0 = e_min(ed->anchor, ed->caret), s1 = e_max(ed->anchor, ed->caret);
    BOOL ro = (ed->style & ES_READONLY) != 0;
    if (!ed->multi) {
        if (vk == VK_UP)
            vk = VK_LEFT;
        else if (vk == VK_DOWN)
            vk = VK_RIGHT;
    }
    switch (vk) {
    case VK_LEFT:
        if (ctrl)
            move_to(ed, word_left(ed, ed->caret), FALSE, shift, 0);
        else if (!shift && s0 != s1)
            move_to(ed, s0, FALSE, FALSE, 0);
        else
            move_to(ed, prev_pos(ed, ed->caret), FALSE, shift, 0);
        break;
    case VK_RIGHT:
        if (ctrl)
            move_to(ed, word_right(ed, ed->caret), FALSE, shift, 0);
        else if (!shift && s0 != s1)
            move_to(ed, s1, FALSE, FALSE, 0);
        else
            move_to(ed, next_pos(ed, ed->caret), FALSE, shift, 0);
        break;
    case VK_UP:
        vertical_move(ed, -1, shift);
        break;
    case VK_DOWN:
        vertical_move(ed, 1, shift);
        break;
    case VK_PRIOR:
    case VK_NEXT:
        if (ed->multi) {
            int vis = visfull(ed), d = vk == VK_PRIOR ? -vis : vis;
            scroll_view(ed, ed->top + d, ed->xoff);
            vertical_move(ed, d, shift);
        }
        break;
    case VK_HOME:
        if (ctrl)
            move_to(ed, 0, FALSE, shift, 0);
        else {
            int li = line_of_eol(ed, ed->caret, ed->eol);
            move_to(ed, ed->lines[li].start, FALSE, shift, 0);
        }
        break;
    case VK_END:
        if (ctrl)
            move_to(ed, ed->len, FALSE, shift, 0);
        else {
            int li = line_of_eol(ed, ed->caret, ed->eol);
            const EDLINE *l = &ed->lines[li];
            move_to(ed, l->start + l->len, l->brk == BRK_WRAP, shift, 0);
        }
        break;
    case VK_DELETE:
        if (ro)
            break;
        if (shift)
            do_cut(ed);
        else if (s0 != s1)
            do_clear(ed);
        else if (ed->caret < ed->len) {
            int e = ctrl ? word_right(ed, ed->caret) : next_pos(ed, ed->caret);
            if (e > ed->caret)
                replace_range(ed, ed->caret, e, NULL, 0, R_TYPING, UK_DEL);
        }
        break;
    case VK_INSERT:
        if (shift && !ctrl)
            do_paste(ed);
        else if (ctrl && !shift)
            do_copy(ed);
        break;
    }
}

static void type_chars(EDIT *ed, const char *s, int n, int kind)
{
    if (ed->style & ES_READONLY) {
        beep();
        return;
    }
    replace_sel(ed, s, n, R_TYPING, kind);
}

static void on_char(EDIT *ed, UINT ch)
{
    BOOL shift, ctrl;
    key_down(&shift, &ctrl);
    BOOL ro = (ed->style & ES_READONLY) != 0;
    switch (ch) {
    case 0x08:                      /* Backspace */
        if (ro) {
            beep();
            break;
        }
        if (ed->anchor != ed->caret)
            do_clear(ed);
        else if (ed->caret > 0)
            replace_range(ed, prev_pos(ed, ed->caret), ed->caret, NULL, 0, R_TYPING, UK_BACK);
        break;
    case 0x7F:                      /* Ctrl+Backspace */
        if (ro) {
            beep();
            break;
        }
        if (ed->anchor != ed->caret)
            do_clear(ed);
        else if (ed->caret > 0)
            replace_range(ed, word_left(ed, ed->caret), ed->caret, NULL, 0, R_TYPING, UK_BACK);
        break;
    case 0x01:                      /* Ctrl+A */
        set_sel(ed, 0, ed->len, FALSE, SS_SCROLL);
        break;
    case 0x03:                      /* Ctrl+C */
        do_copy(ed);
        break;
    case 0x16:                      /* Ctrl+V */
        do_paste(ed);
        break;
    case 0x18:                      /* Ctrl+X */
        do_cut(ed);
        break;
    case 0x1A:                      /* Ctrl+Z */
        do_undo(ed);
        break;
    case '\r':
    case '\n':                      /* Enter, Ctrl+Enter */
        if (ed->multi)
            type_chars(ed, "\r\n", 2, UK_TYPE);
        else if (!(ed->style & ES_WANTRETURN) && !ed->in_combo)
            beep();
        break;
    case '\t':
        if (ed->multi)
            type_chars(ed, "\t", 1, UK_TYPE);
        break;
    default:
        if (ch < 0x20 || ch > 0xFF)
            break;
        if ((ed->style & ES_NUMBER) && !(ch >= '0' && ch <= '9') && !ro) {
            beep();
            break;
        }
        {
            char c = (char)ch;
            type_chars(ed, &c, 1, UK_TYPE);
        }
        break;
    }
}

/* ================================================================== mouse */
static void drag_to(EDIT *ed, int x, int y)
{
    RECT f = ed->fmt;
    BOOL out = x < f.left || x >= f.right;
    if (ed->multi && (y < f.top || y >= f.bottom))
        out = TRUE;
    int cx = e_clamp(x, f.left, e_max(f.left, f.right - 1));
    int cy = y;
    if (ed->multi) {
        int last = f.top + (visfull(ed) - 1) * ed->lineh;
        cy = e_clamp(y, f.top, e_max(f.top, last));
    }
    BOOL eol;
    int p = client_to_pos(ed, cx, cy, &eol);
    set_sel(ed, ed->anchor, p, eol, SS_SCROLL);
    if (out && !ed->timer_on) {
        SetTimer(ed->hwnd, ED_TIMER, 100, NULL);
        ed->timer_on = TRUE;
    } else if (!out && ed->timer_on) {
        KillTimer(ed->hwnd, ED_TIMER);
        ed->timer_on = FALSE;
    }
}

static void drag_tick(EDIT *ed)
{
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(ed->hwnd, &pt);
    RECT f = ed->fmt;
    int ntop = ed->top, nx = ed->xoff;
    if (ed->multi) {
        if (pt.y < f.top)
            ntop -= e_min(8, 1 + (f.top - pt.y) / (2 * ed->lineh));
        else if (pt.y >= f.bottom)
            ntop += e_min(8, 1 + (pt.y - f.bottom) / (2 * ed->lineh));
    }
    if (hscroll_allowed(ed)) {
        if (pt.x < f.left)
            nx -= ed->avew * e_min(8, 1 + (f.left - pt.x) / 16);
        else if (pt.x >= f.right)
            nx += ed->avew * e_min(8, 1 + (pt.x - f.right) / 16);
    }
    scroll_view(ed, ntop, nx);
    drag_to(ed, pt.x, pt.y);
}

static void end_drag(EDIT *ed)
{
    if (ed->timer_on) {
        KillTimer(ed->hwnd, ED_TIMER);
        ed->timer_on = FALSE;
    }
    if (ed->dragging) {
        ed->dragging = FALSE;
        if (GetCapture() == ed->hwnd)
            ReleaseCapture();
    }
}

static void on_lbuttondown(EDIT *ed, int x, int y, BOOL dbl)
{
    HWND h = ed->hwnd;
    if (!ed->focused) {
        SetFocus(h);
        if (!ed_alive(ed, h) || !ed->focused)
            return;
    }
    BOOL eol;
    int p = client_to_pos(ed, x, y, &eol);
    if (dbl)
        select_word(ed, p);
    else
        set_sel(ed, GetKeyState(VK_SHIFT) < 0 ? ed->anchor : p, p, eol, SS_SCROLL);
    ed->dragging = TRUE;
    SetCapture(h);
}

/* ================================================================== context menu */
enum { CM_UNDO = 1, CM_CUT, CM_COPY, CM_PASTE, CM_DELETE, CM_SELALL };

static void context_menu(EDIT *ed, int sx, int sy)
{
    HWND h = ed->hwnd;
    if (!ed->focused) {
        SetFocus(h);
        if (!ed_alive(ed, h))
            return;
    }
    BOOL ro = (ed->style & ES_READONLY) != 0, sel = ed->anchor != ed->caret;
    BOOL all = e_min(ed->anchor, ed->caret) == 0 && e_max(ed->anchor, ed->caret) == ed->len;
    HMENU m = CreatePopupMenu();
    if (!m)
        return;
    AppendMenuA(m, MF_STRING | (ed->ucan && !ro ? 0 : MF_GRAYED), CM_UNDO, "&Undo");
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | (sel && !ro && !ed->pwchar ? 0 : MF_GRAYED), CM_CUT, "Cu&t");
    AppendMenuA(m, MF_STRING | (sel && !ed->pwchar ? 0 : MF_GRAYED), CM_COPY, "&Copy");
    AppendMenuA(m, MF_STRING | (!ro && IsClipboardFormatAvailable(CF_TEXT) ? 0 : MF_GRAYED), CM_PASTE, "&Paste");
    AppendMenuA(m, MF_STRING | (sel && !ro ? 0 : MF_GRAYED), CM_DELETE, "&Delete");
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING | (ed->len && !all ? 0 : MF_GRAYED), CM_SELALL, "Select &All");
    if (sx == -1 && sy == -1) {
        POINT p;
        pos_to_client(ed, ed->caret, ed->eol, (int *)&p.x, (int *)&p.y);
        p.x = e_clamp(p.x, ed->fmt.left, ed->fmt.right);
        p.y = e_clamp(p.y + ed->lineh, ed->crect.top, ed->crect.bottom);
        ClientToScreen(h, &p);
        sx = p.x;
        sy = p.y;
    }
    int cmd = TrackPopupMenu(m, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, sx, sy,
                             0, h, NULL);
    DestroyMenu(m);
    if (!ed_alive(ed, h))
        return;
    switch (cmd) {
    case CM_UNDO: SendMessageA(h, WM_UNDO, 0, 0); break;
    case CM_CUT: SendMessageA(h, WM_CUT, 0, 0); break;
    case CM_COPY: SendMessageA(h, WM_COPY, 0, 0); break;
    case CM_PASTE: SendMessageA(h, WM_PASTE, 0, 0); break;
    case CM_DELETE: SendMessageA(h, WM_CLEAR, 0, 0); break;
    case CM_SELALL: SendMessageA(h, EM_SETSEL, 0, -1); break;
    }
}

/* ================================================================== scroll commands */
static int vscroll_cmd(EDIT *ed, int code, int track)
{
    int nt = ed->top, vis = visfull(ed);
    switch (code) {
    case SB_LINEUP: nt--; break;
    case SB_LINEDOWN: nt++; break;
    case SB_PAGEUP: nt -= vis; break;
    case SB_PAGEDOWN: nt += vis; break;
    case SB_TOP: nt = 0; break;
    case SB_BOTTOM: nt = ed->nlines; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: nt = track; break;
    default: return 0;
    }
    int before = ed->top;
    ed->sbv_ok = FALSE;         /* the thumb may have moved on its own */
    scroll_view(ed, nt, ed->xoff);
    update_scrollbars(ed);
    return ed->top - before;
}

static void hscroll_cmd(EDIT *ed, int code, int track)
{
    int nx = ed->xoff, w = fmtw(ed);
    switch (code) {
    case SB_LINELEFT: nx -= ed->avew; break;
    case SB_LINERIGHT: nx += ed->avew; break;
    case SB_PAGELEFT: nx -= e_max(ed->avew, w); break;
    case SB_PAGERIGHT: nx += e_max(ed->avew, w); break;
    case SB_LEFT: nx = 0; break;
    case SB_RIGHT: nx = max_xoff(ed); break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: nx = track; break;
    default: return;
    }
    ed->sbh_ok = FALSE;
    scroll_view(ed, ed->top, nx);
    update_scrollbars(ed);
}

static int thumb_pos(HWND h, HWND bar, int kind, int fallback)
{
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_TRACKPOS;
    if (bar ? GetScrollInfo(bar, SB_CTL, &si) : GetScrollInfo(h, kind, &si))
        return si.nTrackPos;
    return fallback;
}

/* ================================================================== creation, fonts, size */
static EDIT *ed_create(HWND h, const CREATESTRUCTA *cs)
{
    EDIT *ed = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *ed);
    if (!ed)
        return NULL;
    ed->hwnd = h;
    ed->style = (DWORD)GetWindowLongA(h, GWL_STYLE);
    if (!ed->style && cs)
        ed->style = (DWORD)cs->style;
    ed->multi = (ed->style & ES_MULTILINE) != 0;
    ed->wrap = ed->multi && !(ed->style & (ES_AUTOHSCROLL | WS_HSCROLL));
    ed->hloc = LocalAlloc(LMEM_MOVEABLE | LMEM_ZEROINIT, 256);
    ed->text = ed->hloc ? LocalLock(ed->hloc) : NULL;
    if (!ed->text || !e_grow((void **)&ed->lines, &ed->lcap, 16, sizeof(EDLINE))) {
        if (ed->hloc)
            LocalFree(ed->hloc);
        e_free(ed->lines);
        e_free(ed);
        return NULL;
    }
    ed->cap = 255;
    ed->text[0] = 0;
    ed->nlines = 1;
    ed->lines[0].start = ed->lines[0].len = ed->lines[0].width = 0;
    ed->lines[0].brk = BRK_END;
    ed->limit = ed->multi ? ED_DEFLIMIT_ML : ED_DEFLIMIT;
    ed->goal_x = -1;
    ed->pwchar = (!ed->multi && (ed->style & ES_PASSWORD)) ? '*' : 0;
    HWND parent = cs ? cs->hwndParent : GetParent(h);
    if (parent && (ed->style & WS_CHILD)) {
        char cls[16];
        if (GetClassNameA(parent, cls, sizeof cls) && !lstrcmpiA(cls, "ComboBox"))
            ed->in_combo = TRUE;
    }
    font_metrics(ed);
    ed->lmargin = ed->rmargin = font_margin(ed);
    calc_fmt(ed);
    return ed;
}

static void ed_destroy(EDIT *ed)
{
    if (ed->timer_on)
        KillTimer(ed->hwnd, ED_TIMER);
    if (ed->hloc) {
        LocalUnlock(ed->hloc);
        LocalFree(ed->hloc);
    }
    e_free(ed->lines);
    e_free(ed->tmp);
    e_free(ed->ubuf);
    SetWindowLongA(ed->hwnd, 0, 0);
    e_free(ed);
}

/* the formatting rectangle or the font changed: lay out again keeping the top text in view */
static void reformat(EDIT *ed, BOOL relayout_all)
{
    int topchar = ed->lines[e_clamp(ed->top, 0, ed->nlines - 1)].start;
    int oldw = ed->wrapw;
    calc_fmt(ed);
    if (relayout_all || (ed->wrap && ed->wrapw != oldw)) {
        layout_all(ed);
        ed->top = line_of(ed, topchar);
        ed->anchor = norm_pos(ed, ed->anchor);
        ed->caret = norm_pos(ed, ed->caret);
        if (ed->eol && !at_wrap(ed, ed->caret))
            ed->eol = FALSE;
    }
    ed->top = e_clamp(ed->top, 0, max_top(ed));
    ed->xoff = e_clamp(ed->xoff, 0, max_xoff(ed));
    update_scrollbars(ed);
    update_caret(ed);
}

static void set_font(EDIT *ed, HFONT f, BOOL redraw)
{
    ed->font = f;
    font_metrics(ed);
    ed->lmargin = ed->rmargin = font_margin(ed);
    if (ed->focused) {
        DestroyCaret();
        CreateCaret(ed->hwnd, NULL, 1, ed->lineh);
    }
    reformat(ed, TRUE);
    if (ed->focused)
        ShowCaret(ed->hwnd);
    if (redraw)
        InvalidateRect(ed->hwnd, NULL, FALSE);
}

static void set_handle(EDIT *ed, HLOCAL h)
{
    if (!h)
        return;
    if (h == ed->hloc)
        LocalUnlock(h);
    char *p = LocalLock(h);
    if (!p) {
        if (h == ed->hloc)
            ed->text = LocalLock(h);
        return;
    }
    int size = (int)LocalSize(h), n = 0;
    while (n < size && p[n])
        n++;
    if (n >= size) {
        /* no terminator inside the block: make room for one */
        LocalUnlock(h);
        HLOCAL h2 = LocalReAlloc(h, (SIZE_T)n + 1, LMEM_MOVEABLE);
        if (!h2) {
            if (h == ed->hloc)
                ed->text = LocalLock(h);
            return;
        }
        if (h == ed->hloc)
            ed->hloc = h2;
        h = h2;
        p = LocalLock(h);
        if (!p)
            return;
        p[n] = 0;
        size = n + 1;
    }
    if (ed->hloc && ed->hloc != h) {
        LocalUnlock(ed->hloc);
        if (!ed->handle_out)
            LocalFree(ed->hloc);   /* nobody else knows this one */
    }
    ed->hloc = h;
    ed->text = p;
    ed->len = n;
    ed->cap = size - 1;
    ed->handle_out = TRUE;
    ed->top = 0;
    ed->xoff = 0;
    ed->modified = FALSE;
    after_rebuild(ed, 0, 0);
}

static void set_tabs(EDIT *ed, int n, const int *stops)
{
    if (n < 0 || (n > 0 && !stops))
        n = 0;
    if (n > ED_MAXTABS)
        n = ED_MAXTABS;
    ed->ntabs = n;
    for (int i = 0; i < n; i++)
        ed->tabdlu[i] = stops[i] > 0 ? stops[i] : 1;
    tabs_to_pixels(ed);
    reformat(ed, TRUE);
    InvalidateRect(ed->hwnd, NULL, FALSE);
}

static void style_changed(EDIT *ed, DWORD ns)
{
    BOOL relay = FALSE;
    ed->style = ns;
    BOOL wrap = ed->multi && !(ns & (ES_AUTOHSCROLL | WS_HSCROLL));
    if (wrap != ed->wrap) {
        ed->wrap = wrap;
        if (wrap)
            ed->xoff = 0;
        relay = TRUE;
    }
    if (!ed->multi) {
        unsigned char pw = (ns & ES_PASSWORD) ? (ed->pwchar ? ed->pwchar : '*') : 0;
        if (pw != ed->pwchar) {
            ed->pwchar = pw;
            relay = TRUE;
        }
    }
    ed->sbv_ok = ed->sbh_ok = FALSE;
    reformat(ed, relay);
    InvalidateRect(ed->hwnd, NULL, FALSE);
}

/* ================================================================== text queries */
static int soft_break_count(const EDIT *ed)
{
    if (!ed->multi || !ed->fmtlines || !ed->wrap)
        return 0;
    int k = 0;
    for (int i = 0; i < ed->nlines; i++)
        if (ed->lines[i].brk == BRK_WRAP)
            k++;
    return k;
}

static int get_text(EDIT *ed, char *buf, int size)
{
    if (!buf || size <= 0)
        return 0;
    int max = size - 1, n = 0;
    if (soft_break_count(ed)) {
        for (int li = 0; li < ed->nlines && n < max; li++) {
            const EDLINE *l = &ed->lines[li];
            int k = e_min(line_next(l) - l->start, max - n);
            memcpy(buf + n, ed->text + l->start, k);
            n += k;
            if (l->brk == BRK_WRAP)
                for (int j = 0; j < 3 && n < max; j++)
                    buf[n++] = "\r\r\n"[j];
        }
    } else {
        n = e_min(ed->len, max);
        memcpy(buf, ed->text, n);
    }
    buf[n] = 0;
    return n;
}

static LRESULT get_line(EDIT *ed, int li, char *buf)
{
    if (!buf)
        return 0;
    if (!ed->multi)
        li = 0;
    if (li < 0 || li >= ed->nlines)
        return 0;
    int max = *(WORD *)buf;
    const EDLINE *l = &ed->lines[li];
    int n = e_min(max, l->len);
    memcpy(buf, ed->text + l->start, n);
    if (n < max)
        buf[n] = 0;
    return n;
}

static LRESULT line_length(EDIT *ed, int ich)
{
    if (!ed->multi)
        return ed->len;
    if (ich == -1) {
        int s0 = e_min(ed->anchor, ed->caret), s1 = e_max(ed->anchor, ed->caret);
        const EDLINE *a = &ed->lines[line_of(ed, s0)], *b = &ed->lines[line_of(ed, s1)];
        return e_max(0, s0 - a->start) + e_max(0, b->start + b->len - s1);
    }
    return ed->lines[line_of(ed, e_clamp(ich, 0, ed->len))].len;
}

/* ================================================================== the window procedure */
LRESULT WINAPI EditWndProcA(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    EDIT *ed = ed_get(hwnd);
    if (msg == WM_NCCREATE) {
        if (!ed) {
            ed = ed_create(hwnd, (const CREATESTRUCTA *)lParam);
            if (!ed)
                return FALSE;
            SetWindowLongA(hwnd, 0, (LONG)ed);
        }
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
    if (!ed)
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    ed->style = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);

    switch (msg) {
    case WM_CREATE: {
        const CREATESTRUCTA *cs = (const CREATESTRUCTA *)lParam;
        const char *s = cs && cs->lpszName && !IS_INTRESOURCE(cs->lpszName) ? cs->lpszName : "";
        calc_fmt(ed);
        set_text(ed, s, FALSE);
        return 0;
    }

    case WM_NCDESTROY:
        ed_destroy(ed);
        return DefWindowProcA(hwnd, msg, wParam, lParam);

    case WM_DESTROY:
        end_drag(ed);
        return DefWindowProcA(hwnd, msg, wParam, lParam);

    case WM_PAINT: {
        PAINTSTRUCT ps;
        if (wParam) {
            paint(ed, (HDC)wParam, &ed->crect);
            return 0;
        }
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc) {
            paint(ed, dc, &ps.rcPaint);
            EndPaint(hwnd, &ps);
        }
        return 0;
    }

    case WM_PRINTCLIENT:
        paint(ed, (HDC)wParam, &ed->crect);
        return 0;

    case WM_ERASEBKGND:
        return 1;           /* WM_PAINT fills every pixel */

    case WM_SETFONT:
        set_font(ed, (HFONT)wParam, LOWORD(lParam) != 0);
        return 0;

    case WM_GETFONT:
        return (LRESULT)ed->font;

    case WM_SIZE:
        reformat(ed, FALSE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_STYLECHANGED:
        if (wParam == (WPARAM)GWL_STYLE && lParam)
            style_changed(ed, ((const STYLESTRUCT *)lParam)->styleNew);
        return 0;

    case WM_ENABLE:
        if (!wParam)
            end_drag(ed);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_SYSCOLORCHANGE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_SETFOCUS:
        ed->focused = TRUE;
        CreateCaret(hwnd, NULL, 1, ed->lineh);
        update_caret(ed);
        ShowCaret(hwnd);
        if (!(ed->style & ES_NOHIDESEL))
            inval_sel(ed);
        notify(ed, EN_SETFOCUS);
        return 0;

    case WM_KILLFOCUS:
        end_drag(ed);
        ed->focused = FALSE;
        DestroyCaret();
        if (!(ed->style & ES_NOHIDESEL))
            inval_sel(ed);
        notify(ed, EN_KILLFOCUS);
        return 0;

    case WM_GETDLGCODE: {
        LRESULT code = DLGC_WANTCHARS | DLGC_HASSETSEL | DLGC_WANTARROWS;
        if (ed->multi) {
            code |= DLGC_WANTALLKEYS;
            const MSG *m = (const MSG *)lParam;
            if (m && (m->message == WM_KEYDOWN || m->message == WM_CHAR)) {
                /* in a dialog Escape, Tab and (without ES_WANTRETURN) Enter belong to the dialog */
                if (m->wParam == VK_ESCAPE || (m->wParam == VK_TAB && GetKeyState(VK_CONTROL) >= 0) ||
                    (m->wParam == VK_RETURN && !(ed->style & ES_WANTRETURN)))
                    code &= ~DLGC_WANTALLKEYS;
            }
        }
        return code;
    }

    case WM_KEYDOWN:
        if (ed->in_combo && (wParam == VK_UP || wParam == VK_DOWN || wParam == VK_PRIOR || wParam == VK_NEXT ||
                             wParam == VK_F4)) {
            /* the combo box drives its list with these */
            SendMessageA(GetParent(hwnd), WM_KEYDOWN, wParam, lParam);
            return 0;
        }
        on_keydown(ed, (UINT)wParam);
        if (IsWindow(hwnd))
            UpdateWindow(hwnd);
        return 0;

    case WM_SYSKEYDOWN:
        if (wParam == VK_BACK && (lParam & (1 << 29))) {   /* Alt+Backspace: undo */
            do_undo(ed);
            return 0;
        }
        if (ed->in_combo && (wParam == VK_UP || wParam == VK_DOWN))
            return SendMessageA(GetParent(hwnd), WM_SYSKEYDOWN, wParam, lParam);
        return DefWindowProcA(hwnd, msg, wParam, lParam);

    case WM_CHAR:
        on_char(ed, (UINT)(wParam & 0xFF));
        if (IsWindow(hwnd))
            UpdateWindow(hwnd);
        return 0;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        on_lbuttondown(ed, (short)LOWORD(lParam), (short)HIWORD(lParam), msg == WM_LBUTTONDBLCLK);
        if (IsWindow(hwnd))
            UpdateWindow(hwnd);
        return 0;

    case WM_MOUSEMOVE:
        if (ed->dragging && GetCapture() == hwnd) {
            drag_to(ed, (short)LOWORD(lParam), (short)HIWORD(lParam));
            UpdateWindow(hwnd);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wParam, lParam);

    case WM_LBUTTONUP:
        if (ed->dragging)
            end_drag(ed);
        return 0;

    case WM_CAPTURECHANGED:
        if ((HWND)lParam != hwnd && ed->dragging) {
            ed->dragging = FALSE;
            if (ed->timer_on) {
                KillTimer(hwnd, ED_TIMER);
                ed->timer_on = FALSE;
            }
        }
        return 0;

    case WM_TIMER:
        if (wParam == ED_TIMER) {
            if (ed->dragging && GetCapture() == hwnd) {
                drag_tick(ed);
                UpdateWindow(hwnd);
            } else
                end_drag(ed);
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wParam, lParam);

    case WM_CONTEXTMENU:
        if ((HWND)wParam != hwnd)
            return DefWindowProcA(hwnd, msg, wParam, lParam);
        context_menu(ed, (short)LOWORD(lParam), (short)HIWORD(lParam));
        return 0;

    case WM_VSCROLL:
        if (!ed->multi)
            return 0;
        if (!notify(ed, EN_VSCROLL))
            return 0;
        vscroll_cmd(ed, LOWORD(wParam), thumb_pos(hwnd, (HWND)lParam, SB_VERT, HIWORD(wParam)));
        UpdateWindow(hwnd);
        return 0;

    case WM_HSCROLL:
        if (!notify(ed, EN_HSCROLL))
            return 0;
        hscroll_cmd(ed, LOWORD(wParam), thumb_pos(hwnd, (HWND)lParam, SB_HORZ, HIWORD(wParam)));
        UpdateWindow(hwnd);
        return 0;

    case WM_MOUSEWHEEL: {
        if (!ed->multi || (LOWORD(wParam) & (MK_CONTROL | MK_SHIFT)))
            return DefWindowProcA(hwnd, msg, wParam, lParam);
        ed->wheel += (short)HIWORD(wParam);
        int steps = ed->wheel / WHEEL_DELTA;
        if (!steps)
            return 0;
        ed->wheel -= steps * WHEEL_DELTA;
        if (!notify(ed, EN_VSCROLL))
            return 0;
        int lines = e_min(ED_WHEEL_LINES, visfull(ed));
        scroll_view(ed, ed->top - steps * lines, ed->xoff);
        UpdateWindow(hwnd);
        return 0;
    }

    /* ---------------------------------------------------------- text */
    case WM_SETTEXT:
        return set_text(ed, (const char *)lParam, !ed->multi);

    case WM_GETTEXT:
        return get_text(ed, (char *)lParam, (int)wParam);

    case WM_GETTEXTLENGTH:
        return ed->len + 3 * soft_break_count(ed);

    case WM_CUT:
        do_cut(ed);
        return 0;

    case WM_COPY:
        do_copy(ed);
        return 0;

    case WM_PASTE:
        do_paste(ed);
        return 0;

    case WM_CLEAR:
        do_clear(ed);
        return 0;

    case WM_UNDO:
    case EM_UNDO:
        return do_undo(ed);

    /* ---------------------------------------------------------- EM_ */
    case EM_GETSEL: {
        int s0 = e_min(ed->anchor, ed->caret), s1 = e_max(ed->anchor, ed->caret);
        if (wParam)
            *(DWORD *)wParam = s0;
        if (lParam)
            *(DWORD *)lParam = s1;
        if (s0 > 0xFFFF || s1 > 0xFFFF)
            return -1;
        return MAKELRESULT(s0, s1);
    }

    case EM_SETSEL: {
        int a = (int)wParam, c = (int)lParam;
        if (a == -1)
            a = c = ed->caret;              /* drop the selection, keep the caret */
        else {
            if ((unsigned)a > (unsigned)ed->len)
                a = ed->len;
            if ((unsigned)c > (unsigned)ed->len)
                c = ed->len;
        }
        /* like Windows, only a single-line control scrolls to the caret here */
        set_sel(ed, a, c, FALSE, ed->multi ? 0 : SS_SCROLL);
        return 1;
    }

    case EM_REPLACESEL: {
        const char *s = lParam ? (const char *)lParam : "";
        int r = replace_sel(ed, s, lstrlenA(s), (wParam ? R_UNDO : 0) | R_NOTIFY | R_LIMIT | R_SCROLL | R_CONVERT,
                            UK_OTHER);
        if (r >= 0 && IsWindow(hwnd))
            UpdateWindow(hwnd);
        return 0;
    }

    case EM_GETRECT:
        if (lParam)
            *(RECT *)lParam = ed->fmt;
        return 0;

    case EM_SETRECT:
    case EM_SETRECTNP:
        if (lParam) {
            ed->ufmt = *(const RECT *)lParam;
            ed->user_fmt = TRUE;
        } else
            ed->user_fmt = FALSE;
        reformat(ed, FALSE);
        if (msg == EM_SETRECT)
            InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case EM_SCROLL: {
        if (!ed->multi)
            return FALSE;
        int vis = visfull(ed), d;
        switch (wParam) {
        case SB_LINEUP: d = -1; break;
        case SB_LINEDOWN: d = 1; break;
        case SB_PAGEUP: d = -vis; break;
        case SB_PAGEDOWN: d = vis; break;
        default: return FALSE;
        }
        scroll_view(ed, ed->top + d, ed->xoff);
        return MAKELRESULT((WORD)(short)d, TRUE);
    }

    case EM_LINESCROLL:
        if (!ed->multi)
            return FALSE;
        scroll_view(ed, ed->top + (int)lParam, ed->xoff + (int)wParam * ed->avew);
        return TRUE;

    case EM_SCROLLCARET:
        ensure_visible(ed);
        return TRUE;

    case EM_GETMODIFY:
        return ed->modified;

    case EM_SETMODIFY:
        ed->modified = wParam != 0;
        return 0;

    case EM_GETLINECOUNT:
        return ed->nlines;

    case EM_LINEINDEX: {
        int li = (int)wParam;
        if (li == -1)
            li = line_of_eol(ed, ed->caret, ed->eol);
        if (li < 0 || li >= ed->nlines)
            return -1;
        return ed->lines[li].start;
    }

    case EM_LINEFROMCHAR: {
        if (!ed->multi)
            return 0;
        int p = (int)wParam;
        if (p == -1)
            return ed->anchor != ed->caret ? line_of(ed, e_min(ed->anchor, ed->caret))
                                           : line_of_eol(ed, ed->caret, ed->eol);
        return line_of(ed, e_clamp(p, 0, ed->len));
    }

    case EM_LINELENGTH:
        return line_length(ed, (int)wParam);

    case EM_GETLINE:
        return get_line(ed, (int)wParam, (char *)lParam);

    case EM_SETHANDLE:
        set_handle(ed, (HLOCAL)wParam);
        return 0;

    case EM_GETHANDLE:
        if (ed->fmtlines && ed->multi)
            store_soft_breaks(ed);
        ed->text[ed->len] = 0;
        ed->handle_out = TRUE;
        return (LRESULT)ed->hloc;

    case EM_GETTHUMB:
        return ed->multi ? ed->top : 0;

    case EM_LIMITTEXT: {
        int n = (int)wParam;
        ed->limit = n <= 0 || n > ED_MAXLIMIT ? ED_MAXLIMIT : n;
        return 0;
    }

    case EM_GETLIMITTEXT:
        return ed->limit;

    case EM_CANUNDO:
        return ed->ucan;

    case EM_EMPTYUNDOBUFFER:
        undo_clear(ed);
        return 0;

    case EM_FMTLINES:
        if (!ed->multi)
            return FALSE;
        ed->fmtlines = wParam != 0;
        if (!ed->fmtlines)
            strip_soft_breaks(ed);
        return ed->fmtlines;

    case EM_SETTABSTOPS:
        if (!ed->multi)
            return FALSE;
        set_tabs(ed, (int)wParam, (const int *)lParam);
        return TRUE;

    case EM_SETPASSWORDCHAR: {
        if (ed->multi)
            return 0;
        unsigned char c = (unsigned char)wParam;
        if (c == ed->pwchar)
            return 0;
        ed->pwchar = c;
        DWORD st = c ? ed->style | ES_PASSWORD : ed->style & ~ES_PASSWORD;
        if (st != ed->style)
            SetWindowLongA(hwnd, GWL_STYLE, (LONG)st);
        if (ed_alive(ed, hwnd)) {
            ed->pwchar = c;
            reformat(ed, TRUE);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case EM_GETPASSWORDCHAR:
        return ed->pwchar;

    case EM_GETFIRSTVISIBLELINE:
        if (ed->multi)
            return ed->top;
        return pos_at_x(ed, 0, ed->xoff - line_x0(ed, 0), NULL);

    case EM_SETREADONLY: {
        DWORD st = wParam ? ed->style | ES_READONLY : ed->style & ~ES_READONLY;
        if (st != ed->style)
            SetWindowLongA(hwnd, GWL_STYLE, (LONG)st);
        if (ed_alive(ed, hwnd)) {
            ed->style = st;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return TRUE;
    }

    case EM_SETWORDBREAKPROC:
        ed->wbproc = (ED_WBPROC)lParam;
        return 0;

    case EM_GETWORDBREAKPROC:
        return (LRESULT)ed->wbproc;

    case EM_SETMARGINS: {
        if (wParam == EC_USEFONTINFO)
            ed->lmargin = ed->rmargin = font_margin(ed);
        else {
            if (wParam & EC_LEFTMARGIN)
                ed->lmargin = LOWORD(lParam) == EC_USEFONTINFO ? font_margin(ed) : LOWORD(lParam);
            if (wParam & EC_RIGHTMARGIN)
                ed->rmargin = HIWORD(lParam) == EC_USEFONTINFO ? font_margin(ed) : HIWORD(lParam);
        }
        reformat(ed, FALSE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case EM_GETMARGINS:
        return MAKELRESULT(ed->lmargin, ed->rmargin);

    case EM_POSFROMCHAR: {
        int p = (int)wParam;
        if (p < 0 || p >= ed->len)
            return -1;
        int x, y;
        pos_to_client(ed, p, FALSE, &x, &y);
        return MAKELRESULT((WORD)(short)x, (WORD)(short)y);
    }

    case EM_CHARFROMPOS: {
        int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
        int p = client_to_pos(ed, x, y, NULL);
        int li = ed->multi ? line_of(ed, p) : 0;
        return MAKELRESULT((WORD)p, (WORD)li);
    }
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}
