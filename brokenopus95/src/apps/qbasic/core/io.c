/* Runtime I/O: PRINT (screen and files), PRINT USING, WRITE, INPUT,
 * LINE INPUT, READ/DATA and the file table. */
#include "qb.h"
#include "vmint.h"

void (*qb_echo)(const char *s, int n);

/* --------------------------------------------------------------- output */
static QFile *outfile(VM *vm)
{
    if (vm->outch > 0 && vm->outch < QB_MAXFILES && vm->files[vm->outch].open)
        return &vm->files[vm->outch];
    return 0;
}

static int out_col(VM *vm)
{
    QFile *f = outfile(vm);
    if (f)
        return f->col + 1;
    if (vm->outch < 0)
        return 1;
    Screen *s = vm->scr;
    return s->ccol > s->wrap ? s->wrap + 1 : s->ccol;
}

static int out_width(VM *vm)
{
    if (vm->outch != 0)
        return 32767;
    return vm->scr->wrap;
}

void rt_print_str(VM *vm, const char *p, int n)
{
    if (vm->outch < 0)
        return;
    QFile *f = outfile(vm);
    if (f) {
        file_write(vm, f, p, n);
        for (int i = 0; i < n; i++) {
            if (p[i] == '\n' || p[i] == '\r')
                f->col = 0;
            else
                f->col++;
        }
        return;
    }
    scr_puts(vm->scr, p, n);
    if (qb_echo)
        qb_echo(p, n);
}

void rt_print_nl(VM *vm)
{
    if (vm->outch != 0) {
        rt_print_str(vm, "\r\n", 2);
        return;
    }
    scr_newline(vm->scr);
    if (qb_echo)
        qb_echo("\n", 1);
}

void rt_print_val(VM *vm, Val *v)
{
    char buf[64];
    if (v->t == T_STR) {
        rt_print_str(vm, qs_ptr(v->s), qs_len(v->s));
        return;
    }
    if (v->t == T_NONE)
        return;
    int n = fmt_number(val_num(v), v->t, buf, 1);
    int col = out_col(vm), w = out_width(vm);
    if (col > 1 && col + n - 1 > w)
        rt_print_nl(vm);
    rt_print_str(vm, buf, n);
}

void rt_print_comma(VM *vm)
{
    int col = out_col(vm), w = out_width(vm);
    int next = ((col - 1) / 14 + 1) * 14 + 1;
    if (next > w - 13 && vm->outch == 0) {
        rt_print_nl(vm);
        return;
    }
    while (out_col(vm) < next)
        rt_print_str(vm, " ", 1);
}

void rt_print_tab(VM *vm, int n)
{
    int w = out_width(vm);
    if (n > w)
        n = ((n - 1) % w) + 1;
    if (n < 1)
        n = 1;
    int col = out_col(vm);
    if (col > n) {
        rt_print_nl(vm);
        col = 1;
    }
    while (col < n) {
        rt_print_str(vm, " ", 1);
        col++;
    }
}

void rt_print_spc(VM *vm, int n)
{
    int w = out_width(vm);
    if (n < 0)
        n = 0;
    if (vm->outch == 0 && n > w)
        n %= w;
    while (n-- > 0)
        rt_print_str(vm, " ", 1);
}

/* ------------------------------------------------------------ PRINT USING */
static int is_numfield(const char *f, int n, int i)
{
    char c = f[i];
    if (c == '#')
        return 1;
    if (c == '.' && i + 1 < n && f[i + 1] == '#')
        return 1;
    if (c == '+' && i + 1 < n && (f[i + 1] == '#' || (f[i + 1] == '.' && i + 2 < n && f[i + 2] == '#') ||
                                  f[i + 1] == '$' || f[i + 1] == '*'))
        return 1;
    if (c == '$' && i + 1 < n && f[i + 1] == '$')
        return 1;
    if (c == '*' && i + 1 < n && f[i + 1] == '*')
        return 1;
    return 0;
}

static int is_strfield(const char *f, int n, int i, int *len)
{
    char c = f[i];
    if (c == '!') {
        *len = 1;
        return 1;
    }
    if (c == '&') {
        *len = -1;
        return 1;
    }
    if (c == '\\') {
        int j = i + 1;
        while (j < n && f[j] == ' ')
            j++;
        if (j < n && f[j] == '\\') {
            *len = j - i + 1;
            return 1;
        }
    }
    return 0;
}

/* prints literal text from using_pos up to the next field; returns 1 when a
 * field starts at using_pos */
