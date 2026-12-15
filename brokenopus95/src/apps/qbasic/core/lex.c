/* Tokenizer: one source line at a time. */
#include "qb.h"

static const char *const kwnames[KW_COUNT] = {
    "",
#define KW(id, name) name,
#include "keywords.h"
#undef KW
};

const char *kw_name(int kw) { return kw > 0 && kw < KW_COUNT ? kwnames[kw] : ""; }

/* keywords bucketed by first letter for a quick lookup */
static short kwfirst[27], kwlast[27];
static int kwinit;

static void kw_setup(void)
{
    for (int i = 0; i < 27; i++)
        kwfirst[i] = -1;
    for (int k = 1; k < KW_COUNT; k++) {
        int b = kwnames[k][0] - 'A';
        if (kwfirst[b] < 0)
            kwfirst[b] = (short)k;
        kwlast[b] = (short)k;
    }
    kwinit = 1;
}

int kw_lookup(const char *s, int len)
{
    if (!kwinit)
        kw_setup();
    if (len <= 0 || !qb_isalpha((unsigned char)s[0]))
        return 0;
    int b = qb_toupper((unsigned char)s[0]) - 'A';
    if (kwfirst[b] < 0)
        return 0;
    for (int k = kwfirst[b]; k <= kwlast[b]; k++) {
        const char *n = kwnames[k];
        int i = 0;
        for (; i < len; i++)
            if (!n[i] || qb_toupper((unsigned char)s[i]) != n[i])
                break;
        if (i == len && !n[i])
            return k;
    }
    return 0;
}

static int is_suffix(int c) { return c == '%' || c == '&' || c == '!' || c == '#' || c == '$'; }

/* scan an identifier or keyword starting at p[0] (a letter); returns length,
 * sets *kw and *suffix */
static int scan_word(const char *p, int n, int *kw, int *suffix)
{
    int i = 1;
    while (i < n && (qb_isalnum((unsigned char)p[i]) || p[i] == '.' || p[i] == '_'))
        i++;
    *suffix = 0;
    *kw = 0;
    int base = i;
    if (i < n && is_suffix(p[i])) {
        if (p[i] == '$') {
            int k = kw_lookup(p, i + 1);
            if (k) {
                *kw = k;
                return i + 1;
            }
        }
        /* a keyword with a numeric suffix is not a keyword (e.g. FIX% is not) */
        *suffix = p[i];
        i++;
    }
    if (!*suffix) {
        int k = kw_lookup(p, base);
        if (k) {
            *kw = k;
            return base;
        }
        /* keywords may be followed directly by a dotted tail only as names */
    } else {
        /* INT%, LEN& etc. are names */
    }
    return i;
}

/* extent of a numeric literal starting at p */
static int scan_number(const char *p, int n)
{
    int i = 0;
    if (p[0] == '&') {
        i = 1;
        if (i < n && (qb_toupper(p[i]) == 'H')) {
            i++;
            while (i < n && (qb_isdigit(p[i]) || (qb_toupper(p[i]) >= 'A' && qb_toupper(p[i]) <= 'F')))
                i++;
        } else {
            if (i < n && qb_toupper(p[i]) == 'O')
                i++;
            while (i < n && p[i] >= '0' && p[i] <= '7')
                i++;
        }
        if (i < n && (p[i] == '&' || p[i] == '%'))
            i++;
        return i;
    }
    while (i < n && qb_isdigit(p[i]))
        i++;
    if (i < n && p[i] == '.') {
        i++;
        while (i < n && qb_isdigit(p[i]))
            i++;
    }
    if (i < n && (qb_toupper(p[i]) == 'E' || qb_toupper(p[i]) == 'D')) {
        int j = i + 1;
        if (j < n && (p[j] == '+' || p[j] == '-'))
            j++;
        if (j < n && qb_isdigit(p[j])) {
            while (j < n && qb_isdigit(p[j]))
                j++;
            i = j;
        } else if (j >= n || !qb_isalpha(p[j])) {
            /* "1E" alone */
            if (!(j < n && (p[j] == '+' || p[j] == '-')))
                i = j;
        }
    }
    if (i < n && (p[i] == '!' || p[i] == '#' || p[i] == '%' || p[i] == '&'))
        i++;
    return i;
}

