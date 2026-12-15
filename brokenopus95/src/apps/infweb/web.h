/* Infinity Web (INFWEB.EXE): shared declarations.
 *
 *   url.c     URL parsing and resolution, file:// <-> paths
 *   html.c    character decoding, the tag-soup tokenizer and tree builder, a small CSS subset
 *   layout.c  fonts, styles, line boxes, tables, the display list, painting and hit testing
 *   net.c     loading on worker threads (WININET, local files), images through INFIMG.DLL
 *   main.c    the window: toolbar, address bar, view, status bar, history, commands */
#ifndef INFWEB_H
#define INFWEB_H
#include <windows.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
void *xalloc(size_t n);             /* zeroed, never NULL (exits on failure) */
void xfree(void *p);
char *xstrdup(const char *s);
int slen(const char *s);
void scpy(char *d, const char *s, int n);
int sieq(const char *a, const char *b);                 /* case-insensitive equal */
int sineq(const char *a, const char *b, int n);
const char *sistr(const char *h, const char *n);        /* case-insensitive search */

#define URL_MAX 2048

/* ------------------------------------------------------------------ url.c */
void url_resolve(const char *base, const char *rel, char *out, int max);
void url_from_input(const char *text, char *out, int max);     /* what the user typed -> a URL */
int url_is_file(const char *url);
int url_to_path(const char *url, char *path, int max);          /* file:///C:/x -> C:\x */
void url_strip_fragment(const char *url, char *out, int max, const char **frag);
const char *url_host(const char *url, char *host, int max);

/* ------------------------------------------------------------------ html.c */
enum {
    T_TEXT = 1, T_DOC, T_UNKNOWN,
    T_A, T_ABBR, T_ADDRESS, T_AREA, T_ARTICLE, T_ASIDE, T_B, T_BASE, T_BASEFONT, T_BIG, T_BLOCKQUOTE, T_BODY,
    T_BR, T_BUTTON, T_CAPTION, T_CENTER, T_CITE, T_CODE, T_COL, T_COLGROUP, T_DD, T_DEL, T_DETAILS, T_DFN, T_DIR,
    T_DIV, T_DL, T_DT, T_EM, T_EMBED, T_FIELDSET, T_FIGCAPTION, T_FIGURE, T_FONT, T_FOOTER, T_FORM, T_FRAME,
    T_FRAMESET, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6, T_HEAD, T_HEADER, T_HR, T_HTML, T_I, T_IFRAME, T_IMG,
    T_INPUT, T_INS, T_KBD, T_LABEL, T_LEGEND, T_LI, T_LINK, T_MAIN, T_MAP, T_MARK, T_MENU, T_META, T_NAV,
    T_NOBR, T_NOFRAMES, T_NOSCRIPT, T_OBJECT, T_OL, T_OPTGROUP, T_OPTION, T_P, T_PARAM, T_PICTURE, T_PRE, T_Q,
    T_S, T_SAMP, T_SCRIPT, T_SECTION, T_SELECT, T_SMALL, T_SOURCE, T_SPAN, T_STRIKE, T_STRONG, T_STYLE, T_SUB,
    T_SUMMARY, T_SUP, T_SVG, T_TABLE, T_TBODY, T_TD, T_TEMPLATE, T_TEXTAREA, T_TFOOT, T_TH, T_THEAD, T_TIME,
    T_TITLE, T_TR, T_TRACK, T_TT, T_U, T_UL, T_VAR, T_VIDEO, T_AUDIO, T_WBR, T_XMP, T_LISTING, T_PLAINTEXT,
    T_CANVAS, T_NOEMBED, T_MARQUEE, T_BLINK, T_ISINDEX,
    T_COUNT
};

typedef struct attr {
    char *name;         /* lower case */
    char *value;        /* decoded to the ANSI code page (Windows-1252) */
} attr;

/* inline style from CSS (style="..." and <style> rules) */
typedef struct cssprops {
    u8 has_color, has_bg, display_none, display_block, display_inline, bold, italic, underline, nounder,
        align, whitespace_pre, has_fontsize;
    COLORREF color, bg;
    int fontsize;       /* pixels */
} cssprops;

