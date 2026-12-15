/* VERSION.DLL: version resources (read from the file on disk, no loading),
 * VerQueryValue, and the installer helpers VerFindFile / VerInstallFile
 * (which expand compressed sources through LZ32). */
#include <windows.h>
#include <winver.h>
#include "../shell32/peres.h"

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return TRUE; }

/* a version block: WORD wLength, WORD wValueLength, WORD wType, WCHAR key[], pad, value, pad, children */
typedef struct {
    WORD len, vlen, type;
    WCHAR key[1];
} VBLOCK;

#define ALIGN4(x) (((x) + 3) & ~3u)

static const WCHAR *vb_key(const VBLOCK *b) { return b->key; }
static const BYTE *vb_value(const VBLOCK *b)
{
    int n = lstrlenW(b->key);
    return (const BYTE *)b + ALIGN4(6 + (n + 1) * 2);
}
static DWORD vb_value_bytes(const VBLOCK *b) { return b->type == 1 ? b->vlen * 2 : b->vlen; }
static const VBLOCK *vb_first_child(const VBLOCK *b)
{
    return (const VBLOCK *)(vb_value(b) + ALIGN4(vb_value_bytes(b)));
}
static const VBLOCK *vb_next(const VBLOCK *b) { return (const VBLOCK *)((const BYTE *)b + ALIGN4(b->len)); }

static BOOL key_eq(const WCHAR *k, const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        WCHAR a = k[i], c = (BYTE)s[i];
        if (!a)
            return FALSE;
        if (a >= 'a' && a <= 'z')
            a -= 32;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (a != c)
            return FALSE;
    }
    return k[n] == 0;
}

/* walk "\StringFileInfo\040904E4\ProductName" from the root block */
static const VBLOCK *find_block(const VBLOCK *root, const char *path)
{
    const VBLOCK *cur = root;
    const char *p = path;
    while (*p == '\\')
        p++;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\\')
            e++;
        int n = (int)(e - p);
        const VBLOCK *end = vb_next(cur), *c = vb_first_child(cur), *found = NULL;
        for (; c < end && c->len; c = vb_next(c))
            if (key_eq(vb_key(c), p, n)) {
                found = c;
                break;
            }
        if (!found)
            return NULL;
        cur = found;
        p = e;
        while (*p == '\\')
            p++;
    }
    return cur;
}

/* ------------------------------------------------------------------ reading */
static void *read_version(LPCSTR file, DWORD *size)
{
    PEFILE pe;
    char path[MAX_PATH];
    LPSTR fp;
    *size = 0;
    if (!file || !*file) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    lstrcpynA(path, file, MAX_PATH);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES && !SearchPathA(NULL, file, NULL, MAX_PATH, path, &fp)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return NULL;
    }
    if (!pe_open(path, &pe)) {
        SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
        return NULL;
    }
    DWORD n = 0;
    void *v = pe_find(&pe, RT_VERSION, MAKEINTRESOURCEA(VS_VERSION_INFO), 0, &n);
    if (!v)
        v = pe_nth(&pe, RT_VERSION, 0, &n, NULL);
    void *copy = NULL;
    if (v && n >= sizeof(VBLOCK)) {
        copy = HeapAlloc(GetProcessHeap(), 0, n);
        if (copy) {
            memcpy(copy, v, n);
            *size = n;
        }
    }
    pe_close(&pe);
    if (!copy)
        SetLastError(ERROR_RESOURCE_TYPE_NOT_FOUND);
    return copy;
}

/* the caller's buffer holds the resource followed by room for ANSI copies of its strings */
DWORD WINAPI GetFileVersionInfoSizeA(LPCSTR file, LPDWORD handle)
{
    DWORD n;
    if (handle)
        *handle = 0;
    void *v = read_version(file, &n);
    if (!v)
        return 0;
    HeapFree(GetProcessHeap(), 0, v);
    return ALIGN4(n) * 2 + 8;
}

