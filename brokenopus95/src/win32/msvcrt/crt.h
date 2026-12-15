/* Infinity 95 C runtime (MSVCRT.DLL): internal definitions.
 *
 * Layouts that compiled programs see directly (FILE, jmp_buf, struct tm,
 * struct _stat, the ctype tables, the SEH and C++ exception records) follow
 * the Visual C++ 2.0-6.0 ABI exactly; everything else is private. */
#ifndef CRT_H
#define CRT_H

#include "w32.h"

typedef unsigned int size_t;
typedef int ptrdiff_t;
typedef int intptr_t;
typedef unsigned int uintptr_t;
typedef unsigned short wchar_t;
typedef unsigned short wint_t;
typedef unsigned short wctype_t;
typedef long time_t;
typedef long long __time64_t;
typedef long _off_t;
typedef long clock_t;
typedef long long s64;
typedef unsigned long long u64;
typedef unsigned int u32;
typedef int s32;
typedef short s16;
typedef unsigned short u16;
typedef unsigned char u8;
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, t) __builtin_va_arg(ap, t)
#define va_end(ap) __builtin_va_end(ap)
#define va_copy(d, s) __builtin_va_copy(d, s)

#define NULL ((void *)0)
#define EOF (-1)
#define WEOF ((wint_t)0xFFFF)
#define CDECL __attribute__((cdecl))
#define NORETURN __attribute__((noreturn))
#define THISCALL __attribute__((thiscall))
#define STDCALL __attribute__((stdcall))
#define INT_MAX 0x7FFFFFFF
#define INT_MIN (-INT_MAX - 1)
#define UINT_MAX 0xFFFFFFFFu
#define LONG_MAX 0x7FFFFFFFL
#define LONG_MIN (-LONG_MAX - 1)
#define ULONG_MAX 0xFFFFFFFFUL
#define I64_MAX 0x7FFFFFFFFFFFFFFFLL
#define I64_MIN (-I64_MAX - 1)
#define UI64_MAX 0xFFFFFFFFFFFFFFFFULL

/* symbols with C++ or otherwise unusual names */
#define ASMNAME(s) __asm__("\"_" s "\"")

/* ------------------------------------------------------------------ errno */
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define ENFILE 23
#define EMFILE 24
#define ENOTTY 25
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define EMLINK 31
#define EPIPE 32
#define EDOM 33
#define ERANGE 34
#define EDEADLK 36
#define ENAMETOOLONG 38
#define ENOLCK 39
#define ENOSYS 40
#define ENOTEMPTY 41
#define EILSEQ 42

#define TEB_ERRNO_OFF 0xF04
#define TEB_CRTDATA_OFF 0xF10
#define TEB_STRTOK_OFF 0xF1C

static inline u32 crt_teb(void)
{
    u32 t;
    __asm__ volatile("movl %%fs:0x18, %0" : "=r"(t));
    return t;
}
#define TEBF(off) (*(u32 *)(crt_teb() + (off)))
#define errno (*_errno())
int *_errno(void);
unsigned long *__doserrno(void);
void _dosmaperr(unsigned long oserr);

/* ------------------------------------------------------------------ stdio */
typedef struct _iobuf {
    char *_ptr;
    int _cnt;
    char *_base;
    int _flag;
    int _file;
    int _charbuf;
    int _bufsiz;
    char *_tmpfname;
} FILE;

#define _IOREAD 0x0001
#define _IOWRT 0x0002
#define _IONBF 0x0004
#define _IOMYBUF 0x0008
#define _IOEOF 0x0010
#define _IOERR 0x0020
#define _IOSTRG 0x0040
#define _IORW 0x0080
#define _IOYOURBUF 0x0100
#define _IOSETVBUF 0x0400
#define _IOCOMMIT 0x4000
#define _IOFBF 0x0000
#define _IOLBF 0x0040

#define _NSTREAM_ 512
#define _IOB_ENTRIES 20
#define BUFSIZ 512
#define _INTERNAL_BUFSIZ 4096
#define _SMALL_BUFSIZ 512
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

