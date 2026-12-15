/* printf engine, compiled twice: TCH = char (printf family) and
 * TCH = wchar_t (wprintf family). Included by printf.c only.
 *
 * Visual C++ conventions reproduced here: three-digit exponents, the
 * 1.#INF / 1.#IND / 1.#QNAN spellings rounded as if they were digits, at
 * most 17 significant digits carried (the rest print as zeros), half-up
 * rounding of the decimal digit string, %p as eight upper-case digits, the
 * I64/I32/w size prefixes, and %S/%C naming the "other" character width. */

typedef struct {
    struct crt_out *o;
    TCH buf[256];
    int n;
} E_FN(emit_t);

static void E_FN(flush)(E_FN(emit_t) *e)
{
    if (e->n) {
        if (e->o->put(e->o, e->buf, e->n) < 0)
            e->o->error = 1;
        e->n = 0;
    }
}

static inline void E_FN(ch)(E_FN(emit_t) *e, int c)
{
    e->buf[e->n++] = (TCH)c;
    e->o->count++;
    if (e->n == 256)
        E_FN(flush)(e);
}

static void E_FN(rep)(E_FN(emit_t) *e, int c, int n)
{
    while (n-- > 0)
        E_FN(ch)(e, c);
}

/* emit n chars of a narrow string */
static void E_FN(nstr)(E_FN(emit_t) *e, const char *s, int n)
{
    for (int i = 0; i < n; i++)
        E_FN(ch)(e, (unsigned char)s[i]);
}

/* emit n chars of a wide string */
static void E_FN(wstr)(E_FN(emit_t) *e, const wchar_t *s, int n)
{
    for (int i = 0; i < n; i++) {
#ifdef FMT_WIDE
        E_FN(ch)(e, s[i]);
#else
        E_FN(ch)(e, s[i] < 256 ? (int)s[i] : '?');
#endif
    }
}

/* round the digit/special string s (length len) to keep n chars; returns 1
 * if the rounding carried into a new leading digit */
static int E_FN(round_str)(char *s, int len, int n)
{
    if (n < 0 || n >= len)
        return 0;
    if (s[n] < '5')
        return 0;
    int i = n - 1;
    while (i >= 0 && s[i] == '9') {
        s[i] = '0';
        i--;
    }
    if (i >= 0) {
        s[i]++;
        return 0;
    }
    return 1;
}

#define FL_LEFT 1
#define FL_PLUS 2
#define FL_SPACE 4
#define FL_ALT 8
#define FL_ZERO 16
#define FL_NEG 32

/* build the text of a floating point conversion (without sign) into out;
 * returns its length. conv is e, E, f, g or G. */
