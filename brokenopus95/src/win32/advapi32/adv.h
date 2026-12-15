/* ADVAPI32 internal definitions.
 *
 * ADVAPI32 is loaded privately into each process (it is not a shared-arena
 * DLL), so its globals are per process: the RegOverridePredefKey table and
 * the crypto provider handles live here. */
#ifndef ADV_H
#define ADV_H

#include <windows.h>
#include "sys.h"

#define INF_HKEY_FIRST 0x80000000u
#define INF_HKEY_LAST  0x80000006u
static inline int adv_is_predef(HKEY h) { return (u32)h >= INF_HKEY_FIRST && (u32)h <= INF_HKEY_LAST; }

/* kernel result (0 / -error) to a registry return code */
static inline LONG adv_rc(u32 r) { return SYSERR(r) ? (LONG) - (int)r : ERROR_SUCCESS; }

/* reg.c */
HKEY adv_map_key(HKEY h);      /* applies RegOverridePredefKey */
/* entry points newer than the headers' _WIN32_WINNT, defined here */
LONG WINAPI RegDeleteTreeA(HKEY hKey, LPCSTR lpSubKey);
LONG WINAPI RegDeleteKeyValueA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpValueName);
LONG WINAPI RegSetKeyValueA(HKEY hKey, LPCSTR lpSubKey, LPCSTR lpValueName, DWORD dwType, LPCVOID lpData,
                            DWORD cbData);

/* heap */
static inline void *adv_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1); }
static inline void *adv_zalloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }
static inline void adv_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

/* strings without the C runtime */
static inline int adv_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static inline int adv_wcslen(const WCHAR *s) { int n = 0; while (s[n]) n++; return n; }
static inline int adv_upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static inline int adv_stricmp(const char *a, const char *b)
{
    while (*a && adv_upper((u8)*a) == adv_upper((u8)*b)) a++, b++;
    return adv_upper((u8)*a) - adv_upper((u8)*b);
}
static inline void adv_strncpy0(char *d, const char *s, int n)
{
    int i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    if (n) d[i] = 0;
}

/* ANSI <-> wide through KERNEL32 (code page 1252, one byte per character) */
char *adv_w2a(const WCHAR *w);                 /* heap copy; NULL in, NULL out */
int adv_a2w_buf(const char *a, int alen, WCHAR *w, int wcap);
int adv_w2a_buf(const WCHAR *w, int wlen, char *a, int acap);

int rtl_snprintf(char *buf, size_t n, const char *fmt, ...);

#endif
