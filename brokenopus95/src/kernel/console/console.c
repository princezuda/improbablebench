/*
 * Consoles.
 *
 * A console is shared by every process attached to it. It owns one or more
 * screen buffers (the primary one plus any made by CreateConsoleScreenBuffer),
 * one input queue, the cooked-mode line editor state (pending line, history,
 * insert mode) and a title. Output is "processed" here (BS, TAB, CR, LF, BEL,
 * wrapping and scrolling), input is cooked here (echo, editing keys, history),
 * and Ctrl+C / Ctrl+Break are turned into control events: the kernel starts a
 * thread in every attached process at the ctrl dispatcher kernel32 registered
 * (which runs the handlers in order), or terminates a process that has none.
 *
 * Drawing is somebody else's job. When CONHOST.EXE and USER32.DLL are
 * installed, creating a console starts "CONHOST.EXE <id>", which attaches as
 * the host, feeds keys in with CON_HOST_KEY and repaints from
 * CON_HOST_SNAPSHOT whenever its change event fires. Without a host the
 * console is headless: every output line is mirrored to the APP log channel
 * (and so to the serial port) as "con<id>| text".
 */
#include "console.h"
#include "fs.h"
#include "display.h"

#define VK_CANCEL  0x03
#define VK_BACK    0x08
#define VK_TAB     0x09
#define VK_RETURN  0x0D
#define VK_PAUSE   0x13
#define VK_ESCAPE  0x1B
#define VK_PRIOR   0x21
#define VK_NEXT    0x22
#define VK_END     0x23
#define VK_HOME    0x24
#define VK_LEFT    0x25
#define VK_UP      0x26
#define VK_RIGHT   0x27
#define VK_DOWN    0x28
#define VK_INSERT  0x2D
#define VK_DELETE  0x2E
#define VK_F1      0x70
#define VK_F3      0x72
#define VK_F6      0x75
#define VK_F7      0x76
#define VK_F8      0x77

#define E(x) ((u32)-(x))
#define E_INVAL_PTR E(998)              /* ERROR_NOACCESS */

#define DETACHED_PROCESS          0x00000008u
#define CREATE_NEW_CONSOLE        0x00000010u
#define CREATE_NEW_PROCESS_GROUP  0x00000200u
#define INF_CREATE_HEADLESS       0x80000000u   /* kernel only: new console never gets a host */
#define INF_CREATE_HOST           0x40000000u   /* kernel only: this process is a console host */

static struct list consoles = LIST_INIT(consoles);
static struct kmutex_simple con_glock;
static u32 next_con_id = 1;

static bool dying(void) { return current->terminate || (current->proc && current->proc->killed); }

/* ------------------------------------------------------------------ lifetime */
static void con_ref(struct console *c)
{
    kmutex_lock(&con_glock);
    c->refs++;
    kmutex_unlock(&con_glock);
}

static void buf_free(struct conbuf *b)
{
    if (!b)
        return;
    vfree(b->cells);
    kfree(b);
}

static void con_put(struct console *c)
{
    kmutex_lock(&con_glock);
    int r = --c->refs;
    if (r == 0)
        list_del(&c->link);
    kmutex_unlock(&con_glock);
    if (r)
        return;
    klog(LOG_APP, "console %u freed", c->id);
    if (c->active != c->primary && c->active && c->active->refs <= 0)
        buf_free(c->active);
    buf_free(c->primary);
    for (int i = 0; i < c->nhist; i++)
        kfree(c->hist[i]);
    kfree(c->pend);
    kobj_unref(c->in_event);
    kobj_unref(c->change_event);
    kfree(c);
}

static struct console *con_by_id(u32 id)
{
    struct list *it;
    struct console *found = NULL;
    kmutex_lock(&con_glock);
    list_for_each(it, &consoles) {
        struct console *c = container_of(it, struct console, link);
        if (c->id == id) {
            c->refs++;
            found = c;
            break;
        }
    }
    kmutex_unlock(&con_glock);
    return found;
}

static struct conproc *cp_of(struct process *p) { return p ? (struct conproc *)p->console : NULL; }

/* something the host should redraw changed */
static void con_changed(struct console *c)
{
    c->seq++;
    event_set(c->change_event);
    waitq_wake_all(&c->change_wq);
}

/* ------------------------------------------------------------------ screen buffers */
static struct conbuf *buf_new(struct console *c, u16 cols, u16 rows, u16 attr)
{
    struct conbuf *b = kzalloc(sizeof *b);
    if (!b)
        return NULL;
    b->cells = vmalloc((u32)cols * rows * 2);
    if (!b->cells) {
        kfree(b);
        return NULL;
    }
    b->con = c;
    b->cols = cols;
    b->rows = rows;
    b->attr = attr;
    b->cursor_size = 25;
    b->cursor_visible = 1;
    b->mode = CM_PROCESSED_OUTPUT | CM_WRAP_AT_EOL;
    b->wc = MIN(cols, CON_WIN_COLS);
    b->wr = MIN(rows, CON_WIN_ROWS);
    for (u32 i = 0; i < (u32)cols * rows; i++)
        b->cells[i] = ' ' | (attr << 8);
    return b;
}

static inline u16 *cellp(struct conbuf *b, int x, int y) { return &b->cells[y * b->cols + x]; }

static void buf_clear_row(struct conbuf *b, int y)
{
    u16 v = ' ' | (b->attr << 8);
    for (int x = 0; x < b->cols; x++)
        *cellp(b, x, y) = v;
}

static void buf_scroll_up(struct conbuf *b)
{
    memmove(b->cells, b->cells + b->cols, (u32)(b->rows - 1) * b->cols * 2);
    buf_clear_row(b, b->rows - 1);
}

/* keep the cursor inside the window, as output does */
static void buf_follow(struct conbuf *b)
{
    if (b->cy < b->wt)
        b->wt = b->cy;
    else if (b->cy >= b->wt + b->wr)
        b->wt = b->cy - b->wr + 1;
    if (b->cx < b->wl)
        b->wl = b->cx;
    else if (b->cx >= b->wl + b->wc)
        b->wl = b->cx - b->wc + 1;
}

static void buf_newline(struct conbuf *b)
{
    b->cx = 0;
    if (b->cy + 1 >= b->rows)
        buf_scroll_up(b);
    else
        b->cy++;
}

static void buf_putc(struct conbuf *b, u8 ch)
{
    *cellp(b, b->cx, b->cy) = ch | (b->attr << 8);
    if (++b->cx >= b->cols) {
        if (b->mode & CM_WRAP_AT_EOL)
            buf_newline(b);
        else
            b->cx = b->cols - 1;
    }
}

static void buf_write(struct conbuf *b, const u8 *s, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        u8 ch = s[i];
        if (!(b->mode & CM_PROCESSED_OUTPUT)) {
            buf_putc(b, ch);
            continue;
        }
        switch (ch) {
        case '\b':
            if (b->cx > 0)
                b->cx--;
            break;
        case '\t': {
            int k = 8 - (b->cx & 7);
            u16 y0 = b->cy;
            while (k-- > 0 && b->cy == y0)
                buf_putc(b, ' ');
            break;
        }
        case '\r':
            b->cx = 0;
            break;
        case '\n':
            buf_newline(b);
            break;
        case 7:
            b->con->bell++;
            break;
        default:
            buf_putc(b, ch);
            break;
        }
    }
    buf_follow(b);
}

/* ------------------------------------------------------------------ headless mirror */
static void mirror_flush(struct console *c)
{
    c->mirror[c->mirror_len] = 0;
    klog(LOG_APP, "con%u| %s", c->id, c->mirror);
    c->mirror_len = c->mirror_pos = 0;
    c->mirror_cr = false;
}

static void mirror_put(struct console *c, char ch)
{
    if (c->mirror_pos >= CON_MIRROR - 1)
        mirror_flush(c);
    c->mirror[c->mirror_pos++] = ch;
    if (c->mirror_pos > c->mirror_len)
        c->mirror_len = c->mirror_pos;
}

static void mirror_feed(struct console *c, const u8 *s, u32 n, bool processed)
{
    for (u32 i = 0; i < n; i++) {
        u8 ch = s[i];
        if (c->mirror_cr) {
            c->mirror_cr = false;
            if (ch != '\n')
                c->mirror_pos = 0;     /* a lone CR returns to the start of the line */
        }
        if (!processed) {
            mirror_put(c, ch < 32 ? '.' : (char)ch);
            continue;
        }
        switch (ch) {
        case '\r':
            c->mirror_cr = true;
            break;
        case '\n':
            mirror_flush(c);
            break;
        case '\b':
            if (c->mirror_pos)
                c->mirror_pos--;
            break;
        case '\t':
            do
                mirror_put(c, ' ');
            while (c->mirror_pos & 7);
            break;
        case 7:
        case 0:
            break;
        default:
            mirror_put(c, ch < 32 ? '.' : (char)ch);
            break;
        }
    }
}