static int using_literals(VM *vm)
{
    const char *f = qs_ptr(vm->using_fmt);
    int n = qs_len(vm->using_fmt);
    while (vm->using_pos < n) {
        int i = vm->using_pos, sl;
        if (f[i] == '_' && i + 1 < n) {
            rt_print_str(vm, f + i + 1, 1);
            vm->using_pos += 2;
            continue;
        }
        if (is_numfield(f, n, i) || is_strfield(f, n, i, &sl))
            return 1;
        rt_print_str(vm, f + i, 1);
        vm->using_pos++;
    }
    return 0;
}

void rt_using_begin(VM *vm, QStr *fmt)
{
    if (vm->using_fmt)
        qs_unref(vm->using_fmt);
    vm->using_fmt = fmt;
    vm->using_pos = 0;
    vm->using_active = 1;
    if (!qs_len(fmt))
        vm_raise(vm, E_ILLFUNC);
}

static void format_number(VM *vm, double v, const char *f, int n, int *pos)
{
    int i = *pos;
    int lead_plus = 0, star = 0, dollar = 0, before = 0, dec = -1, comma = 0, expn = 0, trail = 0;
    if (f[i] == '+') {
        lead_plus = 1;
        i++;
    }
    if (i + 1 < n && f[i] == '*' && f[i + 1] == '*') {
        star = 1;
        before += 2;
        i += 2;
        if (i < n && f[i] == '$') {
            dollar = 1;
            i++;
        }
    } else if (i + 1 < n && f[i] == '$' && f[i + 1] == '$') {
        dollar = 1;
        before += 1;
        i += 2;
    }
    while (i < n && (f[i] == '#' || f[i] == ',')) {
        if (f[i] == ',')
            comma = 1;
        before++;
        i++;
    }
    if (i < n && f[i] == '.') {
        dec = 0;
        i++;
        while (i < n && f[i] == '#') {
            dec++;
            i++;
        }
    }
    if (i + 3 < n && f[i] == '^' && f[i + 1] == '^' && f[i + 2] == '^' && f[i + 3] == '^') {
        expn = 4;
        i += 4;
        if (i < n && f[i] == '^') {
            expn = 5;
            i++;
        }
    }
    if (!lead_plus && i < n && (f[i] == '+' || f[i] == '-')) {
        trail = f[i];
        i++;
    }
    *pos = i;
    int width = before + (dec >= 0 ? dec + 1 : 0) + expn + (lead_plus ? 1 : 0) + (trail ? 1 : 0) + (dollar ? 1 : 0);
    int neg = v < 0;
    double av = neg ? -v : v;
    int d = dec < 0 ? 0 : dec;
    char digits[400];
    int k = 0;
    char out[512];
    int o = 0;
    if (expn) {
        int intd = before - (lead_plus || trail ? 0 : 1);
        if (intd < 0)
            intd = 0;
        int total = intd + d;
        if (total < 1)
            total = 1;
        char dg[24];
        int e10 = 0;
        if (total > 16)
            total = 16;
        fmt_digits(av, total, dg, &e10);
        int nd = total;
        for (int j = 0; j < 24 && j < nd; j++)
            if (!dg[j])
                dg[j] = '0';
        /* ensure full width digit string */
        int e = e10 - (intd ? intd - 1 : -1);
        if (av == 0)
            e = 0;
        if (neg && !lead_plus && !trail)
            out[o++] = '-';
        else if (lead_plus)
            out[o++] = neg ? '-' : '+';
        else if (!trail && intd == 0 && !neg)
            ;
        if (dollar)
            out[o++] = '$';
        int di = 0;
        for (int j = 0; j < intd; j++)
            out[o++] = dg[di++];
        if (dec >= 0) {
            out[o++] = '.';
            for (int j = 0; j < d; j++)
                out[o++] = di < nd ? dg[di++] : '0';
        }
        out[o++] = 'E';
        out[o++] = e < 0 ? '-' : '+';
        int ae = e < 0 ? -e : e;
        if (expn == 5)
            out[o++] = (char)('0' + (ae / 100) % 10);
        out[o++] = (char)('0' + (ae / 10) % 10);
        out[o++] = (char)('0' + ae % 10);
        if (trail == '+')
            out[o++] = neg ? '-' : '+';
        else if (trail == '-')
            out[o++] = neg ? '-' : ' ';
    } else {
        /* fixed point: round to d decimals */
        double sc = 1;
        for (int j = 0; j < d; j++)
            sc *= 10;
        double r = qb_floor(av * sc + 0.5);
        if (r > 9e17) {
            char tmp[64];
            int tn = fmt_number(v, T_DBL, tmp, 2);
            rt_print_str(vm, "%", 1);
            rt_print_str(vm, tmp, tn);
            return;
        }
        long long iv = (long long)r;
        char num[40];
        int nn = qb_itoa(iv, num);
        /* split into integer and fraction */
        char ip[40], fp[40];
        int ipn, fpn = d;
        if (nn <= d) {
            ipn = 0;
            for (int j = 0; j < d - nn; j++)
                fp[j] = '0';
            memcpy(fp + d - nn, num, nn);
        } else {
            ipn = nn - d;
            memcpy(ip, num, ipn);
            memcpy(fp, num + ipn, d);
        }
        if (neg && iv == 0)
            neg = 0;
        /* integer digits with optional thousands separators */
        for (int j = 0; j < ipn; j++) {
            digits[k++] = ip[j];
            if (comma && (ipn - j - 1) % 3 == 0 && j != ipn - 1)
                digits[k++] = ',';
        }
        int room = before - ((neg && !lead_plus && !trail) ? 1 : 0);
        if (ipn == 0 && room > 0)
            digits[k++] = '0';
        if (neg && !lead_plus && !trail)
            out[o++] = '-';
        if (lead_plus)
            out[o++] = neg ? '-' : '+';
        if (dollar)
            out[o++] = '$';
        memcpy(out + o, digits, k);
        o += k;
        if (dec >= 0) {
            out[o++] = '.';
            memcpy(out + o, fp, fpn);
            o += fpn;
        }
        if (trail == '+')
            out[o++] = neg ? '-' : '+';
        else if (trail == '-')
            out[o++] = neg ? '-' : ' ';
    }
    if (o > width) {
        rt_print_str(vm, "%", 1);
        rt_print_str(vm, out, o);
        return;
    }
    char pad = star ? '*' : ' ';
    for (int j = o; j < width; j++)
        rt_print_str(vm, &pad, 1);
    rt_print_str(vm, out, o);
}