int lex_line(const char *line, int len, Tok *toks, int max, char *err, int errmax)
{
    int nt = 0, i = 0;
    int after_data = 0;
    if (err)
        err[0] = 0;
    while (i < len) {
        char c = line[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 26) {
            i++;
            continue;
        }
        if (nt >= max - 2) {
            if (err)
                qb_strlcpy(err, "Line too long", errmax);
            break;
        }
        Tok *t = &toks[nt];
        memset(t, 0, sizeof *t);
        t->col = i;
        t->s = line + i;
        if (after_data) {
            /* DATA: raw text up to an unquoted colon */
            int j = i, q = 0;
            while (j < len && (q || line[j] != ':')) {
                if (line[j] == '"')
                    q = !q;
                j++;
            }
            t->k = TK_DATA;
            t->len = j - i;
            t->endcol = j;
            nt++;
            i = j;
            after_data = 0;
            continue;
        }
        if (c == '\'') {
            t->k = TK_REM;
            t->s = line + i + 1;
            t->len = len - i - 1;
            t->endcol = len;
            nt++;
            break;
        }
        if (c == '"') {
            int j = i + 1;
            while (j < len && line[j] != '"')
                j++;
            t->k = TK_STR;
            t->s = line + i + 1;
            t->len = j - i - 1;
            i = j < len ? j + 1 : j;
            t->endcol = i;
            nt++;
            continue;
        }
        if (qb_isdigit(c) || (c == '.' && i + 1 < len && qb_isdigit(line[i + 1])) ||
            (c == '&' && i + 1 < len && (qb_toupper(line[i + 1]) == 'H' || qb_toupper(line[i + 1]) == 'O' ||
                                         (line[i + 1] >= '0' && line[i + 1] <= '7')))) {
            int n = scan_number(line + i, len - i);
            int used, ty;
            int litn = n;
            char sfx = line[i + n - 1];
            int hassfx = c != '&' && (sfx == '!' || sfx == '#' || sfx == '%' || sfx == '&');
            if (hassfx)
                litn--;
            t->k = TK_NUM;
            t->num = parse_number(line + i, litn, &used, &ty);
            t->ntype = ty;
            if (hassfx)
                t->ntype = sfx == '!' ? T_SNG : sfx == '#' ? T_DBL : sfx == '%' ? T_INT : T_LNG;
            t->len = n;
            i += n;
            t->endcol = i;
            nt++;
            continue;
        }
        if (qb_isalpha(c)) {
            int kw, sfx;
            int n = scan_word(line + i, len - i, &kw, &sfx);
            t->len = n;
            if (kw == KW_REM) {
                t->k = TK_REM;
                t->kw = KW_REM;
                t->s = line + i + 3;
                t->len = len - i - 3;
                t->endcol = len;
                nt++;
                break;
            }
            if (kw) {
                t->k = TK_KW;
                t->kw = kw;
                if (kw == KW_DATA)
                    after_data = 1;
            } else {
                t->k = TK_ID;
                t->suffix = sfx;
            }
            i += n;
            t->endcol = i;
            nt++;
            continue;
        }
        if (c == '?') {
            t->k = TK_KW;
            t->kw = KW_PRINT;
            t->len = 1;
            i++;
            t->endcol = i;
            nt++;
            continue;
        }
        t->k = TK_OP;
        t->op = (unsigned char)c;
        t->len = 1;
        if (i + 1 < len) {
            char d = line[i + 1];
            if ((c == '<' && d == '=') || (c == '=' && d == '<'))
                t->op = OPC_LE;
            else if ((c == '>' && d == '=') || (c == '=' && d == '>'))
                t->op = OPC_GE;
            else if ((c == '<' && d == '>') || (c == '>' && d == '<'))
                t->op = OPC_NE;
            if (t->op >= 256)
                t->len = 2;
        }
        i += t->len;
        t->endcol = i;
        nt++;
    }
    memset(&toks[nt], 0, sizeof toks[nt]);
    toks[nt].k = TK_EOL;
    toks[nt].col = len;
    toks[nt].s = line + len;
    return nt + 1;
}

