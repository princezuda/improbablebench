/* .INI files (GetPrivateProfileString and friends) and atoms. */
#include "k32.h"

static void ini_path(LPCSTR file, char *out)
{
    if (!file)
        file = "WIN.INI";
    bool has_dir = false;
    for (const char *p = file; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            has_dir = true;
    if (has_dir)
        GetFullPathNameA(file, MAX_PATH, out, NULL);
    else
        rtl_snprintf(out, MAX_PATH, "C:\\INFINITY\\%s", file);
}

static char *load_file(const char *path, DWORD *len)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        *len = 0;
        return NULL;
    }
    DWORD sz = GetFileSize(h, NULL);
    char *buf = k32_alloc(sz + 2);
    DWORD got = 0;
    ReadFile(h, buf, sz, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    *len = got;
    return buf;
}

static bool save_file(const char *path, const char *data, DWORD len)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD put;
    WriteFile(h, data, len, &put, NULL);
    CloseHandle(h);
    return true;
}

/* line helpers */
static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static int line_len(const char *p)
{
    int n = 0;
    while (p[n] && p[n] != '\n')
        n++;
    return n;
}

/* is this line "[section]" for the given name? */
static bool is_section(const char *line, int len, const char *name, const char **sname, int *slen)
{
    const char *p = skip_ws(line);
    if (*p != '[')
        return false;
    p++;
    const char *e = p;
    while (e < line + len && *e != ']')
        e++;
    if (sname) {
        *sname = p;
        *slen = e - p;
    }
    if (!name)
        return true;
    int nl = k_strlen(name);
    while (e > p && (e[-1] == ' ' || e[-1] == '\t'))
        e--;
    return (e - p) == nl && !k_strnicmp(p, name, nl);
}

/* key=value line: returns pointer to value (and its length) if key matches */
static bool key_match(const char *line, int len, const char *key, const char **val, int *vlen, const char **kname,
                      int *klen)
{
    const char *p = skip_ws(line);
    if (*p == ';' || *p == '[')
        return false;
    const char *eq = p;
    while (eq < line + len && *eq != '=')
        eq++;
    if (eq >= line + len)
        return false;
    const char *ke = eq;
    while (ke > p && (ke[-1] == ' ' || ke[-1] == '\t'))
        ke--;
    if (kname) {
        *kname = p;
        *klen = ke - p;
    }
    if (key) {
        int kl = k_strlen(key);
        if (ke - p != kl || k_strnicmp(p, key, kl))
            return false;
    }
    const char *v = skip_ws(eq + 1);
    const char *ve = line + len;
    while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t'))
        ve--;
    /* strip matching quotes */
    if (ve - v >= 2 && ((*v == '"' && ve[-1] == '"') || (*v == '\'' && ve[-1] == '\''))) {
        v++;
        ve--;
    }
    *val = v;
    *vlen = ve - v;
    return true;
}

static DWORD copy_out(LPSTR buf, DWORD n, const char *s, int l)
{
    if (!n)
        return 0;
    if ((DWORD)l >= n)
        l = n - 1;
    memcpy(buf, s, l);
    buf[l] = 0;
    return l;
}

