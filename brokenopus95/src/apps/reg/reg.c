/*
 * REG.EXE - the console registry tool.
 *
 *   reg query   KEY [/v name | /ve] [/s]
 *   reg add     KEY [/v name | /ve] [/t type] [/d data] [/s sep] [/f]
 *   reg delete  KEY [/v name | /ve | /va] [/f]
 *   reg export  KEY file [/y]            REGEDIT4 text
 *   reg import  file                     REGEDIT4 or version 5 (UTF-16) text
 *   reg save    KEY file                 binary hive file
 *   reg restore KEY file
 *   reg load    KEY file                 KEY is HKLM\name or HKU\name
 *   reg unload  KEY
 *   reg flush
 *
 * KEY is ROOT\subkey with ROOT one of HKLM, HKCU, HKCR, HKU, HKCC, HKDD or
 * the long HKEY_ names. Output goes to the console; when there is none it
 * goes to APP.LOG instead, and /log sends a copy there as well. The exit
 * code is 0 on success and 1 on failure.
 */
#include <windows.h>
#include "sys.h"

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);
int rtl_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

/* ------------------------------------------------------------------ output */
static int log_copy, console_ok = 1;
static char line[4096];
static int linelen;

static void flush_line(int force)
{
    if (!linelen && !force)
        return;
    line[linelen] = 0;
    if (log_copy || !console_ok)
        OutputDebugStringA(line);
    linelen = 0;
}

static void out_raw(const char *s, int n)
{
    if (console_ok) {
        DWORD w;
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == INVALID_HANDLE_VALUE || !WriteFile(h, s, n, &w, NULL))
            console_ok = 0;
    }
    for (int i = 0; i < n; i++) {
        if (s[i] == '\n') {
            flush_line(1);
            continue;
        }
        if (s[i] == '\r')
            continue;
        if (linelen < (int)sizeof line - 1)
            line[linelen++] = s[i];
    }
}

static void out(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = rtl_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1)
        n = sizeof buf - 1;
    out_raw(buf, n);
}

static int fail(const char *msg)
{
    out("ERROR: %s\r\n", msg);
    return 1;
}

static int fail_rc(LONG rc)
{
    switch (rc) {
    case ERROR_FILE_NOT_FOUND:
        return fail("The system was unable to find the specified registry key or value.");
    case ERROR_ACCESS_DENIED:
        return fail("Access is denied.");
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return fail("The file already exists.");
    case ERROR_INVALID_PARAMETER:
        return fail("Invalid parameter.");
    case ERROR_BADDB:
    case 1017:
        return fail("The file is not a valid registry file.");
    default: {
        char m[64];
        rtl_snprintf(m, sizeof m, "The operation failed (error %ld).", rc);
        return fail(m);
    }
    }
}

