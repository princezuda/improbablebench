/* Files, directories, paths, drives and file mappings. */
#include "k32.h"

/* ------------------------------------------------------------------ time */
/* FILETIME: 100 ns ticks since 1601-01-01. FAT stores local time; Infinity 95
 * keeps local time == UTC so the two never disagree. */
static const u16 mdays[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };

static u64 days_from_1601(int y, int m, int d)
{
    u64 yy = y - 1601;
    u64 days = yy * 365 + yy / 4 - yy / 100 + yy / 400;
    days += mdays[(m - 1) % 12] + d - 1;
    bool leap = (y % 4 == 0 && y % 100) || y % 400 == 0;
    if (m > 2 && leap)
        days++;
    return days;
}

void k32_dos_to_filetime(WORD date, WORD time, FILETIME *ft)
{
    int y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    if (m < 1) m = 1;
    if (d < 1) d = 1;
    u64 t = days_from_1601(y, m, d) * 86400 + (time >> 11) * 3600 + ((time >> 5) & 63) * 60 + (time & 31) * 2;
    t *= 10000000ULL;
    ft->dwLowDateTime = (DWORD)t;
    ft->dwHighDateTime = (DWORD)(t >> 32);
}

BOOL WINAPI FileTimeToSystemTime(const FILETIME *ft, LPSYSTEMTIME st)
{
    u64 t = ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    u64 ms = t / 10000;
    u64 secs = ms / 1000;
    u64 days = secs / 86400;
    u32 rem = (u32)(secs % 86400);
    st->wMilliseconds = (WORD)(ms % 1000);
    st->wHour = rem / 3600;
    st->wMinute = (rem % 3600) / 60;
    st->wSecond = rem % 60;
    st->wDayOfWeek = (WORD)((days + 1) % 7);   /* 1601-01-01 was a Monday */
    int y = 1601;
    for (;;) {
        u32 len = ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 366 : 365;
        if (days < len)
            break;
        days -= len;
        y++;
    }
    bool leap = (y % 4 == 0 && y % 100) || y % 400 == 0;
    int m;
    for (m = 11; m > 0; m--) {
        u32 s = mdays[m] + (leap && m >= 2 ? 1 : 0);
        if (days >= s)
            break;
    }
    u32 s = mdays[m] + (leap && m >= 2 ? 1 : 0);
    st->wYear = y;
    st->wMonth = m + 1;
    st->wDay = (WORD)(days - s + 1);
    return TRUE;
}

BOOL WINAPI SystemTimeToFileTime(const SYSTEMTIME *st, LPFILETIME ft)
{
    if (st->wMonth < 1 || st->wMonth > 12 || st->wYear < 1601) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    u64 t = days_from_1601(st->wYear, st->wMonth, st->wDay) * 86400ULL + st->wHour * 3600 + st->wMinute * 60 +
            st->wSecond;
    t = t * 10000000ULL + st->wMilliseconds * 10000ULL;
    ft->dwLowDateTime = (DWORD)t;
    ft->dwHighDateTime = (DWORD)(t >> 32);
    return TRUE;
}