extern FILE _iob[_IOB_ENTRIES];
#define stdin (&_iob[0])
#define stdout (&_iob[1])
#define stderr (&_iob[2])

typedef long long fpos_t;

void crt_stdio_init(void);
void crt_stdio_term(void);
void crt_lock_file(FILE *f);
void crt_unlock_file(FILE *f);
int crt_flush(FILE *f);
int crt_flsbuf(int ch, FILE *f);
int crt_filbuf(FILE *f);
void crt_getbuf(FILE *f);
int crt_stbuf(FILE *f);
void crt_ftbuf(int flag, FILE *f);
FILE *crt_getstream(void);
FILE *crt_openfile(const char *name, const char *mode, int shflag, FILE *f);
int crt_fclose_nolock(FILE *f);
int crt_fputc_nolock(int c, FILE *f);
int crt_fgetc_nolock(FILE *f);
size_t crt_fwrite_nolock(const void *buf, size_t size, size_t n, FILE *f);
int crt_ungetc_nolock(int c, FILE *f);
wint_t crt_fputwc_nolock(wint_t c, FILE *f);
wint_t crt_fgetwc_nolock(FILE *f);
wint_t crt_ungetwc_nolock(wint_t c, FILE *f);

/* ------------------------------------------------------------------ lowio */
#define _O_RDONLY 0x0000
#define _O_WRONLY 0x0001
#define _O_RDWR 0x0002
#define _O_APPEND 0x0008
#define _O_CREAT 0x0100
#define _O_TRUNC 0x0200
#define _O_EXCL 0x0400
#define _O_TEXT 0x4000
#define _O_BINARY 0x8000
#define _O_WTEXT 0x10000
#define _O_NOINHERIT 0x0080
#define _O_TEMPORARY 0x0040
#define _O_SHORT_LIVED 0x1000
#define _O_SEQUENTIAL 0x0020
#define _O_RANDOM 0x0010
#define _SH_DENYRW 0x10
#define _SH_DENYWR 0x20
#define _SH_DENYRD 0x30
#define _SH_DENYNO 0x40
#define _S_IFMT 0xF000
#define _S_IFDIR 0x4000
#define _S_IFCHR 0x2000
#define _S_IFIFO 0x1000
#define _S_IFREG 0x8000
#define _S_IREAD 0x0100
#define _S_IWRITE 0x0080
#define _S_IEXEC 0x0040

/* per descriptor flags */
#define FOPEN 0x01
#define FEOFLAG 0x02
#define FCRLF 0x04
#define FPIPE 0x08
#define FNOINHERIT 0x10
#define FAPPEND 0x20
#define FDEV 0x40
#define FTEXT 0x80

typedef struct {
    HANDLE osfhnd;
    unsigned char osfile;
    char pipech;        /* lookahead for pipes and devices (10 = none) */
    char tmpdel;        /* delete on close (_O_TEMPORARY) */
    char pad;
    char *tmpname;
    CRITICAL_SECTION lock;
    int lockinit;
} ioinfo;

#define CRT_MAXFD 2048
ioinfo *crt_fdinfo(int fd);     /* NULL if fd out of range */
int crt_fd_valid(int fd);       /* open descriptor */
int crt_alloc_fd(void);         /* locked, returns -1 + EMFILE when full */
void crt_set_fd(int fd, HANDLE h, unsigned char flags);
void crt_free_fd(int fd);
void crt_lowio_init(void);
int crt_read_nolock(int fd, void *buf, unsigned n);
int crt_write_nolock(int fd, const void *buf, unsigned n);
long long crt_lseek_nolock(int fd, long long off, int whence);
int crt_close_nolock(int fd);
void crt_lock_fd(int fd);
void crt_unlock_fd(int fd);
int crt_isatty(int fd);
int crt_sopen(const char *path, int oflag, int shflag, int pmode);
int crt_wsopen(const wchar_t *path, int oflag, int shflag, int pmode);
void crt_inherit_fds(STARTUPINFOA *si, BYTE **blk);

