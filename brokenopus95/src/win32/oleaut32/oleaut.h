/* OLEAUT32 internal definitions. */
#ifndef OLEAUT_H
#define OLEAUT_H
#define COBJMACROS
#include <windows.h>
#include <oleauto.h>
#include <olectl.h>

void oa_log(const char *fmt, ...);
int oa_fmt(char *out, int n, const char *fmt, ...);

/* num.c: numbers without a C library */
long double oa_pow10(int e);
double oa_round_even(double x);                     /* banker's rounding, like OLE */
int oa_format_real(double v, int sig, char *out);   /* %G-style with sig significant digits */
/* parse a number the way Var*FromStr do (US locale: 1,234.5 $12 &HFF &O17 1e3 (12)) */
HRESULT oa_parse_number(const char *s, double *d, long long *ival, BOOL *is_int);
BOOL oa_is_nan(double d);

/* date.c */
BOOL oa_date_from_parts(int y, int m, int d, int hh, int mm, int ss, double *out);
BOOL oa_date_to_parts(double dt, SYSTEMTIME *st);
int oa_format_date(double dt, ULONG flags, char *out);
HRESULT oa_parse_date(const char *s, double *out);

/* strings */
BSTR oa_bstr_from_ansi(const char *s);
int oa_w2a(const WCHAR *w, char *a, int n);        /* ASCII-safe narrowing for parsing */

/* variant.c */
HRESULT oa_coerce(VARIANT *dst, VARIANT *src, LCID lcid, USHORT flags, VARTYPE vt);

#define OA_ARRAY(a) (sizeof(a) / sizeof((a)[0]))
#endif