void k32_filetime_to_dos(const FILETIME *ft, WORD *date, WORD *time)
{
    SYSTEMTIME st;
    FileTimeToSystemTime(ft, &st);
    if (st.wYear < 1980)
        st.wYear = 1980;
    *date = ((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay;
    *time = (st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2);
}

BOOL WINAPI FileTimeToDosDateTime(const FILETIME *ft, LPWORD d, LPWORD t)
{
    k32_filetime_to_dos(ft, d, t);
    return TRUE;
}
BOOL WINAPI DosDateTimeToFileTime(WORD d, WORD t, LPFILETIME ft)
{
    k32_dos_to_filetime(d, t, ft);
    return TRUE;
}
BOOL WINAPI FileTimeToLocalFileTime(const FILETIME *a, LPFILETIME b)
{
    *b = *a;
    return TRUE;
}
BOOL WINAPI LocalFileTimeToFileTime(const FILETIME *a, LPFILETIME b)
{
    *b = *a;
    return TRUE;
}
LONG WINAPI CompareFileTime(const FILETIME *a, const FILETIME *b)
{
    u64 x = ((u64)a->dwHighDateTime << 32) | a->dwLowDateTime;
    u64 y = ((u64)b->dwHighDateTime << 32) | b->dwLowDateTime;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* ------------------------------------------------------------------ paths */
static char *cwd(void) { return inf_peb()->cwd_buf; }

static int normalize(const char *in, char *out)
{
    u32 r = SYSCALL(SYS_NORMALIZE_PATH, (u32)in, (u32)cwd(), (u32)out);
    return SYSERR(r) ? (int)r : 0;
}

DWORD WINAPI GetCurrentDirectoryA(DWORD n, LPSTR buf)
{
    const char *c = cwd();
    DWORD l = k_strlen(c);
    if (!buf || n <= l)
        return l + 1;
    k_strcpy(buf, c);
    return l;
}

BOOL WINAPI SetCurrentDirectoryA(LPCSTR path)
{
    char out[MAX_PATH];
    if (!path || normalize(path, out) < 0) {
        set_last_error(ERROR_INVALID_NAME);
        return FALSE;
    }
    struct inf_stat st;
    u32 r = SYSCALL(SYS_PATH_STAT, (u32)out, (u32)&st);
    if (SYSERR(r) || !(st.attr & FILE_ATTRIBUTE_DIRECTORY)) {
        /* a drive that is not ready (no disk in the floppy drive) says so */
        DWORD e = SYSERR(r) ? (DWORD)-(int)r : ERROR_PATH_NOT_FOUND;
        set_last_error(e == ERROR_NOT_READY || e == 1785 || e == 34 ? e : ERROR_PATH_NOT_FOUND);
        return FALSE;
    }
    k_strncpy0(cwd(), out, MAX_PATH);
    return TRUE;
}

DWORD WINAPI GetFullPathNameA(LPCSTR in, DWORD n, LPSTR buf, LPSTR *part)
{
    char out[MAX_PATH];
    if (!in || normalize(in, out) < 0) {
        set_last_error(ERROR_INVALID_NAME);
        return 0;
    }
    DWORD l = k_strlen(out);
    /* keep a trailing backslash the caller asked for */
    int il = k_strlen(in);
    if (il && (in[il - 1] == '\\' || in[il - 1] == '/') && out[l - 1] != '\\' && l + 1 < MAX_PATH) {
        out[l++] = '\\';
        out[l] = 0;
    }
    if (n <= l)
        return l + 1;
    k_strcpy(buf, out);
    if (part) {
        char *b = NULL;
        for (char *p = buf; *p; p++)
            if (*p == '\\')
                b = p + 1;
        *part = (b && *b) ? b : NULL;
    }
    return l;
}

DWORD WINAPI GetShortPathNameA(LPCSTR in, LPSTR out, DWORD n)
{
    char tmp[MAX_PATH];
    u32 r = SYSCALL(SYS_SHORT_NAME, (u32)in, (u32)tmp, sizeof tmp);
    if (K32_ERR(r))
        return 0;
    DWORD l = k_strlen(tmp);
    if (!out || n <= l)
        return l + 1;
    k_strcpy(out, tmp);
    return l;
}

DWORD WINAPI GetLongPathNameA(LPCSTR in, LPSTR out, DWORD n)
{
    char tmp[MAX_PATH];
    u32 r = SYSCALL(SYS_LONG_NAME, (u32)in, (u32)tmp, sizeof tmp);
    if (K32_ERR(r))
        return 0;
    DWORD l = k_strlen(tmp);
    if (!out || n <= l)
        return l + 1;
    k_strcpy(out, tmp);
    return l;
}

UINT WINAPI GetWindowsDirectoryA(LPSTR buf, UINT n)
{
    const char *d = "C:\\INFINITY";
    UINT l = k_strlen(d);
    if (!buf || n <= l)
        return l + 1;
    k_strcpy(buf, d);
    return l;
}

UINT WINAPI GetSystemDirectoryA(LPSTR buf, UINT n)
{
    const char *d = "C:\\INFINITY\\SYSTEM";
    UINT l = k_strlen(d);
    if (!buf || n <= l)
        return l + 1;
    k_strcpy(buf, d);
    return l;
}

UINT WINAPI GetSystemWindowsDirectoryA(LPSTR b, UINT n) { return GetWindowsDirectoryA(b, n); }

DWORD WINAPI GetTempPathA(DWORD n, LPSTR buf)
{
    const char *d = "C:\\INFINITY\\TEMP\\";
    CreateDirectoryA("C:\\INFINITY\\TEMP", NULL);
    DWORD l = k_strlen(d);
    if (!buf || n <= l)
        return l + 1;
    k_strcpy(buf, d);
    return l;
}

UINT WINAPI GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out)
{
    char pre[4] = { 0 };
    for (int i = 0; i < 3 && prefix && prefix[i]; i++)
        pre[i] = prefix[i];
    UINT u = unique ? unique : (GetTickCount() & 0xFFFF);
    for (int tries = 0; tries < 65536; tries++) {
        if (!u)
            u = 1;
        rtl_snprintf(out, MAX_PATH, "%s%s%s%04X.TMP", dir, (dir[0] && dir[k_strlen(dir) - 1] != '\\') ? "\\" : "",
                     pre, u & 0xFFFF);
        if (unique)
            return u;
        HANDLE h = CreateFileA(out, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            return u;
        }
        u++;
    }
    return 0;
}

/* ------------------------------------------------------------------ handles */
HANDLE WINAPI CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp,
                          DWORD attrs, HANDLE tmpl)
{
    if (!name) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    if (!k_stricmp(name, "CONIN$"))
        return CONSOLE_HANDLE_IN;
    if (!k_stricmp(name, "CONOUT$"))
        return CONSOLE_HANDLE_OUT;
    {
        /* CON, CON:, and any path ending in \CON: the console */
        const char *b = name;
        for (const char *p = name; *p; p++)
            if (*p == '\\' || *p == '/' || (*p == ':' && p[1]))
                b = p + 1;
        if (!k_stricmp(b, "CON") || !k_stricmp(b, "CON:"))
            return (access & GENERIC_WRITE) && !(access & GENERIC_READ) ? CONSOLE_HANDLE_OUT : CONSOLE_HANDLE_IN;
    }
    /* \\.\ devices (VxDs and the like) are not available */
    if (name[0] == '\\' && name[1] == '\\' && name[2] == '.' && name[3] == '\\') {
        inf_log("CreateFile on device %s refused", name);
        set_last_error(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    u32 r = SYSCALL(SYS_FILE_OPEN, (u32)name, access, share, disp, attrs);
    if (K32_ERR(r))
        return INVALID_HANDLE_VALUE;
    /* the kernel reports "existed" through the last error */
    return (HANDLE)r;
}

BOOL WINAPI ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov)
{
    if (got)
        *got = 0;
    if (h == CONSOLE_HANDLE_IN || h == (HANDLE)STD_INPUT_HANDLE) {
        extern BOOL WINAPI ReadConsoleA(HANDLE, LPVOID, DWORD, LPDWORD, LPVOID);
        return ReadConsoleA(h, buf, n, got, NULL);
    }
    if (ov) {
        LARGE_INTEGER li;
        li.LowPart = ov->Offset;
        li.HighPart = ov->OffsetHigh;
        SetFilePointerEx(h, li, NULL, FILE_BEGIN);
    }
    u32 r = SYSCALL(SYS_FILE_READ, (u32)h, (u32)buf, n);
    if (K32_ERR(r))
        return FALSE;
    if (got)
        *got = r;
    if (ov) {
        ov->Internal = 0;
        ov->InternalHigh = r;
        if (ov->hEvent)
            SetEvent(ov->hEvent);
    }
    return TRUE;
}

BOOL WINAPI WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD put, LPOVERLAPPED ov)
{
    if (put)
        *put = 0;
    if (k32_is_console_handle(h))
        return k32_console_write(h, buf, n, put);
    if (ov) {
        LARGE_INTEGER li;
        li.LowPart = ov->Offset;
        li.HighPart = ov->OffsetHigh;
        SetFilePointerEx(h, li, NULL, FILE_BEGIN);
    }
    u32 r = SYSCALL(SYS_FILE_WRITE, (u32)h, (u32)buf, n);
    if (K32_ERR(r))
        return FALSE;
    if (put)
        *put = r;
    if (ov) {
        ov->Internal = 0;
        ov->InternalHigh = r;
        if (ov->hEvent)
            SetEvent(ov->hEvent);
    }
    return TRUE;
}

BOOL WINAPI GetOverlappedResult(HANDLE h, LPOVERLAPPED ov, LPDWORD n, BOOL wait)
{
    if (n)
        *n = ov->InternalHigh;
    return TRUE;
}

BOOL WINAPI SetFilePointerEx(HANDLE h, LARGE_INTEGER dist, PLARGE_INTEGER newpos, DWORD method)
{
    u64 np = 0;
    u32 r = SYSCALL(SYS_FILE_SEEK, (u32)h, dist.LowPart, (u32)dist.HighPart, method, (u32)&np);
    if (K32_ERR(r))
        return FALSE;
    if (newpos)
        newpos->QuadPart = np;
    return TRUE;
}

DWORD WINAPI SetFilePointer(HANDLE h, LONG dist, PLONG high, DWORD method)
{
    LARGE_INTEGER li;
    li.LowPart = dist;
    li.HighPart = high ? *high : (dist < 0 ? -1 : 0);
    LARGE_INTEGER np;
    if (!SetFilePointerEx(h, li, &np, method))
        return INVALID_SET_FILE_POINTER;
    if (high)
        *high = np.HighPart;
    set_last_error(0);
    return np.LowPart;
}

DWORD WINAPI GetFileSize(HANDLE h, LPDWORD high)
{
    u64 sz = 0;
    u32 r = SYSCALL(SYS_FILE_SIZE, (u32)h, (u32)&sz);
    if (K32_ERR(r))
        return INVALID_FILE_SIZE;
    if (high)
        *high = (DWORD)(sz >> 32);
    return (DWORD)sz;
}

BOOL WINAPI GetFileSizeEx(HANDLE h, PLARGE_INTEGER sz)
{
    u64 s = 0;
    u32 r = SYSCALL(SYS_FILE_SIZE, (u32)h, (u32)&s);
    if (K32_ERR(r))
        return FALSE;
    sz->QuadPart = s;
    return TRUE;
}

BOOL WINAPI SetEndOfFile(HANDLE h) { return !K32_ERR(SYSCALL(SYS_FILE_SET_EOF, (u32)h)); }
BOOL WINAPI FlushFileBuffers(HANDLE h)
{
    if (k32_is_console_handle(h))
        return TRUE;
    return !K32_ERR(SYSCALL(SYS_FILE_FLUSH, (u32)h));
}

BOOL WINAPI CloseHandle(HANDLE h)
{
    if (k32_is_console_handle(h))
        return TRUE;
    if (!h || h == INVALID_HANDLE_VALUE) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return !K32_ERR(SYSCALL(SYS_CLOSE_HANDLE, (u32)h));
}

BOOL WINAPI DuplicateHandle(HANDLE sp, HANDLE h, HANDLE dp, LPHANDLE out, DWORD access, BOOL inherit, DWORD opts)
{
    if (k32_is_console_handle(h)) {
        if (out)
            *out = h;
        return TRUE;
    }
    u32 nh = 0;
    u32 r = SYSCALL(SYS_DUP_HANDLE, (u32)sp, (u32)h, (u32)dp, (u32)&nh, access, opts);
    if (K32_ERR(r))
        return FALSE;
    if (out)
        *out = (HANDLE)nh;
    return TRUE;
}

DWORD WINAPI GetFileType(HANDLE h)
{
    if (k32_is_console_handle(h))
        return FILE_TYPE_CHAR;
    u32 r = SYSCALL(SYS_FILE_TYPE, (u32)h);
    if (SYSERR(r))
        return FILE_TYPE_UNKNOWN;
    return r;
}

static void fill_find(const struct inf_stat *s, WIN32_FIND_DATAA *fd)
{
    memset(fd, 0, sizeof *fd);
    fd->dwFileAttributes = s->attr ? s->attr : FILE_ATTRIBUTE_NORMAL;
    k32_dos_to_filetime(s->wdate, s->wtime, &fd->ftLastWriteTime);
    k32_dos_to_filetime(s->cdate ? s->cdate : s->wdate, s->cdate ? s->ctime : s->wtime, &fd->ftCreationTime);
    k32_dos_to_filetime(s->adate ? s->adate : s->wdate, 0, &fd->ftLastAccessTime);
    fd->nFileSizeLow = s->size_lo;
    fd->nFileSizeHigh = s->size_hi;
    k_strncpy0(fd->cFileName, s->name, sizeof fd->cFileName);
    if (k_stricmp(s->name, s->short_name))
        k_strncpy0(fd->cAlternateFileName, s->short_name, sizeof fd->cAlternateFileName);
}

BOOL WINAPI GetFileInformationByHandle(HANDLE h, LPBY_HANDLE_FILE_INFORMATION info)
{
    struct inf_stat st;
    u32 r = SYSCALL(SYS_FILE_STAT, (u32)h, (u32)&st);
    if (K32_ERR(r))
        return FALSE;
    memset(info, 0, sizeof *info);
    info->dwFileAttributes = st.attr ? st.attr : FILE_ATTRIBUTE_NORMAL;
    k32_dos_to_filetime(st.wdate, st.wtime, &info->ftLastWriteTime);
    k32_dos_to_filetime(st.cdate ? st.cdate : st.wdate, st.ctime, &info->ftCreationTime);
    info->ftLastAccessTime = info->ftLastWriteTime;
    info->nFileSizeLow = st.size_lo;
    info->nNumberOfLinks = 1;
    info->dwVolumeSerialNumber = 0x19950824;
    info->nFileIndexLow = (DWORD)h;
    return TRUE;
}

BOOL WINAPI GetFileTime(HANDLE h, LPFILETIME c, LPFILETIME a, LPFILETIME w)
{
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(h, &i))
        return FALSE;
    if (c) *c = i.ftCreationTime;
    if (a) *a = i.ftLastAccessTime;
    if (w) *w = i.ftLastWriteTime;
    return TRUE;
}

