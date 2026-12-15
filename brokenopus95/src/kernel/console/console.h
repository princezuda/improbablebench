/* Kernel consoles and anonymous pipes: internal interface shared by
 * console.c and pipe.c. */
#ifndef INF_CONSOLE_H
#define INF_CONSOLE_H

#include "kernel.h"
#include "proc.h"
#include "infsys.h"

/* Win32 console modes and key state (the kernel speaks them directly) */
#define CM_PROCESSED_INPUT  0x0001
#define CM_LINE_INPUT       0x0002
#define CM_ECHO_INPUT       0x0004
#define CM_WINDOW_INPUT     0x0008
#define CM_MOUSE_INPUT      0x0010
#define CM_INSERT_MODE      0x0020
#define CM_QUICK_EDIT       0x0040
#define CM_EXTENDED_FLAGS   0x0080
#define CM_PROCESSED_OUTPUT 0x0001
#define CM_WRAP_AT_EOL      0x0002

#define KS_RIGHT_ALT  0x0001
#define KS_LEFT_ALT   0x0002
#define KS_RIGHT_CTRL 0x0004
#define KS_LEFT_CTRL  0x0008
#define KS_SHIFT      0x0010
#define KS_NUMLOCK    0x0020
#define KS_SCROLLLOCK 0x0040
#define KS_CAPSLOCK   0x0080
#define KS_ENHANCED   0x0100
#define KS_CTRL (KS_LEFT_CTRL | KS_RIGHT_CTRL)
#define KS_ALT  (KS_LEFT_ALT | KS_RIGHT_ALT)

#define CTRL_C_EVENT        0
#define CTRL_BREAK_EVENT    1
#define CTRL_CLOSE_EVENT    2
#define STATUS_CONTROL_C_EXIT 0xC000013Au
#define ERROR_OPERATION_ABORTED 995

#define CON_DEF_COLS   80
#define CON_DEF_ROWS   300
#define CON_WIN_COLS   80
#define CON_WIN_ROWS   25
#define CON_MAX_DIM    2000         /* either side of a buffer */
#define CON_MAX_CELLS  (256 * 1024)
#define CON_INQ        512          /* input events queued */
#define CON_HIST       50           /* command history lines */
#define CON_LINE_MAX   1024         /* longest cooked input line */
#define CON_MIRROR     512          /* headless log line */

struct console;

struct conbuf {
    struct console *con;
    int refs;                       /* primary/active use + handle objects */
    u16 cols, rows;
    u16 cx, cy;
    u16 attr;
    u8 cursor_size;
    u8 cursor_visible;
    u32 mode;                       /* output mode */
    s16 wl, wt;                     /* window origin in the buffer */
    u16 wc, wr;                     /* window size in cells */
    u16 *cells;                     /* ch | attr << 8 */
};

struct console {
    u32 id;
    struct list link;
    int refs;                       /* processes + host + handle objects */
    int nprocs;
    struct kmutex_simple lock;
    struct conbuf *primary, *active;
    /* input */
    struct inf_conevent q[CON_INQ];
    volatile u32 qhead, qcount;
    u32 in_mode;
    bool insert;
    struct kobj *in_event;          /* manual reset: signalled while input is queued */
    struct waitq rd_wq;             /* readers: input arrived or a read was aborted */
    volatile u32 abort_gen;         /* bumped by Ctrl+C / Ctrl+Break */
    char *pend;                     /* rest of a cooked line not yet taken */
    u32 pend_len, pend_pos;
    char *hist[CON_HIST];
    int nhist;
    /* host */
    u32 host_pid;
    u32 host_hwnd;
    struct kobj *change_event;      /* auto reset, the host waits on it */
    struct waitq change_wq;         /* CON_WAIT_CHANGE */
    volatile u32 seq;
    u32 bell;
    bool headless;
    bool dead;                      /* every process has left */
    char title[128];
    /* headless mirror of the output stream */
    char mirror[CON_MIRROR];
    int mirror_len, mirror_pos;
    bool mirror_cr;
};

/* what a real KO_CONSOLE handle names */
enum { CONH_INPUT = 0, CONH_OUTPUT = 1 };
struct conhandle {
    struct console *con;
    struct conbuf *buf;             /* output handles */
    int kind;
};

/* per-process attachment (process->console points at one) */
struct conproc {
    struct console *con;
    u32 dispatcher;                 /* kernel32 ctrl dispatcher, 0 = terminate on Ctrl+C */
    bool ignore_c;
    u32 group;                      /* process group id */
};

int vm_write_remote(struct process *p, u32 va, const void *src, u32 n);
int vm_read_remote(struct process *p, u32 va, void *dst, u32 n);

/* console.c */
void console_process_created(struct process *p, u32 flags);    /* from pe_create_process */
void console_process_exit(struct process *p);                   /* from proc_destroy */
u32 sys_console(u32 n, u32 *a);
u32 console_file_io(u32 n, u32 *a, struct kobj *o);    /* SYS_FILE_READ/WRITE/TYPE on a KO_CONSOLE */
u32 console_pseudo_io(u32 n, u32 *a);                  /* the same on a pseudo handle */

/* pipe.c */
u32 sys_pipe(u32 n, u32 *a);

#endif
