/* File system functions: stat, find, directories, paths, attributes, times. */
#include "crt.h"

struct crt_stat {
    u32 st_dev;
    u16 st_ino;
    u16 st_mode;
    s16 st_nlink, st_uid, st_gid;
    u16 pad;
    u32 st_rdev;
    s32 st_size;
    s32 st_atime, st_mtime, st_ctime;
};

struct crt_stati64 {
    u32 st_dev;
    u16 st_ino;
    u16 st_mode;
    s16 st_nlink, st_uid, st_gid;
    u16 pad;
    u32 st_rdev;
    u32 pad2;
    s64 st_size;
    s32 st_atime, st_mtime, st_ctime;
    u32 pad3;
};

struct crt_stat64 {     /* _stat64 (later runtimes): 64-bit times and size */
    u32 st_dev;
    u16 st_ino;
    u16 st_mode;
    s16 st_nlink, st_uid, st_gid;
    u16 pad;
    u32 st_rdev;
    u32 pad2;
    s64 st_size;
    s64 st_atime, st_mtime, st_ctime;
};

static time_t ft_or(const FILETIME *a, const FILETIME *fallback)
{
    if (a->dwLowDateTime || a->dwHighDateTime)
        return crt_filetime_to_time(a);
    if (fallback && (fallback->dwLowDateTime || fallback->dwHighDateTime))
        return crt_filetime_to_time(fallback);
    return -1;
}

static int has_ext(const char *path, const char *ext)
{
    size_t n = strlen(path), e = strlen(ext);
    return n >= e && !_stricmp(path + n - e, ext);
}

static unsigned short perm_bits(DWORD attr, const char *path)
{
    unsigned short m;
    if (attr & FILE_ATTRIBUTE_DIRECTORY)
        m = _S_IFDIR | _S_IEXEC;
    else
        m = _S_IFREG;
    m |= (attr & FILE_ATTRIBUTE_READONLY) ? _S_IREAD : (_S_IREAD | _S_IWRITE);
    if (path && (has_ext(path, ".exe") || has_ext(path, ".com") || has_ext(path, ".bat") || has_ext(path, ".cmd")))
        m |= _S_IEXEC;
    m |= (m & 0700) >> 3;
    m |= (m & 0700) >> 6;
    return m;
}

static int drive_of(const char *path)
{
    if (path[0] && path[1] == ':') {
        int c = toupper((unsigned char)path[0]);
        return c >= 'A' && c <= 'Z' ? c - 'A' : 0;
    }
    char cwd[MAX_PATH];
    if (GetCurrentDirectoryA(sizeof cwd, cwd) && cwd[1] == ':')
        return toupper((unsigned char)cwd[0]) - 'A';
    return 2;
}