BOOL WINAPI SetFileTime(HANDLE h, const FILETIME *c, const FILETIME *a, const FILETIME *w)
{
    WORD cd = 0, ct = 0, ad = 0, at = 0, wd = 0, wt = 0;
    if (c) k32_filetime_to_dos(c, &cd, &ct);
    if (a) k32_filetime_to_dos(a, &ad, &at);
    if (w) k32_filetime_to_dos(w, &wd, &wt);
    return !K32_ERR(SYSCALL(SYS_FILE_SET_TIMES, (u32)h, cd, ct, ad, wd, wt));
}

BOOL WINAPI LockFile(HANDLE h, DWORD a, DWORD b, DWORD c, DWORD d) { return TRUE; }
BOOL WINAPI UnlockFile(HANDLE h, DWORD a, DWORD b, DWORD c, DWORD d) { return TRUE; }
BOOL WINAPI LockFileEx(HANDLE h, DWORD f, DWORD r, DWORD a, DWORD b, LPOVERLAPPED o) { return TRUE; }
BOOL WINAPI UnlockFileEx(HANDLE h, DWORD r, DWORD a, DWORD b, LPOVERLAPPED o) { return TRUE; }
UINT WINAPI SetHandleCount(UINT n) { return n; }
void WINAPI SetFileApisToOEM(void) {}
void WINAPI SetFileApisToANSI(void) {}
BOOL WINAPI AreFileApisANSI(void) { return TRUE; }