BOOL WINAPI GetFileVersionInfoA(LPCSTR file, DWORD handle, DWORD len, LPVOID data)
{
    DWORD n;
    if (!data || !len) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    void *v = read_version(file, &n);
    if (!v)
        return FALSE;
    DWORD k = n < len ? n : len;
    memcpy(data, v, k);
    HeapFree(GetProcessHeap(), 0, v);
    VBLOCK *root = data;
    if (k >= 6 && root->len > k)
        root->len = (WORD)k;
    /* the ANSI scratch cursor lives just after the resource, when there is room for it */
    DWORD scratch = ALIGN4(k);
    if (scratch + 8 <= len) {
        *(DWORD *)((BYTE *)data + scratch) = 0x534E4156; /* 'VANS' */
        *(DWORD *)((BYTE *)data + scratch + 4) = len - scratch - 8;
    }
    return TRUE;
}

static WCHAR *a2w_path(LPCWSTR w, char *out)
{
    if (!w)
        return NULL;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, MAX_PATH, NULL, NULL);
    return (WCHAR *)out;
}

DWORD WINAPI GetFileVersionInfoSizeW(LPCWSTR file, LPDWORD handle)
{
    char a[MAX_PATH];
    return GetFileVersionInfoSizeA((LPCSTR)a2w_path(file, a), handle);
}
BOOL WINAPI GetFileVersionInfoW(LPCWSTR file, DWORD handle, DWORD len, LPVOID data)
{
    char a[MAX_PATH];
    return GetFileVersionInfoA((LPCSTR)a2w_path(file, a), handle, len, data);
}
DWORD WINAPI GetFileVersionInfoSizeExA(DWORD flags, LPCSTR file, LPDWORD handle) { return GetFileVersionInfoSizeA(file, handle); }
DWORD WINAPI GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR file, LPDWORD handle) { return GetFileVersionInfoSizeW(file, handle); }
BOOL WINAPI GetFileVersionInfoExA(DWORD flags, LPCSTR file, DWORD h, DWORD len, LPVOID data)
{
    return GetFileVersionInfoA(file, h, len, data);
}
BOOL WINAPI GetFileVersionInfoExW(DWORD flags, LPCWSTR file, DWORD h, DWORD len, LPVOID data)
{
    return GetFileVersionInfoW(file, h, len, data);
}

/* ------------------------------------------------------------------ queries */
static BOOL query(LPCVOID block, const char *sub, LPVOID *out, PUINT len, BOOL ansi)
{
    const VBLOCK *root = block;
    if (!block || !out) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *out = NULL;
    if (len)
        *len = 0;
    if (!sub || !*sub)
        sub = "\\";
    const VBLOCK *b = find_block(root, sub);
    if (!b) {
        SetLastError(ERROR_RESOURCE_TYPE_NOT_FOUND);
        return FALSE;
    }
    if (!b->vlen) {
        /* a block without a value: point at it */
        *out = (LPVOID)vb_value(b);
        return TRUE;
    }
    if (b->type == 1 && ansi) {
        /* a string value, wanted as ANSI: convert into the scratch area after the resource */
        BYTE *scr = (BYTE *)block + ALIGN4(root->len);
        DWORD *magic = (DWORD *)scr, *room = (DWORD *)(scr + 4);
        const WCHAR *w = (const WCHAR *)vb_value(b);
        int need = WideCharToMultiByte(CP_ACP, 0, w, b->vlen, NULL, 0, NULL, NULL) + 1;
        if (*magic == 0x534E4156 && *room >= (DWORD)need) {
            /* the scratch region is consumed from its end */
            char *dst = (char *)scr + 8 + (*room - need);
            int k = WideCharToMultiByte(CP_ACP, 0, w, b->vlen, dst, need, NULL, NULL);
            dst[k < need ? k : need - 1] = 0;
            *room -= need;
            *out = dst;
            if (len)
                *len = lstrlenA(dst) + 1;
            return TRUE;
        }
        /* no scratch space: narrow the string in place (it only gets shorter) */
        char *dst = (char *)vb_value(b);
        char tmp[1024];
        int k = WideCharToMultiByte(CP_ACP, 0, w, b->vlen, tmp, sizeof tmp - 1, NULL, NULL);
        tmp[k] = 0;
        lstrcpyA(dst, tmp);
        *out = dst;
        if (len)
            *len = lstrlenA(dst) + 1;
        return TRUE;
    }
    *out = (LPVOID)vb_value(b);
    if (len)
        *len = b->vlen;
    return TRUE;
}

