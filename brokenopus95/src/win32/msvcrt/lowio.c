/* Low level I/O: C file descriptors over Win32 handles, with the text mode
 * translation (CR-LF <-> LF, Ctrl-Z as end of file) done here so _read and
 * _write on a text descriptor behave like the Visual C++ runtime's. */
#include "crt.h"

#define FD_BLOCK 32
#define FD_NBLOCKS (CRT_MAXFD / FD_BLOCK)
#define CTRLZ 26
#define CR 13
#define LF 10

static ioinfo *fdblocks[FD_NBLOCKS];
static int umask_value;

ioinfo *crt_fdinfo(int fd)
{
    if (fd < 0 || fd >= CRT_MAXFD)
        return NULL;
    ioinfo *b = fdblocks[fd / FD_BLOCK];
    return b ? &b[fd % FD_BLOCK] : NULL;
}

int crt_fd_valid(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    return io && (io->osfile & FOPEN);
}

static ioinfo *new_block(int bi)
{
    ioinfo *b = HeapAlloc(crt_heap, HEAP_ZERO_MEMORY, FD_BLOCK * sizeof(ioinfo));
    if (!b)
        return NULL;
    for (int i = 0; i < FD_BLOCK; i++) {
        b[i].osfhnd = INVALID_HANDLE_VALUE;
        b[i].pipech = LF;
        InitializeCriticalSection(&b[i].lock);
        b[i].lockinit = 1;
    }
    fdblocks[bi] = b;
    return b;
}

void crt_lock_fd(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (io)
        EnterCriticalSection(&io->lock);
}

void crt_unlock_fd(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (io)
        LeaveCriticalSection(&io->lock);
}

/* returns a free descriptor, marked open but with no handle yet */
int crt_alloc_fd(void)
{
    EnterCriticalSection(&crt_lock_misc);
    for (int bi = 0; bi < FD_NBLOCKS; bi++) {
        ioinfo *b = fdblocks[bi];
        if (!b && !(b = new_block(bi)))
            break;
        for (int i = 0; i < FD_BLOCK; i++)
            if (!(b[i].osfile & FOPEN)) {
                b[i].osfile = FOPEN;
                b[i].osfhnd = INVALID_HANDLE_VALUE;
                b[i].pipech = LF;
                b[i].tmpdel = 0;
                b[i].tmpname = NULL;
                LeaveCriticalSection(&crt_lock_misc);
                return bi * FD_BLOCK + i;
            }
    }
    LeaveCriticalSection(&crt_lock_misc);
    errno = EMFILE;
    crt_td()->doserrno = 0;
    return -1;
}

void crt_set_fd(int fd, HANDLE h, unsigned char flags)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io)
        return;
    io->osfhnd = h;
    io->osfile = flags | FOPEN;
    io->pipech = LF;
}

void crt_free_fd(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io)
        return;
    io->osfile = 0;
    io->osfhnd = INVALID_HANDLE_VALUE;
    if (io->tmpname) {
        free(io->tmpname);
        io->tmpname = NULL;
    }
    io->tmpdel = 0;
}

static unsigned char type_flags(HANDLE h)
{
    DWORD t = GetFileType(h) & 0xFF;
    if (t == FILE_TYPE_CHAR)
        return FDEV;
    if (t == FILE_TYPE_PIPE)
        return FPIPE;
    return 0;
}

