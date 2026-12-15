/* The Infinity BASIC development environment: a text-mode editor with menus,
 * dialogs, an immediate window and a debugger, drawn into an 80x25 cell grid.
 * Portable: the front-end feeds keys and mouse events and blits the cells. */
#ifndef IDE_H
#define IDE_H
#include "qb.h"

#define IDE_COLS 80
#define IDE_ROWS 25

/* modifier flags passed with keys */
#define IM_SHIFT 1
#define IM_CTRL 2
#define IM_ALT 4
/* pseudo key: Alt pressed and released on its own (activates the menu bar) */
#define IDE_KEY_ALT 0x1000

enum { IDE_EDIT = 0, IDE_RUNNING, IDE_PRESSKEY, IDE_OUTPUT, IDE_QUIT };
enum { MOUSE_DOWN = 0, MOUSE_UP, MOUSE_MOVE, MOUSE_WHEEL_UP, MOUSE_WHEEL_DOWN, MOUSE_DBLCLK };

struct Ide {
    uint8_t chars[IDE_COLS * IDE_ROWS], attrs[IDE_COLS * IDE_ROWS];
    int cur_row, cur_col, cur_visible, cur_big;
    /* document */
    char **lines;
    int nlines, caplines;
    char filename[260];
    int modified;
    int cx, cy, top, left, want_cx;
    int sel, sx, sy;                /* selection anchor when sel != 0 */
    int line_dirty;                 /* the cursor line was edited */
    int overwrite;
    uint8_t *bp;                    /* breakpoints per line */
    int capbp;
    /* immediate window */
    char imm[256];
    int immlen, immcx, focus;       /* focus: 0 editor, 1 immediate */
    /* menus and dialogs */
    int menu, mitem, menubar_active, alt_hint;
    int dlg;                        /* active dialog kind */
    char dlg_title[64];
    char dlg_text[6][80];
    int dlg_nlines;
    char field[2][128];
    int flen[2], fcur[2], ffocus, nfields;
    char flabel[2][40];
    int dlg_button, dlg_nbuttons;
    const char *dlg_buttons[4];
    int dlg_after;                  /* action after a message box */
    /* list box (open dialog, SUBs) */
    char (*list)[64];
    int nlist, listsel, listtop, listdirs;
    int *list_line;
    /* search */
    char find[128], change[128];
    int find_case;
    /* running */
    int state;
    int run_pending;                /* the front-end must call vm_run */
    Prog *prog;
    VM *vm;
    Screen *scr;
    int prog_stale;                 /* text changed after compiling */
    int cur_stmt_line;              /* paused at this line (-1 none) */
    int immediate_run;
    Prog *iprog;
    VM *ivm;
    /* colours */
    int c_text, c_back, c_menu, c_menuback, c_hot, c_status, c_statusback;
    int scheme;
    int mouse_down, drag;
    int quit_after_save;
    int exe_count;
};
typedef struct Ide Ide;

Ide *ide_new(Screen *progscreen);
void ide_free(Ide *ide);
int ide_load(Ide *ide, const char *path);
int ide_set_text(Ide *ide, const char *text, int len);
char *ide_get_text(Ide *ide, int *len);
void ide_key(Ide *ide, int key, int mods);
void ide_mouse(Ide *ide, int col, int row, int event);
void ide_update(Ide *ide);                    /* redraw the cell grid */
int ide_shows_program(Ide *ide);              /* front-end shows the program screen */
void ide_run_done(Ide *ide, int status);      /* vm_run returned */
VM *ide_active_vm(Ide *ide);                  /* the VM to run when run_pending */
void ide_render(Ide *ide, uint32_t *out, int *w, int *h, int blink);
const char *ide_title(Ide *ide);

#endif
