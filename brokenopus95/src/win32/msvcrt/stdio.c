/* Buffered stream I/O. The FILE fields keep the meanings the Visual C++
 * getc/putc macros compiled into programs rely on: _cnt counts the bytes left
 * to read (or the room left to write) and _filbuf/_flsbuf are called when it
 * runs out. Text translation lives in lowio, so buffers hold translated data. */
#include "crt.h"

#define _IOFEOF 0x0800
#define _IOFLRTN 0x1000
#define _IOCTRLZ 0x2000

FILE _iob[_IOB_ENTRIES];

struct fext {
    CRITICAL_SECTION lock;
    long long bufpos;   /* raw file position of _base after the last fill */
    int scan_ok;        /* buffer came straight from a fill: ftell may rescan */
};

#define FILEX_MAGIC 0x58454C49u
struct filex {
    FILE f;
    u32 magic;
    struct fext x;
};

static struct fext iob_ext[_IOB_ENTRIES];
static FILE *piob[_NSTREAM_];
static int max_streams = _NSTREAM_;
static char bufout[_INTERNAL_BUFSIZ], buferr[_INTERNAL_BUFSIZ];

#define inuse(f) ((f)->_flag & (_IOREAD | _IOWRT | _IORW))
#define anybuf(f) ((f)->_flag & (_IOMYBUF | _IONBF | _IOYOURBUF))
#define bigbuf(f) ((f)->_flag & (_IOMYBUF | _IOYOURBUF))

static struct fext *ext_of(FILE *f)
{
    if (f >= _iob && f < _iob + _IOB_ENTRIES)
        return &iob_ext[f - _iob];
    struct filex *x = (struct filex *)f;
    if (x->magic == FILEX_MAGIC)
        return &x->x;
    return NULL;
}

void crt_lock_file(FILE *f)
{
    struct fext *x = ext_of(f);
    if (x)
        EnterCriticalSection(&x->lock);
}

void crt_unlock_file(FILE *f)
{
    struct fext *x = ext_of(f);
    if (x)
        LeaveCriticalSection(&x->lock);
}

void _lock_file(FILE *f) { crt_lock_file(f); }
void _unlock_file(FILE *f) { crt_unlock_file(f); }

void crt_stdio_init(void)
{
    for (int i = 0; i < _IOB_ENTRIES; i++) {
        InitializeCriticalSection(&iob_ext[i].lock);
        piob[i] = &_iob[i];
        _iob[i]._file = -1;
    }
    _iob[0]._file = 0;
    _iob[0]._flag = _IOREAD;
    _iob[1]._file = 1;
    _iob[1]._flag = _IOWRT;
    _iob[2]._file = 2;
    _iob[2]._flag = _IOWRT;
}

/* a free stream, locked, with its fields reset */
FILE *crt_getstream(void)
{
    FILE *r = NULL;
    EnterCriticalSection(&crt_lock_stream);
    for (int i = 0; i < max_streams; i++) {
        FILE *f = piob[i];
        if (!f) {
            struct filex *x = malloc(sizeof *x);
            if (!x)
                break;
            memset(x, 0, sizeof *x);
            x->magic = FILEX_MAGIC;
            InitializeCriticalSection(&x->x.lock);
            piob[i] = f = &x->f;
        }
        if (!inuse(f)) {
            crt_lock_file(f);
            if (inuse(f)) {
                crt_unlock_file(f);
                continue;
            }
            r = f;
            break;
        }
    }
    if (r) {
        r->_ptr = r->_base = NULL;
        r->_cnt = 0;
        r->_bufsiz = 0;
        r->_flag = 0;
        r->_file = -1;
        r->_tmpfname = NULL;
        r->_charbuf = 0;
        struct fext *x = ext_of(r);
        x->bufpos = 0;
        x->scan_ok = 0;
    }
    LeaveCriticalSection(&crt_lock_stream);
    return r;
}

void crt_getbuf(FILE *f)
{
    f->_base = malloc(_INTERNAL_BUFSIZ);
    if (f->_base) {
        f->_flag |= _IOMYBUF;
        f->_bufsiz = _INTERNAL_BUFSIZ;
    } else {
        f->_flag |= _IONBF;
        f->_base = (char *)&f->_charbuf;
        f->_bufsiz = 2;
    }
    f->_ptr = f->_base;
    f->_cnt = 0;
}

/* temporary buffering of stdout/stderr on a terminal during one call */
int crt_stbuf(FILE *f)
{
    char *b;
    if (f == stdout)
        b = bufout;
    else if (f == stderr)
        b = buferr;
    else
        return 0;
    if (!crt_isatty(f->_file) || anybuf(f))
        return 0;
    f->_ptr = f->_base = b;
    f->_cnt = f->_bufsiz = _INTERNAL_BUFSIZ;
    f->_flag |= _IOWRT | _IOYOURBUF | _IOFLRTN;
    return 1;
}

void crt_ftbuf(int flag, FILE *f)
{
    if (flag && (f->_flag & _IOFLRTN)) {
        crt_flush(f);
        f->_flag &= ~(_IOYOURBUF | _IOFLRTN);
        f->_bufsiz = 0;
        f->_ptr = f->_base = NULL;
        f->_cnt = 0;
    }
}

int _stbuf(FILE *f) { return crt_stbuf(f); }
void _ftbuf(int flag, FILE *f) { crt_ftbuf(flag, f); }