void crt_lowio_init(void)
{
    new_block(0);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    GetStartupInfoA(&si);
    /* descriptors handed down by a parent built with this runtime */
    if (si.cbReserved2 >= 4 && si.lpReserved2) {
        int n = *(int *)si.lpReserved2;
        unsigned char *fl = si.lpReserved2 + 4;
        HANDLE *hs = (HANDLE *)(fl + n);
        if ((unsigned)(4 + n + n * 4) <= si.cbReserved2 && n > 0 && n <= CRT_MAXFD) {
            for (int fd = 0; fd < n; fd++) {
                if (!(fl[fd] & FOPEN) || hs[fd] == INVALID_HANDLE_VALUE || (fl[fd] & FNOINHERIT))
                    continue;
                if (!crt_fdinfo(fd) && !new_block(fd / FD_BLOCK))
                    break;
                ioinfo *io = crt_fdinfo(fd);
                io->osfhnd = hs[fd];
                io->osfile = fl[fd] & ~FNOINHERIT;
            }
        }
    }
    static const DWORD which[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    for (int fd = 0; fd < 3; fd++) {
        ioinfo *io = crt_fdinfo(fd);
        if (io->osfile & FOPEN)
            continue;
        io->osfile = FOPEN | FTEXT;
        HANDLE h = GetStdHandle(which[fd]);
        if (h && h != INVALID_HANDLE_VALUE && (GetFileType(h) & 0xFF) != FILE_TYPE_UNKNOWN) {
            io->osfhnd = h;
            io->osfile |= type_flags(h);
        } else {
            /* no standard handle (a GUI program): an open device that fails */
            io->osfhnd = INVALID_HANDLE_VALUE;
            io->osfile |= FDEV;
        }
    }
}

/* fill a STARTUPINFO reserved block describing our open descriptors */
void crt_inherit_fds(STARTUPINFOA *si, BYTE **blk)
{
    int n = 0;
    for (int fd = 0; fd < CRT_MAXFD; fd++)
        if (crt_fd_valid(fd))
            n = fd + 1;
    if (n > 255)
        n = 255;
    int size = 4 + n + n * 4;
    BYTE *b = malloc(size);
    *blk = b;
    if (!b)
        return;
    *(int *)b = n;
    BYTE *fl = b + 4;
    HANDLE *hs = (HANDLE *)(fl + n);
    for (int fd = 0; fd < n; fd++) {
        ioinfo *io = crt_fdinfo(fd);
        if (io && (io->osfile & FOPEN) && !(io->osfile & FNOINHERIT)) {
            fl[fd] = io->osfile;
            hs[fd] = io->osfhnd;
        } else {
            fl[fd] = 0;
            hs[fd] = INVALID_HANDLE_VALUE;
        }
    }
    si->cbReserved2 = (WORD)size;
    si->lpReserved2 = b;
}

/* ------------------------------------------------------------------ open */
int _umask(int mode)
{
    int old = umask_value;
    umask_value = mode & (_S_IREAD | _S_IWRITE);
    return old;
}

static int open_common(const char *path, int oflag, int shflag, int pmode)
{
    DWORD access, share, disp, attr = FILE_ATTRIBUTE_NORMAL;
    switch (oflag & 3) {
    case _O_RDONLY: access = GENERIC_READ; break;
    case _O_WRONLY: access = GENERIC_WRITE; break;
    case _O_RDWR: access = GENERIC_READ | GENERIC_WRITE; break;
    default:
        errno = EINVAL;
        crt_td()->doserrno = 0;
        return -1;
    }
    switch (shflag) {
    case _SH_DENYRW: share = 0; break;
    case _SH_DENYWR: share = FILE_SHARE_READ; break;
    case _SH_DENYRD: share = FILE_SHARE_WRITE; break;
    case _SH_DENYNO: share = FILE_SHARE_READ | FILE_SHARE_WRITE; break;
    default:
        errno = EINVAL;
        crt_td()->doserrno = 0;
        return -1;
    }
    switch (oflag & (_O_CREAT | _O_EXCL | _O_TRUNC)) {
    case 0:
    case _O_EXCL: disp = OPEN_EXISTING; break;
    case _O_CREAT: disp = OPEN_ALWAYS; break;
    case _O_CREAT | _O_EXCL:
    case _O_CREAT | _O_TRUNC | _O_EXCL: disp = CREATE_NEW; break;
    case _O_TRUNC:
    case _O_TRUNC | _O_EXCL: disp = TRUNCATE_EXISTING; break;
    case _O_CREAT | _O_TRUNC: disp = CREATE_ALWAYS; break;
    default:
        errno = EINVAL;
        return -1;
    }
    if ((oflag & _O_CREAT) && !((pmode & ~umask_value) & _S_IWRITE))
        attr = FILE_ATTRIBUTE_READONLY;
    if (oflag & _O_TEMPORARY)
        attr |= FILE_FLAG_DELETE_ON_CLOSE;
    if (oflag & _O_SHORT_LIVED)
        attr |= FILE_ATTRIBUTE_TEMPORARY;
    if (oflag & _O_SEQUENTIAL)
        attr |= FILE_FLAG_SEQUENTIAL_SCAN;
    else if (oflag & _O_RANDOM)
        attr |= FILE_FLAG_RANDOM_ACCESS;
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = !(oflag & _O_NOINHERIT);
    int fd = crt_alloc_fd();
    if (fd < 0)
        return -1;
    HANDLE h = CreateFileA(path, access, share, &sa, disp, attr, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        crt_free_fd(fd);
        _dosmaperr(GetLastError());
        return -1;
    }
    DWORD ft = GetFileType(h) & 0xFF;
    if (ft == FILE_TYPE_UNKNOWN) {
        CloseHandle(h);
        crt_free_fd(fd);
        _dosmaperr(GetLastError());
        return -1;
    }
    unsigned char fl = FOPEN;
    if (ft == FILE_TYPE_CHAR)
        fl |= FDEV;
    else if (ft == FILE_TYPE_PIPE)
        fl |= FPIPE;
    if (oflag & _O_NOINHERIT)
        fl |= FNOINHERIT;
    if (oflag & _O_APPEND)
        fl |= FAPPEND;
    int text;
    if (oflag & _O_BINARY)
        text = 0;
    else if (oflag & (_O_TEXT | _O_WTEXT))
        text = 1;
    else
        text = _fmode != _O_BINARY;
    if (text)
        fl |= FTEXT;
    crt_set_fd(fd, h, fl);
    ioinfo *io = crt_fdinfo(fd);
    if (oflag & _O_TEMPORARY) {
        /* delete the file when the descriptor closes */
        io->tmpdel = 1;
        io->tmpname = _strdup(path);
    }
    /* a text file opened for update loses a trailing Ctrl-Z so appends work */
    if (text && (oflag & _O_RDWR) && !(fl & (FDEV | FPIPE))) {
        LONG hi = 0;
        DWORD size = GetFileSize(h, NULL);
        if (size != 0xFFFFFFFFu && size > 0) {
            SetFilePointer(h, -1, &hi, FILE_END);
            char c = 0;
            DWORD got = 0;
            if (ReadFile(h, &c, 1, &got, NULL) && got == 1 && c == CTRLZ) {
                hi = 0;
                SetFilePointer(h, size - 1, &hi, FILE_BEGIN);
                SetEndOfFile(h);
            }
            hi = 0;
            SetFilePointer(h, 0, &hi, FILE_BEGIN);
        }
    }
    return fd;
}

int crt_sopen(const char *path, int oflag, int shflag, int pmode)
{
    if (!path) {
        errno = EINVAL;
        return -1;
    }
    return open_common(path, oflag, shflag, pmode);
}

int crt_wsopen(const wchar_t *path, int oflag, int shflag, int pmode)
{
    char *a = crt_w2a_alloc(path);
    if (!a) {
        errno = path ? ENOMEM : EINVAL;
        return -1;
    }
    int r = open_common(a, oflag, shflag, pmode);
    free(a);
    return r;
}

int _open(const char *path, int oflag, ...)
{
    int pmode = 0;
    if (oflag & _O_CREAT) {
        va_list ap;
        va_start(ap, oflag);
        pmode = va_arg(ap, int);
        va_end(ap);
    }
    return crt_sopen(path, oflag, _SH_DENYNO, pmode);
}

int _wopen(const wchar_t *path, int oflag, ...)
{
    int pmode = 0;
    if (oflag & _O_CREAT) {
        va_list ap;
        va_start(ap, oflag);
        pmode = va_arg(ap, int);
        va_end(ap);
    }
    return crt_wsopen(path, oflag, _SH_DENYNO, pmode);
}

int _sopen(const char *path, int oflag, int shflag, ...)
{
    int pmode = 0;
    if (oflag & _O_CREAT) {
        va_list ap;
        va_start(ap, shflag);
        pmode = va_arg(ap, int);
        va_end(ap);
    }
    return crt_sopen(path, oflag, shflag, pmode);
}

int _wsopen(const wchar_t *path, int oflag, int shflag, ...)
{
    int pmode = 0;
    if (oflag & _O_CREAT) {
        va_list ap;
        va_start(ap, shflag);
        pmode = va_arg(ap, int);
        va_end(ap);
    }
    return crt_wsopen(path, oflag, shflag, pmode);
}

int _creat(const char *path, int pmode)
{
    return crt_sopen(path, _O_CREAT | _O_TRUNC | _O_RDWR, _SH_DENYNO, pmode);
}

int _wcreat(const wchar_t *path, int pmode)
{
    return crt_wsopen(path, _O_CREAT | _O_TRUNC | _O_RDWR, _SH_DENYNO, pmode);
}

/* ------------------------------------------------------------------ close */
int crt_close_nolock(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || !(io->osfile & FOPEN)) {
        errno = EBADF;
        crt_td()->doserrno = 0;
        return -1;
    }
    int r = 0;
    HANDLE h = io->osfhnd;
    /* stdout and stderr on one handle: the handle stays open for the other */
    int shared = 0;
    if (fd == 1 || fd == 2) {
        ioinfo *other = crt_fdinfo(fd == 1 ? 2 : 1);
        if (other && (other->osfile & FOPEN) && other->osfhnd == h)
            shared = 1;
    }
    if (!shared && h != INVALID_HANDLE_VALUE && !CloseHandle(h)) {
        _dosmaperr(GetLastError());
        r = -1;
    }
    if (io->tmpdel && io->tmpname)
        DeleteFileA(io->tmpname);
    crt_free_fd(fd);
    return r;
}