/* shared worker: fills a 64-bit record, callers narrow it */
static int stat_path(const char *path, struct crt_stat64 *st)
{
    if (!path || strpbrk(path, "?*")) {
        errno = ENOENT;
        crt_td()->doserrno = 0;
        return -1;
    }
    memset(st, 0, sizeof *st);
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        _dosmaperr(GetLastError());
        if (errno == EINVAL)
            errno = ENOENT;
        return -1;
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(path, &fd);
    st->st_mode = perm_bits(attr, path);
    st->st_nlink = 1;
    st->st_dev = st->st_rdev = drive_of(path);
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        st->st_size = ((s64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        st->st_mtime = ft_or(&fd.ftLastWriteTime, NULL);
        st->st_atime = ft_or(&fd.ftLastAccessTime, &fd.ftLastWriteTime);
        st->st_ctime = ft_or(&fd.ftCreationTime, &fd.ftLastWriteTime);
    } else {
        /* a root directory: no directory entry describes it */
        st->st_atime = st->st_mtime = st->st_ctime = 315532800;   /* 1980-01-01 */
    }
    return 0;
}

static int stat_fd(int fd, struct crt_stat64 *st)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    memset(st, 0, sizeof *st);
    HANDLE h = (HANDLE)_get_osfhandle_i(fd);
    DWORD t = GetFileType(h) & 0xFF;
    st->st_dev = st->st_rdev = fd;
    st->st_nlink = 1;
    if (t == FILE_TYPE_CHAR || t == FILE_TYPE_PIPE) {
        st->st_mode = t == FILE_TYPE_CHAR ? _S_IFCHR : _S_IFIFO;
        if (t == FILE_TYPE_PIPE) {
            DWORD avail = 0;
            if (PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL))
                st->st_size = avail;
        }
        return 0;
    }
    if (t != FILE_TYPE_DISK) {
        errno = EBADF;
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    st->st_mode = perm_bits(bi.dwFileAttributes & ~FILE_ATTRIBUTE_DIRECTORY, NULL);
    st->st_size = ((s64)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    st->st_mtime = ft_or(&bi.ftLastWriteTime, NULL);
    st->st_atime = ft_or(&bi.ftLastAccessTime, &bi.ftLastWriteTime);
    st->st_ctime = ft_or(&bi.ftCreationTime, &bi.ftLastWriteTime);
    return 0;
}

long _get_osfhandle_i(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    return io ? (long)io->osfhnd : -1;
}

static void narrow_stat(const struct crt_stat64 *s, struct crt_stat *d)
{
    memset(d, 0, sizeof *d);
    d->st_dev = s->st_dev;
    d->st_ino = s->st_ino;
    d->st_mode = s->st_mode;
    d->st_nlink = s->st_nlink;
    d->st_rdev = s->st_rdev;
    d->st_size = (s32)s->st_size;
    d->st_atime = (s32)s->st_atime;
    d->st_mtime = (s32)s->st_mtime;
    d->st_ctime = (s32)s->st_ctime;
}

static void i64_stat(const struct crt_stat64 *s, struct crt_stati64 *d)
{
    memset(d, 0, sizeof *d);
    d->st_dev = s->st_dev;
    d->st_ino = s->st_ino;
    d->st_mode = s->st_mode;
    d->st_nlink = s->st_nlink;
    d->st_rdev = s->st_rdev;
    d->st_size = s->st_size;
    d->st_atime = (s32)s->st_atime;
    d->st_mtime = (s32)s->st_mtime;
    d->st_ctime = (s32)s->st_ctime;
}

int _stat(const char *path, struct crt_stat *st)
{
    struct crt_stat64 s;
    if (stat_path(path, &s))
        return -1;
    narrow_stat(&s, st);
    return 0;
}

int _stati64(const char *path, struct crt_stati64 *st)
{
    struct crt_stat64 s;
    if (stat_path(path, &s))
        return -1;
    i64_stat(&s, st);
    return 0;
}

int _stat64(const char *path, struct crt_stat64 *st) { return stat_path(path, st); }

int _fstat(int fd, struct crt_stat *st)
{
    struct crt_stat64 s;
    if (stat_fd(fd, &s))
        return -1;
    narrow_stat(&s, st);
    return 0;
}

int _fstati64(int fd, struct crt_stati64 *st)
{
    struct crt_stat64 s;
    if (stat_fd(fd, &s))
        return -1;
    i64_stat(&s, st);
    return 0;
}

int _fstat64(int fd, struct crt_stat64 *st) { return stat_fd(fd, st); }

int _wstat(const wchar_t *path, struct crt_stat *st)
{
    char *a = crt_w2a_alloc(path);
    int r = a ? _stat(a, st) : (errno = ENOENT, -1);
    free(a);
    return r;
}

int _wstati64(const wchar_t *path, struct crt_stati64 *st)
{
    char *a = crt_w2a_alloc(path);
    int r = a ? _stati64(a, st) : (errno = ENOENT, -1);
    free(a);
    return r;
}

/* ------------------------------------------------------------------ find */
struct finddata {
    unsigned attrib;
    time_t time_create, time_access, time_write;
    u32 size;
    char name[260];
};

struct finddatai64 {
    unsigned attrib;
    time_t time_create, time_access, time_write;
    s64 size;
    char name[260];
};

struct wfinddata {
    unsigned attrib;
    time_t time_create, time_access, time_write;
    u32 size;
    wchar_t name[260];
};

struct wfinddatai64 {
    unsigned attrib;
    time_t time_create, time_access, time_write;
    s64 size;
    wchar_t name[260];
};

static void find_error(void)
{
    DWORD e = GetLastError();
    if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_NO_MORE_FILES)
        errno = ENOENT;
    else if (e == ERROR_NOT_ENOUGH_MEMORY)
        errno = ENOMEM;
    else
        errno = EINVAL;
    crt_td()->doserrno = e;
}