/* write out a write buffer; discard a read buffer */
int crt_flush(FILE *f)
{
    int r = 0;
    if ((f->_flag & (_IOREAD | _IOWRT)) == _IOWRT && bigbuf(f)) {
        int n = f->_ptr - f->_base;
        if (n > 0) {
            if (crt_write_nolock(f->_file, f->_base, n) == n) {
                if (f->_flag & _IORW)
                    f->_flag &= ~_IOWRT;
            } else {
                f->_flag |= _IOERR;
                r = EOF;
            }
        }
    }
    f->_ptr = f->_base;
    f->_cnt = 0;
    struct fext *x = ext_of(f);
    if (x)
        x->scan_ok = 0;
    return r;
}

static int flush_commit(FILE *f)
{
    if (crt_flush(f))
        return EOF;
    if (f->_flag & _IOCOMMIT) {
        extern int _commit(int);
        if (_commit(f->_file))
            return EOF;
    }
    return 0;
}

int fflush_nolock_i(FILE *f)
{
    if (!inuse(f))
        return 0;
    return flush_commit(f);
}

static int flush_all(int mode)
{
    /* mode 0: fflush(NULL) semantics (write streams), 1: _flushall (count) */
    int count = 0, err = 0;
    for (int i = 0; i < max_streams; i++) {
        FILE *f = piob[i];
        if (!f || !inuse(f))
            continue;
        crt_lock_file(f);
        if (inuse(f)) {
            if (mode == 1) {
                if (flush_commit(f) != EOF)
                    count++;
            } else if (f->_flag & _IOWRT) {
                if (flush_commit(f) == EOF)
                    err = EOF;
            }
        }
        crt_unlock_file(f);
    }
    return mode == 1 ? count : err;
}

int fflush(FILE *f)
{
    if (!f)
        return flush_all(0);
    crt_lock_file(f);
    int r = fflush_nolock_i(f);
    crt_unlock_file(f);
    return r;
}

int _flushall(void) { return flush_all(1); }

int crt_filbuf(FILE *f)
{
    if (!inuse(f) || (f->_flag & _IOSTRG))
        return EOF;
    if (f->_flag & _IOWRT) {
        f->_flag |= _IOERR;
        return EOF;
    }
    f->_flag |= _IOREAD;
    if (!anybuf(f))
        crt_getbuf(f);
    else
        f->_ptr = f->_base;
    struct fext *x = ext_of(f);
    ioinfo *io = crt_fdinfo(f->_file);
    if (x) {
        x->scan_ok = 0;
        if (io && (io->osfile & FOPEN) && !(io->osfile & (FDEV | FPIPE))) {
            long long p = crt_lseek_nolock(f->_file, 0, SEEK_CUR);
            if (p >= 0) {
                x->bufpos = p;
                x->scan_ok = 1;
            }
        }
    }
    f->_cnt = crt_read_nolock(f->_file, f->_base, f->_bufsiz);
    if (f->_cnt == 0 || f->_cnt == -1) {
        f->_flag |= f->_cnt ? _IOERR : _IOEOF;
        f->_cnt = 0;
        return EOF;
    }
    if (!(f->_flag & (_IOWRT | _IORW)) && io && (io->osfile & (FTEXT | FEOFLAG)) == (FTEXT | FEOFLAG))
        f->_flag |= _IOCTRLZ;
    f->_cnt--;
    return (unsigned char)*f->_ptr++;
}

int crt_flsbuf(int ch, FILE *f)
{
    int fd = f->_file;
    if (!(f->_flag & (_IOWRT | _IORW)) || (f->_flag & _IOSTRG)) {
        f->_flag |= _IOERR;
        return EOF;
    }
    if (f->_flag & _IOREAD) {
        f->_cnt = 0;
        if (f->_flag & _IOEOF) {
            f->_ptr = f->_base;
            f->_flag &= ~_IOREAD;
        } else {
            f->_flag |= _IOERR;
            return EOF;
        }
    }
    f->_flag |= _IOWRT;
    f->_flag &= ~_IOEOF;
    f->_cnt = 0;
    if (!anybuf(f)) {
        /* stdout/stderr on a terminal stay unbuffered (see crt_stbuf) */
        if (!((f == stdout || f == stderr) && crt_isatty(fd)))
            crt_getbuf(f);
    }
    int written, want;
    if (bigbuf(f)) {
        want = f->_ptr - f->_base;
        f->_ptr = f->_base + 1;
        f->_cnt = f->_bufsiz - 1;
        written = 0;
        if (want > 0)
            written = crt_write_nolock(fd, f->_base, want);
        else {
            ioinfo *io = crt_fdinfo(fd);
            if (io && (io->osfile & FAPPEND))
                crt_lseek_nolock(fd, 0, SEEK_END);
        }
        *f->_base = (char)ch;
    } else {
        char c = (char)ch;
        want = 1;
        written = crt_write_nolock(fd, &c, 1);
    }
    if (written != want) {
        f->_flag |= _IOERR;
        return EOF;
    }
    return ch & 0xFF;
}

int _filbuf(FILE *f) { return crt_filbuf(f); }
int _flsbuf(int ch, FILE *f) { return crt_flsbuf(ch, f); }