int _close(int fd)
{
    if (!crt_fdinfo(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    int r = crt_close_nolock(fd);
    crt_unlock_fd(fd);
    return r;
}

/* ------------------------------------------------------------------ read */
int crt_read_nolock(int fd, void *buffer, unsigned n)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || !(io->osfile & FOPEN)) {
        errno = EBADF;
        crt_td()->doserrno = 0;
        return -1;
    }
    if (!n || (io->osfile & FEOFLAG))
        return 0;
    char *buf = buffer, *p = buf;
    int bytes = 0;
    if ((io->osfile & (FPIPE | FDEV)) && io->pipech != LF) {
        *p++ = io->pipech;
        io->pipech = LF;
        n--;
        bytes = 1;
    }
    DWORD got = 0;
    if (n) {
        if (!ReadFile(io->osfhnd, p, n, &got, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE)
                return bytes;
            if (e == ERROR_ACCESS_DENIED) {
                errno = EBADF;
                crt_td()->doserrno = e;
            } else
                _dosmaperr(e);
            return -1;
        }
    }
    bytes += got;
    if (!(io->osfile & FTEXT))
        return bytes;
    /* text mode: CR LF -> LF, stop at Ctrl-Z */
    char *in = buf, *out = buf, *end = buf + bytes;
    while (in < end) {
        char c = *in;
        if (c == CTRLZ) {
            if (!(io->osfile & FDEV))
                io->osfile |= FEOFLAG;
            break;
        }
        if (c != CR) {
            *out++ = *in++;
            continue;
        }
        if (in + 1 < end) {
            if (in[1] == LF) {
                in += 2;
                *out++ = LF;
            } else
                *out++ = *in++;
            continue;
        }
        /* CR at the end of what was read: look at the next byte */
        in++;
        char peek = 0;
        DWORD pg = 0;
        if (!ReadFile(io->osfhnd, &peek, 1, &pg, NULL) || pg == 0) {
            *out++ = CR;
        } else if (io->osfile & (FDEV | FPIPE)) {
            if (peek == LF)
                *out++ = LF;
            else {
                *out++ = CR;
                io->pipech = peek;
            }
        } else {
            if (peek == LF)
                *out++ = LF;
            else {
                *out++ = CR;
                LONG hi = -1;
                SetFilePointer(io->osfhnd, -1, &hi, FILE_CURRENT);
            }
        }
    }
    return out - buf;
}

