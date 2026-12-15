/* Unicode ("W") entry points: convert and call the ANSI implementation. */
#include "k32.h"

#define WA(w, a) char a[MAX_PATH * 2]; if (w) k32_w2a(w, a, sizeof a); else a[0] = 0

static DWORD a2w_out(const char *a, DWORD alen, LPWSTR out, DWORD n)
{
    /* alen follows the ANSI API's convention: length without NUL on success,
     * required size (with NUL) when the buffer was too small */
    if (!out || n == 0)
        return alen;
    k32_a2w(a, out, n);
    return alen;
}

HANDLE WINAPI CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t)
{
    WA(n, an);
    return CreateFileA(n ? an : NULL, a, s, sa, d, f, t);
}
BOOL WINAPI DeleteFileW(LPCWSTR n) { WA(n, an); return DeleteFileA(an); }
BOOL WINAPI CreateDirectoryW(LPCWSTR n, LPSECURITY_ATTRIBUTES sa) { WA(n, an); return CreateDirectoryA(an, sa); }
BOOL WINAPI RemoveDirectoryW(LPCWSTR n) { WA(n, an); return RemoveDirectoryA(an); }
BOOL WINAPI MoveFileW(LPCWSTR a, LPCWSTR b) { WA(a, aa); WA(b, ab); return MoveFileA(aa, ab); }
BOOL WINAPI MoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f) { WA(a, aa); WA(b, ab); return MoveFileExA(aa, b ? ab : NULL, f); }
BOOL WINAPI CopyFileW(LPCWSTR a, LPCWSTR b, BOOL f) { WA(a, aa); WA(b, ab); return CopyFileA(aa, ab, f); }
DWORD WINAPI GetFileAttributesW(LPCWSTR n) { WA(n, an); return GetFileAttributesA(an); }
BOOL WINAPI SetFileAttributesW(LPCWSTR n, DWORD a) { WA(n, an); return SetFileAttributesA(an, a); }
BOOL WINAPI GetFileAttributesExW(LPCWSTR n, GET_FILEEX_INFO_LEVELS l, LPVOID o) { WA(n, an); return GetFileAttributesExA(an, l, o); }
BOOL WINAPI SetCurrentDirectoryW(LPCWSTR n) { WA(n, an); return SetCurrentDirectoryA(an); }

DWORD WINAPI GetCurrentDirectoryW(DWORD n, LPWSTR b)
{
    char a[MAX_PATH];
    DWORD r = GetCurrentDirectoryA(sizeof a, a);
    if (!b || n <= r)
        return r + 1;
    k32_a2w(a, b, n);
    return r;
}

DWORD WINAPI GetFullPathNameW(LPCWSTR in, DWORD n, LPWSTR out, LPWSTR *part)
{
    WA(in, ain);
    char a[MAX_PATH];
    LPSTR ap;
    DWORD r = GetFullPathNameA(ain, sizeof a, a, &ap);
    if (!r)
        return 0;
    if (!out || n <= r)
        return r + 1;
    k32_a2w(a, out, n);
    if (part)
        *part = ap ? out + (ap - a) : NULL;
    return r;
}

DWORD WINAPI GetShortPathNameW(LPCWSTR in, LPWSTR out, DWORD n)
{
    WA(in, ain);
    char a[MAX_PATH];
    DWORD r = GetShortPathNameA(ain, a, sizeof a);
    if (!r)
        return 0;
    if (!out || n <= r)
        return r + 1;
    k32_a2w(a, out, n);
    return r;
}

DWORD WINAPI GetLongPathNameW(LPCWSTR in, LPWSTR out, DWORD n)
{
    WA(in, ain);
    char a[MAX_PATH];
    DWORD r = GetLongPathNameA(ain, a, sizeof a);
    if (!r)
        return 0;
    if (!out || n <= r)
        return r + 1;
    k32_a2w(a, out, n);
    return r;
}