void rt_using_item(VM *vm, Val *v)
{
    if (!vm->using_fmt || vm->err)
        return;
    const char *f = qs_ptr(vm->using_fmt);
    int n = qs_len(vm->using_fmt);
    if (!using_literals(vm)) {
        vm->using_pos = 0;
        if (!using_literals(vm)) {
            vm_raise(vm, E_ILLFUNC);
            return;
        }
    }
    int i = vm->using_pos, sl;
    if (is_strfield(f, n, i, &sl)) {
        if (v->t != T_STR) {
            vm_raise(vm, E_TYPEMISMATCH);
            return;
        }
        int len = qs_len(v->s);
        if (sl < 0) {
            rt_print_str(vm, qs_ptr(v->s), len);
            vm->using_pos = i + 1;
        } else {
            for (int j = 0; j < sl; j++)
                rt_print_str(vm, j < len ? qs_ptr(v->s) + j : " ", 1);
            vm->using_pos = i + (f[i] == '!' ? 1 : sl);
        }
        return;
    }
    if (v->t == T_STR) {
        vm_raise(vm, E_TYPEMISMATCH);
        return;
    }
    int pos = i;
    format_number(vm, val_num(v), f, n, &pos);
    vm->using_pos = pos;
}

void rt_using_end(VM *vm, int nl)
{
    if (vm->using_fmt) {
        using_literals(vm);
        qs_unref(vm->using_fmt);
        vm->using_fmt = 0;
    }
    vm->using_active = 0;
    if (nl)
        rt_print_nl(vm);
}

/* ------------------------------------------------------------------ WRITE */
void rt_write_val(VM *vm, Val *v)
{
    if (v->t == T_STR) {
        rt_print_str(vm, "\"", 1);
        rt_print_str(vm, qs_ptr(v->s), qs_len(v->s));
        rt_print_str(vm, "\"", 1);
        return;
    }
    char buf[64];
    int n = fmt_number(val_num(v), v->t, buf, 2);
    rt_print_str(vm, buf, n);
}

void rt_write_sep(VM *vm) { rt_print_str(vm, ",", 1); }
void rt_write_end(VM *vm) { rt_print_nl(vm); }

/* ----------------------------------------------------------------- files */
void file_write(VM *vm, QFile *f, const char *s, int n)
{
    if (!n)
        return;
    if (f->mode == FM_INPUT) {
        vm_raise(vm, E_BADMODE);
        return;
    }
    plat_fseek(f->h, f->pos);
    int w = plat_fwrite(f->h, s, n);
    if (w != n)
        vm_raise(vm, E_DISKFULL);
    f->pos += n;
    f->bufn = 0;
}

/* sequential input: next byte or -1 */
int file_read_byte(VM *vm, QFile *f)
{
    if (f->bufp >= f->bufn) {
        if (!f->buf)
            f->buf = qb_alloc(4096);
        plat_fseek(f->h, f->pos);
        f->bufpos = f->pos;
        f->bufn = plat_fread(f->h, f->buf, 4096);
        f->bufp = 0;
        if (f->bufn <= 0) {
            f->bufn = 0;
            return -1;
        }
    }
    int c = f->buf[f->bufp++];
    f->pos++;
    return c;
}

