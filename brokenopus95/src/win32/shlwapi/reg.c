/* SHLWAPI.DLL: registry helpers (on ADVAPI32, late-bound), URL/path
 * conversion, version and the no-op UI helpers. */
#define LATEREG_IMPLEMENT
#include "../shell32/latereg.h"

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

/* ------------------------------------------------------------------ registry */
static DWORD query_expand(HKEY k, LPCSTR value, DWORD *ptype, void *data, DWORD *pcb)
{
    DWORD type = 0, cb = pcb ? *pcb : 0;
    LONG r = lr_RegQueryValueExA(k, value, &type, data, pcb ? &cb : NULL);
    if ((r == ERROR_SUCCESS || r == ERROR_MORE_DATA) && type == REG_EXPAND_SZ && pcb) {
        /* expand in place; report REG_SZ like SHLWAPI does */
        char tmp[2048];
        if (r == ERROR_SUCCESS && data) {
            DWORD n = ExpandEnvironmentStringsA((LPCSTR)data, tmp, sizeof tmp);
            if (n > *pcb) {
                r = ERROR_MORE_DATA;
            } else if (n)
                lstrcpyA((LPSTR)data, tmp);
            cb = n;
        } else {
            /* size query: the expanded string may be longer */
            char *raw = HeapAlloc(GetProcessHeap(), 0, cb + 1);
            DWORD c2 = cb;
            if (raw && lr_RegQueryValueExA(k, value, NULL, (LPBYTE)raw, &c2) == ERROR_SUCCESS) {
                raw[c2 < cb + 1 ? c2 : cb] = 0;
                DWORD n = ExpandEnvironmentStringsA(raw, tmp, sizeof tmp);
                if (n > cb)
                    cb = n;
            }
            if (raw)
                HeapFree(GetProcessHeap(), 0, raw);
        }
        type = REG_SZ;
    }
    if (ptype)
        *ptype = type;
    if (pcb)
        *pcb = cb;
    return r;
}

DWORD WINAPI SHQueryValueExA(HKEY k, LPCSTR value, DWORD *res, DWORD *type, void *data, DWORD *cb)
{
    return query_expand(k, value, type, data, cb);
}

DWORD WINAPI SHGetValueA(HKEY root, LPCSTR sub, LPCSTR value, DWORD *type, void *data, DWORD *cb)
{
    HKEY k = root;
    if (sub && *sub) {
        LONG r = lr_RegOpenKeyExA(root, sub, 0, KEY_QUERY_VALUE, &k);
        if (r != ERROR_SUCCESS)
            return r;
    }
    DWORD r = query_expand(k, value, type, data, cb);
    if (k != root)
        lr_RegCloseKey(k);
    return r;
}

DWORD WINAPI SHSetValueA(HKEY root, LPCSTR sub, LPCSTR value, DWORD type, LPCVOID data, DWORD cb)
{
    HKEY k = root;
    if (sub && *sub) {
        LONG r = lr_RegCreateKeyExA(root, sub, &k);
        if (r != ERROR_SUCCESS)
            return r;
    }
    LONG r = lr_RegSetValueExA(k, value, type, data, cb);
    if (k != root)
        lr_RegCloseKey(k);
    return r;
}

DWORD WINAPI SHDeleteValueA(HKEY root, LPCSTR sub, LPCSTR value)
{
    HKEY k = root;
    if (sub && *sub) {
        LONG r = lr_RegOpenKeyExA(root, sub, 0, KEY_SET_VALUE, &k);
        if (r != ERROR_SUCCESS)
            return r;
    }
    LONG r = lr_RegDeleteValueA(k, value);
    if (k != root)
        lr_RegCloseKey(k);
    return r;
}

/* delete a key and everything below it */
DWORD WINAPI SHDeleteKeyA(HKEY root, LPCSTR sub)
{
    HKEY k;
    LONG r = lr_RegOpenKeyExA(root, sub, 0, KEY_ALL_ACCESS, &k);
    if (r != ERROR_SUCCESS)
        return r;
    char name[MAX_PATH];
    for (;;) {
        DWORD n = sizeof name;
        if (lr_RegEnumKeyExA(k, 0, name, &n) != ERROR_SUCCESS)
            break;
        if (SHDeleteKeyA(k, name) != ERROR_SUCCESS)
            break;
    }
    lr_RegCloseKey(k);
    return lr_RegDeleteKeyA(root, sub);
}