/* ------------------------------------------------------------------ open/close */
FILE *crt_openfile(const char *name, const char *mode, int shflag, FILE *f)
{
    int oflag, sflag, commit = _commode & _IOCOMMIT;
    switch (*mode) {
    case 'r':
        oflag = _O_RDONLY;
        sflag = _IOREAD;
        break;
    case 'w':
        oflag = _O_WRONLY | _O_CREAT | _O_TRUNC;
        sflag = _IOWRT;
        break;
    case 'a':
        oflag = _O_WRONLY | _O_CREAT | _O_APPEND;
        sflag = _IOWRT;
        break;
    default:
        errno = EINVAL;
        return NULL;
    }
    int more = 1, seen_rw = 0, seen_tb = 0, seen_c = 0, seen_sr = 0, seen_t = 0, seen_d = 0;
    for (const char *p = mode + 1; *p && more; p++) {
        switch (*p) {
        case '+':
            if (seen_rw)
                more = 0;
            else {
                seen_rw = 1;
                oflag = (oflag & ~(_O_RDONLY | _O_WRONLY)) | _O_RDWR;
                sflag = _IORW;
            }
            break;
        case 'b':
            if (seen_tb)
                more = 0;
            else {
                seen_tb = 1;
                oflag |= _O_BINARY;
            }
            break;
        case 't':
            if (seen_tb)
                more = 0;
            else {
                seen_tb = 1;
                oflag |= _O_TEXT;
            }
            break;
        case 'c':
            if (seen_c)
                more = 0;
            else {
                seen_c = 1;
                commit = _IOCOMMIT;
            }
            break;
        case 'n':
            if (seen_c)
                more = 0;
            else {
                seen_c = 1;
                commit = 0;
            }
            break;
        case 'S':
            if (seen_sr)
                more = 0;
            else {
                seen_sr = 1;
                oflag |= _O_SEQUENTIAL;
            }
            break;
        case 'R':
            if (seen_sr)
                more = 0;
            else {
                seen_sr = 1;
                oflag |= _O_RANDOM;
            }
            break;
        case 'T':
            if (seen_t)
                more = 0;
            else {
                seen_t = 1;
                oflag |= _O_SHORT_LIVED;
            }
            break;
        case 'D':
            if (seen_d)
                more = 0;
            else {
                seen_d = 1;
                oflag |= _O_TEMPORARY;
            }
            break;
        default:
            more = 0;
            break;
        }
    }
    int fd = crt_sopen(name, oflag, shflag, _S_IREAD | _S_IWRITE);
    if (fd < 0)
        return NULL;
    f->_flag = sflag | commit;
    f->_cnt = 0;
    f->_ptr = f->_base = NULL;
    f->_bufsiz = 0;
    f->_tmpfname = NULL;
    f->_file = fd;
    return f;
}

FILE *_fsopen(const char *name, const char *mode, int shflag)
{
    if (!name || !mode || !*mode) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = crt_getstream();
    if (!f) {
        errno = EMFILE;
        return NULL;
    }
    FILE *r = crt_openfile(name, mode, shflag, f);
    crt_unlock_file(f);
    return r;
}

FILE *fopen(const char *name, const char *mode) { return _fsopen(name, mode, _SH_DENYNO); }

static char *wmode_to_a(const wchar_t *m, char *buf)
{
    int i = 0;
    for (; m[i] && i < 15; i++)
        buf[i] = (char)m[i];
    buf[i] = 0;
    return buf;
}

FILE *_wfsopen(const wchar_t *name, const wchar_t *mode, int shflag)
{
    char m[16];
    char *a = crt_w2a_alloc(name);
    if (!a || !mode) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = _fsopen(a, wmode_to_a(mode, m), shflag);
    free(a);
    return f;
}

FILE *_wfopen(const wchar_t *name, const wchar_t *mode) { return _wfsopen(name, mode, _SH_DENYNO); }

int crt_fclose_nolock(FILE *f)
{
    int r = EOF;
    if (f->_flag & _IOSTRG) {
        f->_flag = 0;
        return EOF;
    }
    if (inuse(f)) {
        r = flush_commit(f);
        if (f->_flag & _IOMYBUF)
            free(f->_base);
        f->_flag &= ~(_IOMYBUF | _IOYOURBUF | _IONBF | _IOSETVBUF);
        f->_base = f->_ptr = NULL;
        f->_bufsiz = 0;
        if (_close(f->_file) < 0)
            r = EOF;
        else if (f->_tmpfname) {
            DeleteFileA(f->_tmpfname);
            free(f->_tmpfname);
            f->_tmpfname = NULL;
        }
    }
    f->_flag = 0;
    f->_cnt = 0;
    return r;
}

int fclose(FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return EOF;
    }
    if (f->_flag & _IOSTRG) {
        f->_flag = 0;
        return EOF;
    }
    crt_lock_file(f);
    int r = crt_fclose_nolock(f);
    crt_unlock_file(f);
    return r;
}

int _fcloseall(void)
{
    int n = 0;
    for (int i = 3; i < max_streams; i++) {
        FILE *f = piob[i];
        if (f && inuse(f)) {
            if (fclose(f) != EOF)
                n++;
        }
    }
    return n;
}

