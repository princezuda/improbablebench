/* Infinity 95 C runtime test. Every C library name is declared here rather
 * than through the MinGW headers, which redirect printf/scanf/setjmp to their
 * own runtime; objdump -p CRTTEST.EXE must show these coming from MSVCRT.DLL.
 * Results go to APP.LOG through OutputDebugStringA. */
typedef unsigned int size_t;
typedef long long __int64;

/* KERNEL32 */
__declspec(dllimport) void __attribute__((stdcall)) OutputDebugStringA(const char *);
__declspec(dllimport) void __attribute__((stdcall)) ExitProcess(unsigned);

/* MSVCRT: stdio */
typedef struct _iobuf { char *_ptr; int _cnt; char *_base; int _flag; int _file; int _cb; int _bs; char *_tn; } FILE;
__declspec(dllimport) FILE *__cdecl __p__iob(void);
#define stdout (&__p__iob()[1])
__declspec(dllimport) int __cdecl printf(const char *, ...);
__declspec(dllimport) int __cdecl sprintf(char *, const char *, ...);
__declspec(dllimport) int __cdecl sscanf(const char *, const char *, ...);
__declspec(dllimport) FILE *__cdecl fopen(const char *, const char *);
__declspec(dllimport) int __cdecl fclose(FILE *);
__declspec(dllimport) size_t __cdecl fwrite(const void *, size_t, size_t, FILE *);
__declspec(dllimport) size_t __cdecl fread(void *, size_t, size_t, FILE *);
__declspec(dllimport) int __cdecl fputs(const char *, FILE *);
__declspec(dllimport) char *__cdecl fgets(char *, int, FILE *);
__declspec(dllimport) int __cdecl fseek(FILE *, long, int);
__declspec(dllimport) long __cdecl ftell(FILE *);
__declspec(dllimport) int __cdecl fprintf(FILE *, const char *, ...);
/* MSVCRT: stdlib/string/math/time */
__declspec(dllimport) void *__cdecl malloc(size_t);
__declspec(dllimport) void __cdecl free(void *);
__declspec(dllimport) void __cdecl qsort(void *, size_t, size_t, int (__cdecl *)(const void *, const void *));
__declspec(dllimport) double __cdecl strtod(const char *, char **);
__declspec(dllimport) int __cdecl rand(void);
__declspec(dllimport) void __cdecl srand(unsigned);
__declspec(dllimport) int __cdecl strcmp(const char *, const char *);
__declspec(dllimport) size_t __cdecl strlen(const char *);
__declspec(dllimport) char *__cdecl strcpy(char *, const char *);
__declspec(dllimport) double __cdecl sqrt(double);
__declspec(dllimport) double __cdecl pow(double, double);
__declspec(dllimport) double __cdecl sin(double);
__declspec(dllimport) long __cdecl time(long *);
__declspec(dllimport) int __cdecl remove(const char *);
/* MSVCRT: setjmp/SEH */
typedef int jmp_buf[16];
__declspec(dllimport) int __cdecl _setjmp(jmp_buf);
__declspec(dllimport) void __cdecl longjmp(jmp_buf, int);

/* the hand-built EH tests */
int seh_av(void);
int seh_finally(void);
int cxx_throw(void);
int cxx_catchall(void);
extern int g_finally_runs, g_finally_abnormal, g_inner_dtor, g_outer_dtor;

static int failures, total;

static void report(const char *what, int ok)
{
    char b[256];
    sprintf(b, "crttest: %-42s %s", what, ok ? "ok" : "FAILED");
    OutputDebugStringA(b);
    total++;
    if (!ok)
        failures++;
}