/* ------------------------------------------------------------------ threads */
struct cxx_catch;
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
};

struct crt_thread {
    unsigned long doserrno;
    unsigned long holdrand;
    wchar_t *wcstok_next;
    unsigned char *mbstok_next;
    struct tm tmbuf;
    char asctime_buf[32];
    wchar_t wasctime_buf[32];
    char strerror_buf[160];
    char cvtbuf[360];
    void (*terminate)(void);
    void (*unexpected)(void);
    void (*se_translator)(unsigned, EXCEPTION_POINTERS *);
    struct cxx_catch *catch_top;
    EXCEPTION_POINTERS *xcptinfo;
    int fpecode;
    HANDLE thandle;             /* _beginthread: closed by _endthread */
    void *start;                /* _beginthread(ex) start routine */
    void *arg;
    int is_ex;
    int in_terminate;
    char *tmpnam_buf;
};

struct crt_thread *crt_td(void);
void crt_free_td(void);

/* ------------------------------------------------------------------ globals */
extern HANDLE crt_heap;
extern int __app_type;
extern int _fmode, _commode;
extern char **_environ;
extern wchar_t **_wenviron;
extern int __argc;
extern char **__argv;
extern wchar_t **__wargv;
extern char *_pgmptr;
extern int crt_new_mode;
extern int (*crt_new_handler)(size_t);
extern CRITICAL_SECTION crt_lock_env, crt_lock_stream, crt_lock_heap, crt_lock_misc, crt_lock_exit;

#define _CONSOLE_APP 1
#define _GUI_APP 2

/* ------------------------------------------------------------------ internal helpers */
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void *realloc(void *p, size_t n);
void free(void *p);
size_t _msize(void *p);
void *crt_malloc_nofail(size_t n);

void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t wcslen(const wchar_t *s);
char *strcpy(char *d, const char *s);
char *strcat(char *d, const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strncpy(char *d, const char *s, size_t n);
int _stricmp(const char *a, const char *b);
int _strnicmp(const char *a, const char *b, size_t n);
char *_strdup(const char *s);
wchar_t *_wcsdup(const wchar_t *s);
wchar_t *wcscpy(wchar_t *d, const wchar_t *s);
wchar_t *wcscat(wchar_t *d, const wchar_t *s);
int _wcsicmp(const wchar_t *a, const wchar_t *b);
int _wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *wcschr(const wchar_t *s, wchar_t c);
wchar_t *wcsrchr(const wchar_t *s, wchar_t c);
int toupper(int c);
int tolower(int c);
int isspace(int c);
int isdigit(int c);
int isalpha(int c);
int isxdigit(int c);
int iswspace(wint_t c);
wint_t towupper(wint_t c);
wint_t towlower(wint_t c);
int getenv_s_internal(const char *name, char *buf, int n);
char *getenv(const char *name);
wchar_t *_wgetenv(const wchar_t *name);
int _putenv(const char *s);
char *crt_w2a_alloc(const wchar_t *w);
wchar_t *crt_a2w_alloc(const char *a);
void crt_build_wenviron(void);

/* formatting (printf.c) */
struct crt_out;
typedef int (*crt_outfn)(struct crt_out *o, const void *data, int n);  /* n chars */
struct crt_out {
    crt_outfn put;
    void *ctx;
    int count;          /* chars produced (logical) */
    int error;
};
int crt_format(struct crt_out *o, const char *fmt, va_list ap);
int crt_wformat(struct crt_out *o, const wchar_t *fmt, va_list ap);
int crt_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);     /* C99 style, always terminates */
int _vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int _snprintf(char *buf, size_t n, const char *fmt, ...);
int sprintf(char *buf, const char *fmt, ...);
int vfprintf(FILE *f, const char *fmt, va_list ap);
int fprintf(FILE *f, const char *fmt, ...);