DWORD WINAPI SHDeleteEmptyKeyA(HKEY root, LPCSTR sub)
{
    HKEY k;
    LONG r = lr_RegOpenKeyExA(root, sub, 0, KEY_READ, &k);
    if (r != ERROR_SUCCESS)
        return r;
    char name[MAX_PATH];
    DWORD n = sizeof name, t, cb = 0;
    BOOL has_key = lr_RegEnumKeyExA(k, 0, name, &n) == ERROR_SUCCESS;
    n = sizeof name;
    BOOL has_val = lr_RegEnumValueA(k, 0, name, &n, &t, NULL, &cb) == ERROR_SUCCESS;
    lr_RegCloseKey(k);
    if (has_key || has_val)
        return ERROR_KEY_HAS_CHILDREN;
    return lr_RegDeleteKeyA(root, sub);
}

LONG WINAPI SHEnumKeyExA(HKEY k, DWORD i, LPSTR name, LPDWORD cch) { return lr_RegEnumKeyExA(k, i, name, cch); }
LONG WINAPI SHEnumValueA(HKEY k, DWORD i, LPSTR name, LPDWORD cch, LPDWORD type, LPVOID data, LPDWORD cb)
{
    return lr_RegEnumValueA(k, i, name, cch, type, data, cb);
}

/* SRRF_RT_* type filter bits */
LONG WINAPI SHRegGetValueA(HKEY root, LPCSTR sub, LPCSTR value, DWORD flags, DWORD *ptype, void *data, DWORD *pcb)
{
    DWORD type = 0;
    DWORD cb = pcb ? *pcb : 0;
    LONG r = SHGetValueA(root, sub, value, &type, data, pcb ? &cb : NULL);
    if (r == ERROR_SUCCESS || r == ERROR_MORE_DATA) {
        DWORD bit = 0;
        switch (type) {
        case REG_NONE: bit = 1; break;
        case REG_SZ: bit = 2; break;
        case REG_EXPAND_SZ: bit = 4; break;
        case REG_BINARY: bit = 8; break;
        case REG_DWORD: bit = 0x10; break;
        case REG_MULTI_SZ: bit = 0x20; break;
        case REG_QWORD: bit = 0x40; break;
        }
        if ((flags & 0xFFFF) && !(flags & bit) && !((flags & 4) == 0 && bit == 4 && (flags & 2)))
            r = ERROR_UNSUPPORTED_TYPE;
    }
    if (ptype)
        *ptype = type;
    if (pcb)
        *pcb = cb;
    return r;
}

/* W forms convert and call the A forms (the registry is ANSI underneath) */
static char *w2a(LPCWSTR w, char *buf, int n)
{
    if (!w)
        return NULL;
    WideCharToMultiByte(CP_ACP, 0, w, -1, buf, n, NULL, NULL);
    return buf;
}
DWORD WINAPI SHGetValueW(HKEY root, LPCWSTR sub, LPCWSTR value, DWORD *type, void *data, DWORD *cb)
{
    char s[MAX_PATH], v[MAX_PATH];
    DWORD t = 0, c = cb ? *cb : 0;
    char *tmp = (data && cb) ? HeapAlloc(GetProcessHeap(), 0, c + 1) : NULL;
    DWORD r = SHGetValueA(root, w2a(sub, s, MAX_PATH), w2a(value, v, MAX_PATH), &t, tmp, cb ? &c : NULL);
    if (r == ERROR_SUCCESS && (t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ)) {
        if (tmp) {
            int n = MultiByteToWideChar(CP_ACP, 0, tmp, c, NULL, 0);
            if ((DWORD)n * 2 > *cb)
                r = ERROR_MORE_DATA;
            else
                MultiByteToWideChar(CP_ACP, 0, tmp, c, data, n);
            c = n * 2;
        } else
            c *= 2;
    } else if (r == ERROR_SUCCESS && tmp)
        memcpy(data, tmp, c);
    if (tmp)
        HeapFree(GetProcessHeap(), 0, tmp);
    if (type)
        *type = t;
    if (cb)
        *cb = c;
    return r;
}
DWORD WINAPI SHSetValueW(HKEY root, LPCWSTR sub, LPCWSTR value, DWORD type, LPCVOID data, DWORD cb)
{
    char s[MAX_PATH], v[MAX_PATH];
    if (type == REG_SZ || type == REG_EXPAND_SZ) {
        char buf[2048];
        int n = WideCharToMultiByte(CP_ACP, 0, data, cb / 2, buf, sizeof buf - 1, NULL, NULL);
        buf[n] = 0;
        if (n && buf[n - 1])
            n++;
        return SHSetValueA(root, w2a(sub, s, MAX_PATH), w2a(value, v, MAX_PATH), type, buf, n);
    }
    return SHSetValueA(root, w2a(sub, s, MAX_PATH), w2a(value, v, MAX_PATH), type, data, cb);
}
DWORD WINAPI SHDeleteKeyW(HKEY root, LPCWSTR sub)
{
    char s[MAX_PATH];
    return SHDeleteKeyA(root, w2a(sub, s, MAX_PATH));
}
DWORD WINAPI SHDeleteValueW(HKEY root, LPCWSTR sub, LPCWSTR value)
{
    char s[MAX_PATH], v[MAX_PATH];
    return SHDeleteValueA(root, w2a(sub, s, MAX_PATH), w2a(value, v, MAX_PATH));
}
DWORD WINAPI SHDeleteEmptyKeyW(HKEY root, LPCWSTR sub)
{
    char s[MAX_PATH];
    return SHDeleteEmptyKeyA(root, w2a(sub, s, MAX_PATH));
}
DWORD WINAPI SHQueryValueExW(HKEY k, LPCWSTR value, DWORD *res, DWORD *type, void *data, DWORD *cb)
{
    WCHAR sub[1] = { 0 };
    return SHGetValueW(k, sub, value, type, data, cb);
}
LONG WINAPI SHRegGetValueW(HKEY root, LPCWSTR sub, LPCWSTR value, DWORD flags, DWORD *type, void *data, DWORD *cb)
{
    return SHGetValueW(root, sub, value, type, data, cb);
}

