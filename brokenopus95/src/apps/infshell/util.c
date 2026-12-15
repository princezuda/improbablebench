/* Strings, paths, files, INI settings and the (optional) registry. */
#include "shell.h"

void slog(const char *fmt, ...)
{
    char b[1100];                /* wvsprintfA writes at most 1024 */
    lstrcpyA(b, "INFSHELL: ");
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(b + 10, fmt, ap);
    va_end(ap);
    OutputDebugStringA(b);
}

void *xalloc(int n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n > 0 ? n : 1); }
void *xrealloc(void *p, int n)
{
    if (!p)
        return xalloc(n);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n > 0 ? n : 1);
}
void xfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
char *xstrdup(const char *s)
{
    int n = lstrlenA(s ? s : "");
    char *r = xalloc(n + 1);
    if (r && s)
        lstrcpyA(r, s);
    return r;
}

void scopy(char *d, const char *s, int n)
{
    if (n <= 0)
        return;
    lstrcpynA(d, s ? s : "", n);
}

void scat(char *d, const char *s, int n)
{
    int l = lstrlenA(d);
    if (l < n - 1)
        lstrcpynA(d + l, s ? s : "", n - l);
}

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int str_ieq(const char *a, const char *b) { return lstrcmpiA(a, b) == 0; }

int str_ifind(const char *hay, const char *needle)
{
    int nl = lstrlenA(needle);
    if (!nl)
        return 0;
    for (int i = 0; hay[i]; i++) {
        int k = 0;
        while (k < nl && hay[i + k] && lower(hay[i + k]) == lower(needle[k]))
            k++;
        if (k == nl)
            return i;
    }
    return -1;
}

int str_istarts(const char *s, const char *prefix)
{
    while (*prefix) {
        if (lower(*s) != lower(*prefix))
            return 0;
        s++;
        prefix++;
    }
    return 1;
}