BOOL WINAPI VerQueryValueA(LPCVOID block, LPCSTR sub, LPVOID *out, PUINT len)
{
    return query(block, sub, out, len, TRUE);
}

BOOL WINAPI VerQueryValueW(LPCVOID block, LPCWSTR sub, LPVOID *out, PUINT len)
{
    char a[256];
    if (!sub)
        return query(block, NULL, out, len, FALSE);
    WideCharToMultiByte(CP_ACP, 0, sub, -1, a, sizeof a, NULL, NULL);
    return query(block, a, out, len, FALSE);
}

/* ------------------------------------------------------------------ language names */
static const struct {
    WORD id;
    const char *name;
} langs[] = {
    { 0x0000, "Language Neutral" }, { 0x0401, "Arabic" },       { 0x0402, "Bulgarian" },
    { 0x0403, "Catalan" },          { 0x0404, "Traditional Chinese" }, { 0x0405, "Czech" },
    { 0x0406, "Danish" },           { 0x0407, "German" },       { 0x0408, "Greek" },
    { 0x0409, "English (United States)" }, { 0x040A, "Spanish (Traditional Sort)" }, { 0x040B, "Finnish" },
    { 0x040C, "French" },           { 0x040D, "Hebrew" },       { 0x040E, "Hungarian" },
    { 0x040F, "Icelandic" },        { 0x0410, "Italian" },      { 0x0411, "Japanese" },
    { 0x0412, "Korean" },           { 0x0413, "Dutch" },        { 0x0414, "Norwegian (Bokmal)" },
    { 0x0415, "Polish" },           { 0x0416, "Portuguese (Brazil)" }, { 0x0418, "Romanian" },
    { 0x0419, "Russian" },          { 0x041A, "Croatian" },     { 0x041B, "Slovak" },
    { 0x041D, "Swedish" },          { 0x041E, "Thai" },         { 0x041F, "Turkish" },
    { 0x0421, "Indonesian" },       { 0x0422, "Ukrainian" },    { 0x0424, "Slovenian" },
    { 0x0804, "Simplified Chinese" }, { 0x0807, "German (Switzerland)" }, { 0x0809, "English (United Kingdom)" },
    { 0x080A, "Spanish (Mexico)" }, { 0x080C, "French (Belgium)" }, { 0x0816, "Portuguese (Portugal)" },
    { 0x0C07, "German (Austria)" }, { 0x0C09, "English (Australia)" }, { 0x0C0A, "Spanish (Modern Sort)" },
    { 0x0C0C, "French (Canada)" },  { 0x1009, "English (Canada)" },
};

DWORD WINAPI VerLanguageNameA(DWORD lang, LPSTR out, DWORD n)
{
    const char *name = NULL;
    for (unsigned i = 0; i < sizeof langs / sizeof langs[0]; i++)
        if (langs[i].id == (WORD)lang)
            name = langs[i].name;
    if (!name) {
        /* primary language only */
        for (unsigned i = 0; i < sizeof langs / sizeof langs[0]; i++)
            if ((langs[i].id & 0x3FF) == (lang & 0x3FF) && langs[i].id) {
                name = langs[i].name;
                break;
            }
    }
    if (!name)
        name = "Unknown language";
    if (out && n) {
        lstrcpynA(out, name, n);
        return lstrlenA(out);
    }
    return lstrlenA(name);
}