/* ------------------------------------------------------------------ URLs */
static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* "C:\a b\c.txt" -> "file:///C:/a%20b/c.txt"; "\\srv\x" -> "file://srv/x" */
HRESULT WINAPI UrlCreateFromPathA(LPCSTR path, LPSTR url, LPDWORD pcch, DWORD flags)
{
    char out[MAX_PATH * 3];
    int o = 0;
    if (!path || !url || !pcch)
        return E_INVALIDARG;
    int i = 0;
    while (path[i] && ((path[i] >= 'a' && path[i] <= 'z') || (path[i] >= 'A' && path[i] <= 'Z')))
        i++;
    if (i > 1 && path[i] == ':') {
        /* already a URL */
        DWORD l = lstrlenA(path);
        if (*pcch <= l) {
            *pcch = l + 1;
            return E_POINTER;
        }
        lstrcpyA(url, path);
        *pcch = l;
        return S_FALSE;
    }
    lstrcpyA(out, "file:");
    o = 5;
    const char *p = path;
    if (p[0] == '\\' && p[1] == '\\') {
        lstrcpyA(out + o, "//");
        o += 2;
        p += 2;
    } else {
        lstrcpyA(out + o, "///");
        o += 3;
    }
    for (; *p && o < (int)sizeof out - 4; p++) {
        unsigned char c = *p;
        if (c == '\\')
            out[o++] = '/';
        else if (c == ' ' || c == '%' || c == '#' || c < 0x20 || c >= 0x80) {
            static const char hx[] = "0123456789ABCDEF";
            out[o++] = '%';
            out[o++] = hx[c >> 4];
            out[o++] = hx[c & 15];
        } else
            out[o++] = c;
    }
    out[o] = 0;
    if (*pcch <= (DWORD)o) {
        *pcch = o + 1;
        return E_POINTER;
    }
    lstrcpyA(url, out);
    *pcch = o;
    return S_OK;
}

HRESULT WINAPI PathCreateFromUrlA(LPCSTR url, LPSTR path, LPDWORD pcch, DWORD flags)
{
    char out[MAX_PATH * 2];
    int o = 0;
    if (!url || !path || !pcch)
        return E_INVALIDARG;
    if (CompareStringA(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, url, 5, "file:", 5) != CSTR_EQUAL)
        return E_INVALIDARG;
    const char *p = url + 5;
    if (p[0] == '/' && p[1] == '/') {
        p += 2;
        if (p[0] == '/') {
            p++;
        } else if (!(p[0] && (p[1] == ':' || p[1] == '|'))) {
            /* file://server/share */
            if (lstrlenA(p) >= 9 && CompareStringA(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, p, 9, "localhost", 9) == CSTR_EQUAL)
                p += 10;
            else {
                out[o++] = '\\';
                out[o++] = '\\';
            }
        }
    }
    for (; *p && o < (int)sizeof out - 1; p++) {
        if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            out[o++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
            p += 2;
        } else if (*p == '/')
            out[o++] = '\\';
        else if (*p == '|' && o == 1)
            out[o++] = ':';
        else
            out[o++] = *p;
    }
    out[o] = 0;
    if (*pcch <= (DWORD)o) {
        *pcch = o + 1;
        return E_POINTER;
    }
    lstrcpyA(path, out);
    *pcch = o;
    return S_OK;
}