static int E_FN(fltfmt)(double v, int conv, int prec, int flags, char *out, int *neg)
{
    struct crt_dec d;
    char man[420];
    int mlen, decpt;
    crt_double_to_dec(v, &d);
    *neg = d.neg;
    if (d.special) {
        const char *t = d.special == 1 ? "1#INF" : d.special == 2 ? "1#QNAN" : d.special == 3 ? "1#SNAN" : "1#IND";
        mlen = strlen(t);
        memcpy(man, t, mlen);
        decpt = 1;
    } else {
        if (d.ndig > 17)
            crt_dec_round(&d, 17);
        mlen = d.ndig;
        memcpy(man, d.dig, mlen);
        decpt = d.exp10;
    }
    int upper = conv == 'E' || conv == 'G';
    int lc = conv | 0x20;
    if (prec < 0)
        prec = 6;
    if (prec > 380)
        prec = 380;
    int gstrip = 0;
    if (lc == 'g') {
        if (prec == 0)
            prec = 1;
        /* round to prec significant digits to learn the exponent */
        char tmp[420];
        memcpy(tmp, man, mlen);
        int dp = decpt;
        if (E_FN(round_str)(tmp, mlen, prec))
            dp++;
        int mag = d.special ? 0 : dp - 1;
        if (mag < -4 || mag >= prec) {
            lc = 'e';
            prec = prec - 1;
        } else {
            lc = 'f';
            prec = prec - dp;
            if (prec < 0)
                prec = 0;
        }
        gstrip = !(flags & FL_ALT);
    }
    /* digits kept: e -> prec+1, f -> decpt+prec */
    int keep = lc == 'e' ? prec + 1 : decpt + prec;
    char digs[820];
    int nd;
    if (keep < 0) {
        /* too small to show: all zeros */
        nd = 0;
    } else {
        int carry = 0;
        if (keep < mlen)
            carry = E_FN(round_str)(man, mlen, keep);
        if (carry) {
            digs[0] = '1';
            nd = 1;
            decpt++;
            if (lc == 'f')
                keep++;
            for (; nd < keep && nd < 800; nd++)
                digs[nd] = '0';
        } else {
            nd = 0;
            for (; nd < keep && nd < 800; nd++)
                digs[nd] = nd < mlen ? man[nd] : '0';
        }
    }
    int p = 0;
    if (lc == 'e') {
        if (nd == 0)
            digs[nd++] = '0';
        out[p++] = digs[0];
        int frac = nd - 1;
        if (gstrip)
            while (frac > 0 && digs[frac] == '0')
                frac--;
        if (frac > 0 || (flags & FL_ALT))
            out[p++] = '.';
        for (int i = 1; i <= frac; i++)
            out[p++] = digs[i];
        int ex = decpt - 1;
        out[p++] = upper ? 'E' : 'e';
        out[p++] = ex < 0 ? '-' : '+';
        if (ex < 0)
            ex = -ex;
        if (ex >= 1000)
            out[p++] = '0' + ex / 1000;
        out[p++] = '0' + ex / 100 % 10;
        out[p++] = '0' + ex / 10 % 10;
        out[p++] = '0' + ex % 10;
        return p;
    }
    /* fixed */
    int fracdigits = prec;
    if (decpt > 0) {
        for (int i = 0; i < decpt; i++)
            out[p++] = i < nd ? digs[i] : '0';
    } else
        out[p++] = '0';
    char fr[420];
    int fl = 0;
    for (int i = 0; i < fracdigits; i++) {
        int idx = decpt + i;    /* position in digs */
        fr[fl++] = (idx >= 0 && idx < nd) ? digs[idx] : '0';
    }
    if (gstrip)
        while (fl > 0 && fr[fl - 1] == '0')
            fl--;
    if (fl > 0 || (flags & FL_ALT))
        out[p++] = '.';
    memcpy(out + p, fr, fl);
    p += fl;
    return p;
}