static int file_peek_byte(VM *vm, QFile *f)
{
    int c = file_read_byte(vm, f);
    if (c >= 0) {
        f->bufp--;
        f->pos--;
    }
    return c;
}

static int at_eof(VM *vm, QFile *f)
{
    if (f->mode == FM_INPUT) {
        int c = file_peek_byte(vm, f);
        return c < 0 || c == 26;
    }
    if (f->mode == FM_RANDOM || f->mode == FM_BINARY)
        return f->eofhit || f->pos >= plat_fsize(f->h);
    return 1;
}

void file_close(VM *vm, int n)
{
    QFile *f = &vm->files[n];
    if (!f->open)
        return;
    plat_fclose(f->h);
    qb_free(f->buf);
    qb_free(f->rec);
    memset(f, 0, sizeof *f);
    if (vm->outch == n)
        vm->outch = 0;
}

void rt_close_all(VM *vm)
{
    for (int i = 1; i < QB_MAXFILES; i++)
        file_close(vm, i);
}

QFile *get_file(VM *vm, Val *v)
{
    int32_t n;
    if (!arg_int(vm, v, &n))
        return 0;
    if (n < 1 || n >= QB_MAXFILES || !vm->files[n].open) {
        vm_raise(vm, E_BADFILE);
        return 0;
    }
    return &vm->files[n];
}

void rt_open(VM *vm, Val *a)
{
    if (a[0].t != T_STR) {
        vm_raise(vm, E_TYPEMISMATCH);
        return;
    }
    int mode = 0;
    if (a[1].t == T_STR) {
        char m = (char)qb_toupper(qs_len(a[1].s) ? a[1].s->d[0] : 0);
        mode = m == 'I' ? FM_INPUT : m == 'O' ? FM_OUTPUT : m == 'A' ? FM_APPEND : m == 'R' ? FM_RANDOM
             : m == 'B' ? FM_BINARY : 0;
        if (!mode) {
            vm_raise(vm, E_BADMODE);
            return;
        }
    } else
        mode = a[1].i;
    int32_t n;
    if (!arg_int(vm, &a[2], &n))
        return;
    if (n < 1 || n >= QB_MAXFILES) {
        vm_raise(vm, E_BADFILE);
        return;
    }
    QFile *f = &vm->files[n];
    if (f->open) {
        vm_raise(vm, E_ALREADYOPEN);
        return;
    }
    int32_t reclen = 128;
    if (has(&a[3])) {
        if (!arg_int(vm, &a[3], &reclen))
            return;
        if (reclen < 1 || reclen > 32767) {
            vm_raise(vm, E_BADRECLEN);
            return;
        }
    }
    char name[256];
    int ln = qs_len(a[0].s);
    if (ln <= 0 || ln >= (int)sizeof name) {
        vm_raise(vm, E_BADNAME);
        return;
    }
    memcpy(name, a[0].s->d, ln);
    name[ln] = 0;
    /* trim blanks */
    while (ln > 0 && name[ln - 1] == ' ')
        name[--ln] = 0;
    int err = 0;
    void *h = 0;
    switch (mode) {
    case FM_INPUT:
        h = plat_fopen(name, PF_READ, &err);
        break;
    case FM_OUTPUT:
        h = plat_fopen(name, PF_WRITE | PF_CREATE, &err);
        break;
    case FM_APPEND:
        h = plat_fopen(name, PF_WRITE | PF_APPEND, &err);
        break;
    default:
        h = plat_fopen(name, PF_READ | PF_WRITE, &err);
        if (!h && err == E_FILENOTFOUND)
            h = plat_fopen(name, PF_READ | PF_WRITE | PF_CREATE, &err);
        break;
    }
    if (!h) {
        vm_raise(vm, err ? err : E_FILENOTFOUND);
        return;
    }
    memset(f, 0, sizeof *f);
    f->open = 1;
    f->mode = mode;
    f->h = h;
    f->reclen = reclen;
    f->pos = mode == FM_APPEND ? plat_fsize(h) : 0;
    if (mode == FM_APPEND)
        f->mode = FM_OUTPUT;
    f->lastrec = 0;
    qb_strlcpy(f->name, name, sizeof f->name);
    if (mode == FM_RANDOM)
        f->rec = qb_alloc(reclen + 8);
}

/* ------------------------------------------------------------ keyboard */
int read_key(VM *vm)
{
    for (;;) {
        int k = plat_key_wait();
        if (k == KEY_BREAK)
            return KEY_BREAK;
        if (k > 0)
            return k;
    }
}