/* ------------------------------------------------------------------ input queue */
static bool q_push(struct console *c, const struct inf_conevent *e)
{
    if (c->qcount >= CON_INQ)
        return false;
    c->q[(c->qhead + c->qcount) % CON_INQ] = *e;
    barrier();
    c->qcount++;
    event_set(c->in_event);
    waitq_wake_all(&c->rd_wq);
    return true;
}

static void q_pop(struct console *c)
{
    c->qhead = (c->qhead + 1) % CON_INQ;
    c->qcount--;
    if (!c->qcount)
        event_reset(c->in_event);
}

static void q_flush(struct console *c)
{
    c->qhead = c->qcount = 0;
    event_reset(c->in_event);
}

/* wait for input, an abort, or the deadline. -1 when the thread must die */
static int con_wait_input(struct console *c, u32 gen, u64 deadline)
{
    u32 slice = 250;
    if (deadline) {
        if (ticks >= deadline)
            return 1;
        slice = MIN((u32)(deadline - ticks), slice);
    }
    u32 f = irq_save();
    if (!c->qcount && c->abort_gen == gen && !dying())
        waitq_wait(&c->rd_wq, slice);
    irq_restore(f);
    return dying() ? -1 : 0;
}

/* ------------------------------------------------------------------ handles */
struct conref {
    struct console *con;
    struct conbuf *buf;
    int kind;
};

static void conh_destroy(struct kobj *o)
{
    struct conhandle *h = o->data;
    struct console *c = h->con;
    if (h->buf) {
        kmutex_lock(&c->lock);
        struct conbuf *b = h->buf;
        if (b != c->primary && --b->refs <= 0) {
            if (c->active == b) {
                c->active = c->primary;
                con_changed(c);
            }
            buf_free(b);
        }
        kmutex_unlock(&c->lock);
    }
    con_put(c);
}

static u32 conh_new(struct process *p, struct console *c, struct conbuf *b, int kind)
{
    struct kobj *o = kobj_new(KO_CONSOLE, sizeof(struct conhandle));
    if (!o)
        return 0;
    struct conhandle *h = o->data;
    h->con = c;
    h->buf = b;
    h->kind = kind;
    o->destroy = conh_destroy;
    o->signaled = 1;
    con_ref(c);
    if (b) {
        kmutex_lock(&c->lock);
        b->refs++;
        kmutex_unlock(&c->lock);
    }
    u32 hv = handle_alloc(p, o, 0xC0000000u);
    if (!hv)
        kobj_unref(o);
    return hv;
}

/* resolve a pseudo or real console handle; takes a console reference */
static int con_resolve(u32 h, struct conref *r)
{
    struct process *p = current->proc;
    if (INF_CON_PSEUDO(h)) {
        struct conproc *cp = cp_of(p);
        if (!cp)
            return -ERROR_INVALID_HANDLE;
        r->con = cp->con;
        r->kind = h == INF_CON_IN ? CONH_INPUT : CONH_OUTPUT;
        r->buf = r->kind == CONH_OUTPUT ? r->con->primary : NULL;
        con_ref(r->con);
        return 0;
    }
    struct kobj *o = handle_get(p, h, KO_CONSOLE);
    if (!o)
        return -ERROR_INVALID_HANDLE;
    struct conhandle *ch = o->data;
    r->con = ch->con;
    r->buf = ch->buf;
    r->kind = ch->kind;
    con_ref(r->con);
    kobj_unref(o);
    return 0;
}

static int con_resolve_out(u32 h, struct conref *r)
{
    int e = con_resolve(h, r);
    if (e < 0)
        return e;
    if (r->kind != CONH_OUTPUT || !r->buf) {
        con_put(r->con);
        return -ERROR_INVALID_HANDLE;
    }
    return 0;
}

static int con_resolve_in(u32 h, struct conref *r)
{
    int e = con_resolve(h, r);
    if (e < 0)
        return e;
    if (r->kind != CONH_INPUT) {
        con_put(r->con);
        return -ERROR_INVALID_HANDLE;
    }
    return 0;
}

/* ------------------------------------------------------------------ output */
static u32 con_do_write(struct conref *r, u32 ubuf, u32 n)
{
    struct console *c = r->con;
    u8 tmp[512];
    u32 done = 0;
    while (done < n) {
        u32 k = MIN(n - done, (u32)sizeof tmp);
        if (copy_from_user(tmp, ubuf + done, k) < 0)
            return done ? done : E_INVAL_PTR;
        kmutex_lock(&c->lock);
        buf_write(r->buf, tmp, k);
        if (c->headless)
            mirror_feed(c, tmp, k, (r->buf->mode & CM_PROCESSED_OUTPUT) != 0);
        con_changed(c);
        kmutex_unlock(&c->lock);
        done += k;
    }
    return done;
}

/* ------------------------------------------------------------------ cooked input */
struct led {
    struct console *c;
    struct conbuf *b;
    char buf[CON_LINE_MAX];
    int len, pos;
    int sx, sy;                     /* where the edited text starts in the buffer */
    bool echo;
    int hidx;                       /* history position while browsing */
};

static void led_xy(struct led *L, int i, int *x, int *y)
{
    int lin = L->sx + i;
    *x = lin % L->b->cols;
    *y = L->sy + lin / L->b->cols;
}

/* scrolling the buffer moves the start of the edit up a row */
static int led_row(struct led *L, int y)
{
    while (y >= L->b->rows) {
        buf_scroll_up(L->b);
        L->sy--;
        y--;
    }
    return y;
}

static void led_cursor(struct led *L)
{
    if (!L->echo)
        return;
    int x, y;
    led_xy(L, L->pos, &x, &y);
    y = led_row(L, y);
    L->b->cx = x;
    L->b->cy = y;
    buf_follow(L->b);
}

/* redraw from character `from` to the end, blanking up to `oldlen` */
static void led_draw(struct led *L, int from, int oldlen)
{
    if (!L->echo)
        return;
    int end = MAX(L->len, oldlen);
    for (int i = from; i < end; i++) {
        int x, y;
        led_xy(L, i, &x, &y);
        y = led_row(L, y);
        if (y < 0)
            continue;
        *cellp(L->b, x, y) = (u8)(i < L->len ? L->buf[i] : ' ') | (L->b->attr << 8);
    }
    led_cursor(L);
}

static void led_set(struct led *L, const char *s)
{
    int old = L->len;
    int n = strlen(s);
    if (n > CON_LINE_MAX - 3)
        n = CON_LINE_MAX - 3;
    memcpy(L->buf, s, n);
    L->len = L->pos = n;
    led_draw(L, 0, old);
}

static void led_insert(struct led *L, char ch)
{
    if (L->c->insert || L->pos == L->len) {
        if (L->len >= CON_LINE_MAX - 3)
            return;
        memmove(L->buf + L->pos + 1, L->buf + L->pos, L->len - L->pos);
        L->buf[L->pos] = ch;
        L->len++;
    } else {
        L->buf[L->pos] = ch;
    }
    L->pos++;
    led_draw(L, L->pos - 1, L->len);
}

static void led_delete(struct led *L, int at, int count)
{
    if (at < 0 || at >= L->len || count <= 0)
        return;
    if (at + count > L->len)
        count = L->len - at;
    int old = L->len;
    memmove(L->buf + at, L->buf + at + count, L->len - at - count);
    L->len -= count;
    if (L->pos > at)
        L->pos = MAX(at, L->pos - count);
    led_draw(L, at, old);
}

static const char *hist_last(struct console *c) { return c->nhist ? c->hist[c->nhist - 1] : NULL; }

static void hist_add(struct console *c, const char *s, int n)
{
    if (n <= 0)
        return;
    if (c->nhist && (int)strlen(c->hist[c->nhist - 1]) == n && !memcmp(c->hist[c->nhist - 1], s, n))
        return;
    if (c->nhist == CON_HIST) {
        kfree(c->hist[0]);
        memmove(c->hist, c->hist + 1, (CON_HIST - 1) * sizeof c->hist[0]);
        c->nhist--;
    }
    char *h = kmalloc(n + 1);
    if (!h)
        return;
    memcpy(h, s, n);
    h[n] = 0;
    c->hist[c->nhist++] = h;
}

/* F7, text only: list the history under the line, then start the line again */
static void led_list_history(struct led *L)
{
    if (!L->echo || !L->c->nhist)
        return;
    struct conbuf *b = L->b;
    /* the prompt is whatever sits before the edit on its first row */
    char prompt[CON_LINE_MAX];
    int pl = 0;
    if (L->sy >= 0)
        for (int x = 0; x < L->sx && pl < (int)sizeof prompt - 1; x++)
            prompt[pl++] = (char)(*cellp(b, x, L->sy) & 0xFF);
    L->pos = L->len;
    led_cursor(L);
    buf_newline(b);
    for (int i = 0; i < L->c->nhist; i++) {
        char line[16];
        snprintf(line, sizeof line, "%2d: ", i + 1);
        buf_write(b, (const u8 *)line, strlen(line));
        buf_write(b, (const u8 *)L->c->hist[i], strlen(L->c->hist[i]));
        buf_newline(b);
    }
    buf_write(b, (const u8 *)prompt, pl);
    L->sx = b->cx;
    L->sy = b->cy;
    led_draw(L, 0, L->len);
}