typedef struct node {
    int tag;
    struct node *parent, *first, *last, *next;
    u16 *text;          /* text nodes: UTF-16 */
    int textlen;
    attr *attrs;
    int nattrs;
    cssprops css;
    int minw, maxw;     /* table measuring cache, -1 = unknown */
    int img;            /* image index for <img>, -1 */
} node;

typedef struct doc {
    node *root;
    char title[256];
    char base[URL_MAX];
    char charset[32];
    COLORREF bg, fg, link, vlink;
    int has_bg, has_fg, has_link, has_vlink;
    char refresh_url[URL_MAX];
    int refresh_secs;
    /* arena */
    struct arena *arena;
} doc;

doc *html_parse(const u8 *data, int len, const char *charset_hint, const char *base_url, int plain_text);
void html_free(doc *d);
const char *node_attr(const node *n, const char *name);
int tag_of(const char *name);
const char *tag_name(int tag);
COLORREF parse_color(const char *s, int *ok);
char *arena_strdup(doc *d, const char *s);
void *arena_alloc(doc *d, int n);
/* Unicode -> Windows-1252 byte, 0 when there is none */
u8 uni_to_1252(u32 c);
/* Unicode -> code page 437 byte, 0 when there is none */
u8 uni_to_437(u32 c);
int utf16_to_ansi(const u16 *s, int n, char *out, int max);

/* ------------------------------------------------------------------ layout.c */
enum { IT_TEXT = 1, IT_RECT, IT_FRAME, IT_IMG, IT_HR, IT_BULLET, IT_BOX };

typedef struct item {
    u8 type, font, sub;     /* sub: bullet kind, frame style, box style */
    u8 oem;                 /* text drawn with the OEM (code page 437) face */
    int x, y, w, h;
    COLORREF color, color2;
    int link;               /* index into page->links, -1 */
    int str, len;           /* text: offset and length in page->text */
    int img;                /* image index */
} item;

typedef struct image {
    char url[URL_MAX];
    char alt[128];
    HBITMAP bm;
    int w, h;               /* natural size once loaded */
    int state;              /* 0 waiting, 1 loaded, 2 failed */
} image;

typedef struct anchor {
    char name[64];
    int y;
} anchor;

typedef struct page {
    doc *d;
    char url[URL_MAX];
    item *items;
    int nitems, capitems;
    char *text;             /* the display list's strings (ANSI or OEM bytes) */
    int ntext, captext;
    char **links;
    int nlinks, caplinks;
    image *images;
    int nimages, capimages;
    anchor *anchors;
    int nanchors, capanchors;
    int width, height;      /* layout width and resulting height */
    COLORREF bg, fg, link, vlink;
    int source;             /* view-source rendering */
} page;

void layout_init(void);
page *page_new(doc *d, const char *url);
void page_free(page *p);
void page_layout(page *p, int width, HDC dc);
void page_paint(page *p, HDC dc, int scrolly, const RECT *clip, int hover_link);
int page_hit_link(page *p, int x, int y);       /* link index or -1 */
int page_anchor_y(page *p, const char *name);   /* -1 when missing */
int page_find(page *p, const char *what, int from_item, int *y);   /* item index, -1 */
int visited(const char *url);
void mark_visited(const char *url);
extern int find_hilite;     /* item index to highlight, -1 */

/* ------------------------------------------------------------------ net.c */
#define WM_APP_PROGRESS (WM_APP + 1)    /* wp = generation, lp = struct progress * */
#define WM_APP_DONE     (WM_APP + 2)    /* wp = generation, lp = struct result * */
#define WM_APP_IMAGE    (WM_APP + 3)    /* wp = generation, lp = struct imgresult * */

struct progress {
    DWORD got, total;
    char text[300];
};

struct result {
    char url[URL_MAX];      /* after redirects */
    char ctype[128];
    char charset[32];
    u8 *data;
    int len;
    DWORD status;
    DWORD secflags;
    int secure;
    char tls[200];
    char cert[1000];
    DWORD error;            /* 0 = ok */
    char errtext[300];
    int cancelled;
};

struct imgresult {
    int index;
    HBITMAP bm;
    int w, h;
};

void net_init(void);
void net_start(HWND hwnd, int gen, const char *url, int reload);
void net_stop(void);
void net_images(HWND hwnd, int gen, page *p);
void free_result(struct result *r);
int net_have_images(void);

#endif