/* float conversion (fltcvt.c) */
struct crt_dec {
    int neg;
    int special;        /* 0 finite, 1 inf, 2 qnan, 3 snan, 4 indefinite */
    int ndig;           /* digits in dig[] */
    int exp10;          /* value = 0.dig * 10^exp10 */
    char dig[800];
};
void crt_double_to_dec(double v, struct crt_dec *d);
void crt_dec_round(struct crt_dec *d, int ndigits);    /* keep ndigits significant, half-up on digits */
double crt_strtod(const char *s, char **end, int *range_err);
double crt_wcstod(const wchar_t *s, wchar_t **end, int *range_err);
double crt_make_double(const char *digits, int ndig, int exp10, int neg, int *range_err);
char *crt_ecvt_buf(double v, int ndigits, int *decpt, int *sign, int fmode, char *buf, int bufsz);

/* scanf.c */
typedef int (*crt_getfn)(void *ctx);
typedef void (*crt_ungetfn)(int c, void *ctx);
int crt_scan(const char *fmt, crt_getfn get, crt_ungetfn unget, void *ctx, va_list ap);
int crt_wscan(const wchar_t *fmt, crt_getfn get, crt_ungetfn unget, void *ctx, va_list ap);

/* messages */
void crt_message_box_or_stderr(const char *title, const char *text);
void crt_rt_error(int num, const char *msg) NORETURN;
void _exit(int code) NORETURN;
void exit(int code) NORETURN;
void abort(void) NORETURN;
int raise(int sig);
void crt_debug(const char *fmt, ...);
int crt_snprintf(char *buf, size_t n, const char *fmt, ...);

/* time */
time_t crt_filetime_to_time(const FILETIME *ft);       /* UTC FILETIME -> time_t */
long long crt_filetime_to_time64(const FILETIME *ft);
void crt_time_to_filetime(long long t, FILETIME *ft);
long long crt_local_systemtime_to_time(const SYSTEMTIME *st);
void _tzset(void);

/* signals */
#define SIGINT 2
#define SIGILL 4
#define SIGFPE 8
#define SIGSEGV 11
#define SIGTERM 15
#define SIGBREAK 21
#define SIGABRT 22
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

/* locks */
void crt_locks_init(void);

/* C++ support */
void crt_cxx_thread_exit(void);
void terminate_impl(void) NORETURN;

/* thread start glue */
void crt_thread_attach(void);
void crt_thread_detach(void);
void crt_fpu_init(void);

/* multibyte */
int mbtowc(wchar_t *w, const char *s, size_t n);
int wctomb(char *s, wchar_t w);
extern int __mb_cur_max;
extern unsigned short _ctype[257];
extern unsigned short *_pctype;
extern unsigned short *_pwctype;
extern unsigned int crt_codepage;

#define _UPPER 0x1
#define _LOWER 0x2
#define _DIGIT 0x4
#define _SPACE 0x8
#define _PUNCT 0x10
#define _CONTROL 0x20
#define _BLANK 0x40
#define _HEX 0x80
#define _LEADBYTE 0x8000
#define _ALPHA (0x0100 | _UPPER | _LOWER)

/* cross-file helpers */
size_t strnlen_i(const char *s, size_t n);
long _get_osfhandle_i(int fd);
char *_strlwr(char *s);
char *_strupr(char *s);
char *_strrev(char *s);
char *_strset(char *s, int c);
char *_strnset(char *s, int c, size_t n);
char *strstr(const char *h, const char *n);
char *strpbrk(const char *s, const char *set);
int _write(int fd, const void *buf, unsigned n);
int _close(int fd);
int islower(int c);
int isupper(int c);
int isalnum(int c);
int isprint(int c);
int ispunct(int c);
int isgraph(int c);
int _flushall(void);
int crt_ungetc_nolock(int c, FILE *f);
long long crt_lseek_nolock(int fd, long long off, int whence);

#define CRT_ISSPACE(c) ((c) == ' ' || ((c) >= 9 && (c) <= 13))
#define CRT_ISDIGIT(c) ((c) >= '0' && (c) <= '9')

#endif