static int E_FN(core)(struct crt_out *o, const TCH *fmt, va_list ap)
{
    E_FN(emit_t) e;
    e.o = o;
    e.n = 0;
    o->count = 0;
    o->error = 0;
    while (*fmt) {
        if (*fmt != '%') {
            const TCH *s = fmt;
            while (*fmt && *fmt != '%')
                fmt++;
            for (; s < fmt; s++)
                E_FN(ch)(&e, *s);
            continue;
        }
        const TCH *start = fmt;
        fmt++;
        int flags = 0, width = 0, prec = -1;
        for (;; fmt++) {
            if (*fmt == '-')
                flags |= FL_LEFT;
            else if (*fmt == '+')
                flags |= FL_PLUS;
            else if (*fmt == ' ')
                flags |= FL_SPACE;
            else if (*fmt == '#')
                flags |= FL_ALT;
            else if (*fmt == '0')
                flags |= FL_ZERO;
            else
                break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                flags |= FL_LEFT;
                width = -width;
            }
            fmt++;
        } else
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                if (prec < 0)
                    prec = -1;
                fmt++;
            } else
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
        }
        /* size: 0 default, 'h' short, 'l' long, 'L' long double, 'q' 64-bit, 'w' wide */
        int sz = 0, i64 = 0;
        for (;;) {
            if (*fmt == 'h') {
                sz = 'h';
                fmt++;
            } else if (*fmt == 'l') {
                fmt++;
                if (*fmt == 'l') {
                    i64 = 1;
                    fmt++;
                } else
                    sz = 'l';
            } else if (*fmt == 'L') {
                sz = 'L';
                fmt++;
            } else if (*fmt == 'w') {
                sz = 'l';
                fmt++;
            } else if (*fmt == 'I') {
                if (fmt[1] == '6' && fmt[2] == '4') {
                    i64 = 1;
                    fmt += 3;
                } else if (fmt[1] == '3' && fmt[2] == '2') {
                    fmt += 3;
                } else
                    fmt++;      /* I alone: pointer sized */
            } else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') {
                if (*fmt == 'j')
                    i64 = 1;
                fmt++;
            } else
                break;
        }
        int conv = *fmt;
        if (!conv)
            break;
        fmt++;
        char text[900];
        int tlen = 0;
        const char *prefix = "";
        int plen = 0;
        int neg = 0;
        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        case 'p': {
            u64 uv;
            int radix = 10, up = 0, is_signed = conv == 'd' || conv == 'i';
            if (conv == 'p') {
                uv = (u32)va_arg(ap, void *);
                prec = 8;
                up = 1;
                radix = 16;
                flags &= ~FL_ZERO;
            } else if (i64) {
                uv = va_arg(ap, u64);
            } else {
                u32 v = va_arg(ap, u32);
                if (sz == 'h')
                    v = is_signed ? (u32)(s32)(short)v : (u32)(unsigned short)v;
                uv = is_signed ? (u64)(s64)(s32)v : (u64)v;
            }
            if (is_signed && (s64)uv < 0) {
                neg = 1;
                uv = (u64)(-(s64)uv);
            }
            if (conv == 'o')
                radix = 8;
            else if (conv == 'x' || conv == 'X') {
                radix = 16;
                up = conv == 'X';
                if ((flags & FL_ALT) && uv) {
                    prefix = up ? "0X" : "0x";
                    plen = 2;
                }
            }
            const char *dg = up ? "0123456789ABCDEF" : "0123456789abcdef";
            char tmp[70];
            int n = 0;
            if (radix == 10 && uv <= 0xFFFFFFFFu) {
                u32 w = (u32)uv;
                while (w) {
                    tmp[n++] = '0' + w % 10;
                    w /= 10;
                }
            } else {
                while (uv) {
                    unsigned r;
                    if (radix == 10) {
                        u64 q = uv / 10;
                        r = (unsigned)(uv - q * 10);
                        uv = q;
                    } else {
                        r = (unsigned)(uv & (radix - 1));
                        uv >>= radix == 16 ? 4 : 3;
                    }
                    tmp[n++] = dg[r];
                }
            }
            if (prec < 0)
                prec = 1;
            else
                flags &= ~FL_ZERO;
            while (n < prec && n < 64)
                tmp[n++] = '0';
            if (conv == 'o' && (flags & FL_ALT) && (n == 0 || tmp[n - 1] != '0'))
                tmp[n++] = '0';
            for (int i = 0; i < n; i++)
                text[i] = tmp[n - 1 - i];
            tlen = n;
            if (is_signed) {
                if (neg) {
                    prefix = "-";
                    plen = 1;
                } else if (flags & FL_PLUS) {
                    prefix = "+";
                    plen = 1;
                } else if (flags & FL_SPACE) {
                    prefix = " ";
                    plen = 1;
                }
            }
            goto emit_text;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            double v = va_arg(ap, double);
            if (conv == 'a' || conv == 'A') {
                /* hexadecimal floating point (later runtimes); kept simple */
                u64 bits;
                memcpy(&bits, &v, 8);
                neg = (int)(bits >> 63);
                int ex = (int)((bits >> 52) & 0x7FF);
                u64 fr = bits & 0xFFFFFFFFFFFFFULL;
                const char *hx = conv == 'A' ? "0123456789ABCDEF" : "0123456789abcdef";
                int p = 0;
                text[p++] = '0';
                text[p++] = conv == 'A' ? 'X' : 'x';
                text[p++] = ex ? '1' : '0';
                int e2 = ex ? ex - 1023 : (fr ? -1022 : 0);
                int nd = 13;
                if (prec >= 0 && prec < 13) {
                    int sh = (13 - prec) * 4;
                    u64 half = 1ULL << (sh - 1);
                    u64 low = fr & ((1ULL << sh) - 1);
                    fr >>= sh;
                    if (low > half || (low == half && (fr & 1)))
                        fr++;
                    fr <<= sh;
                    nd = prec;
                } else {
                    while (nd > 0 && !((fr >> ((13 - nd) * 4)) & 0xF))
                        nd--;
                    if (prec > 13)
                        nd = 13;
                }
                if (nd > 0 || (flags & FL_ALT))
                    text[p++] = '.';
                for (int i = 0; i < nd; i++)
                    text[p++] = hx[(fr >> ((12 - i) * 4)) & 0xF];
                if (prec > 13)
                    for (int i = 13; i < prec && p < 800; i++)
                        text[p++] = '0';
                text[p++] = conv == 'A' ? 'P' : 'p';
                text[p++] = e2 < 0 ? '-' : '+';
                if (e2 < 0)
                    e2 = -e2;
                char t2[8];
                int k = 0;
                do {
                    t2[k++] = '0' + e2 % 10;
                    e2 /= 10;
                } while (e2);
                while (k)
                    text[p++] = t2[--k];
                tlen = p;
            } else
                tlen = E_FN(fltfmt)(v, conv, prec, flags, text, &neg);
            if (neg) {
                prefix = "-";
                plen = 1;
            } else if (flags & FL_PLUS) {
                prefix = "+";
                plen = 1;
            } else if (flags & FL_SPACE) {
                prefix = " ";
                plen = 1;
            }
            goto emit_text;
        }
        case 'c':
        case 'C': {
            int wide;
#ifdef FMT_WIDE
            wide = conv == 'c' ? sz != 'h' : sz == 'l';
#else
            wide = conv == 'C' ? sz != 'h' : sz == 'l';
#endif
            int c = va_arg(ap, int);
            if (!(flags & FL_LEFT))
                E_FN(rep)(&e, (flags & FL_ZERO) ? '0' : ' ', width - 1);
            if (wide) {
                wchar_t wc = (wchar_t)c;
                E_FN(wstr)(&e, &wc, 1);
            } else {
                char nc = (char)c;
                E_FN(nstr)(&e, &nc, 1);
            }
            if (flags & FL_LEFT)
                E_FN(rep)(&e, ' ', width - 1);
            break;
        }
        case 's':
        case 'S': {
            int wide;
#ifdef FMT_WIDE
            wide = conv == 's' ? sz != 'h' : sz == 'l';
#else
            wide = conv == 'S' ? sz != 'h' : sz == 'l';
#endif
            void *pv = va_arg(ap, void *);
            int n = 0;
            if (wide) {
                const wchar_t *s = pv ? (const wchar_t *)pv : (const wchar_t *)L"(null)";
                while (s[n] && (prec < 0 || n < prec))
                    n++;
                if (!(flags & FL_LEFT))
                    E_FN(rep)(&e, (flags & FL_ZERO) ? '0' : ' ', width - n);
                E_FN(wstr)(&e, s, n);
            } else {
                const char *s = pv ? (const char *)pv : "(null)";
                while (s[n] && (prec < 0 || n < prec))
                    n++;
                if (!(flags & FL_LEFT))
                    E_FN(rep)(&e, (flags & FL_ZERO) ? '0' : ' ', width - n);
                E_FN(nstr)(&e, s, n);
            }
            if (flags & FL_LEFT)
                E_FN(rep)(&e, ' ', width - n);
            break;
        }
        case 'Z': {
            /* ANSI_STRING / UNICODE_STRING counted strings */
            struct { unsigned short len, max; void *buf; } *cs = va_arg(ap, void *);
            int wide = sz == 'l';
            int n = 0;
            if (!cs || !cs->buf) {
                if (!(flags & FL_LEFT))
                    E_FN(rep)(&e, ' ', width - 6);
                E_FN(nstr)(&e, "(null)", 6);
                n = 6;
            } else if (wide) {
                n = cs->len / 2;
                if (prec >= 0 && n > prec)
                    n = prec;
                if (!(flags & FL_LEFT))
                    E_FN(rep)(&e, ' ', width - n);
                E_FN(wstr)(&e, (const wchar_t *)cs->buf, n);
            } else {
                n = cs->len;
                if (prec >= 0 && n > prec)
                    n = prec;
                if (!(flags & FL_LEFT))
                    E_FN(rep)(&e, ' ', width - n);
                E_FN(nstr)(&e, (const char *)cs->buf, n);
            }
            if (flags & FL_LEFT)
                E_FN(rep)(&e, ' ', width - n);
            break;
        }
        case 'n': {
            void *p = va_arg(ap, void *);
            if (p) {
                if (sz == 'h')
                    *(short *)p = (short)o->count;
                else if (i64)
                    *(s64 *)p = o->count;
                else
                    *(int *)p = o->count;
            }
            break;
        }
        case '%':
            E_FN(ch)(&e, '%');
            break;
        default:
            /* unknown conversion: the runtime prints the character itself */
            (void)start;
            E_FN(ch)(&e, conv);
            break;
        }
        continue;
    emit_text: {
            int total = plen + tlen;
            if (!(flags & FL_LEFT) && !(flags & FL_ZERO))
                E_FN(rep)(&e, ' ', width - total);
            E_FN(nstr)(&e, prefix, plen);
            if (!(flags & FL_LEFT) && (flags & FL_ZERO))
                E_FN(rep)(&e, '0', width - total);
            E_FN(nstr)(&e, text, tlen);
            if (flags & FL_LEFT)
                E_FN(rep)(&e, ' ', width - total);
        }
    }
    E_FN(flush)(&e);
    return o->error ? -1 : o->count;
}

#undef FL_LEFT
#undef FL_PLUS
#undef FL_SPACE
#undef FL_ALT
#undef FL_ZERO
#undef FL_NEG