FILE *freopen(const char *name, const char *mode, FILE *f)
{
    if (!name || !mode || !f) {
        errno = EINVAL;
        return NULL;
    }
    crt_lock_file(f);
    if (inuse(f))
        crt_fclose_nolock(f);
    f->_ptr = f->_base = NULL;
    f->_cnt = 0;
    f->_bufsiz = 0;
    f->_flag = 0;
    FILE *r = crt_openfile(name, mode, _SH_DENYNO, f);
    crt_unlock_file(f);
    return r;
}

FILE *_wfreopen(const wchar_t *name, const wchar_t *mode, FILE *f)
{
    char m[16];
    char *a = crt_w2a_alloc(name);
    if (!a || !mode) {
        errno = EINVAL;
        return NULL;
    }
    FILE *r = freopen(a, wmode_to_a(mode, m), f);
    free(a);
    return r;
}

FILE *_fdopen(int fd, const char *mode)
{
    if (!crt_fd_valid(fd) || !mode) {
        errno = EBADF;
        return NULL;
    }
    int sflag;
    switch (*mode) {
    case 'r': sflag = _IOREAD; break;
    case 'w':
    case 'a': sflag = _IOWRT; break;
    default:
        errno = EINVAL;
        return NULL;
    }
    int commit = _commode & _IOCOMMIT;
    for (const char *p = mode + 1; *p; p++) {
        if (*p == '+')
            sflag = _IORW;
        else if (*p == 'c')
            commit = _IOCOMMIT;
        else if (*p == 'n')
            commit = 0;
        else if (*p != 't' && *p != 'b')
            break;
    }
    FILE *f = crt_getstream();
    if (!f) {
        errno = EMFILE;
        return NULL;
    }
    f->_flag = sflag | commit;
    f->_file = fd;
    crt_unlock_file(f);
    return f;
}

FILE *_wfdopen(int fd, const wchar_t *mode)
{
    char m[16];
    return _fdopen(fd, wmode_to_a(mode, m));
}

void crt_stdio_term(void)
{
    flush_all(0);
    /* temporary files made by tmpfile() go away at exit */
    for (int i = 0; i < max_streams; i++) {
        FILE *f = piob[i];
        if (f && inuse(f) && f->_tmpfname)
            fclose(f);
    }
}

int _rmtmp(void)
{
    int n = 0;
    for (int i = 0; i < max_streams; i++) {
        FILE *f = piob[i];
        if (f && inuse(f) && f->_tmpfname) {
            fclose(f);
            n++;
        }
    }
    return n;
}

int _setmaxstdio(int n)
{
    if (n < _IOB_ENTRIES || n > _NSTREAM_) {
        errno = EINVAL;
        return -1;
    }
    max_streams = n;
    return n;
}

int _getmaxstdio(void) { return max_streams; }

/* ------------------------------------------------------------------ characters */
int crt_fgetc_nolock(FILE *f)
{
    return --f->_cnt >= 0 ? (unsigned char)*f->_ptr++ : crt_filbuf(f);
}

int crt_fputc_nolock(int c, FILE *f)
{
    return --f->_cnt >= 0 ? (unsigned char)(*f->_ptr++ = (char)c) : crt_flsbuf(c, f);
}

int fgetc(FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return EOF;
    }
    crt_lock_file(f);
    int c = crt_fgetc_nolock(f);
    crt_unlock_file(f);
    return c;
}

int getc(FILE *f) { return fgetc(f); }
int _fgetchar(void) { return fgetc(stdin); }
int getchar(void) { return fgetc(stdin); }
int _getc_nolock(FILE *f) { return crt_fgetc_nolock(f); }
int _fgetc_nolock(FILE *f) { return crt_fgetc_nolock(f); }

int fputc(int c, FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return EOF;
    }
    crt_lock_file(f);
    int r = crt_fputc_nolock(c, f);
    crt_unlock_file(f);
    return r;
}

int putc(int c, FILE *f) { return fputc(c, f); }
int _fputchar(int c) { return fputc(c, stdout); }
int putchar(int c) { return fputc(c, stdout); }
int _putc_nolock(int c, FILE *f) { return crt_fputc_nolock(c, f); }
int _fputc_nolock(int c, FILE *f) { return crt_fputc_nolock(c, f); }

int crt_ungetc_nolock(int c, FILE *f)
{
    if (c == EOF)
        return EOF;
    if (!((f->_flag & _IOREAD) || ((f->_flag & _IORW) && !(f->_flag & _IOWRT))))
        return EOF;
    if (!f->_base)
        crt_getbuf(f);
    if (f->_ptr == f->_base) {
        if (f->_cnt)
            return EOF;
        f->_ptr++;
        struct fext *x = ext_of(f);
        if (x)
            x->scan_ok = 0;
    }
    if (f->_flag & _IOSTRG) {
        if (*--f->_ptr != (char)c) {
            ++f->_ptr;
            return EOF;
        }
    } else
        *--f->_ptr = (char)c;
    f->_cnt++;
    f->_flag &= ~_IOEOF;
    f->_flag |= _IOREAD;
    return c & 0xFF;
}

int ungetc(int c, FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return EOF;
    }
    crt_lock_file(f);
    int r = crt_ungetc_nolock(c, f);
    crt_unlock_file(f);
    return r;
}