/* Rewrites a line with keywords in capitals (strings, comments, DATA and
 * names are left alone). Returns the output length. */
int lex_capitalize(const char *in, int len, char *out, int outmax)
{
    int i = 0, k = 0, data = 0;
    int start = 1, first = 0;   /* at the start of a statement; its first keyword */
    while (i < len && k < outmax - 1) {
        char c = in[i];
        if (c == ' ' || c == '\t') {
            out[k++] = c;
            i++;
            continue;
        }
        if (c == ':' && !data) {
            out[k++] = c;
            i++;
            start = 1;
            first = 0;
            continue;
        }
        if (c == '?' && start && !data) {
            /* "?" is shorthand for PRINT and is written out in full */
            static const char pr[] = "PRINT";
            for (int j = 0; pr[j] && k < outmax - 1; j++)
                out[k++] = pr[j];
            if (i + 1 < len && in[i + 1] != ' ' && k < outmax - 1)
                out[k++] = ' ';
            i++;
            start = 0;
            first = KW_PRINT;
            continue;
        }
        int was_start = start;
        start = 0;
        if (data) {
            if (c == '"') {
                out[k++] = c;
                i++;
                while (i < len && in[i] != '"' && k < outmax - 1)
                    out[k++] = in[i++];
                if (i < len && k < outmax - 1)
                    out[k++] = in[i++];
                continue;
            }
            if (c == ':')
                data = 0;
            out[k++] = c;
            i++;
            continue;
        }
        if (c == '\'') {
            while (i < len && k < outmax - 1)
                out[k++] = in[i++];
            break;
        }
        if (c == '"') {
            out[k++] = c;
            i++;
            while (i < len && in[i] != '"' && k < outmax - 1)
                out[k++] = in[i++];
            if (i < len && k < outmax - 1)
                out[k++] = in[i++];
            continue;
        }
        if (qb_isdigit(c) || (c == '&' && i + 1 < len && qb_isalnum(in[i + 1]))) {
            int n = c == '&' ? scan_number(in + i, len - i) : 0;
            if (!n) {
                n = 1;
                while (i + n < len && (qb_isalnum(in[i + n]) || in[i + n] == '.'))
                    n++;
            }
            for (int j = 0; j < n && k < outmax - 1; j++) {
                char ch = in[i + j];
                /* hex digits and exponent letters in capitals, like the classic editor */
                out[k++] = (char)qb_toupper((unsigned char)ch);
            }
            i += n;
            continue;
        }
        if (qb_isalpha(c)) {
            int kw, sfx;
            int n = scan_word(in + i, len - i, &kw, &sfx);
            if (kw) {
                const char *kn = kw_name(kw);
                for (int j = 0; j < n && k < outmax - 1; j++)
                    out[k++] = kn[j] ? kn[j] : in[i + j];
                i += n;
                if (kw == KW_REM) {
                    while (i < len && k < outmax - 1)
                        out[k++] = in[i++];
                    break;
                }
                if (kw == KW_DATA)
                    data = 1;
                if (was_start)
                    first = kw;
                if (kw == KW_THEN || kw == KW_ELSE)
                    start = 1, first = 0;
                continue;
            }
            /* the B and BF options of LINE are words, not variables */
            int prev = k;
            while (prev > 0 && out[prev - 1] == ' ')
                prev--;
            int box = first == KW_LINE && prev > 0 && out[prev - 1] == ',' && !sfx &&
                      (n == 1 || n == 2) && qb_toupper((unsigned char)in[i]) == 'B' &&
                      (n == 1 || qb_toupper((unsigned char)in[i + 1]) == 'F');
            for (int j = 0; j < n && k < outmax - 1; j++)
                out[k++] = box ? (char)qb_toupper((unsigned char)in[i + j]) : in[i + j];
            i += n;
            continue;
        }
        out[k++] = c;
        i++;
    }
    out[k] = 0;
    return k;
}