/* line editor used by INPUT and LINE INPUT; returns 0 on break */
static int read_line(VM *vm, QStr **out)
{
    Screen *s = vm->scr;
    char buf[256];
    int n = 0;
    int oldcur = s->cursor_on;
    s->cursor_on = 1;
    s->dirty++;
    for (;;) {
        int k = read_key(vm);
        if (k == KEY_BREAK) {
            s->cursor_on = oldcur;
            return 0;
        }
        if (k == 13)
            break;
        if (k == 8) {
            if (n > 0) {
                n--;
                if (s->ccol > 1)
                    s->ccol--;
                else if (s->crow > 1) {
                    s->crow--;
                    s->ccol = s->cols;
                }
                scr_put_cell(s, s->crow, s->ccol, ' ', scr_text_attr(s));
                if (qb_echo)
                    qb_echo("\b", 1);
            }
            continue;
        }
        if (k == 27) {
            while (n > 0) {
                n--;
                if (s->ccol > 1)
                    s->ccol--;
                scr_put_cell(s, s->crow, s->ccol, ' ', scr_text_attr(s));
            }
            continue;
        }
        if (k >= 32 && k < 256 && n < 255) {
            buf[n++] = (char)k;
            char ch = (char)k;
            scr_putc(s, k);
            if (qb_echo)
                qb_echo(&ch, 1);
        }
    }
    s->cursor_on = oldcur;
    s->dirty++;
    *out = qs_make(buf, n);
    return 1;
}

static void stop_for_break(VM *vm)
{
    while (vm->sp > vm->stmt_sp)
        val_free(&vm->st[--vm->sp]);
    vm->pc = vm->p->stmts[vm->stmt].pc;
    vm->status = VM_BREAK;
    vm->resume_skip_bp = 1;
}

/* parse one INPUT field for the given storage type; returns 0 if invalid */
static int parse_field(const char *p, int n, int t, Val *out)
{
    /* trim */
    while (n > 0 && (*p == ' ' || *p == '\t')) {
        p++;
        n--;
    }
    if (t == T_STR || t == T_FSTR) {
        if (n > 0 && p[0] == '"') {
            int j = 1;
            while (j < n && p[j] != '"')
                j++;
            out->t = T_STR;
            out->s = qs_make(p + 1, j - 1);
            /* anything after the closing quote must be blank */
            for (int k = j + 1; k < n; k++)
                if (p[k] != ' ')
                    return 0;
            return 1;
        }
        while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t'))
            n--;
        out->t = T_STR;
        out->s = qs_make(p, n);
        return 1;
    }
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t'))
        n--;
    if (n == 0) {
        out->t = T_DBL;
        out->d = 0;
        return 1;
    }
    int used, ty;
    double v = parse_number(p, n, &used, &ty);
    if (used < n) {
        /* allow a trailing type suffix */
        if (!(used == n - 1 && (p[used] == '!' || p[used] == '#' || p[used] == '%' || p[used] == '&')))
            return 0;
    }
    if (used == 0)
        return 0;
    out->t = T_DBL;
    out->d = v;
    return 1;
}

/* split a line into comma separated fields honouring quotes */
static int split_fields(const char *s, int n, int *starts, int *lens, int max)
{
    int k = 0, i = 0;
    for (;;) {
        int st = i, q = 0;
        while (i < n && (q || s[i] != ',')) {
            if (s[i] == '"')
                q = !q;
            i++;
        }
        if (k < max) {
            starts[k] = st;
            lens[k] = i - st;
        }
        k++;
        if (i >= n)
            break;
        i++;
    }
    return k;
}