DWORD WINAPI VerLanguageNameW(DWORD lang, LPWSTR out, DWORD n)
{
    char a[64];
    VerLanguageNameA(lang, a, sizeof a);
    if (out && n) {
        MultiByteToWideChar(CP_ACP, 0, a, -1, out, n);
        out[n - 1] = 0;
        return lstrlenW(out);
    }
    return lstrlenA(a);
}

/* ------------------------------------------------------------------ installer helpers */
static void join(char *out, const char *dir, const char *file)
{
    lstrcpynA(out, dir ? dir : "", MAX_PATH);
    int l = lstrlenA(out);
    if (l && out[l - 1] != '\\' && l < MAX_PATH - 1)
        out[l++] = '\\', out[l] = 0;
    lstrcpynA(out + l, file, MAX_PATH - l);
}

static BOOL exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static BOOL in_use(const char *p)
{
    HANDLE h = CreateFileA(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return FALSE;
}

static BOOL put_str(char *out, UINT *len, const char *s)
{
    UINT n = lstrlenA(s) + 1;
    BOOL ok = out && len && *len >= n;
    if (out && len && *len)
        lstrcpynA(out, s, *len);
    if (len)
        *len = n;
    return ok;
}

DWORD WINAPI VerFindFileA(DWORD flags, LPSTR file, LPSTR windir, LPSTR appdir, LPSTR curdir, PUINT curlen,
                          LPSTR destdir, PUINT destlen)
{
    char sys[MAX_PATH], win[MAX_PATH], p[MAX_PATH], cur[MAX_PATH] = "", dest[MAX_PATH];
    DWORD r = 0;
    GetSystemDirectoryA(sys, MAX_PATH);
    if (windir && *windir)
        lstrcpynA(win, windir, MAX_PATH);
    else
        GetWindowsDirectoryA(win, MAX_PATH);
    if (flags & VFFF_ISSHAREDFILE)
        lstrcpyA(dest, sys);
    else
        lstrcpynA(dest, appdir && *appdir ? appdir : win, MAX_PATH);
    if (file && *file) {
        const char *where[] = { sys, win, appdir };
        for (int i = 0; i < 3; i++) {
            if (!where[i] || !*where[i])
                continue;
            join(p, where[i], file);
            if (exists(p)) {
                lstrcpyA(cur, where[i]);
                break;
            }
        }
        if (cur[0]) {
            if (lstrcmpiA(cur, dest))
                r |= VFF_CURNEDEST;
            join(p, cur, file);
            if (in_use(p))
                r |= VFF_FILEINUSE;
        }
    }
    if (!put_str(curdir, curlen, cur))
        r |= VFF_BUFFTOOSMALL;
    if (!put_str(destdir, destlen, dest))
        r |= VFF_BUFFTOOSMALL;
    return r;
}

DWORD WINAPI VerFindFileW(DWORD flags, LPWSTR file, LPWSTR windir, LPWSTR appdir, LPWSTR curdir, PUINT curlen,
                          LPWSTR destdir, PUINT destlen)
{
    char f[MAX_PATH], w[MAX_PATH], a[MAX_PATH], c[MAX_PATH], d[MAX_PATH];
    UINT cl = MAX_PATH, dl = MAX_PATH;
    WideCharToMultiByte(CP_ACP, 0, file ? file : L"", -1, f, MAX_PATH, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, windir ? windir : L"", -1, w, MAX_PATH, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, appdir ? appdir : L"", -1, a, MAX_PATH, NULL, NULL);
    DWORD r = VerFindFileA(flags, f, w, a, c, &cl, d, &dl) & ~VFF_BUFFTOOSMALL;
    UINT need_c = cl, need_d = dl;
    if (curdir && curlen && *curlen)
        MultiByteToWideChar(CP_ACP, 0, c, -1, curdir, *curlen);
    if (destdir && destlen && *destlen)
        MultiByteToWideChar(CP_ACP, 0, d, -1, destdir, *destlen);
    if (curlen) {
        if (*curlen < need_c)
            r |= VFF_BUFFTOOSMALL;
        *curlen = need_c;
    }
    if (destlen) {
        if (*destlen < need_d)
            r |= VFF_BUFFTOOSMALL;
        *destlen = need_d;
    }
    return r;
}

/* file version (MS/LS) of a file, FALSE when it has none */
static BOOL file_version(const char *path, DWORD *ms, DWORD *ls, DWORD *lang)
{
    DWORD n;
    VBLOCK *v = read_version(path, &n);
    if (!v)
        return FALSE;
    BOOL ok = FALSE;
    if (v->vlen >= sizeof(VS_FIXEDFILEINFO)) {
        const VS_FIXEDFILEINFO *f = (const VS_FIXEDFILEINFO *)vb_value(v);
        if (f->dwSignature == VS_FFI_SIGNATURE) {
            *ms = f->dwFileVersionMS;
            *ls = f->dwFileVersionLS;
            ok = TRUE;
        }
    }
    *lang = 0;
    const VBLOCK *t = find_block(v, "\\VarFileInfo\\Translation");
    if (t && t->vlen >= 4)
        *lang = *(const DWORD *)vb_value(t);
    HeapFree(GetProcessHeap(), 0, v);
    return ok;
}

typedef INT(WINAPI *LZOPEN)(LPSTR, LPOFSTRUCT, WORD);
typedef LONG(WINAPI *LZCOPY)(INT, INT);
typedef void(WINAPI *LZCLOSE)(INT);

/* copy src to dst, expanding it when it is LZ-compressed */
static DWORD copy_expand(const char *src, const char *dst)
{
    HMODULE lz = LoadLibraryA("LZ32.DLL");
    LZOPEN op = lz ? (LZOPEN)GetProcAddress(lz, "LZOpenFileA") : NULL;
    LZCOPY cp = lz ? (LZCOPY)GetProcAddress(lz, "LZCopy") : NULL;
    LZCLOSE cl = lz ? (LZCLOSE)GetProcAddress(lz, "LZClose") : NULL;
    if (op && cp && cl) {
        OFSTRUCT o1, o2;
        char s[MAX_PATH], d[MAX_PATH];
        lstrcpynA(s, src, MAX_PATH);
        lstrcpynA(d, dst, MAX_PATH);
        INT a = op(s, &o1, OF_READ);
        if (a < 0)
            return VIF_CANNOTREADSRC;
        INT b = op(d, &o2, OF_CREATE);
        if (b < 0) {
            cl(a);
            return VIF_CANNOTCREATE;
        }
        LONG r = cp(a, b);
        cl(a);
        cl(b);
        if (r < 0) {
            DeleteFileA(dst);
            return r == -4 /* LZERROR_WRITE */ ? VIF_OUTOFSPACE : VIF_CANNOTREADSRC;
        }
        return 0;
    }
    if (!CopyFileA(src, dst, FALSE))
        return GetLastError() == ERROR_FILE_NOT_FOUND ? VIF_CANNOTREADSRC : VIF_CANNOTCREATE;
    return 0;
}

DWORD WINAPI VerInstallFileA(DWORD flags, LPSTR srcname, LPSTR dstname, LPSTR srcdir, LPSTR dstdir, LPSTR curdir,
                             LPSTR tmpfile, PUINT tmplen)
{
    char src[MAX_PATH], dst[MAX_PATH], tmp[MAX_PATH], cur[MAX_PATH], tmpname[MAX_PATH];
    DWORD r = 0;
    if (!srcname || !dstname)
        return VIF_CANNOTREADSRC;
    join(src, srcdir, srcname);
    join(dst, dstdir, dstname);
    if (!exists(src))
        return VIF_CANNOTREADSRC;
    /* a temporary copy next to the destination, unless the caller already made one */
    if (tmpfile && *tmpfile && tmplen) {
        join(tmp, dstdir, tmpfile);
        if (!exists(tmp))
            tmpfile[0] = 0;
    }
    if (!(tmpfile && *tmpfile)) {
        if (!GetTempFileNameA(dstdir && *dstdir ? dstdir : ".", "VER", 0, tmp))
            return VIF_CANNOTCREATE;
        DWORD e = copy_expand(src, tmp);
        if (e) {
            DeleteFileA(tmp);
            return e;
        }
    }
    lstrcpyA(tmpname, tmp + lstrlenA(dstdir ? dstdir : "") + ((dstdir && *dstdir && dstdir[lstrlenA(dstdir) - 1] != '\\') ? 1 : 0));
    if (exists(dst) && !(flags & VIFF_FORCEINSTALL)) {
        DWORD sm, sl, slang, dm, dl, dlang;
        BOOL sv = file_version(tmp, &sm, &sl, &slang), dv = file_version(dst, &dm, &dl, &dlang);
        if (sv && dv) {
            if (dm > sm || (dm == sm && dl > sl))
                r |= VIF_SRCOLD | VIF_MISMATCH;
            if (slang && dlang && LOWORD(slang) != LOWORD(dlang))
                r |= VIF_DIFFLANG | VIF_MISMATCH;
            if (slang && dlang && HIWORD(slang) != HIWORD(dlang))
                r |= VIF_DIFFCODEPG | VIF_MISMATCH;
        }
        if (in_use(dst))
            r |= VIF_FILEINUSE;
        if (r) {
            /* leave the temporary file for the caller to force later */
            r |= VIF_TEMPFILE;
            if (tmplen) {
                if (tmpfile && *tmplen > (UINT)lstrlenA(tmpname))
                    lstrcpyA(tmpfile, tmpname);
                else
                    r |= VIF_BUFFTOOSMALL;
                *tmplen = lstrlenA(tmpname) + 1;
            }
            return r;
        }
    }
    DWORD a = GetFileAttributesA(dst);
    if (a != INVALID_FILE_ATTRIBUTES) {
        if (a & FILE_ATTRIBUTE_READONLY) {
            DeleteFileA(tmp);
            return VIF_WRITEPROT;
        }
        if (!DeleteFileA(dst)) {
            r |= VIF_CANNOTDELETE | VIF_TEMPFILE;
            return r;
        }
    }
    if (!MoveFileA(tmp, dst)) {
        DeleteFileA(tmp);
        return VIF_CANNOTRENAME;
    }
    /* remove the old copy found elsewhere */
    if (curdir && *curdir && lstrcmpiA(curdir, dstdir ? dstdir : "") && !(flags & VIFF_DONTDELETEOLD)) {
        join(cur, curdir, dstname);
        if (exists(cur) && !DeleteFileA(cur))
            r |= VIF_CANNOTDELETECUR;
    }
    return r;
}

DWORD WINAPI VerInstallFileW(DWORD flags, LPWSTR srcname, LPWSTR dstname, LPWSTR srcdir, LPWSTR dstdir,
                             LPWSTR curdir, LPWSTR tmpfile, PUINT tmplen)
{
    char sn[MAX_PATH], dn[MAX_PATH], sd[MAX_PATH], dd[MAX_PATH], cd[MAX_PATH], tf[MAX_PATH] = "";
    UINT tl = MAX_PATH;
#define W2A(w, a) WideCharToMultiByte(CP_ACP, 0, (w) ? (w) : L"", -1, a, MAX_PATH, NULL, NULL)
    W2A(srcname, sn);
    W2A(dstname, dn);
    W2A(srcdir, sd);
    W2A(dstdir, dd);
    W2A(curdir, cd);
    if (tmpfile)
        W2A(tmpfile, tf);
#undef W2A
    DWORD r = VerInstallFileA(flags, sn, dn, sd, dd, cd, tf, &tl);
    if (tmpfile && tmplen && *tmplen)
        MultiByteToWideChar(CP_ACP, 0, tf, -1, tmpfile, *tmplen);
    if (tmplen)
        *tmplen = tl;
    return r;
}