DWORD WINAPI GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR buf, DWORD n, LPCSTR file)
{
    char path[MAX_PATH];
    ini_path(file, path);
    DWORD len;
    char *data = load_file(path, &len);
    if (!def)
        def = "";
    if (!buf || !n) {
        k32_free(data);
        return 0;
    }
    DWORD out = 0;
    if (!sec) {
        /* list all section names, double-NUL terminated */
        for (const char *p = data; data && *p;) {
            int l = line_len(p);
            const char *sn;
            int sl;
            if (is_section(p, l, NULL, &sn, &sl) && out + sl + 2 < n) {
                memcpy(buf + out, sn, sl);
                out += sl;
                buf[out++] = 0;
            }
            p += l + (p[l] ? 1 : 0);
        }
        buf[out] = 0;
        if (out == 0 && n > 1)
            buf[1] = 0;
        k32_free(data);
        return out;
    }
    bool in = false;
    for (const char *p = data; data && *p;) {
        int l = line_len(p);
        if (is_section(p, l, NULL, NULL, NULL))
            in = is_section(p, l, sec, NULL, NULL);
        else if (in) {
            const char *v, *kn;
            int vl, kl;
            if (!key) {
                if (key_match(p, l, NULL, &v, &vl, &kn, &kl) && out + kl + 2 < n) {
                    memcpy(buf + out, kn, kl);
                    out += kl;
                    buf[out++] = 0;
                }
            } else if (key_match(p, l, key, &v, &vl, NULL, NULL)) {
                DWORD r = copy_out(buf, n, v, vl);
                k32_free(data);
                return r;
            }
        }
        p += l + (p[l] ? 1 : 0);
    }
    k32_free(data);
    if (!key) {
        buf[out] = 0;
        return out;
    }
    return copy_out(buf, n, def, k_strlen(def));
}

UINT WINAPI GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file)
{
    char buf[32];
    if (!GetPrivateProfileStringA(sec, key, "", buf, sizeof buf, file) || !buf[0])
        return def;
    int v = 0, neg = 0;
    const char *p = buf;
    if (*p == '-') {
        neg = 1;
        p++;
    }
    if (!(*p >= '0' && *p <= '9'))
        return def;
    while (*p >= '0' && *p <= '9')
        v = v * 10 + (*p++ - '0');
    return neg ? -v : v;
}

BOOL WINAPI WritePrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR val, LPCSTR file)
{
    char path[MAX_PATH];
    if (!sec && !key && !val)
        return TRUE;    /* flush request */
    ini_path(file, path);
    DWORD len;
    char *data = load_file(path, &len);
    int cap = len + 512 + (val ? k_strlen(val) : 0) + (key ? k_strlen(key) : 0) + (sec ? k_strlen(sec) : 0);
    char *out = k32_alloc(cap);
    int o = 0;
    bool in = false, done = false, found_sec = false;
    for (const char *p = data; data && *p;) {
        int l = line_len(p);
        int adv = l + (p[l] ? 1 : 0);
        if (is_section(p, l, NULL, NULL, NULL)) {
            if (in && !done && key && val) {
                o += rtl_snprintf(out + o, cap - o, "%s=%s\r\n", key, val);
                done = true;
            }
            in = is_section(p, l, sec, NULL, NULL);
            if (in)
                found_sec = true;
            if (in && !key) {
                /* delete the whole section */
                p += adv;
                while (*p) {
                    int l2 = line_len(p);
                    if (is_section(p, l2, NULL, NULL, NULL))
                        break;
                    p += l2 + (p[l2] ? 1 : 0);
                }
                in = false;
                done = true;
                continue;
            }
        } else if (in && key) {
            const char *v;
            int vl;
            if (key_match(p, l, key, &v, &vl, NULL, NULL)) {
                if (val && !done)
                    o += rtl_snprintf(out + o, cap - o, "%s=%s\r\n", key, val);
                done = true;
                p += adv;
                continue;
            }
        }
        memcpy(out + o, p, adv);
        o += adv;
        if (!p[l] && l) {
            out[o++] = '\r';
            out[o++] = '\n';
        }
        p += adv;
    }
    if (!done && key && val) {
        if (!found_sec) {
            if (o && out[o - 1] != '\n')
                o += rtl_snprintf(out + o, cap - o, "\r\n");
            o += rtl_snprintf(out + o, cap - o, "[%s]\r\n", sec);
        }
        o += rtl_snprintf(out + o, cap - o, "%s=%s\r\n", key, val);
    }
    bool ok = save_file(path, out, o);
    k32_free(out);
    k32_free(data);
    return ok;
}