/* ------------------------------------------------------------------ namespace */
BOOL WINAPI DeleteFileA(LPCSTR p) { return !K32_ERR(SYSCALL(SYS_DELETE, (u32)p)); }
BOOL WINAPI CreateDirectoryA(LPCSTR p, LPSECURITY_ATTRIBUTES sa) { return !K32_ERR(SYSCALL(SYS_MKDIR, (u32)p)); }
BOOL WINAPI CreateDirectoryExA(LPCSTR t, LPCSTR p, LPSECURITY_ATTRIBUTES sa) { return CreateDirectoryA(p, sa); }
BOOL WINAPI RemoveDirectoryA(LPCSTR p) { return !K32_ERR(SYSCALL(SYS_RMDIR, (u32)p)); }

BOOL WINAPI MoveFileA(LPCSTR a, LPCSTR b)
{
    u32 r = SYSCALL(SYS_RENAME, (u32)a, (u32)b);
    if ((int)r == -ERROR_NOT_SAME_DEVICE) {
        /* across drives: copy then delete */
        if (!CopyFileA(a, b, TRUE))
            return FALSE;
        return DeleteFileA(a);
    }
    return !K32_ERR(r);
}

BOOL WINAPI MoveFileExA(LPCSTR a, LPCSTR b, DWORD flags)
{
    if (!b)
        return DeleteFileA(a);
    if (flags & MOVEFILE_REPLACE_EXISTING) {
        DWORD at = GetFileAttributesA(b);
        if (at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY))
            DeleteFileA(b);
    }
    return MoveFileA(a, b);
}