/* ------------------------------------------------------------------ blocks */
size_t crt_fwrite_nolock(const void *buffer, size_t size, size_t num, FILE *f)
{
    const char *data = buffer;
    size_t total = size * num, left = total;
    if (!total)
        return 0;
    unsigned bufsize = bigbuf(f) ? (unsigned)f->_bufsiz : _INTERNAL_BUFSIZ;
    while (left) {
        if (bigbuf(f) && f->_cnt) {
            size_t k = left < (size_t)f->_cnt ? left : (size_t)f->_cnt;
            memcpy(f->_ptr, data, k);
            f->_cnt -= k;
            f->_ptr += k;
            left -= k;
            data += k;
        } else if (left >= bufsize) {
            if (bigbuf(f) && crt_flush(f))
                return (total - left) / size;
            size_t k = bufsize ? left - left % bufsize : left;
            int w = crt_write_nolock(f->_file, data, k);
            if (w == -1) {
                f->_flag |= _IOERR;
                return (total - left) / size;
            }
            left -= w;
            data += w;
            if ((size_t)w < k) {
                f->_flag |= _IOERR;
                return (total - left) / size;
            }
        } else {
            if (crt_flsbuf((unsigned char)*data, f) == EOF)
                return (total - left) / size;
            data++;
            left--;
            bufsize = f->_bufsiz > 0 ? f->_bufsiz : 1;
        }
    }
    return num;
}

size_t fwrite(const void *buf, size_t size, size_t num, FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return 0;
    }
    crt_lock_file(f);
    size_t r = crt_fwrite_nolock(buf, size, num, f);
    crt_unlock_file(f);
    return r;
}

static size_t fread_nolock(void *buffer, size_t size, size_t num, FILE *f)
{
    char *data = buffer;
    size_t total = size * num, left = total;
    if (!total)
        return 0;
    unsigned bufsize = bigbuf(f) ? (unsigned)f->_bufsiz : _INTERNAL_BUFSIZ;
    while (left) {
        if (bigbuf(f) && f->_cnt) {
            size_t k = left < (size_t)f->_cnt ? left : (size_t)f->_cnt;
            memcpy(data, f->_ptr, k);
            f->_cnt -= k;
            f->_ptr += k;
            left -= k;
            data += k;
        } else if (left >= bufsize) {
            size_t k = bufsize ? left - left % bufsize : left;
            if (f->_flag & _IOWRT) {
                f->_flag |= _IOERR;
                return (total - left) / size;
            }
            f->_flag |= _IOREAD;
            int r = crt_read_nolock(f->_file, data, k);
            if (r == 0) {
                f->_flag |= _IOEOF;
                return (total - left) / size;
            }
            if (r == -1) {
                f->_flag |= _IOERR;
                return (total - left) / size;
            }
            if (bigbuf(f)) {
                f->_ptr = f->_base;
                f->_cnt = 0;
            }
            struct fext *x = ext_of(f);
            if (x)
                x->scan_ok = 0;
            left -= r;
            data += r;
        } else {
            int c = crt_filbuf(f);
            if (c == EOF)
                return (total - left) / size;
            *data++ = (char)c;
            left--;
            bufsize = f->_bufsiz > 0 ? f->_bufsiz : 1;
        }
    }
    return num;
}

size_t fread(void *buf, size_t size, size_t num, FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return 0;
    }
    crt_lock_file(f);
    size_t r = fread_nolock(buf, size, num, f);
    crt_unlock_file(f);
    return r;
}

char *fgets(char *buf, int n, FILE *f)
{
    if (!f || !buf || n <= 0) {
        errno = EINVAL;
        return NULL;
    }
    crt_lock_file(f);
    char *p = buf;
    char *r = buf;
    while (--n) {
        int c = crt_fgetc_nolock(f);
        if (c == EOF) {
            if (p == buf)
                r = NULL;
            break;
        }
        *p++ = (char)c;
        if (c == '\n')
            break;
    }
    if (r)
        *p = 0;
    crt_unlock_file(f);
    return r;
}

int fputs(const char *s, FILE *f)
{
    if (!f || !s) {
        errno = EINVAL;
        return EOF;
    }
    size_t n = strlen(s);
    crt_lock_file(f);
    int t = crt_stbuf(f);
    size_t w = crt_fwrite_nolock(s, 1, n, f);
    crt_ftbuf(t, f);
    crt_unlock_file(f);
    return w == n ? 0 : EOF;
}

int puts(const char *s)
{
    FILE *f = stdout;
    int r = 0;
    size_t n = strlen(s);
    crt_lock_file(f);
    int t = crt_stbuf(f);
    if (crt_fwrite_nolock(s, 1, n, f) != n || crt_fputc_nolock('\n', f) == EOF)
        r = EOF;
    crt_ftbuf(t, f);
    crt_unlock_file(f);
    return r;
}

char *gets(char *buf)
{
    FILE *f = stdin;
    char *p = buf;
    crt_lock_file(f);
    int c;
    while ((c = crt_fgetc_nolock(f)) != '\n') {
        if (c == EOF) {
            if (p == buf) {
                crt_unlock_file(f);
                return NULL;
            }
            break;
        }
        *p++ = (char)c;
    }
    *p = 0;
    crt_unlock_file(f);
    return buf;
}

int _getw(FILE *f)
{
    int v;
    crt_lock_file(f);
    char *p = (char *)&v;
    for (int i = 0; i < 4; i++) {
        int c = crt_fgetc_nolock(f);
        if (c == EOF) {
            crt_unlock_file(f);
            return EOF;
        }
        p[i] = (char)c;
    }
    crt_unlock_file(f);
    return v;
}