DWORD WINAPI GetPrivateProfileSectionA(LPCSTR sec, LPSTR buf, DWORD n, LPCSTR file)
{
    char path[MAX_PATH];
    ini_path(file, path);
    DWORD len;
    char *data = load_file(path, &len);
    DWORD out = 0;
    bool in = false;
    for (const char *p = data; data && *p;) {
        int l = line_len(p);
        if (is_section(p, l, NULL, NULL, NULL))
            in = is_section(p, l, sec, NULL, NULL);
        else if (in) {
            const char *s = skip_ws(p);
            int sl = l - (s - p);
            while (sl && (s[sl - 1] == '\r' || s[sl - 1] == ' '))
                sl--;
            if (sl && *s != ';' && out + sl + 2 < n) {
                memcpy(buf + out, s, sl);
                out += sl;
                buf[out++] = 0;
            }
        }
        p += l + (p[l] ? 1 : 0);
    }
    if (n) {
        buf[out] = 0;
        if (!out && n > 1)
            buf[1] = 0;
    }
    k32_free(data);
    return out;
}

BOOL WINAPI WritePrivateProfileSectionA(LPCSTR sec, LPCSTR data, LPCSTR file)
{
    WritePrivateProfileStringA(sec, NULL, NULL, file);
    for (const char *p = data; p && *p; p += k_strlen(p) + 1) {
        char key[256];
        int i = 0;
        while (p[i] && p[i] != '=' && i < 255) {
            key[i] = p[i];
            i++;
        }
        key[i] = 0;
        if (p[i] == '=')
            WritePrivateProfileStringA(sec, key, p + i + 1, file);
    }
    return TRUE;
}

DWORD WINAPI GetPrivateProfileSectionNamesA(LPSTR buf, DWORD n, LPCSTR file)
{
    return GetPrivateProfileStringA(NULL, NULL, NULL, buf, n, file);
}

BOOL WINAPI GetPrivateProfileStructA(LPCSTR sec, LPCSTR key, LPVOID data, UINT n, LPCSTR file)
{
    char *hex = k32_alloc(n * 2 + 8);
    DWORD l = GetPrivateProfileStringA(sec, key, "", hex, n * 2 + 8, file);
    BOOL ok = l >= n * 2;
    for (UINT i = 0; ok && i < n; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = hex[i * 2 + k];
            v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c - 'a' + 10);
        }
        ((u8 *)data)[i] = v;
    }
    k32_free(hex);
    return ok;
}

BOOL WINAPI WritePrivateProfileStructA(LPCSTR sec, LPCSTR key, LPVOID data, UINT n, LPCSTR file)
{
    char *hex = k32_alloc(n * 2 + 8);
    const char *d = "0123456789ABCDEF";
    UINT sum = 0;
    for (UINT i = 0; i < n; i++) {
        hex[i * 2] = d[((u8 *)data)[i] >> 4];
        hex[i * 2 + 1] = d[((u8 *)data)[i] & 15];
        sum += ((u8 *)data)[i];
    }
    hex[n * 2] = d[(sum >> 4) & 15];
    hex[n * 2 + 1] = d[sum & 15];
    hex[n * 2 + 2] = 0;
    BOOL ok = WritePrivateProfileStringA(sec, key, hex, file);
    k32_free(hex);
    return ok;
}

DWORD WINAPI GetProfileStringA(LPCSTR s, LPCSTR k, LPCSTR d, LPSTR b, DWORD n)
{
    return GetPrivateProfileStringA(s, k, d, b, n, "WIN.INI");
}
UINT WINAPI GetProfileIntA(LPCSTR s, LPCSTR k, INT d) { return GetPrivateProfileIntA(s, k, d, "WIN.INI"); }
BOOL WINAPI WriteProfileStringA(LPCSTR s, LPCSTR k, LPCSTR v) { return WritePrivateProfileStringA(s, k, v, "WIN.INI"); }
DWORD WINAPI GetProfileSectionA(LPCSTR s, LPSTR b, DWORD n) { return GetPrivateProfileSectionA(s, b, n, "WIN.INI"); }
BOOL WINAPI WriteProfileSectionA(LPCSTR s, LPCSTR d) { return WritePrivateProfileSectionA(s, d, "WIN.INI"); }