BOOL WINAPI CopyFileA(LPCSTR src, LPCSTR dst, BOOL fail_exists)
{
    HANDLE a = CreateFileA(src, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (a == INVALID_HANDLE_VALUE)
        return FALSE;
    HANDLE b = CreateFileA(dst, GENERIC_WRITE, 0, NULL, fail_exists ? CREATE_NEW : CREATE_ALWAYS, 0, NULL);
    if (b == INVALID_HANDLE_VALUE) {
        CloseHandle(a);
        return FALSE;
    }
    char *buf = k32_alloc(65536);
    BOOL ok = buf != NULL;
    DWORD n;
    while (ok && ReadFile(a, buf, 65536, &n, NULL) && n) {
        DWORD w;
        if (!WriteFile(b, buf, n, &w, NULL) || w != n)
            ok = FALSE;
    }
    FILETIME ft;
    if (GetFileTime(a, NULL, NULL, &ft))
        SetFileTime(b, NULL, NULL, &ft);
    k32_free(buf);
    CloseHandle(a);
    CloseHandle(b);
    if (ok)
        SetFileAttributesA(dst, GetFileAttributesA(src));
    return ok;
}

BOOL WINAPI CopyFileExA(LPCSTR a, LPCSTR b, LPPROGRESS_ROUTINE r, LPVOID d, LPBOOL c, DWORD f)
{
    return CopyFileA(a, b, (f & COPY_FILE_FAIL_IF_EXISTS) != 0);
}

DWORD WINAPI GetFileAttributesA(LPCSTR p)
{
    if (!p)
        return INVALID_FILE_ATTRIBUTES;
    struct inf_stat st;
    u32 r = SYSCALL(SYS_PATH_STAT, (u32)p, (u32)&st);
    if (K32_ERR(r))
        return INVALID_FILE_ATTRIBUTES;
    return st.attr ? st.attr : FILE_ATTRIBUTE_NORMAL;
}

BOOL WINAPI GetFileAttributesExA(LPCSTR p, GET_FILEEX_INFO_LEVELS lvl, LPVOID out)
{
    struct inf_stat st;
    u32 r = SYSCALL(SYS_PATH_STAT, (u32)p, (u32)&st);
    if (K32_ERR(r))
        return FALSE;
    WIN32_FILE_ATTRIBUTE_DATA *d = out;
    d->dwFileAttributes = st.attr ? st.attr : FILE_ATTRIBUTE_NORMAL;
    k32_dos_to_filetime(st.wdate, st.wtime, &d->ftLastWriteTime);
    k32_dos_to_filetime(st.cdate ? st.cdate : st.wdate, st.ctime, &d->ftCreationTime);
    d->ftLastAccessTime = d->ftLastWriteTime;
    d->nFileSizeHigh = 0;
    d->nFileSizeLow = st.size_lo;
    return TRUE;
}

BOOL WINAPI SetFileAttributesA(LPCSTR p, DWORD a)
{
    if (a == FILE_ATTRIBUTE_NORMAL)
        a = 0;
    return !K32_ERR(SYSCALL(SYS_SET_ATTR, (u32)p, a & 0x27));
}

/* ------------------------------------------------------------------ find */
HANDLE WINAPI FindFirstFileA(LPCSTR pattern, LPWIN32_FIND_DATAA fd)
{
    struct inf_stat st;
    if (!pattern || !*pattern) {
        set_last_error(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    u32 r = SYSCALL(SYS_FIND_FIRST, (u32)pattern, (u32)&st);
    if (K32_ERR(r))
        return INVALID_HANDLE_VALUE;
    fill_find(&st, fd);
    return (HANDLE)r;
}

BOOL WINAPI FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd)
{
    struct inf_stat st;
    u32 r = SYSCALL(SYS_FIND_NEXT, (u32)h, (u32)&st);
    if (K32_ERR(r))
        return FALSE;
    fill_find(&st, fd);
    return TRUE;
}

BOOL WINAPI FindClose(HANDLE h) { return CloseHandle(h); }

HANDLE WINAPI FindFirstFileExA(LPCSTR p, FINDEX_INFO_LEVELS l, LPVOID fd, FINDEX_SEARCH_OPS o, LPVOID f, DWORD fl)
{
    return FindFirstFileA(p, fd);
}

HANDLE WINAPI FindFirstChangeNotificationA(LPCSTR p, BOOL sub, DWORD filter)
{
    /* a manual-reset event that is signalled every second: callers re-scan */
    return CreateEventA(NULL, TRUE, TRUE, NULL);
}
BOOL WINAPI FindNextChangeNotification(HANDLE h) { return TRUE; }
BOOL WINAPI FindCloseChangeNotification(HANDLE h) { return CloseHandle(h); }

DWORD WINAPI SearchPathA(LPCSTR path, LPCSTR file, LPCSTR ext, DWORD n, LPSTR buf, LPSTR *part)
{
    char cand[MAX_PATH];
    char dirs[6][MAX_PATH];
    int nd = 0;
    if (path) {
        /* semicolon separated */
        const char *p = path;
        while (*p && nd < 6) {
            int k = 0;
            while (*p && *p != ';' && k < MAX_PATH - 1)
                dirs[nd][k++] = *p++;
            dirs[nd][k] = 0;
            if (k)
                nd++;
            if (*p == ';')
                p++;
        }
    } else {
        GetModuleFileNameA(NULL, dirs[nd], MAX_PATH);
        char *b = dirs[nd];
        for (char *q = dirs[nd]; *q; q++)
            if (*q == '\\')
                b = q;
        *b = 0;
        nd++;
        k_strcpy(dirs[nd++], cwd());
        k_strcpy(dirs[nd++], "C:\\INFINITY\\SYSTEM");
        k_strcpy(dirs[nd++], "C:\\INFINITY");
    }
    bool has_ext = false;
    for (const char *q = file; *q; q++) {
        if (*q == '.')
            has_ext = true;
        if (*q == '\\')
            has_ext = false;
    }
    for (int i = 0; i < nd + 1; i++) {
        if (i == nd) {
            /* absolute or relative as given */
            rtl_snprintf(cand, sizeof cand, "%s%s", file, (!has_ext && ext) ? ext : "");
        } else {
            rtl_snprintf(cand, sizeof cand, "%s\\%s%s", dirs[i], file, (!has_ext && ext) ? ext : "");
        }
        DWORD a = GetFileAttributesA(cand);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY))
            return GetFullPathNameA(cand, n, buf, part);
    }
    set_last_error(ERROR_FILE_NOT_FOUND);
    return 0;
}