static void word_left(struct led *L)
{
    int p = L->pos;
    while (p > 0 && L->buf[p - 1] == ' ')
        p--;
    while (p > 0 && L->buf[p - 1] != ' ')
        p--;
    L->pos = p;
}

static void word_right(struct led *L)
{
    int p = L->pos;
    while (p < L->len && L->buf[p] != ' ')
        p++;
    while (p < L->len && L->buf[p] == ' ')
        p++;
    L->pos = p;
}

/* one key press; returns true on Enter */
static bool led_key(struct led *L, const struct inf_conevent *e)
{
    struct console *c = L->c;
    bool ctrl = (e->ctrl & KS_CTRL) != 0;
    u8 ch = (u8)e->ch;
    const char *last = hist_last(c);
    switch (e->vk) {
    case VK_RETURN:
        return true;
    case VK_BACK:
        if (L->pos > 0)
            led_delete(L, L->pos - 1, 1);
        return false;
    case VK_DELETE:
        led_delete(L, L->pos, 1);
        return false;
    case VK_LEFT:
        if (ctrl)
            word_left(L);
        else if (L->pos > 0)
            L->pos--;
        led_cursor(L);
        return false;
    case VK_RIGHT:
        if (ctrl)
            word_right(L);
        else if (L->pos < L->len)
            L->pos++;
        else if (last && L->pos < (int)strlen(last))
            led_insert(L, last[L->pos]);    /* like F1 at the end of the line */
        led_cursor(L);
        return false;
    case VK_HOME:
        if (ctrl)
            led_delete(L, 0, L->pos);
        L->pos = 0;
        led_cursor(L);
        return false;
    case VK_END:
        if (ctrl)
            led_delete(L, L->pos, L->len - L->pos);
        L->pos = L->len;
        led_cursor(L);
        return false;
    case VK_ESCAPE:
        led_set(L, "");
        return false;
    case VK_INSERT:
        c->insert = !c->insert;
        return false;
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT:
        if (!c->nhist)
            return false;
        if (e->vk == VK_UP)
            L->hidx = L->hidx > 0 ? L->hidx - 1 : 0;
        else if (e->vk == VK_DOWN)
            L->hidx = L->hidx < c->nhist - 1 ? L->hidx + 1 : c->nhist - 1;
        else if (e->vk == VK_PRIOR)
            L->hidx = 0;
        else
            L->hidx = c->nhist - 1;
        led_set(L, c->hist[L->hidx]);
        return false;
    case VK_F1:
        if (last && L->pos < (int)strlen(last))
            led_insert(L, last[L->pos]);
        return false;
    case VK_F3:
        if (last)
            for (int i = L->len; i < (int)strlen(last) && L->len < CON_LINE_MAX - 3; i++) {
                L->pos = L->len;
                led_insert(L, last[i]);
            }
        return false;
    case VK_F6:
        led_insert(L, 0x1A);
        return false;
    case VK_F7:
        led_list_history(L);
        return false;
    case VK_F8:
        /* the next older line that starts with what is before the cursor */
        for (int k = 1; k <= c->nhist; k++) {
            int i = (L->hidx - k + c->nhist * 2) % c->nhist;
            if (!strncmp(c->hist[i], L->buf, L->pos)) {
                int keep = L->pos;
                L->hidx = i;
                led_set(L, c->hist[i]);
                L->pos = MIN(keep, L->len);
                led_cursor(L);
                break;
            }
        }
        return false;
    default:
        break;
    }
    if (ch == '\r' || ch == '\n')
        return true;
    if (ch == 8) {
        if (L->pos > 0)
            led_delete(L, L->pos - 1, 1);
        return false;
    }
    if (ch == 27) {
        led_set(L, "");
        return false;
    }
    if (ch == '\t')
        ch = ' ';
    if (ch)
        led_insert(L, (char)ch);
    return false;
}

/* take bytes of the finished line; the caller holds the lock */
static u32 take_pending(struct console *c, u8 *out, u32 n)
{
    u32 k = MIN(n, c->pend_len - c->pend_pos);
    memcpy(out, c->pend + c->pend_pos, k);
    c->pend_pos += k;
    if (c->pend_pos >= c->pend_len) {
        kfree(c->pend);
        c->pend = NULL;
        c->pend_len = c->pend_pos = 0;
    }
    return k;
}

static void conbuf_release(struct console *c, struct conbuf *b)
{
    if (b != c->primary && --b->refs <= 0 && c->active != b)
        buf_free(b);
}

static u32 cooked_read(struct conref *r, u32 ubuf, u32 n)
{
    struct console *c = r->con;
    u8 out[256];
    n = MIN(n, (u32)sizeof out);
    kmutex_lock(&c->lock);
    if (c->pend) {
        u32 k = take_pending(c, out, n);
        kmutex_unlock(&c->lock);
        return copy_to_user(ubuf, out, k) < 0 ? E_INVAL_PTR : k;
    }
    struct led *L = kzalloc(sizeof *L);
    if (!L) {
        kmutex_unlock(&c->lock);
        return E(ERROR_NOT_ENOUGH_MEMORY);
    }
    L->c = c;
    L->b = c->active;
    L->b->refs++;
    L->sx = L->b->cx;
    L->sy = L->b->cy;
    L->echo = (c->in_mode & CM_ECHO_INPUT) != 0;
    L->hidx = c->nhist;
    u8 saved_size = L->b->cursor_size;
    u32 gen = c->abort_gen;
    u32 result = 0;
    bool done = false;
    while (!done) {
        if (c->abort_gen != gen) {
            /* Ctrl+C or Ctrl+Break: the line is thrown away */
            if (L->echo) {
                L->pos = L->len;
                led_cursor(L);
                buf_write(L->b, (const u8 *)"^C\r\n", 4);
                if (c->headless) {
                    mirror_feed(c, (const u8 *)L->buf, L->len, false);
                    mirror_feed(c, (const u8 *)"^C\r\n", 4, true);
                }
            }
            con_changed(c);
            result = E(ERROR_OPERATION_ABORTED);
            break;
        }
        if (!c->qcount) {
            kmutex_unlock(&c->lock);
            int w = con_wait_input(c, gen, 0);
            kmutex_lock(&c->lock);
            if (w < 0) {
                result = E(ERROR_OPERATION_ABORTED);
                break;
            }
            continue;
        }
        struct inf_conevent e = c->q[c->qhead];
        q_pop(c);
        if (e.type != CONEV_KEY || !e.down)
            continue;
        int rep = e.repeat ? e.repeat : 1;
        for (int k = 0; k < rep && !done; k++)
            done = led_key(L, &e);
        u8 big = saved_size < 50 ? 50 : 100;
        L->b->cursor_size = c->insert ? saved_size : big;
        con_changed(c);
    }
    L->b->cursor_size = saved_size;
    if (done) {
        L->pos = L->len;
        led_cursor(L);
        if (L->echo) {
            buf_newline(L->b);
            buf_follow(L->b);
            if (c->headless) {
                mirror_feed(c, (const u8 *)L->buf, L->len, false);
                mirror_feed(c, (const u8 *)"\r\n", 2, true);
            }
        }
        hist_add(c, L->buf, L->len);
        c->pend = kmalloc(L->len + 2);
        if (c->pend) {
            memcpy(c->pend, L->buf, L->len);
            c->pend[L->len] = '\r';
            c->pend[L->len + 1] = '\n';
            c->pend_len = L->len + 2;
            c->pend_pos = 0;
            result = take_pending(c, out, n);
        }
        con_changed(c);
    }
    conbuf_release(c, L->b);
    kmutex_unlock(&c->lock);
    kfree(L);
    if (!SYSCALL_ERR(result) && copy_to_user(ubuf, out, result) < 0)
        return E_INVAL_PTR;
    return result;
}

static u32 raw_read(struct conref *r, u32 ubuf, u32 n)
{
    struct console *c = r->con;
    u8 out[256];
    n = MIN(n, (u32)sizeof out);
    for (;;) {
        u32 k = 0;
        kmutex_lock(&c->lock);
        if (c->pend)
            k = take_pending(c, out, n);
        while (k < n && c->qcount) {
            struct inf_conevent *e = &c->q[c->qhead];
            if (e->type == CONEV_KEY && e->down && e->ch) {
                int rep = e->repeat ? e->repeat : 1;
                while (rep > 0 && k < n) {
                    out[k++] = (u8)e->ch;
                    rep--;
                }
                if (rep > 0) {
                    e->repeat = rep;    /* the rest stays queued */
                    break;
                }
            }
            q_pop(c);
        }
        u32 gen = c->abort_gen;
        kmutex_unlock(&c->lock);
        if (k)
            return copy_to_user(ubuf, out, k) < 0 ? E_INVAL_PTR : k;
        if (con_wait_input(c, gen, 0) < 0)
            return E(ERROR_OPERATION_ABORTED);
    }
}