static int __cdecl icmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int __attribute__((stdcall)) WinMain(void *hInst, void *hPrev, char *cmd, int show)
{
    char buf[256];

    /* printf integer, width, hex, 64-bit */
    sprintf(buf, "%d|%5d|%-5d|%x|%08X|%o", 42, 42, 42, 255, 3735928559u, 64);
    report("printf ints", !strcmp(buf, "42|   42|42   |ff|DEADBEEF|100"));
    sprintf(buf, "%I64d %I64x", (__int64)1234567890123LL, (__int64)0xABCDEF12345LL);
    report("printf %I64", !strcmp(buf, "1234567890123 abcdef12345"));

    /* printf float: exact known strings */
    sprintf(buf, "%f", 3.14159265358979);
    report("printf %f", !strcmp(buf, "3.141593"));
    sprintf(buf, "%.2f|%10.3f|%e|%g", 2.5, 1.0 / 3.0, 12345.678, 0.0001);
    report("printf %f/%e/%g", !strcmp(buf, "2.50|     0.333|1.234568e+004|0.0001"));
    sprintf(buf, "%g %g %g", 100000.0, 1000000.0, 0.5);
    report("printf %g forms", !strcmp(buf, "100000 1e+006 0.5"));
    sprintf(buf, "%.0f %.0f %.0f", 0.5, 1.5, 2.5);
    report("printf round half-even-ish", !strcmp(buf, "0 2 2") || !strcmp(buf, "1 2 3"));

    /* rand sequence with srand(1) */
    srand(1);
    int r0 = rand(), r1 = rand(), r2 = rand(), r3 = rand(), r4 = rand();
    sprintf(buf, "%d %d %d %d %d", r0, r1, r2, r3, r4);
    report("rand srand(1) 41 18467 6334 26500 19169", !strcmp(buf, "41 18467 6334 26500 19169"));

    /* strtod */
    char *end;
    double d = strtod("  3.14159e2xyz", &end);
    report("strtod value", d > 314.158 && d < 314.16);
    report("strtod endptr", end && *end == 'x');
    d = strtod("0.1", 0);
    sprintf(buf, "%.17g", d);
    report("strtod 0.1 round-trip", !strcmp(buf, "0.10000000000000001"));

    /* qsort + sscanf */
    int arr[8] = { 5, 2, 8, 1, 9, 3, 7, 4 };
    qsort(arr, 8, sizeof(int), icmp);
    report("qsort", arr[0] == 1 && arr[3] == 4 && arr[7] == 9);
    int a, b2, c;
    int n = sscanf("12 -34 0x1F", "%d %d %x", &a, &b2, &c);
    report("sscanf", n == 3 && a == 12 && b2 == -34 && c == 31);
    double sd;
    sscanf("2.5e3", "%lf", &sd);
    report("sscanf float", sd == 2500.0);

    /* math */
    report("sqrt", sqrt(144.0) == 12.0);
    report("pow", pow(2.0, 10.0) == 1024.0);
    report("pow neg int", pow(-2.0, 3.0) == -8.0);

    /* file I/O, text and binary */
    FILE *f = fopen("CRTTEST.TMP", "wb");
    int ok = f != 0;
    if (f) {
        unsigned char bin[4] = { 1, 2, 255, 0 };
        ok &= fwrite(bin, 1, 4, f) == 4;
        fputs("line1\nline2\n", f);
        fclose(f);
    }
    f = fopen("CRTTEST.TMP", "rb");
    if (f) {
        unsigned char bin[4];
        ok &= fread(bin, 1, 4, f) == 4 && bin[2] == 255 && bin[3] == 0;
        fclose(f);
    } else
        ok = 0;
    report("file binary write/read", ok);
    f = fopen("CRTTEST2.TMP", "w");
    ok = f != 0;
    if (f) {
        fputs("hello\nworld\n", f);
        fclose(f);
    }
    f = fopen("CRTTEST2.TMP", "r");
    if (f) {
        char l1[32], l2[32];
        ok &= fgets(l1, sizeof l1, f) && !strcmp(l1, "hello\n");
        ok &= fgets(l2, sizeof l2, f) && !strcmp(l2, "world\n");
        fclose(f);
    } else
        ok = 0;
    report("file text line I/O", ok);
    remove("CRTTEST.TMP");
    remove("CRTTEST2.TMP");

    /* setjmp / longjmp */
    jmp_buf jb;
    volatile int stage = 0;
    int rc = _setjmp(jb);
    if (rc == 0) {
        stage = 1;
        longjmp(jb, 77);
        report("longjmp did not return", 0);
    } else {
        report("setjmp/longjmp", rc == 77 && stage == 1);
    }

    /* SEH via hand-built _except_handler3 frames */
    report("__try/__except access violation", seh_av() == 42);
    g_finally_runs = g_finally_abnormal = 0;
    report("__try/__finally on unwind", seh_finally() == 43 && g_finally_runs == 1 && g_finally_abnormal == 1);

    /* C++ EH via hand-built __CxxFrameHandler frames */
    g_inner_dtor = g_outer_dtor = 0;
    int ce = cxx_throw();
    report("C++ throw/catch(int) value", ce == 7);
    report("C++ unwind ran inner destructor", g_inner_dtor == 1);
    report("C++ ran catching frame destructor", g_outer_dtor == 1);
    report("C++ catch(...) of hardware fault", cxx_catchall() == 44);

    sprintf(buf, "crttest: finished, %d/%d passed, %d failed", total - failures, total, failures);
    OutputDebugStringA(buf);
    return failures;
}