/* ------------------------------------------------------------------ drives */
DWORD WINAPI GetLogicalDrives(void) { return SYSCALL0(SYS_DRIVES); }

DWORD WINAPI GetLogicalDriveStringsA(DWORD n, LPSTR buf)
{
    DWORD m = GetLogicalDrives(), need = 0;
    for (int i = 0; i < 26; i++)
        if (m & (1u << i))
            need += 4;
    if (n < need + 1)
        return need + 1;
    char *p = buf;
    for (int i = 0; i < 26; i++)
        if (m & (1u << i)) {
            *p++ = 'A' + i;
            *p++ = ':';
            *p++ = '\\';
            *p++ = 0;
        }
    *p = 0;
    return need;
}

UINT WINAPI GetDriveTypeA(LPCSTR root)
{
    char d = root ? root[0] : cwd()[0];
    return SYSCALL(SYS_DRIVE_TYPE, (u32)(u8)k_toupper(d));
}

BOOL WINAPI GetDiskFreeSpaceA(LPCSTR root, LPDWORD spc, LPDWORD bps, LPDWORD freec, LPDWORD total)
{
    u32 info[3];
    char d = root ? root[0] : cwd()[0];
    u32 r = SYSCALL(SYS_DISK_FREE, (u32)(u8)k_toupper(d), (u32)info, 0);
    if (K32_ERR(r))
        return FALSE;
    if (GetDriveTypeA(root) == DRIVE_CDROM) {
        /* CDFS: 2048-byte sectors, one per cluster, nothing free */
        if (spc) *spc = 1;
        if (bps) *bps = info[2];
        if (freec) *freec = 0;
        if (total) *total = info[0];
        return TRUE;
    }
    /* Win95 callers multiply these together in 32 bits: keep the product under 2 GB */
    DWORD sectors_per = info[2] / 512;
    DWORD fr = info[1], tot = info[0];
    while ((u64)tot * sectors_per * 512 > 0x7FFF8000ULL && tot > 1) {
        tot >>= 1;
        fr >>= 1;
    }
    if (spc) *spc = sectors_per;
    if (bps) *bps = 512;
    if (freec) *freec = fr;
    if (total) *total = tot;
    return TRUE;
}