static u32 con_do_read(struct conref *r, u32 ubuf, u32 n)
{
    if (!n)
        return 0;
    if (r->con->in_mode & CM_LINE_INPUT)
        return cooked_read(r, ubuf, n);
    return raw_read(r, ubuf, n);
}

/* ------------------------------------------------------------------ control events */
/* Ctrl+C / Ctrl+Break / close: every attached process (in the group) gets a
 * thread at its kernel32 dispatcher, or is ended if it registered none */
static void con_ctrl_deliver(struct console *c, u32 ev, u32 group)
{
    u32 pids[64];
    int n = 0;
    u32 f = irq_save();
    struct list *it;
    list_for_each(it, &all_processes) {
        struct process *p = container_of(it, struct process, all_link);
        struct conproc *cp = cp_of(p);
        if (!cp || cp->con != c || p->killed || p->exiting || n >= 64)
            continue;
        if (group && cp->group != group)
            continue;
        pids[n++] = p->pid;
    }
    irq_restore(f);
    bool self = false;
    for (int i = 0; i < n; i++) {
        sched_preempt_disable();
        struct process *p = proc_by_pid(pids[i]);
        struct conproc *cp = p ? cp_of(p) : NULL;
        if (!p || !cp || p->killed || p->exiting) {
            sched_preempt_enable();
            continue;
        }
        if (ev == CTRL_C_EVENT && cp->ignore_c) {
            sched_preempt_enable();
            continue;
        }
        u32 disp = cp->dispatcher;
        sched_preempt_enable();
        if (disp && p->thread_start) {
            u32 args[2] = { disp, ev };
            struct thread *t = win32_thread_create(p, p->thread_start, args, 2, 64 * 1024, false);
            if (t) {
                klog(LOG_APP, "console %u: control event %u to %s (%u)", c->id, ev, p->name, p->pid);
                continue;
            }
        }
        if (p == current->proc) {
            self = true;
            continue;
        }
        klog(LOG_APP, "console %u: control event %u ends %s (%u)", c->id, ev, p->name, p->pid);
        proc_terminate(p, STATUS_CONTROL_C_EXIT);
    }
    if (self) {
        klog(LOG_APP, "console %u: control event %u ends %s (%u)", c->id, ev, current->proc->name,
             current->proc->pid);
        proc_terminate(current->proc, STATUS_CONTROL_C_EXIT);
    }
}

/* a reader in the middle of a cooked line gives up */
static void con_abort_reads(struct console *c)
{
    kmutex_lock(&c->lock);
    c->abort_gen++;
    kfree(c->pend);
    c->pend = NULL;
    c->pend_len = c->pend_pos = 0;
    kmutex_unlock(&c->lock);
    waitq_wake_all(&c->rd_wq);
}

static void close_watchdog(void *arg)
{
    /* CTRL_CLOSE_EVENT: whoever is still attached after 5 s is ended */
    struct console *c = arg;
    thread_sleep(5000);
    u32 f = irq_save();
    struct list *it;
    u32 pids[64];
    int n = 0;
    list_for_each(it, &all_processes) {
        struct process *p = container_of(it, struct process, all_link);
        struct conproc *cp = cp_of(p);
        if (cp && cp->con == c && !p->killed && n < 64)
            pids[n++] = p->pid;
    }
    irq_restore(f);
    for (int i = 0; i < n; i++) {
        struct process *p = proc_pin_pid(pids[i]);
        if (p) {
            klog(LOG_APP, "console %u closed: ending %s (%u)", c->id, p->name, p->pid);
            proc_terminate(p, STATUS_CONTROL_C_EXIT);
            proc_unpin(p);
        }
    }
    con_put(c);
    thread_exit(0);
}

/* ------------------------------------------------------------------ creation, attachment */
static bool host_available(void)
{
    struct vfs_stat st;
    return vfs_stat("C:\\INFINITY\\SYSTEM\\CONHOST.EXE", &st) == 0 &&
           vfs_stat("C:\\INFINITY\\SYSTEM\\USER32.DLL", &st) == 0;
}

static struct console *con_create(bool headless)
{
    struct console *c = kzalloc(sizeof *c);
    if (!c)
        return NULL;
    kmutex_init(&c->lock, "console");
    c->primary = buf_new(c, CON_DEF_COLS, CON_DEF_ROWS, 0x07);
    if (!c->primary) {
        kfree(c);
        return NULL;
    }
    c->active = c->primary;
    c->in_mode = CM_PROCESSED_INPUT | CM_LINE_INPUT | CM_ECHO_INPUT | CM_MOUSE_INPUT;
    c->insert = true;
    c->in_event = event_create(true, false);
    c->change_event = event_create(false, false);
    waitq_init(&c->rd_wq);
    waitq_init(&c->change_wq);
    c->headless = true;
    kmutex_lock(&con_glock);
    c->id = next_con_id++;
    c->refs = 1;                    /* the creator's; dropped once attached */
    list_add_tail(&consoles, &c->link);
    kmutex_unlock(&con_glock);
    if (!headless && host_available()) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "CONHOST.EXE %u", c->id);
        struct process *hp = NULL;
        u32 tid;
        int r = pe_create_process("C:\\INFINITY\\SYSTEM\\CONHOST.EXE", cmd, INF_CREATE_HOST, "C:\\INFINITY", NULL,
                                  0, 1, current->proc ? current->proc->pid : 0, &hp, &tid);
        if (r < 0)
            klog(LOG_APP, "console %u: cannot start CONHOST.EXE (error %d), running headless", c->id, -r);
        else
            c->headless = false;    /* the host attaches when it is up */
    }
    klog(LOG_APP, "console %u created%s", c->id, c->headless ? " (headless: output goes to this log)" : "");
    return c;
}

static void peb_set_console(struct process *p, u32 id)
{
    if (p->peb)
        vm_write_remote(p, INF_PEB_ADDR + offsetof(struct inf_peb, console), &id, 4);
}

static struct conproc *con_attach(struct process *p, struct console *c, struct conproc *parent, u32 flags)
{
    struct conproc *cp = kzalloc(sizeof *cp);
    if (!cp)
        return NULL;
    cp->con = c;
    con_ref(c);
    if (parent && parent->con == c && !(flags & CREATE_NEW_PROCESS_GROUP)) {
        cp->group = parent->group;
        cp->ignore_c = parent->ignore_c;
    } else {
        cp->group = p->pid;
        cp->ignore_c = (flags & CREATE_NEW_PROCESS_GROUP) != 0;
    }
    kmutex_lock(&c->lock);
    c->nprocs++;
    c->dead = false;
    if (c->nprocs == 1 && !c->title[0])
        strlcpy(c->title, p->path[0] ? p->path : p->name, sizeof c->title);
    con_changed(c);
    kmutex_unlock(&c->lock);
    p->console = (u32)cp;
    peb_set_console(p, c->id);
    return cp;
}

static void con_detach(struct process *p)
{
    struct conproc *cp = cp_of(p);
    if (!cp)
        return;
    p->console = 0;
    struct console *c = cp->con;
    kfree(cp);
    kmutex_lock(&c->lock);
    if (--c->nprocs <= 0) {
        c->nprocs = 0;
        c->dead = true;
        if (c->headless && c->mirror_len)
            mirror_flush(c);
    }
    con_changed(c);
    kmutex_unlock(&c->lock);
    con_put(c);
}

/* std handles for the next process a thread creates (STARTF_USESTDHANDLES) */
struct pending_std {
    u32 tid;
    u32 h[3];
};
static struct pending_std pending_std[16];

static bool take_pending_std(u32 tid, u32 out[3])
{
    bool found = false;
    u32 f = irq_save();
    for (int i = 0; i < 16; i++)
        if (pending_std[i].tid == tid) {
            memcpy(out, pending_std[i].h, 12);
            pending_std[i].tid = 0;
            found = true;
            break;
        }
    irq_restore(f);
    return found;
}

static int set_pending_std(u32 tid, const u32 *h)
{
    u32 f = irq_save();
    int slot = -1;
    for (int i = 0; i < 16; i++) {
        if (pending_std[i].tid == tid) {
            slot = i;
            break;
        }
        if (slot < 0 && (!pending_std[i].tid || !thread_by_tid(pending_std[i].tid)))
            slot = i;
    }
    if (h && slot >= 0) {
        pending_std[slot].tid = tid;
        memcpy(pending_std[slot].h, h, 12);
    } else if (!h && slot >= 0 && pending_std[slot].tid == tid) {
        pending_std[slot].tid = 0;
    }
    irq_restore(f);
    return (h && slot < 0) ? -ERROR_NOT_ENOUGH_MEMORY : 0;
}