/* wide versions */
#define W2A(w, a) char a[1024]; if (w) k32_w2a(w, a, sizeof a)
DWORD WINAPI GetPrivateProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR d, LPWSTR b, DWORD n, LPCWSTR f)
{
    W2A(s, as);
    W2A(k, ak);
    W2A(d, ad);
    W2A(f, af);
    char *out = k32_alloc(n ? n : 1);
    DWORD r = GetPrivateProfileStringA(s ? as : NULL, k ? ak : NULL, d ? ad : NULL, out, n, f ? af : NULL);
    for (DWORD i = 0; i < n && i <= r + 1; i++)
        b[i] = (u8)out[i];
    k32_free(out);
    return r;
}
UINT WINAPI GetPrivateProfileIntW(LPCWSTR s, LPCWSTR k, INT d, LPCWSTR f)
{
    W2A(s, as);
    W2A(k, ak);
    W2A(f, af);
    return GetPrivateProfileIntA(as, ak, d, f ? af : NULL);
}
BOOL WINAPI WritePrivateProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR v, LPCWSTR f)
{
    W2A(s, as);
    W2A(k, ak);
    W2A(v, av);
    W2A(f, af);
    return WritePrivateProfileStringA(s ? as : NULL, k ? ak : NULL, v ? av : NULL, f ? af : NULL);
}
DWORD WINAPI GetProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR d, LPWSTR b, DWORD n)
{
    return GetPrivateProfileStringW(s, k, d, b, n, L"WIN.INI");
}
UINT WINAPI GetProfileIntW(LPCWSTR s, LPCWSTR k, INT d) { return GetPrivateProfileIntW(s, k, d, L"WIN.INI"); }
BOOL WINAPI WriteProfileStringW(LPCWSTR s, LPCWSTR k, LPCWSTR v) { return WritePrivateProfileStringW(s, k, v, L"WIN.INI"); }

/* ------------------------------------------------------------------ atoms */
/* the global atom table is genuinely system-wide, so it lives in KERNEL32's
 * shared data like it did on Windows 95 */
#define NATOMS 512
static struct { char name[64]; WORD refs; } global_atoms[NATOMS];
static volatile LONG atom_lock;

static void alock(void)
{
    while (__sync_lock_test_and_set(&atom_lock, 1))
        SYSCALL0(SYS_YIELD);
}
static void aunlock(void) { __sync_lock_release(&atom_lock); }

static bool int_atom(LPCSTR s, ATOM *out)
{
    if ((u32)s < 0x10000) {
        *out = (ATOM)(u32)s;
        return true;
    }
    if (s[0] == '#') {
        u32 v = 0;
        for (const char *p = s + 1; *p >= '0' && *p <= '9'; p++)
            v = v * 10 + (*p - '0');
        *out = (ATOM)v;
        return true;
    }
    return false;
}

static ATOM table_add(void *table, int n, LPCSTR s, bool find_only)
{
    struct { char name[64]; WORD refs; } *t = table;
    ATOM ia;
    if (int_atom(s, &ia))
        return ia;
    int free_slot = -1;
    for (int i = 0; i < n; i++) {
        if (t[i].refs && !k_stricmp(t[i].name, s)) {
            if (!find_only)
                t[i].refs++;
            return (ATOM)(0xC000 + i);
        }
        if (!t[i].refs && free_slot < 0)
            free_slot = i;
    }
    if (find_only || free_slot < 0)
        return 0;
    k_strncpy0(t[free_slot].name, s, 64);
    t[free_slot].refs = 1;
    return (ATOM)(0xC000 + free_slot);
}

ATOM WINAPI GlobalAddAtomA(LPCSTR s)
{
    alock();
    ATOM a = table_add(global_atoms, NATOMS, s, false);
    aunlock();
    return a;
}