BOOL WINAPI GetDiskFreeSpaceExA(LPCSTR root, PULARGE_INTEGER avail, PULARGE_INTEGER total, PULARGE_INTEGER freeb)
{
    u32 info[3];
    char d = root ? root[0] : cwd()[0];
    u32 r = SYSCALL(SYS_DISK_FREE, (u32)(u8)k_toupper(d), (u32)info, 0);
    if (K32_ERR(r))
        return FALSE;
    if (avail) avail->QuadPart = (u64)info[1] * info[2];
    if (total) total->QuadPart = (u64)info[0] * info[2];
    if (freeb) freeb->QuadPart = (u64)info[1] * info[2];
    return TRUE;
}

BOOL WINAPI GetVolumeInformationA(LPCSTR root, LPSTR vol, DWORD vn, LPDWORD serial, LPDWORD maxlen, LPDWORD flags,
                                  LPSTR fs, DWORD fsn)
{
    u32 info[3], extra[2] = { 255, FS_CASE_IS_PRESERVED | FS_UNICODE_STORED_ON_DISK };
    char names[48], label[36];
    memset(names, 0, sizeof names);
    label[0] = 0;
    char d = root ? root[0] : cwd()[0];
    u32 r = SYSCALL(SYS_DISK_FREE, (u32)(u8)k_toupper(d), (u32)info, (u32)names, (u32)label, (u32)extra);
    if (K32_ERR(r))
        return FALSE;
    if (vol && vn)
        k_strncpy0(vol, label[0] ? label : names, vn);
    if (fs && fsn)
        k_strncpy0(fs, names[16] ? names + 16 : "FAT", fsn);
    u32 ks = *(u32 *)(names + 32);
    if (serial)
        *serial = ks ? ks : 0x19950824 + k_toupper(d);
    if (maxlen)
        *maxlen = extra[0];
    if (flags)
        *flags = extra[1];
    return TRUE;
}

BOOL WINAPI SetVolumeLabelA(LPCSTR r, LPCSTR l) { return FALSE; }

DWORD WINAPI QueryDosDeviceA(LPCSTR dev, LPSTR buf, DWORD n)
{
    set_last_error(ERROR_FILE_NOT_FOUND);
    return 0;
}