/* called by pe_create_process once the new process has its PEB: decide its
 * console (share the parent's, a new one, or none) and its std handles */
void console_process_created(struct process *p, u32 flags)
{
    if (flags & INF_CREATE_HOST)
        return;
    struct process *creator = current->proc;
    if (creator == kernel_process || (creator && creator->type != PROC_WIN32))
        creator = NULL;
    struct conproc *pcp = cp_of(creator);
    u32 src[3] = { 0, 0, 0 };
    bool explicit_std = creator && take_pending_std(current->tid, src);
    bool console_app = p->subsystem == 3;
    struct console *c = NULL;
    bool shared = false;
    if (flags & DETACHED_PROCESS) {
        c = NULL;
    } else if (flags & CREATE_NEW_CONSOLE) {
        if (console_app)
            c = con_create((flags & INF_CREATE_HEADLESS) != 0);
    } else if (console_app) {
        if (pcp) {
            c = pcp->con;
            con_ref(c);
            shared = true;
        } else {
            c = con_create((flags & INF_CREATE_HEADLESS) != 0);
        }
    }
    if (c) {
        con_attach(p, c, pcp, flags);
        con_put(c);     /* the creation / lookup reference */
    }
    /* a child on its parent's console inherits the parent's (possibly redirected) std handles */
    if (!explicit_std && shared && creator)
        copy_from_user(src, INF_PEB_ADDR + offsetof(struct inf_peb, std_in), 12);
    u32 std[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++) {
        if (!src[i] || src[i] == 0xFFFFFFFFu || INF_CON_PSEUDO(src[i]))
            continue;
        std[i] = creator ? handle_dup(creator, src[i], p, 0xC0000000u, false) : 0;
    }
    memcpy(p->std_handles, std, sizeof std);
    if (p->peb && (std[0] | std[1] | std[2]))
        vm_write_remote(p, INF_PEB_ADDR + offsetof(struct inf_peb, std_in), std, 12);
}

/* called by proc_destroy */
void console_process_exit(struct process *p)
{
    con_detach(p);
    /* was it hosting a console? */
    struct console *hosted[8];
    int n = 0;
    kmutex_lock(&con_glock);
    struct list *it;
    list_for_each(it, &consoles) {
        struct console *c = container_of(it, struct console, link);
        if (c->host_pid == p->pid && n < 8)
            hosted[n++] = c;
    }
    kmutex_unlock(&con_glock);
    for (int i = 0; i < n; i++) {
        struct console *c = hosted[i];
        kmutex_lock(&c->lock);
        c->host_pid = 0;
        c->host_hwnd = 0;
        c->headless = true;
        kmutex_unlock(&c->lock);
        klog(LOG_APP, "console %u: host %u ended", c->id, p->pid);
        con_put(c);     /* the host reference */
    }
}

/* ------------------------------------------------------------------ helpers for the ops */
static void rect_clip(struct inf_conrect *r, int cols, int rows)
{
    if (r->left < 0) r->left = 0;
    if (r->top < 0) r->top = 0;
    if (r->right >= cols) r->right = cols - 1;
    if (r->bottom >= rows) r->bottom = rows - 1;
}

static bool in_rect(const struct inf_conrect *r, int x, int y)
{
    return x >= r->left && x <= r->right && y >= r->top && y <= r->bottom;
}

static void buf_window_fix(struct conbuf *b)
{
    if (b->wc > b->cols) b->wc = b->cols;
    if (b->wr > b->rows) b->wr = b->rows;
    if (b->wl + b->wc > b->cols) b->wl = b->cols - b->wc;
    if (b->wt + b->wr > b->rows) b->wt = b->rows - b->wr;
    if (b->wl < 0) b->wl = 0;
    if (b->wt < 0) b->wt = 0;
}

static void largest_window(u16 *cols, u16 *rows)
{
    u32 w = disp.width ? disp.width : 640, h = disp.height ? disp.height : 480;
    u32 c = (w > 32 ? w - 32 : w) / 8, r = (h > 80 ? h - 80 : h) / 16;
    *cols = (u16)MAX(c, 40u);
    *rows = (u16)MAX(r, 25u);
}

static u32 do_scroll(struct conbuf *b, const struct inf_conscroll *s)
{
    struct inf_conrect src = s->src;
    if (src.left > src.right || src.top > src.bottom)
        return E(ERROR_INVALID_PARAMETER);
    struct inf_conrect clip = { 0, 0, (short)(b->cols - 1), (short)(b->rows - 1) };
    if (s->has_clip) {
        clip = s->clip;
        rect_clip(&clip, b->cols, b->rows);
    }
    int w = src.right - src.left + 1, h = src.bottom - src.top + 1;
    if ((u32)w * h > CON_MAX_CELLS)
        return E(ERROR_INVALID_PARAMETER);
    u16 *tmp = vmalloc((u32)w * h * 2);
    if (!tmp)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int sx = src.left + x, sy = src.top + y;
            bool ok = sx >= 0 && sy >= 0 && sx < b->cols && sy < b->rows;
            tmp[y * w + x] = ok ? *cellp(b, sx, sy) : s->fill;
        }
    struct inf_conrect dst = { s->dest_x, s->dest_y, (short)(s->dest_x + w - 1), (short)(s->dest_y + h - 1) };
    /* vacated source cells take the fill */
    for (int y = src.top; y <= src.bottom; y++)
        for (int x = src.left; x <= src.right; x++)
            if (x >= 0 && y >= 0 && x < b->cols && y < b->rows && in_rect(&clip, x, y) && !in_rect(&dst, x, y))
                *cellp(b, x, y) = s->fill;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int dx = dst.left + x, dy = dst.top + y;
            if (dx >= 0 && dy >= 0 && dx < b->cols && dy < b->rows && in_rect(&clip, dx, dy))
                *cellp(b, dx, dy) = tmp[y * w + x];
        }
    vfree(tmp);
    return 0;
}

static u32 do_resize(struct console *c, struct conbuf *b, int cols, int rows)
{
    if (cols < 1 || rows < 1 || cols > CON_MAX_DIM || rows > CON_MAX_DIM || (u32)cols * rows > CON_MAX_CELLS)
        return E(ERROR_INVALID_PARAMETER);
    u16 *nc = vmalloc((u32)cols * rows * 2);
    if (!nc)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++)
            nc[y * cols + x] = (x < b->cols && y < b->rows) ? *cellp(b, x, y) : (' ' | (b->attr << 8));
    vfree(b->cells);
    b->cells = nc;
    b->cols = cols;
    b->rows = rows;
    if (b->cx >= cols) b->cx = cols - 1;
    if (b->cy >= rows) b->cy = rows - 1;
    buf_window_fix(b);
    if (c->in_mode & CM_WINDOW_INPUT) {
        struct inf_conevent e;
        memset(&e, 0, sizeof e);
        e.type = CONEV_SIZE;
        e.x = cols;
        e.y = rows;
        q_push(c, &e);
    }
    return 0;
}

static u32 new_buffer_handle(struct console *c)
{
    kmutex_lock(&c->lock);
    struct conbuf *a = c->active;
    u16 cols = a->wc, rows = a->wr;
    kmutex_unlock(&c->lock);
    struct conbuf *b = buf_new(c, cols, rows, 0x07);
    if (!b)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    b->wc = cols;
    b->wr = rows;
    u32 h = conh_new(current->proc, c, b, CONH_OUTPUT);
    if (!h) {
        buf_free(b);
        return E(ERROR_NOT_ENOUGH_MEMORY);
    }
    return h;
}

static u32 key_event(struct console *c, const struct inf_conevent *e)
{
    if (e->type == CONEV_KEY && e->down) {
        bool ctrl = (e->ctrl & KS_CTRL) && !(e->ctrl & KS_ALT);
        if (e->vk == VK_CANCEL || (e->vk == VK_PAUSE && ctrl)) {
            kmutex_lock(&c->lock);
            q_flush(c);
            kmutex_unlock(&c->lock);
            con_abort_reads(c);
            con_ctrl_deliver(c, CTRL_BREAK_EVENT, 0);
            return 0;
        }
        if ((c->in_mode & CM_PROCESSED_INPUT) && (e->ch == 3 || (e->vk == 'C' && ctrl))) {
            con_abort_reads(c);
            con_ctrl_deliver(c, CTRL_C_EVENT, 0);
            return 0;
        }
    }
    if (e->type == CONEV_MOUSE && !(c->in_mode & CM_MOUSE_INPUT))
        return 0;
    if (e->type == CONEV_SIZE && !(c->in_mode & CM_WINDOW_INPUT))
        return 0;
    kmutex_lock(&c->lock);
    bool ok = q_push(c, e);
    kmutex_unlock(&c->lock);
    return ok ? 0 : E(ERROR_NOT_ENOUGH_MEMORY);
}

