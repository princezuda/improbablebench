/* scanf engine, compiled twice: TCH = char (scanf) and wchar_t (wscanf).
 * Input arrives one character at a time through get/unget callbacks, so the
 * same engine serves strings, streams and the console. */

static int S_FN(core)(const TCH *fmt, crt_getfn get, crt_ungetfn unget, void *ctx, va_list ap)
{
    int assigned = 0, consumed = 0, any_conv = 0;
    int c = 0;
#define GETC() ({ c = get(ctx); if (c != EOF) consumed++; c; })
#define UNGETC() do { if (c != EOF) { unget(c, ctx); consumed--; } } while (0)
    while (*fmt) {
        TCH fc = *fmt;
        if (fc == ' ' || (fc >= 9 && fc <= 13)) {
            while (*fmt == ' ' || (*fmt >= 9 && *fmt <= 13))
                fmt++;
            do
                GETC();
            while (c != EOF && CRT_ISSPACE(c));
            UNGETC();
            continue;
        }
        if (fc != '%') {
            GETC();
            if (c != (int)(u16)fc && !(sizeof(TCH) == 1 && c == (unsigned char)fc)) {
                UNGETC();
                if (c == EOF && !any_conv)
                    return EOF;
                return assigned;
            }
            fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            do
                GETC();
            while (c != EOF && CRT_ISSPACE(c));
            if (c != '%') {
                UNGETC();
                return (c == EOF && !any_conv) ? EOF : assigned;
            }
            fmt++;
            continue;
        }
        int suppress = 0, width = 0, sz = 0, i64 = 0;
        if (*fmt == '*') {
            suppress = 1;
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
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
            } else if (*fmt == 'I' && fmt[1] == '6' && fmt[2] == '4') {
                i64 = 1;
                fmt += 3;
            } else if (*fmt == 'I' && fmt[1] == '3' && fmt[2] == '2') {
                fmt += 3;
            } else
                break;
        }
        TCH conv = *fmt;
        if (!conv)
            break;
        fmt++;
        if (conv == 'n') {
            if (!suppress) {
                void *p = va_arg(ap, void *);
                if (sz == 'h')
                    *(short *)p = (short)consumed;
                else if (i64)
                    *(s64 *)p = consumed;
                else
                    *(int *)p = consumed;
            }
            continue;
        }
        /* everything but %c and %[ skips leading white space */
        if (conv != 'c' && conv != 'C' && conv != '[') {
            do
                GETC();
            while (c != EOF && CRT_ISSPACE(c));
            UNGETC();
        }
        int maxw = width ? width : 0x7FFFFFFF;
        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        case 'p': {
            int base = conv == 'o' ? 8 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : conv == 'i' ? 0 : 10;
            int neg = 0, ndig = 0, n = 0;
            u64 v = 0;
            GETC();
            if (c == '+' || c == '-') {
                neg = c == '-';
                n++;
                if (n < maxw)
                    GETC();
                else
                    c = EOF;
            }
            if (c == '0' && n < maxw && (base == 0 || base == 16)) {
                n++;
                ndig = 1;
                int c2 = n < maxw ? get(ctx) : EOF;
                if (c2 != EOF)
                    consumed++;
                if (c2 == 'x' || c2 == 'X') {
                    base = 16;
                    ndig = 0;
                    n++;
                    c = n < maxw ? GETC() : EOF;
                } else {
                    if (base == 0)
                        base = 8;
                    c = c2;
                }
            } else if (base == 0)
                base = 10;
            for (;;) {
                if (n >= maxw || c == EOF)
                    break;
                int d;
                if (c >= '0' && c <= '9')
                    d = c - '0';
                else if (c >= 'a' && c <= 'f')
                    d = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F')
                    d = c - 'A' + 10;
                else
                    break;
                if (d >= base)
                    break;
                v = v * base + d;
                ndig++;
                n++;
                if (n < maxw)
                    GETC();
                else {
                    c = EOF;
                    break;
                }
            }
            if (c != EOF)
                UNGETC();
            if (!ndig)
                return (c == EOF && !any_conv && n == 0) ? EOF : assigned;
            any_conv = 1;
            if (neg)
                v = (u64)(-(s64)v);
            if (!suppress) {
                void *p = va_arg(ap, void *);
                if (conv == 'p')
                    *(void **)p = (void *)(u32)v;
                else if (i64)
                    *(u64 *)p = v;
                else if (sz == 'h')
                    *(unsigned short *)p = (unsigned short)v;
                else
                    *(u32 *)p = (u32)v;
                assigned++;
            }
            break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            char buf[512];
            int n = 0, digits = 0, seen_point = 0;
            GETC();
            if ((c == '+' || c == '-') && n < maxw) {
                buf[n++] = (char)c;
                GETC();
            }
            while (c != EOF && n < maxw && n < 500) {
                if (c >= '0' && c <= '9') {
                    digits++;
                    buf[n++] = (char)c;
                } else if (c == '.' && !seen_point) {
                    seen_point = 1;
                    buf[n++] = '.';
                } else
                    break;
                GETC();
            }
            if (digits && (c == 'e' || c == 'E') && n < maxw) {
                int save = n;
                buf[n++] = 'e';
                GETC();
                if ((c == '+' || c == '-') && n < maxw) {
                    buf[n++] = (char)c;
                    GETC();
                }
                int ed = 0;
                while (c != EOF && c >= '0' && c <= '9' && n < maxw && n < 500) {
                    buf[n++] = (char)c;
                    ed++;
                    GETC();
                }
                if (!ed)
                    n = save;   /* "1e" reads as 1; the e is lost, as in the original */
            }
            if (c != EOF)
                UNGETC();
            if (!digits)
                return (c == EOF && !any_conv && n == 0) ? EOF : assigned;
            any_conv = 1;
            buf[n] = 0;
            int re;
            double d = crt_strtod(buf, NULL, &re);
            if (!suppress) {
                void *p = va_arg(ap, void *);
                if (sz == 'l' || sz == 'L')
                    *(double *)p = d;
                else
                    *(float *)p = (float)d;
                assigned++;
            }
            break;
        }
        case 'c':
        case 'C':
        case 's':
        case 'S':
        case '[': {
            int wide;
#ifdef SCAN_WIDE
            wide = (conv == 'S' || conv == 'C') ? sz == 'l' : sz != 'h';
#else
            wide = (conv == 'S' || conv == 'C') ? sz != 'h' : sz == 'l';
#endif
            unsigned char set[8192];
            int invert = 0;
            if (conv == '[') {
                memset(set, 0, sizeof set);
                if (*fmt == '^') {
                    invert = 1;
                    fmt++;
                }
                const TCH *start = fmt;
                if (*fmt == ']') {
                    set[']' >> 3] |= 1 << (']' & 7);
                    fmt++;
                }
                while (*fmt && *fmt != ']') {
                    unsigned a = (u16)*fmt;
                    if (fmt[1] == '-' && fmt[2] && fmt[2] != ']') {
                        unsigned b = (u16)fmt[2];
                        if (a > b) {
                            unsigned t = a;
                            a = b;
                            b = t;
                        }
                        for (unsigned k = a; k <= b; k++)
                            set[k >> 3] |= 1 << (k & 7);
                        fmt += 3;
                    } else {
                        set[a >> 3] |= 1 << (a & 7);
                        fmt++;
                    }
                }
                (void)start;
                if (*fmt == ']')
                    fmt++;
            }
            if ((conv == 'c' || conv == 'C') && !width)
                maxw = 1;
            void *dst = suppress ? NULL : va_arg(ap, void *);
            int n = 0;
            for (;;) {
                if (n >= maxw)
                    break;
                GETC();
                if (c == EOF)
                    break;
                if (conv == 's' || conv == 'S') {
                    if (CRT_ISSPACE(c)) {
                        UNGETC();
                        break;
                    }
                } else if (conv == '[') {
                    unsigned k = (unsigned)c & 0xFFFF;
                    int in = (set[k >> 3] >> (k & 7)) & 1;
                    if (in == invert) {
                        UNGETC();
                        break;
                    }
                }
                if (dst) {
                    if (wide)
                        ((wchar_t *)dst)[n] = (wchar_t)c;
                    else
                        ((char *)dst)[n] = (char)c;
                }
                n++;
            }
            if (!n)
                return (c == EOF && !any_conv) ? EOF : assigned;
            if ((conv == 'c' || conv == 'C') && n < maxw && c == EOF) {
                /* a short %Nc still counts in the original runtime */
            }
            any_conv = 1;
            if (dst) {
                if (conv != 'c' && conv != 'C') {
                    if (wide)
                        ((wchar_t *)dst)[n] = 0;
                    else
                        ((char *)dst)[n] = 0;
                }
                assigned++;
            }
            break;
        }
        default:
            return assigned;
        }
    }
#undef GETC
#undef UNGETC
    return assigned;
}