int _putw(int v, FILE *f)
{
    crt_lock_file(f);
    char *p = (char *)&v;
    for (int i = 0; i < 4; i++)
        if (crt_fputc_nolock((unsigned char)p[i], f) == EOF) {
            crt_unlock_file(f);
            return EOF;
        }
    crt_unlock_file(f);
    return v;
}

/* ------------------------------------------------------------------ wide characters */
static int is_text(FILE *f)
{
    ioinfo *io = crt_fdinfo(f->_file);
    return !(f->_flag & _IOSTRG) && io && (io->osfile & FTEXT);
}

wint_t crt_fputwc_nolock(wint_t c, FILE *f)
{
    if (is_text(f)) {
        char mb[4];
        int n = wctomb(mb, c);
        if (n < 0)
            return WEOF;
        for (int i = 0; i < n; i++)
            if (crt_fputc_nolock((unsigned char)mb[i], f) == EOF)
                return WEOF;
        return c;
    }
    if (crt_fputc_nolock(c & 0xFF, f) == EOF || crt_fputc_nolock((c >> 8) & 0xFF, f) == EOF)
        return WEOF;
    return c;
}

wint_t crt_fgetwc_nolock(FILE *f)
{
    if (is_text(f) || (f->_flag & _IOSTRG)) {
        int c = crt_fgetc_nolock(f);
        return c == EOF ? WEOF : (wint_t)(unsigned char)c;
    }
    int lo = crt_fgetc_nolock(f);
    if (lo == EOF)
        return WEOF;
    int hi = crt_fgetc_nolock(f);
    if (hi == EOF)
        return WEOF;
    return (wint_t)(lo | (hi << 8));
}

wint_t crt_ungetwc_nolock(wint_t c, FILE *f)
{
    if (c == WEOF)
        return WEOF;
    if (is_text(f) || (f->_flag & _IOSTRG)) {
        if (c > 255)
            return WEOF;
        return crt_ungetc_nolock(c, f) == EOF ? WEOF : c;
    }
    if (crt_ungetc_nolock((c >> 8) & 0xFF, f) == EOF)
        return WEOF;
    if (crt_ungetc_nolock(c & 0xFF, f) == EOF)
        return WEOF;
    return c;
}

wint_t fputwc(wint_t c, FILE *f)
{
    crt_lock_file(f);
    wint_t r = crt_fputwc_nolock(c, f);
    crt_unlock_file(f);
    return r;
}

wint_t putwc(wint_t c, FILE *f) { return fputwc(c, f); }
wint_t _fputwchar(wint_t c) { return fputwc(c, stdout); }
wint_t putwchar(wint_t c) { return fputwc(c, stdout); }

wint_t fgetwc(FILE *f)
{
    crt_lock_file(f);
    wint_t r = crt_fgetwc_nolock(f);
    crt_unlock_file(f);
    return r;
}

wint_t getwc(FILE *f) { return fgetwc(f); }
wint_t _fgetwchar(void) { return fgetwc(stdin); }
wint_t getwchar(void) { return fgetwc(stdin); }

wint_t ungetwc(wint_t c, FILE *f)
{
    crt_lock_file(f);
    wint_t r = crt_ungetwc_nolock(c, f);
    crt_unlock_file(f);
    return r;
}

wchar_t *fgetws(wchar_t *buf, int n, FILE *f)
{
    if (!buf || n <= 0 || !f) {
        errno = EINVAL;
        return NULL;
    }
    crt_lock_file(f);
    wchar_t *p = buf, *r = buf;
    while (--n) {
        wint_t c = crt_fgetwc_nolock(f);
        if (c == WEOF) {
            if (p == buf)
                r = NULL;
            break;
        }
        *p++ = c;
        if (c == '\n')
            break;
    }
    if (r)
        *p = 0;
    crt_unlock_file(f);
    return r;
}

int fputws(const wchar_t *s, FILE *f)
{
    crt_lock_file(f);
    int t = crt_stbuf(f);
    int r = 0;
    for (; *s; s++)
        if (crt_fputwc_nolock(*s, f) == WEOF) {
            r = EOF;
            break;
        }
    crt_ftbuf(t, f);
    crt_unlock_file(f);
    return r;
}

int _putws(const wchar_t *s)
{
    FILE *f = stdout;
    crt_lock_file(f);
    int t = crt_stbuf(f);
    int r = 0;
    for (; *s; s++)
        if (crt_fputwc_nolock(*s, f) == WEOF) {
            r = EOF;
            break;
        }
    if (!r && crt_fputwc_nolock('\n', f) == WEOF)
        r = EOF;
    crt_ftbuf(t, f);
    crt_unlock_file(f);
    return r;
}

wchar_t *_getws(wchar_t *buf)
{
    FILE *f = stdin;
    wchar_t *p = buf;
    crt_lock_file(f);
    wint_t c;
    while ((c = crt_fgetwc_nolock(f)) != '\n') {
        if (c == WEOF) {
            if (p == buf) {
                crt_unlock_file(f);
                return NULL;
            }
            break;
        }
        *p++ = c;
    }
    *p = 0;
    crt_unlock_file(f);
    return buf;
}

/* ------------------------------------------------------------------ positioning */
/* raw bytes on disk that produced the first `want` translated characters of
 * a text buffer filled at raw position pos */