int _read(int fd, void *buf, unsigned n)
{
    if (!crt_fdinfo(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    int r = crt_read_nolock(fd, buf, n);
    crt_unlock_fd(fd);
    return r;
}

/* ------------------------------------------------------------------ write */
long long crt_lseek_nolock(int fd, long long off, int whence);

int crt_write_nolock(int fd, const void *buffer, unsigned n)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || !(io->osfile & FOPEN)) {
        errno = EBADF;
        crt_td()->doserrno = 0;
        return -1;
    }
    if (!n)
        return 0;
    if (io->osfile & FAPPEND)
        crt_lseek_nolock(fd, 0, SEEK_END);
    const char *buf = buffer;
    DWORD written = 0;
    unsigned done = 0;      /* source bytes consumed */
    DWORD oserr = 0;
    if (io->osfile & FTEXT) {
        char tmp[1024 + 1];
        while (done < n) {
            int k = 0;
            unsigned start = done;
            while (done < n && k < 1024) {
                char c = buf[done];
                if (c == LF) {
                    if (k == 1023)
                        break;
                    tmp[k++] = CR;
                }
                tmp[k++] = c;
                done++;
            }
            DWORD w = 0;
            if (!WriteFile(io->osfhnd, tmp, k, &w, NULL)) {
                oserr = GetLastError();
                done = start;
                break;
            }
            written += w;
            if (w < (DWORD)k) {
                /* partial write: count the source bytes that made it */
                unsigned s = start;
                DWORD acc = 0;
                while (s < done && acc < w) {
                    acc += buf[s] == LF ? 2 : 1;
                    if (acc <= w)
                        s++;
                }
                done = s;
                break;
            }
        }
    } else {
        if (!WriteFile(io->osfhnd, buf, n, &written, NULL))
            oserr = GetLastError();
        done = written;
    }
    if (done == 0) {
        if (oserr) {
            if (oserr == ERROR_ACCESS_DENIED) {
                errno = EBADF;
                crt_td()->doserrno = oserr;
            } else
                _dosmaperr(oserr);
            return -1;
        }
        if ((io->osfile & FDEV) && buf[0] == CTRLZ)
            return 0;
        errno = ENOSPC;
        crt_td()->doserrno = 0;
        return -1;
    }
    return (int)done;
}