void str_trim(char *s)
{
    int n = lstrlenA(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    int i = 0;
    while (s[i] == ' ' || s[i] == '\t')
        i++;
    if (i)
        memmove(s, s + i, n - i + 1);
}

int str_to_int(const char *s, const char **end)
{
    int v = 0, neg = 0;
    while (*s == ' ')
        s++;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    if (end)
        *end = s;
    return neg ? -v : v;
}

const char *path_file(const char *p)
{
    const char *r = p;
    for (; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            r = p + 1;
    return r;
}

const char *path_ext(const char *p)
{
    const char *f = path_file(p);
    const char *dot = NULL;
    for (; *f; f++)
        if (*f == '.')
            dot = f;
    return dot ? dot : f;
}

void path_join(char *out, const char *dir, const char *name)
{
    char t[MAX_PATH];
    scopy(t, dir, MAX_PATH);
    int n = lstrlenA(t);
    if (n && t[n - 1] != '\\')
        scat(t, "\\", MAX_PATH);
    scat(t, name, MAX_PATH);
    scopy(out, t, MAX_PATH);
}

void path_dir(char *out, const char *p)
{
    char t[MAX_PATH];
    scopy(t, p, MAX_PATH);
    int n = (int)(path_file(t) - t);
    if (n > 0 && t[n - 1] == '\\')
        n--;
    t[n] = 0;
    if (n == 2 && t[1] == ':')
        lstrcatA(t, "\\");
    scopy(out, t, MAX_PATH);
}

void path_strip_ext(char *out, const char *name, int n)
{
    char t[MAX_PATH];
    scopy(t, path_file(name), MAX_PATH);
    char *e = (char *)path_ext(t);
    if (*e == '.')
        *e = 0;
    scopy(out, t, n);
}

BOOL file_exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

BOOL dir_exists(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

char *read_file(const char *path, int maxbytes, int *len)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == INVALID_FILE_SIZE || (int)sz > maxbytes)
        sz = maxbytes;
    char *b = xalloc(sz + 1);
    DWORD got = 0;
    if (b && sz)
        ReadFile(f, b, sz, &got, NULL);
    CloseHandle(f);
    if (b)
        b[got] = 0;
    if (len)
        *len = got;
    return b;
}

BOOL write_file(const char *path, const char *data, int len)
{
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD w = 0;
    BOOL ok = WriteFile(f, data, len, &w, NULL) && (int)w == len;
    CloseHandle(f);
    return ok;
}

void ini_get(const char *sec, const char *key, const char *def, char *out, int n)
{
    GetPrivateProfileStringA(sec, key, def ? def : "", out, n, SHELL_INI);
}

int ini_get_int(const char *sec, const char *key, int def)
{
    return GetPrivateProfileIntA(sec, key, def, SHELL_INI);
}

void ini_set(const char *sec, const char *key, const char *val)
{
    WritePrivateProfileStringA(sec, key, val, SHELL_INI);
}

/* ------------------------------------------------------------------ registry: ADVAPI32 may be absent */
typedef LONG(WINAPI *RegOpenKeyExA_t)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI *RegQueryValueExA_t)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *RegCloseKey_t)(HKEY);
typedef LONG(WINAPI *RegCreateKeyExA_t)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
typedef LONG(WINAPI *RegSetValueExA_t)(HKEY, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
static RegOpenKeyExA_t pOpen;
static RegQueryValueExA_t pQuery;
static RegCloseKey_t pClose;
static RegCreateKeyExA_t pCreate;
static RegSetValueExA_t pSet;
static int reg_state;           /* 0 unknown, 1 present, -1 absent */

static BOOL reg_load(void)
{
    if (reg_state)
        return reg_state > 0;
    reg_state = -1;
    if (!file_exists("C:\\INFINITY\\SYSTEM\\ADVAPI32.DLL"))
        return FALSE;
    HMODULE m = LoadLibraryA("ADVAPI32.DLL");
    if (!m)
        return FALSE;
    pOpen = (RegOpenKeyExA_t)GetProcAddress(m, "RegOpenKeyExA");
    pQuery = (RegQueryValueExA_t)GetProcAddress(m, "RegQueryValueExA");
    pClose = (RegCloseKey_t)GetProcAddress(m, "RegCloseKey");
    pCreate = (RegCreateKeyExA_t)GetProcAddress(m, "RegCreateKeyExA");
    pSet = (RegSetValueExA_t)GetProcAddress(m, "RegSetValueExA");
    if (pOpen && pQuery && pClose)
        reg_state = 1;
    slog("registry %s", reg_state > 0 ? "available" : "not available, using defaults");
    return reg_state > 0;
}

BOOL reg_get(HKEY root, const char *sub, const char *value, char *out, int n)
{
    if (!reg_load())
        return FALSE;
    HKEY k;
    if (pOpen(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, sz = n - 1;
    LONG r = pQuery(k, value, NULL, &type, (BYTE *)out, &sz);
    pClose(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
        return FALSE;
    out[sz < (DWORD)n ? sz : (DWORD)n - 1] = 0;
    return out[0] != 0;
}

BOOL reg_set(HKEY root, const char *sub, const char *value, const char *data)
{
    if (!reg_load() || !pCreate || !pSet)
        return FALSE;
    HKEY k;
    DWORD disp;
    if (pCreate(root, sub, 0, NULL, 0, KEY_WRITE, NULL, &k, &disp) != ERROR_SUCCESS)
        return FALSE;
    LONG r = pSet(k, value, 0, REG_SZ, (const BYTE *)data, lstrlenA(data) + 1);
    pClose(k);
    return r == ERROR_SUCCESS;
}

/* "New Folder", "New Folder (2)", ... */
void unique_path(char *out, const char *dir, const char *base_in, const char *ext)
{
    char name[MAX_PATH], base[160];
    scopy(base, base_in, sizeof base);
    for (int i = 1; i < 1000; i++) {
        if (i == 1)
            wsprintfA(name, "%s%s", base, ext);
        else
            wsprintfA(name, "%s (%d)%s", base, i, ext);
        path_join(out, dir, name);
        if (GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES)
            return;
    }
}

int sort_names_cmp(const char *a, const char *b) { return lstrcmpiA(a, b); }

int dir_list(const char *dir, DENTRY *out, int max, BOOL sort)
{
    char pat[MAX_PATH];
    path_join(pat, dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int n = 0, visited = 0;
    do {
        if (++visited > 4096)
            break;
        if (!lstrcmpA(fd.cFileName, ".") || !lstrcmpA(fd.cFileName, ".."))
            continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            continue;
        if (n >= max)
            break;
        scopy(out[n].name, fd.cFileName, MAX_PATH);
        out[n].attr = fd.dwFileAttributes;
        out[n].size = fd.nFileSizeLow;
        out[n].mtime = fd.ftLastWriteTime;
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (sort) {
        /* folders first, then by name (insertion sort: lists are short) */
        for (int i = 1; i < n; i++) {
            DENTRY t = out[i];
            int j = i - 1;
            while (j >= 0) {
                BOOL td = (t.attr & FILE_ATTRIBUTE_DIRECTORY) != 0, jd = (out[j].attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
                int c = td != jd ? (td ? -1 : 1) : lstrcmpiA(t.name, out[j].name);
                if (c >= 0)
                    break;
                out[j + 1] = out[j];
                j--;
            }
            out[j + 1] = t;
        }
    }
    return n;
}