static void fill_find(const WIN32_FIND_DATAA *w, unsigned *attrib, time_t *tc, time_t *ta, time_t *tw)
{
    *attrib = w->dwFileAttributes == FILE_ATTRIBUTE_NORMAL ? 0 : w->dwFileAttributes;
    *tc = ft_or(&w->ftCreationTime, NULL);
    *ta = ft_or(&w->ftLastAccessTime, NULL);
    *tw = ft_or(&w->ftLastWriteTime, NULL);
}

long _findfirst(const char *spec, struct finddata *fd)
{
    WIN32_FIND_DATAA w;
    HANDLE h = FindFirstFileA(spec, &w);
    if (h == INVALID_HANDLE_VALUE) {
        find_error();
        return -1;
    }
    fill_find(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = w.nFileSizeLow;
    strcpy(fd->name, w.cFileName);
    return (long)h;
}

int _findnext(long h, struct finddata *fd)
{
    WIN32_FIND_DATAA w;
    if (!FindNextFileA((HANDLE)h, &w)) {
        find_error();
        return -1;
    }
    fill_find(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = w.nFileSizeLow;
    strcpy(fd->name, w.cFileName);
    return 0;
}

long _findfirsti64(const char *spec, struct finddatai64 *fd)
{
    WIN32_FIND_DATAA w;
    HANDLE h = FindFirstFileA(spec, &w);
    if (h == INVALID_HANDLE_VALUE) {
        find_error();
        return -1;
    }
    fill_find(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = ((s64)w.nFileSizeHigh << 32) | w.nFileSizeLow;
    strcpy(fd->name, w.cFileName);
    return (long)h;
}

int _findnexti64(long h, struct finddatai64 *fd)
{
    WIN32_FIND_DATAA w;
    if (!FindNextFileA((HANDLE)h, &w)) {
        find_error();
        return -1;
    }
    fill_find(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = ((s64)w.nFileSizeHigh << 32) | w.nFileSizeLow;
    strcpy(fd->name, w.cFileName);
    return 0;
}

int _findclose(long h)
{
    if (!FindClose((HANDLE)h)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static void fill_wfind(const WIN32_FIND_DATAW *w, unsigned *attrib, time_t *tc, time_t *ta, time_t *tw)
{
    *attrib = w->dwFileAttributes == FILE_ATTRIBUTE_NORMAL ? 0 : w->dwFileAttributes;
    *tc = ft_or(&w->ftCreationTime, NULL);
    *ta = ft_or(&w->ftLastAccessTime, NULL);
    *tw = ft_or(&w->ftLastWriteTime, NULL);
}

long _wfindfirst(const wchar_t *spec, struct wfinddata *fd)
{
    WIN32_FIND_DATAW w;
    HANDLE h = FindFirstFileW(spec, &w);
    if (h == INVALID_HANDLE_VALUE) {
        find_error();
        return -1;
    }
    fill_wfind(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = w.nFileSizeLow;
    wcscpy(fd->name, w.cFileName);
    return (long)h;
}

int _wfindnext(long h, struct wfinddata *fd)
{
    WIN32_FIND_DATAW w;
    if (!FindNextFileW((HANDLE)h, &w)) {
        find_error();
        return -1;
    }
    fill_wfind(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = w.nFileSizeLow;
    wcscpy(fd->name, w.cFileName);
    return 0;
}

long _wfindfirsti64(const wchar_t *spec, struct wfinddatai64 *fd)
{
    WIN32_FIND_DATAW w;
    HANDLE h = FindFirstFileW(spec, &w);
    if (h == INVALID_HANDLE_VALUE) {
        find_error();
        return -1;
    }
    fill_wfind(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = ((s64)w.nFileSizeHigh << 32) | w.nFileSizeLow;
    wcscpy(fd->name, w.cFileName);
    return (long)h;
}

int _wfindnexti64(long h, struct wfinddatai64 *fd)
{
    WIN32_FIND_DATAW w;
    if (!FindNextFileW((HANDLE)h, &w)) {
        find_error();
        return -1;
    }
    fill_wfind(&w, &fd->attrib, &fd->time_create, &fd->time_access, &fd->time_write);
    fd->size = ((s64)w.nFileSizeHigh << 32) | w.nFileSizeLow;
    wcscpy(fd->name, w.cFileName);
    return 0;
}

/* ------------------------------------------------------------------ directories */
int _mkdir(const char *path)
{
    if (!CreateDirectoryA(path, NULL)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _rmdir(const char *path)
{
    if (!RemoveDirectoryA(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _chdir(const char *path)
{
    if (!SetCurrentDirectoryA(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wmkdir(const wchar_t *path)
{
    if (!CreateDirectoryW(path, NULL)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wrmdir(const wchar_t *path)
{
    if (!RemoveDirectoryW(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wchdir(const wchar_t *path)
{
    if (!SetCurrentDirectoryW(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

char *_getcwd(char *buf, int size)
{
    char tmp[MAX_PATH];
    DWORD n = GetCurrentDirectoryA(sizeof tmp, tmp);
    if (!n || n >= sizeof tmp) {
        errno = ERANGE;
        return NULL;
    }
    if (!buf) {
        int need = (int)n + 1;
        buf = malloc(size > need ? size : need);
        if (!buf) {
            errno = ENOMEM;
            return NULL;
        }
    } else if ((int)n + 1 > size) {
        errno = ERANGE;
        return NULL;
    }
    strcpy(buf, tmp);
    return buf;
}

wchar_t *_wgetcwd(wchar_t *buf, int size)
{
    char tmp[MAX_PATH];
    if (!_getcwd(tmp, sizeof tmp))
        return NULL;
    int n = strlen(tmp);
    if (!buf) {
        buf = malloc((size > n + 1 ? size : n + 1) * sizeof(wchar_t));
        if (!buf) {
            errno = ENOMEM;
            return NULL;
        }
    } else if (n + 1 > size) {
        errno = ERANGE;
        return NULL;
    }
    for (int i = 0; i <= n; i++)
        buf[i] = (unsigned char)tmp[i];
    return buf;
}

int _getdrive(void)
{
    char cwd[MAX_PATH];
    if (GetCurrentDirectoryA(sizeof cwd, cwd) && cwd[1] == ':')
        return toupper((unsigned char)cwd[0]) - 'A' + 1;
    return 0;
}

char *_getdcwd(int drive, char *buf, int size)
{
    if (!drive || drive == _getdrive())
        return _getcwd(buf, size);
    if (drive < 1 || drive > 26) {
        errno = EACCES;
        return NULL;
    }
    char spec[4] = { (char)('A' + drive - 1), ':', '.', 0 };
    char tmp[MAX_PATH];
    char *fp;
    DWORD n = GetFullPathNameA(spec, sizeof tmp, tmp, &fp);
    if (!n || n >= sizeof tmp) {
        errno = EACCES;
        return NULL;
    }
    if (!buf) {
        buf = malloc(size > (int)n + 1 ? size : (int)n + 1);
        if (!buf) {
            errno = ENOMEM;
            return NULL;
        }
    } else if ((int)n + 1 > size) {
        errno = ERANGE;
        return NULL;
    }
    strcpy(buf, tmp);
    return buf;
}

wchar_t *_wgetdcwd(int drive, wchar_t *buf, int size)
{
    char tmp[MAX_PATH];
    if (!_getdcwd(drive, tmp, sizeof tmp))
        return NULL;
    int n = strlen(tmp);
    if (!buf) {
        buf = malloc((size > n + 1 ? size : n + 1) * sizeof(wchar_t));
        if (!buf)
            return NULL;
    } else if (n + 1 > size) {
        errno = ERANGE;
        return NULL;
    }
    for (int i = 0; i <= n; i++)
        buf[i] = (unsigned char)tmp[i];
    return buf;
}

int _chdrive(int drive)
{
    if (drive < 1 || drive > 26) {
        errno = EACCES;
        return -1;
    }
    char spec[4] = { (char)('A' + drive - 1), ':', 0, 0 };
    char path[MAX_PATH];
    char *fp;
    if (!GetFullPathNameA(spec, sizeof path, path, &fp))
        strcpy(path, spec);
    if (!SetCurrentDirectoryA(path)) {
        spec[2] = '\\';
        if (!SetCurrentDirectoryA(spec)) {
            _dosmaperr(GetLastError());
            return -1;
        }
    }
    return 0;
}

unsigned long _getdrives(void) { return GetLogicalDrives(); }

struct diskfree {
    unsigned total_clusters, avail_clusters, sectors_per_cluster, bytes_per_sector;
};

unsigned _getdiskfree(unsigned drive, struct diskfree *df)
{
    char root[4] = { 0 };
    const char *r = NULL;
    if (drive) {
        root[0] = (char)('A' + drive - 1);
        root[1] = ':';
        root[2] = '\\';
        r = root;
    }
    DWORD spc, bps, freec, total;
    if (!GetDiskFreeSpaceA(r, &spc, &bps, &freec, &total)) {
        DWORD e = GetLastError();
        errno = EACCES;
        return e;
    }
    df->total_clusters = total;
    df->avail_clusters = freec;
    df->sectors_per_cluster = spc;
    df->bytes_per_sector = bps;
    return 0;
}

/* ------------------------------------------------------------------ paths */
char *_fullpath(char *buf, const char *path, size_t max)
{
    if (!path || !*path)
        return _getcwd(buf, max ? (int)max : MAX_PATH);
    int alloc = 0;
    if (!buf) {
        buf = malloc(MAX_PATH);
        if (!buf) {
            errno = ENOMEM;
            return NULL;
        }
        max = MAX_PATH;
        alloc = 1;
    }
    char *fp;
    DWORD n = GetFullPathNameA(path, max, buf, &fp);
    if (!n || n >= max) {
        if (alloc)
            free(buf);
        errno = n ? ERANGE : EINVAL;
        return NULL;
    }
    return buf;
}

wchar_t *_wfullpath(wchar_t *buf, const wchar_t *path, size_t max)
{
    char tmp[MAX_PATH];
    char *a = path ? crt_w2a_alloc(path) : NULL;
    char *r = _fullpath(tmp, a, sizeof tmp);
    free(a);
    if (!r)
        return NULL;
    size_t n = strlen(tmp);
    if (!buf) {
        buf = malloc((n + 1 > MAX_PATH ? n + 1 : MAX_PATH) * sizeof(wchar_t));
        if (!buf)
            return NULL;
    } else if (n + 1 > max) {
        errno = ERANGE;
        return NULL;
    }
    for (size_t i = 0; i <= n; i++)
        buf[i] = (unsigned char)tmp[i];
    return buf;
}

static void copy_part(char *dst, const char *s, size_t n, size_t max)
{
    if (!dst)
        return;
    if (n > max - 1)
        n = max - 1;
    memcpy(dst, s, n);
    dst[n] = 0;
}

void _splitpath(const char *path, char *drive, char *dir, char *fname, char *ext)
{
    const char *p = path;
    if (p[0] && p[1] == ':') {
        copy_part(drive, p, 2, 3);
        p += 2;
    } else if (drive)
        drive[0] = 0;
    const char *last_slash = NULL, *last_dot = NULL;
    for (const char *q = p; *q; q++) {
        if (*q == '\\' || *q == '/')
            last_slash = q + 1;
        else if (*q == '.')
            last_dot = q;
    }
    if (last_slash) {
        copy_part(dir, p, last_slash - p, 256);
        p = last_slash;
    } else if (dir)
        dir[0] = 0;
    if (last_dot && last_dot >= p) {
        copy_part(fname, p, last_dot - p, 256);
        copy_part(ext, last_dot, strlen(last_dot), 256);
    } else {
        copy_part(fname, p, strlen(p), 256);
        if (ext)
            ext[0] = 0;
    }
}

void _makepath(char *path, const char *drive, const char *dir, const char *fname, const char *ext)
{
    char *p = path;
    if (drive && *drive) {
        *p++ = *drive;
        *p++ = ':';
    }
    if (dir && *dir) {
        size_t n = strlen(dir);
        memcpy(p, dir, n);
        p += n;
        if (dir[n - 1] != '\\' && dir[n - 1] != '/')
            *p++ = '\\';
    }
    if (fname) {
        size_t n = strlen(fname);
        memcpy(p, fname, n);
        p += n;
    }
    if (ext && *ext) {
        if (*ext != '.')
            *p++ = '.';
        size_t n = strlen(ext);
        memcpy(p, ext, n);
        p += n;
    }
    *p = 0;
}

static void w2a_fixed(const wchar_t *w, char *a, int n)
{
    int i = 0;
    if (!w) {
        a[0] = 0;
        return;
    }
    for (; w[i] && i < n - 1; i++)
        a[i] = w[i] < 256 ? (char)w[i] : '?';
    a[i] = 0;
}

static void a2w_fixed(const char *a, wchar_t *w)
{
    if (!w)
        return;
    while ((*w++ = (unsigned char)*a++))
        ;
}

void _wsplitpath(const wchar_t *path, wchar_t *drive, wchar_t *dir, wchar_t *fname, wchar_t *ext)
{
    char p[MAX_PATH], d[4], di[256], f[256], e[256];
    w2a_fixed(path, p, sizeof p);
    _splitpath(p, d, di, f, e);
    a2w_fixed(d, drive);
    a2w_fixed(di, dir);
    a2w_fixed(f, fname);
    a2w_fixed(e, ext);
}

void _wmakepath(wchar_t *path, const wchar_t *drive, const wchar_t *dir, const wchar_t *fname, const wchar_t *ext)
{
    char d[4], di[256], f[256], e[256], out[MAX_PATH + 16];
    w2a_fixed(drive, d, sizeof d);
    w2a_fixed(dir, di, sizeof di);
    w2a_fixed(fname, f, sizeof f);
    w2a_fixed(ext, e, sizeof e);
    _makepath(out, d, di, f, e);
    a2w_fixed(out, path);
}

/* ------------------------------------------------------------------ attributes */
int _access(const char *path, int mode)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) {
        _dosmaperr(GetLastError());
        return -1;
    }
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY)) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

int _waccess(const wchar_t *path, int mode)
{
    DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) {
        _dosmaperr(GetLastError());
        return -1;
    }
    if ((mode & 2) && (a & FILE_ATTRIBUTE_READONLY)) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

int _chmod(const char *path, int mode)
{
    DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) {
        _dosmaperr(GetLastError());
        return -1;
    }
    if (mode & _S_IWRITE)
        a &= ~FILE_ATTRIBUTE_READONLY;
    else
        a |= FILE_ATTRIBUTE_READONLY;
    if (!SetFileAttributesA(path, a)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wchmod(const wchar_t *path, int mode)
{
    char *a = crt_w2a_alloc(path);
    int r = a ? _chmod(a, mode) : -1;
    free(a);
    return r;
}

/* ------------------------------------------------------------------ times */
struct utimbuf {
    time_t actime, modtime;
};

extern time_t time(time_t *t);

static int set_times(HANDLE h, const struct utimbuf *t)
{
    FILETIME a, m;
    time_t at, mt;
    if (t) {
        at = t->actime;
        mt = t->modtime;
    } else
        at = mt = time(NULL);
    crt_time_to_filetime(at, &a);
    crt_time_to_filetime(mt, &m);
    if (!SetFileTime(h, NULL, &a, &m)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int _futime(int fd, struct utimbuf *t)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    return set_times(crt_fdinfo(fd)->osfhnd, t);
}

int _utime(const char *path, struct utimbuf *t)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        _dosmaperr(GetLastError());
        return -1;
    }
    int r = set_times(h, t);
    CloseHandle(h);
    return r;
}

int _wutime(const wchar_t *path, struct utimbuf *t)
{
    char *a = crt_w2a_alloc(path);
    int r = a ? _utime(a, t) : -1;
    free(a);
    return r;
}