ATOM WINAPI GlobalFindAtomA(LPCSTR s)
{
    alock();
    ATOM a = table_add(global_atoms, NATOMS, s, true);
    aunlock();
    return a;
}

ATOM WINAPI GlobalDeleteAtom(ATOM a)
{
    if (a < 0xC000)
        return 0;
    alock();
    int i = a - 0xC000;
    if (i < NATOMS && global_atoms[i].refs)
        global_atoms[i].refs--;
    aunlock();
    return 0;
}

UINT WINAPI GlobalGetAtomNameA(ATOM a, LPSTR buf, int n)
{
    if (a < 0xC000) {
        char tmp[16];
        int l = rtl_snprintf(tmp, sizeof tmp, "#%u", a);
        k_strncpy0(buf, tmp, n);
        return l < n ? l : n - 1;
    }
    int i = a - 0xC000;
    if (i >= NATOMS || !global_atoms[i].refs)
        return 0;
    k_strncpy0(buf, global_atoms[i].name, n);
    return k_strlen(buf);
}

ATOM WINAPI GlobalAddAtomW(LPCWSTR s)
{
    if ((u32)s < 0x10000)
        return (ATOM)(u32)s;
    char a[64];
    k32_w2a(s, a, sizeof a);
    return GlobalAddAtomA(a);
}
ATOM WINAPI GlobalFindAtomW(LPCWSTR s)
{
    if ((u32)s < 0x10000)
        return (ATOM)(u32)s;
    char a[64];
    k32_w2a(s, a, sizeof a);
    return GlobalFindAtomA(a);
}
UINT WINAPI GlobalGetAtomNameW(ATOM a, LPWSTR buf, int n)
{
    char tmp[64];
    UINT r = GlobalGetAtomNameA(a, tmp, sizeof tmp);
    if (r)
        k32_a2w(tmp, buf, n);
    return r;
}

/* local atoms: per process, kept on the process heap */
static void *local_table(void)
{
    u32 *pd = pdata();
    if (!pd[PD_LOCAL_ATOMS])
        pd[PD_LOCAL_ATOMS] = (u32)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof global_atoms);
    return (void *)pd[PD_LOCAL_ATOMS];
}
ATOM WINAPI AddAtomA(LPCSTR s) { return table_add(local_table(), NATOMS, s, false); }
ATOM WINAPI FindAtomA(LPCSTR s) { return table_add(local_table(), NATOMS, s, true); }
ATOM WINAPI DeleteAtom(ATOM a)
{
    if (a >= 0xC000) {
        struct { char name[64]; WORD refs; } *t = local_table();
        int i = a - 0xC000;
        if (i < NATOMS && t[i].refs)
            t[i].refs--;
    }
    return 0;
}
UINT WINAPI GetAtomNameA(ATOM a, LPSTR buf, int n)
{
    if (a < 0xC000)
        return GlobalGetAtomNameA(a, buf, n);
    struct { char name[64]; WORD refs; } *t = local_table();
    int i = a - 0xC000;
    if (i >= NATOMS || !t[i].refs)
        return 0;
    k_strncpy0(buf, t[i].name, n);
    return k_strlen(buf);
}
ATOM WINAPI AddAtomW(LPCWSTR s)
{
    if ((u32)s < 0x10000)
        return (ATOM)(u32)s;
    char a[64];
    k32_w2a(s, a, sizeof a);
    return AddAtomA(a);
}
ATOM WINAPI FindAtomW(LPCWSTR s)
{
    if ((u32)s < 0x10000)
        return (ATOM)(u32)s;
    char a[64];
    k32_w2a(s, a, sizeof a);
    return FindAtomA(a);
}
UINT WINAPI GetAtomNameW(ATOM a, LPWSTR buf, int n)
{
    char tmp[64];
    UINT r = GetAtomNameA(a, tmp, sizeof tmp);
    if (r)
        k32_a2w(tmp, buf, n);
    return r;
}
BOOL WINAPI InitAtomTable(DWORD n) { return TRUE; }