/* ------------------------------------------------------------------ the host */
static u32 host_snapshot(struct console *c, u32 usnap, u32 ucells, u32 max)
{
    struct inf_consnap s;
    memset(&s, 0, sizeof s);
    kmutex_lock(&c->lock);
    struct conbuf *b = c->active;
    s.seq = c->seq;
    s.cols = b->cols;
    s.rows = b->rows;
    s.cx = b->cx;
    s.cy = b->cy;
    s.win_left = b->wl;
    s.win_top = b->wt;
    s.win_cols = b->wc;
    s.win_rows = b->wr;
    s.cursor_size = b->cursor_size;
    s.cursor_visible = b->cursor_visible;
    s.alive = !c->dead;
    s.bell = c->bell;
    s.nprocs = c->nprocs;
    s.in_mode = c->in_mode | (c->insert ? CM_INSERT_MODE : 0);
    s.out_mode = b->mode;
    strlcpy(s.title, c->title, sizeof s.title);
    u32 n = MIN(max, (u32)b->cols * b->rows);
    int r = 0;
    if (ucells && n)
        r = copy_to_user(ucells, b->cells, n * 2);
    kmutex_unlock(&c->lock);
    if (r < 0 || copy_to_user(usnap, &s, sizeof s) < 0)
        return E_INVAL_PTR;
    return n;
}

static u32 wait_change(struct console *c, u32 last, u32 timeout)
{
    u64 end = timeout == INFINITE ? 0 : ticks + timeout;
    for (;;) {
        if (c->seq != last || c->dead || dying())
            return c->seq;
        if (end && ticks >= end)
            return c->seq;
        u32 slice = end ? MIN((u32)(end - ticks), 250u) : 250u;
        u32 f = irq_save();
        if (c->seq == last && !c->dead)
            waitq_wait(&c->change_wq, slice);
        irq_restore(f);
    }
}

/* ------------------------------------------------------------------ system calls */
static u32 read_input_op(struct conref *r, u32 uev, u32 max, u32 flags, u32 timeout)
{
    struct console *c = r->con;
    struct inf_conevent ev[32];
    max = MIN(max, 32u);
    if (!max)
        return 0;
    u64 end = timeout == INFINITE ? 0 : ticks + timeout;
    for (;;) {
        kmutex_lock(&c->lock);
        u32 k = 0;
        while (k < max && k < c->qcount) {
            ev[k] = c->q[(c->qhead + k) % CON_INQ];
            k++;
        }
        if (flags & CONRD_REMOVE)
            for (u32 i = 0; i < k; i++)
                q_pop(c);
        u32 gen = c->abort_gen;
        kmutex_unlock(&c->lock);
        if (k || !(flags & CONRD_WAIT) || timeout == 0)
            return (k && copy_to_user(uev, ev, k * sizeof ev[0]) < 0) ? E_INVAL_PTR : k;
        int w = con_wait_input(c, gen, end ? end : 0);
        if (w < 0)
            return E(ERROR_OPERATION_ABORTED);
        if (w > 0)
            return 0;
        if (c->abort_gen != gen)
            gen = c->abort_gen;     /* Ctrl+C does not end ReadConsoleInput */
    }
}

static u32 write_input_op(struct conref *r, u32 uev, u32 n)
{
    struct console *c = r->con;
    u32 done = 0;
    while (done < n) {
        struct inf_conevent ev[16];
        u32 k = MIN(n - done, 16u);
        if (copy_from_user(ev, uev + done * sizeof ev[0], k * sizeof ev[0]) < 0)
            return done ? done : E_INVAL_PTR;
        kmutex_lock(&c->lock);
        for (u32 i = 0; i < k; i++)
            if (!q_push(c, &ev[i])) {
                kmutex_unlock(&c->lock);
                return done + i;
            }
        kmutex_unlock(&c->lock);
        done += k;
    }
    return done;
}

static u32 cells_op(struct conref *r, u32 op, u32 ucells, u32 urect)
{
    struct inf_conrect rc;
    if (copy_from_user(&rc, urect, sizeof rc) < 0)
        return E_INVAL_PTR;
    int w = rc.right - rc.left + 1, h = rc.bottom - rc.top + 1;
    if (w <= 0 || h <= 0 || (u32)w * h > CON_MAX_CELLS)
        return E(ERROR_INVALID_PARAMETER);
    u16 *tmp = vmalloc((u32)w * h * 2);
    if (!tmp)
        return E(ERROR_NOT_ENOUGH_MEMORY);
    if (op == CON_WRITE_CELLS && copy_from_user(tmp, ucells, (u32)w * h * 2) < 0) {
        vfree(tmp);
        return E_INVAL_PTR;
    }
    struct console *c = r->con;
    kmutex_lock(&c->lock);
    struct conbuf *b = r->buf;
    struct inf_conrect cl = rc;
    rect_clip(&cl, b->cols, b->rows);
    for (int y = cl.top; y <= cl.bottom; y++)
        for (int x = cl.left; x <= cl.right; x++) {
            u16 *t = &tmp[(y - rc.top) * w + (x - rc.left)];
            if (op == CON_WRITE_CELLS)
                *cellp(b, x, y) = *t;
            else
                *t = *cellp(b, x, y);
        }
    if (op == CON_WRITE_CELLS)
        con_changed(c);
    kmutex_unlock(&c->lock);
    u32 ret = 0;
    if (op == CON_READ_CELLS && copy_to_user(ucells, tmp, (u32)w * h * 2) < 0)
        ret = E_INVAL_PTR;
    vfree(tmp);
    if (cl.left > cl.right || cl.top > cl.bottom)
        cl.right = cl.left - 1, cl.bottom = cl.top - 1;
    if (copy_to_user(urect, &cl, sizeof cl) < 0)
        ret = E_INVAL_PTR;
    return ret;
}

static struct console *my_console(void)
{
    struct conproc *cp = cp_of(current->proc);
    if (!cp)
        return NULL;
    con_ref(cp->con);
    return cp->con;
}