HRESULT WINAPI UrlCreateFromPathW(LPCWSTR path, LPWSTR url, LPDWORD pcch, DWORD flags)
{
    char a[MAX_PATH], u[MAX_PATH * 3];
    DWORD n = sizeof u;
    if (!path || !url || !pcch)
        return E_INVALIDARG;
    WideCharToMultiByte(CP_ACP, 0, path, -1, a, MAX_PATH, NULL, NULL);
    HRESULT hr = UrlCreateFromPathA(a, u, &n, flags);
    if (FAILED(hr))
        return hr;
    if (*pcch <= n) {
        *pcch = n + 1;
        return E_POINTER;
    }
    MultiByteToWideChar(CP_ACP, 0, u, -1, url, *pcch);
    *pcch = n;
    return hr;
}
HRESULT WINAPI PathCreateFromUrlW(LPCWSTR url, LPWSTR path, LPDWORD pcch, DWORD flags)
{
    char a[MAX_PATH * 3], p[MAX_PATH * 2];
    DWORD n = sizeof p;
    if (!url || !path || !pcch)
        return E_INVALIDARG;
    WideCharToMultiByte(CP_ACP, 0, url, -1, a, sizeof a, NULL, NULL);
    HRESULT hr = PathCreateFromUrlA(a, p, &n, flags);
    if (FAILED(hr))
        return hr;
    if (*pcch <= n) {
        *pcch = n + 1;
        return E_POINTER;
    }
    MultiByteToWideChar(CP_ACP, 0, p, -1, path, *pcch);
    *pcch = n;
    return hr;
}

BOOL WINAPI UrlIsFileUrlA(LPCSTR url)
{
    return url && CompareStringA(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, url, 5, "file:", 5) == CSTR_EQUAL;
}

/* %XX decoding in place or into out */
HRESULT WINAPI UrlUnescapeA(LPSTR url, LPSTR out, LPDWORD pcch, DWORD flags)
{
    char tmp[2048];
    int o = 0;
    if (!url)
        return E_INVALIDARG;
    for (const char *p = url; *p && o < (int)sizeof tmp - 1; p++) {
        if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            tmp[o++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
            p += 2;
        } else
            tmp[o++] = *p;
    }
    tmp[o] = 0;
    if (flags & 0x00100000 /* URL_UNESCAPE_INPLACE */) {
        lstrcpyA(url, tmp);
        return S_OK;
    }
    if (!out || !pcch)
        return E_INVALIDARG;
    if (*pcch <= (DWORD)o) {
        *pcch = o + 1;
        return E_POINTER;
    }
    lstrcpyA(out, tmp);
    *pcch = o;
    return S_OK;
}

HRESULT WINAPI UrlEscapeA(LPCSTR url, LPSTR out, LPDWORD pcch, DWORD flags)
{
    char tmp[2048];
    int o = 0;
    static const char hx[] = "0123456789ABCDEF";
    if (!url || !out || !pcch)
        return E_INVALIDARG;
    for (const unsigned char *p = (const unsigned char *)url; *p && o < (int)sizeof tmp - 4; p++) {
        if (*p == '#' || *p == '?')
            flags |= 0x80000000; /* stop escaping after query/fragment */
        if (!(flags & 0x80000000) && (*p <= ' ' || *p >= 0x7F || *p == '"' || *p == '<' || *p == '>' || *p == '%' ||
                                     *p == '{' || *p == '}' || *p == '|' || *p == '^' || *p == '`')) {
            tmp[o++] = '%';
            tmp[o++] = hx[*p >> 4];
            tmp[o++] = hx[*p & 15];
        } else
            tmp[o++] = *p;
    }
    tmp[o] = 0;
    if (*pcch <= (DWORD)o) {
        *pcch = o + 1;
        return E_POINTER;
    }
    lstrcpyA(out, tmp);
    *pcch = o;
    return S_OK;
}

/* ------------------------------------------------------------------ misc */
HRESULT WINAPI SHAutoComplete(HWND edit, DWORD flags) { return S_OK; }

typedef struct {
    DWORD cbSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformID;
} INF_DLLVERSIONINFO;

HRESULT WINAPI DllGetVersion(INF_DLLVERSIONINFO *v)
{
    if (!v || v->cbSize < sizeof *v)
        return E_INVALIDARG;
    v->dwMajorVersion = 4;
    v->dwMinorVersion = 71;
    v->dwBuildNumber = 1712;
    v->dwPlatformID = 1; /* DLLVER_PLATFORM_WINDOWS */
    return S_OK;
}

/* SHCreateStreamOnFile and friends need OLE32's IStream; not provided */
HRESULT WINAPI SHCreateStreamOnFileA(LPCSTR f, DWORD mode, void **out)
{
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}

int WINAPI SHAnsiToUnicode(LPCSTR a, LPWSTR w, int n)
{
    int r = MultiByteToWideChar(CP_ACP, 0, a, -1, w, n);
    if (!r && n > 0) {
        w[n - 1] = 0;
        r = n;
    }
    return r;
}
int WINAPI SHUnicodeToAnsi(LPCWSTR w, LPSTR a, int n)
{
    int r = WideCharToMultiByte(CP_ACP, 0, w, -1, a, n, NULL, NULL);
    if (!r && n > 0) {
        a[n - 1] = 0;
        r = n;
    }
    return r;
}