/* ------------------------------------------------------------------ small helpers */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int ieq(const char *a, const char *b)
{
    while (*a && up((u8)*a) == up((u8)*b)) a++, b++;
    return !*a && !*b;
}
static int nieq(const char *a, const char *b, int n)
{
    for (; n > 0; n--, a++, b++)
        if (up((u8)*a) != up((u8)*b))
            return 0;
    return 1;
}
static void *zalloc(DWORD n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
static void zfree(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* decimal, or hex with 0x */
static int parse_u32(const char *s, DWORD *v)
{
    DWORD r = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (!*s)
            return 0;
        for (; *s; s++) {
            int h = hexval(*s);
            if (h < 0)
                return 0;
            r = r * 16 + h;
        }
    } else {
        if (!*s)
            return 0;
        for (; *s; s++) {
            if (*s < '0' || *s > '9')
                return 0;
            r = r * 10 + (*s - '0');
        }
    }
    *v = r;
    return 1;
}

/* ------------------------------------------------------------------ key names */
static const struct { const char *s, *l; HKEY k; } roots[] = {
    { "HKLM", "HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE }, { "HKCU", "HKEY_CURRENT_USER", HKEY_CURRENT_USER },
    { "HKCR", "HKEY_CLASSES_ROOT", HKEY_CLASSES_ROOT },   { "HKU", "HKEY_USERS", HKEY_USERS },
    { "HKCC", "HKEY_CURRENT_CONFIG", HKEY_CURRENT_CONFIG }, { "HKDD", "HKEY_DYN_DATA", HKEY_DYN_DATA },
};

/* split "HKLM\a\b" into a root and a subkey; the long root name goes in full */
static int split_key(const char *in, HKEY *root, const char **sub, const char **full_root)
{
    char head[32];
    int i = 0;
    while (in[i] && in[i] != '\\' && i < 31) {
        head[i] = in[i];
        i++;
    }
    head[i] = 0;
    for (u32 r = 0; r < sizeof roots / sizeof roots[0]; r++)
        if (ieq(head, roots[r].s) || ieq(head, roots[r].l)) {
            *root = roots[r].k;
            *sub = in[i] == '\\' ? in + i + 1 : in + i;
            if (full_root)
                *full_root = roots[r].l;
            return 1;
        }
    return 0;
}

static const char *type_name(DWORD t)
{
    switch (t) {
    case REG_NONE: return "REG_NONE";
    case REG_SZ: return "REG_SZ";
    case REG_EXPAND_SZ: return "REG_EXPAND_SZ";
    case REG_BINARY: return "REG_BINARY";
    case REG_DWORD: return "REG_DWORD";
    case REG_DWORD_BIG_ENDIAN: return "REG_DWORD_BIG_ENDIAN";
    case REG_LINK: return "REG_LINK";
    case REG_MULTI_SZ: return "REG_MULTI_SZ";
    default: return "REG_UNKNOWN";
    }
}

static int type_from_name(const char *s, DWORD *t)
{
    static const DWORD types[] = { REG_NONE, REG_SZ, REG_EXPAND_SZ, REG_BINARY, REG_DWORD,
                                   REG_DWORD_BIG_ENDIAN, REG_LINK, REG_MULTI_SZ };
    for (u32 i = 0; i < sizeof types / sizeof types[0]; i++)
        if (ieq(s, type_name(types[i]))) {
            *t = types[i];
            return 1;
        }
    if (ieq(s, "REG_DWORD_LITTLE_ENDIAN")) {
        *t = REG_DWORD;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ query */
static void print_value(const char *name, DWORD type, const BYTE *d, DWORD n)
{
    out("    %s    %s    ", *name ? name : "(Default)", type_name(type));
    switch (type) {
    case REG_SZ:
    case REG_EXPAND_SZ:
    case REG_LINK: {
        int l = 0;
        while (l < (int)n && d[l])
            l++;
        out_raw((const char *)d, l);
        break;
    }
    case REG_MULTI_SZ: {
        DWORD i = 0;
        int first = 1;
        while (i < n && d[i]) {
            if (!first)
                out("\\0");
            first = 0;
            int l = 0;
            while (i + l < n && d[i + l])
                l++;
            out_raw((const char *)d + i, l);
            i += l + 1;
        }
        break;
    }
    case REG_DWORD:
        if (n == 4) {
            out("0x%x", *(const DWORD *)d);
            break;
        }
        /* fall through */
    case REG_DWORD_BIG_ENDIAN:
        if (n == 4 && type == REG_DWORD_BIG_ENDIAN) {
            out("0x%x", (DWORD)d[0] << 24 | (DWORD)d[1] << 16 | (DWORD)d[2] << 8 | d[3]);
            break;
        }
        /* fall through */
    default:
        for (DWORD i = 0; i < n; i++)
            out("%02X", d[i]);
        break;
    }
    out("\r\n");
}

static int query_key(HKEY k, const char *path, const char *only, int only_default, int recurse, int *found)
{
    char name[300];
    BYTE *data = zalloc(65536);
    DWORD dcap = 65536;
    out("\r\n%s\r\n", path);
    for (DWORD i = 0;; i++) {
        DWORD nl = sizeof name, type, dl = dcap;
        LONG rc = RegEnumValueA(k, i, name, &nl, NULL, &type, data, &dl);
        if (rc == ERROR_MORE_DATA) {
            zfree(data);
            dcap = dl + 16;
            data = zalloc(dcap);
            i--;
            continue;
        }
        if (rc)
            break;
        if (only_default && name[0])
            continue;
        if (only && !ieq(name, only))
            continue;
        print_value(name, type, data, dl);
        (*found)++;
    }
    zfree(data);
    for (DWORD i = 0;; i++) {
        DWORD nl = sizeof name;
        if (RegEnumKeyExA(k, i, name, &nl, NULL, NULL, NULL, NULL))
            break;
        int pl = slen(path);
        char *sub = zalloc(pl + nl + 2);
        rtl_snprintf(sub, pl + nl + 2, "%s\\%s", path, name);
        if (recurse) {
            HKEY c;
            if (RegOpenKeyExA(k, name, 0, KEY_READ, &c) == 0) {
                query_key(c, sub, only, only_default, 1, found);
                RegCloseKey(c);
            }
        } else if (!only && !only_default) {
            out("\r\n%s", sub);
        }
        zfree(sub);
    }
    if (!recurse && !only && !only_default)
        out("\r\n");
    return 0;
}

static int cmd_query(int argc, char **argv)
{
    if (argc < 3)
        return fail("Invalid syntax. Usage: REG QUERY KEY [/v name | /ve] [/s]");
    const char *only = NULL;
    int ve = 0, rec = 0;
    for (int i = 3; i < argc; i++) {
        if (ieq(argv[i], "/v") && i + 1 < argc)
            only = argv[++i];
        else if (ieq(argv[i], "/ve"))
            ve = 1;
        else if (ieq(argv[i], "/s"))
            rec = 1;
        else if (!ieq(argv[i], "/log"))
            return fail("Invalid syntax.");
    }
    HKEY root, k;
    const char *sub, *rn;
    if (!split_key(argv[2], &root, &sub, &rn))
        return fail("Invalid key name.");
    LONG rc = RegOpenKeyExA(root, sub, 0, KEY_READ, &k);
    if (rc)
        return fail_rc(rc);
    char path[1100];
    rtl_snprintf(path, sizeof path, "%s%s%s", rn, *sub ? "\\" : "", sub);
    int found = 0;
    query_key(k, path, only, ve, rec, &found);
    RegCloseKey(k);
    if ((only || ve) && !found)
        return fail("The system was unable to find the specified registry key or value.");
    return 0;
}

/* ------------------------------------------------------------------ add / delete */
static int cmd_add(int argc, char **argv)
{
    if (argc < 3)
        return fail("Invalid syntax. Usage: REG ADD KEY [/v name | /ve] [/t type] [/d data] [/f]");
    const char *vname = NULL, *data = NULL, *sep = "\\0";
    DWORD type = REG_SZ;
    int ve = 0, have_value = 0;
    for (int i = 3; i < argc; i++) {
        if (ieq(argv[i], "/v") && i + 1 < argc) {
            vname = argv[++i];
            have_value = 1;
        } else if (ieq(argv[i], "/ve")) {
            ve = have_value = 1;
        } else if (ieq(argv[i], "/t") && i + 1 < argc) {
            if (!type_from_name(argv[++i], &type))
                return fail("Invalid type.");
        } else if (ieq(argv[i], "/d") && i + 1 < argc) {
            data = argv[++i];
            have_value = 1;
        } else if (ieq(argv[i], "/s") && i + 1 < argc) {
            sep = argv[++i];
        } else if (!ieq(argv[i], "/f") && !ieq(argv[i], "/log")) {
            return fail("Invalid syntax.");
        }
    }
    HKEY root, k;
    const char *sub;
    if (!split_key(argv[2], &root, &sub, NULL))
        return fail("Invalid key name.");
    LONG rc = RegCreateKeyExA(root, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL);
    if (rc)
        return fail_rc(rc);
    if (have_value) {
        const char *d = data ? data : "";
        BYTE *buf = zalloc(slen(d) + 16);
        DWORD n = 0;
        switch (type) {
        case REG_DWORD:
        case REG_DWORD_BIG_ENDIAN: {
            DWORD v = 0;
            if (data && !parse_u32(d, &v)) {
                zfree(buf);
                RegCloseKey(k);
                return fail("Invalid DWORD value.");
            }
            if (type == REG_DWORD_BIG_ENDIAN)
                v = v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
            memcpy(buf, &v, 4);
            n = 4;
            break;
        }
        case REG_BINARY:
        case REG_NONE: {
            int l = slen(d);
            if (l & 1) {
                zfree(buf);
                RegCloseKey(k);
                return fail("Invalid binary value: an even number of hex digits is needed.");
            }
            for (int i = 0; i < l; i += 2) {
                int a = hexval(d[i]), b = hexval(d[i + 1]);
                if (a < 0 || b < 0) {
                    zfree(buf);
                    RegCloseKey(k);
                    return fail("Invalid binary value.");
                }
                buf[n++] = (BYTE)(a << 4 | b);
            }
            break;
        }
        case REG_MULTI_SZ: {
            int sl = slen(sep);
            for (const char *p = d; *p;) {
                if (sl && !memcmp(p, sep, sl)) {
                    buf[n++] = 0;
                    p += sl;
                } else
                    buf[n++] = *p++;
            }
            if (n && buf[n - 1])
                buf[n++] = 0;
            buf[n++] = 0;
            break;
        }
        default:
            n = slen(d) + 1;
            memcpy(buf, d, n);
            break;
        }
        rc = RegSetValueExA(k, ve ? "" : vname, 0, type, buf, n);
        zfree(buf);
    }
    RegCloseKey(k);
    if (rc)
        return fail_rc(rc);
    out("The operation completed successfully.\r\n");
    return 0;
}

static int cmd_delete(int argc, char **argv)
{
    if (argc < 3)
        return fail("Invalid syntax. Usage: REG DELETE KEY [/v name | /ve | /va] [/f]");
    const char *vname = NULL;
    int ve = 0, va = 0;
    for (int i = 3; i < argc; i++) {
        if (ieq(argv[i], "/v") && i + 1 < argc)
            vname = argv[++i];
        else if (ieq(argv[i], "/ve"))
            ve = 1;
        else if (ieq(argv[i], "/va"))
            va = 1;
        else if (!ieq(argv[i], "/f") && !ieq(argv[i], "/log"))
            return fail("Invalid syntax.");
    }
    HKEY root, k;
    const char *sub;
    if (!split_key(argv[2], &root, &sub, NULL))
        return fail("Invalid key name.");
    LONG rc;
    if (!vname && !ve && !va) {
        if (!*sub)
            return fail("A root key cannot be deleted.");
        rc = RegDeleteKeyA(root, sub);
    } else {
        rc = RegOpenKeyExA(root, sub, 0, KEY_ALL_ACCESS, &k);
        if (rc)
            return fail_rc(rc);
        if (va) {
            char name[300];
            for (;;) {
                DWORD nl = sizeof name;
                if (RegEnumValueA(k, 0, name, &nl, NULL, NULL, NULL, NULL))
                    break;
                if ((rc = RegDeleteValueA(k, name)))
                    break;
            }
        } else {
            rc = RegDeleteValueA(k, ve ? "" : vname);
        }
        RegCloseKey(k);
    }
    if (rc)
        return fail_rc(rc);
    out("The operation completed successfully.\r\n");
    return 0;
}

/* ------------------------------------------------------------------ export */
struct fout {
    HANDLE h;
    char buf[8192];
    int n;
    int err;
};

static void fput(struct fout *f, const char *s, int n)
{
    while (n > 0) {
        int take = n < (int)sizeof f->buf - f->n ? n : (int)sizeof f->buf - f->n;
        memcpy(f->buf + f->n, s, take);
        f->n += take;
        s += take;
        n -= take;
        if (f->n == sizeof f->buf) {
            DWORD w;
            if (!WriteFile(f->h, f->buf, f->n, &w, NULL) || w != (DWORD)f->n)
                f->err = 1;
            f->n = 0;
        }
    }
}

static void fputs_(struct fout *f, const char *s) { fput(f, s, slen(s)); }

static void fput_quoted(struct fout *f, const char *s, int n)
{
    fput(f, "\"", 1);
    for (int i = 0; i < n && s[i]; i++) {
        if (s[i] == '\\' || s[i] == '"')
            fput(f, "\\", 1);
        fput(f, s + i, 1);
    }
    fput(f, "\"", 1);
}

static void export_value(struct fout *f, const char *name, DWORD type, const BYTE *d, DWORD n)
{
    int col;
    if (*name) {
        fput_quoted(f, name, slen(name));
        col = slen(name) + 2;
    } else {
        fputs_(f, "@");
        col = 1;
    }
    fputs_(f, "=");
    col++;
    int str_ok = type == REG_SZ && n && d[n - 1] == 0;
    if (str_ok)
        for (DWORD i = 0; i + 1 < n; i++)
            if (!d[i] || d[i] == '\r' || d[i] == '\n')
                str_ok = 0;
    if (type == REG_SZ && (str_ok || n == 0)) {
        fput_quoted(f, (const char *)d, n ? n - 1 : 0);
    } else if (type == REG_DWORD && n == 4) {
        char t[20];
        rtl_snprintf(t, sizeof t, "dword:%08x", *(const DWORD *)d);
        fputs_(f, t);
    } else {
        char t[16];
        if (type == REG_BINARY)
            rtl_snprintf(t, sizeof t, "hex:");
        else
            rtl_snprintf(t, sizeof t, "hex(%x):", type);
        fputs_(f, t);
        col += slen(t);
        for (DWORD i = 0; i < n; i++) {
            char b[4];
            rtl_snprintf(b, sizeof b, "%02x", d[i]);
            fput(f, b, 2);
            col += 2;
            if (i + 1 < n) {
                fput(f, ",", 1);
                col++;
                if (col > 76) {
                    fputs_(f, "\\\r\n  ");
                    col = 2;
                }
            }
        }
    }
    fputs_(f, "\r\n");
}

struct xframe { HKEY k; DWORD idx; int pathlen; };

static int export_tree(struct fout *f, HKEY top, char *path, int cap)
{
    struct xframe *st = zalloc(sizeof *st * 520);
    BYTE *data = zalloc(65536);
    DWORD dcap = 65536;
    int sp = 0, keys = 0;
    st[0].k = top;
    st[0].idx = 0;
    st[0].pathlen = slen(path);
    int visit = 1;
    char name[300];
    while (sp >= 0) {
        struct xframe *fr = &st[sp];
        path[fr->pathlen] = 0;
        if (visit) {
            fputs_(f, "\r\n[");
            fputs_(f, path);
            fputs_(f, "]\r\n");
            keys++;
            for (DWORD i = 0;; i++) {
                DWORD nl = sizeof name, type, dl = dcap;
                LONG rc = RegEnumValueA(fr->k, i, name, &nl, NULL, &type, data, &dl);
                if (rc == ERROR_MORE_DATA) {
                    zfree(data);
                    dcap = dl + 16;
                    data = zalloc(dcap);
                    i--;
                    continue;
                }
                if (rc)
                    break;
                export_value(f, name, type, data, dl);
            }
            visit = 0;
        }
        DWORD nl = sizeof name;
        HKEY c;
        if (sp < 510 && RegEnumKeyExA(fr->k, fr->idx++, name, &nl, NULL, NULL, NULL, NULL) == 0) {
            if (fr->pathlen + (int)nl + 2 >= cap || RegOpenKeyExA(fr->k, name, 0, KEY_READ, &c))
                continue;
            path[fr->pathlen] = '\\';
            memcpy(path + fr->pathlen + 1, name, nl + 1);
            sp++;
            st[sp].k = c;
            st[sp].idx = 0;
            st[sp].pathlen = fr->pathlen + 1 + nl;
            visit = 1;
        } else {
            if (sp > 0)
                RegCloseKey(fr->k);
            sp--;
        }
    }
    zfree(data);
    zfree(st);
    return keys;
}

static int cmd_export(int argc, char **argv)
{
    if (argc < 4)
        return fail("Invalid syntax. Usage: REG EXPORT KEY file [/y]");
    HKEY root, k;
    const char *sub, *rn;
    if (!split_key(argv[2], &root, &sub, &rn))
        return fail("Invalid key name.");
    LONG rc = RegOpenKeyExA(root, sub, 0, KEY_READ, &k);
    if (rc)
        return fail_rc(rc);
    struct fout *f = zalloc(sizeof *f);
    f->h = CreateFileA(argv[3], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f->h == INVALID_HANDLE_VALUE) {
        RegCloseKey(k);
        zfree(f);
        return fail("Cannot create the output file.");
    }
    fputs_(f, "REGEDIT4\r\n");
    char *path = zalloc(4096);
    rtl_snprintf(path, 4096, "%s%s%s", rn, *sub ? "\\" : "", sub);
    int n = export_tree(f, k, path, 4096);
    fputs_(f, "\r\n");
    DWORD w;
    if (f->n && (!WriteFile(f->h, f->buf, f->n, &w, NULL) || w != (DWORD)f->n))
        f->err = 1;
    CloseHandle(f->h);
    RegCloseKey(k);
    int err = f->err;
    zfree(f);
    zfree(path);
    if (err)
        return fail("Writing the output file failed.");
    out("The operation completed successfully (%d keys exported).\r\n", n);
    return 0;
}

/* ------------------------------------------------------------------ import */
struct imp {
    char *text;
    int pos, len;
    int unicode;            /* version 5 file: hex(2)/hex(7) data is UTF-16 */
    HKEY cur;
    int keys, values, errors;
    int lineno;
};

/* one logical line: joins "\" continuations; returns NULL at the end */
static char *next_line(struct imp *im)
{
    if (im->pos >= im->len)
        return NULL;
    char *start = im->text + im->pos, *w = start;
    for (;;) {
        char *p = im->text + im->pos;
        int e = im->pos;
        while (e < im->len && im->text[e] != '\n')
            e++;
        int l = e - im->pos;
        if (l && p[l - 1] == '\r')
            l--;
        im->lineno++;
        im->pos = e < im->len ? e + 1 : e;
        int cont = l && p[l - 1] == '\\';
        /* a continuation is a trailing backslash outside quotes */
        if (cont) {
            int inq = 0;
            for (int i = 0; i < l - 1; i++)
                if (p[i] == '"' && (i == 0 || p[i - 1] != '\\'))
                    inq = !inq;
            cont = !inq;
        }
        int copy = cont ? l - 1 : l;
        char *src = p;
        if (w != start) {
            while (copy && (*src == ' ' || *src == '\t')) {
                src++;
                copy--;
            }
        }
        memmove(w, src, copy);
        w += copy;
        if (!cont || im->pos >= im->len)
            break;
    }
    *w = 0;
    return start;
}

static int parse_string(const char **pp, char *out, int cap)
{
    const char *p = *pp;
    if (*p != '"')
        return -1;
    p++;
    int n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1])
            p++;
        if (n < cap - 1)
            out[n++] = *p;
        p++;
    }
    if (*p != '"')
        return -1;
    out[n] = 0;
    *pp = p + 1;
    return n;
}

static void import_value(struct imp *im, char *ln)
{
    char name[300];
    const char *p = ln;
    if (*p == '@') {
        name[0] = 0;
        p++;
    } else if (parse_string(&p, name, sizeof name) < 0) {
        im->errors++;
        return;
    }
    while (*p == ' ')
        p++;
    if (*p++ != '=') {
        im->errors++;
        return;
    }
    while (*p == ' ')
        p++;
    if (!im->cur) {
        im->errors++;
        return;
    }
    LONG rc;
    if (*p == '-' && !p[1]) {
        rc = RegDeleteValueA(im->cur, name);
        if (rc && rc != ERROR_FILE_NOT_FOUND)
            im->errors++;
        return;
    }
    if (*p == '"') {
        int cap = slen(p) + 1;
        char *s = zalloc(cap);
        int n = parse_string(&p, s, cap);
        rc = n < 0 ? ERROR_INVALID_DATA : RegSetValueExA(im->cur, name, 0, REG_SZ, (BYTE *)s, n + 1);
        zfree(s);
    } else if (nieq(p, "dword:", 6)) {
        DWORD v = 0;
        p += 6;
        for (; *p; p++) {
            int h = hexval(*p);
            if (h < 0)
                break;
            v = v * 16 + h;
        }
        rc = RegSetValueExA(im->cur, name, 0, REG_DWORD, (BYTE *)&v, 4);
    } else if (nieq(p, "hex", 3)) {
        DWORD type = REG_BINARY;
        p += 3;
        if (*p == '(') {
            p++;
            type = 0;
            while (hexval(*p) >= 0)
                type = type * 16 + hexval(*p++);
            if (*p++ != ')') {
                im->errors++;
                return;
            }
        }
        if (*p++ != ':') {
            im->errors++;
            return;
        }
        int cap = slen(p) / 2 + 2;
        BYTE *d = zalloc(cap);
        int n = 0;
        while (*p) {
            while (*p == ',' || *p == ' ' || *p == '\t')
                p++;
            if (!*p)
                break;
            int a = hexval(p[0]), b = hexval(p[1]);
            if (a < 0 || b < 0) {
                n = -1;
                break;
            }
            d[n++] = (BYTE)(a << 4 | b);
            p += 2;
        }
        rc = ERROR_INVALID_DATA;
        if (n >= 0) {
            if (im->unicode && (type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ)) {
                WCHAR wn[300];
                MultiByteToWideChar(CP_ACP, 0, name, -1, wn, 300);
                rc = RegSetValueExW(im->cur, wn, 0, type, d, n);
            } else {
                rc = RegSetValueExA(im->cur, name, 0, type, d, n);
            }
        }
        zfree(d);
    } else {
        rc = ERROR_INVALID_DATA;
    }
    if (rc)
        im->errors++;
    else
        im->values++;
}

static int cmd_import(int argc, char **argv)
{
    if (argc < 3)
        return fail("Invalid syntax. Usage: REG IMPORT file");
    HANDLE h = CreateFileA(argv[2], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail("Cannot open the file.");
    DWORD size = GetFileSize(h, NULL), got = 0;
    BYTE *raw = zalloc(size + 4);
    ReadFile(h, raw, size, &got, NULL);
    CloseHandle(h);
    struct imp im;
    memset(&im, 0, sizeof im);
    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        /* UTF-16: bring it down to the ANSI code page (hex data is ASCII) */
        int n = (got - 2) / 2;
        im.text = zalloc(n + 1);
        WideCharToMultiByte(CP_ACP, 0, (WCHAR *)(raw + 2), n, im.text, n, NULL, NULL);
        im.len = n;
        zfree(raw);
    } else {
        im.text = (char *)raw;
        im.len = got;
    }
    char *ln = next_line(&im);
    if (!ln || (!ieq(ln, "REGEDIT4") && !ieq(ln, "Windows Registry Editor Version 5.00"))) {
        zfree(im.text);
        return fail("The file is not a registry script.");
    }
    im.unicode = !ieq(ln, "REGEDIT4");
    while ((ln = next_line(&im))) {
        while (*ln == ' ' || *ln == '\t')
            ln++;
        if (!*ln || *ln == ';')
            continue;
        if (*ln == '[') {
            char *e = ln + slen(ln) - 1;
            while (e > ln && (*e == ' ' || *e == '\t'))
                e--;
            if (*e != ']') {
                im.errors++;
                continue;
            }
            *e = 0;
            if (im.cur) {
                RegCloseKey(im.cur);
                im.cur = NULL;
            }
            int del = ln[1] == '-';
            HKEY root;
            const char *sub;
            if (!split_key(ln + 1 + del, &root, &sub, NULL)) {
                im.errors++;
                continue;
            }
            if (del) {
                LONG rc = RegDeleteKeyA(root, sub);
                if (rc && rc != ERROR_FILE_NOT_FOUND)
                    im.errors++;
            } else if (RegCreateKeyExA(root, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &im.cur, NULL)) {
                im.errors++;
                im.cur = NULL;
            } else {
                im.keys++;
            }
            continue;
        }
        import_value(&im, ln);
    }
    if (im.cur)
        RegCloseKey(im.cur);
    zfree(im.text);
    if (im.errors) {
        out("ERROR: %d lines of the file could not be imported (%d keys, %d values imported).\r\n", im.errors,
            im.keys, im.values);
        return 1;
    }
    out("The operation completed successfully (%d keys, %d values imported).\r\n", im.keys, im.values);
    return 0;
}

/* ------------------------------------------------------------------ hive files */
static int cmd_hive(int argc, char **argv, const char *op)
{
    int need = ieq(op, "UNLOAD") ? 3 : 4;
    if (argc < need)
        return fail("Invalid syntax.");
    HKEY root, k;
    const char *sub;
    if (!split_key(argv[2], &root, &sub, NULL))
        return fail("Invalid key name.");
    LONG rc;
    if (ieq(op, "LOAD")) {
        rc = RegLoadKeyA(root, sub, argv[3]);
    } else if (ieq(op, "UNLOAD")) {
        rc = RegUnLoadKeyA(root, sub);
    } else {
        rc = RegOpenKeyExA(root, sub, 0, KEY_ALL_ACCESS, &k);
        if (!rc) {
            if (ieq(op, "SAVE")) {
                DeleteFileA(argv[3]);       /* like reg save /y */
                rc = RegSaveKeyA(k, argv[3], NULL);
            } else {
                rc = RegRestoreKeyA(k, argv[3], 0);
            }
            RegCloseKey(k);
        }
    }
    if (rc)
        return fail_rc(rc);
    out("The operation completed successfully.\r\n");
    return 0;
}

static void usage(void)
{
    out("REG operation [parameters]\r\n\r\n"
        "  QUERY   KEY [/v name | /ve] [/s]\r\n"
        "  ADD     KEY [/v name | /ve] [/t type] [/d data] [/s separator] [/f]\r\n"
        "  DELETE  KEY [/v name | /ve | /va] [/f]\r\n"
        "  EXPORT  KEY file\r\n"
        "  IMPORT  file\r\n"
        "  SAVE    KEY file        RESTORE KEY file\r\n"
        "  LOAD    KEY file        UNLOAD  KEY\r\n"
        "  FLUSH\r\n\r\n"
        "KEY is ROOT\\subkey, ROOT one of HKLM HKCU HKCR HKU HKCC HKDD.\r\n");
}

int main(int argc, char **argv, char **envp)
{
    for (int i = 1; i < argc; i++)
        if (ieq(argv[i], "/log"))
            log_copy = 1;
    int r;
    if (argc < 2 || ieq(argv[1], "/?") || ieq(argv[1], "-?")) {
        usage();
        r = argc < 2 ? 1 : 0;
    } else if (ieq(argv[1], "QUERY"))
        r = cmd_query(argc, argv);
    else if (ieq(argv[1], "ADD"))
        r = cmd_add(argc, argv);
    else if (ieq(argv[1], "DELETE"))
        r = cmd_delete(argc, argv);
    else if (ieq(argv[1], "EXPORT"))
        r = cmd_export(argc, argv);
    else if (ieq(argv[1], "IMPORT"))
        r = cmd_import(argc, argv);
    else if (ieq(argv[1], "SAVE") || ieq(argv[1], "RESTORE") || ieq(argv[1], "LOAD") || ieq(argv[1], "UNLOAD"))
        r = cmd_hive(argc, argv, argv[1]);
    else if (ieq(argv[1], "FLUSH")) {
        LONG rc = RegFlushKey(HKEY_LOCAL_MACHINE);
        r = rc ? fail_rc(rc) : (out("The operation completed successfully.\r\n"), 0);
    } else {
        r = fail("Invalid operation. Type REG /? for usage.");
    }
    flush_line(0);
    return r;
}