BOOL WINAPI DeviceIoControl(HANDLE h, DWORD code, LPVOID in, DWORD inl, LPVOID out, DWORD outl, LPDWORD ret,
                            LPOVERLAPPED ov)
{
    set_last_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* ------------------------------------------------------------------ Win16-era file API */
HFILE WINAPI _lopen(LPCSTR path, int mode)
{
    DWORD acc = (mode & 3) == OF_WRITE ? GENERIC_WRITE : (mode & 3) == OF_READWRITE ? GENERIC_READ | GENERIC_WRITE
                                                                                    : GENERIC_READ;
    HANDLE h = CreateFileA(path, acc, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? HFILE_ERROR : (HFILE)(u32)h;
}
HFILE WINAPI _lcreat(LPCSTR path, int attr)
{
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, attr, NULL);
    return h == INVALID_HANDLE_VALUE ? HFILE_ERROR : (HFILE)(u32)h;
}
UINT WINAPI _lread(HFILE f, LPVOID buf, UINT n)
{
    DWORD got;
    return ReadFile((HANDLE)(u32)f, buf, n, &got, NULL) ? got : HFILE_ERROR;
}
long WINAPI _hread(HFILE f, LPVOID buf, long n) { return _lread(f, buf, n); }
UINT WINAPI _lwrite(HFILE f, LPCCH buf, UINT n)
{
    DWORD put;
    if (n == 0) {
        SetEndOfFile((HANDLE)(u32)f);
        return 0;
    }
    return WriteFile((HANDLE)(u32)f, buf, n, &put, NULL) ? put : HFILE_ERROR;
}
long WINAPI _hwrite(HFILE f, LPCCH buf, long n) { return _lwrite(f, buf, n); }
LONG WINAPI _llseek(HFILE f, LONG off, int origin) { return SetFilePointer((HANDLE)(u32)f, off, NULL, origin); }
HFILE WINAPI _lclose(HFILE f) { return CloseHandle((HANDLE)(u32)f) ? 0 : HFILE_ERROR; }

HFILE WINAPI OpenFile(LPCSTR name, LPOFSTRUCT of, UINT style)
{
    char full[MAX_PATH];
    if (of) {
        memset(of, 0, sizeof *of);
        of->cBytes = sizeof *of;
    }
    if (style & OF_PARSE) {
        GetFullPathNameA(name, MAX_PATH, full, NULL);
        if (of)
            k_strncpy0(of->szPathName, full, sizeof of->szPathName);
        return 0;
    }
    if (!SearchPathA(NULL, name, NULL, MAX_PATH, full, NULL))
        GetFullPathNameA(name, MAX_PATH, full, NULL);
    if (of)
        k_strncpy0(of->szPathName, full, sizeof of->szPathName);
    if (style & OF_EXIST)
        return GetFileAttributesA(full) != INVALID_FILE_ATTRIBUTES ? 1 : HFILE_ERROR;
    if (style & OF_DELETE)
        return DeleteFileA(full) ? 1 : HFILE_ERROR;
    HANDLE h;
    if (style & OF_CREATE)
        h = CreateFileA(full, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    else {
        DWORD acc = (style & 3) == OF_WRITE ? GENERIC_WRITE : (style & 3) == OF_READWRITE
                                                                   ? GENERIC_READ | GENERIC_WRITE
                                                                   : GENERIC_READ;
        h = CreateFileA(full, acc, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (of)
            of->nErrCode = (WORD)GetLastError();
        return HFILE_ERROR;
    }
    return (HFILE)(u32)h;
}

/* ------------------------------------------------------------------ file mapping */
HANDLE WINAPI CreateFileMappingA(HANDLE f, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCSTR name)
{
    u32 size = lo;
    if (f != INVALID_HANDLE_VALUE && !size)
        size = GetFileSize(f, NULL);
    u32 r = SYSCALL(SYS_SECTION_CREATE, (u32)f, size, prot, (u32)name);
    if (K32_ERR(r))
        return NULL;
    return (HANDLE)r;
}

HANDLE WINAPI OpenFileMappingA(DWORD access, BOOL inherit, LPCSTR name)
{
    u32 r = SYSCALL(SYS_SECTION_OPEN, (u32)name);
    return K32_ERR(r) ? NULL : (HANDLE)r;
}

LPVOID WINAPI MapViewOfFileEx(HANDLE h, DWORD access, DWORD hi, DWORD lo, SIZE_T n, LPVOID addr)
{
    DWORD prot = (access & FILE_MAP_WRITE) || access == FILE_MAP_ALL_ACCESS ? PAGE_READWRITE : PAGE_READONLY;
    if (access & FILE_MAP_COPY)
        prot = PAGE_READWRITE;
    u32 r = SYSCALL(SYS_SECTION_MAP, (u32)h, (u32)addr, lo, n, prot);
    if (K32_ERR(r))
        return NULL;
    return (LPVOID)r;
}

LPVOID WINAPI MapViewOfFile(HANDLE h, DWORD access, DWORD hi, DWORD lo, SIZE_T n)
{
    return MapViewOfFileEx(h, access, hi, lo, n, NULL);
}

BOOL WINAPI UnmapViewOfFile(LPCVOID p)
{
    SYSCALL(SYS_SECTION_FLUSH, (u32)p);
    return !K32_ERR(SYSCALL(SYS_SECTION_UNMAP, (u32)p));
}

BOOL WINAPI FlushViewOfFile(LPCVOID p, SIZE_T n) { return !K32_ERR(SYSCALL(SYS_SECTION_FLUSH, (u32)p)); }

/* ------------------------------------------------------------------ pipes */
BOOL WINAPI CreatePipe(PHANDLE r, PHANDLE w, LPSECURITY_ATTRIBUTES sa, DWORD size)
{
    u32 h[2];
    u32 res = SYSCALL(SYS_CREATE_PIPE, (u32)h, size);
    if (K32_ERR(res))
        return FALSE;
    *r = (HANDLE)h[0];
    *w = (HANDLE)h[1];
    return TRUE;
}

BOOL WINAPI PeekNamedPipe(HANDLE h, LPVOID buf, DWORD n, LPDWORD read, LPDWORD avail, LPDWORD left)
{
    u32 r = SYSCALL(SYS_PIPE_PEEK, (u32)h);
    if (K32_ERR(r))
        return FALSE;
    if (avail)
        *avail = r;
    if (read)
        *read = 0;
    if (left)
        *left = 0;
    return TRUE;
}
