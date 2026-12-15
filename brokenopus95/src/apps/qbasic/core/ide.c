/* Infinity BASIC IDE: the blue editor, menus, dialogs, immediate window and
 * debugger front, all drawn into an 80x25 text grid. */
#include "ide.h"
#include "vmint.h"

/* layout */
#define ROW_MENU 0
#define ROW_TITLE 1
#define ROW_EDIT0 2
#define ROW_EDIT1 19
#define ROW_HSCROLL 20
#define ROW_IMMTITLE 21
#define ROW_IMM 22
#define ROW_STATUS 24
#define EDIT_ROWS (ROW_EDIT1 - ROW_EDIT0 + 1)
#define EDIT_COL0 1
#define EDIT_COLS 78
#define MAXLINE 255

enum {
    CMD_NONE, CMD_NEW, CMD_OPEN, CMD_SAVE, CMD_SAVEAS, CMD_MAKEEXE, CMD_EXIT,
    CMD_CUT, CMD_COPY, CMD_PASTE, CMD_CLEAR,
    CMD_SUBS, CMD_OUTPUT,
    CMD_FIND, CMD_REPEAT, CMD_CHANGE,
    CMD_START, CMD_RESTART, CMD_CONTINUE,
    CMD_STEP, CMD_PSTEP, CMD_TOGGLEBP, CMD_CLEARBP,
    CMD_DISPLAY, CMD_ABOUT, CMD_KEYS
};

enum { DLG_NONE, DLG_MSG, DLG_OPEN, DLG_SAVEAS, DLG_MAKEEXE, DLG_FIND, DLG_CHANGE, DLG_SUBS, DLG_DISPLAY,
       DLG_ABOUT, DLG_ASKCHANGE };
enum { AFTER_NONE, AFTER_NEW, AFTER_OPEN, AFTER_EXIT };

typedef struct { const char *label; int hot; const char *keys; int cmd; } MenuItem;
static const MenuItem m_file[] = {
    { "New", 0, "", CMD_NEW }, { "Open...", 0, "", CMD_OPEN }, { "Save", 0, "Ctrl+S", CMD_SAVE },
    { "Save As...", 5, "", CMD_SAVEAS }, { "-", 0, "", 0 }, { "Make EXE...", 0, "", CMD_MAKEEXE },
    { "-", 0, "", 0 }, { "Exit", 1, "", CMD_EXIT },
};
static const MenuItem m_edit[] = {
    { "Cut", 2, "Shift+Del", CMD_CUT }, { "Copy", 0, "Ctrl+Ins", CMD_COPY },
    { "Paste", 0, "Shift+Ins", CMD_PASTE }, { "Clear", 2, "Del", CMD_CLEAR },
};
static const MenuItem m_view[] = {
    { "SUBs...", 0, "F2", CMD_SUBS }, { "Output Screen", 0, "F4", CMD_OUTPUT },
};
static const MenuItem m_search[] = {
    { "Find...", 0, "", CMD_FIND }, { "Repeat Last Find", 0, "F3", CMD_REPEAT }, { "Change...", 0, "", CMD_CHANGE },
};
static const MenuItem m_run[] = {
    { "Start", 0, "F5", CMD_START }, { "Restart", 0, "Shift+F5", CMD_RESTART }, { "Continue", 0, "F5", CMD_CONTINUE },
};
static const MenuItem m_debug[] = {
    { "Step", 0, "F8", CMD_STEP }, { "Procedure Step", 0, "F10", CMD_PSTEP }, { "-", 0, "", 0 },
    { "Toggle Breakpoint", 0, "F9", CMD_TOGGLEBP }, { "Clear All Breakpoints", 0, "", CMD_CLEARBP },
};
static const MenuItem m_options[] = { { "Display...", 0, "", CMD_DISPLAY } };
static const MenuItem m_help[] = { { "Keyboard", 0, "", CMD_KEYS }, { "About...", 0, "", CMD_ABOUT } };

static const struct { const char *name; int col; const MenuItem *items; int n; } menus[] = {
    { "File", 2, m_file, 8 }, { "Edit", 8, m_edit, 4 }, { "View", 14, m_view, 2 },
    { "Search", 20, m_search, 3 }, { "Run", 28, m_run, 3 }, { "Debug", 33, m_debug, 5 },
    { "Options", 40, m_options, 1 }, { "Help", 73, m_help, 2 },
};
#define NMENUS 8

static const struct { const char *name; int text, back; } schemes[] = {
    { "Classic blue", 7, 1 }, { "White on blue", 15, 1 }, { "Black on grey", 0, 7 },
    { "Green screen", 10, 0 }, { "Amber", 14, 0 }, { "Yellow on blue", 14, 1 },
};
#define NSCHEMES 6

static void do_cmd(Ide *ide, int cmd);

/* ------------------------------------------------------------ document */
static int llen(Ide *ide, int i) { return (i >= 0 && i < ide->nlines && ide->lines[i]) ? (int)strlen(ide->lines[i]) : 0; }
static const char *lptr(Ide *ide, int i) { return (i >= 0 && i < ide->nlines && ide->lines[i]) ? ide->lines[i] : ""; }

static void set_line(Ide *ide, int i, const char *s, int n)
{
    if (n > MAXLINE)
        n = MAXLINE;
    char *old = ide->lines[i];
    ide->lines[i] = qb_strndup(s, n);   /* s may point into the old text */
    qb_free(old);
}

static void grow_bp(Ide *ide)
{
    if (ide->nlines + 1 > ide->capbp) {
        int nc = ide->capbp ? ide->capbp * 2 : 256;
        while (nc < ide->nlines + 1)
            nc *= 2;
        ide->bp = qb_realloc(ide->bp, nc);
        memset(ide->bp + ide->capbp, 0, nc - ide->capbp);
        ide->capbp = nc;
    }
}

static void insert_line(Ide *ide, int at, const char *s, int n)
{
    if (ide->nlines + 1 > ide->caplines) {
        ide->caplines = ide->caplines ? ide->caplines * 2 : 256;
        ide->lines = qb_realloc(ide->lines, ide->caplines * sizeof(char *));
    }
    memmove(ide->lines + at + 1, ide->lines + at, (ide->nlines - at) * sizeof(char *));
    ide->lines[at] = 0;
    ide->nlines++;
    grow_bp(ide);
    memmove(ide->bp + at + 1, ide->bp + at, ide->nlines - at - 1);
    ide->bp[at] = 0;
    set_line(ide, at, s, n);
}

static void delete_line(Ide *ide, int at)
{
    if (ide->nlines <= 1) {
        set_line(ide, 0, "", 0);
        return;
    }
    qb_free(ide->lines[at]);
    memmove(ide->lines + at, ide->lines + at + 1, (ide->nlines - at - 1) * sizeof(char *));
    memmove(ide->bp + at, ide->bp + at + 1, ide->nlines - at - 1);
    ide->nlines--;
}

static void clear_doc(Ide *ide)
{
    for (int i = 0; i < ide->nlines; i++)
        qb_free(ide->lines[i]);
    ide->nlines = 0;
    insert_line(ide, 0, "", 0);
    ide->cx = ide->cy = ide->top = ide->left = 0;
    ide->sel = 0;
    ide->modified = 0;
    ide->line_dirty = 0;
    memset(ide->bp, 0, ide->capbp);
}