DWORD WINAPI GetTempPathW(DWORD n, LPWSTR b)
{
    char a[MAX_PATH];
    DWORD r = GetTempPathA(sizeof a, a);
    return a2w_out(a, r, b, n);
}

UINT WINAPI GetTempFileNameW(LPCWSTR d, LPCWSTR p, UINT u, LPWSTR out)
{
    WA(d, ad);
    WA(p, ap);
    char a[MAX_PATH];
    UINT r = GetTempFileNameA(ad, ap, u, a);
    if (r)
        k32_a2w(a, out, MAX_PATH);
    return r;
}

static void find_a2w(WIN32_FIND_DATAA *a, WIN32_FIND_DATAW *w)
{
    w->dwFileAttributes = a->dwFileAttributes;
    w->ftCreationTime = a->ftCreationTime;
    w->ftLastAccessTime = a->ftLastAccessTime;
    w->ftLastWriteTime = a->ftLastWriteTime;
    w->nFileSizeHigh = a->nFileSizeHigh;
    w->nFileSizeLow = a->nFileSizeLow;
    k32_a2w(a->cFileName, w->cFileName, MAX_PATH);
    k32_a2w(a->cAlternateFileName, w->cAlternateFileName, 14);
}

HANDLE WINAPI FindFirstFileW(LPCWSTR p, LPWIN32_FIND_DATAW fd)
{
    WA(p, ap);
    WIN32_FIND_DATAA a;
    HANDLE h = FindFirstFileA(ap, &a);
    if (h != INVALID_HANDLE_VALUE)
        find_a2w(&a, fd);
    return h;
}

BOOL WINAPI FindNextFileW(HANDLE h, LPWIN32_FIND_DATAW fd)
{
    WIN32_FIND_DATAA a;
    if (!FindNextFileA(h, &a))
        return FALSE;
    find_a2w(&a, fd);
    return TRUE;
}

HANDLE WINAPI FindFirstFileExW(LPCWSTR p, FINDEX_INFO_LEVELS l, LPVOID fd, FINDEX_SEARCH_OPS o, LPVOID f, DWORD fl)
{
    return FindFirstFileW(p, fd);
}

UINT WINAPI GetDriveTypeW(LPCWSTR r) { WA(r, ar); return GetDriveTypeA(r ? ar : NULL); }
BOOL WINAPI GetDiskFreeSpaceW(LPCWSTR r, LPDWORD a, LPDWORD b, LPDWORD c, LPDWORD d) { WA(r, ar); return GetDiskFreeSpaceA(r ? ar : NULL, a, b, c, d); }
BOOL WINAPI GetDiskFreeSpaceExW(LPCWSTR r, PULARGE_INTEGER a, PULARGE_INTEGER b, PULARGE_INTEGER c) { WA(r, ar); return GetDiskFreeSpaceExA(r ? ar : NULL, a, b, c); }

BOOL WINAPI GetVolumeInformationW(LPCWSTR r, LPWSTR vol, DWORD vn, LPDWORD ser, LPDWORD ml, LPDWORD fl, LPWSTR fs,
                                  DWORD fsn)
{
    WA(r, ar);
    char v[64], f[32];
    if (!GetVolumeInformationA(r ? ar : NULL, v, sizeof v, ser, ml, fl, f, sizeof f))
        return FALSE;
    if (vol && vn)
        k32_a2w(v, vol, vn);
    if (fs && fsn)
        k32_a2w(f, fs, fsn);
    return TRUE;
}

DWORD WINAPI SearchPathW(LPCWSTR path, LPCWSTR file, LPCWSTR ext, DWORD n, LPWSTR buf, LPWSTR *part)
{
    WA(path, ap);
    WA(file, af);
    WA(ext, ae);
    char out[MAX_PATH];
    LPSTR pp;
    DWORD r = SearchPathA(path ? ap : NULL, af, ext ? ae : NULL, sizeof out, out, &pp);
    if (!r)
        return 0;
    if (!buf || n <= r)
        return r + 1;
    k32_a2w(out, buf, n);
    if (part)
        *part = pp ? buf + (pp - out) : NULL;
    return r;
}