static void input_file(VM *vm, QFile *f, Val *refs, int nvars)
{
    for (int v = 0; v < nvars && !vm->err; v++) {
        Val *r = &refs[v];
        int t = r->rt;
        int c;
        /* skip leading blanks and line ends */
        for (;;) {
            c = file_peek_byte(vm, f);
            if (c == ' ' || c == '\t' || ((c == '\r' || c == '\n') && t != T_STR && t != T_FSTR)) {
                file_read_byte(vm, f);
                continue;
            }
            if ((c == '\r' || c == '\n') && (t == T_STR || t == T_FSTR)) {
                file_read_byte(vm, f);
                continue;
            }
            break;
        }
        if (c < 0 || c == 26) {
            vm_raise(vm, E_PASTEOF);
            return;
        }
        char buf[512];
        int n = 0;
        if ((t == T_STR || t == T_FSTR) && c == '"') {
            file_read_byte(vm, f);
            while ((c = file_read_byte(vm, f)) >= 0 && c != '"')
                if (n < 511)
                    buf[n++] = (char)c;
            /* skip to the delimiter */
            while ((c = file_peek_byte(vm, f)) >= 0 && c != ',' && c != '\r' && c != '\n')
                file_read_byte(vm, f);
        } else {
            int numeric = !(t == T_STR || t == T_FSTR);
            while ((c = file_peek_byte(vm, f)) >= 0 && c != ',' && c != '\r' && c != '\n' && c != 26 &&
                   !(numeric && (c == ' ' || c == '\t'))) {
                file_read_byte(vm, f);
                if (n < 511)
                    buf[n++] = (char)c;
            }
            if (!numeric)
                while (n > 0 && buf[n - 1] == ' ')
                    n--;
        }
        /* consume one delimiter */
        c = file_peek_byte(vm, f);
        if (c == ',')
            file_read_byte(vm, f);
        else if (c == '\r') {
            file_read_byte(vm, f);
            if (file_peek_byte(vm, f) == '\n')
                file_read_byte(vm, f);
        } else if (c == '\n')
            file_read_byte(vm, f);
        else if (c == ' ' || c == '\t') {
            while ((c = file_peek_byte(vm, f)) == ' ' || c == '\t')
                file_read_byte(vm, f);
            if (c == ',')
                file_read_byte(vm, f);
            else if (c == '\r') {
                file_read_byte(vm, f);
                if (file_peek_byte(vm, f) == '\n')
                    file_read_byte(vm, f);
            } else if (c == '\n')
                file_read_byte(vm, f);
        }
        Val val;
        if (t == T_STR || t == T_FSTR) {
            val.t = T_STR;
            val.s = qs_make(buf, n);
        } else {
            int used, ty;
            val.t = T_DBL;
            val.d = n ? parse_number(buf, n, &used, &ty) : 0;
        }
        store_val(vm, r->p, r->rt, r->rx, &val);
    }
}

void rt_input(VM *vm, int flags, int nvars, int fileno_unused, QStr *prompt_unused)
{
    Val *refs = &vm->st[vm->sp - nvars];
    Val *prompt = refs - 1;
    if (flags & 4) {
        Val *fv = prompt - 1;
        QFile *f = get_file(vm, fv);
        if (f && f->mode != FM_INPUT)
            vm_raise(vm, E_BADMODE);
        if (f && !vm->err)
            input_file(vm, f, refs, nvars);
        vm->sp -= nvars + 2;
        val_free(prompt);
        return;
    }
    for (;;) {
        if (prompt->t == T_STR)
            rt_print_str(vm, qs_ptr(prompt->s), qs_len(prompt->s));
        if (!(flags & 2))
            rt_print_str(vm, "? ", 2);
        QStr *line;
        if (!read_line(vm, &line)) {
            stop_for_break(vm);
            return;
        }
        if (!(flags & 1))
            rt_print_nl(vm);
        const char *s = qs_ptr(line);
        int n = qs_len(line);
        int starts[64], lens[64];
        int k = split_fields(s, n, starts, lens, 64);
        int ok = k == nvars;
        Val vals[64];
        int nv = 0;
        if (ok) {
            for (int i = 0; i < nvars && i < 64; i++) {
                if (!parse_field(s + starts[i], lens[i], refs[i].rt, &vals[i])) {
                    ok = 0;
                    break;
                }
                nv++;
                if (refs[i].rt != T_STR && refs[i].rt != T_FSTR) {
                    /* range check against the target type */
                    double x = vals[i].d;
                    double r = qb_round_even(x);
                    if ((refs[i].rt == T_INT && (r < -32768 || r > 32767)) ||
                        (refs[i].rt == T_LNG && (r < -2147483648.0 || r > 2147483647.0))) {
                        ok = 0;
                        nv++;
                        break;
                    }
                }
            }
        }
        if (!ok && n == 0 && nvars >= 1 && k == 1) {
            /* an empty reply assigns zero / empty */
            ok = 1;
        }
        if (ok) {
            for (int i = 0; i < nvars; i++) {
                Val v;
                if (i < nv)
                    v = vals[i];
                else if (refs[i].rt == T_STR || refs[i].rt == T_FSTR) {
                    v.t = T_STR;
                    v.s = 0;
                } else {
                    v.t = T_INT;
                    v.i = 0;
                }
                store_val(vm, refs[i].p, refs[i].rt, refs[i].rx, &v);
            }
            qs_unref(line);
            break;
        }
        for (int i = 0; i < nv && i < 64; i++)
            val_free(&vals[i]);
        qs_unref(line);
        if (flags & 1)
            rt_print_nl(vm);
        rt_print_str(vm, "Redo from start", 15);
        rt_print_nl(vm);
    }
    vm->sp -= nvars + 1;
    val_free(prompt);
}