int ide_set_text(Ide *ide, const char *text, int len)
{
    clear_doc(ide);
    int first = 1, i = 0;
    while (i < len) {
        int s = i;
        while (i < len && text[i] != '\n' && text[i] != '\r' && text[i] != 26)
            i++;
        char tmp[MAXLINE + 1];
        int n = 0;
        for (int k = s; k < i && n < MAXLINE; k++) {
            if (text[k] == '\t') {
                do
                    tmp[n++] = ' ';
                while ((n & 7) && n < MAXLINE);
            } else
                tmp[n++] = text[k];
        }
        if (first) {
            set_line(ide, 0, tmp, n);
            first = 0;
        } else
            insert_line(ide, ide->nlines, tmp, n);
        if (i < len && text[i] == 26)
            break;
        if (i < len && text[i] == '\r')
            i++;
        if (i < len && text[i] == '\n')
            i++;
        if (i >= len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
            break;
    }
    ide->modified = 0;
    return 1;
}

char *ide_get_text(Ide *ide, int *len)
{
    int total = 0;
    for (int i = 0; i < ide->nlines; i++)
        total += llen(ide, i) + 2;
    char *b = qb_alloc(total + 1);
    int k = 0;
    /* drop trailing empty lines */
    int n = ide->nlines;
    while (n > 1 && llen(ide, n - 1) == 0)
        n--;
    for (int i = 0; i < n; i++) {
        int l = llen(ide, i);
        memcpy(b + k, lptr(ide, i), l);
        k += l;
        b[k++] = '\r';
        b[k++] = '\n';
    }
    *len = k;
    return b;
}

/* compiler text: lines joined with '\n' so compiler line numbers match */
static char *program_text(Ide *ide, int *len)
{
    int total = 0;
    for (int i = 0; i < ide->nlines; i++)
        total += llen(ide, i) + 1;
    char *b = qb_alloc(total + 1);
    int k = 0;
    for (int i = 0; i < ide->nlines; i++) {
        int l = llen(ide, i);
        memcpy(b + k, lptr(ide, i), l);
        k += l;
        b[k++] = '\n';
    }
    *len = k;
    return b;
}

/* ------------------------------------------------------------ files */
static int read_whole(const char *path, char **out, int *len)
{
    int err;
    void *h = plat_fopen(path, PF_READ, &err);
    if (!h)
        return 0;
    int64_t n = plat_fsize(h);
    if (n < 0 || n > 4 * 1024 * 1024) {
        plat_fclose(h);
        return 0;
    }
    char *b = qb_alloc((size_t)n + 1);
    plat_fseek(h, 0);
    int got = n ? plat_fread(h, b, (int)n) : 0;
    plat_fclose(h);
    if (got < 0)
        got = 0;
    *out = b;
    *len = got;
    return 1;
}

static void msgbox(Ide *ide, const char *title, const char *l1, const char *l2);

static void base_name(const char *path, char *out, int n)
{
    const char *p = path;
    for (const char *q = path; *q; q++)
        if (*q == '\\' || *q == '/' || *q == ':')
            p = q + 1;
    qb_strlcpy(out, p, n);
}

static void add_ext(char *name, int n)
{
    const char *b = name;
    for (const char *q = name; *q; q++)
        if (*q == '\\' || *q == '/' || *q == ':')
            b = q + 1;
    for (const char *q = b; *q; q++)
        if (*q == '.')
            return;
    int l = (int)strlen(name);
    if (l + 4 < n)
        memcpy(name + l, ".BAS", 5);
}

int ide_load(Ide *ide, const char *path)
{
    char p[260];
    qb_strlcpy(p, path, sizeof p);
    char *text;
    int len;
    if (!read_whole(p, &text, &len)) {
        add_ext(p, sizeof p);
        if (!read_whole(p, &text, &len)) {
            /* a new file */
            clear_doc(ide);
            qb_strlcpy(ide->filename, p, sizeof ide->filename);
            return 0;
        }
    }
    ide_set_text(ide, text, len);
    qb_free(text);
    qb_strlcpy(ide->filename, p, sizeof ide->filename);
    ide->prog_stale = 1;
    return 1;
}

static int save_to(Ide *ide, const char *path)
{
    int err;
    void *h = plat_fopen(path, PF_WRITE | PF_CREATE, &err);
    if (!h) {
        msgbox(ide, "Error", "Path/File access error", path);
        return 0;
    }
    int len;
    char *t = ide_get_text(ide, &len);
    int w = plat_fwrite(h, t, len);
    plat_fclose(h);
    qb_free(t);
    if (w != len) {
        msgbox(ide, "Error", "Disk full", path);
        return 0;
    }
    qb_strlcpy(ide->filename, path, sizeof ide->filename);
    ide->modified = 0;
    return 1;
}

/* ------------------------------------------------------------ lifecycle */
static void set_scheme(Ide *ide, int k)
{
    ide->scheme = k;
    ide->c_text = schemes[k].text;
    ide->c_back = schemes[k].back;
}

Ide *ide_new(Screen *progscreen)
{
    Ide *ide = qb_alloc(sizeof(Ide));
    ide->scr = progscreen;
    clear_doc(ide);
    set_scheme(ide, 0);
    ide->c_menu = 0;
    ide->c_menuback = 7;
    ide->c_hot = 15;
    ide->c_status = 15;
    ide->c_statusback = 3;
    ide->cur_stmt_line = -1;
    ide->menu = -1;
    ide->prog_stale = 1;
    ide_update(ide);
    return ide;
}

void ide_free(Ide *ide)
{
    for (int i = 0; i < ide->nlines; i++)
        qb_free(ide->lines[i]);
    qb_free(ide->lines);
    qb_free(ide->bp);
    qb_free(ide->list);
    qb_free(ide->list_line);
    if (ide->vm)
        vm_free(ide->vm);
    if (ide->prog)
        prog_free(ide->prog);
    if (ide->ivm)
        vm_free(ide->ivm);
    if (ide->iprog)
        prog_free(ide->iprog);
    qb_free(ide);
}

const char *ide_title(Ide *ide)
{
    static char t[300];
    char b[64];
    if (ide->filename[0])
        base_name(ide->filename, b, sizeof b);
    else
        qb_strlcpy(b, "Untitled", sizeof b);
    qb_snprintf(t, sizeof t, "%s - %s%s", QB_TITLE, b, ide->modified ? " *" : "");
    return t;
}

/* ------------------------------------------------------------ drawing */
static int A(int fg, int bg) { return (bg & 7) << 4 | (fg & 15); }

static void put(Ide *ide, int r, int c, int ch, int attr)
{
    if (r < 0 || r >= IDE_ROWS || c < 0 || c >= IDE_COLS)
        return;
    ide->chars[r * IDE_COLS + c] = (uint8_t)ch;
    ide->attrs[r * IDE_COLS + c] = (uint8_t)attr;
}

static void puts_at(Ide *ide, int r, int c, const char *s, int attr)
{
    for (; *s; s++, c++)
        put(ide, r, c, (unsigned char)*s, attr);
}

static void fill(Ide *ide, int r, int c0, int c1, int ch, int attr)
{
    for (int c = c0; c <= c1; c++)
        put(ide, r, c, ch, attr);
}

static void box(Ide *ide, int r0, int c0, int r1, int c1, int attr, int shadow)
{
    for (int r = r0; r <= r1; r++)
        fill(ide, r, c0, c1, ' ', attr);
    put(ide, r0, c0, 218, attr);
    put(ide, r0, c1, 191, attr);
    put(ide, r1, c0, 192, attr);
    put(ide, r1, c1, 217, attr);
    fill(ide, r0, c0 + 1, c1 - 1, 196, attr);
    fill(ide, r1, c0 + 1, c1 - 1, 196, attr);
    for (int r = r0 + 1; r < r1; r++) {
        put(ide, r, c0, 179, attr);
        put(ide, r, c1, 179, attr);
    }
    if (shadow) {
        for (int r = r0 + 1; r <= r1 + 1; r++)
            for (int c = c1 + 1; c <= c1 + 2; c++)
                if (r < IDE_ROWS && c < IDE_COLS)
                    ide->attrs[r * IDE_COLS + c] = 8;
        for (int c = c0 + 2; c <= c1 + 2; c++)
            if (r1 + 1 < IDE_ROWS && c < IDE_COLS)
                ide->attrs[(r1 + 1) * IDE_COLS + c] = 8;
    }
}

static int in_sel(Ide *ide, int line, int col)
{
    if (!ide->sel)
        return 0;
    int ay = ide->sy, ax = ide->sx, by = ide->cy, bx = ide->cx;
    if (ay > by || (ay == by && ax > bx)) {
        int t = ay; ay = by; by = t;
        t = ax; ax = bx; bx = t;
    }
    if (line < ay || line > by)
        return 0;
    if (line == ay && col < ax)
        return 0;
    if (line == by && col >= bx)
        return 0;
    return 1;
}

static void draw_menubar(Ide *ide)
{
    int at = A(ide->c_menu, ide->c_menuback);
    fill(ide, ROW_MENU, 0, IDE_COLS - 1, ' ', at);
    for (int i = 0; i < NMENUS; i++) {
        int sel = ide->menu == i || (ide->menubar_active && ide->mitem == i && ide->menu < 0);
        int a = sel ? A(15, 0) : at;
        int c = menus[i].col;
        put(ide, ROW_MENU, c - 1, ' ', a);
        puts_at(ide, ROW_MENU, c, menus[i].name, a);
        put(ide, ROW_MENU, c + (int)strlen(menus[i].name), ' ', a);
        if (ide->alt_hint || ide->menubar_active)
            put(ide, ROW_MENU, c, (unsigned char)menus[i].name[0], sel ? A(15, 0) : A(15, ide->c_menuback));
    }
}

static int menu_width(int m)
{
    int w = 0;
    for (int i = 0; i < menus[m].n; i++) {
        int l = (int)strlen(menus[m].items[i].label) + (int)strlen(menus[m].items[i].keys) + 4;
        if (l > w)
            w = l;
    }
    return w + 2;
}

static int menu_left(int m)
{
    int w = menu_width(m);
    int c = menus[m].col - 2;
    if (c + w + 1 >= IDE_COLS)
        c = IDE_COLS - w - 3;
    return c;
}

static void draw_menu(Ide *ide)
{
    int m = ide->menu;
    if (m < 0)
        return;
    int w = menu_width(m), c0 = menu_left(m), n = menus[m].n;
    int at = A(0, 7);
    box(ide, 1, c0, 2 + n, c0 + w, at, 1);
    for (int i = 0; i < n; i++) {
        const MenuItem *it = &menus[m].items[i];
        int r = 2 + i;
        if (it->label[0] == '-') {
            put(ide, r, c0, 195, at);
            fill(ide, r, c0 + 1, c0 + w - 1, 196, at);
            put(ide, r, c0 + w, 180, at);
            continue;
        }
        int sel = i == ide->mitem;
        int a = sel ? A(15, 0) : at;
        fill(ide, r, c0 + 1, c0 + w - 1, ' ', a);
        puts_at(ide, r, c0 + 2, it->label, a);
        put(ide, r, c0 + 2 + it->hot, (unsigned char)it->label[it->hot], sel ? A(15, 0) : A(15, 7));
        puts_at(ide, r, c0 + w - 1 - (int)strlen(it->keys), it->keys, a);
    }
}

static void draw_editor(Ide *ide)
{
    int tattr = A(ide->c_text, ide->c_back);
    int battr = A(ide->c_text, ide->c_back);
    /* title bar */
    fill(ide, ROW_TITLE, 0, IDE_COLS - 1, 196, battr);
    put(ide, ROW_TITLE, 0, 218, battr);
    put(ide, ROW_TITLE, IDE_COLS - 1, 191, battr);
    char name[64];
    if (ide->filename[0]) {
        base_name(ide->filename, name, sizeof name);
        for (char *p = name; *p; p++)
            *p = (char)qb_toupper((unsigned char)*p);
    } else
        qb_strlcpy(name, "Untitled", sizeof name);
    int nl = (int)strlen(name);
    int tc = (IDE_COLS - nl - 2) / 2;
    put(ide, ROW_TITLE, tc, ' ', A(ide->c_back, ide->c_text));
    puts_at(ide, ROW_TITLE, tc + 1, name, A(ide->c_back, ide->c_text));
    put(ide, ROW_TITLE, tc + 1 + nl, ' ', A(ide->c_back, ide->c_text));
    /* text */
    for (int r = 0; r < EDIT_ROWS; r++) {
        int row = ROW_EDIT0 + r, line = ide->top + r;
        put(ide, row, 0, 179, battr);
        const char *s = lptr(ide, line);
        int l = line < ide->nlines ? llen(ide, line) : 0;
        int base = tattr;
        if (line < ide->nlines && ide->bp[line])
            base = A(15, 4);
        if (line == ide->cur_stmt_line)
            base = A(15, 3);
        for (int c = 0; c < EDIT_COLS; c++) {
            int col = ide->left + c;
            int ch = col < l ? (unsigned char)s[col] : ' ';
            int a = base;
            if (line < ide->nlines && in_sel(ide, line, col))
                a = A(ide->c_back, ide->c_text);
            put(ide, row, EDIT_COL0 + c, ch, a);
        }
        /* vertical scroll bar */
        int sa = A(0, 7);
        if (r == 0)
            put(ide, row, IDE_COLS - 1, 24, sa);
        else if (r == EDIT_ROWS - 1)
            put(ide, row, IDE_COLS - 1, 25, sa);
        else
            put(ide, row, IDE_COLS - 1, 176, A(0, 7));
    }
    int span = EDIT_ROWS - 3;
    int thumb = ide->nlines > 1 ? ide->cy * span / (ide->nlines - 1) : 0;
    if (thumb > span)
        thumb = span;
    put(ide, ROW_EDIT0 + 1 + thumb, IDE_COLS - 1, 219, A(0, 7));
    /* horizontal scroll bar */
    put(ide, ROW_HSCROLL, 0, 179, battr);
    put(ide, ROW_HSCROLL, 1, 27, A(0, 7));
    fill(ide, ROW_HSCROLL, 2, IDE_COLS - 3, 176, A(0, 7));
    put(ide, ROW_HSCROLL, IDE_COLS - 2, 26, A(0, 7));
    put(ide, ROW_HSCROLL, IDE_COLS - 1, 179, battr);
    int hthumb = 2 + (ide->left * (IDE_COLS - 5)) / (MAXLINE - EDIT_COLS + 1);
    put(ide, ROW_HSCROLL, hthumb, 219, A(0, 7));
    /* immediate window */
    fill(ide, ROW_IMMTITLE, 0, IDE_COLS - 1, 196, battr);
    put(ide, ROW_IMMTITLE, 0, 195, battr);
    put(ide, ROW_IMMTITLE, IDE_COLS - 1, 180, battr);
    int ia = ide->focus == 1 ? A(ide->c_back, ide->c_text) : battr;
    puts_at(ide, ROW_IMMTITLE, 34, " Immediate ", ia);
    for (int r = ROW_IMM; r < ROW_STATUS; r++) {
        fill(ide, r, 0, IDE_COLS - 1, ' ', tattr);
        put(ide, r, 0, 179, battr);
        put(ide, r, IDE_COLS - 1, 179, battr);
    }
    for (int i = 0; i < ide->immlen && i < IDE_COLS - 2; i++)
        put(ide, ROW_IMM, 1 + i, (unsigned char)ide->imm[i], tattr);
}

static void draw_status(Ide *ide)
{
    int a = A(ide->c_status == 15 ? 15 : 0, ide->c_statusback);
    fill(ide, ROW_STATUS, 0, IDE_COLS - 1, ' ', a);
    const char *hint;
    if (ide->menu >= 0 || ide->menubar_active)
        hint = " F1=Help  Enter=Execute  Esc=Cancel  Arrow=Next Item";
    else if (ide->vm && ide->cur_stmt_line >= 0)
        hint = " <F5=Continue> <F8=Step> <F9=Breakpoint> <Shift+F5=Restart>";
    else
        hint = " <Shift+F1=Help> <F6=Window> <F2=Subs> <F5=Run> <F8=Step>";
    puts_at(ide, ROW_STATUS, 0, hint, a);
    char pos[32];
    qb_snprintf(pos, sizeof pos, "%c %05d:%03d ", ide->overwrite ? 'O' : ' ', ide->cy + 1, ide->cx + 1);
    put(ide, ROW_STATUS, 62, 179, a);
    puts_at(ide, ROW_STATUS, 66, pos, a);
}

static void draw_buttons(Ide *ide, int row, int c0, int c1)
{
    int total = 0;
    for (int i = 0; i < ide->dlg_nbuttons; i++)
        total += (int)strlen(ide->dlg_buttons[i]) + 4 + 2;
    int c = c0 + ((c1 - c0 + 1) - total + 2) / 2;
    for (int i = 0; i < ide->dlg_nbuttons; i++) {
        int sel = ide->dlg_button == i && ide->ffocus >= ide->nfields + (ide->dlg == DLG_OPEN || ide->dlg == DLG_SUBS || ide->dlg == DLG_DISPLAY);
        int a = sel ? A(15, 0) : A(0, 7);
        put(ide, row, c, '<', a);
        put(ide, row, c + 1, ' ', a);
        puts_at(ide, row, c + 2, ide->dlg_buttons[i], a);
        int l = (int)strlen(ide->dlg_buttons[i]);
        put(ide, row, c + 2 + l, ' ', a);
        put(ide, row, c + 3 + l, '>', a);
        c += l + 6;
    }
}

/* dialog geometry shared by drawing and mouse hits */
static void dlg_rect(Ide *ide, int *r0, int *c0, int *r1, int *c1)
{
    int w = 56, h = 0;
    switch (ide->dlg) {
    case DLG_MSG: case DLG_ASKCHANGE: case DLG_ABOUT: {
        w = (int)strlen(ide->dlg_title) + 8;
        for (int i = 0; i < ide->dlg_nlines; i++)
            if ((int)strlen(ide->dlg_text[i]) + 6 > w)
                w = (int)strlen(ide->dlg_text[i]) + 6;
        if (w < 34)
            w = 34;
        h = ide->dlg_nlines + 5;
        break;
    }
    case DLG_OPEN: w = 60; h = 17; break;
    case DLG_SUBS: w = 50; h = 16; break;
    case DLG_DISPLAY: w = 40; h = 6 + NSCHEMES; break;
    default: h = 5 + 3 * ide->nfields; break;
    }
    *r0 = (IDE_ROWS - h) / 2;
    *c0 = (IDE_COLS - w) / 2;
    *r1 = *r0 + h - 1;
    *c1 = *c0 + w - 1;
}

static void draw_field(Ide *ide, int k, int row, int c0, int width)
{
    int a = A(0, 7);
    put(ide, row, c0, 218, a);
    fill(ide, row, c0 + 1, c0 + width, 196, a);
    put(ide, row, c0 + width + 1, 191, a);
    puts_at(ide, row, c0 + 2, ide->flabel[k], a);
    put(ide, row + 1, c0, 179, a);
    fill(ide, row + 1, c0 + 1, c0 + width, ' ', A(0, 7));
    int start = ide->fcur[k] >= width ? ide->fcur[k] - width + 1 : 0;
    for (int i = 0; i < width && start + i < ide->flen[k]; i++)
        put(ide, row + 1, c0 + 1 + i, (unsigned char)ide->field[k][start + i], A(0, 7));
    put(ide, row + 1, c0 + width + 1, 179, a);
    put(ide, row + 2, c0, 192, a);
    fill(ide, row + 2, c0 + 1, c0 + width, 196, a);
    put(ide, row + 2, c0 + width + 1, 217, a);
    if (ide->ffocus == k) {
        ide->cur_row = row + 1;
        ide->cur_col = c0 + 1 + ide->fcur[k] - start;
        ide->cur_visible = 1;
    }
}

static void draw_dialog(Ide *ide)
{
    if (!ide->dlg)
        return;
    int r0, c0, r1, c1;
    dlg_rect(ide, &r0, &c0, &r1, &c1);
    int a = A(0, 7);
    box(ide, r0, c0, r1, c1, a, 1);
    int tl = (int)strlen(ide->dlg_title);
    puts_at(ide, r0, c0 + (c1 - c0 + 1 - tl) / 2, ide->dlg_title, a);
    switch (ide->dlg) {
    case DLG_MSG: case DLG_ASKCHANGE: case DLG_ABOUT:
        for (int i = 0; i < ide->dlg_nlines; i++) {
            int l = (int)strlen(ide->dlg_text[i]);
            puts_at(ide, r0 + 2 + i, c0 + (c1 - c0 + 1 - l) / 2, ide->dlg_text[i], a);
        }
        put(ide, r1 - 2, c0, 195, a);
        fill(ide, r1 - 2, c0 + 1, c1 - 1, 196, a);
        put(ide, r1 - 2, c1, 180, a);
        draw_buttons(ide, r1 - 1, c0, c1);
        ide->ffocus = ide->nfields;
        break;
    case DLG_OPEN: case DLG_SUBS: case DLG_DISPLAY: {
        int lr0 = r0 + 1, lc0 = c0 + 2, lw = c1 - c0 - 4;
        if (ide->nfields) {
            draw_field(ide, 0, r0 + 1, c0 + 2, c1 - c0 - 5);
            lr0 = r0 + 4;
        }
        int lh = r1 - 3 - lr0;
        box(ide, lr0, lc0, lr0 + lh, lc0 + lw, a, 0);
        for (int i = 0; i < lh - 1; i++) {
            int k = ide->listtop + i;
            if (k >= ide->nlist)
                break;
            int sel = k == ide->listsel;
            int la = sel ? (ide->ffocus == ide->nfields ? A(15, 0) : A(7, 0)) : a;
            fill(ide, lr0 + 1 + i, lc0 + 1, lc0 + lw - 1, ' ', la);
            puts_at(ide, lr0 + 1 + i, lc0 + 2, ide->list[k], la);
        }
        put(ide, r1 - 2, c0, 195, a);
        fill(ide, r1 - 2, c0 + 1, c1 - 1, 196, a);
        put(ide, r1 - 2, c1, 180, a);
        draw_buttons(ide, r1 - 1, c0, c1);
        break;
    }
    default:
        for (int k = 0; k < ide->nfields; k++)
            draw_field(ide, k, r0 + 1 + 3 * k, c0 + 2, c1 - c0 - 5);
        put(ide, r1 - 2, c0, 195, a);
        fill(ide, r1 - 2, c0 + 1, c1 - 1, 196, a);
        put(ide, r1 - 2, c1, 180, a);
        draw_buttons(ide, r1 - 1, c0, c1);
        break;
    }
}

void ide_update(Ide *ide)
{
    /* keep the cursor visible */
    if (ide->cy < ide->top)
        ide->top = ide->cy;
    if (ide->cy >= ide->top + EDIT_ROWS)
        ide->top = ide->cy - EDIT_ROWS + 1;
    if (ide->cx < ide->left)
        ide->left = ide->cx;
    if (ide->cx >= ide->left + EDIT_COLS)
        ide->left = ide->cx - EDIT_COLS + 1;
    draw_menubar(ide);
    draw_editor(ide);
    draw_status(ide);
    ide->cur_visible = 0;
    if (ide->focus == 0) {
        ide->cur_row = ROW_EDIT0 + ide->cy - ide->top;
        ide->cur_col = EDIT_COL0 + ide->cx - ide->left;
    } else {
        ide->cur_row = ROW_IMM;
        ide->cur_col = 1 + ide->immcx;
    }
    ide->cur_visible = ide->menu < 0 && !ide->menubar_active;
    ide->cur_big = ide->overwrite;
    draw_menu(ide);
    if (ide->dlg) {
        ide->cur_visible = 0;
        draw_dialog(ide);
    }
}

void ide_render(Ide *ide, uint32_t *out, int *w, int *h, int blink)
{
    if (ide_shows_program(ide)) {
        Screen *s = ide->scr;
        plat_screen_lock();
        scr_render(s, out, w, h, blink, s->cursor_on);
        plat_screen_unlock();
        return;
    }
    ide_update(ide);
    static uint32_t pal[16];
    for (int i = 0; i < 16; i++)
        pal[i] = scr_ega_rgb(i == 6 ? 20 : i < 8 ? i : i + 48);
    *w = IDE_COLS * 8;
    *h = IDE_ROWS * 16;
    scr_render_cells(ide->chars, ide->attrs, IDE_COLS, IDE_ROWS, 8, 16, pal, out, *w, 1,
                     ide->cur_visible && blink ? ide->cur_row + 1 : 0, ide->cur_col + 1,
                     ide->cur_big ? 8 : 14, 15);
}

int ide_shows_program(Ide *ide)
{
    return ide->state == IDE_RUNNING || ide->state == IDE_PRESSKEY || ide->state == IDE_OUTPUT;
}

/* ------------------------------------------------------------ dialogs */
static void dlg_reset(Ide *ide, int kind, const char *title)
{
    ide->dlg = kind;
    qb_strlcpy(ide->dlg_title, title, sizeof ide->dlg_title);
    ide->dlg_nlines = 0;
    ide->nfields = 0;
    ide->ffocus = 0;
    ide->dlg_button = 0;
    ide->dlg_nbuttons = 0;
    ide->nlist = 0;
    ide->listsel = 0;
    ide->listtop = 0;
    ide->menu = -1;
    ide->menubar_active = 0;
}

static void msgbox(Ide *ide, const char *title, const char *l1, const char *l2)
{
    dlg_reset(ide, DLG_MSG, title);
    if (l1 && *l1)
        qb_strlcpy(ide->dlg_text[ide->dlg_nlines++], l1, 80);
    if (l2 && *l2)
        qb_strlcpy(ide->dlg_text[ide->dlg_nlines++], l2, 80);
    ide->dlg_buttons[0] = "OK";
    ide->dlg_nbuttons = 1;
    ide->dlg_after = AFTER_NONE;
}

static void ask_save(Ide *ide, int after)
{
    dlg_reset(ide, DLG_MSG, "");
    qb_strlcpy(ide->dlg_text[0], "Loaded file is not saved. Save it now?", 80);
    ide->dlg_nlines = 1;
    ide->dlg_buttons[0] = "Yes";
    ide->dlg_buttons[1] = "No";
    ide->dlg_buttons[2] = "Cancel";
    ide->dlg_nbuttons = 3;
    ide->dlg_after = after;
}

static void set_field(Ide *ide, int k, const char *label, const char *text)
{
    qb_strlcpy(ide->flabel[k], label, sizeof ide->flabel[k]);
    qb_strlcpy(ide->field[k], text, sizeof ide->field[k]);
    ide->flen[k] = (int)strlen(ide->field[k]);
    ide->fcur[k] = ide->flen[k];
}

static void list_alloc(Ide *ide, int n)
{
    qb_free(ide->list);
    qb_free(ide->list_line);
    ide->list = qb_alloc((n + 1) * 64);
    ide->list_line = qb_alloc((n + 1) * sizeof(int));
    ide->nlist = 0;
}

static int ent_cmp(const PlatDirEnt *a, const PlatDirEnt *b)
{
    if (a->isdir != b->isdir)
        return a->isdir ? -1 : 1;
    return qb_strcmp(a->name, b->name);
}

static void fill_open_list(Ide *ide)
{
    PlatDirEnt *e = qb_alloc(400 * sizeof(PlatDirEnt));
    int n = plat_list_dir("*.*", e, 400);
    /* sort: directories first, then names */
    for (int i = 1; i < n; i++) {
        PlatDirEnt t = e[i];
        int j = i - 1;
        while (j >= 0 && ent_cmp(&e[j], &t) > 0) {
            e[j + 1] = e[j];
            j--;
        }
        e[j + 1] = t;
    }
    list_alloc(ide, n + 1);
    qb_strlcpy(ide->list[ide->nlist], "..", 64);
    ide->list_line[ide->nlist++] = 1;
    for (int i = 0; i < n; i++) {
        int isbas = 0;
        int l = (int)strlen(e[i].name);
        if (l > 4 && qb_strieq(e[i].name + l - 4, ".BAS"))
            isbas = 1;
        if (!e[i].isdir && !isbas)
            continue;
        if (e[i].isdir)
            qb_snprintf(ide->list[ide->nlist], 64, "%s\\", e[i].name);
        else
            qb_strlcpy(ide->list[ide->nlist], e[i].name, 64);
        ide->list_line[ide->nlist++] = e[i].isdir;
    }
    qb_free(e);
    ide->listsel = 0;
    ide->listtop = 0;
}

static void open_dialog(Ide *ide)
{
    dlg_reset(ide, DLG_OPEN, " Open Program ");
    ide->nfields = 1;
    set_field(ide, 0, " File Name: ", "*.BAS");
    ide->dlg_buttons[0] = "OK";
    ide->dlg_buttons[1] = "Cancel";
    ide->dlg_nbuttons = 2;
    fill_open_list(ide);
}

static int is_word(const char *s, int n, const char *w)
{
    int l = (int)strlen(w);
    if (n < l || !qb_strnieq(s, w, l))
        return 0;
    return n == l || s[l] == ' ' || s[l] == '(' || s[l] == '\t';
}

static void subs_dialog(Ide *ide)
{
    dlg_reset(ide, DLG_SUBS, " SUBs ");
    ide->dlg_buttons[0] = "Edit in Active";
    ide->dlg_buttons[1] = "Cancel";
    ide->dlg_nbuttons = 2;
    list_alloc(ide, ide->nlines + 1);
    char nm[64];
    base_name(ide->filename[0] ? ide->filename : "Untitled", nm, sizeof nm);
    for (char *p = nm; *p; p++)
        *p = (char)qb_toupper((unsigned char)*p);
    qb_strlcpy(ide->list[0], nm, 64);
    ide->list_line[0] = 0;
    ide->nlist = 1;
    for (int i = 0; i < ide->nlines; i++) {
        const char *s = lptr(ide, i);
        while (*s == ' ')
            s++;
        int n = (int)strlen(s);
        int k = is_word(s, n, "SUB") ? 4 : is_word(s, n, "FUNCTION") ? 9 : 0;
        if (!k || is_word(s, n, "SUB") == 0 ? 0 : 0)
            ;
        if (k) {
            const char *p = s + k;
            while (*p == ' ')
                p++;
            char name[48];
            int j = 0;
            while (p[j] && p[j] != ' ' && p[j] != '(' && j < 40) {
                name[j] = p[j];
                j++;
            }
            name[j] = 0;
            qb_snprintf(ide->list[ide->nlist], 64, "  %s", name);
            ide->list_line[ide->nlist++] = i;
        }
    }
}

static void display_dialog(Ide *ide)
{
    dlg_reset(ide, DLG_DISPLAY, " Display ");
    ide->dlg_buttons[0] = "OK";
    ide->dlg_buttons[1] = "Cancel";
    ide->dlg_nbuttons = 2;
    list_alloc(ide, NSCHEMES);
    for (int i = 0; i < NSCHEMES; i++) {
        qb_strlcpy(ide->list[i], schemes[i].name, 64);
        ide->list_line[i] = i;
    }
    ide->nlist = NSCHEMES;
    ide->listsel = ide->scheme;
}

static void about_dialog(Ide *ide)
{
    dlg_reset(ide, DLG_ABOUT, " About ");
    char l0[40];
    qb_snprintf(l0, sizeof l0, "%c BASIC", 236);
    qb_strlcpy(ide->dlg_text[0], l0, 80);
    qb_strlcpy(ide->dlg_text[1], "Infinity BASIC version " QB_VERSION, 80);
    qb_strlcpy(ide->dlg_text[2], "for Infinity 95", 80);
    qb_strlcpy(ide->dlg_text[3], "", 80);
    qb_strlcpy(ide->dlg_text[4], "Interpreter, debugger and EXE compiler", 80);
    ide->dlg_nlines = 5;
    ide->dlg_buttons[0] = "OK";
    ide->dlg_nbuttons = 1;
}

/* ------------------------------------------------------------ editing */
static void clamp_cursor(Ide *ide)
{
    if (ide->cy < 0)
        ide->cy = 0;
    if (ide->cy >= ide->nlines)
        ide->cy = ide->nlines - 1;
    if (ide->cx < 0)
        ide->cx = 0;
    if (ide->cx > MAXLINE)
        ide->cx = MAXLINE;
}

static int inside_type_block(Ide *ide, int line)
{
    for (int i = line - 1; i >= 0; i--) {
        const char *s = lptr(ide, i);
        while (*s == ' ')
            s++;
        int n = (int)strlen(s);
        if (is_word(s, n, "END") ) {
            const char *p = s + 3;
            while (*p == ' ')
                p++;
            if (is_word(p, (int)strlen(p), "TYPE"))
                return 0;
        }
        if (is_word(s, n, "TYPE"))
            return 1;
        if (is_word(s, n, "SUB") || is_word(s, n, "FUNCTION"))
            return 0;
    }
    return 0;
}

/* capitalise keywords and check syntax of a line the cursor is leaving */
static void check_line(Ide *ide, int line)
{
    if (line < 0 || line >= ide->nlines)
        return;
    char out[MAXLINE + 64];
    int l = llen(ide, line);
    int n = lex_capitalize(lptr(ide, line), l, out, sizeof out);
    if (n != l || memcmp(out, lptr(ide, line), l))
        set_line(ide, line, out, n);
    if (inside_type_block(ide, line))
        return;
    CompErr e;
    if (!qb_check_line(lptr(ide, line), llen(ide, line), &e)) {
        msgbox(ide, "", e.msg, "");
        ide->cy = line;
        ide->cx = e.col;
    }
}

static void move_to(Ide *ide, int x, int y, int mods)
{
    int oldy = ide->cy;
    if (mods & IM_SHIFT) {
        if (!ide->sel) {
            ide->sel = 1;
            ide->sx = ide->cx;
            ide->sy = ide->cy;
        }
    } else
        ide->sel = 0;
    ide->cx = x;
    ide->cy = y;
    clamp_cursor(ide);
    if (ide->sel && ide->sx == ide->cx && ide->sy == ide->cy)
        ide->sel = 0;
    if (ide->cy != oldy && ide->line_dirty) {
        ide->line_dirty = 0;
        check_line(ide, oldy);
    }
}

static void touch(Ide *ide)
{
    ide->modified = 1;
    ide->line_dirty = 1;
    if (ide->vm && ide->cur_stmt_line >= 0)
        ide->prog_stale = 1;
    ide->prog_stale = 1;
}

static void sel_bounds(Ide *ide, int *ay, int *ax, int *by, int *bx)
{
    *ay = ide->sy, *ax = ide->sx, *by = ide->cy, *bx = ide->cx;
    if (*ay > *by || (*ay == *by && *ax > *bx)) {
        int t = *ay; *ay = *by; *by = t;
        t = *ax; *ax = *bx; *bx = t;
    }
}

static char *sel_text(Ide *ide, int *len)
{
    int ay, ax, by, bx;
    sel_bounds(ide, &ay, &ax, &by, &bx);
    int cap = 64;
    for (int i = ay; i <= by; i++)
        cap += llen(ide, i) + 2;
    char *b = qb_alloc(cap);
    int k = 0;
    for (int i = ay; i <= by; i++) {
        int l = llen(ide, i);
        int s = i == ay ? ax : 0, e = i == by ? bx : l;
        if (s > l)
            s = l;
        if (e > l)
            e = l;
        if (e > s) {
            memcpy(b + k, lptr(ide, i) + s, e - s);
            k += e - s;
        }
        if (i != by) {
            b[k++] = '\r';
            b[k++] = '\n';
        }
    }
    *len = k;
    return b;
}

static void delete_sel(Ide *ide)
{
    if (!ide->sel)
        return;
    int ay, ax, by, bx;
    sel_bounds(ide, &ay, &ax, &by, &bx);
    int la = llen(ide, ay), lb = llen(ide, by);
    char buf[2 * MAXLINE + 2];
    int s = ax < la ? ax : la;
    memcpy(buf, lptr(ide, ay), s);
    int n = s;
    while (n < ax)
        buf[n++] = ' ';
    if (bx < lb) {
        memcpy(buf + n, lptr(ide, by) + bx, lb - bx);
        n += lb - bx;
    }
    for (int i = by; i > ay; i--)
        delete_line(ide, i);
    set_line(ide, ay, buf, n);
    ide->cy = ay;
    ide->cx = ax;
    ide->sel = 0;
    touch(ide);
}

static void insert_text(Ide *ide, const char *t, int n)
{
    if (ide->sel)
        delete_sel(ide);
    for (int i = 0; i < n; i++) {
        char c = t[i];
        if (c == '\r')
            continue;
        if (c == '\n') {
            int l = llen(ide, ide->cy);
            int x = ide->cx < l ? ide->cx : l;
            char rest[MAXLINE + 1];
            int rn = l - x;
            memcpy(rest, lptr(ide, ide->cy) + x, rn);
            set_line(ide, ide->cy, lptr(ide, ide->cy), x);
            insert_line(ide, ide->cy + 1, rest, rn);
            ide->cy++;
            ide->cx = 0;
            continue;
        }
        if (c == '\t')
            c = ' ';
        int l = llen(ide, ide->cy);
        if (l >= MAXLINE)
            continue;
        char buf[MAXLINE + 2];
        memcpy(buf, lptr(ide, ide->cy), l);
        while (l < ide->cx)
            buf[l++] = ' ';
        memmove(buf + ide->cx + 1, buf + ide->cx, l - ide->cx);
        buf[ide->cx] = c;
        set_line(ide, ide->cy, buf, l + 1);
        ide->cx++;
    }
    touch(ide);
}

static void type_char(Ide *ide, int c)
{
    if (ide->sel)
        delete_sel(ide);
    int l = llen(ide, ide->cy);
    char buf[MAXLINE + 2];
    memcpy(buf, lptr(ide, ide->cy), l);
    while (l < ide->cx)
        buf[l++] = ' ';
    if (ide->overwrite && ide->cx < l)
        buf[ide->cx] = (char)c;
    else {
        if (l >= MAXLINE)
            return;
        memmove(buf + ide->cx + 1, buf + ide->cx, l - ide->cx);
        buf[ide->cx] = (char)c;
        l++;
    }
    set_line(ide, ide->cy, buf, l);
    ide->cx++;
    touch(ide);
}

static void enter_key(Ide *ide)
{
    if (ide->sel)
        delete_sel(ide);
    int l = llen(ide, ide->cy);
    int x = ide->cx < l ? ide->cx : l;
    /* indentation of the current line */
    int ind = 0;
    const char *s = lptr(ide, ide->cy);
    while (ind < l && s[ind] == ' ')
        ind++;
    if (ind > x)
        ind = x;
    char rest[MAXLINE + 1];
    int rn = 0;
    for (int i = 0; i < ind; i++)
        rest[rn++] = ' ';
    int skip = x;
    while (skip < l && s[skip] == ' ' && x == 0 && 0)
        skip++;
    memcpy(rest + rn, s + x, l - x);
    rn += l - x;
    int oldy = ide->cy;
    set_line(ide, ide->cy, s, x);
    insert_line(ide, ide->cy + 1, rest, rn);
    ide->modified = 1;
    ide->prog_stale = 1;
    ide->line_dirty = 1;
    /* the finished line gets checked */
    ide->cy++;
    ide->cx = ind;
    ide->line_dirty = 0;
    check_line(ide, oldy);
    if (!ide->dlg) {
        ide->cy = oldy + 1;
        ide->cx = ind;
    }
}

static void backspace(Ide *ide)
{
    if (ide->sel) {
        delete_sel(ide);
        return;
    }
    if (ide->cx > 0) {
        int l = llen(ide, ide->cy);
        if (ide->cx > l) {
            ide->cx--;
            return;
        }
        char buf[MAXLINE + 1];
        memcpy(buf, lptr(ide, ide->cy), l);
        memmove(buf + ide->cx - 1, buf + ide->cx, l - ide->cx);
        set_line(ide, ide->cy, buf, l - 1);
        ide->cx--;
        touch(ide);
    } else if (ide->cy > 0) {
        int pl = llen(ide, ide->cy - 1), l = llen(ide, ide->cy);
        char buf[2 * MAXLINE + 1];
        memcpy(buf, lptr(ide, ide->cy - 1), pl);
        memcpy(buf + pl, lptr(ide, ide->cy), l);
        set_line(ide, ide->cy - 1, buf, pl + l);
        delete_line(ide, ide->cy);
        ide->cy--;
        ide->cx = pl;
        touch(ide);
    }
}

static void delete_key(Ide *ide)
{
    if (ide->sel) {
        delete_sel(ide);
        return;
    }
    int l = llen(ide, ide->cy);
    if (ide->cx < l) {
        char buf[MAXLINE + 1];
        memcpy(buf, lptr(ide, ide->cy), l);
        memmove(buf + ide->cx, buf + ide->cx + 1, l - ide->cx - 1);
        set_line(ide, ide->cy, buf, l - 1);
        touch(ide);
    } else if (ide->cy + 1 < ide->nlines) {
        int nl = llen(ide, ide->cy + 1);
        char buf[2 * MAXLINE + 2];
        memcpy(buf, lptr(ide, ide->cy), l);
        int n = l;
        while (n < ide->cx)
            buf[n++] = ' ';
        memcpy(buf + n, lptr(ide, ide->cy + 1), nl);
        set_line(ide, ide->cy, buf, n + nl);
        delete_line(ide, ide->cy + 1);
        touch(ide);
    }
}

static int is_wordch(int c) { return qb_isalnum(c) || c == '$' || c == '%' || c == '&' || c == '!' || c == '#' || c == '.'; }

static void word_left(Ide *ide, int mods)
{
    int x = ide->cx, y = ide->cy;
    const char *s = lptr(ide, y);
    int l = llen(ide, y);
    if (x > l)
        x = l;
    if (x == 0 && y > 0) {
        y--;
        x = llen(ide, y);
        s = lptr(ide, y);
    }
    while (x > 0 && !is_wordch((unsigned char)s[x - 1]))
        x--;
    while (x > 0 && is_wordch((unsigned char)s[x - 1]))
        x--;
    move_to(ide, x, y, mods);
}

static void word_right(Ide *ide, int mods)
{
    int x = ide->cx, y = ide->cy;
    const char *s = lptr(ide, y);
    int l = llen(ide, y);
    if (x >= l) {
        if (y + 1 < ide->nlines) {
            y++;
            x = 0;
            s = lptr(ide, y);
            l = llen(ide, y);
            while (x < l && !is_wordch((unsigned char)s[x]))
                x++;
        }
        move_to(ide, x, y, mods);
        return;
    }
    while (x < l && is_wordch((unsigned char)s[x]))
        x++;
    while (x < l && !is_wordch((unsigned char)s[x]))
        x++;
    move_to(ide, x, y, mods);
}

static void clip_copy(Ide *ide)
{
    if (!ide->sel)
        return;
    int n;
    char *t = sel_text(ide, &n);
    plat_clipboard_set(t, n);
    qb_free(t);
}

static void clip_paste(Ide *ide)
{
    char *t = plat_clipboard_get();
    if (!t)
        return;
    insert_text(ide, t, (int)strlen(t));
    qb_free(t);
}

/* ------------------------------------------------------------ search */
static int match_at(Ide *ide, const char *s, int l, int x)
{
    int fl = (int)strlen(ide->find);
    if (x + fl > l)
        return 0;
    return qb_strnieq(s + x, ide->find, fl);
}

static int find_next(Ide *ide, int from_x, int from_y)
{
    int fl = (int)strlen(ide->find);
    if (!fl)
        return 0;
    for (int k = 0; k <= ide->nlines; k++) {
        int y = (from_y + k) % ide->nlines;
        const char *s = lptr(ide, y);
        int l = llen(ide, y);
        for (int x = k == 0 ? from_x : 0; x + fl <= l; x++) {
            if (match_at(ide, s, l, x)) {
                ide->sel = 1;
                ide->sy = y;
                ide->sx = x;
                ide->cy = y;
                ide->cx = x + fl;
                return 1;
            }
        }
    }
    return 0;
}

static void repeat_find(Ide *ide)
{
    if (!find_next(ide, ide->cx, ide->cy))
        msgbox(ide, "", "Match not found", "");
}

static void ask_change(Ide *ide)
{
    dlg_reset(ide, DLG_ASKCHANGE, " Change ");
    qb_strlcpy(ide->dlg_text[0], "Change this occurrence?", 80);
    ide->dlg_nlines = 1;
    ide->dlg_buttons[0] = "Change";
    ide->dlg_buttons[1] = "Skip";
    ide->dlg_buttons[2] = "Cancel";
    ide->dlg_nbuttons = 3;
}

/* ------------------------------------------------------------ running */
static void output_banner(Ide *ide, const char *msg)
{
    Screen *s = ide->scr;
    plat_screen_lock();
    int row = s->rows;
    int attr = s->mode == 0 ? 7 : s->ncolors - 1;
    if (s->mode == 13 || s->mode == 12 || s->mode == 9 || s->mode == 7 || s->mode == 8)
        attr = 15;
    for (int c = 1; c <= s->cols; c++)
        scr_put_cell(s, row, c, ' ', s->mode == 0 ? 7 : 0);
    int n = (int)strlen(msg);
    int start = (s->cols - n) / 2 + 1;
    if (start < 1)
        start = 1;
    for (int i = 0; i < n && start + i <= s->cols; i++)
        scr_put_cell(s, row, start + i, (unsigned char)msg[i], attr);
    plat_screen_unlock();
}

static void free_program(Ide *ide)
{
    if (ide->vm) {
        vm_free(ide->vm);
        ide->vm = 0;
    }
    if (ide->prog) {
        prog_free(ide->prog);
        ide->prog = 0;
    }
    ide->cur_stmt_line = -1;
}

static Prog *compile_doc(Ide *ide)
{
    int len;
    char *text = program_text(ide, &len);
    CompErr e;
    Prog *p = qb_compile(text, len, &e);
    qb_free(text);
    if (!p) {
        msgbox(ide, "", e.msg, "");
        if (e.line >= 0 && e.line < ide->nlines) {
            ide->cy = e.line;
            ide->cx = e.col;
            ide->sel = 0;
        }
        return 0;
    }
    return p;
}

static void start_program(Ide *ide, int step)
{
    if (ide->line_dirty) {
        ide->line_dirty = 0;
        check_line(ide, ide->cy);
        if (ide->dlg)
            return;
    }
    free_program(ide);
    Prog *p = compile_doc(ide);
    if (!p)
        return;
    ide->prog = p;
    plat_screen_lock();
    scr_set_mode(ide->scr, 0, 0, 0);
    scr_set_width(ide->scr, 80, 25);
    scr_cls(ide->scr, 0);
    ide->scr->cursor_on = 0;
    plat_screen_unlock();
    ide->vm = vm_new(p, ide->scr);
    ide->prog_stale = 0;
    grow_bp(ide);
    ide->vm->bp = qb_alloc(ide->nlines + 1);
    memcpy(ide->vm->bp, ide->bp, ide->nlines);
    ide->vm->nbp = ide->nlines;
    ide->vm->step = step;
    ide->vm->step_depth = 0;
    ide->state = IDE_RUNNING;
    ide->run_pending = 1;
    ide->cur_stmt_line = -1;
}

static void continue_program(Ide *ide, int step)
{
    if (!ide->vm || ide->prog_stale) {
        if (ide->vm && ide->prog_stale && ide->cur_stmt_line >= 0) {
            /* edited while paused: start over, like the classic prompt does */
        }
        start_program(ide, step);
        return;
    }
    memcpy(ide->vm->bp, ide->bp, ide->nlines < ide->vm->nbp ? ide->nlines : ide->vm->nbp);
    ide->vm->step = step;
    ide->vm->step_depth = ide->vm->csp;
    ide->state = IDE_RUNNING;
    ide->run_pending = 1;
    ide->cur_stmt_line = -1;
}

VM *ide_active_vm(Ide *ide) { return ide->immediate_run ? ide->ivm : ide->vm; }

void ide_run_done(Ide *ide, int status)
{
    ide->run_pending = 0;
    if (ide->immediate_run) {
        ide->immediate_run = 0;
        if (status == VM_ERROR) {
            ide->state = IDE_EDIT;
            msgbox(ide, "", ide->ivm->errmsg, "");
        } else {
            output_banner(ide, "Press any key to continue");
            ide->state = IDE_PRESSKEY;
        }
        return;
    }
    VM *vm = ide->vm;
    switch (status) {
    case VM_END:
        if (vm && vm->exit_system) {
            ide->state = IDE_EDIT;
            free_program(ide);
            break;
        }
        output_banner(ide, "Press any key to continue");
        ide->state = IDE_PRESSKEY;
        free_program(ide);
        break;
    case VM_ERROR: {
        ide->state = IDE_EDIT;
        int line = vm->errline;
        char msg[100];
        qb_strlcpy(msg, vm->errmsg[0] ? vm->errmsg : qb_errmsg(vm->errnum), sizeof msg);
        if (line >= 0 && line < ide->nlines) {
            ide->cy = line;
            ide->cx = 0;
            ide->sel = 1;
            ide->sy = line;
            ide->sx = 0;
            ide->cx = llen(ide, line);
            if (!ide->cx)
                ide->sel = 0;
        }
        free_program(ide);
        msgbox(ide, "", msg, "");
        break;
    }
    case VM_PAUSED: case VM_STOPPED: case VM_BREAK: default: {
        ide->state = IDE_EDIT;
        int line = vm->pause_line;
        if (status == VM_BREAK)
            line = vm_cur_line(vm);
        ide->cur_stmt_line = line;
        if (line >= 0 && line < ide->nlines) {
            ide->cy = line;
            ide->cx = 0;
            ide->sel = 0;
        }
        break;
    }
    }
    ide_update(ide);
}

static void run_immediate(Ide *ide)
{
    if (!ide->immlen)
        return;
    if (ide->ivm) {
        vm_free(ide->ivm);
        ide->ivm = 0;
    }
    if (ide->iprog) {
        prog_free(ide->iprog);
        ide->iprog = 0;
    }
    CompErr e;
    Prog *p = qb_compile(ide->imm, ide->immlen, &e);
    if (!p) {
        msgbox(ide, "", e.msg, "");
        return;
    }
    ide->iprog = p;
    ide->ivm = vm_new(p, ide->scr);
    ide->immediate_run = 1;
    ide->state = IDE_RUNNING;
    ide->run_pending = 1;
}

/* ------------------------------------------------------------ commands */
static int make_exe(Ide *ide, const char *out)
{
    Prog *p = compile_doc(ide);
    if (!p)
        return 0;
    char msg[160];
    int ok = plat_make_exe(p, ide->filename, out, msg, sizeof msg);
    prog_free(p);
    if (ok)
        msgbox(ide, " Make EXE ", "Created", msg);
    else
        msgbox(ide, " Make EXE ", "Could not create the executable", msg);
    return ok;
}

static void new_doc(Ide *ide)
{
    free_program(ide);
    clear_doc(ide);
    ide->filename[0] = 0;
}

static void do_after(Ide *ide, int after)
{
    switch (after) {
    case AFTER_NEW: new_doc(ide); break;
    case AFTER_OPEN: open_dialog(ide); break;
    case AFTER_EXIT: ide->state = IDE_QUIT; break;
    }
}

static void do_cmd(Ide *ide, int cmd)
{
    ide->menu = -1;
    ide->menubar_active = 0;
    switch (cmd) {
    case CMD_NEW:
        if (ide->modified)
            ask_save(ide, AFTER_NEW);
        else
            new_doc(ide);
        break;
    case CMD_OPEN:
        if (ide->modified)
            ask_save(ide, AFTER_OPEN);
        else
            open_dialog(ide);
        break;
    case CMD_SAVE:
        if (ide->filename[0])
            save_to(ide, ide->filename);
        else
            do_cmd(ide, CMD_SAVEAS);
        break;
    case CMD_SAVEAS:
        dlg_reset(ide, DLG_SAVEAS, " Save As ");
        ide->nfields = 1;
        set_field(ide, 0, " File Name: ", ide->filename);
        ide->dlg_buttons[0] = "OK";
        ide->dlg_buttons[1] = "Cancel";
        ide->dlg_nbuttons = 2;
        break;
    case CMD_MAKEEXE: {
        dlg_reset(ide, DLG_MAKEEXE, " Make EXE File ");
        ide->nfields = 1;
        char nm[64], out[128];
        base_name(ide->filename[0] ? ide->filename : "UNTITLED.BAS", nm, sizeof nm);
        for (char *p = nm; *p; p++)
            if (*p == '.')
                *p = 0;
        for (char *p = nm; *p; p++)
            *p = (char)qb_toupper((unsigned char)*p);
        qb_snprintf(out, sizeof out, "C:\\APPS\\%s.EXE", nm);
        set_field(ide, 0, " EXE File Name: ", out);
        ide->dlg_buttons[0] = "Make EXE";
        ide->dlg_buttons[1] = "Cancel";
        ide->dlg_nbuttons = 2;
        break;
    }
    case CMD_EXIT:
        if (ide->modified)
            ask_save(ide, AFTER_EXIT);
        else
            ide->state = IDE_QUIT;
        break;
    case CMD_CUT:
        clip_copy(ide);
        delete_sel(ide);
        break;
    case CMD_COPY: clip_copy(ide); break;
    case CMD_PASTE: clip_paste(ide); break;
    case CMD_CLEAR: delete_sel(ide); break;
    case CMD_SUBS: subs_dialog(ide); break;
    case CMD_OUTPUT: ide->state = IDE_OUTPUT; break;
    case CMD_FIND:
        dlg_reset(ide, DLG_FIND, " Find ");
        ide->nfields = 1;
        set_field(ide, 0, " Find What: ", ide->find);
        ide->dlg_buttons[0] = "OK";
        ide->dlg_buttons[1] = "Cancel";
        ide->dlg_nbuttons = 2;
        break;
    case CMD_REPEAT: repeat_find(ide); break;
    case CMD_CHANGE:
        dlg_reset(ide, DLG_CHANGE, " Change ");
        ide->nfields = 2;
        set_field(ide, 0, " Find What: ", ide->find);
        set_field(ide, 1, " Change To: ", ide->change);
        ide->dlg_buttons[0] = "Find and Verify";
        ide->dlg_buttons[1] = "Change All";
        ide->dlg_buttons[2] = "Cancel";
        ide->dlg_nbuttons = 3;
        break;
    case CMD_START: case CMD_RESTART: start_program(ide, 0); break;
    case CMD_CONTINUE: continue_program(ide, 0); break;
    case CMD_STEP:
        if (ide->vm && !ide->prog_stale)
            continue_program(ide, 1);
        else
            start_program(ide, 1);
        break;
    case CMD_PSTEP:
        if (ide->vm && !ide->prog_stale)
            continue_program(ide, 2);
        else
            start_program(ide, 1);
        break;
    case CMD_TOGGLEBP:
        grow_bp(ide);
        ide->bp[ide->cy] = !ide->bp[ide->cy];
        if (ide->vm && ide->vm->bp && ide->cy < ide->vm->nbp)
            ide->vm->bp[ide->cy] = ide->bp[ide->cy];
        break;
    case CMD_CLEARBP:
        memset(ide->bp, 0, ide->capbp);
        if (ide->vm && ide->vm->bp)
            memset(ide->vm->bp, 0, ide->vm->nbp);
        break;
    case CMD_DISPLAY: display_dialog(ide); break;
    case CMD_ABOUT: about_dialog(ide); break;
    case CMD_KEYS:
        dlg_reset(ide, DLG_MSG, " Keyboard ");
        qb_strlcpy(ide->dlg_text[0], "F5 Run/Continue  Shift+F5 Restart  F8 Step", 80);
        qb_strlcpy(ide->dlg_text[1], "F9 Breakpoint  F4 Output screen  F2 SUBs", 80);
        qb_strlcpy(ide->dlg_text[2], "Shift+Arrows select  Shift+Del Cut  Ctrl+Ins Copy", 80);
        qb_strlcpy(ide->dlg_text[3], "Shift+Ins Paste  F3 Repeat find  Alt or F10 Menus", 80);
        ide->dlg_nlines = 4;
        ide->dlg_buttons[0] = "OK";
        ide->dlg_nbuttons = 1;
        break;
    }
}

/* ------------------------------------------------------------ dialog keys */
static void dialog_ok(Ide *ide, int button)
{
    int kind = ide->dlg;
    char f0[128], f1[128];
    qb_strlcpy(f0, ide->field[0], sizeof f0);
    qb_strlcpy(f1, ide->field[1], sizeof f1);
    /* trim */
    for (int k = (int)strlen(f0); k > 0 && f0[k - 1] == ' '; k--)
        f0[k - 1] = 0;
    switch (kind) {
    case DLG_MSG: {
        int after = ide->dlg_after;
        ide->dlg = 0;
        if (ide->dlg_nbuttons == 3 && after) {
            if (button == 0) {
                if (!ide->filename[0]) {
                    do_cmd(ide, CMD_SAVEAS);
                    ide->quit_after_save = after;
                    return;
                }
                if (save_to(ide, ide->filename))
                    do_after(ide, after);
            } else if (button == 1)
                do_after(ide, after);
        }
        return;
    }
    case DLG_ABOUT:
        ide->dlg = 0;
        return;
    case DLG_ASKCHANGE:
        ide->dlg = 0;
        if (button == 2) {
            ide->sel = 0;
            return;
        }
        if (button == 0) {
            delete_sel(ide);
            insert_text(ide, ide->change, (int)strlen(ide->change));
        }
        if (find_next(ide, ide->cx, ide->cy))
            ask_change(ide);
        return;
    }
    if (button == ide->dlg_nbuttons - 1) {
        ide->dlg = 0;
        return;
    }
    switch (kind) {
    case DLG_SAVEAS:
        if (!f0[0])
            return;
        add_ext(f0, sizeof f0);
        ide->dlg = 0;
        if (save_to(ide, f0) && ide->quit_after_save) {
            int a = ide->quit_after_save;
            ide->quit_after_save = 0;
            do_after(ide, a);
        }
        return;
    case DLG_MAKEEXE:
        ide->dlg = 0;
        make_exe(ide, f0);
        return;
    case DLG_FIND:
        qb_strlcpy(ide->find, f0, sizeof ide->find);
        ide->dlg = 0;
        repeat_find(ide);
        return;
    case DLG_CHANGE:
        qb_strlcpy(ide->find, f0, sizeof ide->find);
        qb_strlcpy(ide->change, f1, sizeof ide->change);
        ide->dlg = 0;
        if (button == 1) {
            int n = 0;
            ide->cx = 0;
            ide->cy = 0;
            while (n < 10000 && find_next(ide, ide->cx, ide->cy)) {
                if (n && ide->cy == 0 && 0)
                    break;
                delete_sel(ide);
                insert_text(ide, ide->change, (int)strlen(ide->change));
                n++;
                if (!ide->find[0] || qb_strnieq(ide->change, ide->find, (int)strlen(ide->find)))
                    ide->cx += 0;
                if (n >= ide->nlines * 64)
                    break;
            }
            char t[40];
            qb_snprintf(t, sizeof t, "%d change%s made", n, n == 1 ? "" : "s");
            msgbox(ide, " Change ", t, "");
        } else if (find_next(ide, ide->cx, ide->cy))
            ask_change(ide);
        else
            msgbox(ide, "", "Match not found", "");
        return;
    case DLG_OPEN: {
        if (ide->ffocus == ide->nfields && ide->nlist) {
            /* choose from the list */
            const char *e = ide->list[ide->listsel];
            if (ide->list_line[ide->listsel]) {
                char d[80];
                qb_strlcpy(d, e, sizeof d);
                int l = (int)strlen(d);
                if (l && d[l - 1] == '\\')
                    d[l - 1] = 0;
                plat_chdir(d);
                fill_open_list(ide);
                return;
            }
            qb_strlcpy(f0, e, sizeof f0);
        }
        if (!f0[0])
            return;
        int wild = 0;
        for (char *p = f0; *p; p++)
            if (*p == '*' || *p == '?')
                wild = 1;
        if (wild) {
            fill_open_list(ide);
            return;
        }
        ide->dlg = 0;
        free_program(ide);
        if (!ide_load(ide, f0))
            msgbox(ide, "", "File not found", f0);
        return;
    }
    case DLG_SUBS:
        ide->dlg = 0;
        if (ide->nlist) {
            ide->cy = ide->list_line[ide->listsel];
            ide->cx = 0;
            ide->top = ide->cy;
        }
        return;
    case DLG_DISPLAY:
        ide->dlg = 0;
        set_scheme(ide, ide->listsel);
        return;
    }
    ide->dlg = 0;
}

static int dlg_has_list(Ide *ide) { return ide->dlg == DLG_OPEN || ide->dlg == DLG_SUBS || ide->dlg == DLG_DISPLAY; }

static void dialog_key(Ide *ide, int key, int mods)
{
    int nfocus = ide->nfields + dlg_has_list(ide) + 1;  /* fields, list, buttons */
    int infield = ide->ffocus < ide->nfields;
    int inlist = dlg_has_list(ide) && ide->ffocus == ide->nfields;
    if (key == 27) {
        ide->dlg = 0;
        ide->quit_after_save = 0;
        return;
    }
    if (key == 9) {
        if (mods & IM_SHIFT)
            ide->ffocus = (ide->ffocus + nfocus - 1) % nfocus;
        else
            ide->ffocus = (ide->ffocus + 1) % nfocus;
        return;
    }
    if (key == 13) {
        dialog_ok(ide, (infield || inlist) ? 0 : ide->dlg_button);
        return;
    }
    if (!infield && !inlist) {
        if (key == KEY_EXT(75) || key == KEY_EXT(72))
            ide->dlg_button = (ide->dlg_button + ide->dlg_nbuttons - 1) % ide->dlg_nbuttons;
        else if (key == KEY_EXT(77) || key == KEY_EXT(80))
            ide->dlg_button = (ide->dlg_button + 1) % ide->dlg_nbuttons;
        else if (key > 32 && key < 127) {
            for (int i = 0; i < ide->dlg_nbuttons; i++)
                if (qb_toupper(ide->dlg_buttons[i][0]) == qb_toupper(key)) {
                    dialog_ok(ide, i);
                    return;
                }
        }
        return;
    }
    if (inlist) {
        int vis = 8;
        if (key == KEY_EXT(72) && ide->listsel > 0)
            ide->listsel--;
        else if (key == KEY_EXT(80) && ide->listsel + 1 < ide->nlist)
            ide->listsel++;
        else if (key == KEY_EXT(73))
            ide->listsel = ide->listsel > vis ? ide->listsel - vis : 0;
        else if (key == KEY_EXT(81))
            ide->listsel = ide->listsel + vis < ide->nlist ? ide->listsel + vis : ide->nlist - 1;
        int r0, c0, r1, c1;
        dlg_rect(ide, &r0, &c0, &r1, &c1);
        int lr0 = ide->nfields ? r0 + 4 : r0 + 1;
        int lh = r1 - 3 - lr0 - 1;
        if (ide->listsel < ide->listtop)
            ide->listtop = ide->listsel;
        if (ide->listsel >= ide->listtop + lh)
            ide->listtop = ide->listsel - lh + 1;
        if (ide->dlg == DLG_OPEN && ide->nlist && !ide->list_line[ide->listsel])
            set_field(ide, 0, ide->flabel[0], ide->list[ide->listsel]);
        return;
    }
    int k = ide->ffocus;
    char *f = ide->field[k];
    if (key == 8) {
        if (ide->fcur[k] > 0) {
            memmove(f + ide->fcur[k] - 1, f + ide->fcur[k], ide->flen[k] - ide->fcur[k] + 1);
            ide->fcur[k]--;
            ide->flen[k]--;
        }
    } else if (key == KEY_EXT(83)) {
        if (ide->fcur[k] < ide->flen[k]) {
            memmove(f + ide->fcur[k], f + ide->fcur[k] + 1, ide->flen[k] - ide->fcur[k]);
            ide->flen[k]--;
        }
    } else if (key == KEY_EXT(75)) {
        if (ide->fcur[k] > 0)
            ide->fcur[k]--;
    } else if (key == KEY_EXT(77)) {
        if (ide->fcur[k] < ide->flen[k])
            ide->fcur[k]++;
    } else if (key == KEY_EXT(71))
        ide->fcur[k] = 0;
    else if (key == KEY_EXT(79))
        ide->fcur[k] = ide->flen[k];
    else if (key == KEY_EXT(80) && dlg_has_list(ide))
        ide->ffocus = ide->nfields;
    else if (key >= 32 && key < 256 && ide->flen[k] < 126) {
        memmove(f + ide->fcur[k] + 1, f + ide->fcur[k], ide->flen[k] - ide->fcur[k] + 1);
        f[ide->fcur[k]] = (char)key;
        ide->fcur[k]++;
        ide->flen[k]++;
    }
}

/* ------------------------------------------------------------ menus */
static void open_menu(Ide *ide, int m)
{
    ide->menu = m;
    ide->mitem = 0;
    ide->menubar_active = 0;
}

static void menu_key(Ide *ide, int key)
{
    int m = ide->menu;
    if (key == 27) {
        ide->menu = -1;
        return;
    }
    if (key == KEY_EXT(75)) {
        open_menu(ide, (m + NMENUS - 1) % NMENUS);
        return;
    }
    if (key == KEY_EXT(77)) {
        open_menu(ide, (m + 1) % NMENUS);
        return;
    }
    int n = menus[m].n;
    if (key == KEY_EXT(72)) {
        do
            ide->mitem = (ide->mitem + n - 1) % n;
        while (menus[m].items[ide->mitem].label[0] == '-');
        return;
    }
    if (key == KEY_EXT(80)) {
        do
            ide->mitem = (ide->mitem + 1) % n;
        while (menus[m].items[ide->mitem].label[0] == '-');
        return;
    }
    if (key == 13) {
        do_cmd(ide, menus[m].items[ide->mitem].cmd);
        return;
    }
    if (key > 32 && key < 127) {
        for (int i = 0; i < n; i++) {
            const MenuItem *it = &menus[m].items[i];
            if (it->label[0] != '-' && qb_toupper((unsigned char)it->label[it->hot]) == qb_toupper(key)) {
                do_cmd(ide, it->cmd);
                return;
            }
        }
    }
}

static int alt_letter(int key)
{
    /* Alt+letter arrives as the extended scan code of the letter */
    static const char *rows[3] = { "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
    static const int base[3] = { 16, 30, 44 };
    if (key < 0x100)
        return 0;
    int sc = key & 0xFF;
    for (int r = 0; r < 3; r++) {
        int l = (int)strlen(rows[r]);
        if (sc >= base[r] && sc < base[r] + l)
            return rows[r][sc - base[r]];
    }
    return 0;
}

/* ------------------------------------------------------------ keys */
static void immediate_key(Ide *ide, int key, int mods)
{
    if (key == 13) {
        run_immediate(ide);
        return;
    }
    if (key == 8) {
        if (ide->immcx > 0) {
            memmove(ide->imm + ide->immcx - 1, ide->imm + ide->immcx, ide->immlen - ide->immcx);
            ide->immcx--;
            ide->immlen--;
        }
        return;
    }
    if (key == KEY_EXT(75)) {
        if (ide->immcx > 0)
            ide->immcx--;
        return;
    }
    if (key == KEY_EXT(77)) {
        if (ide->immcx < ide->immlen)
            ide->immcx++;
        return;
    }
    if (key == KEY_EXT(71)) {
        ide->immcx = 0;
        return;
    }
    if (key == KEY_EXT(79)) {
        ide->immcx = ide->immlen;
        return;
    }
    if (key == 27) {
        ide->immlen = ide->immcx = 0;
        return;
    }
    if (key >= 32 && key < 256 && ide->immlen < 250) {
        memmove(ide->imm + ide->immcx + 1, ide->imm + ide->immcx, ide->immlen - ide->immcx);
        ide->imm[ide->immcx++] = (char)key;
        ide->immlen++;
    }
}

void ide_key(Ide *ide, int key, int mods)
{
    if (ide->state == IDE_PRESSKEY || ide->state == IDE_OUTPUT) {
        ide->state = IDE_EDIT;
        ide_update(ide);
        return;
    }
    if (ide->state != IDE_EDIT)
        return;
    ide->alt_hint = 0;
    if (ide->dlg) {
        dialog_key(ide, key, mods);
        ide_update(ide);
        return;
    }
    if (ide->menu >= 0) {
        menu_key(ide, key);
        ide_update(ide);
        return;
    }
    if (ide->menubar_active) {
        if (key == 27 || key == IDE_KEY_ALT)
            ide->menubar_active = 0;
        else if (key == KEY_EXT(75))
            ide->mitem = (ide->mitem + NMENUS - 1) % NMENUS;
        else if (key == KEY_EXT(77))
            ide->mitem = (ide->mitem + 1) % NMENUS;
        else if (key == 13 || key == KEY_EXT(80))
            open_menu(ide, ide->mitem);
        else if (key > 32 && key < 127) {
            for (int i = 0; i < NMENUS; i++)
                if (qb_toupper(menus[i].name[0]) == qb_toupper(key))
                    open_menu(ide, i);
        }
        ide_update(ide);
        return;
    }
    if (key == IDE_KEY_ALT || key == KEY_EXT(68)) {
        ide->menubar_active = 1;
        ide->mitem = 0;
        ide_update(ide);
        return;
    }
    int al = alt_letter(key);
    if (al) {
        for (int i = 0; i < NMENUS; i++)
            if (menus[i].name[0] == al)
                open_menu(ide, i);
        ide_update(ide);
        return;
    }
    /* function keys and shortcuts common to both windows */
    int shift = mods & IM_SHIFT, ctrl = mods & IM_CTRL;
    switch (key) {
    case KEY_EXT(63): /* F5 */
        do_cmd(ide, shift ? CMD_RESTART : (ide->vm && ide->cur_stmt_line >= 0 && !ide->prog_stale) ? CMD_CONTINUE : CMD_START);
        ide_update(ide);
        return;
    case KEY_EXT(88): /* Shift+F5 */
        do_cmd(ide, CMD_RESTART);
        ide_update(ide);
        return;
    case KEY_EXT(66): do_cmd(ide, CMD_STEP); ide_update(ide); return;          /* F8 */
    case KEY_EXT(67): do_cmd(ide, CMD_TOGGLEBP); ide_update(ide); return;      /* F9 */
    case KEY_EXT(62): do_cmd(ide, CMD_OUTPUT); return;                         /* F4 */
    case KEY_EXT(60): do_cmd(ide, CMD_SUBS); ide_update(ide); return;          /* F2 */
    case KEY_EXT(61): do_cmd(ide, CMD_REPEAT); ide_update(ide); return;        /* F3 */
    case KEY_EXT(64): /* F6: switch windows */
        ide->focus = !ide->focus;
        ide_update(ide);
        return;
    case KEY_EXT(59): do_cmd(ide, CMD_KEYS); ide_update(ide); return;          /* F1 */
    case KEY_EXT(84): do_cmd(ide, CMD_KEYS); ide_update(ide); return;          /* Shift+F1 */
    case 19: /* Ctrl+S */
        do_cmd(ide, CMD_SAVE);
        ide_update(ide);
        return;
    }
    if (ide->focus == 1) {
        immediate_key(ide, key, mods);
        ide_update(ide);
        return;
    }
    int l = llen(ide, ide->cy);
    switch (key) {
    case KEY_EXT(72): move_to(ide, ide->cx, ide->cy - 1, mods); break;
    case KEY_EXT(80):
        if (ide->cy + 1 < ide->nlines)
            move_to(ide, ide->cx, ide->cy + 1, mods);
        break;
    case KEY_EXT(75):
        if (ide->cx > 0)
            move_to(ide, ide->cx - 1, ide->cy, mods);
        break;
    case KEY_EXT(77): move_to(ide, ide->cx + 1, ide->cy, mods); break;
    case KEY_EXT(71): { /* Home: first non-blank, then column 0 */
        int ind = 0;
        const char *s = lptr(ide, ide->cy);
        while (ind < l && s[ind] == ' ')
            ind++;
        move_to(ide, ide->cx == ind ? 0 : ind, ide->cy, mods);
        break;
    }
    case KEY_EXT(79): move_to(ide, l, ide->cy, mods); break;
    case KEY_EXT(73): move_to(ide, ide->cx, ide->cy - EDIT_ROWS + 1, mods); ide->top -= EDIT_ROWS - 1; if (ide->top < 0) ide->top = 0; break;
    case KEY_EXT(81): move_to(ide, ide->cx, ide->cy + EDIT_ROWS - 1, mods); ide->top += EDIT_ROWS - 1; break;
    case KEY_EXT(119): move_to(ide, 0, 0, mods); break;                        /* Ctrl+Home */
    case KEY_EXT(117): move_to(ide, llen(ide, ide->nlines - 1), ide->nlines - 1, mods); break; /* Ctrl+End */
    case KEY_EXT(115): word_left(ide, mods); break;                            /* Ctrl+Left */
    case KEY_EXT(116): word_right(ide, mods); break;                           /* Ctrl+Right */
    case KEY_EXT(82): /* Insert */
        if (shift)
            clip_paste(ide);
        else if (ctrl)
            clip_copy(ide);
        else
            ide->overwrite = !ide->overwrite;
        break;
    case KEY_EXT(146): clip_copy(ide); break;                                  /* Ctrl+Ins */
    case KEY_EXT(83): /* Delete */
        if (shift) {
            clip_copy(ide);
            delete_sel(ide);
        } else
            delete_key(ide);
        break;
    case 8: backspace(ide); break;
    case 13: enter_key(ide); break;
    case 9: { /* Tab: indent to the next stop */
        if (ide->sel) {
            ide->sel = 0;
        }
        int n = 8 - (ide->cx % 8);
        for (int i = 0; i < n; i++)
            type_char(ide, ' ');
        break;
    }
    case 25: /* Ctrl+Y: delete line */
        clip_copy(ide);
        delete_line(ide, ide->cy);
        ide->cx = 0;
        ide->sel = 0;
        touch(ide);
        ide->line_dirty = 0;
        break;
    case 3: clip_copy(ide); break;                                             /* Ctrl+C */
    case 24: clip_copy(ide); delete_sel(ide); break;                           /* Ctrl+X */
    case 22: clip_paste(ide); break;                                           /* Ctrl+V */
    case 1: /* Ctrl+A: select all */
        ide->sel = 1;
        ide->sx = 0;
        ide->sy = 0;
        ide->cy = ide->nlines - 1;
        ide->cx = llen(ide, ide->cy);
        break;
    case 27:
        ide->sel = 0;
        break;
    default:
        if (key >= 32 && key < 256)
            type_char(ide, key);
        break;
    }
    ide_update(ide);
}

/* ------------------------------------------------------------ mouse */
static int button_hit(Ide *ide, int row, int col, int brow, int c0, int c1)
{
    if (row != brow)
        return -1;
    int total = 0;
    for (int i = 0; i < ide->dlg_nbuttons; i++)
        total += (int)strlen(ide->dlg_buttons[i]) + 6;
    int c = c0 + ((c1 - c0 + 1) - total + 2) / 2;
    for (int i = 0; i < ide->dlg_nbuttons; i++) {
        int l = (int)strlen(ide->dlg_buttons[i]);
        if (col >= c && col <= c + l + 3)
            return i;
        c += l + 6;
    }
    return -1;
}

void ide_mouse(Ide *ide, int col, int row, int ev)
{
    if (ide->state == IDE_PRESSKEY || ide->state == IDE_OUTPUT) {
        if (ev == MOUSE_DOWN) {
            ide->state = IDE_EDIT;
            ide_update(ide);
        }
        return;
    }
    if (ide->state != IDE_EDIT)
        return;
    if (ev == MOUSE_WHEEL_UP || ev == MOUSE_WHEEL_DOWN) {
        int d = ev == MOUSE_WHEEL_UP ? -3 : 3;
        ide->top += d;
        if (ide->top > ide->nlines - 1)
            ide->top = ide->nlines - 1;
        if (ide->top < 0)
            ide->top = 0;
        if (ide->cy < ide->top)
            ide->cy = ide->top;
        if (ide->cy >= ide->top + EDIT_ROWS)
            ide->cy = ide->top + EDIT_ROWS - 1;
        clamp_cursor(ide);
        ide_update(ide);
        return;
    }
    if (ide->dlg) {
        if (ev != MOUSE_DOWN && ev != MOUSE_DBLCLK)
            return;
        int r0, c0, r1, c1;
        dlg_rect(ide, &r0, &c0, &r1, &c1);
        int b = button_hit(ide, row, col, r1 - 1, c0, c1);
        if (b >= 0) {
            ide->ffocus = ide->nfields + dlg_has_list(ide);
            dialog_ok(ide, b);
        } else if (dlg_has_list(ide)) {
            int lr0 = ide->nfields ? r0 + 4 : r0 + 1;
            int k = ide->listtop + row - lr0 - 1;
            if (row > lr0 && row < r1 - 3 && k >= 0 && k < ide->nlist) {
                ide->listsel = k;
                ide->ffocus = ide->nfields;
                if (ide->dlg == DLG_OPEN && !ide->list_line[k])
                    set_field(ide, 0, ide->flabel[0], ide->list[k]);
                if (ev == MOUSE_DBLCLK)
                    dialog_ok(ide, 0);
            } else if (ide->nfields && row == r0 + 2)
                ide->ffocus = 0;
        } else {
            for (int k = 0; k < ide->nfields; k++)
                if (row == r0 + 2 + 3 * k)
                    ide->ffocus = k;
        }
        ide_update(ide);
        return;
    }
    if (ev == MOUSE_DOWN && row == ROW_MENU) {
        for (int i = 0; i < NMENUS; i++) {
            int c = menus[i].col, l = (int)strlen(menus[i].name);
            if (col >= c - 1 && col <= c + l) {
                if (ide->menu == i)
                    ide->menu = -1;
                else
                    open_menu(ide, i);
                ide_update(ide);
                return;
            }
        }
        ide->menu = -1;
        ide_update(ide);
        return;
    }
    if (ide->menu >= 0) {
        int m = ide->menu, c0 = menu_left(m), w = menu_width(m);
        int i = row - 2;
        if (col > c0 && col < c0 + w && i >= 0 && i < menus[m].n) {
            if (menus[m].items[i].label[0] != '-') {
                ide->mitem = i;
                if (ev == MOUSE_UP || ev == MOUSE_DOWN)
                    do_cmd(ide, menus[m].items[i].cmd);
            }
        } else if (ev == MOUSE_DOWN)
            ide->menu = -1;
        ide_update(ide);
        return;
    }
    ide->menubar_active = 0;
    if (ev == MOUSE_DOWN && col == IDE_COLS - 1 && row >= ROW_EDIT0 && row <= ROW_EDIT1) {
        if (row == ROW_EDIT0)
            move_to(ide, ide->cx, ide->cy - 1, 0);
        else if (row == ROW_EDIT1)
            move_to(ide, ide->cx, ide->cy + 1, 0);
        else
            move_to(ide, ide->cx, (row - ROW_EDIT0 - 1) * (ide->nlines - 1) / (EDIT_ROWS - 3), 0);
        ide_update(ide);
        return;
    }
    if (ev == MOUSE_DOWN && row == ROW_HSCROLL) {
        if (col <= 1 && ide->left > 0)
            ide->left--;
        else if (col >= IDE_COLS - 2)
            ide->left++;
        if (ide->cx < ide->left)
            ide->cx = ide->left;
        if (ide->cx >= ide->left + EDIT_COLS)
            ide->cx = ide->left + EDIT_COLS - 1;
        ide_update(ide);
        return;
    }
    if (row >= ROW_EDIT0 && row <= ROW_EDIT1 && col >= EDIT_COL0 && col < EDIT_COL0 + EDIT_COLS) {
        int y = ide->top + row - ROW_EDIT0, x = ide->left + col - EDIT_COL0;
        if (y >= ide->nlines)
            y = ide->nlines - 1;
        if (ev == MOUSE_DOWN) {
            ide->focus = 0;
            move_to(ide, x, y, 0);
            ide->drag = 1;
            ide->sx = ide->cx;
            ide->sy = ide->cy;
        } else if (ev == MOUSE_MOVE && ide->drag) {
            int ax = ide->sx, ay = ide->sy;
            ide->sel = 0;
            ide->cx = ax;
            ide->cy = ay;
            move_to(ide, x, y, IM_SHIFT);
        } else if (ev == MOUSE_UP)
            ide->drag = 0;
        else if (ev == MOUSE_DBLCLK)
            word_left(ide, 0), word_right(ide, IM_SHIFT);
        ide_update(ide);
        return;
    }
    if (ev == MOUSE_UP)
        ide->drag = 0;
    if (ev == MOUSE_DOWN && row >= ROW_IMMTITLE && row < ROW_STATUS) {
        ide->focus = 1;
        ide_update(ide);
    }
}