int _write(int fd, const void *buf, unsigned n)
{
    if (!crt_fdinfo(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    int r = crt_write_nolock(fd, buf, n);
    crt_unlock_fd(fd);
    return r;
}

/* ------------------------------------------------------------------ seek */
long long crt_lseek_nolock(int fd, long long off, int whence)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || !(io->osfile & FOPEN)) {
        errno = EBADF;
        crt_td()->doserrno = 0;
        return -1;
    }
    if (whence < 0 || whence > 2) {
        errno = EINVAL;
        return -1;
    }
    LONG hi = (LONG)(off >> 32);
    SetLastError(0);
    DWORD lo = SetFilePointer(io->osfhnd, (LONG)off, &hi, whence);
    if (lo == INVALID_SET_FILE_POINTER) {
        DWORD e = GetLastError();
        if (e) {
            _dosmaperr(e);
            return -1;
        }
    }
    io->osfile &= ~FEOFLAG;
    return ((long long)(u32)hi << 32) | lo;
}

long _lseek(int fd, long off, int whence)
{
    if (!crt_fdinfo(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    long long r = crt_lseek_nolock(fd, off, whence);
    crt_unlock_fd(fd);
    if (r > 0x7FFFFFFF) {
        errno = EINVAL;
        return -1;
    }
    return (long)r;
}

long long _lseeki64(int fd, long long off, int whence)
{
    if (!crt_fdinfo(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    long long r = crt_lseek_nolock(fd, off, whence);
    crt_unlock_fd(fd);
    return r;
}

long _tell(int fd) { return _lseek(fd, 0, SEEK_CUR); }
long long _telli64(int fd) { return _lseeki64(fd, 0, SEEK_CUR); }

long long _filelengthi64(int fd)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    long long here = crt_lseek_nolock(fd, 0, SEEK_CUR);
    long long end = -1;
    if (here >= 0) {
        end = crt_lseek_nolock(fd, 0, SEEK_END);
        crt_lseek_nolock(fd, here, SEEK_SET);
    }
    crt_unlock_fd(fd);
    return end;
}

long _filelength(int fd)
{
    long long r = _filelengthi64(fd);
    return r > 0x7FFFFFFF ? -1 : (long)r;
}

int _eof(int fd)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    long long here = crt_lseek_nolock(fd, 0, SEEK_CUR);
    int r = -1;
    if (here >= 0) {
        long long end = crt_lseek_nolock(fd, 0, SEEK_END);
        if (end >= 0) {
            r = here == end;
            if (!r)
                crt_lseek_nolock(fd, here, SEEK_SET);
        }
    }
    crt_unlock_fd(fd);
    return r;
}

int _chsize(int fd, long size)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    if (size < 0) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_fd(fd);
    ioinfo *io = crt_fdinfo(fd);
    int r = 0;
    long long here = crt_lseek_nolock(fd, 0, SEEK_CUR);
    long long end = crt_lseek_nolock(fd, 0, SEEK_END);
    if (here < 0 || end < 0)
        r = -1;
    else if (size > end) {
        /* extend with zero bytes, written in binary mode */
        char zeros[512];
        memset(zeros, 0, sizeof zeros);
        long long left = size - end;
        while (left > 0) {
            DWORD k = left > 512 ? 512 : (DWORD)left, w = 0;
            if (!WriteFile(io->osfhnd, zeros, k, &w, NULL) || w != k) {
                errno = ENOSPC;
                r = -1;
                break;
            }
            left -= k;
        }
    } else if (size < end) {
        crt_lseek_nolock(fd, size, SEEK_SET);
        if (!SetEndOfFile(io->osfhnd)) {
            _dosmaperr(GetLastError());
            r = -1;
        }
    }
    if (here >= 0)
        crt_lseek_nolock(fd, here, SEEK_SET);
    crt_unlock_fd(fd);
    return r;
}

int _chsize_s(int fd, long long size)
{
    return _chsize(fd, (long)size) ? errno : 0;
}

int _commit(int fd)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    ioinfo *io = crt_fdinfo(fd);
    if (!(io->osfile & (FDEV | FPIPE)) && !FlushFileBuffers(io->osfhnd)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ descriptors */
int crt_isatty(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    return io && (io->osfile & FOPEN) && (io->osfile & FDEV) ? FDEV : 0;
}

int _isatty(int fd) { return crt_isatty(fd); }

int _setmode(int fd, int mode)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    ioinfo *io = crt_fdinfo(fd);
    int old = (io->osfile & FTEXT) ? _O_TEXT : _O_BINARY;
    if (mode == _O_BINARY)
        io->osfile &= ~FTEXT;
    else if (mode == _O_TEXT || mode == _O_WTEXT || mode == 0x20000 /* U16TEXT */ || mode == 0x40000)
        io->osfile |= FTEXT;
    else {
        errno = EINVAL;
        return -1;
    }
    return old;
}

long _get_osfhandle(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || !(io->osfile & FOPEN)) {
        errno = EBADF;
        crt_td()->doserrno = 0;
        return -1;
    }
    return (long)io->osfhnd;
}