void rt_line_input(VM *vm, int flags, int fileno_unused, QStr *prompt_unused)
{
    Val *ref = &vm->st[vm->sp - 1];
    Val *prompt = ref - 1;
    if (flags & 4) {
        Val *fv = prompt - 1;
        QFile *f = get_file(vm, fv);
        if (f && f->mode != FM_INPUT)
            vm_raise(vm, E_BADMODE);
        if (f && !vm->err) {
            int c = file_peek_byte(vm, f);
            if (c < 0 || c == 26)
                vm_raise(vm, E_PASTEOF);
            else {
                char *buf = qb_alloc(1024);
                int n = 0, cap = 1024;
                while ((c = file_read_byte(vm, f)) >= 0 && c != '\n' && c != 26) {
                    if (c == '\r') {
                        if (file_peek_byte(vm, f) == '\n')
                            file_read_byte(vm, f);
                        break;
                    }
                    if (n >= cap) {
                        cap *= 2;
                        buf = qb_realloc(buf, cap);
                    }
                    buf[n++] = (char)c;
                }
                Val v;
                v.t = T_STR;
                v.s = qs_make(buf, n);
                qb_free(buf);
                store_val(vm, ref->p, ref->rt, ref->rx, &v);
            }
        }
        vm->sp -= 3;
        val_free(prompt);
        return;
    }
    if (prompt->t == T_STR)
        rt_print_str(vm, qs_ptr(prompt->s), qs_len(prompt->s));
    QStr *line;
    if (!read_line(vm, &line)) {
        stop_for_break(vm);
        return;
    }
    if (!(flags & 1))
        rt_print_nl(vm);
    Val v;
    v.t = T_STR;
    v.s = line;
    store_val(vm, ref->p, ref->rt, ref->rx, &v);
    vm->sp -= 2;
    val_free(prompt);
}

/* ------------------------------------------------------------------ READ */
void rt_read(VM *vm)
{
    Val *r = &vm->st[--vm->sp];
    Prog *p = vm->p;
    if (vm->dataptr >= p->ndata) {
        vm_raise(vm, E_OUTOFDATA);
        return;
    }
    QData *d = &p->data[vm->dataptr++];
    const char *s = p->pool + p->strs[2 * d->str];
    int n = d->len;
    Val v;
    if (r->rt == T_STR || r->rt == T_FSTR) {
        v.t = T_STR;
        v.s = qs_make(s, n);
    } else {
        if (d->quoted) {
            vm_raise(vm, E_SYNTAX);
            return;
        }
        if (!parse_field(s, n, T_DBL, &v)) {
            vm_raise(vm, E_SYNTAX);
            return;
        }
    }
    store_val(vm, r->p, r->rt, r->rx, &v);
}

/* ------------------------------------------------------- GET #/PUT # etc */
static int var_size(VM *vm, Val *r) { return r->rt == T_STR ? -1 : type_size(vm->p, r->rt, r->rx); }