static long long text_raw_length(int fd, long long pos, int want)
{
    long long here = crt_lseek_nolock(fd, 0, SEEK_CUR);
    ioinfo *io = crt_fdinfo(fd);
    if (here < 0 || !io)
        return -1;
    unsigned char save = io->osfile;
    char pipech = io->pipech;
    io->osfile &= ~(FTEXT | FEOFLAG);   /* read raw bytes */
    crt_lseek_nolock(fd, pos, SEEK_SET);
    char raw[512];
    long long rawlen = 0;
    int got_t = 0, n = 0, i = 0;
    int pending_cr = 0;
    while (got_t < want) {
        if (i >= n) {
            n = crt_read_nolock(fd, raw, sizeof raw);
            i = 0;
            if (n <= 0)
                break;
        }
        char c = raw[i++];
        if (pending_cr) {
            pending_cr = 0;
            if (c == '\n') {
                rawlen += 2;
                got_t++;
                continue;
            }
            rawlen += 1;    /* the lone CR */
            got_t++;
            if (got_t >= want) {
                break;
            }
        }
        if (c == 26)
            break;
        if (c == '\r') {
            pending_cr = 1;
            continue;
        }
        rawlen++;
        got_t++;
    }
    if (pending_cr && got_t < want)
        rawlen++;
    io->osfile = save;
    io->pipech = pipech;
    crt_lseek_nolock(fd, here, SEEK_SET);
    return rawlen;
}

static long long ftell_nolock(FILE *f)
{
    if (f->_cnt < 0)
        f->_cnt = 0;
    long long pos = crt_lseek_nolock(f->_file, 0, SEEK_CUR);
    if (pos < 0)
        return -1;
    ioinfo *io = crt_fdinfo(f->_file);
    int text = io && (io->osfile & FTEXT);
    if (!bigbuf(f) && !(f->_flag & _IONBF))
        return pos - f->_cnt;
    if (f->_flag & _IOWRT) {
        long long off = f->_ptr - f->_base;
        if (text)
            for (char *p = f->_base; p < f->_ptr; p++)
                if (*p == '\n')
                    off++;
        return pos + off;
    }
    if ((f->_flag & _IOREAD) && f->_cnt > 0) {
        if (!text)
            return pos - f->_cnt;
        struct fext *x = ext_of(f);
        if (x && x->scan_ok) {
            long long r = text_raw_length(f->_file, x->bufpos, f->_ptr - f->_base);
            if (r >= 0)
                return x->bufpos + r;
        }
        long long back = f->_cnt;
        for (char *p = f->_ptr; p < f->_ptr + f->_cnt; p++)
            if (*p == '\n')
                back++;
        return pos - back;
    }
    return pos;
}

long long _ftelli64(FILE *f)
{
    if (!f) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_file(f);
    long long r = ftell_nolock(f);
    crt_unlock_file(f);
    return r;
}

long ftell(FILE *f)
{
    long long r = _ftelli64(f);
    if (r > 0x7FFFFFFF) {
        errno = EINVAL;
        return -1;
    }
    return (long)r;
}

static int fseek_nolock(FILE *f, long long off, int whence)
{
    if (!inuse(f) || whence < 0 || whence > 2) {
        errno = EINVAL;
        return -1;
    }
    f->_flag &= ~_IOEOF;
    if (whence == SEEK_CUR) {
        long long cur = ftell_nolock(f);
        if (cur < 0)
            return -1;
        off += cur;
        whence = SEEK_SET;
    }
    crt_flush(f);
    if (f->_flag & _IORW)
        f->_flag &= ~(_IOWRT | _IOREAD);
    return crt_lseek_nolock(f->_file, off, whence) < 0 ? -1 : 0;
}

int _fseeki64(FILE *f, long long off, int whence)
{
    if (!f) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_file(f);
    int r = fseek_nolock(f, off, whence);
    crt_unlock_file(f);
    return r;
}

int fseek(FILE *f, long off, int whence) { return _fseeki64(f, off, whence); }

void rewind(FILE *f)
{
    if (!f)
        return;
    crt_lock_file(f);
    crt_flush(f);
    f->_flag &= ~(_IOERR | _IOEOF);
    if (f->_flag & _IORW)
        f->_flag &= ~(_IOREAD | _IOWRT);
    crt_lseek_nolock(f->_file, 0, SEEK_SET);
    crt_unlock_file(f);
}

int fgetpos(FILE *f, fpos_t *pos)
{
    long long r = _ftelli64(f);
    if (r < 0)
        return -1;
    *pos = r;
    return 0;
}

int fsetpos(FILE *f, const fpos_t *pos) { return _fseeki64(f, *pos, SEEK_SET); }

int feof(FILE *f) { return f ? f->_flag & _IOEOF : 0; }
int ferror(FILE *f) { return f ? f->_flag & _IOERR : 0; }
void clearerr(FILE *f)
{
    if (!f)
        return;
    crt_lock_file(f);
    f->_flag &= ~(_IOERR | _IOEOF);
    ioinfo *io = crt_fdinfo(f->_file);
    if (io)
        io->osfile &= ~FEOFLAG;
    crt_unlock_file(f);
}
int _fileno(FILE *f) { return f ? f->_file : -1; }

int setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    if (!f || (mode != _IONBF && (size < 2 || size > INT_MAX || (mode != _IOFBF && mode != _IOLBF)))) {
        errno = EINVAL;
        return -1;
    }
    crt_lock_file(f);
    crt_flush(f);
    if (f->_flag & _IOMYBUF)
        free(f->_base);
    f->_flag &= ~(_IOMYBUF | _IOYOURBUF | _IONBF | _IOSETVBUF | _IOFEOF | _IOFLRTN | _IOCTRLZ);
    if (mode == _IONBF) {
        f->_flag |= _IONBF;
        buf = (char *)&f->_charbuf;
        size = 2;
    } else if (!buf) {
        size &= ~1u;
        buf = malloc(size);
        if (!buf) {
            crt_unlock_file(f);
            return -1;
        }
        f->_flag |= _IOMYBUF | _IOSETVBUF;
    } else {
        size &= ~1u;
        f->_flag |= _IOYOURBUF | _IOSETVBUF;
    }
    f->_bufsiz = size;
    f->_ptr = f->_base = buf;
    f->_cnt = 0;
    crt_unlock_file(f);
    return 0;
}

void setbuf(FILE *f, char *buf)
{
    setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}

/* ------------------------------------------------------------------ temporary files */
static long tmp_counter;

static void base32(unsigned long v, char *out)
{
    char tmp[16];
    int n = 0;
    do {
        int d = v % 32;
        tmp[n++] = d < 10 ? '0' + d : 'a' + d - 10;
        v /= 32;
    } while (v);
    while (n)
        *out++ = tmp[--n];
    *out = 0;
}

char *tmpnam(char *buf)
{
    struct crt_thread *t = crt_td();
    if (!buf) {
        if (!t->tmpnam_buf)
            t->tmpnam_buf = HeapAlloc(crt_heap, 0, 32);
        buf = t->tmpnam_buf;
        if (!buf)
            return NULL;
    }
    char pid[16];
    base32(GetCurrentProcessId(), pid);
    for (int tries = 0; tries < 32767; tries++) {
        long n = __sync_add_and_fetch(&tmp_counter, 1);
        char num[16];
        base32(n, num);
        crt_snprintf(buf, 14, "\\s%s.%s", pid, num);
        if (GetFileAttributesA(buf) == INVALID_FILE_ATTRIBUTES)
            return buf;
    }
    return NULL;
}

wchar_t *_wtmpnam(wchar_t *buf)
{
    static wchar_t wb[32];
    char a[32];
    if (!tmpnam(a))
        return NULL;
    if (!buf)
        buf = wb;
    int i = 0;
    for (; a[i]; i++)
        buf[i] = (unsigned char)a[i];
    buf[i] = 0;
    return buf;
}

FILE *tmpfile(void)
{
    char name[32];
    for (int tries = 0; tries < 100; tries++) {
        if (!tmpnam(name))
            return NULL;
        FILE *f = crt_getstream();
        if (!f) {
            errno = EMFILE;
            return NULL;
        }
        int fd = crt_sopen(name, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _SH_DENYRW, _S_IREAD | _S_IWRITE);
        if (fd < 0) {
            crt_unlock_file(f);
            if (errno == EEXIST)
                continue;
            return NULL;
        }
        f->_flag = _IORW;
        f->_file = fd;
        f->_tmpfname = _strdup(name);
        crt_unlock_file(f);
        return f;
    }
    return NULL;
}

static int is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

char *_tempnam(const char *dir, const char *prefix)
{
    const char *d = NULL;
    char *env = getenv("TMP");
    if (env && is_dir(env))
        d = env;
    else if (dir && is_dir(dir))
        d = dir;
    else if (is_dir("\\"))
        d = "\\";
    else
        d = ".";
    if (!prefix)
        prefix = "";
    size_t len = strlen(d) + strlen(prefix) + 16;
    char *buf = malloc(len);
    if (!buf)
        return NULL;
    size_t dl = strlen(d);
    int sep = dl && d[dl - 1] != '\\' && d[dl - 1] != '/';
    for (long tries = 0; tries < 65535; tries++) {
        long n = __sync_add_and_fetch(&tmp_counter, 1);
        crt_snprintf(buf, len, "%s%s%s%lu", d, sep ? "\\" : "", prefix, (unsigned long)n);
        if (GetFileAttributesA(buf) == INVALID_FILE_ATTRIBUTES)
            return buf;
    }
    free(buf);
    return NULL;
}

wchar_t *_wtempnam(const wchar_t *dir, const wchar_t *prefix)
{
    char *d = dir ? crt_w2a_alloc(dir) : NULL, *p = prefix ? crt_w2a_alloc(prefix) : NULL;
    char *r = _tempnam(d, p);
    free(d);
    free(p);
    if (!r)
        return NULL;
    wchar_t *w = crt_a2w_alloc(r);
    free(r);
    return w;
}

/* ------------------------------------------------------------------ remove / rename */
int remove(const char *path)
{
    if (!DeleteFileA(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _unlink(const char *path) { return remove(path); }

int _wremove(const wchar_t *path)
{
    if (!DeleteFileW(path)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wunlink(const wchar_t *path) { return _wremove(path); }

int rename(const char *from, const char *to)
{
    if (!MoveFileA(from, to)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

int _wrename(const wchar_t *from, const wchar_t *to)
{
    if (!MoveFileW(from, to)) {
        _dosmaperr(GetLastError());
        return -1;
    }
    return 0;
}

FILE *__iob_func(void) { return _iob; }