DWORD WINAPI GetEnvironmentVariableW(LPCWSTR n, LPWSTR b, DWORD sz)
{
    WA(n, an);
    char v[2048];
    DWORD r = GetEnvironmentVariableA(an, v, sizeof v);
    if (!r)
        return 0;
    if (!b || sz <= r)
        return r + 1;
    k32_a2w(v, b, sz);
    return r;
}

BOOL WINAPI SetEnvironmentVariableW(LPCWSTR n, LPCWSTR v)
{
    WA(n, an);
    char av[2048];
    if (v)
        k32_w2a(v, av, sizeof av);
    return SetEnvironmentVariableA(an, v ? av : NULL);
}

DWORD WINAPI ExpandEnvironmentStringsW(LPCWSTR s, LPWSTR d, DWORD n)
{
    char a[2048], out[4096];
    k32_w2a(s, a, sizeof a);
    DWORD r = ExpandEnvironmentStringsA(a, out, sizeof out);
    if (d && n >= r)
        k32_a2w(out, d, n);
    return r;
}

HANDLE WINAPI CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL m, BOOL i, LPCWSTR n) { WA(n, an); return CreateEventA(sa, m, i, n ? an : NULL); }
HANDLE WINAPI OpenEventW(DWORD a, BOOL i, LPCWSTR n) { WA(n, an); return OpenEventA(a, i, an); }
HANDLE WINAPI CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL o, LPCWSTR n) { WA(n, an); return CreateMutexA(sa, o, n ? an : NULL); }
HANDLE WINAPI OpenMutexW(DWORD a, BOOL i, LPCWSTR n) { WA(n, an); return OpenMutexA(a, i, an); }
HANDLE WINAPI CreateSemaphoreW(LPSECURITY_ATTRIBUTES sa, LONG i, LONG m, LPCWSTR n) { WA(n, an); return CreateSemaphoreA(sa, i, m, n ? an : NULL); }
HANDLE WINAPI OpenSemaphoreW(DWORD a, BOOL i, LPCWSTR n) { WA(n, an); return OpenSemaphoreA(a, i, an); }
HANDLE WINAPI CreateWaitableTimerW(LPSECURITY_ATTRIBUTES sa, BOOL m, LPCWSTR n) { WA(n, an); return CreateWaitableTimerA(sa, m, n ? an : NULL); }
HANDLE WINAPI CreateFileMappingW(HANDLE f, LPSECURITY_ATTRIBUTES sa, DWORD p, DWORD h, DWORD l, LPCWSTR n) { WA(n, an); return CreateFileMappingA(f, sa, p, h, l, n ? an : NULL); }
HANDLE WINAPI OpenFileMappingW(DWORD a, BOOL i, LPCWSTR n) { WA(n, an); return OpenFileMappingA(a, i, an); }

DWORD WINAPI FormatMessageW(DWORD f, LPCVOID src, DWORD id, DWORD lang, LPWSTR buf, DWORD n, va_list *args)
{
    char tmp[1024];
    DWORD r = FormatMessageA(f & ~FORMAT_MESSAGE_ALLOCATE_BUFFER, src, id, lang, tmp, sizeof tmp, args);
    if (!r)
        return 0;
    if (f & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        WCHAR *w = LocalAlloc(LMEM_FIXED, (r + 1) * 2);
        k32_a2w(tmp, w, r + 1);
        *(LPWSTR *)buf = w;
        return r;
    }
    if (n <= r)
        return 0;
    k32_a2w(tmp, buf, n);
    return r;
}