int _open_osfhandle(long h, int flags)
{
    DWORD t = GetFileType((HANDLE)h) & 0xFF;
    if (t == FILE_TYPE_UNKNOWN) {
        _dosmaperr(GetLastError());
        return -1;
    }
    unsigned char fl = FOPEN;
    if (t == FILE_TYPE_CHAR)
        fl |= FDEV;
    else if (t == FILE_TYPE_PIPE)
        fl |= FPIPE;
    if (flags & _O_APPEND)
        fl |= FAPPEND;
    if (flags & _O_TEXT)
        fl |= FTEXT;
    if (flags & _O_NOINHERIT)
        fl |= FNOINHERIT;
    int fd = crt_alloc_fd();
    if (fd < 0)
        return -1;
    crt_set_fd(fd, (HANDLE)h, fl);
    return fd;
}

int _set_osfhnd(int fd, long h)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || io->osfhnd != INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    io->osfhnd = (HANDLE)h;
    if (fd <= 2 && __app_type == _CONSOLE_APP)
        SetStdHandle(fd == 0 ? STD_INPUT_HANDLE : fd == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, (HANDLE)h);
    return 0;
}

int _free_osfhnd(int fd)
{
    ioinfo *io = crt_fdinfo(fd);
    if (!io || io->osfhnd == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    io->osfhnd = INVALID_HANDLE_VALUE;
    return 0;
}

int _dup(int fd)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    crt_lock_fd(fd);
    ioinfo *io = crt_fdinfo(fd);
    HANDLE nh = INVALID_HANDLE_VALUE;
    int nfd = -1;
    if (io->osfhnd == INVALID_HANDLE_VALUE ||
        DuplicateHandle(GetCurrentProcess(), io->osfhnd, GetCurrentProcess(), &nh, 0, TRUE,
                        DUPLICATE_SAME_ACCESS)) {
        nfd = crt_alloc_fd();
        if (nfd >= 0)
            crt_set_fd(nfd, nh, io->osfile & ~FNOINHERIT);
        else if (nh != INVALID_HANDLE_VALUE)
            CloseHandle(nh);
    } else
        _dosmaperr(GetLastError());
    crt_unlock_fd(fd);
    return nfd;
}