static u32 console_ctl(u32 *a)
{
    u32 op = a[0];
    struct process *p = current->proc;
    struct conref r;
    u32 ret = 0;
    int e;

    /* operations that name a console by id (the host) or need no handle */
    switch (op) {
    case CON_HOST_ATTACH:
    case CON_HOST_KEY:
    case CON_HOST_SNAPSHOT:
    case CON_WAIT_CHANGE:
    case CON_HOST_CLOSE:
    case CON_HOST_RESIZE:
    case CON_HOST_SCROLL: {
        struct console *c = con_by_id(a[1]);
        if (!c)
            return E(ERROR_INVALID_HANDLE);
        switch (op) {
        case CON_HOST_ATTACH: {
            kobj_ref(c->change_event);
            ret = handle_alloc(p, c->change_event, 0x1F0003);
            if (!ret) {
                kobj_unref(c->change_event);
                ret = E(ERROR_NOT_ENOUGH_MEMORY);
                break;
            }
            kmutex_lock(&c->lock);
            bool had = c->host_pid != 0;
            c->host_pid = p->pid;
            c->host_hwnd = a[2];
            c->headless = false;
            if (c->mirror_len)
                mirror_flush(c);
            con_changed(c);
            kmutex_unlock(&c->lock);
            if (!had)
                con_ref(c);     /* held until the host process ends */
            klog(LOG_APP, "console %u: host %s (%u) attached", c->id, p->name, p->pid);
            break;
        }
        case CON_HOST_KEY: {
            struct inf_conevent ev;
            if (copy_from_user(&ev, a[2], sizeof ev) < 0) {
                ret = E_INVAL_PTR;
                break;
            }
            ret = key_event(c, &ev);
            break;
        }
        case CON_HOST_SNAPSHOT:
            ret = host_snapshot(c, a[2], a[3], a[4]);
            break;
        case CON_WAIT_CHANGE:
            ret = wait_change(c, a[2], a[3]);
            break;
        case CON_HOST_CLOSE:
            con_abort_reads(c);
            con_ctrl_deliver(c, CTRL_CLOSE_EVENT, 0);
            con_ref(c);
            if (!thread_create_kernel("conclose", close_watchdog, c, 14))
                con_put(c);
            break;
        case CON_HOST_RESIZE: {
            kmutex_lock(&c->lock);
            struct conbuf *b = c->active;
            b->wc = (u16)MAX(1u, MIN(a[2], (u32)b->cols));
            b->wr = (u16)MAX(1u, MIN(a[3], (u32)b->rows));
            buf_window_fix(b);
            buf_follow(b);
            buf_window_fix(b);
            con_changed(c);
            kmutex_unlock(&c->lock);
            break;
        }
        case CON_HOST_SCROLL: {
            kmutex_lock(&c->lock);
            struct conbuf *b = c->active;
            b->wt = (s16)a[2];
            buf_window_fix(b);
            con_changed(c);
            kmutex_unlock(&c->lock);
            break;
        }
        }
        con_put(c);
        return ret;
    }
    case CON_SET_TITLE:
    case CON_GET_TITLE:
    case CON_FREE:
    case CON_CTRL_EVENT:
    case CON_GET_WINDOW:
    case CON_GET_PROCESSES:
    case CON_CREATE_BUFFER: {
        if (op == CON_FREE) {
            if (!cp_of(p))
                return E(ERROR_INVALID_PARAMETER);
            con_detach(p);
            peb_set_console(p, 0);
            return 0;
        }
        struct console *c = my_console();
        if (!c)
            return E(ERROR_INVALID_HANDLE);
        switch (op) {
        case CON_SET_TITLE: {
            char t[128];
            if (strncpy_from_user(t, a[1], sizeof t) < 0) {
                ret = E_INVAL_PTR;
                break;
            }
            kmutex_lock(&c->lock);
            strlcpy(c->title, t, sizeof c->title);
            con_changed(c);
            kmutex_unlock(&c->lock);
            break;
        }
        case CON_GET_TITLE: {
            char t[128];
            kmutex_lock(&c->lock);
            strlcpy(t, c->title, sizeof t);
            kmutex_unlock(&c->lock);
            u32 l = strlen(t);
            if (a[2]) {
                u32 k = MIN(l, a[2] - 1);
                t[k] = 0;
                if (copy_to_user(a[1], t, k + 1) < 0)
                    ret = E_INVAL_PTR;
            }
            if (!SYSCALL_ERR(ret))
                ret = l;
            break;
        }
        case CON_CTRL_EVENT:
            if (a[1] > CTRL_BREAK_EVENT) {
                ret = E(ERROR_INVALID_PARAMETER);
                break;
            }
            if (a[1] == CTRL_C_EVENT && a[2])
                break;          /* Ctrl+C cannot be sent to a group, as on Windows */
            con_abort_reads(c);
            con_put(c);
            con_ctrl_deliver(c, a[1], a[2]);     /* may end the caller */
            return 0;
        case CON_GET_WINDOW:
            ret = c->host_hwnd;
            break;
        case CON_GET_PROCESSES: {
            u32 pids[64];
            u32 n = 0;
            u32 f = irq_save();
            struct list *it;
            list_for_each(it, &all_processes) {
                struct process *q = container_of(it, struct process, all_link);
                struct conproc *cp = cp_of(q);
                if (cp && cp->con == c && n < 64)
                    pids[n++] = q->pid;
            }
            irq_restore(f);
            if (a[1] && copy_to_user(a[1], pids, MIN(n, a[2]) * 4) < 0)
                ret = E_INVAL_PTR;
            else
                ret = n;
            break;
        }
        case CON_CREATE_BUFFER:
            ret = new_buffer_handle(c);
            break;
        }
        con_put(c);
        return ret;
    }
    case CON_ATTACH: {
        if (cp_of(p))
            return E(ERROR_ACCESS_DENIED);
        u32 pid = a[1] == 0xFFFFFFFFu ? p->parent_pid : a[1];
        u32 f = irq_save();
        struct process *t = proc_by_pid(pid);
        struct conproc *tcp = t ? cp_of(t) : NULL;
        struct console *c = tcp ? tcp->con : NULL;
        irq_restore(f);
        if (!t)
            return E(ERROR_INVALID_PARAMETER);
        if (!c)
            return E(ERROR_INVALID_HANDLE);
        con_ref(c);
        con_attach(p, c, tcp, 0);
        ret = c->id;
        con_put(c);
        return ret;
    }
    case CON_SET_CTRL: {
        struct conproc *cp = cp_of(p);
        if (!cp)
            return 0;
        if (a[1])
            cp->dispatcher = a[1];
        if (a[2] != 0xFFFFFFFFu)
            cp->ignore_c = a[2] != 0;
        return 0;
    }
    case CON_CHILD_STD: {
        u32 h[3];
        if (a[1] && copy_from_user(h, a[1], 12) < 0)
            return E_INVAL_PTR;
        return (u32)set_pending_std(current->tid, a[1] ? h : NULL);
    }
    default:
        break;
    }

    /* everything else works on a console handle */
    bool want_out = op == CON_SET_CURSOR || op == CON_SET_ATTR || op == CON_FILL || op == CON_WRITE_CELLS ||
                    op == CON_READ_CELLS || op == CON_SCROLL || op == CON_SET_CURSOR_INFO || op == CON_SET_SIZE ||
                    op == CON_SET_WINDOW || op == CON_SET_ACTIVE || op == CON_LARGEST;
    bool want_in = op == CON_READ_INPUT || op == CON_INPUT_COUNT || op == CON_FLUSH_INPUT || op == CON_WRITE_INPUT;
    if (want_out)
        e = con_resolve_out(a[1], &r);
    else if (want_in)
        e = con_resolve_in(a[1], &r);
    else
        e = con_resolve(a[1], &r);
    if (e < 0)
        return (u32)e;
    struct console *c = r.con;
    struct conbuf *b = r.buf;
    switch (op) {
    case CON_GET_INFO: {
        struct inf_coninfo ci;
        memset(&ci, 0, sizeof ci);
        kmutex_lock(&c->lock);
        struct conbuf *ib = b ? b : c->active;
        ci.cols = ib->cols;
        ci.rows = ib->rows;
        ci.cx = ib->cx;
        ci.cy = ib->cy;
        ci.attr = ib->attr;
        ci.cursor_size = ib->cursor_size;
        ci.cursor_visible = ib->cursor_visible;
        ci.active = ib == c->active;
        ci.win_left = ib->wl;
        ci.win_top = ib->wt;
        ci.win_right = ib->wl + ib->wc - 1;
        ci.win_bottom = ib->wt + ib->wr - 1;
        largest_window(&ci.max_cols, &ci.max_rows);
        ci.max_cols = MIN(ci.max_cols, ib->cols);
        ci.max_rows = MIN(ci.max_rows, ib->rows);
        ci.id = c->id;
        ci.mode = r.kind == CONH_INPUT ? (c->in_mode | (c->insert ? CM_INSERT_MODE | CM_EXTENDED_FLAGS : 0)) : ib->mode;
        kmutex_unlock(&c->lock);
        if (copy_to_user(a[2], &ci, sizeof ci) < 0)
            ret = E_INVAL_PTR;
        break;
    }
    case CON_GET_MODE:
        ret = r.kind == CONH_INPUT ? (c->in_mode | (c->insert ? CM_INSERT_MODE | CM_EXTENDED_FLAGS : 0)) : b->mode;
        break;
    case CON_SET_MODE:
        kmutex_lock(&c->lock);
        if (r.kind == CONH_INPUT) {
            u32 m = a[2];
            if ((m & CM_ECHO_INPUT) && !(m & CM_LINE_INPUT))
                ret = E(ERROR_INVALID_PARAMETER);     /* echo needs line input, as on Windows */
            else {
                c->in_mode = m & (CM_PROCESSED_INPUT | CM_LINE_INPUT | CM_ECHO_INPUT | CM_WINDOW_INPUT |
                                  CM_MOUSE_INPUT | CM_QUICK_EDIT);
                if (m & CM_EXTENDED_FLAGS)
                    c->insert = (m & CM_INSERT_MODE) != 0;
            }
        } else {
            b->mode = a[2] & (CM_PROCESSED_OUTPUT | CM_WRAP_AT_EOL);
        }
        con_changed(c);
        kmutex_unlock(&c->lock);
        break;
    case CON_SET_CURSOR:
        kmutex_lock(&c->lock);
        if (a[2] >= b->cols || a[3] >= b->rows)
            ret = E(ERROR_INVALID_PARAMETER);
        else {
            b->cx = a[2];
            b->cy = a[3];
            buf_follow(b);
            con_changed(c);
        }
        kmutex_unlock(&c->lock);
        break;
    case CON_SET_ATTR:
        kmutex_lock(&c->lock);
        b->attr = a[2] & 0xFF;
        kmutex_unlock(&c->lock);
        break;
    case CON_SET_CURSOR_INFO:
        if (a[2] < 1 || a[2] > 100) {
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        kmutex_lock(&c->lock);
        b->cursor_size = a[2];
        b->cursor_visible = a[3] != 0;
        con_changed(c);
        kmutex_unlock(&c->lock);
        break;
    case CON_FILL: {
        kmutex_lock(&c->lock);
        u32 x = a[4], y = a[5], cnt = a[6], k = 0;
        if (x >= b->cols || y >= b->rows) {
            kmutex_unlock(&c->lock);
            ret = E(ERROR_INVALID_PARAMETER);
            break;
        }
        u32 pos = y * b->cols + x, total = (u32)b->cols * b->rows;
        for (; k < cnt && pos < total; k++, pos++) {
            u16 v = b->cells[pos];
            if (a[2] != 0xFFFFFFFFu)
                v = (v & 0xFF00) | (a[2] & 0xFF);
            if (a[3] != 0xFFFFFFFFu)
                v = (v & 0x00FF) | ((a[3] & 0xFF) << 8);
            b->cells[pos] = v;
        }
        con_changed(c);
        kmutex_unlock(&c->lock);
        ret = k;
        break;
    }
    case CON_WRITE_CELLS:
    case CON_READ_CELLS:
        ret = cells_op(&r, op, a[2], a[3]);
        break;
    case CON_SCROLL: {
        struct inf_conscroll s;
        if (copy_from_user(&s, a[2], sizeof s) < 0) {
            ret = E_INVAL_PTR;
            break;
        }
        kmutex_lock(&c->lock);
        ret = do_scroll(b, &s);
        con_changed(c);
        kmutex_unlock(&c->lock);
        break;
    }
    case CON_SET_SIZE:
        kmutex_lock(&c->lock);
        ret = do_resize(c, b, (int)a[2], (int)a[3]);
        con_changed(c);
        kmutex_unlock(&c->lock);
        break;
    case CON_SET_WINDOW: {
        struct inf_conrect w;
        if (copy_from_user(&w, a[3], sizeof w) < 0) {
            ret = E_INVAL_PTR;
            break;
        }
        kmutex_lock(&c->lock);
        if (!a[2]) {
            w.left += b->wl;
            w.top += b->wt;
            w.right += b->wl + b->wc - 1;
            w.bottom += b->wt + b->wr - 1;
        }
        u16 mc, mr;
        largest_window(&mc, &mr);
        if (w.left < 0 || w.top < 0 || w.right >= b->cols || w.bottom >= b->rows || w.left > w.right ||
            w.top > w.bottom || w.right - w.left + 1 > mc || w.bottom - w.top + 1 > mr) {
            ret = E(ERROR_INVALID_PARAMETER);
        } else {
            b->wl = w.left;
            b->wt = w.top;
            b->wc = w.right - w.left + 1;
            b->wr = w.bottom - w.top + 1;
            con_changed(c);
        }
        kmutex_unlock(&c->lock);
        break;
    }
    case CON_SET_ACTIVE:
        kmutex_lock(&c->lock);
        c->active = b;
        con_changed(c);
        kmutex_unlock(&c->lock);
        break;
    case CON_LARGEST: {
        u16 mc, mr;
        largest_window(&mc, &mr);
        ret = mc | ((u32)mr << 16);
        break;
    }
    case CON_READ_INPUT:
        ret = read_input_op(&r, a[2], a[3], a[4], a[5]);
        break;
    case CON_WRITE_INPUT:
        ret = write_input_op(&r, a[2], a[3]);
        break;
    case CON_INPUT_COUNT:
        ret = c->qcount;
        break;
    case CON_FLUSH_INPUT:
        kmutex_lock(&c->lock);
        q_flush(c);
        kfree(c->pend);
        c->pend = NULL;
        c->pend_len = c->pend_pos = 0;
        kmutex_unlock(&c->lock);
        break;
    default:
        ret = E(ERROR_INVALID_FUNCTION);
        break;
    }
    con_put(c);
    return ret;
}

u32 sys_console(u32 n, u32 *a)
{
    struct process *p = current->proc;
    switch (n) {
    case SYS_CONSOLE_ALLOC: {
        struct conproc *cp = cp_of(p);
        if (a[0] == 0)
            return cp ? cp->con->id : 0;
        if (cp)
            return E(ERROR_ACCESS_DENIED);
        struct console *c = con_create(a[0] == 2);
        if (!c)
            return E(ERROR_NOT_ENOUGH_MEMORY);
        con_attach(p, c, NULL, 0);
        u32 id = c->id;
        con_put(c);
        return id;
    }
    case SYS_CONSOLE_WRITE:
    case SYS_CONSOLE_READ: {
        struct conref r;
        int e = n == SYS_CONSOLE_WRITE ? con_resolve_out(a[0], &r) : con_resolve_in(a[0], &r);
        if (e < 0)
            return (u32)e;
        u32 ret = n == SYS_CONSOLE_WRITE ? con_do_write(&r, a[1], a[2]) : con_do_read(&r, a[1], a[2]);
        con_put(r.con);
        return ret;
    }
    case SYS_CONSOLE_CTL:
        return console_ctl(a);
    default:
        return E(ERROR_INVALID_FUNCTION);
    }
}

/* ReadFile / WriteFile / GetFileType on a console handle */
static u32 file_io(u32 n, u32 *a, struct conref *r)
{
    if (n == SYS_FILE_TYPE)
        return 2;       /* FILE_TYPE_CHAR */
    if (n == SYS_FILE_WRITE) {
        if (r->kind != CONH_OUTPUT)
            return E(ERROR_ACCESS_DENIED);
        return con_do_write(r, a[1], a[2]);
    }
    if (r->kind != CONH_INPUT)
        return E(ERROR_ACCESS_DENIED);
    return con_do_read(r, a[1], a[2]);
}

u32 console_file_io(u32 n, u32 *a, struct kobj *o)
{
    struct conhandle *h = o->data;
    struct conref r = { h->con, h->buf, h->kind };
    con_ref(r.con);
    u32 ret = file_io(n, a, &r);
    con_put(r.con);
    return ret;
}

u32 console_pseudo_io(u32 n, u32 *a)
{
    struct conref r;
    int e = con_resolve(a[0], &r);
    if (e < 0)
        return (u32)e;
    u32 ret = file_io(n, a, &r);
    con_put(r.con);
    return ret;
}

/* ------------------------------------------------------------------ boot test hook */
/* If C:\INFINITY\CONTEST.CFG exists, each line of it is run as
 * "PROMPT.EXE /C <line>" on a new headless console once boot is complete, so
 * the console output lands in the serial log. Lines starting with ';' are
 * comments; "!timeout <s>" sets the limit for the lines after it and
 * "!poweroff" turns the machine off when the list is done. */
static void contest_thread(void *arg)
{
    (void)arg;
    while (system_state != 1)
        thread_sleep(100);
    thread_sleep(300);
    void *data;
    u32 len;
    if (vfs_read_file("C:\\INFINITY\\CONTEST.CFG", &data, &len) < 0)
        thread_exit(0);
    char *text = kmalloc(len + 1);
    memcpy(text, data, len);
    text[len] = 0;
    kfree(data);
    u32 timeout = 60;
    bool off = false;
    klog(LOG_APP, "contest: console test list found");
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = 0;
        char *s = line;
        line = nl ? nl + 1 : NULL;
        while (*s == ' ' || *s == '\t')
            s++;
        int l = strlen(s);
        while (l && (s[l - 1] == '\r' || s[l - 1] == ' '))
            s[--l] = 0;
        if (!*s || *s == ';' || *s == '#')
            continue;
        if (!strncmp(s, "!timeout", 8)) {
            timeout = atoi(s + 8);
            continue;
        }
        if (!strcmp(s, "!poweroff")) {
            off = true;
            continue;
        }
        char cmd[400];
        snprintf(cmd, sizeof cmd, "PROMPT.EXE /C %s", s);
        struct process *p = NULL;
        u32 tid = 0;
        klog(LOG_APP, "contest: running %s", cmd);
        int r = pe_create_process("C:\\INFINITY\\PROMPT.EXE", cmd, CREATE_NEW_CONSOLE | INF_CREATE_HEADLESS | 4,
                                  "C:\\", NULL, 0, 1, 0, &p, &tid);
        if (r < 0) {
            klog(LOG_APP, "contest: cannot start PROMPT.EXE: error %d", -r);
            continue;
        }
        struct kobj *po = p->kobj;
        kobj_ref(po);
        struct thread *t = thread_by_tid(tid);
        if (t)
            thread_resume(t);
        if (kwait_one(po, timeout * 1000) == WAIT_TIMEOUT) {
            klog(LOG_APP, "contest: %s did not finish in %u s; ending it", s, timeout);
            if (po->data)
                proc_terminate(po->data, 1);
            kwait_one(po, 5000);
        }
        klog(LOG_APP, "contest: %s finished, exit code %d", s, po->max_count);
        kobj_unref(po);
    }
    kfree(text);
    klog(LOG_APP, "contest: done");
    if (off) {
        extern void system_shutdown(int mode);
        thread_sleep(500);
        system_shutdown(2);
    }
    thread_exit(0);
}

void console_init(void)
{
    kmutex_init(&con_glock, "consoles");
    struct vfs_stat st;
    if (vfs_ready() && vfs_stat("C:\\INFINITY\\CONTEST.CFG", &st) == 0)
        thread_create_kernel("contest", contest_thread, NULL, 8);
}