static const struct { DWORD id; const char *text; } msgs[] = {
    { 0, "The operation completed successfully." },
    { 1, "Incorrect function." },
    { 2, "The system cannot find the file specified." },
    { 3, "The system cannot find the path specified." },
    { 4, "The system cannot open the file." },
    { 5, "Access is denied." },
    { 6, "The handle is invalid." },
    { 8, "Not enough storage is available to process this command." },
    { 15, "The system cannot find the drive specified." },
    { 18, "There are no more files." },
    { 19, "The media is write protected." },
    { 21, "The device is not ready." },
    { 32, "The process cannot access the file because it is being used by another process." },
    { 39, "The disk is full." },
    { 80, "The file exists." },
    { 87, "The parameter is incorrect." },
    { 112, "There is not enough space on the disk." },
    { 120, "This function is not supported on this system." },
    { 122, "The data area passed to a system call is too small." },
    { 123, "The filename, directory name, or volume label syntax is incorrect." },
    { 126, "The specified module could not be found." },
    { 127, "The specified procedure could not be found." },
    { 145, "The directory is not empty." },
    { 183, "Cannot create a file when that file already exists." },
    { 193, "%1 is not a valid Win32 application." },
    { 1157, "One of the library files needed to run this application cannot be found." },
    { 10060, "A connection attempt failed because the connected party did not properly respond." },
    { 10061, "No connection could be made because the target machine actively refused it." },
};

DWORD WINAPI FormatMessageA(DWORD f, LPCVOID src, DWORD id, DWORD lang, LPSTR buf, DWORD n, va_list *args)
{
    char tmp[1024];
    const char *text = NULL;
    if (f & FORMAT_MESSAGE_FROM_STRING)
        text = src;
    else if (f & (FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_FROM_HMODULE)) {
        for (unsigned i = 0; i < sizeof msgs / sizeof msgs[0]; i++)
            if (msgs[i].id == id)
                text = msgs[i].text;
        if (!text) {
            rtl_snprintf(tmp, sizeof tmp, "Error %u.", (unsigned)id);
            text = tmp;
        }
    }
    if (!text) {
        set_last_error(ERROR_MR_MID_NOT_FOUND);
        return 0;
    }
    char out[1024];
    int k = 0;
    for (const char *p = text; *p && k < 1000; p++) {
        if (*p == '%' && !(f & FORMAT_MESSAGE_IGNORE_INSERTS)) {
            p++;
            if (*p >= '1' && *p <= '9') {
                int idx = *p - '1';
                while (p[1] >= '0' && p[1] <= '9')
                    idx = idx * 10 + (*++p - '0');
                const char *fmt = "%s";
                char fbuf[16];
                if (p[1] == '!') {
                    const char *e = p + 2;
                    int fl = 0;
                    fbuf[fl++] = '%';
                    while (*e && *e != '!' && fl < 14)
                        fbuf[fl++] = *e++;
                    fbuf[fl] = 0;
                    fmt = fbuf;
                    p = *e ? e : e - 1;
                }
                u32 v = 0;
                if (args) {
                    if (f & FORMAT_MESSAGE_ARGUMENT_ARRAY)
                        v = ((u32 *)args)[idx];
                    else {
                        va_list ap;
                        va_copy(ap, *args);
                        for (int i = 0; i <= idx; i++)
                            v = va_arg(ap, u32);
                        va_end(ap);
                    }
                }
                char ins[512];
                rtl_snprintf(ins, sizeof ins, fmt, v);
                for (char *q = ins; *q && k < 1000; q++)
                    out[k++] = *q;
                continue;
            }
            if (*p == 'n') { out[k++] = '\r'; out[k++] = '\n'; continue; }
            if (*p == 't') { out[k++] = '\t'; continue; }
            if (*p == '0') break;
            if (*p) out[k++] = *p;
            else break;
            continue;
        }
        out[k++] = *p;
    }
    if ((f & (FORMAT_MESSAGE_FROM_SYSTEM)) && k < 1000) {
        out[k++] = '\r';
        out[k++] = '\n';
    }
    out[k] = 0;
    if (f & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        char *m = LocalAlloc(LMEM_FIXED, k + 1);
        k_strcpy(m, out);
        *(LPSTR *)buf = m;
        return k;
    }
    if (n <= (DWORD)k) {
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    k_strcpy(buf, out);
    return k;
}