int _dup2(int fd1, int fd2)
{
    if (!crt_fd_valid(fd1) || fd2 < 0 || fd2 >= CRT_MAXFD) {
        errno = EBADF;
        return -1;
    }
    if (fd1 == fd2)
        return 0;
    EnterCriticalSection(&crt_lock_misc);
    if (!crt_fdinfo(fd2) && !new_block(fd2 / FD_BLOCK)) {
        LeaveCriticalSection(&crt_lock_misc);
        errno = EMFILE;
        return -1;
    }
    LeaveCriticalSection(&crt_lock_misc);
    crt_lock_fd(fd1);
    crt_lock_fd(fd2);
    ioinfo *a = crt_fdinfo(fd1), *b = crt_fdinfo(fd2);
    HANDLE nh = INVALID_HANDLE_VALUE;
    int r = 0;
    if (a->osfhnd != INVALID_HANDLE_VALUE &&
        !DuplicateHandle(GetCurrentProcess(), a->osfhnd, GetCurrentProcess(), &nh, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
        _dosmaperr(GetLastError());
        r = -1;
    } else {
        if (b->osfile & FOPEN)
            crt_close_nolock(fd2);
        crt_set_fd(fd2, nh, a->osfile & ~FNOINHERIT);
        if (fd2 <= 2)
            SetStdHandle(fd2 == 0 ? STD_INPUT_HANDLE : fd2 == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, nh);
    }
    crt_unlock_fd(fd2);
    crt_unlock_fd(fd1);
    return r;
}

int _pipe(int *fds, unsigned size, int mode)
{
    HANDLE r, w;
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = !(mode & _O_NOINHERIT);
    if (!CreatePipe(&r, &w, &sa, size)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    unsigned char fl = FOPEN | FPIPE;
    if (mode & _O_NOINHERIT)
        fl |= FNOINHERIT;
    if ((mode & _O_TEXT) || (!(mode & _O_BINARY) && _fmode != _O_BINARY))
        fl |= FTEXT;
    int a = crt_alloc_fd();
    if (a < 0) {
        CloseHandle(r);
        CloseHandle(w);
        return -1;
    }
    crt_set_fd(a, r, fl);
    int b = crt_alloc_fd();
    if (b < 0) {
        crt_free_fd(a);
        CloseHandle(r);
        CloseHandle(w);
        return -1;
    }
    crt_set_fd(b, w, fl);
    fds[0] = a;
    fds[1] = b;
    return 0;
}

#define LK_UNLCK 0
#define LK_LOCK 1
#define LK_NBLCK 2
#define LK_RLCK 3
#define LK_NBRLCK 4

int _locking(int fd, int mode, long nbytes)
{
    if (!crt_fd_valid(fd)) {
        errno = EBADF;
        return -1;
    }
    if (nbytes < 0) {
        errno = EINVAL;
        return -1;
    }
    long long pos = _lseeki64(fd, 0, SEEK_CUR);
    if (pos < 0)
        return -1;
    HANDLE h = crt_fdinfo(fd)->osfhnd;
    if (mode == LK_UNLCK) {
        if (!UnlockFile(h, (DWORD)pos, (DWORD)(pos >> 32), nbytes, 0)) {
            errno = EACCES;
            return -1;
        }
        return 0;
    }
    int tries = (mode == LK_LOCK || mode == LK_RLCK) ? 10 : 1;
    for (int i = 0; i < tries; i++) {
        if (LockFile(h, (DWORD)pos, (DWORD)(pos >> 32), nbytes, 0))
            return 0;
        if (i + 1 < tries)
            Sleep(1000);
    }
    errno = (mode == LK_LOCK || mode == LK_RLCK) ? EDEADLK : EACCES;
    return -1;
}