void rt_fgetput(VM *vm, Val *a, int put)
{
    QFile *f = get_file(vm, &a[0]);
    if (!f)
        return;
    if (f->mode != FM_RANDOM && f->mode != FM_BINARY) {
        vm_raise(vm, E_BADMODE);
        return;
    }
    int64_t pos;
    if (has(&a[1])) {
        double rv = arg_num(vm, &a[1]);
        if (rv < 1) {
            vm_raise(vm, E_BADRECNUM);
            return;
        }
        if (f->mode == FM_RANDOM) {
            f->lastrec = (int64_t)rv;
            pos = (f->lastrec - 1) * f->reclen;
        } else
            pos = (int64_t)rv - 1;
    } else if (f->mode == FM_RANDOM) {
        f->lastrec++;
        pos = (f->lastrec - 1) * f->reclen;
    } else
        pos = f->pos;
    Val *r = &a[2];
    uint8_t tmp[8];
    uint8_t *data;
    int size;
    QStr *strbuf = 0;
    if (!has(r)) {
        if (f->mode != FM_RANDOM) {
            vm_raise(vm, E_ILLFUNC);
            return;
        }
        data = f->rec;
        size = f->reclen;
        if (put) {
            memset(f->rec, ' ', f->reclen);
            for (int i = 0; i < f->nfield; i++) {
                QStr *s;
                memcpy(&s, f->fields[i].ref, sizeof s);
                int l = qs_len(s) < f->fields[i].len ? qs_len(s) : f->fields[i].len;
                if (l)
                    memcpy(f->rec + f->fields[i].off, s->d, l);
            }
        }
    } else {
        size = var_size(vm, r);
        if (size < 0) {
            /* variable-length string */
            QStr *s;
            memcpy(&s, r->p, sizeof s);
            if (f->mode == FM_BINARY) {
                size = qs_len(s);
                if (put)
                    data = (uint8_t *)qs_ptr(s);
                else {
                    strbuf = qs_new(size);
                    data = (uint8_t *)strbuf->d;
                }
            } else {
                /* RANDOM: two-byte length then the text */
                if (put) {
                    int l = qs_len(s);
                    if (l + 2 > f->reclen) {
                        vm_raise(vm, E_FIELDOVF);
                        return;
                    }
                    uint16_t ll = (uint16_t)l;
                    memset(f->rec, 0, f->reclen);
                    memcpy(f->rec, &ll, 2);
                    if (l)
                        memcpy(f->rec + 2, s->d, l);
                    data = f->rec;
                    size = f->reclen;
                } else {
                    data = f->rec;
                    size = f->reclen;
                }
            }
        } else {
            data = r->p;
            if (f->mode == FM_RANDOM && size > f->reclen) {
                vm_raise(vm, E_BADRECLEN);
                return;
            }
        }
    }
    (void)tmp;
    plat_fseek(f->h, pos);
    if (put) {
        if (size && plat_fwrite(f->h, data, size) != size)
            vm_raise(vm, E_DISKFULL);
        f->pos = pos + size;
    } else {
        int got = size ? plat_fread(f->h, data, size) : 0;
        if (got < 0)
            got = 0;
        f->eofhit = got < size;
        if (got < size)
            memset(data + got, 0, size - got);
        f->pos = pos + size;
        if (!has(r)) {
            for (int i = 0; i < f->nfield; i++) {
                Val v;
                v.t = T_STR;
                v.s = qs_make((char *)f->rec + f->fields[i].off, f->fields[i].len);
                store_val(vm, f->fields[i].ref, T_STR, 0, &v);
            }
        } else if (strbuf) {
            Val v;
            v.t = T_STR;
            v.s = strbuf;
            store_val(vm, r->p, T_STR, 0, &v);
        } else if (var_size(vm, r) < 0) {
            uint16_t ll;
            memcpy(&ll, f->rec, 2);
            if (ll > f->reclen - 2)
                ll = (uint16_t)(f->reclen - 2);
            Val v;
            v.t = T_STR;
            v.s = qs_make((char *)f->rec + 2, ll);
            store_val(vm, r->p, T_STR, 0, &v);
        }
    }
    f->bufn = 0;
    f->bufp = 0;
}

void rt_field(VM *vm, Val *a, int n)
{
    QFile *f = get_file(vm, &a[0]);
    if (!f)
        return;
    if (f->mode != FM_RANDOM) {
        vm_raise(vm, E_BADMODE);
        return;
    }
    int off = 0;
    f->nfield = 0;
    for (int i = 1; i + 1 < n; i += 2) {
        int32_t w;
        if (!arg_int(vm, &a[i], &w))
            return;
        if (off + w > f->reclen) {
            vm_raise(vm, E_FIELDOVF);
            return;
        }
        if (f->nfield < 32) {
            f->fields[f->nfield].ref = a[i + 1].p;
            f->fields[f->nfield].off = off;
            f->fields[f->nfield].len = w;
            f->nfield++;
            Val v;
            v.t = T_STR;
            v.s = qs_new(w);
            memset(v.s->d, ' ', w);
            store_val(vm, a[i + 1].p, T_STR, 0, &v);
        }
        off += w;
    }
}

int rt_file_eof(VM *vm, Val *v)
{
    QFile *f = get_file(vm, v);
    if (!f)
        return 0;
    return at_eof(vm, f) ? -1 : 0;
}

QStr *rt_input_chars(VM *vm, int n, Val *fv)
{
    if (n < 1 || n > 32767) {
        vm_raise(vm, E_ILLFUNC);
        return 0;
    }
    if (fv && has(fv)) {
        QFile *f = get_file(vm, fv);
        if (!f)
            return 0;
        QStr *s = qs_new(n);
        int k = 0;
        if (f->mode == FM_INPUT) {
            for (; k < n; k++) {
                int c = file_read_byte(vm, f);
                if (c < 0)
                    break;
                s->d[k] = (char)c;
            }
        } else {
            plat_fseek(f->h, f->pos);
            k = plat_fread(f->h, s->d, n);
            if (k < 0)
                k = 0;
            f->pos += k;
        }
        if (k < n) {
            qs_unref(s);
            vm_raise(vm, E_PASTEOF);
            return 0;
        }
        return s;
    }
    QStr *s = qs_new(n);
    for (int i = 0; i < n; i++) {
        int k = read_key(vm);
        if (k == KEY_BREAK) {
            qs_unref(s);
            vm_raise(vm, E_BREAK);
            return 0;
        }
        s->d[i] = (char)(k > 255 ? 0 : k);
    }
    return s;
}
